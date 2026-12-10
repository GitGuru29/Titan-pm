#include "../include/titanpkg/transaction.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include <archive.h>
#include <archive_entry.h>

#include "../include/titanpkg/util.hpp"

namespace fs = std::filesystem;

namespace titanpkg {

namespace {

constexpr int64_t MAX_META_BYTES = 4LL * 1024 * 1024;
constexpr int64_t MAX_DECOMPRESS_SLACK = 32LL * 1024 * 1024;
constexpr int64_t MAX_ARCHIVE_BYTES = 1024LL * 1024 * 1024;

std::string read_archive_entry_string(archive* a, int64_t limit) {
    std::string out;
    char buf[16384];
    for (;;) {
        la_ssize_t n = archive_read_data(a, buf, sizeof(buf));
        if (n < 0) throw ValidationError(std::string("archive read error: ") + archive_error_string(a));
        if (n == 0) break;
        if (static_cast<int64_t>(out.size()) + n > limit) {
            throw SecurityError("archive metadata member exceeds size limit");
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    return out;
}

std::string compute_audit_chain(
    const std::string& prev_hash,
    const std::string& timestamp,
    const std::string& tx_id,
    const std::string& action,
    const std::string& package,
    const std::string& detail) {
    return sha256_string(prev_hash + "|" + timestamp + "|" + tx_id + "|" + action + "|" + package + "|" + detail);
}

struct BackupRecord {
    std::string relpath;
    bool existed = false;
    bool is_symlink = false;
    std::string symlink_target;
    uint32_t mode = 0644;
    fs::path backup_file;
};

void remove_empty_parents(const fs::path& file_path, const fs::path& stop_root) {
    fs::path cur = file_path.parent_path();
    std::error_code ec;
    while (!cur.empty() && cur != stop_root && cur != cur.root_path()) {
        if (!fs::exists(cur, ec) || !fs::is_directory(cur, ec)) break;
        if (!fs::is_empty(cur, ec)) break;
        fs::remove(cur, ec);
        if (ec) break;
        cur = cur.parent_path();
    }
}

void install_file_atomic(const fs::path& src, const fs::path& dst, uint32_t mode) {
    std::error_code ec;
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
    fs::path tmp = dst;
    tmp += ".tpac.tmp";
    fs::remove(tmp, ec);
    fs::copy_file(src, tmp, fs::copy_options::overwrite_existing);
    ::chmod(tmp.c_str(), static_cast<mode_t>(mode));
    if (::rename(tmp.c_str(), dst.c_str()) != 0) {
        fs::remove(tmp, ec);
        throw TransactionError("failed to install " + dst.string() + ": " + std::strerror(errno));
    }
}

void install_symlink_atomic(const std::string& target, const fs::path& dst) {
    std::error_code ec;
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
    fs::path tmp = dst;
    tmp += ".tpac.tmp";
    fs::remove(tmp, ec);
    if (::symlink(target.c_str(), tmp.c_str()) != 0) {
        throw TransactionError("symlink failed for " + dst.string() + ": " + std::strerror(errno));
    }
    if (::rename(tmp.c_str(), dst.c_str()) != 0) {
        fs::remove(tmp, ec);
        throw TransactionError("rename symlink failed for " + dst.string() + ": " + std::strerror(errno));
    }
}

}  // namespace

std::string AuditEntry::format_line() const {
    return "[" + timestamp + "] [TPAC] [tx=" + tx_id + "] " + action + " " + package +
           " (" + detail + ") [chain=" + chain_hash + "]";
}

nlohmann::json AuditEntry::to_json() const {
    return nlohmann::json{
        {"line", line_no},
        {"timestamp", timestamp},
        {"tx_id", tx_id},
        {"action", action},
        {"package", package},
        {"detail", detail},
        {"chain", chain_hash},
    };
}

PackageMetadata read_tpkg_metadata(const fs::path& archive_path) {
    archive* a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_tar(a);
    if (archive_read_open_filename(a, archive_path.c_str(), 16384) != ARCHIVE_OK) {
        std::string err = archive_error_string(a) ? archive_error_string(a) : "open failed";
        archive_read_free(a);
        throw ValidationError("cannot open .tpkg " + archive_path.string() + ": " + err);
    }
    archive_entry* entry = nullptr;
    std::optional<PackageMetadata> meta;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        std::string name = archive_entry_pathname(entry) ? archive_entry_pathname(entry) : "";
        while (name.rfind("./", 0) == 0) name.erase(0, 2);
        if (name == "METADATA.json") {
            if (archive_entry_filetype(entry) != AE_IFREG) {
                archive_read_free(a);
                throw SecurityError("METADATA.json is not a regular file");
            }
            std::string body = read_archive_entry_string(a, MAX_META_BYTES);
            meta = PackageMetadata::from_json(nlohmann::json::parse(body));
            break;
        }
        archive_read_data_skip(a);
    }
    archive_read_free(a);
    if (!meta.has_value()) {
        throw ValidationError("archive missing METADATA.json: " + archive_path.string());
    }
    return *meta;
}

StagedPackage inspect_and_stage_tpkg(
    const fs::path& archive_path,
    const fs::path& stage_dir,
    const std::optional<std::string>& expected_name,
    const std::optional<std::string>& expected_version,
    const std::vector<std::string>& allowed_prefixes) {
    std::error_code ec;
    fs::create_directories(stage_dir, ec);
    ::chmod(stage_dir.c_str(), 0700);
    fs::path payload_dir = stage_dir / "payload";
    fs::create_directories(payload_dir, ec);

    archive* a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_tar(a);
    if (archive_read_open_filename(a, archive_path.c_str(), 65536) != ARCHIVE_OK) {
        std::string err = archive_error_string(a) ? archive_error_string(a) : "open failed";
        archive_read_free(a);
        throw ValidationError("cannot open archive " + archive_path.string() + ": " + err);
    }

    std::optional<std::string> meta_raw;
    std::optional<std::string> files_raw;
    std::optional<std::string> script_raw;
    std::map<std::string, FileEntry> extracted;
    int64_t total_bytes = 0;

    archive_entry* entry = nullptr;
    try {
        while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
            std::string raw_name = archive_entry_pathname(entry) ? archive_entry_pathname(entry) : "";
            while (raw_name.rfind("./", 0) == 0) raw_name.erase(0, 2);
            if (raw_name.empty()) continue;

            mode_t ftype = archive_entry_filetype(entry);
            if (archive_entry_hardlink(entry) != nullptr) {
                throw SecurityError("hardlinks are forbidden in .tpkg archives: " + raw_name);
            }

            if (raw_name == "METADATA.json") {
                if (ftype != AE_IFREG) throw SecurityError("METADATA.json must be regular file");
                meta_raw = read_archive_entry_string(a, MAX_META_BYTES);
                continue;
            }
            if (raw_name == "FILES.json") {
                if (ftype != AE_IFREG) throw SecurityError("FILES.json must be regular file");
                files_raw = read_archive_entry_string(a, MAX_META_BYTES);
                continue;
            }
            if (raw_name == "INSTALL") {
                if (ftype != AE_IFREG) throw SecurityError("INSTALL must be regular file");
                script_raw = read_archive_entry_string(a, MAX_META_BYTES);
                continue;
            }
            if (raw_name == "payload" || raw_name == "payload/") {
                archive_read_data_skip(a);
                continue;
            }
            if (raw_name.rfind("payload/", 0) != 0) {
                throw SecurityError("unexpected archive member outside payload/: " + raw_name);
            }

            std::string rel = safe_relpath(raw_name.substr(8));
            if (ftype == AE_IFDIR) {
                archive_read_data_skip(a);
                continue;
            }
            validate_allowed_path(rel, allowed_prefixes);
            if (extracted.count(rel)) {
                throw SecurityError("duplicate payload member: " + rel);
            }

            if (ftype == AE_IFLNK) {
                std::string target = archive_entry_symlink(entry) ? archive_entry_symlink(entry) : "";
                (void)resolve_symlink_target(rel, target);
                FileEntry fe;
                fe.path = rel;
                fe.type = "symlink";
                fe.mode = "0777";
                fe.target = target;
                extracted[rel] = std::move(fe);
                continue;
            }
            if (ftype != AE_IFREG) {
                throw SecurityError("unsupported special file type in payload: " + rel);
            }

            fs::path out_file = payload_dir / rel;
            fs::create_directories(out_file.parent_path(), ec);
            std::ofstream out(out_file, std::ios::binary | std::ios::trunc);
            if (!out) throw TransactionError("cannot stage file: " + out_file.string());

            char buf[65536];
            for (;;) {
                la_ssize_t n = archive_read_data(a, buf, sizeof(buf));
                if (n < 0) throw ValidationError(std::string("extract error: ") + archive_error_string(a));
                if (n == 0) break;
                total_bytes += n;
                if (total_bytes > MAX_ARCHIVE_BYTES) {
                    throw SecurityError("decompressed package exceeds 1 GiB ceiling");
                }
                out.write(buf, n);
            }
            out.close();

            uint32_t perm = static_cast<uint32_t>(archive_entry_perm(entry)) & 07777u;
            FileEntry fe;
            fe.path = rel;
            fe.type = "file";
            fe.mode = mode_to_string(perm);
            fe.sha256 = sha256_file(out_file);
            extracted[rel] = std::move(fe);
        }
    } catch (...) {
        archive_read_free(a);
        throw;
    }
    archive_read_free(a);

