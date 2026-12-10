#include "../include/titanpkg/models.hpp"

#include <algorithm>
#include <cctype>
#include <regex>

#include "../include/titanpkg/util.hpp"
#include "../include/titanpkg/vercmp.hpp"

namespace titanpkg {

namespace {

bool is_valid_name_str(const std::string& s) {
    if (s.empty()) return false;
    auto ok_first = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '@' || c == '_' || c == '+';
    };
    auto ok_rest = [&](char c) { return ok_first(c) || c == '.' || c == '-'; };
    if (!ok_first(s[0])) return false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        if (!ok_rest(s[i])) return false;
    }
    return true;
}

bool is_valid_sha256(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    }
    return true;
}

std::vector<std::string> parse_str_list(const nlohmann::json& j, const std::string& key) {
    std::vector<std::string> out;
    if (!j.contains(key) || j[key].is_null()) return out;
    const auto& v = j[key];
    if (v.is_string()) {
        out.push_back(v.get<std::string>());
        return out;
    }
    if (!v.is_array()) throw ValidationError(key + " must be a string or list of strings");
    for (const auto& item : v) {
        if (!item.is_string()) throw ValidationError(key + " contains non-string");
        out.push_back(item.get<std::string>());
    }
    return out;
}

std::vector<Dependency> parse_dep_list(const nlohmann::json& j, const std::string& key) {
    std::vector<Dependency> out;
    for (const auto& s : parse_str_list(j, key)) {
        out.push_back(Dependency::parse(s));
    }
    return out;
}

}  // namespace

std::string validate_name(const std::string& value, const std::string& what) {
    if (!is_valid_name_str(value)) {
        throw ValidationError("invalid " + what + ": '" + value + "'");
    }
    return value;
}

std::string validate_version(const std::string& value, const std::string& what) {
    if (value.empty()) throw ValidationError("empty " + what);
    for (char c : value) {
        if (std::isspace(static_cast<unsigned char>(c)) || c == '\0' || c == '/') {
            throw ValidationError("invalid " + what + ": '" + value + "'");
        }
    }
    return value;
}

std::string validate_arch(const std::string& value) {
    if (value.empty()) throw ValidationError("empty architecture");
    for (char c : value) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_')) {
            throw ValidationError("invalid architecture: '" + value + "'");
        }
    }
    return value;
}

Dependency Dependency::parse(const std::string& raw) {
    std::string text = trim(raw);
    if (text.empty()) throw ValidationError("empty dependency");
    static constexpr const char* kOps[] = {">=", "<=", "=", ">", "<"};
    for (const char* op : kOps) {
        std::size_t pos = text.find(op);
        if (pos != std::string::npos) {
            Dependency d;
            d.name = validate_name(trim(text.substr(0, pos)), "dependency name");
            d.op = op;
            d.version = validate_version(trim(text.substr(pos + std::strlen(op))), "dependency version");
            return d;
        }
    }
    Dependency d;
    d.name = validate_name(text, "dependency name");
    return d;
}

bool Dependency::matches(const std::optional<std::string>& ver) const {
    if (!op.has_value()) return true;
    if (!ver.has_value()) return false;
    int cmp = vercmp(*ver, version.value_or(""));
    if (*op == ">=") return cmp >= 0;
    if (*op == "<=") return cmp <= 0;
    if (*op == ">") return cmp > 0;
    if (*op == "<") return cmp < 0;
    return cmp == 0;
}

bool Dependency::satisfied_by(const Dependency& provided) const {
    if (name != provided.name) return false;
    if (!op.has_value()) return true;
    if (!provided.version.has_value()) return false;
    return matches(provided.version);
}

std::string Dependency::to_string() const {
    if (!op.has_value()) return name;
    return name + *op + version.value_or("");
}

