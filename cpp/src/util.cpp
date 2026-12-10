#include "../include/titanpkg/util.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <openssl/evp.h>

namespace fs = std::filesystem;

namespace titanpkg {

namespace {

std::string bytes_to_hex(const unsigned char* buf, unsigned int len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (unsigned int i = 0; i < len; ++i) {
        out.push_back(kHex[(buf[i] >> 4) & 0xF]);
        out.push_back(kHex[buf[i] & 0xF]);
    }
    return out;
}

}  // namespace

std::string sha256_bytes(const void* data, std::size_t len) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) throw TitanError("failed to allocate EVP_MD_CTX");
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int hash_len = 0;
    bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
              EVP_DigestUpdate(ctx, data, len) == 1 &&
              EVP_DigestFinal_ex(ctx, hash, &hash_len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) throw TitanError("SHA-256 digest computation failed");
    return bytes_to_hex(hash, hash_len);
}

std::string sha256_string(const std::string& text) {
    return sha256_bytes(text.data(), text.size());
}

std::string sha256_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw TitanError("cannot open file for hashing: " + path.string());
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) throw TitanError("failed to allocate EVP_MD_CTX");
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
        EVP_MD_CTX_free(ctx);
        throw TitanError("EVP_DigestInit_ex failed");
    }
    std::array<char, 65536> buf{};
    while (in.good()) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        std::streamsize n = in.gcount();
        if (n > 0) {
            if (EVP_DigestUpdate(ctx, buf.data(), static_cast<std::size_t>(n)) != 1) {
                EVP_MD_CTX_free(ctx);
                throw TitanError("EVP_DigestUpdate failed");
            }
        }
    }
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int hash_len = 0;
    bool ok = EVP_DigestFinal_ex(ctx, hash, &hash_len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) throw TitanError("EVP_DigestFinal_ex failed");
    return bytes_to_hex(hash, hash_len);
}

std::string safe_relpath(const std::string& raw) {
    if (raw.empty()) throw SecurityError("empty path");
    if (raw.find('\0') != std::string::npos) throw SecurityError("NUL byte in path");
    std::string s = raw;
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    while (s.size() >= 2 && s[0] == '.' && s[1] == '/') s.erase(0, 2);

    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == '/') ++i;
        if (i >= s.size()) break;
        std::size_t j = s.find('/', i);
        std::string comp = (j == std::string::npos) ? s.substr(i) : s.substr(i, j - i);
        if (comp == "..") {
            throw SecurityError("path traversal ('..') rejected: " + raw);
        }
        if (comp != "." && !comp.empty()) {
            parts.push_back(std::move(comp));
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    if (parts.empty()) throw SecurityError("path resolves to empty root: " + raw);
    std::string out;
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k > 0) out.push_back('/');
        out += parts[k];
    }
    return out;
}

std::vector<std::string> normalize_prefixes(const std::vector<std::string>& raw) {
    std::vector<std::string> out;
    for (const auto& item : raw) {
        std::string p = safe_relpath(item);
        if (p.back() != '/') p.push_back('/');
        if (std::find(out.begin(), out.end(), p) == out.end()) {
            out.push_back(std::move(p));
        }
    }
    return out;
}

bool is_allowed_path(const std::string& relpath, const std::vector<std::string>& allowed_prefixes) {
    std::string p = safe_relpath(relpath);
    for (const auto& prefix : allowed_prefixes) {
        if (prefix.empty()) continue;
        std::string norm = prefix;
        if (norm.back() != '/') norm.push_back('/');
        if (p.rfind(norm, 0) == 0) return true;
        // Also allow exact match without trailing slash (e.g. usr/lib/libTitanUI.so)
        if (norm.size() > 1 && p == norm.substr(0, norm.size() - 1)) return true;
    }
    return false;
}

void validate_allowed_path(const std::string& relpath, const std::vector<std::string>& allowed_prefixes) {
    if (!is_allowed_path(relpath, allowed_prefixes)) {
        throw SecurityError("path outside allowed_prefixes: " + relpath);
    }
}

