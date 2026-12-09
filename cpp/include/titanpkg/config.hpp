#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace titanpkg {

const std::vector<std::string>& default_allowed_prefixes();
const std::vector<std::string>& default_protected_packages();

struct Paths {
    std::filesystem::path root = "/";
    std::filesystem::path db_dir;
    std::filesystem::path cache_dir;
    std::filesystem::path config_dir;
    std::filesystem::path repos_dir;
    std::filesystem::path keyring_path;

    static Paths from_root(
        const std::filesystem::path& root = "/",
        const std::string& db = "/var/lib/titanpkg",
        const std::string& cache = "/var/cache/titanpkg",
        const std::string& config_dir = "/etc/titanpkg",
        const std::string& repos_dir = "/etc/titanpkg/repos.d",
        const std::string& keyring = "/etc/titanpkg/trusted.gpg");

    std::filesystem::path map(const std::string& logical) const;
    std::filesystem::path lock_file() const { return db_dir / "lock"; }
    std::filesystem::path installed_db_path() const { return db_dir / "installed.json"; }
    std::filesystem::path transactions_dir() const { return db_dir / "transactions"; }
    std::filesystem::path package_cache_dir() const { return cache_dir / "packages"; }
    std::filesystem::path index_cache_dir() const { return cache_dir / "index"; }
    std::filesystem::path log_file() const { return map("/var/log/titanpkg.log"); }
};

struct Config {
    Paths paths;
    std::string siglevel = "required";
    double timeout = 30.0;
    std::vector<std::string> allowed_prefixes;
    std::vector<std::string> protected_packages;
    int max_index_age_days = 0;
    std::string arch = "x86_64";
    std::optional<std::filesystem::path> source;

    bool is_protected(const std::string& pkg_name) const;
};

struct RepoConfig {
    std::string name;
    std::vector<std::string> servers;
    bool enabled = true;
    std::string siglevel = "required";
    std::optional<std::filesystem::path> source;
};

Config load_config(
    const std::filesystem::path& root = "/",
    const std::optional<std::filesystem::path>& config_override = std::nullopt);

std::vector<RepoConfig> load_repos(const Config& config);
std::vector<RepoConfig> enabled_repos(const std::vector<RepoConfig>& repos);

}  // namespace titanpkg