FileEntry FileEntry::from_json(const nlohmann::json& j) {
    if (!j.is_object()) throw ValidationError("file entry must be an object");
    FileEntry e;
    e.path = safe_relpath(j.at("path").get<std::string>());
    e.type = j.at("type").get<std::string>();
    if (e.type != "file" && e.type != "symlink") {
        throw ValidationError("invalid file type: " + e.type);
    }
    if (j.contains("mode") && !j["mode"].is_null()) {
        if (j["mode"].is_number_integer()) {
            e.mode = mode_to_string(static_cast<uint32_t>(j["mode"].get<int>()));
        } else {
            e.mode = mode_to_string(mode_from_string(j["mode"].get<std::string>()));
        }
    } else {
        e.mode = (e.type == "symlink") ? "0777" : "0644";
    }
    if (e.type == "file") {
        if (!j.contains("sha256") || !j["sha256"].is_string()) {
            throw ValidationError("regular file missing sha256: " + e.path);
        }
        std::string h = to_lower(j["sha256"].get<std::string>());
        if (!is_valid_sha256(h)) throw ValidationError("invalid sha256 for " + e.path);
        e.sha256 = std::move(h);
    } else {
        if (!j.contains("target") || !j["target"].is_string() || j["target"].get<std::string>().empty()) {
            throw ValidationError("symlink missing target: " + e.path);
        }
        e.target = j["target"].get<std::string>();
    }
    return e;
}

nlohmann::json FileEntry::to_json() const {
    if (type == "symlink") {
        return nlohmann::json{
            {"path", path},
            {"type", type},
            {"mode", mode},
            {"target", target.value_or("")},
        };
    }
    return nlohmann::json{
        {"path", path},
        {"type", type},
        {"mode", mode},
        {"sha256", sha256.value_or("")},
    };
}

PackageMetadata PackageMetadata::from_json(const nlohmann::json& j) {
    if (!j.is_object()) throw ValidationError("package metadata must be a JSON object");
    PackageMetadata m;
    m.format = j.value("format", 1);
    if (m.format != 1) throw ValidationError("unsupported package metadata format");
    m.name = validate_name(j.at("name").get<std::string>());
    m.version = validate_version(j.at("version").get<std::string>());
    m.arch = validate_arch(j.value("arch", std::string("x86_64")));
    m.description = j.value("description", std::string(""));
    m.url = j.value("url", std::string(""));
    m.license = parse_str_list(j, "license");
    m.depends = parse_dep_list(j, "depends");
    m.provides = parse_dep_list(j, "provides");
    m.conflicts = parse_dep_list(j, "conflicts");
    m.replaces = parse_dep_list(j, "replaces");
    m.system_depends = parse_dep_list(j, "system_depends");
    for (const auto& b : parse_str_list(j, "backup")) m.backup.push_back(safe_relpath(b));
    for (const auto& s : parse_str_list(j, "setuid")) m.setuid.push_back(safe_relpath(s));
    m.installed_size = j.value("installed_size", int64_t{0});
    m.build_date = j.value("build_date", std::string(""));
    m.files_count = j.value("files_count", 0);
    if (j.contains("script_sha256") && j["script_sha256"].is_string()) {
        m.script_sha256 = to_lower(j["script_sha256"].get<std::string>());
    }
    return m;
}

nlohmann::json PackageMetadata::to_json() const {
    auto deps_to_json = [](const std::vector<Dependency>& v) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& d : v) arr.push_back(d.to_string());
        return arr;
    };
    nlohmann::json j = {
        {"format", format},
        {"name", name},
        {"version", version},
        {"arch", arch},
        {"description", description},
        {"url", url},
        {"license", license},
        {"depends", deps_to_json(depends)},
        {"provides", deps_to_json(provides)},
        {"conflicts", deps_to_json(conflicts)},
        {"replaces", deps_to_json(replaces)},
        {"system_depends", deps_to_json(system_depends)},
        {"backup", backup},
        {"setuid", setuid},
        {"installed_size", installed_size},
        {"build_date", build_date},
        {"files_count", files_count},
    };
    if (script_sha256.has_value()) j["script_sha256"] = *script_sha256;
    return j;
}

std::vector<Dependency> PackageMetadata::all_provides() const {
    std::vector<Dependency> out;
    Dependency self;
    self.name = name;
    self.op = "=";
    self.version = version;
    out.push_back(std::move(self));
    for (const auto& p : provides) {
        if (p.name == name && !p.version.has_value()) continue;
        out.push_back(p);
    }
    return out;
}