std::string resolve_symlink_target(const std::string& link_relpath, const std::string& target) {
    if (target.empty()) throw SecurityError("empty symlink target for " + link_relpath);
    if (target.find('\0') != std::string::npos) throw SecurityError("NUL in symlink target");
    if (target.front() == '/') {
        return safe_relpath(target);
    }
    fs::path parent = fs::path(safe_relpath(link_relpath)).parent_path();
    fs::path combined = (parent / target).lexically_normal();
    std::string s = combined.generic_string();
    if (s.rfind("..", 0) == 0) {
        throw SecurityError("symlink escapes root: " + link_relpath + " -> " + target);
    }
    return safe_relpath(s);
}

uint32_t mode_from_string(const std::string& mode_str) {
    if (mode_str.size() < 3 || mode_str.size() > 4) {
        throw ValidationError("invalid file mode: " + mode_str);
    }
    uint32_t val = 0;
    for (char c : mode_str) {
        if (c < '0' || c > '7') throw ValidationError("invalid octal mode: " + mode_str);
        val = (val << 3) | static_cast<uint32_t>(c - '0');
    }
    return val & 07777u;
}

std::string mode_to_string(uint32_t mode) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%04o", mode & 07777u);
    return std::string(buf);
}

std::string now_iso() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    return std::string(buf);
}

std::string format_size(int64_t bytes) {
    if (bytes <= 0) return "-";
    static constexpr const char* kUnits[] = {"B", "KiB", "MiB", "GiB"};
    double val = static_cast<double>(bytes);
    int u = 0;
    while (val >= 1024.0 && u < 3) {
        val /= 1024.0;
        ++u;
    }
    std::ostringstream oss;
    if (u == 0) {
        oss << bytes << " B";
    } else {
        oss << std::fixed << std::setprecision(1) << val << " " << kUnits[u];
    }
    return oss.str();
}

