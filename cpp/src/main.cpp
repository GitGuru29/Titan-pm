#include <algorithm>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../include/titanpkg/config.hpp"
#include "../include/titanpkg/db.hpp"
#include "../include/titanpkg/models.hpp"
#include "../include/titanpkg/repo.hpp"
#include "../include/titanpkg/resolver.hpp"
#include "../include/titanpkg/transaction.hpp"
#include "../include/titanpkg/tui.hpp"
#include "../include/titanpkg/util.hpp"
#include "../include/titanpkg/vercmp.hpp"

namespace fs = std::filesystem;
using namespace titanpkg;

namespace {

struct CliOptions {
    std::string root = "/";
    std::optional<std::string> config_path;
    bool noconfirm = false;
    bool needed = false;
    bool dry_run = false;
    bool offline = false;
    bool json_output = false;
    bool run_scripts = false;
    bool verbose = false;
    bool sync_first = false;
    bool recursive_remove = false;
    bool clean_all = false;
    std::string command;
    std::vector<std::string> positional;
};

void print_help() {
    std::cout <<
R"(titanpkg / tpac — Native C++20 package manager for ArchTitan OS

Arch pacman-style operations:
  sudo tpac -Syu [pkg...]      synchronize repositories and upgrade all subsystems
  sudo tpac -S <pkg...>        install (or reinstall) packages
  sudo tpac -Sy                synchronize repository databases only
  sudo tpac -Su [pkg...]       upgrade installed subsystems
  sudo tpac -U <file.tpkg...>  install local .tpkg package archive(s)
  tpac -Ss <query>             search repositories for matching packages
  tpac -Si <pkg>               display repository package information
  tpac -Sl                     list all available packages in repositories
  sudo tpac -Sc / -Scc         clean old (-Sc) or all (-Scc) cached packages
  sudo tpac -R <pkg...>        remove installed packages
  sudo tpac -Rns <pkg...>      remove packages and orphaned dependencies
  tpac -Q                      list installed packages
  tpac -Qu                     list upgradable packages
  tpac -Qi <pkg>               display installed package information
  tpac -Ql <pkg>               list files owned by an installed package
  tpac -Qo <path>              query which package owns a filesystem path
  tpac -Qk [pkg...]            verify installed files against SHA-256 hashes
  tpac -Qs <query>             search installed packages
  tpac -Qdt                    list orphaned dependency packages
  tpac -Qh / tpac history      view and verify hash-chained transaction audit log
  tpac tui / tpac-tui          launch interactive ncurses terminal UI

Word subcommands:
  update, upgrade, install, reinstall, remove, autoremove, list, search, info,
  files, owns, verify, rollback, history, clean, doctor, key, tui, self-check

Global options:
  --root PATH     operate on an alternate root directory
  --config PATH   override path to titanpkg.json
  --noconfirm,-y  assume yes for prompts
  --needed        do not reinstall up-to-date targets
  --dry-run,-p    show plan without mutating disk
  --offline       use cached indexes and packages only
  --json          emit machine-readable JSON output
  --run-scripts   execute INSTALL scriptlets even when --root != /
  --version,-V    print version and exit
)";
}

bool confirm_proceed(const CliOptions& opts) {
    if (opts.noconfirm || opts.json_output) return true;
    std::cout << ":: Proceed with installation? [Y/n] " << std::flush;
    std::string ans;
    if (!std::getline(std::cin, ans)) return false;
    ans = to_lower(trim(ans));
    return ans.empty() || ans == "y" || ans == "yes";
}

void print_plan(const TransactionPlan& plan) {
    if (!plan.removes.empty()) {
        std::cout << "Packages to remove (" << plan.removes.size() << "):";
        for (const auto& r : plan.removes) std::cout << " " << r;
        std::cout << "\n";
    }
    if (!plan.installs.empty()) {
        int64_t dl_total = 0;
        int64_t inst_total = 0;
        std::cout << "Packages (" << plan.installs.size() << "):\n";
        for (const auto& pi : plan.installs) {
            std::cout << "  " << pi.package.metadata.name << " ";
            if (pi.old_version.has_value()) {
                std::cout << *pi.old_version << " -> " << pi.package.metadata.version;
            } else {
                std::cout << pi.package.metadata.version;
            }
            std::cout << " [" << pi.action << "]\n";
            dl_total += pi.package.size;
            inst_total += pi.package.metadata.installed_size;
        }
        if (dl_total > 0) std::cout << "Total Download Size:  " << format_size(dl_total) << "\n";
        if (inst_total > 0) std::cout << "Total Installed Size: " << format_size(inst_total) << "\n";
    }
}