nlohmann::json InstalledPackage::to_json() const {
    nlohmann::json files_arr = nlohmann::json::array();
    for (const auto& f : files) files_arr.push_back(f.to_json());
    return nlohmann::json{
        {"name", name},
        {"version", version},
        {"arch", arch},
        {"repo", repo},
        {"reason", reason},
        {"installed_at", installed_at},
        {"files", files_arr},
        {"backup", backup},
    };
}

const AvailablePackage& RepoPackageSeries::get_latest() const {
    auto it = versions.find(latest);
    if (it == versions.end()) throw RepositoryError("missing latest version for " + name);
    return it->second;
}

const AvailablePackage* RepoPackageSeries::get_version(const std::string& ver) const {
    auto it = versions.find(ver);
    return it == versions.end() ? nullptr : &it->second;
}

std::vector<std::string> RepoPackageSeries::sorted_versions() const {
    std::vector<std::string> out;
    out.reserve(versions.size());
    for (const auto& [v, _] : versions) out.push_back(v);
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
        return vercmp(a, b) < 0;
    });
    return out;
}

RepositoryIndex RepositoryIndex::from_json(
    const nlohmann::json& j,
    const std::optional<std::string>& expected_repo,
    const std::string& default_arch) {
    if (!j.is_object()) throw ValidationError("repository index must be a JSON object");
    RepositoryIndex idx;
    idx.format = j.value("format", 1);
    if (idx.format != 1) throw ValidationError("unsupported repository index format");
    std::string repo_name = j.value("repo", expected_repo.value_or(""));
    if (repo_name.empty()) throw ValidationError("repository index missing 'repo'");
    validate_name(repo_name, "repository name");
    if (expected_repo.has_value() && repo_name != *expected_repo) {
        throw SecurityError("repository name mismatch: expected '" + *expected_repo +
                            "', index says '" + repo_name + "'");
    }
    idx.repo = repo_name;
    idx.generated = j.value("generated", std::string(""));
    idx.expires = j.value("expires", std::string(""));

    if (!j.contains("packages") || !j["packages"].is_object()) {
        throw ValidationError("repository index 'packages' must be an object");
    }
    for (auto it = j["packages"].begin(); it != j["packages"].end(); ++it) {
        std::string pkg_name = validate_name(it.key());
        const auto& block = it.value();
        if (!block.is_object() || !block.contains("versions") || !block["versions"].is_object()) {
            throw ValidationError("invalid repository package entry: " + pkg_name);
        }
        RepoPackageSeries series;
        series.name = pkg_name;
        for (auto vit = block["versions"].begin(); vit != block["versions"].end(); ++vit) {
            std::string ver_str = validate_version(vit.key());
            const auto& vdata = vit.value();
            if (!vdata.is_object()) throw ValidationError("version entry must be object");
            nlohmann::json meta_j = vdata;
            meta_j["name"] = pkg_name;
            meta_j["version"] = ver_str;
            if (!meta_j.contains("arch")) meta_j["arch"] = default_arch;
            AvailablePackage ap;
            ap.metadata = PackageMetadata::from_json(meta_j);
            ap.repo = repo_name;
            ap.file_relpath = safe_relpath(vdata.at("file").get<std::string>());
            std::size_t slash = ap.file_relpath.rfind('/');
            ap.filename = (slash == std::string::npos) ? ap.file_relpath : ap.file_relpath.substr(slash + 1);
            ap.sha256 = to_lower(vdata.at("sha256").get<std::string>());
            if (!is_valid_sha256(ap.sha256)) {
                throw ValidationError("invalid sha256 in index for " + pkg_name + " " + ver_str);
            }
            ap.size = vdata.value("size", int64_t{0});
            series.versions[ver_str] = std::move(ap);
        }
        if (series.versions.empty()) continue;
        std::string best = series.versions.begin()->first;
        for (const auto& [cand, _] : series.versions) {
            if (vercmp(cand, best) > 0) best = cand;
        }
        series.latest = best;
        idx.packages[pkg_name] = std::move(series);
    }
    return idx;
}

}  // namespace titanpkg
