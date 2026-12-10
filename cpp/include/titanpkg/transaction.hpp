#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

#include "config.hpp"
#include "db.hpp"
#include "models.hpp"
#include "repo.hpp"
#include "resolver.hpp"

namespace titanpkg {

struct StagedPackage {
    PackageMetadata metadata;
    std::vector<FileEntry> files;
    std::filesystem::path payload_dir;
    std::optional<std::string> install_script;
};

struct VerifyIssue {
    std::string package;
    std::string path;
    std::string kind;    // "missing", "sha256", "mode", "type", "target"
    std::string detail;
};

struct AuditEntry {
    int line_no = 0;
    std::string timestamp;
    std::string tx_id;
    std::string action;
    std::string package;
    std::string detail;
    std::string chain_hash;

    std::string format_line() const;
    nlohmann::json to_json() const;
};

struct AuditLogResult {
    std::vector<AuditEntry> entries;
    bool valid = true;
    std::optional<std::string> error;
};

StagedPackage inspect_and_stage_tpkg(
    const std::filesystem::path& archive_path,
    const std::filesystem::path& stage_dir,
    const std::optional<std::string>& expected_name,
    const std::optional<std::string>& expected_version,
    const std::vector<std::string>& allowed_prefixes);

PackageMetadata read_tpkg_metadata(const std::filesystem::path& archive_path);

struct TransactionResult {
    std::string tx_id;
    std::vector<std::string> installed;
    std::vector<std::string> removed;
    std::vector<std::string> notices;
};

TransactionResult execute_transaction(
    const Config& config,
    const std::vector<RepoConfig>& repos,
    Database& db,
    const TransactionPlan& plan,
    bool offline = false,
    bool run_scripts = false);

std::vector<VerifyIssue> verify_installed(
    const Paths& paths,
    const Database& db,
    const std::vector<std::string>& packages = {});

AuditLogResult read_and_verify_audit_log(const std::filesystem::path& log_path);

void append_audit_log(
    const std::filesystem::path& log_path,
    const std::string& tx_id,
    const std::vector<std::tuple<std::string, std::string, std::string>>& events);

}  // namespace titanpkg