CliOptions parse_args(int argc, char** argv) {
    CliOptions opts;
    std::string prog = (argc > 0 && argv[0]) ? fs::path(argv[0]).filename().string() : "titanpkg";
    if (prog == "tpac-tui") {
        opts.command = "tui";
    }

    std::vector<std::string> raw;
    for (int i = 1; i < argc; ++i) raw.emplace_back(argv[i]);

    for (std::size_t i = 0; i < raw.size(); ++i) {
        const std::string& a = raw[i];
        if (a == "--help" || a == "-h") {
            print_help();
            std::exit(0);
        } else if (a == "--version" || a == "-V") {
            std::cout << "titanpkg " << VERSION << "\n";
            std::exit(0);
        } else if (a == "--root") {
            if (i + 1 >= raw.size()) throw UsageError("--root requires a path");
            opts.root = raw[++i];
        } else if (a.rfind("--root=", 0) == 0) {
            opts.root = a.substr(7);
        } else if (a == "--config") {
            if (i + 1 >= raw.size()) throw UsageError("--config requires a path");
            opts.config_path = raw[++i];
        } else if (a.rfind("--config=", 0) == 0) {
            opts.config_path = a.substr(9);
        } else if (a == "--noconfirm" || a == "-y" || a == "--yes") {
            opts.noconfirm = true;
        } else if (a == "--needed") {
            opts.needed = true;
        } else if (a == "--dry-run" || a == "-p" || a == "--print") {
            opts.dry_run = true;
        } else if (a == "--offline") {
            opts.offline = true;
        } else if (a == "--json") {
            opts.json_output = true;
        } else if (a == "--run-scripts") {
            opts.run_scripts = true;
        } else if (a == "--verbose" || a == "-v") {
            opts.verbose = true;
        } else if (a == "--sync") {
            opts.sync_first = true;
        } else if (a == "--all") {
            opts.clean_all = true;
        } else if (a.size() >= 2 && a[0] == '-' && a[1] != '-' && opts.command.empty()) {
            // Pacman short operation flags (-Syu, -S, -Sy, -Su, -Ss, -Si, -Sl, -Sc, -Scc, -R, -Rns, -Q*, -U)
            char op = a[1];
            std::string sub = a.substr(2);
            if (op == 'S') {
                if (sub.find('y') != std::string::npos) opts.sync_first = true;
                if (sub.find('s') != std::string::npos) opts.command = "search";
                else if (sub.find('i') != std::string::npos) opts.command = "info";
                else if (sub.find('l') != std::string::npos) opts.command = "list-available";
                else if (sub.find('c') != std::string::npos) {
                    opts.command = "clean";
                    if (std::count(sub.begin(), sub.end(), 'c') >= 2) opts.clean_all = true;
                } else if (sub.find('u') != std::string::npos) {
                    opts.command = "upgrade";
                } else if (sub == "y" || sub == "yy") {
                    opts.command = "update";
                } else if (sub.empty()) {
                    opts.command = "install";
                } else {
                    throw UsageError("unsupported -S flag combination: " + a);
                }
            } else if (op == 'U') {
                opts.command = "install-local";
            } else if (op == 'R') {
                opts.command = "remove";
                if (sub.find('s') != std::string::npos || sub.find('n') != std::string::npos) {
                    opts.recursive_remove = true;
                }
            } else if (op == 'Q') {
                if (sub.empty()) opts.command = "list";
                else if (sub == "u") opts.command = "list-upgradable";
                else if (sub == "i") opts.command = "info-installed";
                else if (sub == "l") opts.command = "files";
                else if (sub == "o") opts.command = "owns";
                else if (sub == "k") opts.command = "verify";
                else if (sub == "s") opts.command = "search-installed";
                else if (sub == "dt" || sub == "td") opts.command = "list-orphans";
                else if (sub == "h") opts.command = "history";
                else throw UsageError("unsupported -Q flag combination: " + a);
            } else {
                throw UsageError("unknown option: " + a);
            }
        } else if (opts.command.empty()) {
            opts.command = a;
        } else {
            opts.positional.push_back(a);
        }
    }

    if (opts.command.empty()) {
        print_help();
        std::exit(0);
    }
    return opts;
}

