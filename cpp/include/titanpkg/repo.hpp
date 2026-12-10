#pragma once

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "config.hpp"
#include "models.hpp"

namespace titanpkg {

struct KeyInfo {
    std::string fingerprint;
    std::string uid;
    std::string created;
};

class Keyring {
public:
    explicit Keyring(const Paths& paths);

    bool has_keys() const;
    std::vector<KeyInfo> list_keys() const;
    std::vector<KeyInfo> import_key(const std::filesystem::path& key_file) const;
    void remove_key(const std::string& fingerprint) const;
    void verify_detached(const std::filesystem::path& data_path,
                         const std::filesystem::path& sig_path) const;

private:
    Paths paths_;
    std::filesystem::path homedir_;
    void prepare_homedir() const;
    std::vector<std::string> base_cmd() const;
};

struct MergedCatalog {
    std::map<std::string, RepoPackageSeries> packages;
    std::map<std::string, std::string> repo_generated;

    const RepoPackageSeries* get(const std::string& name) const;
    const AvailablePackage* get_latest(const std::string& name) const;
    const AvailablePackage* get_version(const std::string& name, const std::string& version) const;
    std::vector<const AvailablePackage*> find_providers(const Dependency& dep) const;
};

std::string fetch_url_bytes(const std::string& url, double timeout_sec, size_t max_bytes);
void download_url_to_file(const std::string& url, const std::filesystem::path& dest,
                          double timeout_sec, size_t max_bytes);

std::filesystem::path cached_index_path(const Paths& paths, const std::string& repo_name);
std::filesystem::path cached_index_sig_path(const Paths& paths, const std::string& repo_name);

RepositoryIndex sync_repo(const Config& config, const RepoConfig& repo);
MergedCatalog load_catalog(const Config& config, const std::vector<RepoConfig>& repos);

std::filesystem::path download_package(
    const Config& config,
    const std::vector<RepoConfig>& repos,
    const AvailablePackage& pkg,
    bool offline = false);

}  // namespace titanpkg