    if (!meta_raw.has_value() || !files_raw.has_value()) {
        throw ValidationError("package archive missing METADATA.json or FILES.json");
    }

    PackageMetadata meta = PackageMetadata::from_json(nlohmann::json::parse(*meta_raw));
    if (expected_name.has_value() && meta.name != *expected_name) {
        throw SecurityError("package name mismatch: expected '" + *expected_name + "', got '" + meta.name + "'");
    }
    if (expected_version.has_value() && meta.version != *expected_version) {
        throw SecurityError("package version mismatch: expected '" + *expected_version + "', got '" + meta.version + "'");
    }
    if (meta.installed_size > 0 && total_bytes > meta.installed_size + MAX_DECOMPRESS_SLACK) {
        throw SecurityError("decompression bomb check failed for " + meta.name);
    }
    if (script_raw.has_value()) {
        std::string actual_s = sha256_string(*script_raw);
        if (!meta.script_sha256.has_value() || actual_s != *meta.script_sha256) {
            throw SecurityError("INSTALL script SHA-256 mismatch for " + meta.name);
        }
    }

    auto files_j = nlohmann::json::parse(*files_raw);
    if (!files_j.is_array()) throw ValidationError("FILES.json must be a JSON array");
    std::set<std::string> setuid_allow(meta.setuid.begin(), meta.setuid.end());
    std::vector<FileEntry> declared_files;
    std::set<std::string> declared_set;

