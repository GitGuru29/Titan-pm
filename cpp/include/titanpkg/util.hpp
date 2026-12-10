#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace titanpkg {

constexpr const char* VERSION = "1.0.0-cpp";
constexpr const char* USER_AGENT = "titanpkg/1.0.0 (ArchTitan OS)";
constexpr const char* GENESIS_CHAIN_HASH =
    "0000000000000000000000000000000000000000000000000000000000000000";

class TitanError : public std::runtime_error {
public:
    explicit TitanError(const std::string& msg, int code = 1)
        : std::runtime_error(msg), exit_code_(code) {}
    int exit_code() const noexcept { return exit_code_; }
private:
    int exit_code_;
};

class UsageError : public TitanError {
public:
    explicit UsageError(const std::string& msg) : TitanError(msg, 2) {}
};

class ValidationError : public TitanError {
public:
    explicit ValidationError(const std::string& msg) : TitanError(msg, 3) {}
};

class SecurityError : public TitanError {
public:
    explicit SecurityError(const std::string& msg) : TitanError(msg, 4) {}
};

class RepositoryError : public TitanError {
public:
    explicit RepositoryError(const std::string& msg) : TitanError(msg, 5) {}
};

class ResolutionError : public TitanError {
public:
    explicit ResolutionError(const std::string& msg) : TitanError(msg, 6) {}
};

class DatabaseError : public TitanError {
public:
    explicit DatabaseError(const std::string& msg) : TitanError(msg, 7) {}
};

class TransactionError : public TitanError {
public:
    explicit TransactionError(const std::string& msg) : TitanError(msg, 8) {}
};

std::string sha256_bytes(const void* data, std::size_t len);
std::string sha256_string(const std::string& text);
std::string sha256_file(const std::filesystem::path& path);

std::string safe_relpath(const std::string& raw);
std::vector<std::string> normalize_prefixes(const std::vector<std::string>& raw);
bool is_allowed_path(const std::string& relpath, const std::vector<std::string>& allowed_prefixes);
void validate_allowed_path(const std::string& relpath, const std::vector<std::string>& allowed_prefixes);
std::string resolve_symlink_target(const std::string& link_relpath, const std::string& target);

uint32_t mode_from_string(const std::string& mode_str);
std::string mode_to_string(uint32_t mode);
std::string now_iso();
std::string format_size(int64_t bytes);
std::string generate_tx_id();
std::string to_lower(std::string s);
std::string trim(const std::string& s);

nlohmann::json read_json_file(const std::filesystem::path& path, const std::string& what);
void atomic_write_bytes(const std::filesystem::path& path, const std::string& data, uint32_t mode = 0644);
void atomic_write_json(const std::filesystem::path& path, const nlohmann::json& j, uint32_t mode = 0644);

struct SubprocessResult {
    int exit_code = -1;
    std::string stdout_str;
    std::string stderr_str;
};

SubprocessResult run_process(
    const std::vector<std::string>& argv,
    const std::vector<std::pair<std::string, std::string>>& env_overrides = {},
    const std::optional<std::filesystem::path>& cwd = std::nullopt);

std::optional<std::string> find_executable(const std::string& name);

class FileLock {
public:
    explicit FileLock(const std::filesystem::path& lock_path);
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
private:
    int fd_ = -1;
};

}  // namespace titanpkg
