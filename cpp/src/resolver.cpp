#include "../include/titanpkg/resolver.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <set>

#include "../include/titanpkg/util.hpp"
#include "../include/titanpkg/vercmp.hpp"

namespace titanpkg {

namespace {

bool installed_satisfies(const Database& db, const Dependency& dep, const std::set<std::string>& removing) {
    if (const auto* pkg = db.get(dep.name)) {
        if (removing.find(pkg->name) == removing.end() && dep.matches(pkg->version)) {
            return true;
        }
    }
    return false;
}

}  // namespace

TransactionPlan resolve_install(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::vector<std::string>& targets,
    bool needed,
    bool reinstall) {
    (void)config;
    if (targets.empty()) throw UsageError("no target packages specified");

    std::map<std::string, PlannedInstall> chosen;
    std::vector<std::string> topo_order;
    std::set<std::string> visiting;
    std::set<std::string> visited;

    std::function<void(const AvailablePackage&, bool)> visit =
        [&](const AvailablePackage& pkg, bool is_explicit) {
            const std::string& name = pkg.metadata.name;
            if (visiting.count(name)) {
                throw ResolutionError("circular dependency detected involving '" + name + "'");
            }
            if (visited.count(name)) {
                if (is_explicit && chosen.count(name)) {
                    chosen[name].reason = "explicit";
                }
                return;
            }
            visiting.insert(name);

            for (const auto& dep : pkg.metadata.depends) {
                if (chosen.count(dep.name)) continue;
                if (installed_satisfies(db, dep, {})) continue;
                auto providers = catalog.find_providers(dep);
                if (providers.empty()) {
                    throw ResolutionError("unresolvable dependency '" + dep.to_string() +
                                          "' required by '" + name + "'");
                }
                visit(*providers.front(), false);
            }

            visiting.erase(name);
            visited.insert(name);

            PlannedInstall pi;
            pi.package = pkg;
            const auto* inst = db.get(name);
            if (inst) {
                int cmp = vercmp(pkg.metadata.version, inst->version);
                if (cmp == 0) {
                    if (needed && !reinstall) return;
                    pi.action = "reinstall";
                } else if (cmp > 0) {
                    pi.action = "upgrade";
                } else {
                    pi.action = "downgrade";
                }
                pi.old_version = inst->version;
                pi.reason = is_explicit ? "explicit" : inst->reason;
            } else {
                pi.action = "install";
                pi.reason = is_explicit ? "explicit" : "dependency";
            }
            chosen[name] = std::move(pi);
            topo_order.push_back(name);
        };

    for (const auto& target : targets) {
        std::string pkg_name = target;
        std::optional<std::string> pinned_ver;
        std::size_t eq = target.find('=');
        if (eq != std::string::npos) {
            pkg_name = target.substr(0, eq);
            pinned_ver = target.substr(eq + 1);
        }
        validate_name(pkg_name);
        const AvailablePackage* ap = pinned_ver.has_value()
                                         ? catalog.get_version(pkg_name, *pinned_ver)
                                         : catalog.get_latest(pkg_name);
        if (!ap) {
            throw ResolutionError("target not found in repositories: " + target);
        }
        visit(*ap, true);
    }

    // Check conflicts against installed and planned packages
    std::set<std::string> removes;
    for (const auto& name : topo_order) {
        const auto& meta = chosen[name].package.metadata;
        for (const auto& rep : meta.replaces) {
            if (rep.name != name && db.is_installed(rep.name)) {
                removes.insert(rep.name);
            }
        }
        for (const auto& conf : meta.conflicts) {
            if (conf.name == name) continue;
            if (chosen.count(conf.name)) {
                throw ResolutionError("conflict between '" + name + "' and '" + conf.name + "'");
            }
            if (const auto* inst = db.get(conf.name)) {
                if (!removes.count(conf.name) && conf.matches(inst->version)) {
                    throw ResolutionError("'" + name + "' conflicts with installed package '" + conf.name + "'");
                }
            }
        }
    }

    TransactionPlan plan;
    for (const auto& name : topo_order) {
        if (chosen.count(name)) plan.installs.push_back(std::move(chosen[name]));
    }
    for (const auto& r : removes) plan.removes.push_back(r);
    return plan;
}

TransactionPlan resolve_upgrade(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::vector<std::string>& targets) {
    std::vector<std::string> to_upgrade;
    if (targets.empty()) {
        for (const auto& [name, inst] : db.packages) {
            const auto* latest = catalog.get_latest(name);
            if (latest && vercmp(latest->metadata.version, inst.version) > 0) {
                to_upgrade.push_back(name);
            }
        }
    } else {
        for (const auto& name : targets) {
            const auto* inst = db.get(name);
            if (!inst) throw ResolutionError("package not installed: " + name);
            const auto* latest = catalog.get_latest(name);
            if (latest && vercmp(latest->metadata.version, inst->version) > 0) {
                to_upgrade.push_back(name);
            }
        }
    }
    if (to_upgrade.empty()) return TransactionPlan{};
    return resolve_install(config, db, catalog, to_upgrade, /*needed=*/true, /*reinstall=*/false);
}

TransactionPlan resolve_remove(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::vector<std::string>& targets,
    bool recursive) {
    if (targets.empty()) throw UsageError("no packages specified to remove");
    std::set<std::string> removing;
    for (const auto& name : targets) {
        validate_name(name);
        if (!db.is_installed(name)) {
            throw ResolutionError("package not installed: " + name);
        }
        if (config.is_protected(name)) {
            throw SecurityError("refusing to remove protected core package: " + name);
        }
        removing.insert(name);
    }

    // Check reverse dependencies from remaining installed packages (using catalog metadata when available)
    auto find_rev_deps = [&](const std::string& candidate, const std::set<std::string>& rem_set) {
        std::vector<std::string> holders;
        for (const auto& [inst_name, _] : db.packages) {
            if (rem_set.count(inst_name)) continue;
            const auto* ap = catalog.get_latest(inst_name);
            if (!ap) continue;
            for (const auto& dep : ap->metadata.depends) {
                if (dep.name == candidate) {
                    holders.push_back(inst_name);
                    break;
                }
            }
        }
        return holders;
    };

    for (const auto& name : removing) {
        auto holders = find_rev_deps(name, removing);
        if (!holders.empty()) {
            throw ResolutionError("cannot remove '" + name + "': required by '" + holders.front() + "'");
        }
    }

    if (recursive) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& [inst_name, inst] : db.packages) {
                if (removing.count(inst_name)) continue;
                if (inst.reason != "dependency") continue;
                if (config.is_protected(inst_name)) continue;
                if (find_rev_deps(inst_name, removing).empty()) {
                    removing.insert(inst_name);
                    changed = true;
                }
            }
        }
    }

    TransactionPlan plan;
    for (const auto& name : removing) plan.removes.push_back(name);
    return plan;
}

