#include "../include/titanpkg/config.hpp"

#include <algorithm>
#include <filesystem>

#include "../include/titanpkg/models.hpp"
#include "../include/titanpkg/util.hpp"

namespace fs = std::filesystem;

namespace titanpkg {

const std::vector<std::string>& default_allowed_prefixes() {
    static const std::vector<std::string> kPrefixes = {
        "usr/local/",
        "usr/lib/qt6/qml/ArchTitan/",
        "usr/lib/archtitan/",
        "usr/lib/libTitanUI.so/",
        "usr/include/archtitan/",
        "usr/share/archtitan/",
        "usr/share/backgrounds/archtitan/",
        "usr/share/applications/",
        "usr/share/icons/hicolor/",
        "etc/archtitan/",
        "etc/titanpkg/",
        "etc/titan-hwm/",
        "etc/titan-sandbox/",
        "etc/skel/",
        "etc/systemd/system/",
        "etc/systemd/user/",
        "var/lib/archtitan/",
        "opt/archtitan/",
    };
    return kPrefixes;
}

const std::vector<std::string>& default_protected_packages() {
    static const std::vector<std::string> kProtected = {
        "titan-hwm",
        "titanpkg",
        "archtitan-guard",
        "titan-ui",
    };
    return kProtected;
}

fs::path Paths::map(const std::string& logical) const {
    if (logical.empty() || logical == "/") return root;
    std::string rel = safe_relpath(logical);
    return root / rel;
}

Paths Paths::from_root(
    const fs::path& root_in,
    const std::string& db,
    const std::string& cache,
    const std::string& config_dir,
    const std::string& repos_dir,
    const std::string& keyring) {
    Paths p;
    p.root = fs::weakly_canonical(root_in);
    p.db_dir = p.map(db);
    p.cache_dir = p.map(cache);
    p.config_dir = p.map(config_dir);
    p.repos_dir = p.map(repos_dir);
    p.keyring_path = p.map(keyring);
    return p;
}

bool Config::is_protected(const std::string& pkg_name) const {
    return std::find(protected_packages.begin(), protected_packages.end(), pkg_name) !=
           protected_packages.end();
}

Config load_config(
    const fs::path& root,
    const std::optional<fs::path>& config_override) {
    Paths base = Paths::from_root(root);
    fs::path cfg_path = config_override.has_value()
                            ? *config_override
                            : (base.config_dir / "titanpkg.json");

    Config cfg;
    cfg.paths = base;
    cfg.allowed_prefixes = default_allowed_prefixes();
    cfg.protected_packages = default_protected_packages();

    if (!fs::exists(cfg_path)) {
        if (config_override.has_value()) {
            throw UsageError("config file not found: " + cfg_path.string());
        }
        return cfg;
    }

    auto j = read_json_file(cfg_path, "config");
    if (!j.is_object()) throw ValidationError("config must be a JSON object");

    std::string db = j.value("db", std::string("/var/lib/titanpkg"));
    std::string cache = j.value("cache", std::string("/var/cache/titanpkg"));
    std::string cdir = j.value("config_dir", std::string("/etc/titanpkg"));
    std::string rdir = j.value("repos_dir", std::string("/etc/titanpkg/repos.d"));
    std::string keyring = j.value("keyring", std::string("/etc/titanpkg/trusted.gpg"));
    cfg.paths = Paths::from_root(root, db, cache, cdir, rdir, keyring);

    cfg.siglevel = j.value("siglevel", std::string("required"));
    if (cfg.siglevel != "required" && cfg.siglevel != "optional" && cfg.siglevel != "none") {
        throw ValidationError("invalid siglevel: " + cfg.siglevel);
    }
    cfg.timeout = j.value("timeout", 30.0);
    if (cfg.timeout <= 0) throw ValidationError("timeout must be > 0");
    cfg.max_index_age_days = j.value("max_index_age_days", 0);
    cfg.arch = validate_arch(j.value("arch", std::string("x86_64")));

    if (j.contains("allowed_prefixes") && j["allowed_prefixes"].is_array()) {
        std::vector<std::string> raw;
        for (const auto& item : j["allowed_prefixes"]) raw.push_back(item.get<std::string>());
        cfg.allowed_prefixes = normalize_prefixes(raw);
    }
    if (j.contains("protected_packages") && j["protected_packages"].is_array()) {
        cfg.protected_packages.clear();
        for (const auto& item : j["protected_packages"]) {
            cfg.protected_packages.push_back(validate_name(item.get<std::string>(), "protected package"));
        }
    }
    cfg.source = cfg_path;
    return cfg;
}

std::vector<RepoConfig> load_repos(const Config& config) {
    std::vector<RepoConfig> out;
    if (!fs::exists(config.paths.repos_dir) || !fs::is_directory(config.paths.repos_dir)) {
        return out;
    }
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(config.paths.repos_dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".json") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());

    for (const auto& file : files) {
        auto j = read_json_file(file, "repo config");
        if (!j.is_object()) throw ValidationError("repo config must be object: " + file.string());
        RepoConfig r;
        r.name = validate_name(j.value("name", file.stem().string()), "repository name");
        r.enabled = j.value("enabled", true);
        r.siglevel = j.value("siglevel", config.siglevel);
        if (r.siglevel != "required" && r.siglevel != "optional" && r.siglevel != "none") {
            throw ValidationError("invalid repo siglevel: " + r.siglevel);
        }
        if (j.contains("servers") && j["servers"].is_array()) {
            for (const auto& s : j["servers"]) {
                std::string url = trim(s.get<std::string>());
                while (!url.empty() && url.back() == '/') url.pop_back();
                if (!url.empty()) r.servers.push_back(std::move(url));
            }
        }
        if (j.contains("server") && j["server"].is_string()) {
            std::string url = trim(j["server"].get<std::string>());
            while (!url.empty() && url.back() == '/') url.pop_back();
            if (!url.empty() && std::find(r.servers.begin(), r.servers.end(), url) == r.servers.end()) {
                r.servers.insert(r.servers.begin(), std::move(url));
            }
        }
        r.source = file;
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<RepoConfig> enabled_repos(const std::vector<RepoConfig>& repos) {
    std::vector<RepoConfig> out;
    for (const auto& r : repos) {
        if (r.enabled && !r.servers.empty()) out.push_back(r);
    }
    return out;
}

}  // namespace titanpkg
