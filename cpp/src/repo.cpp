#include "../include/titanpkg/repo.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

#include <curl/curl.h>

#include "../include/titanpkg/util.hpp"
#include "../include/titanpkg/vercmp.hpp"

namespace fs = std::filesystem;

namespace titanpkg {

namespace {

constexpr size_t MAX_INDEX_BYTES = 32ULL * 1024 * 1024;
constexpr size_t MAX_SIG_BYTES = 64ULL * 1024;
constexpr size_t MAX_PKG_BYTES = 512ULL * 1024 * 1024;

struct CurlGlobal {
    CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobal() { curl_global_cleanup(); }
};

void ensure_curl_init() {
    static CurlGlobal g;
    (void)g;
}

struct MemBuffer {
    std::string data;
    size_t max_bytes = 0;
    bool overflow = false;
};

size_t write_mem_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* buf = static_cast<MemBuffer*>(userdata);
    if (buf->data.size() + total > buf->max_bytes) {
        buf->overflow = true;
        return 0;
    }
    buf->data.append(static_cast<const char*>(ptr), total);
    return total;
}

struct FileSink {
    std::ofstream* stream = nullptr;
    size_t written = 0;
    size_t max_bytes = 0;
    bool overflow = false;
};

size_t write_file_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t total = size * nmemb;
    auto* sink = static_cast<FileSink*>(userdata);
    if (sink->written + total > sink->max_bytes) {
        sink->overflow = true;
        return 0;
    }
    sink->stream->write(static_cast<const char*>(ptr), static_cast<std::streamsize>(total));
    if (!(*sink->stream)) return 0;
    sink->written += total;
    return total;
}

std::vector<std::pair<std::string, std::string>> clean_gpg_env() {
    return {{"LANG", "C"}, {"LC_ALL", "C"}};
}

}  // namespace

Keyring::Keyring(const Paths& paths)
    : paths_(paths), homedir_(paths.config_dir / ".gnupg") {}

void Keyring::prepare_homedir() const {
    std::error_code ec;
    fs::create_directories(paths_.keyring_path.parent_path(), ec);
    fs::create_directories(homedir_, ec);
    ::chmod(homedir_.c_str(), 0700);
}

std::vector<std::string> Keyring::base_cmd() const {
    auto gpg = find_executable("gpg");
    if (!gpg.has_value()) {
        throw SecurityError("gpg binary not found in PATH; cannot verify signatures");
    }
    return {
        *gpg,
        "--batch",
        "--no-tty",
        "--homedir",
        homedir_.string(),
        "--no-default-keyring",
        "--keyring",
        paths_.keyring_path.string(),
    };
}

bool Keyring::has_keys() const {
    std::error_code ec;
    if (!fs::exists(paths_.keyring_path, ec) || fs::file_size(paths_.keyring_path, ec) == 0) {
        return false;
    }
    try {
        return !list_keys().empty();
    } catch (...) {
        return false;
    }
}

std::vector<KeyInfo> Keyring::list_keys() const {
    std::error_code ec;
    if (!fs::exists(paths_.keyring_path, ec) || fs::file_size(paths_.keyring_path, ec) == 0) {
        return {};
    }
    prepare_homedir();
    auto cmd = base_cmd();
    cmd.push_back("--with-colons");
    cmd.push_back("--list-keys");
    auto res = run_process(cmd, clean_gpg_env());
    if (res.exit_code != 0) {
        throw SecurityError("gpg --list-keys failed: " + trim(res.stderr_str));
    }

    std::vector<KeyInfo> out;
    std::istringstream iss(res.stdout_str);
    std::string line;
    KeyInfo current;
    bool in_pub = false;
    while (std::getline(iss, line)) {
        std::vector<std::string> fields;
        std::size_t start = 0;
        while (start <= line.size()) {
            std::size_t c = line.find(':', start);
            fields.push_back(c == std::string::npos ? line.substr(start) : line.substr(start, c - start));
            if (c == std::string::npos) break;
            start = c + 1;
        }
        if (fields.empty()) continue;
        if (fields[0] == "pub") {
            if (in_pub && !current.fingerprint.empty()) out.push_back(current);
            current = KeyInfo{};
            if (fields.size() > 5) current.created = fields[5];
            in_pub = true;
        } else if (fields[0] == "fpr" && in_pub && current.fingerprint.empty() && fields.size() > 9) {
            current.fingerprint = fields[9];
        } else if (fields[0] == "uid" && in_pub && current.uid.empty() && fields.size() > 9) {
            current.uid = fields[9];
        }
    }
    if (in_pub && !current.fingerprint.empty()) out.push_back(current);
    return out;
}