    for (const auto& item : files_j) {
        FileEntry fe = FileEntry::from_json(item);
        validate_allowed_path(fe.path, allowed_prefixes);
        uint32_t m = mode_from_string(fe.mode);
        if ((m & (S_ISUID | S_ISGID)) && !setuid_allow.count(fe.path)) {
            throw SecurityError("unauthorized setuid/setgid bit on " + fe.path);
        }
        auto it = extracted.find(fe.path);
        if (it == extracted.end()) {
            throw ValidationError("declared file missing from payload: " + fe.path);
        }
        if (it->second.type != fe.type) {
            throw ValidationError("file type mismatch for " + fe.path);
        }
        if (fe.type == "file" && it->second.sha256 != fe.sha256) {
            throw SecurityError("payload SHA-256 mismatch for " + fe.path);
        }
        if (fe.type == "symlink" && it->second.target != fe.target) {
            throw SecurityError("symlink target mismatch for " + fe.path);
        }
        declared_set.insert(fe.path);
        declared_files.push_back(std::move(fe));
    }

    if (declared_set.size() != extracted.size()) {
        throw SecurityError("undeclared files present in package payload");
    }

    return StagedPackage{
        std::move(meta),
        std::move(declared_files),
        payload_dir,
        std::move(script_raw),
    };
}

TransactionResult execute_transaction(
    const Config& config,
    const std::vector<RepoConfig>& repos,
    Database& db,
    const TransactionPlan& plan,
    bool offline,
    bool run_scripts) {
    TransactionResult result;
    result.tx_id = generate_tx_id();
    if (plan.empty()) return result;

    FileLock lock(config.paths.lock_file());

    fs::path txn_dir = config.paths.transactions_dir() / result.tx_id;
    fs::path stage_root = txn_dir / "stage";
    fs::path backup_root = txn_dir / "backup";
    std::error_code ec;
    fs::create_directories(stage_root, ec);
    fs::create_directories(backup_root, ec);

    std::vector<StagedPackage> staged_list;
    std::set<std::string> replacing_set(plan.removes.begin(), plan.removes.end());
    for (const auto& pi : plan.installs) replacing_set.insert(pi.package.metadata.name);

    try {
        // 1. Download & quarantine-stage every package
        for (std::size_t i = 0; i < plan.installs.size(); ++i) {
            const auto& pi = plan.installs[i];
            fs::path archive_path = pi.local_archive.has_value()
                                        ? *pi.local_archive
                                        : download_package(config, repos, pi.package, offline);
            auto sp = inspect_and_stage_tpkg(
                archive_path,
                stage_root / pi.package.metadata.name,
                pi.package.metadata.name,
                pi.package.metadata.version,
                config.allowed_prefixes);

            std::vector<std::string> fpaths;
            fpaths.reserve(sp.files.size());
            for (const auto& f : sp.files) fpaths.push_back(f.path);
            auto conflicts = db.find_conflicts(sp.metadata.name, fpaths, replacing_set);
            if (!conflicts.empty()) {
                auto it = conflicts.begin();
                throw DatabaseError("file conflict: '/" + it->first + "' is owned by '" + it->second + "'");
            }
            staged_list.push_back(std::move(sp));
        }

        // 2. Collect and backup every path that will be touched
        std::set<std::string> paths_to_backup;
        for (const auto& rem_name : plan.removes) {
            if (const auto* inst = db.get(rem_name)) {
                for (const auto& f : inst->files) {
                    paths_to_backup.insert(f.path);
                    paths_to_backup.insert(f.path + ".pacsave");
                }
            }
        }
        for (const auto& sp : staged_list) {
            if (const auto* old = db.get(sp.metadata.name)) {
                for (const auto& f : old->files) paths_to_backup.insert(f.path);
            }
            std::set<std::string> bk_set(sp.metadata.backup.begin(), sp.metadata.backup.end());
            for (const auto& f : sp.files) {
                paths_to_backup.insert(f.path);
                if (bk_set.count(f.path)) paths_to_backup.insert(f.path + ".pacnew");
            }
        }

        std::map<std::string, BackupRecord> backups;
        for (const auto& rel : paths_to_backup) {
            fs::path live = config.paths.map(rel);
            BackupRecord rec;
            rec.relpath = rel;
            struct stat st{};
            if (::lstat(live.c_str(), &st) == 0) {
                rec.existed = true;
                if (S_ISLNK(st.st_mode)) {
                    rec.is_symlink = true;
                    rec.symlink_target = fs::read_symlink(live).string();
                } else if (S_ISREG(st.st_mode)) {
                    rec.mode = static_cast<uint32_t>(st.st_mode & 07777u);
                    rec.backup_file = backup_root / rel;
                    fs::create_directories(rec.backup_file.parent_path(), ec);
                    fs::copy_file(live, rec.backup_file, fs::copy_options::overwrite_existing);
                }
            }
            backups[rel] = std::move(rec);
        }

        Database db_backup = db;
        std::vector<std::tuple<std::string, std::string, std::string>> audit_events;

        auto rollback_all = [&]() {
            for (const auto& [rel, rec] : backups) {
                fs::path live = config.paths.map(rel);
                std::error_code rec_ec;
                if (!rec.existed) {
                    fs::remove(live, rec_ec);
                    remove_empty_parents(live, config.paths.root);
                } else if (rec.is_symlink) {
                    install_symlink_atomic(rec.symlink_target, live);
                } else if (!rec.backup_file.empty() && fs::exists(rec.backup_file, rec_ec)) {
                    install_file_atomic(rec.backup_file, live, rec.mode);
                }
            }
            db = db_backup;
            try { save_db(config.paths, db); } catch (...) {}
        };

        try {
            // 3. Apply removals
            for (const auto& rem_name : plan.removes) {
                const auto* inst = db.get(rem_name);
                if (!inst) continue;
                std::set<std::string> bk(inst->backup.begin(), inst->backup.end());
                std::string old_ver = inst->version;
                for (const auto& f : inst->files) {
                    fs::path live = config.paths.map(f.path);
                    if (!fs::exists(live, ec) && !fs::is_symlink(live, ec)) continue;
                    if (f.type == "file" && bk.count(f.path) && f.sha256.has_value()) {
                        if (sha256_file(live) != *f.sha256) {
                            fs::path pacsave = live;
                            pacsave += ".pacsave";
                            fs::rename(live, pacsave, ec);
                            result.notices.push_back("saved modified config as " + pacsave.string());
                            continue;
                        }
                    }
                    fs::remove(live, ec);
                    remove_empty_parents(live, config.paths.root);
                }
                db.remove(rem_name);
                result.removed.push_back(rem_name);
                audit_events.emplace_back("REMOVE", rem_name, old_ver);
            }

            // 4. Apply installs / upgrades
            for (std::size_t i = 0; i < staged_list.size(); ++i) {
                const auto& sp = staged_list[i];
                const auto& pi = plan.installs[i];
                const std::string& name = sp.metadata.name;

                std::map<std::string, FileEntry> old_files;
                if (const auto* old_pkg = db.get(name)) {
                    for (const auto& f : old_pkg->files) old_files[f.path] = f;
                }
                std::set<std::string> new_paths;
                for (const auto& f : sp.files) new_paths.insert(f.path);
                std::set<std::string> bk(sp.metadata.backup.begin(), sp.metadata.backup.end());

                // Commit new files
                for (const auto& f : sp.files) {
                    fs::path live = config.paths.map(f.path);
                    if (f.type == "symlink") {
                        install_symlink_atomic(f.target.value_or(""), live);
                    } else {
                        fs::path staged_file = sp.payload_dir / f.path;
                        uint32_t perm = mode_from_string(f.mode);
                        bool write_pacnew = false;
                        if (bk.count(f.path) && fs::exists(live, ec) && fs::is_regular_file(live, ec)) {
                            std::string live_sha = sha256_file(live);
                            auto oit = old_files.find(f.path);
                            bool user_modified = (oit == old_files.end()) ||
                                                 (oit->second.sha256.has_value() && live_sha != *oit->second.sha256);
                            if (user_modified && f.sha256.has_value() && live_sha != *f.sha256) {
                                write_pacnew = true;
                            }
                        }
                        if (write_pacnew) {
                            fs::path pacnew = live;
                            pacnew += ".pacnew";
                            install_file_atomic(staged_file, pacnew, perm);
                            result.notices.push_back("installed new default config as " + pacnew.string());
                        } else {
                            install_file_atomic(staged_file, live, perm);
                        }
                    }
                }

                // Remove obsolete files from previous version of this package
                for (const auto& [old_path, _] : old_files) {
                    if (!new_paths.count(old_path)) {
                        fs::path live = config.paths.map(old_path);
                        fs::remove(live, ec);
                        remove_empty_parents(live, config.paths.root);
                    }
                }

                InstalledPackage inst;
                inst.name = name;
                inst.version = sp.metadata.version;
                inst.arch = sp.metadata.arch;
                inst.repo = pi.package.repo;
                inst.reason = pi.reason;
                inst.installed_at = now_iso();
                inst.files = sp.files;
                inst.backup = sp.metadata.backup;
                db.put(inst);

                result.installed.push_back(name);
                std::string detail = pi.old_version.has_value()
                                         ? (*pi.old_version + " -> " + sp.metadata.version)
                                         : sp.metadata.version;
                std::string act = to_lower(pi.action);
                std::transform(act.begin(), act.end(), act.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
                audit_events.emplace_back(act, name, detail);

                // Optional INSTALL scriptlet (only on real root unless --run-scripts)
                if (sp.install_script.has_value() && (config.paths.root == "/" || run_scripts)) {
                    fs::path script_path = stage_root / name / "INSTALL";
                    atomic_write_bytes(script_path, *sp.install_script, 0755);
                    std::string hook = pi.old_version.has_value() ? "post_upgrade" : "post_install";
                    std::vector<std::string> argv = {"/bin/sh", "-c",
                                                     ". \"" + script_path.string() + "\"; if command -v " + hook +
                                                         " >/dev/null 2>&1; then " + hook + " \"$1\" \"$2\"; fi",
                                                     "titanpkg-install", sp.metadata.version,
                                                     pi.old_version.value_or("")};
                    (void)run_process(argv);
                }
            }

            // 5. Commit database & hash-chained audit log
            save_db(config.paths, db);
            try {
                append_audit_log(config.paths.log_file(), result.tx_id, audit_events);
            } catch (...) {
                // Non-fatal if /var/log is read-only in a sandboxed root
            }
        } catch (...) {
            rollback_all();
            throw;
        }
    } catch (...) {
        fs::remove_all(txn_dir, ec);
        throw;
    }

    fs::remove_all(txn_dir, ec);
    return result;
}

std::vector<VerifyIssue> verify_installed(
    const Paths& paths,
    const Database& db,
    const std::vector<std::string>& packages) {
    std::vector<std::string> targets = packages;
    if (targets.empty()) {
        for (const auto& [name, _] : db.packages) targets.push_back(name);
    }
    std::vector<VerifyIssue> issues;
    for (const auto& name : targets) {
        const auto* pkg = db.get(name);
        if (!pkg) {
            issues.push_back({name, "", "missing", "package not installed"});
            continue;
        }
        std::set<std::string> bk(pkg->backup.begin(), pkg->backup.end());
        for (const auto& f : pkg->files) {
            fs::path live = paths.map(f.path);
            struct stat st{};
            if (::lstat(live.c_str(), &st) != 0) {
                issues.push_back({name, "/" + f.path, "missing", "file missing on disk"});
                continue;
            }
            if (f.type == "symlink") {
                if (!S_ISLNK(st.st_mode)) {
                    issues.push_back({name, "/" + f.path, "type", "expected symlink"});
                } else {
                    std::string actual_t = fs::read_symlink(live).string();
                    if (actual_t != f.target.value_or("")) {
                        issues.push_back({name, "/" + f.path, "target",
                                          "expected -> " + f.target.value_or("") + ", got -> " + actual_t});
                    }
                }
            } else {
                if (!S_ISREG(st.st_mode)) {
                    issues.push_back({name, "/" + f.path, "type", "expected regular file"});
                    continue;
                }
                uint32_t expected_mode = mode_from_string(f.mode);
                uint32_t actual_mode = static_cast<uint32_t>(st.st_mode & 07777u);
                if (actual_mode != expected_mode) {
                    issues.push_back({name, "/" + f.path, "mode",
                                      "expected " + f.mode + ", got " + mode_to_string(actual_mode)});
                }
                if (!bk.count(f.path) && f.sha256.has_value()) {
                    std::string actual_sha = sha256_file(live);
                    if (actual_sha != *f.sha256) {
                        issues.push_back({name, "/" + f.path, "sha256", "checksum mismatch"});
                    }
                }
            }
        }
    }
    return issues;
}

AuditLogResult read_and_verify_audit_log(const fs::path& log_path) {
    AuditLogResult res;
    if (!fs::exists(log_path)) return res;

    static const std::regex kLineRe(
        R"(^\[([^\]]+)\] \[TPAC\] \[tx=([^\]]+)\] ([A-Z_]+) (\S+) \((.*)\) \[chain=([0-9a-f]{64})\]$)");
    std::ifstream in(log_path);
    std::string line;
    std::string prev_hash = GENESIS_CHAIN_HASH;
    int line_no = 0;

    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty()) continue;
        ++line_no;
        std::smatch m;
        if (!std::regex_match(line, m, kLineRe)) {
            res.valid = false;
            res.error = "malformed audit log line " + std::to_string(line_no);
            break;
        }
        AuditEntry e;
        e.line_no = line_no;
        e.timestamp = m[1].str();
        e.tx_id = m[2].str();
        e.action = m[3].str();
        e.package = m[4].str();
        e.detail = m[5].str();
        e.chain_hash = m[6].str();

        std::string expected = compute_audit_chain(prev_hash, e.timestamp, e.tx_id, e.action, e.package, e.detail);
        if (e.chain_hash != expected) {
            res.valid = false;
            res.error = "audit hash chain broken at line " + std::to_string(line_no);
            res.entries.push_back(std::move(e));
            break;
        }
        prev_hash = e.chain_hash;
        res.entries.push_back(std::move(e));
    }
    return res;
}

void append_audit_log(
    const fs::path& log_path,
    const std::string& tx_id,
    const std::vector<std::tuple<std::string, std::string, std::string>>& events) {
    if (events.empty()) return;
    std::error_code ec;
    if (log_path.has_parent_path()) fs::create_directories(log_path.parent_path(), ec);

    std::string prev_hash = GENESIS_CHAIN_HASH;
    int line_no = 0;
    if (fs::exists(log_path)) {
        auto existing = read_and_verify_audit_log(log_path);
        line_no = static_cast<int>(existing.entries.size());
        if (!existing.entries.empty()) {
            prev_hash = existing.entries.back().chain_hash;
        }
    }

    std::string ts = now_iso();
    std::ofstream out(log_path, std::ios::app);
    if (!out) return;
    for (const auto& [action, pkg, detail] : events) {
        ++line_no;
        std::string chain = compute_audit_chain(prev_hash, ts, tx_id, action, pkg, detail);
        AuditEntry e{line_no, ts, tx_id, action, pkg, detail, chain};
        out << e.format_line() << "\n";
        prev_hash = chain;
    }
}

}  // namespace titanpkg