void do_sync(const Config& config, const std::vector<RepoConfig>& repos, bool json_out) {
    auto active = enabled_repos(repos);
    if (active.empty()) throw RepositoryError("no enabled repositories configured in " + config.paths.repos_dir.string());
    if (!json_out) std::cout << ":: Synchronizing Titan package databases...\n";
    nlohmann::json j_out = nlohmann::json::array();
    for (const auto& r : active) {
        auto idx = sync_repo(config, r);
        if (!json_out) {
            std::cout << " " << r.name << " is up to date (" << idx.packages.size() << " packages)\n";
        } else {
            j_out.push_back({{"repo", r.name}, {"packages", idx.packages.size()}, {"generated", idx.generated}});
        }
    }
    if (json_out) std::cout << j_out.dump(2) << "\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        CliOptions opts = parse_args(argc, argv);
        std::optional<fs::path> cfg_ovr = opts.config_path.has_value()
                                              ? std::optional<fs::path>(*opts.config_path)
                                              : std::nullopt;
        Config config = load_config(opts.root, cfg_ovr);
        auto repos = load_repos(config);

        if (opts.command == "tui") {
            std::string self_exe = (argc > 0 && argv[0]) ? argv[0] : "titanpkg";
            std::optional<std::string> r_arg = (opts.root == "/") ? std::nullopt : std::optional<std::string>(opts.root);
            return run_tui(config, repos, self_exe, r_arg, opts.config_path, opts.offline);
        }

        if (opts.command == "update") {
            if (opts.offline) throw UsageError("cannot run update in --offline mode");
            do_sync(config, repos, opts.json_output);
            return 0;
        }

        if (opts.command == "upgrade") {
            if (opts.sync_first && !opts.offline) {
                do_sync(config, repos, false);
            }
            Database db = load_db(config.paths, config.arch);
            MergedCatalog catalog = load_catalog(config, repos);
            TransactionPlan plan;
            if (!opts.positional.empty() && opts.sync_first) {
                // Pacman -Syu <pkg...> upgrades everything plus installs requested targets
                plan = resolve_upgrade(config, db, catalog, {});
                auto extra = resolve_install(config, db, catalog, opts.positional, opts.needed, false);
                for (auto& pi : extra.installs) {
                    bool dup = false;
                    for (const auto& e : plan.installs) {
                        if (e.package.metadata.name == pi.package.metadata.name) { dup = true; break; }
                    }
                    if (!dup) plan.installs.push_back(std::move(pi));
                }
            } else {
                plan = resolve_upgrade(config, db, catalog, opts.positional);
            }
            if (plan.empty()) {
                if (opts.json_output) std::cout << "{\"status\":\"up-to-date\"}\n";
                else std::cout << " there is nothing to do\n";
                return 0;
            }
            if (!opts.json_output) print_plan(plan);
            if (opts.dry_run) return 0;
            if (!confirm_proceed(opts)) return 1;
            auto res = execute_transaction(config, repos, db, plan, opts.offline, opts.run_scripts);
            if (opts.json_output) {
                std::cout << nlohmann::json{{"tx_id", res.tx_id}, {"installed", res.installed}, {"removed", res.removed}}.dump(2) << "\n";
            } else {
                for (const auto& n : res.installed) std::cout << "upgraded " << n << "\n";
                for (const auto& note : res.notices) std::cout << "warning: " << note << "\n";
            }
            return 0;
        }

        if (opts.command == "install" || opts.command == "reinstall") {
            if (opts.sync_first && !opts.offline) {
                do_sync(config, repos, false);
            }
            Database db = load_db(config.paths, config.arch);
            // Support direct local .tpkg files passed to install
            bool all_local = !opts.positional.empty() && std::all_of(
                opts.positional.begin(), opts.positional.end(),
                [](const std::string& p) { return p.size() > 5 && p.rfind(".tpkg") == p.size() - 5 && fs::exists(p); });
            TransactionPlan plan;
            if (all_local) {
                for (const auto& p : opts.positional) {
                    PackageMetadata meta = read_tpkg_metadata(p);
                    AvailablePackage ap;
                    ap.metadata = meta;
                    ap.repo = "local";
                    ap.filename = fs::path(p).filename().string();
                    ap.sha256 = sha256_file(p);
                    ap.size = static_cast<int64_t>(fs::file_size(p));
                    PlannedInstall pi;
                    pi.package = std::move(ap);
                    pi.reason = "explicit";
                    if (const auto* old = db.get(meta.name)) {
                        pi.old_version = old->version;
                        int c = vercmp(meta.version, old->version);
                        pi.action = (c > 0) ? "upgrade" : (c < 0 ? "downgrade" : "reinstall");
                    } else {
                        pi.action = "install";
                    }
                    pi.local_archive = fs::path(p);
                    plan.installs.push_back(std::move(pi));
                }
            } else {
                MergedCatalog catalog = load_catalog(config, repos);
                plan = resolve_install(config, db, catalog, opts.positional, opts.needed, opts.command == "reinstall");
            }
            if (plan.empty()) {
                std::cout << " there is nothing to do\n";
                return 0;
            }
            if (!opts.json_output) print_plan(plan);
            if (opts.dry_run) return 0;
            if (!confirm_proceed(opts)) return 1;
            auto res = execute_transaction(config, repos, db, plan, opts.offline, opts.run_scripts);
            if (opts.json_output) {
                std::cout << nlohmann::json{{"tx_id", res.tx_id}, {"installed", res.installed}, {"removed", res.removed}}.dump(2) << "\n";
            } else {
                for (const auto& n : res.installed) {
                    const auto* p = db.get(n);
                    std::cout << "installed " << n << " (" << (p ? p->version : "") << ")\n";
                }
                for (const auto& note : res.notices) std::cout << "warning: " << note << "\n";
            }
            return 0;
        }

        if (opts.command == "install-local") {
            if (opts.positional.empty()) throw UsageError("-U requires at least one .tpkg file");
            Database db = load_db(config.paths, config.arch);
            TransactionPlan plan;
            for (const auto& p : opts.positional) {
                if (!fs::exists(p)) throw UsageError("file not found: " + p);
                PackageMetadata meta = read_tpkg_metadata(p);
                AvailablePackage ap;
                ap.metadata = meta;
                ap.repo = "local";
                ap.filename = fs::path(p).filename().string();
                ap.sha256 = sha256_file(p);
                ap.size = static_cast<int64_t>(fs::file_size(p));
                PlannedInstall pi;
                pi.package = std::move(ap);
                pi.reason = "explicit";
                if (const auto* old = db.get(meta.name)) {
                    pi.old_version = old->version;
                    int c = vercmp(meta.version, old->version);
                    pi.action = (c > 0) ? "upgrade" : (c < 0 ? "downgrade" : "reinstall");
                } else {
                    pi.action = "install";
                }
                pi.local_archive = fs::path(p);
                plan.installs.push_back(std::move(pi));
            }
            if (!opts.json_output) print_plan(plan);
            if (opts.dry_run) return 0;
            if (!confirm_proceed(opts)) return 1;
            auto res = execute_transaction(config, repos, db, plan, true, opts.run_scripts);
            for (const auto& n : res.installed) {
                const auto* p = db.get(n);
                std::cout << "installed " << n << " (" << (p ? p->version : "") << ")\n";
            }
            return 0;
        }

        if (opts.command == "remove" || opts.command == "autoremove") {
            Database db = load_db(config.paths, config.arch);
            MergedCatalog catalog = load_catalog(config, repos);
            TransactionPlan plan = (opts.command == "autoremove")
                                       ? resolve_autoremove(config, db, catalog)
                                       : resolve_remove(config, db, catalog, opts.positional, opts.recursive_remove);
            if (plan.empty()) {
                std::cout << " there is nothing to do\n";
                return 0;
            }
            if (!opts.json_output) print_plan(plan);
            if (opts.dry_run) return 0;
            if (!confirm_proceed(opts)) return 1;
            auto res = execute_transaction(config, repos, db, plan, opts.offline, opts.run_scripts);
            if (opts.json_output) {
                std::cout << nlohmann::json{{"tx_id", res.tx_id}, {"removed", res.removed}}.dump(2) << "\n";
            } else {
                for (const auto& n : res.removed) std::cout << "removed " << n << "\n";
                for (const auto& note : res.notices) std::cout << "warning: " << note << "\n";
            }
            return 0;
        }

        if (opts.command == "rollback") {
            if (opts.positional.empty()) throw UsageError("rollback requires a package name");
            Database db = load_db(config.paths, config.arch);
            MergedCatalog catalog = load_catalog(config, repos);
            std::optional<std::string> ver = (opts.positional.size() >= 2)
                                                 ? std::optional<std::string>(opts.positional[1])
                                                 : std::nullopt;
            auto plan = resolve_rollback(config, db, catalog, opts.positional[0], ver);
            if (!opts.json_output) print_plan(plan);
            if (opts.dry_run) return 0;
            if (!confirm_proceed(opts)) return 1;
            auto res = execute_transaction(config, repos, db, plan, opts.offline, opts.run_scripts);
            for (const auto& n : res.installed) std::cout << "rolled back " << n << "\n";
            return 0;
        }

        if (opts.command == "list" || opts.command == "list-available" ||
            opts.command == "list-upgradable" || opts.command == "list-orphans") {
            Database db = load_db(config.paths, config.arch);
            MergedCatalog catalog = load_catalog(config, repos);
            nlohmann::json arr = nlohmann::json::array();

            if (opts.command == "list") {
                for (const auto& [n, p] : db.packages) {
                    if (opts.json_output) arr.push_back({{"name", n}, {"version", p.version}, {"repo", p.repo}});
                    else std::cout << n << " " << p.version << "\n";
                }
            } else if (opts.command == "list-available") {
                for (const auto& [n, s] : catalog.packages) {
                    const auto& l = s.get_latest();
                    std::string tag = db.is_installed(n) ? " [installed]" : "";
                    if (opts.json_output) arr.push_back({{"repo", l.repo}, {"name", n}, {"version", l.metadata.version}, {"installed", db.is_installed(n)}});
                    else std::cout << l.repo << " " << n << " " << l.metadata.version << tag << "\n";
                }
            } else if (opts.command == "list-upgradable") {
                for (const auto& [n, p] : db.packages) {
                    const auto* l = catalog.get_latest(n);
                    if (l && vercmp(l->metadata.version, p.version) > 0) {
                        if (opts.json_output) arr.push_back({{"name", n}, {"installed", p.version}, {"available", l->metadata.version}});
                        else std::cout << n << " " << p.version << " -> " << l->metadata.version << "\n";
                    }
                }
            } else {
                auto plan = resolve_autoremove(config, db, catalog);
                for (const auto& n : plan.removes) {
                    const auto* p = db.get(n);
                    if (opts.json_output) arr.push_back({{"name", n}, {"version", p ? p->version : ""}});
                    else std::cout << n << " " << (p ? p->version : "") << "\n";
                }
            }
            if (opts.json_output) std::cout << arr.dump(2) << "\n";
            return 0;
        }

        if (opts.command == "search" || opts.command == "search-installed") {
            std::string q = opts.positional.empty() ? "" : to_lower(opts.positional[0]);
            Database db = load_db(config.paths, config.arch);
            MergedCatalog catalog = load_catalog(config, repos);
            nlohmann::json arr = nlohmann::json::array();

            if (opts.command == "search-installed") {
                for (const auto& [n, p] : db.packages) {
                    const auto* l = catalog.get_latest(n);
                    std::string desc = l ? l->metadata.description : "";
                    if (q.empty() || to_lower(n + " " + desc).find(q) != std::string::npos) {
                        if (opts.json_output) arr.push_back({{"name", n}, {"version", p.version}, {"description", desc}});
                        else {
                            std::cout << "local/" << n << " " << p.version << "\n";
                            if (!desc.empty()) std::cout << "    " << desc << "\n";
                        }
                    }
                }
            } else {
                for (const auto& [n, s] : catalog.packages) {
                    const auto& l = s.get_latest();
                    if (q.empty() || to_lower(n + " " + l.metadata.description).find(q) != std::string::npos) {
                        bool inst = db.is_installed(n);
                        if (opts.json_output) {
                            arr.push_back({{"repo", l.repo}, {"name", n}, {"version", l.metadata.version},
                                           {"description", l.metadata.description}, {"installed", inst}});
                        } else {
                            std::cout << l.repo << "/" << n << " " << l.metadata.version
                                      << (inst ? " [installed]" : "") << "\n";
                            if (!l.metadata.description.empty()) std::cout << "    " << l.metadata.description << "\n";
                        }
                    }
                }
            }
            if (opts.json_output) std::cout << arr.dump(2) << "\n";
            return 0;
        }

        if (opts.command == "info" || opts.command == "info-installed") {
            if (opts.positional.empty()) throw UsageError("info requires a package name");
            const std::string& name = opts.positional[0];
            Database db = load_db(config.paths, config.arch);
            MergedCatalog catalog = load_catalog(config, repos);
            const auto* inst = db.get(name);
            const auto* avail = catalog.get_latest(name);
            if (opts.command == "info-installed" && !inst) throw ResolutionError("package not installed: " + name);
            if (!inst && !avail) throw ResolutionError("package not found: " + name);

            if (opts.json_output) {
                nlohmann::json j = {{"name", name}};
                if (inst) j["installed"] = inst->to_json();
                if (avail) j["repository"] = avail->metadata.to_json();
                std::cout << j.dump(2) << "\n";
            } else {
                std::cout << "Name            : " << name << "\n";
                if (inst && opts.command == "info-installed") {
                    std::cout << "Version         : " << inst->version << "\n";
                    std::cout << "Architecture    : " << inst->arch << "\n";
                    std::cout << "Repository      : " << inst->repo << "\n";
                    std::cout << "Install Reason  : " << inst->reason << "\n";
                    std::cout << "Installed At    : " << inst->installed_at << "\n";
                    std::cout << "Files           : " << inst->files.size() << "\n";
                } else if (avail) {
                    std::cout << "Repository      : " << avail->repo << "\n";
                    std::cout << "Version         : " << avail->metadata.version << "\n";
                    std::cout << "Architecture    : " << avail->metadata.arch << "\n";
                    std::cout << "Description     : " << avail->metadata.description << "\n";
                    std::cout << "URL             : " << avail->metadata.url << "\n";
                    std::cout << "Download Size   : " << format_size(avail->size) << "\n";
                    std::cout << "Installed Size  : " << format_size(avail->metadata.installed_size) << "\n";
                    std::cout << "SHA-256         : " << avail->sha256 << "\n";
                }
            }
            return 0;
        }

        if (opts.command == "files") {
            if (opts.positional.empty()) throw UsageError("files requires a package name");
            Database db = load_db(config.paths, config.arch);
            const auto* p = db.get(opts.positional[0]);
            if (!p) throw ResolutionError("package not installed: " + opts.positional[0]);
            for (const auto& f : p->files) std::cout << p->name << " /" << f.path << "\n";
            return 0;
        }

        if (opts.command == "owns") {
            if (opts.positional.empty()) throw UsageError("owns requires a filesystem path");
            Database db = load_db(config.paths, config.arch);
            auto owner = db.owner_of(opts.positional[0]);
            if (!owner.has_value()) {
                std::cerr << "error: No Titan package owns " << opts.positional[0] << "\n";
                return 1;
            }
            std::cout << opts.positional[0] << " is owned by " << *owner << "\n";
            return 0;
        }

        if (opts.command == "verify") {
            Database db = load_db(config.paths, config.arch);
            auto issues = verify_installed(config.paths, db, opts.positional);
            if (opts.json_output) {
                nlohmann::json arr = nlohmann::json::array();
                for (const auto& is : issues) {
                    arr.push_back({{"package", is.package}, {"path", is.path}, {"kind", is.kind}, {"detail", is.detail}});
                }
                std::cout << arr.dump(2) << "\n";
            } else if (issues.empty()) {
                std::cout << ":: all verified files match recorded SHA-256 hashes and modes\n";
            } else {
                for (const auto& is : issues) {
                    std::cout << is.package << ": " << is.path << " (" << is.kind << ": " << is.detail << ")\n";
                }
            }
            return issues.empty() ? 0 : 1;
        }

        if (opts.command == "history") {
            auto audit = read_and_verify_audit_log(config.paths.log_file());
            if (opts.json_output) {
                nlohmann::json arr = nlohmann::json::array();
                for (const auto& e : audit.entries) arr.push_back(e.to_json());
                std::cout << nlohmann::json{{"valid", audit.valid}, {"entries", arr}}.dump(2) << "\n";
            } else {
                for (const auto& e : audit.entries) std::cout << e.format_line() << "\n";
                if (!audit.valid) std::cerr << "error: " << audit.error.value_or("broken audit chain") << "\n";
            }
            return audit.valid ? 0 : 1;
        }

        if (opts.command == "clean") {
            std::error_code ec;
            int removed = 0;
            if (fs::exists(config.paths.package_cache_dir(), ec)) {
                Database db = load_db(config.paths, config.arch);
                std::set<std::string> keep;
                if (!opts.clean_all) {
                    for (const auto& [n, p] : db.packages) {
                        keep.insert(n + "-" + p.version + "-" + p.arch + ".tpkg");
                    }
                }
                for (const auto& entry : fs::directory_iterator(config.paths.package_cache_dir(), ec)) {
                    if (!entry.is_regular_file()) continue;
                    if (keep.count(entry.path().filename().string())) continue;
                    fs::remove(entry.path(), ec);
                    if (!ec) ++removed;
                }
            }
            std::cout << ":: removed " << removed << " cached package file(s)\n";
            return 0;
        }

        if (opts.command == "key") {
            if (opts.positional.empty()) throw UsageError("key requires subcommand: list | import <file> | remove <fpr>");
            Keyring kr(config.paths);
            const std::string& sub = opts.positional[0];
            if (sub == "list") {
                auto keys = kr.list_keys();
                for (const auto& k : keys) std::cout << k.fingerprint << "  " << k.uid << "\n";
                return 0;
            }
            if (sub == "import") {
                if (opts.positional.size() < 2) throw UsageError("key import requires a key file path");
                auto keys = kr.import_key(opts.positional[1]);
                std::cout << ":: imported key (" << keys.size() << " total trusted key(s))\n";
                return 0;
            }
            if (sub == "remove") {
                if (opts.positional.size() < 2) throw UsageError("key remove requires a fingerprint");
                kr.remove_key(opts.positional[1]);
                std::cout << ":: removed key " << opts.positional[1] << "\n";
                return 0;
            }
            throw UsageError("unknown key subcommand: " + sub);
        }

        if (opts.command == "doctor" || opts.command == "self-check") {
            Database db = load_db(config.paths, config.arch);
            Keyring kr(config.paths);
            auto keys = kr.list_keys();
            auto audit = read_and_verify_audit_log(config.paths.log_file());
            auto active = enabled_repos(repos);
            std::cout << "titanpkg " << VERSION << " (native C++20)\n"
                      << "  root:       " << config.paths.root.string() << "\n"
                      << "  installed:  " << db.packages.size() << " package(s)\n"
                      << "  repos:      " << active.size() << " enabled\n"
                      << "  siglevel:   " << config.siglevel << "\n"
                      << "  gpg keys:   " << keys.size() << "\n"
                      << "  audit log:  " << (audit.valid ? "OK" : "BROKEN") << "\n";
            return audit.valid ? 0 : 1;
        }

        throw UsageError("unknown command: " + opts.command);
    } catch (const TitanError& e) {
        std::cerr << "titanpkg: error: " << e.what() << "\n";
        return e.exit_code();
    } catch (const std::exception& e) {
        std::cerr << "titanpkg: fatal: " << e.what() << "\n";
        return 1;
    }
}