std::vector<KeyInfo> Keyring::import_key(const fs::path& key_file) const {
    if (!fs::exists(key_file) || !fs::is_regular_file(key_file)) {
        throw SecurityError("key file not found: " + key_file.string());
    }
    prepare_homedir();
    auto cmd = base_cmd();
    cmd.push_back("--import");
    cmd.push_back(key_file.string());
    auto res = run_process(cmd, clean_gpg_env());
    if (res.exit_code != 0) {
        throw SecurityError("failed to import key " + key_file.string() + ": " + trim(res.stderr_str));
    }
    if (fs::exists(paths_.keyring_path)) {
        ::chmod(paths_.keyring_path.c_str(), 0644);
    }
    return list_keys();
}

void Keyring::remove_key(const std::string& fingerprint) const {
    prepare_homedir();
    auto cmd = base_cmd();
    cmd.push_back("--yes");
    cmd.push_back("--delete-keys");
    cmd.push_back(fingerprint);
    auto res = run_process(cmd, clean_gpg_env());
    if (res.exit_code != 0) {
        throw SecurityError("failed to remove key " + fingerprint + ": " + trim(res.stderr_str));
    }
}

void Keyring::verify_detached(const fs::path& data_path, const fs::path& sig_path) const {
    if (!has_keys()) {
        throw SecurityError("no trusted GPG keys in " + paths_.keyring_path.string() +
                            " (import a key with 'tpac key import <file>')");
    }
    prepare_homedir();
    auto cmd = base_cmd();
    cmd.push_back("--status-fd");
    cmd.push_back("1");
    cmd.push_back("--verify");
    cmd.push_back(sig_path.string());
    cmd.push_back(data_path.string());
    auto res = run_process(cmd, clean_gpg_env());
    bool good = res.stdout_str.find("[GNUPG:] GOODSIG") != std::string::npos ||
                res.stdout_str.find("[GNUPG:] VALIDSIG") != std::string::npos;
    if (res.exit_code != 0 || !good) {
        throw SecurityError("GPG signature verification failed for " + data_path.filename().string() +
                            ": " + trim(res.stderr_str));
    }
}

std::string fetch_url_bytes(const std::string& url, double timeout_sec, size_t max_bytes) {
    if (url.rfind("file://", 0) == 0) {
        fs::path local(url.substr(7));
        std::error_code ec;
        if (!fs::exists(local, ec) || !fs::is_regular_file(local, ec)) {
            throw RepositoryError("local file not found: " + url);
        }
        auto sz = fs::file_size(local, ec);
        if (sz > max_bytes) throw SecurityError("file exceeds maximum allowed size: " + url);
        std::ifstream in(local, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return data;
    }
    ensure_curl_init();
    CURL* curl = curl_easy_init();
    if (!curl) throw RepositoryError("curl_easy_init() failed");
    MemBuffer buf;
    buf.max_bytes = max_bytes;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(timeout_sec));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (buf.overflow) throw SecurityError("response exceeded size limit for " + url);
    if (rc != CURLE_OK) {
        throw RepositoryError("failed to fetch " + url + ": " + curl_easy_strerror(rc) +
                              (http_code > 0 ? (" (HTTP " + std::to_string(http_code) + ")") : ""));
    }
    return buf.data;
}

void download_url_to_file(const std::string& url, const fs::path& dest,
                          double timeout_sec, size_t max_bytes) {
    if (dest.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(dest.parent_path(), ec);
    }
    if (url.rfind("file://", 0) == 0) {
        fs::path local(url.substr(7));
        std::error_code ec;
        if (!fs::exists(local, ec) || !fs::is_regular_file(local, ec)) {
            throw RepositoryError("local file not found: " + url);
        }
        if (fs::file_size(local, ec) > max_bytes) {
            throw SecurityError("package file exceeds maximum size: " + url);
        }
        fs::path tmp = dest;
        tmp += ".part";
        fs::copy_file(local, tmp, fs::copy_options::overwrite_existing);
        fs::rename(tmp, dest);
        return;
    }

    ensure_curl_init();
    CURL* curl = curl_easy_init();
    if (!curl) throw RepositoryError("curl_easy_init() failed");
    fs::path tmp = dest;
    tmp += ".part";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
        curl_easy_cleanup(curl);
        throw RepositoryError("cannot open temp download path: " + tmp.string());
    }
    FileSink sink{&out, 0, max_bytes, false};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(timeout_sec));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);
    out.close();

    if (sink.overflow || rc != CURLE_OK) {
        std::error_code ec;
        fs::remove(tmp, ec);
        if (sink.overflow) throw SecurityError("download exceeded size limit: " + url);
        throw RepositoryError("failed to download " + url + ": " + curl_easy_strerror(rc) +
                              (http_code > 0 ? (" (HTTP " + std::to_string(http_code) + ")") : ""));
    }
    fs::rename(tmp, dest);
}