TransactionPlan resolve_autoremove(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog) {
    std::set<std::string> removing;
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto& [name, inst] : db.packages) {
            if (removing.count(name) || inst.reason != "dependency" || config.is_protected(name)) {
                continue;
            }
            bool required = false;
            for (const auto& [other_name, _] : db.packages) {
                if (other_name == name || removing.count(other_name)) continue;
                const auto* ap = catalog.get_latest(other_name);
                if (!ap) continue;
                for (const auto& dep : ap->metadata.depends) {
                    if (dep.name == name) {
                        required = true;
                        break;
                    }
                }
                if (required) break;
            }
            if (!required) {
                removing.insert(name);
                changed = true;
            }
        }
    }
    TransactionPlan plan;
    for (const auto& r : removing) plan.removes.push_back(r);
    return plan;
}

TransactionPlan resolve_rollback(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::string& pkg_name,
    const std::optional<std::string>& target_version) {
    const auto* inst = db.get(pkg_name);
    if (!inst) throw ResolutionError("package not installed: " + pkg_name);
    const auto* series = catalog.get(pkg_name);
    if (!series) throw ResolutionError("package not found in repositories: " + pkg_name);

    std::string chosen_ver;
    if (target_version.has_value()) {
        if (!series->get_version(*target_version)) {
            throw ResolutionError("version '" + *target_version + "' not found for " + pkg_name);
        }
        chosen_ver = *target_version;
    } else {
        auto vers = series->sorted_versions();
        for (auto it = vers.rbegin(); it != vers.rend(); ++it) {
            if (vercmp(*it, inst->version) < 0) {
                chosen_ver = *it;
                break;
            }
        }
        if (chosen_ver.empty()) {
            throw ResolutionError("no older version available for rollback of " + pkg_name);
        }
    }
    return resolve_install(config, db, catalog, {pkg_name + "=" + chosen_ver}, false, true);
}

}  // namespace titanpkg
