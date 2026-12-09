#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "titanpkg/config.hpp"
#include "titanpkg/models.hpp"

namespace titanpkg {

class Database {
public:
    int format = 1;
    std::string generated;
    std::map<std::string, InstalledPackage> packages;

    static Database from_json(const nlohmann::json& j, const std::string& default_arch = "x86_64");
    nlohmann::json to_json() const;

    const InstalledPackage* get(const std::string& name) const;
    InstalledPackage* get_mut(const std::string& name);
    bool is_installed(const std::string& name) const;
    std::optional<std::string> owner_of(const std::string& relpath) const;

    std::map<std::string, std::string> find_conflicts(
        const std::string& package_name,
        const std::vector<std::string>& file_paths,
        const std::set<std::string>& replacing = {}) const;

    void put(const InstalledPackage& pkg, const std::set<std::string>& replacing = {});
    std::optional<InstalledPackage> remove(const std::string& name);
    void rebuild_index();

    const std::map<std::string, std::string>& owners() const { return owners_; }

private:
    std::map<std::string, std::string> owners_;
};

Database load_db(const Paths& paths, const std::string& default_arch = "x86_64");
void save_db(const Paths& paths, const Database& db);

}  // namespace titanpkg