fs::path cached_index_path(const Paths& paths, const std::string& repo_name) {
    return paths.index_cache_dir() / ("index-" + repo_name + ".json");
}

fs::path cached_index_sig_path(const Paths& paths, const std::string& repo_name) {
    return paths.index_cache_dir() / ("index-" + repo_name + ".json.sig");
}

RepositoryIndex sync_repo(const Config& config, const RepoConfig& repo) {
    if (repo.servers.empty()) {
        throw RepositoryError("repository '" + repo.name + "' has no configured servers");
    }
    std::string last_err;
    std::string index_bytes;
    std::optional<std::string> sig_bytes;

    for (const auto& base : repo.servers) {
        try {
            index_bytes = fetch_url_bytes(base + "/titanpkg.db.json", config.timeout, MAX_INDEX_BYTES);
            if (repo.siglevel != "none") {
                try {
                    sig_bytes = fetch_url_bytes(base + "/titanpkg.db.json.sig", config.timeout, MAX_SIG_BYTES);
                } catch (const RepositoryError& e) {
                    if (repo.siglevel == "required") {
                        throw SecurityError("missing signature for repo '" + repo.name + "': " + e.what());
                    }
                    sig_bytes = std::nullopt;
                }
            }
            last_err.clear();
            break;
        } catch (const TitanError& e) {
            last_err = e.what();
        }
    }
    if (!last_err.empty()) throw RepositoryError(last_err);

    // Stage and verify signature before committing to cache
    std::error_code ec;
    fs::create_directories(config.paths.index_cache_dir(), ec);
    fs::path idx_dst = cached_index_path(config.paths, repo.name);
    fs::path sig_dst = cached_index_sig_path(config.paths, repo.name);
    fs::path tmp_idx = idx_dst;
    tmp_idx += ".staging";
    fs::path tmp_sig = sig_dst;
    tmp_sig += ".staging";

    atomic_write_bytes(tmp_idx, index_bytes, 0644);
    if (sig_bytes.has_value()) {
        atomic_write_bytes(tmp_sig, *sig_bytes, 0644);
        Keyring kr(config.paths);
        try {
            kr.verify_detached(tmp_idx, tmp_sig);
        } catch (...) {
            fs::remove(tmp_idx, ec);
            fs::remove(tmp_sig, ec);
            throw;
        }
    } else if (repo.siglevel == "required") {
        fs::remove(tmp_idx, ec);
        throw SecurityError("signature required for repository '" + repo.name + "'");
    }

    nlohmann::json parsed_j;
    try {
        parsed_j = nlohmann::json::parse(index_bytes);
    } catch (const std::exception& e) {
        fs::remove(tmp_idx, ec);
        fs::remove(tmp_sig, ec);
        throw ValidationError("invalid JSON in repo index '" + repo.name + "': " + e.what());
    }
    RepositoryIndex idx = RepositoryIndex::from_json(parsed_j, repo.name, config.arch);

    // Anti-replay: reject older index generated timestamps than currently cached
    if (fs::exists(idx_dst, ec)) {
        try {
            auto old_j = read_json_file(idx_dst, "cached index");
            std::string old_gen = old_j.value("generated", std::string(""));
            if (!old_gen.empty() && !idx.generated.empty() && idx.generated < old_gen) {
                fs::remove(tmp_idx, ec);
                fs::remove(tmp_sig, ec);
                throw SecurityError("replay detected for repo '" + repo.name + "': index timestamp " +
                                    idx.generated + " is older than cached " + old_gen);
            }
        } catch (const SecurityError&) {
            throw;
        } catch (...) {
        }
    }

    fs::rename(tmp_idx, idx_dst);
    if (sig_bytes.has_value()) {
        fs::rename(tmp_sig, sig_dst);
    }
    return idx;
}