std::string generate_tx_id() {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    std::uniform_int_distribution<uint64_t> dist;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%012llx",
                  static_cast<unsigned long long>(dist(gen) & 0xffffffffffffULL));
    return std::string(buf);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim(const std::string& s) {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

nlohmann::json read_json_file(const fs::path& path, const std::string& what) {
    std::ifstream in(path);
    if (!in) throw UsageError("cannot read " + what + " " + path.string());
    try {
        nlohmann::json j;
        in >> j;
        return j;
    } catch (const std::exception& e) {
        throw ValidationError("invalid JSON in " + what + " " + path.string() + ": " + e.what());
    }
}

void atomic_write_bytes(const fs::path& path, const std::string& data, uint32_t mode) {
    if (path.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
    }
    std::string tmpl = (path.parent_path() / ("." + path.filename().string() + ".XXXXXX")).string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    int fd = mkstemp(buf.data());
    if (fd < 0) {
        throw TransactionError("mkstemp failed for " + path.string() + ": " + std::strerror(errno));
    }
    std::string temp_path(buf.data());
    try {
        std::size_t written = 0;
        while (written < data.size()) {
            ssize_t n = ::write(fd, data.data() + written, data.size() - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                throw TransactionError("write failed for " + path.string() + ": " + std::strerror(errno));
            }
            written += static_cast<std::size_t>(n);
        }
        ::fsync(fd);
        ::fchmod(fd, static_cast<mode_t>(mode));
        ::close(fd);
        fd = -1;
        if (::rename(temp_path.c_str(), path.c_str()) != 0) {
            throw TransactionError("rename failed for " + path.string() + ": " + std::strerror(errno));
        }
    } catch (...) {
        if (fd >= 0) ::close(fd);
        ::unlink(temp_path.c_str());
        throw;
    }
}

void atomic_write_json(const fs::path& path, const nlohmann::json& j, uint32_t mode) {
    atomic_write_bytes(path, j.dump(2) + "\n", mode);
}

std::optional<std::string> find_executable(const std::string& name) {
    if (name.find('/') != std::string::npos) {
        if (::access(name.c_str(), X_OK) == 0) return name;
        return std::nullopt;
    }
    const char* path_env = std::getenv("PATH");
    std::string path_str = path_env ? path_env : "/usr/local/bin:/usr/bin:/bin";
    std::size_t start = 0;
    while (start <= path_str.size()) {
        std::size_t colon = path_str.find(':', start);
        std::string dir = (colon == std::string::npos) ? path_str.substr(start) : path_str.substr(start, colon - start);
        if (!dir.empty()) {
            fs::path cand = fs::path(dir) / name;
            if (::access(cand.c_str(), X_OK) == 0 && fs::is_regular_file(cand)) {
                return cand.string();
            }
        }
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return std::nullopt;
}

SubprocessResult run_process(
    const std::vector<std::string>& argv,
    const std::vector<std::pair<std::string, std::string>>& env_overrides,
    const std::optional<fs::path>& cwd) {
    if (argv.empty()) throw TitanError("empty subprocess argv");
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        if (err_pipe[0] >= 0) { ::close(err_pipe[0]); ::close(err_pipe[1]); }
        throw TitanError("pipe() failed");
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        throw TitanError("fork() failed");
    }
    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::close(devnull);
        }
        if (cwd.has_value()) {
            if (::chdir(cwd->c_str()) != 0) _exit(126);
        }
        for (const auto& [k, v] : env_overrides) {
            ::setenv(k.c_str(), v.c_str(), 1);
        }
        std::vector<char*> c_argv;
        c_argv.reserve(argv.size() + 1);
        for (const auto& s : argv) c_argv.push_back(const_cast<char*>(s.c_str()));
        c_argv.push_back(nullptr);
        ::execvp(c_argv[0], c_argv.data());
        _exit(127);
    }

    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    SubprocessResult res;
    auto drain = [](int fd, std::string& dst) {
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n > 0) dst.append(buf, static_cast<std::size_t>(n));
            else if (n == 0) break;
            else if (errno != EINTR) break;
        }
    };
    // Read both descriptors non-blockingly via select to avoid pipe deadlocks
    int maxfd = std::max(out_pipe[0], err_pipe[0]);
    bool out_open = true, err_open = true;
    while (out_open || err_open) {
        fd_set rfds;
        FD_ZERO(&rfds);
        if (out_open) FD_SET(out_pipe[0], &rfds);
        if (err_open) FD_SET(err_pipe[0], &rfds);
        int rv = ::select(maxfd + 1, &rfds, nullptr, nullptr, nullptr);
        if (rv < 0) {
            if (errno == EINTR) continue;
            break;
        }
        char buf[4096];
        if (out_open && FD_ISSET(out_pipe[0], &rfds)) {
            ssize_t n = ::read(out_pipe[0], buf, sizeof(buf));
            if (n > 0) res.stdout_str.append(buf, static_cast<std::size_t>(n));
            else if (n == 0 || (n < 0 && errno != EINTR)) out_open = false;
        }
        if (err_open && FD_ISSET(err_pipe[0], &rfds)) {
            ssize_t n = ::read(err_pipe[0], buf, sizeof(buf));
            if (n > 0) res.stderr_str.append(buf, static_cast<std::size_t>(n));
            else if (n == 0 || (n < 0 && errno != EINTR)) err_open = false;
        }
    }
    (void)drain;
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) res.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) res.exit_code = 128 + WTERMSIG(status);
    else res.exit_code = -1;
    return res;
}

FileLock::FileLock(const fs::path& lock_path) {
    if (lock_path.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(lock_path.parent_path(), ec);
    }
    fd_ = ::open(lock_path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd_ < 0) {
        throw DatabaseError("cannot open lock file " + lock_path.string() + ": " + std::strerror(errno));
    }
    if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd_);
        fd_ = -1;
        throw DatabaseError("cannot acquire transaction lock " + lock_path.string() +
                            ": another titanpkg process is running");
    }
    if (::ftruncate(fd_, 0) == 0) {
        std::string pid_str = std::to_string(::getpid()) + "\n";
        (void)::write(fd_, pid_str.data(), pid_str.size());
    }
}

FileLock::~FileLock() {
    if (fd_ >= 0) {
        ::flock(fd_, LOCK_UN);
        ::close(fd_);
    }
}

}  // namespace titanpkg
