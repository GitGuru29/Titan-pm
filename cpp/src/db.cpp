#include "../include/titanpkg/db.hpp"

#include <filesystem>

#include "../include/titanpkg/util.hpp"

namespace fs = std::filesystem;

namespace titanpkg {

void Database::rebuild_index() {
    std::map<std::string, std::string> idx;
    for (const auto& [name, pkg] : packages) {
        if (name != pkg.name) {
            throw DatabaseError("database key '" + name + "' does not match package '" + pkg.name + "'");
        }
        for (const auto& f : pkg.files) {
            auto it = idx.find(f.path);
            if (it != idx.end() && it->second != name) {
                throw DatabaseError("corrupt database: path '" + f.path + "' claimed by both '" +
                                    it->second + "' and '" + name + "'");
            }
            idx[f.path] = name;
        }
    }
    owners_ = std::move(idx);
}

Database Database::from_json(const nlohmann::json& j, const std::string& default_arch) {
    if (!j.is_object()) throw DatabaseError("installed database must be a JSON object");
    Database db;
    db.format = j.value("format", 1);
    if (db.format != 1) throw DatabaseError("unsupported installed database format");
    db.generated = j.value("generated", std::string(""));
    if (j.contains("packages") && j["packages"].is_object()) {
        for (auto it = j["packages"].begin(); it != j["packages"].end(); ++it) {
            const std::string& key = it.key();
            const auto& v = it.value();
            if (!v.is_object()) throw DatabaseError("installed package entry must be object: " + key);
            InstalledPackage p;
            p.name = validate_name(v.value("name", key));
            if (p.name != key) throw DatabaseError("installed db key mismatch: " + key);
            p.version = validate_version(v.at("version").get<std::string>());
            p.arch = validate_arch(v.value("arch", default_arch));
            p.repo = v.at("repo").get<std::string>();
            p.reason = v.value("reason", std::string("explicit"));
            p.installed_at = v.value("installed_at", std::string(""));
            if (v.contains("files")) {
                if (v["files"].is_array()) {
                    for (const auto& item : v["files"]) {
                        p.files.push_back(FileEntry::from_json(item));
                    }
                } else if (v["files"].is_object()) {
                    for (auto fit = v["files"].begin(); fit != v["files"].end(); ++fit) {
                        nlohmann::json item = fit.value();
                        item["path"] = fit.key();
                        if (!item.contains("type")) item["type"] = "file";
                        p.files.push_back(FileEntry::from_json(item));
                    }
                }
            }
            if (v.contains("backup") && v["backup"].is_array()) {
                for (const auto& b : v["backup"]) p.backup.push_back(safe_relpath(b.get<std::string>()));
            }
            db.packages[p.name] = std::move(p);
        }
    }
    db.rebuild_index();
    return db;
}

nlohmann::json Database::to_json() const {
    nlohmann::json pkgs = nlohmann::json::object();
    for (const auto& [name, pkg] : packages) {
        pkgs[name] = pkg.to_json();
    }
    return nlohmann::json{
        {"format", format},
        {"generated", generated.empty() ? now_iso() : generated},
        {"packages", pkgs},
    };
}

const InstalledPackage* Database::get(const std::string& name) const {
    auto it = packages.find(name);
    return it == packages.end() ? nullptr : &it->second;
}

InstalledPackage* Database::get_mut(const std::string& name) {
    auto it = packages.find(name);
    return it == packages.end() ? nullptr : &it->second;
}

bool Database::is_installed(const std::string& name) const {
    return packages.find(name) != packages.end();
}

std::optional<std::string> Database::owner_of(const std::string& relpath) const {
    std::string norm = safe_relpath(relpath);
    auto it = owners_.find(norm);
    if (it == owners_.end()) return std::nullopt;
    return it->second;
}

std::map<std::string, std::string> Database::find_conflicts(
    const std::string& package_name,
    const std::vector<std::string>& file_paths,
    const std::set<std::string>& replacing) const {
    std::map<std::string, std::string> conflicts;
    for (const auto& raw : file_paths) {
        std::string p = safe_relpath(raw);
        auto it = owners_.find(p);
        if (it != owners_.end() && it->second != package_name && replacing.find(it->second) == replacing.end()) {
            conflicts[p] = it->second;
        }
    }
    return conflicts;
}

void Database::put(const InstalledPackage& pkg, const std::set<std::string>& replacing) {
    std::vector<std::string> paths;
    paths.reserve(pkg.files.size());
    for (const auto& f : pkg.files) paths.push_back(f.path);
    auto conflicts = find_conflicts(pkg.name, paths, replacing);
    if (!conflicts.empty()) {
        auto it = conflicts.begin();
        throw DatabaseError("file conflict: '" + it->first + "' is already owned by '" + it->second + "'");
    }
    for (const auto& old_name : replacing) {
        if (old_name != pkg.name) packages.erase(old_name);
    }
    packages[pkg.name] = pkg;
    rebuild_index();
}

std::optional<InstalledPackage> Database::remove(const std::string& name) {
    auto it = packages.find(name);
    if (it == packages.end()) return std::nullopt;
    InstalledPackage removed = std::move(it->second);
    packages.erase(it);
    rebuild_index();
    return removed;
}

Database load_db(const Paths& paths, const std::string& default_arch) {
    if (!fs::exists(paths.installed_db_path())) {
        return Database{};
    }
    auto j = read_json_file(paths.installed_db_path(), "installed database");
    return Database::from_json(j, default_arch);
}

void save_db(const Paths& paths, const Database& db) {
    Database copy = db;
    copy.generated = now_iso();
    atomic_write_json(paths.installed_db_path(), copy.to_json(), 0644);
}

}  // namespace titanpkg