const RepoPackageSeries* MergedCatalog::get(const std::string& name) const {
    auto it = packages.find(name);
    return it == packages.end() ? nullptr : &it->second;
}

const AvailablePackage* MergedCatalog::get_latest(const std::string& name) const {
    const auto* s = get(name);
    return s ? &s->get_latest() : nullptr;
}

const AvailablePackage* MergedCatalog::get_version(const std::string& name, const std::string& version) const {
    const auto* s = get(name);
    return s ? s->get_version(version) : nullptr;
}

std::vector<const AvailablePackage*> MergedCatalog::find_providers(const Dependency& dep) const {
    std::vector<const AvailablePackage*> out;
    if (const auto* direct = get_latest(dep.name)) {
        if (dep.matches(direct->metadata.version)) {
            out.push_back(direct);
        }
    }
    for (const auto& [name, series] : packages) {
        if (name == dep.name) continue;
        const auto& latest = series.get_latest();
        for (const auto& p : latest.metadata.all_provides()) {
            if (dep.satisfied_by(p)) {
                out.push_back(&latest);
                break;
            }
        }
    }
    return out;
}

MergedCatalog load_catalog(const Config& config, const std::vector<RepoConfig>& repos) {
    MergedCatalog cat;
    for (const auto& r : enabled_repos(repos)) {
        fs::path idx_path = cached_index_path(config.paths, r.name);
        if (!fs::exists(idx_path)) continue;
        auto j = read_json_file(idx_path, "cached repo index");
        auto idx = RepositoryIndex::from_json(j, r.name, config.arch);
        cat.repo_generated[r.name] = idx.generated;
        for (auto& [pkg_name, series] : idx.packages) {
            auto it = cat.packages.find(pkg_name);
            if (it == cat.packages.end()) {
                cat.packages[pkg_name] = std::move(series);
            } else {
                for (auto& [ver, rec] : series.versions) {
                    if (it->second.versions.find(ver) == it->second.versions.end()) {
                        it->second.versions[ver] = std::move(rec);
                    }
                }
                if (vercmp(series.latest, it->second.latest) > 0) {
                    it->second.latest = series.latest;
                }
            }
        }
    }
    return cat;
}

fs::path download_package(
    const Config& config,
    const std::vector<RepoConfig>& repos,
    const AvailablePackage& pkg,
    bool offline) {
    fs::path dest = config.paths.package_cache_dir() / pkg.filename;
    if (fs::exists(dest)) {
        if (sha256_file(dest) == pkg.sha256) {
            return dest;
        }
        std::error_code ec;
        fs::remove(dest, ec);
    }
    if (offline) {
        throw RepositoryError("package not in offline cache: " + pkg.filename);
    }

    const RepoConfig* repo = nullptr;
    for (const auto& r : repos) {
        if (r.name == pkg.repo) {
            repo = &r;
            break;
        }
    }
    if (!repo || repo->servers.empty()) {
        throw RepositoryError("no server configured for repository '" + pkg.repo + "'");
    }

    std::string last_err;
    for (const auto& base : repo->servers) {
        try {
            std::string url = base + "/" + pkg.file_relpath;
            download_url_to_file(url, dest, config.timeout, MAX_PKG_BYTES);
            std::string actual = sha256_file(dest);
            if (actual != pkg.sha256) {
                std::error_code ec;
                fs::remove(dest, ec);
                throw SecurityError("SHA-256 mismatch for " + pkg.filename +
                                    " (expected " + pkg.sha256 + ", got " + actual + ")");
            }
            if (repo->siglevel != "none") {
                fs::path sig_dest = dest;
                sig_dest += ".sig";
                try {
                    download_url_to_file(url + ".sig", sig_dest, config.timeout, MAX_SIG_BYTES);
                    Keyring kr(config.paths);
                    kr.verify_detached(dest, sig_dest);
                } catch (const RepositoryError&) {
                    // Index signature already binds package SHA-256; detached .tpkg.sig is optional if index is signed
                }
            }
            return dest;
        } catch (const SecurityError&) {
            throw;
        } catch (const TitanError& e) {
            last_err = e.what();
        }
    }
    throw RepositoryError("failed to download " + pkg.filename + ": " + last_err);
}

}  // namespace titanpkg
