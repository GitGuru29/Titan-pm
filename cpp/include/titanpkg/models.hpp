#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace titanpkg {

std::string validate_name(const std::string& value, const std::string& what = "package name");
std::string validate_version(const std::string& value, const std::string& what = "version");
std::string validate_arch(const std::string& value);

struct Dependency {
    std::string name;
    std::optional<std::string> op;
    std::optional<std::string> version;

    static Dependency parse(const std::string& text);
    bool matches(const std::optional<std::string>& ver) const;
    bool satisfied_by(const Dependency& provided) const;
    std::string to_string() const;
};

struct FileEntry {
    std::string path;
    std::string type;  // "file" or "symlink"
    std::string mode = "0644";
    std::optional<std::string> sha256;
    std::optional<std::string> target;

    static FileEntry from_json(const nlohmann::json& j);
    nlohmann::json to_json() const;
};

struct PackageMetadata {
    int format = 1;
    std::string name;
    std::string version;
    std::string arch;
    std::string description;
    std::string url;
    std::vector<std::string> license;
    std::vector<Dependency> depends;
    std::vector<Dependency> provides;
    std::vector<Dependency> conflicts;
    std::vector<Dependency> replaces;
    std::vector<Dependency> system_depends;
    std::vector<std::string> backup;
    std::vector<std::string> setuid;
    int64_t installed_size = 0;
    std::string build_date;
    int files_count = 0;
    std::optional<std::string> script_sha256;

    static PackageMetadata from_json(const nlohmann::json& j);
    nlohmann::json to_json() const;
    std::vector<Dependency> all_provides() const;
};

struct InstalledPackage {
    std::string name;
    std::string version;
    std::string arch = "x86_64";
    std::string repo;
    std::string reason = "explicit";
    std::string installed_at;
    std::vector<FileEntry> files;
    std::vector<std::string> backup;

    nlohmann::json to_json() const;
};

struct AvailablePackage {
    PackageMetadata metadata;
    std::string repo;
    std::string filename;
    std::string sha256;
    int64_t size = 0;
    std::string file_relpath;
};

struct RepoPackageSeries {
    std::string name;
    std::string latest;
    std::map<std::string, AvailablePackage> versions;

    const AvailablePackage& get_latest() const;
    const AvailablePackage* get_version(const std::string& ver) const;
    std::vector<std::string> sorted_versions() const;
};

struct RepositoryIndex {
    int format = 1;
    std::string repo;
    std::string generated;
    std::string expires;
    std::map<std::string, RepoPackageSeries> packages;

    static RepositoryIndex from_json(
        const nlohmann::json& j,
        const std::optional<std::string>& expected_repo = std::nullopt,
        const std::string& default_arch = "x86_64");
};

}  // namespace titanpkg
