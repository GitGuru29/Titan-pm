#pragma once

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "titanpkg/config.hpp"
#include "titanpkg/db.hpp"
#include "titanpkg/models.hpp"
#include "titanpkg/repo.hpp"

namespace titanpkg {

struct PlannedInstall {
    AvailablePackage package;
    std::string reason = "explicit";   // "explicit" or "dependency"
    std::string action = "install";    // "install", "upgrade", "reinstall", "downgrade"
    std::optional<std::string> old_version;
    std::optional<std::filesystem::path> local_archive;
};

struct TransactionPlan {
    std::vector<PlannedInstall> installs;
    std::vector<std::string> removes;
    bool empty() const { return installs.empty() && removes.empty(); }
};

TransactionPlan resolve_install(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::vector<std::string>& targets,
    bool needed = false,
    bool reinstall = false);

TransactionPlan resolve_upgrade(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::vector<std::string>& targets = {});

TransactionPlan resolve_remove(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::vector<std::string>& targets,
    bool recursive = false);

TransactionPlan resolve_autoremove(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog);

TransactionPlan resolve_rollback(
    const Config& config,
    const Database& db,
    const MergedCatalog& catalog,
    const std::string& pkg_name,
    const std::optional<std::string>& target_version = std::nullopt);

}  // namespace titanpkg

