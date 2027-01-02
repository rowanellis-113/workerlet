// LocalDevHost implementation (docs/design/config-v2.md §5).
// Composes GenerationPool + ManagedListener + RoutingTable on all platforms.

#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0A00
#endif

#include "host/local_dev_host.h"

#include "host/safe_fd_read.h"
#include "common/protocol.h"

#include "workerlet/runtime.h"
#include "runtime/client_inspector.h"
#include "host/active_state.h"
#include "host/binding_compile.h"
#include "host/binding_registry.h"
#include "host/bytecode_attestation.h"
#include "host/config.h"
#include "host/generation_identity.h"
#include "host/generation_pool.h"
#include "host/inspector_service.h"
#include "host/json_codec.h"
#include "host/local_bytecode_cache.h"
#include "host/managed_fs.h"
#include "host/managed_listener.h"
#include "host/metrics.h"
#include "host/outbound_channel_dispatcher.h"
#include "host/policy_compiler.h"
#include "host/process_snapshot.h"
#include "host/resource_diagnostics.h"
#include "host/routing_snapshot.h"
#include "host/structured_log.h"
#include "host/trusted_key_store.h"
#include "host/units.h"
#include "host/worker_executor.h"
#include "host/worker_launch_builder.h"
#include "host/worker_recovery.h"
#include "common/json_escape.h"
#include "host/net_target.h"
#include "common/win32_compat.h"

#include <jansson.h>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/system/error_code.hpp>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <winsock2.h>
#include <windows.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace workerlet::host {

namespace asio = boost::asio;

namespace {

constexpr std::size_t kMaxLocalConfigBytes = 1024U * 1024U;
constexpr std::size_t kMaxLocalBundleBytes = 64U * 1024U * 1024U;
constexpr std::size_t kMaxLocalSecretBytes = 16U * 1024U;
constexpr std::size_t kMaxLocalSecretKeyIdBytes = 128U;

#if defined(_WIN32)
std::atomic<HANDLE> g_local_dev_term_event{nullptr};
std::atomic<HANDLE> g_local_dev_done_event{nullptr};

BOOL WINAPI local_dev_console_handler(DWORD ctrl_type) {
    switch (ctrl_type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_SHUTDOWN_EVENT: {
        const HANDLE event = g_local_dev_term_event.load(std::memory_order_acquire);
        if (event != nullptr) {
            SetEvent(event);
        }
        if (ctrl_type == CTRL_CLOSE_EVENT || ctrl_type == CTRL_SHUTDOWN_EVENT) {
            const HANDLE done = g_local_dev_done_event.load(std::memory_order_acquire);
            if (done != nullptr) {
                (void)WaitForSingleObject(done, 4500);
            }
        }
        return TRUE;
    }
    default:
        return FALSE;
    }
}
#endif

enum class ReadOutcome { kOk, kMissing, kFailed };

bool valid_local_entry_name(const std::string& entry) {
    if (entry.empty() || entry.size() > 1024 || entry.front() == '/' || entry.back() == '/' ||
        entry.find('\\') != std::string::npos || entry.find(':') != std::string::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start < entry.size()) {
        const std::size_t slash = entry.find('/', start);
        const std::size_t end = slash == std::string::npos ? entry.size() : slash;
        const std::string_view segment(entry.data() + start, end - start);
        if (!is_valid_managed_component(segment)) {
            return false;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

// Opens the anchored local application directory via ManagedDir::open_local_root
// so workerlet.json and bundle.mjs share a pinned trust boundary without
// maintaining a duplicate Win32/POSIX directory-anchoring stack.
ReadOutcome open_local_app_dir(const std::string& path, ManagedDir* out, std::string* error) {
    ManagedFsError code = ManagedFsError::kOk;
    if (ManagedDir::open_local_root(path, out, nullptr, &code)) {
        return ReadOutcome::kOk;
    }
    switch (code) {
    case ManagedFsError::kNotFound:
        return ReadOutcome::kMissing;
    case ManagedFsError::kSymlinkOrReparse:
#if defined(_WIN32)
        *error = path + " is a reparse point. Use a directory without a symbolic link or junction";
#else
        *error = path + " is a symbolic link. Use the real application directory";
#endif
        return ReadOutcome::kFailed;
    case ManagedFsError::kNotRegularOrDir:
        *error = path + " is not a directory";
        return ReadOutcome::kFailed;
    case ManagedFsError::kPermissionOrOwner:
#if !defined(_WIN32)
        *error = path + " must be owned by the current user (UID " + std::to_string(geteuid()) +
                 ") or root";
#else
        *error = "cannot open " + path;
#endif
        return ReadOutcome::kFailed;
    case ManagedFsError::kInvalidName:
        *error = "invalid directory path";
        return ReadOutcome::kFailed;
    default:
        *error = "cannot open " + path;
        return ReadOutcome::kFailed;
    }
}

ReadOutcome read_dir_file_safe(const ManagedDir& dir, const std::string& child_name,
                               const std::string& display_label, std::size_t max_bytes,
                               const char* cap_label, std::vector<std::uint8_t>* out,
                               std::string* error) {
    if (!is_valid_managed_component(child_name)) {
        *error = display_label + ": invalid file name";
        return ReadOutcome::kFailed;
    }
    if (!dir.is_open()) {
        return ReadOutcome::kMissing;
    }
    switch (dir.read_local_regular_file(child_name, max_bytes, out)) {
    case ManagedFsError::kOk:
        return ReadOutcome::kOk;
    case ManagedFsError::kNotFound:
        return ReadOutcome::kMissing;
    case ManagedFsError::kInvalidName:
        *error = display_label + ": invalid file name";
        return ReadOutcome::kFailed;
    case ManagedFsError::kSymlinkOrReparse:
#if defined(_WIN32)
        *error = display_label + " is a reparse point. Use a regular file";
#else
        *error = display_label + " is a symbolic link. Use a regular file";
#endif
        return ReadOutcome::kFailed;
    case ManagedFsError::kNotRegularOrDir:
        *error = display_label + " is not a regular file";
        return ReadOutcome::kFailed;
    case ManagedFsError::kPermissionOrOwner:
#if !defined(_WIN32)
        *error = display_label + " must be owned by the current user (UID " +
                 std::to_string(geteuid()) + ") or root";
#else
        *error = "cannot open " + display_label;
#endif
        return ReadOutcome::kFailed;
    case ManagedFsError::kTooLarge:
        *error = display_label + " exceeds the " + cap_label;
        return ReadOutcome::kFailed;
    case ManagedFsError::kChangedDuringRead:
        *error = display_label + " changed while being read";
        return ReadOutcome::kFailed;
    default:
        *error = "cannot read " + display_label;
        return ReadOutcome::kFailed;
    }
}

ReadOutcome read_local_file_safe(const std::string& path, std::size_t max_bytes,
                                 const char* cap_label, std::vector<std::uint8_t>* out,
                                 std::string* error) {
    if (path.empty() || path.find('\0') != std::string::npos) {
        *error = "invalid file path";
        return ReadOutcome::kFailed;
    }
    int fd = -1;
#if defined(_WIN32)
    switch (open_regular_file_no_reparse(path, /*allow_shared_write=*/true, &fd)) {
    case Win32OpenStatus::kOk:
        break;
    case Win32OpenStatus::kInvalidEncoding:
        *error = "cannot encode " + path;
        return ReadOutcome::kFailed;
    case Win32OpenStatus::kMissing:
        return ReadOutcome::kMissing;
    case Win32OpenStatus::kReparsePoint:
        *error = path + " is a reparse point. Use a regular file";
        return ReadOutcome::kFailed;
    case Win32OpenStatus::kInspectFailed:
        *error = "cannot inspect " + path;
        return ReadOutcome::kFailed;
    case Win32OpenStatus::kOpenFailed:
        *error = "cannot open " + path;
        return ReadOutcome::kFailed;
    }
#else
    fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            return ReadOutcome::kMissing;
        }
        *error = (errno == ELOOP) ? path + " is a symbolic link. Use a regular file"
                                  : "cannot open " + path;
        return ReadOutcome::kFailed;
    }
    struct stat owner_st = {};
    if (fstat(fd, &owner_st) != 0) {
        close(fd);
        *error = "cannot stat " + path;
        return ReadOutcome::kFailed;
    }
    if (!S_ISREG(owner_st.st_mode)) {
        close(fd);
        *error = path + " is not a regular file";
        return ReadOutcome::kFailed;
    }
    if (owner_st.st_uid != geteuid() && owner_st.st_uid != 0) {
        close(fd);
        *error = path + " must be owned by the current user (UID " + std::to_string(geteuid()) +
                 ") or root";
        return ReadOutcome::kFailed;
    }
#endif
    const ReadFdStatus status = read_regular_fd_bounded(fd, max_bytes, out);
    close(fd);
    switch (status) {
    case ReadFdStatus::kOk:
        return ReadOutcome::kOk;
    case ReadFdStatus::kStatFailed:
        *error = "cannot stat " + path;
        return ReadOutcome::kFailed;
    case ReadFdStatus::kNotRegular:
        *error = path + " is not a regular file";
        return ReadOutcome::kFailed;
    case ReadFdStatus::kTooLarge:
        *error = path + " exceeds the " + cap_label;
        return ReadOutcome::kFailed;
    case ReadFdStatus::kReadFailed:
        *error = "cannot read " + path;
        return ReadOutcome::kFailed;
    case ReadFdStatus::kChangedDuringRead:
        *error = path + " changed while being read";
        return ReadOutcome::kFailed;
    }
    return ReadOutcome::kFailed;
}

bool valid_application_id(const std::string& application) { return valid_tenant_id(application); }

bool valid_local_secret_key_id(const std::string& key_id) {
    return key_id.size() <= kMaxLocalSecretKeyIdBytes && valid_secret_key_id_ascii(key_id);
}

bool valid_local_secret_value(const std::vector<std::uint8_t>& value) {
    if (value.size() > kMaxLocalSecretBytes) {
        return false;
    }
    const std::string_view bytes(reinterpret_cast<const char*>(value.data()), value.size());
    if (bytes.find('\0') != std::string_view::npos) {
        return false;
    }
    return workerlet::protocol::is_valid_utf8(value.data(), value.size());
}

bool read_secret_literal(const std::string& secrets_dir, const std::string& key_id,
                         const std::string& context_label, std::string* out_value,
                         std::string* error) {
    if (!valid_local_secret_key_id(key_id)) {
        *error = context_label + ": invalid valueFrom key id";
        return false;
    }
    const std::string secret_path = (std::filesystem::path(secrets_dir) / key_id).string();
    std::vector<std::uint8_t> secret_bytes;
    const ReadOutcome outcome =
        read_local_file_safe(secret_path, kMaxLocalSecretBytes,
                             "16 KiB limit of NUL-free UTF-8 text", &secret_bytes, error);
    if (outcome == ReadOutcome::kMissing) {
        *error = context_label + ": cannot find secret \"" + key_id + "\" in " + secrets_dir;
        return false;
    }
    if (outcome != ReadOutcome::kOk) {
        *error = context_label + ": valueFrom \"" + key_id + "\": " + *error;
        return false;
    }
    if (!valid_local_secret_value(secret_bytes)) {
        *error = context_label + ": valueFrom \"" + key_id +
                 "\": value must be at most 16384 bytes of NUL-free UTF-8 text";
        return false;
    }
    out_value->assign(reinterpret_cast<const char*>(secret_bytes.data()), secret_bytes.size());
    return true;
}

HostPolicy make_permissive_local_host(const AppRequest& app, bool strict_sandbox,
                                      std::uint32_t max_workers) {
    HostPolicy host;
    host.strict_sandbox = strict_sandbox;
    host.module_allowlist = app.modules;
    for (const AppRequest::EnvRequest& request : app.env) {
        host.env_patterns.push_back(request.name);
    }
    host.fs_read_roots = app.fs_read;
    host.fetch_targets = app.fetch;
    host.storage_allowed = app.storage;
    host.storage_namespaces = app.storage_namespaces;
    host.stdio_allowed = app.stdio;
    host.stdio_streams = app.stdio_streams;
    host.max_workers = std::max<std::uint32_t>(1U, max_workers);
    return host;
}

std::string make_file_url_from_path(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::path abs = std::filesystem::absolute(path, ec);
    if (ec) {
        abs = path;
    }
    const std::u8string raw_u8 = abs.generic_u8string();
    std::string encoded;
    encoded.reserve(raw_u8.size() + 16);
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (const char8_t ch8 : raw_u8) {
        const unsigned char byte = static_cast<unsigned char>(ch8);
        const bool safe = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
                          (byte >= '0' && byte <= '9') || byte == '/' || byte == ':' ||
                          byte == '-' || byte == '.' || byte == '_' || byte == '~' || byte == '!' ||
                          byte == '$' || byte == '&' || byte == '\'' || byte == '(' ||
                          byte == ')' || byte == '*' || byte == '+' || byte == ',' || byte == ';' ||
                          byte == '=' || byte == '@';
        if (safe) {
            encoded.push_back(static_cast<char>(byte));
        } else {
            encoded.push_back('%');
            encoded.push_back(kHex[byte >> 4]);
            encoded.push_back(kHex[byte & 0x0F]);
        }
    }
    return std::string("file://") + (!encoded.empty() && encoded.front() == '/' ? "" : "/") +
           encoded;
}

std::string extract_host_from_tcp(std::string_view tcp_text) {
    std::string host;
    std::uint16_t port = 0;
    if (!tcp_text.empty() && tcp_text.front() == '[' && tcp_text.back() == ']') {
        return std::string(tcp_text.substr(1, tcp_text.size() - 2));
    }
    if (workerlet::parse_tcp_endpoint(std::string(tcp_text), &host, &port,
                                      /*allow_zero_port=*/true)) {
        return host;
    }
    return std::string(tcp_text);
}

std::string format_host_port(std::string_view host, std::uint16_t port) {
    if (host.find(':') != std::string_view::npos && (host.empty() || host.front() != '[')) {
        return "[" + std::string(host) + "]:" + std::to_string(port);
    }
    return std::string(host) + ":" + std::to_string(port);
}

std::string probe_connect_address(std::string_view bound_host) {
    if (bound_host == "0.0.0.0" || bound_host.empty()) {
        return "127.0.0.1";
    }
    if (bound_host == "::") {
        return "::1";
    }
    return std::string(bound_host);
}

bool probe_health_once(const std::string& address, std::uint16_t port, const std::string& target,
                       const std::string& host_header, const std::string& header_name,
                       const std::string& header_value, std::uint64_t timeout_ms,
                       std::string* error) {
    namespace beast = boost::beast;
    namespace http = beast::http;
    beast::error_code ec;
    const asio::ip::address probe_address = asio::ip::make_address(address, ec);
    if (ec) {
        if (error != nullptr) {
            *error = "invalid probe address: " + address;
        }
        return false;
    }
    asio::io_context probe_io;
    beast::tcp_stream stream(probe_io);
    http::request<http::empty_body> req{http::verb::get, target, 11};
    req.set(http::field::host, host_header);
    req.set(http::field::connection, "close");
    if (!header_name.empty() && !header_value.empty()) {
        req.set(header_name, header_value);
    }
    beast::flat_buffer buffer;
    http::response_parser<http::empty_body> parser;
    parser.skip(true);
    stream.expires_after(std::chrono::milliseconds(timeout_ms));
    stream.async_connect(
        asio::ip::tcp::endpoint(probe_address, port), [&](beast::error_code connect_ec) {
            if (connect_ec) {
                ec = connect_ec;
                return;
            }
            http::async_write(stream, req, [&](beast::error_code write_ec, std::size_t) {
                if (write_ec) {
                    ec = write_ec;
                    return;
                }
                http::async_read_header(
                    stream, buffer, parser,
                    [&](beast::error_code read_ec, std::size_t) { ec = read_ec; });
            });
        });
    probe_io.run();
    beast::error_code close_ec;
    stream.socket().shutdown(asio::ip::tcp::socket::shutdown_both, close_ec);
    stream.close();
    if (ec) {
        if (error != nullptr) {
            *error =
                ec == beast::error::timeout ? "probe timed out" : ("probe failed: " + ec.message());
        }
        return false;
    }
    const unsigned status = parser.get().result_int();
    if (status < 200 || status >= 300) {
        if (error != nullptr) {
            *error = "health check returned " + std::to_string(status);
        }
        return false;
    }
    return true;
}

bool write_ready_line(int ready_fd, const std::string& application, const std::string& address,
                      std::uint16_t port, std::string* error) {
    if (ready_fd < 0) {
        return true;
    }
    const std::string line = "{\"schema\":\"workerlet-ready-v1\",\"app\":\"" +
                             workerlet::json_escape(application) + "\",\"address\":\"" +
                             workerlet::json_escape(address) +
                             "\",\"port\":" + std::to_string(port) + "}\n";
    std::size_t offset = 0;
    while (offset < line.size()) {
#if defined(_WIN32)
        const ssize_t written =
            workerlet::win32::write_any_fd(ready_fd, line.data() + offset, line.size() - offset);
#else
        const ssize_t written = ::write(ready_fd, line.data() + offset, line.size() - offset);
#endif
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            if (error != nullptr) {
                *error = "failed to publish READY record to --ready-fd";
            }
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

struct LocalWorkerLaunchSpec {
    WorkerLaunchPlan plan;
    std::string source_name;
    bool trusted_bytecode = false;
    bool ipc_metrics_enabled = false;
    std::vector<std::uint8_t> bundle;
    ImmutableRoSourceHandle borrowed_source;
    std::vector<EffectiveBinding> bindings;
};

void emit_log(StructuredLog* log, LogLane lane, LogFields fields) {
    if (log != nullptr) {
        log->log(lane, std::move(fields));
    }
}

} // namespace

bool discover_sibling_worker_path(std::string* out_path) {
    if (out_path == nullptr) {
        return false;
    }
    std::filesystem::path self_path;
#if defined(_WIN32)
    std::wstring wide_buf(32768, L'\0');
    const DWORD len =
        GetModuleFileNameW(nullptr, wide_buf.data(), static_cast<DWORD>(wide_buf.size()));
    if (len == 0 || len >= wide_buf.size()) {
        return false;
    }
    wide_buf.resize(len);
    std::string utf8_self;
    if (!workerlet::win32::wide_to_utf8(wide_buf, &utf8_self) || utf8_self.empty()) {
        return false;
    }
    self_path = std::filesystem::path(utf8_self);
    const std::filesystem::path candidate = self_path.parent_path() / "workerlet-core.exe";
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) {
        return false;
    }
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) {
        return false;
    }
    std::error_code canonical_ec;
    self_path = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), canonical_ec);
    if (canonical_ec) {
        self_path = std::filesystem::path(buf.c_str());
    }
    const std::filesystem::path candidate = self_path.parent_path() / "workerlet-core";
#else
    char buf[PATH_MAX];
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len <= 0) {
        return false;
    }
    buf[len] = '\0';
    self_path = std::filesystem::path(buf);
    const std::filesystem::path candidate = self_path.parent_path() / "workerlet-core";
#endif
    std::error_code ec;
    if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
        return false;
    }
    *out_path = candidate.string();
    return true;
}

class LocalDevHostImpl : public std::enable_shared_from_this<LocalDevHostImpl> {
  public:
    explicit LocalDevHostImpl(LocalDevHostOptions options)
        : options_(std::move(options)), routing_(std::make_shared<RoutingTable>()) {}

    ~LocalDevHostImpl() {
        request_stop();
        std::string ignored;
        wait(&ignored);
    }

    bool start(const std::vector<std::uint8_t>* inline_bundle, std::string* error);
    void request_stop();
    void begin_drain(std::uint64_t deadline_ms);
    bool wait(std::string* error);
    int run(const std::vector<std::uint8_t>* inline_bundle);

    std::uint16_t bound_port() const { return bound_port_.load(std::memory_order_acquire); }

    std::uint16_t inspector_bound_port() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return inspector_service_ ? inspector_service_->bound_port() : 0;
    }

    std::string inspector_http_base_url() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return inspector_service_ ? inspector_service_->http_base_url() : std::string();
    }

    std::string selected_artifact() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return selected_artifact_;
    }

    std::string fallback_reason() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return fallback_reason_;
    }

    std::size_t active_workers() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return pool_ ? static_cast<std::size_t>(pool_->ready_workers()) : 0U;
    }

    std::vector<workerlet::WorkerExitStatus> worker_exit_statuses() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return pool_ ? pool_->worker_exit_statuses() : cached_exit_statuses_;
    }

    LocalDevHost::DrainMetrics drain_metrics() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        LocalDevHost::DrainMetrics metrics;
        metrics.draining = draining_;
        metrics.finished = drain_finished_;
        metrics.forced_cancellations =
            draining_ ? (pool_ ? pool_->forced_drain_cancellations() : cached_forced_cancellations_)
                      : 0;
        if (draining_) {
            const auto end = drain_finished_ ? drain_ended_at_ : std::chrono::steady_clock::now();
            metrics.total_ms = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(end - drain_began_at_)
                    .count());
        }
        return metrics;
    }

    bool stop_requested() const { return stop_requested_.load(std::memory_order_acquire); }
    StructuredLog* log() const { return options_.log; }

  private:
    struct LoadedLocalArtifacts {
        std::string workerlet_label;
        std::string entry_name = "bundle.mjs";
        std::filesystem::path bundle_path;
        AppRequest app;
        std::vector<AppBindingRequest> binding_requests;
        std::vector<std::uint8_t> bundle_bytes;
        std::optional<std::vector<std::uint8_t>> qjsb_bytes;
        std::optional<std::vector<std::uint8_t>> qjsb_attestation_bytes;
        std::optional<std::vector<std::uint8_t>> qjsb_sig_bytes;
    };

    struct ResolvedLocalConfig {
        bool has_host_config = false;
        ParsedHostConfig host_cfg;
        ListenerConfig listener_cfg;
        ChannelBudgetLimits service_limits;
        PolicyCompileResult compiled;
        std::vector<EffectiveBinding> compiled_bindings;
        ResolvedRecoveryPolicy recovery_resolved;
        bool use_trusted_bytecode = false;
        std::string selected_artifact = "source";
        std::string fallback_reason;
        std::string attested_source_name;
    };

    bool load_local_artifacts(const std::vector<std::uint8_t>* inline_bundle,
                              LoadedLocalArtifacts* out, std::string* error);
    bool resolve_local_config_and_policy(const std::string& app_id,
                                         const std::string& bytecode_version,
                                         const LoadedLocalArtifacts& artifacts,
                                         ResolvedLocalConfig* out, std::string* error);
    bool start_local_inspector_service(GenerationPoolOptions* pool_options,
                                       std::shared_ptr<InspectorService>* out_service,
                                       std::string* error);

    bool fail_start(std::string* out_error, std::string message) {
        if (out_error != nullptr) {
            *out_error = std::move(message);
        }
        return false;
    }

    LocalDevHostOptions options_;
    std::shared_ptr<RoutingTable> routing_;

    mutable std::mutex state_mutex_;
    bool started_ = false;
    bool draining_ = false;
    bool drain_finished_ = false;
    bool drain_had_live_workers_ = false;
    std::chrono::steady_clock::time_point drain_began_at_{};
    std::chrono::steady_clock::time_point drain_ended_at_{};
    std::uint64_t drain_deadline_ms_ = 0;

    std::shared_ptr<OutboundChannelDispatcher> outbound_dispatcher_;
    std::shared_ptr<GenerationPool> pool_;
    std::unique_ptr<ManagedListener> listener_;
    std::shared_ptr<InspectorService> inspector_service_;
    std::string selected_artifact_ = "source";
    std::string fallback_reason_;
    std::vector<workerlet::WorkerExitStatus> cached_exit_statuses_;
    std::uint64_t cached_forced_cancellations_ = 0;
    std::atomic<std::uint16_t> bound_port_{0};
    std::atomic<bool> stop_requested_{false};
    std::once_flag wait_once_;
    bool wait_result_ = true;
    int start_exit_code_ = 2;
};

bool LocalDevHostImpl::load_local_artifacts(const std::vector<std::uint8_t>* inline_bundle,
                                            LoadedLocalArtifacts* out, std::string* error) {
    // 1. Read and schema-validate workerlet.json (inline override or app_dir/workerlet.json),
    // anchoring the app directory identity before reading either workerlet.json or the bundle.
    std::vector<std::uint8_t> workerlet_bytes;
    std::filesystem::path resolved_json_dir = options_.app_dir.empty()
                                                  ? std::filesystem::path(".")
                                                  : std::filesystem::path(options_.app_dir);
    std::string json_filename = "workerlet.json";
    const bool need_disk_json = !options_.workerlet_json_text.has_value();
    const bool need_disk_bundle = (inline_bundle == nullptr);
    if (need_disk_json) {
        if (!options_.workerlet_json_path.empty()) {
            const std::filesystem::path json_path(options_.workerlet_json_path);
            out->workerlet_label = json_path.string();
            json_filename = json_path.filename().string();
            if (json_path.has_parent_path()) {
                resolved_json_dir = json_path.parent_path();
            } else {
                resolved_json_dir = std::filesystem::path(".");
            }
        } else {
            out->workerlet_label = (resolved_json_dir / json_filename).string();
        }
    } else {
        out->workerlet_label =
            !options_.workerlet_json_path.empty() ? options_.workerlet_json_path : "workerlet.json";
    }

    ManagedDir app_dir_guard;
    if (need_disk_json || need_disk_bundle) {
        std::string dir_error;
        const ReadOutcome dir_outcome =
            open_local_app_dir(resolved_json_dir.string(), &app_dir_guard, &dir_error);
        if (dir_outcome == ReadOutcome::kFailed) {
            return fail_start(error, dir_error);
        }
    }

    if (!need_disk_json) {
        workerlet_bytes.assign(options_.workerlet_json_text->begin(),
                               options_.workerlet_json_text->end());
    } else {
        std::string read_error;
        const ReadOutcome outcome = read_dir_file_safe(
            app_dir_guard, json_filename, out->workerlet_label, kMaxLocalConfigBytes,
            "1 MiB workerlet.json cap", &workerlet_bytes, &read_error);
        if (outcome == ReadOutcome::kMissing) {
            return fail_start(error, "cannot find " + out->workerlet_label);
        } else if (outcome != ReadOutcome::kOk) {
            return fail_start(error, read_error);
        }
    }

    const std::string workerlet_text(workerlet_bytes.begin(), workerlet_bytes.end());
    const ConfigValidationResult app_valid =
        validate_config_json(ConfigDocument::kApplication, workerlet_text);
    if (!app_valid.ok) {
        const std::string& path =
            app_valid.error.path.empty() ? std::string("<root>") : app_valid.error.path;
        return fail_start(error, out->workerlet_label + " rejected at " + path + ": " +
                                     app_valid.error.message);
    }

    // 2. Extract optional "entry" and resolve bundle bytes safely.
    {
        json_error_t parse_err;
        UniqueJson root(json_loadb(workerlet_text.data(), workerlet_text.size(),
                                   JSON_REJECT_DUPLICATES, &parse_err));
        if (!root || !json_is_object(root.get())) {
            return fail_start(error, out->workerlet_label + ": invalid workerlet.json");
        }
        json_t* entry = json_object_get(root.get(), "entry");
        if (json_is_string(entry)) {
            out->entry_name = json_string_value(entry);
            if (!valid_local_entry_name(out->entry_name)) {
                return fail_start(
                    error, out->workerlet_label +
                               ": entry must be a plain file name or relative path inside the app "
                               "directory");
            }
        }
    }

    std::string app_parse_error;
    if (!parse_app_request(workerlet_bytes, &out->app, &app_parse_error)) {
        return fail_start(error, out->workerlet_label + ": " + app_parse_error);
    }
    if (!parse_app_bindings(workerlet_bytes, &out->binding_requests, &app_parse_error)) {
        return fail_start(error, out->workerlet_label + ": " + app_parse_error);
    }

    out->bundle_path = resolved_json_dir / out->entry_name;
    if (!need_disk_bundle) {
        out->bundle_bytes = *inline_bundle;
    } else {
        std::string bundle_error;
        ReadOutcome bundle_outcome = ReadOutcome::kMissing;
        const std::size_t last_slash = out->entry_name.rfind('/');
        if (last_slash == std::string::npos) {
            bundle_outcome = read_dir_file_safe(
                app_dir_guard, out->entry_name, out->bundle_path.string(), kMaxLocalBundleBytes,
                "64 MiB bundle cap", &out->bundle_bytes, &bundle_error);
        } else {
            // Walk each relative subdirectory component safely without following
            // symlinks/junctions before reading the leaf file.
            std::filesystem::path cur_path = resolved_json_dir;
            ManagedDir cur_dir;
            ReadOutcome dir_outcome = ReadOutcome::kOk;
            std::size_t start = 0;
            while (start < last_slash) {
                const std::size_t next_slash = out->entry_name.find('/', start);
                const std::size_t seg_end =
                    next_slash == std::string::npos ? last_slash : next_slash;
                cur_path /= out->entry_name.substr(start, seg_end - start);
                dir_outcome = open_local_app_dir(cur_path.string(), &cur_dir, &bundle_error);
                if (dir_outcome != ReadOutcome::kOk) {
                    break;
                }
                start = seg_end + 1;
            }
            if (dir_outcome == ReadOutcome::kOk) {
                bundle_outcome = read_dir_file_safe(
                    cur_dir, out->entry_name.substr(last_slash + 1), out->bundle_path.string(),
                    kMaxLocalBundleBytes, "64 MiB bundle cap", &out->bundle_bytes, &bundle_error);
            } else {
                bundle_outcome = dir_outcome;
            }
        }
        if (bundle_outcome == ReadOutcome::kMissing) {
            return fail_start(error, "cannot find bundle " + out->bundle_path.string());
        }
        if (bundle_outcome != ReadOutcome::kOk) {
            return fail_start(error, bundle_error);
        }
        if (options_.artifact_mode != LocalArtifactMode::kSource) {
            auto read_optional_artifact =
                [&](const std::string& filename, std::size_t cap, const char* cap_label,
                    std::optional<std::vector<std::uint8_t>>* dst, std::string* read_err) -> bool {
                std::vector<std::uint8_t> tmp;
                const ReadOutcome o = read_dir_file_safe(app_dir_guard, filename,
                                                         (resolved_json_dir / filename).string(),
                                                         cap, cap_label, &tmp, read_err);
                if (o == ReadOutcome::kMissing) {
                    dst->reset();
                    return true;
                }
                if (o != ReadOutcome::kOk) {
                    return false;
                }
                *dst = std::move(tmp);
                return true;
            };
            std::string art_err;
            if (!read_optional_artifact("bundle.qjsb", kMaxLocalBundleBytes, "64 MiB bytecode cap",
                                        &out->qjsb_bytes, &art_err) ||
                !read_optional_artifact("bundle.qjsb.attestation.json",
                                        kMaxBytecodeAttestationBytes, "64 KiB attestation cap",
                                        &out->qjsb_attestation_bytes, &art_err) ||
                !read_optional_artifact("bundle.qjsb.sig", 4096u, "4 KiB signature cap",
                                        &out->qjsb_sig_bytes, &art_err)) {
                app_dir_guard.reset();
                return fail_start(error, art_err);
            }
        }
    }
    app_dir_guard.reset();
    return true;
}

bool LocalDevHostImpl::resolve_local_config_and_policy(const std::string& app_id,
                                                       const std::string& bytecode_version,
                                                       const LoadedLocalArtifacts& artifacts,
                                                       ResolvedLocalConfig* out,
                                                       std::string* error) {
    // 3. Load optional --host-config or construct permissive local Host defaults.
    out->has_host_config = !options_.host_config_path.empty();
    std::string effective_bindings_dir = options_.bindings_dir;
    out->service_limits = options_.channel_service_limits;
    RecoveryConfig recovery_cfg;

    if (out->has_host_config) {
        std::vector<std::uint8_t> host_bytes;
        std::string host_read_err;
        const ReadOutcome host_outcome =
            read_local_file_safe(options_.host_config_path, kMaxLocalConfigBytes,
                                 "1 MiB host.json cap", &host_bytes, &host_read_err);
        if (host_outcome == ReadOutcome::kMissing) {
            return fail_start(error, "cannot find " + options_.host_config_path);
        }
        if (host_outcome != ReadOutcome::kOk) {
            return fail_start(error, host_read_err);
        }
        const std::string host_text(host_bytes.begin(), host_bytes.end());
        const ConfigValidationResult host_valid =
            validate_config_json(ConfigDocument::kHost, host_text);
        if (!host_valid.ok) {
            const std::string& path =
                host_valid.error.path.empty() ? std::string("<root>") : host_valid.error.path;
            return fail_start(error, options_.host_config_path + " rejected at " + path + ": " +
                                         host_valid.error.message);
        }
        std::string parse_err;
        if (!parse_host_config(host_text, &out->host_cfg, &parse_err)) {
            return fail_start(error, options_.host_config_path + ": " + parse_err);
        }
        // In local dev mode, sandbox strictness stays controlled by --strict-sandbox
        // so production host-v2 docs can run unchanged on macOS/Windows/dev Linux.
        out->host_cfg.policy.strict_sandbox = options_.strict_sandbox.value_or(false);
        if (effective_bindings_dir.empty()) {
            effective_bindings_dir = out->host_cfg.bindings_root;
        }
        out->service_limits = out->host_cfg.capacity.channels;
        recovery_cfg = out->host_cfg.recovery;

        if (!options_.listener_override.has_value()) {
            if (out->host_cfg.listeners.size() != 1) {
                return fail_start(error, options_.host_config_path +
                                             ": local mode requires exactly one listener");
            }
            out->listener_cfg = out->host_cfg.listeners[0];
        }
    }

    if (options_.listener_override.has_value()) {
        out->listener_cfg = *options_.listener_override;
    } else if (!out->has_host_config) {
        out->listener_cfg.name = "local";
        out->listener_cfg.tcp = options_.listen;
        out->listener_cfg.public_scheme = "http";
        out->listener_cfg.public_authority = options_.listen;
        out->listener_cfg.public_origin_auto = true;
        out->listener_cfg.routing.mode = "single";
        out->listener_cfg.routing.single_app = app_id;
    }

    if (options_.listen_explicit && !options_.listener_override.has_value()) {
        out->listener_cfg.tcp = options_.listen;
        if (out->listener_cfg.public_origin_auto || !out->has_host_config) {
            out->listener_cfg.public_scheme = "http";
            out->listener_cfg.public_authority = options_.listen;
            out->listener_cfg.public_origin_auto = true;
        }
    }
    if (out->listener_cfg.routing.mode == "single" &&
        out->listener_cfg.routing.single_app.empty()) {
        out->listener_cfg.routing.single_app = app_id;
    }

    AppRequest app = artifacts.app;
    if (!options_.compat_flags.empty()) {
        for (const std::string& flag : options_.compat_flags) {
            if (std::find(app.compatibility_flags.begin(), app.compatibility_flags.end(), flag) ==
                app.compatibility_flags.end()) {
                app.compatibility_flags.push_back(flag);
            }
        }
    }
    if (options_.workers_override > 0) {
        constexpr std::uint32_t kMaxLocalWorkers = 256U;
        if (options_.workers_override > kMaxLocalWorkers) {
            return fail_start(error, "--workers exceeds the local worker limit (" +
                                         std::to_string(kMaxLocalWorkers) + ")");
        }
        if (out->has_host_config) {
            if ((out->host_cfg.policy.max_workers != 0 &&
                 options_.workers_override > out->host_cfg.policy.max_workers) ||
                (out->host_cfg.policy.max_pool_workers != 0 &&
                 options_.workers_override > out->host_cfg.policy.max_pool_workers)) {
                return fail_start(error, "--workers exceeds host.json ceiling");
            }
        }
        app.has_workers = true;
        app.has_min_ready = false;
        app.has_max_workers = false;
        app.has_idle_timeout = false;
        app.workers = options_.workers_override;
        app.max_workers = options_.workers_override;
        app.min_ready = options_.workers_override;
        app.idle_timeout_ms = 0;
    }

    const std::uint32_t local_max_workers = std::max<std::uint32_t>(
        {1U, options_.workers_override, app.workers, app.max_workers, app.min_ready});
    const HostPolicy host_policy =
        out->has_host_config ? out->host_cfg.policy
                             : make_permissive_local_host(
                                   app, options_.strict_sandbox.value_or(false), local_max_workers);

    // 4. Resolve env valueFrom against --secrets-dir.
    std::vector<EffectiveEnvEntry> resolved_env;
    resolved_env.reserve(app.env.size());
    for (const AppRequest::EnvRequest& request : app.env) {
        EffectiveEnvEntry entry;
        entry.name = request.name;
        if (request.from_secret) {
            if (options_.secrets_dir.empty()) {
                return fail_start(error, artifacts.workerlet_label +
                                             ": env valueFrom is unavailable in local mode "
                                             "without --secrets-dir");
            }
            if (!read_secret_literal(options_.secrets_dir, request.secret_key_id,
                                     artifacts.workerlet_label + ": env " + request.name,
                                     &entry.literal, error)) {
                return false;
            }
            entry.from_secret = false;
        } else {
            entry.literal = request.literal;
        }
        resolved_env.push_back(std::move(entry));
    }

    // 5. Compile policy through the authoritative compiler.
    AppRequest compile_input = app;
    for (AppRequest::EnvRequest& request : compile_input.env) {
        if (request.from_secret) {
            for (const EffectiveEnvEntry& resolved : resolved_env) {
                if (resolved.name == request.name) {
                    request.from_secret = false;
                    request.secret_key_id.clear();
                    request.literal = resolved.literal;
                    break;
                }
            }
        }
    }
    out->compiled = compile_policy(host_policy, compile_input, resolved_env);
    if (!out->compiled.ok) {
        return fail_start(error, artifacts.workerlet_label + ": " + out->compiled.error);
    }

    // 6. Compile declared bindings against --bindings-dir (or host.json paths.bindings).
    if (!artifacts.binding_requests.empty()) {
        std::shared_ptr<const BindingRegistrySnapshot> registry = options_.binding_registry;
        if (registry == nullptr) {
            if (effective_bindings_dir.empty()) {
                return fail_start(error, artifacts.workerlet_label +
                                             ": bindings require --bindings-dir (or host "
                                             "paths.bindings)");
            }
            auto scanned = std::make_shared<BindingRegistrySnapshot>();
            std::string scan_error;
            if (!scan_bindings_root(effective_bindings_dir, default_binding_allowed_owners(),
                                    scanned.get(), &scan_error)) {
                return fail_start(error, "bindings directory rejected: " + scan_error);
            }
            registry = std::move(scanned);
        }
        BindingCompileResult binding_result =
            compile_effective_bindings(*registry, artifacts.binding_requests);
        if (!binding_result.ok) {
            return fail_start(error, artifacts.workerlet_label + ": " + binding_result.error);
        }
        out->compiled_bindings = std::move(binding_result.bindings);
        for (EffectiveBinding& binding : out->compiled_bindings) {
            for (const BindingSecretRef& ref : binding.request.secrets) {
                if (options_.secrets_dir.empty()) {
                    return fail_start(error, artifacts.workerlet_label +
                                                 ": binding secrets are unavailable in local mode "
                                                 "without --secrets-dir: " +
                                                 binding.id);
                }
                EffectiveBinding::SecretValue secret_val;
                secret_val.name = ref.name;
                secret_val.key_id = ref.key_id;
                if (!read_secret_literal(options_.secrets_dir, ref.key_id,
                                         artifacts.workerlet_label + ": binding " + binding.id,
                                         &secret_val.value, error)) {
                    return false;
                }
                binding.secret_values.push_back(std::move(secret_val));
            }
        }
    }

    out->recovery_resolved = resolve_recovery_policy(recovery_cfg);
    if (!out->recovery_resolved.ok) {
        return fail_start(error, "invalid recovery policy: " + out->recovery_resolved.error);
    }

    // 7. Artifact selection (source | auto | bytecode) using shared
    // select_worker_artifact and Ed25519 verification (§7.1.3).
    if (options_.artifact_mode != LocalArtifactMode::kSource) {
        TrustedKeyStore key_store;
        if (out->has_host_config && !out->host_cfg.trusted_keys.empty()) {
            std::string key_err;
            key_store = TrustedKeyStore::load(out->host_cfg.trusted_keys, &key_err);
            if (!key_err.empty()) {
                return fail_start(error, "trusted bytecode keys rejected: " + key_err);
            }
        }
        workerlet_build_info build_info = {};
        workerlet_build_info_init(&build_info);
        if (workerlet_runtime_build_info(&build_info) != WORKERLET_OK ||
            build_info.compatibility_id == nullptr) {
            return fail_start(error, "cannot query runtime compatibility ID");
        }
        ArtifactSelectionInput sel_in;
        sel_in.policy = options_.artifact_mode == LocalArtifactMode::kBytecode
                            ? ArtifactSelectionPolicy::kRequireBytecode
                            : ArtifactSelectionPolicy::kAutoFallback;
        sel_in.application = app_id;
        sel_in.version = bytecode_version;
        sel_in.entry_name = artifacts.entry_name;
        sel_in.runtime_compatibility_id = build_info.compatibility_id;
        sel_in.trusted_keys = key_store.keys();
        sel_in.source_bytes = std::span<const std::uint8_t>(artifacts.bundle_bytes.data(),
                                                            artifacts.bundle_bytes.size());
        if (artifacts.qjsb_bytes.has_value()) {
            sel_in.bytecode_bytes = std::span<const std::uint8_t>(artifacts.qjsb_bytes->data(),
                                                                  artifacts.qjsb_bytes->size());
        }
        std::string att_json_str;
        if (artifacts.qjsb_attestation_bytes.has_value()) {
            att_json_str.assign(artifacts.qjsb_attestation_bytes->begin(),
                                artifacts.qjsb_attestation_bytes->end());
            sel_in.attestation_json = std::string_view(att_json_str);
        }
        if (artifacts.qjsb_sig_bytes.has_value()) {
            sel_in.signature_bytes = std::span<const std::uint8_t>(
                artifacts.qjsb_sig_bytes->data(), artifacts.qjsb_sig_bytes->size());
        }
        sel_in.preserve_attested_source_name_on_fallback = false;

        const ArtifactSelectionResult sel = select_worker_artifact(sel_in);
        if (!sel.ok) {
            return fail_start(error, sel.error);
        }
        out->use_trusted_bytecode = sel.use_trusted_bytecode();
        out->selected_artifact = out->use_trusted_bytecode ? "bytecode" : "source";
        out->fallback_reason = sel.fallback_reason;
        // Preserve the real disk file:/// source URL when --artifact-mode auto
        // falls back to source so --inspect breakpoints remain mapped to disk.
        out->attested_source_name = out->use_trusted_bytecode ? sel.source_name : std::string();
    }
    if (options_.inspector.enabled && out->use_trusted_bytecode &&
        options_.inspector.app_mode == workerlet::protocol::kInspectorAppBrk) {
        return fail_start(error, "cannot use --inspect-brk with stripped bytecode (.qjsb)");
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        selected_artifact_ = out->selected_artifact;
        fallback_reason_ = out->fallback_reason;
    }

    if (options_.inspector.enabled && out->compiled.effective.workers != 1U) {
        return fail_start(error, "--inspect* requires single-worker mode (workers = 1)");
    }
    return true;
}

bool LocalDevHostImpl::start_local_inspector_service(GenerationPoolOptions* pool_options,
                                                     std::shared_ptr<InspectorService>* out_service,
                                                     std::string* error) {
    if (!options_.inspector.enabled) {
        return true;
    }
    struct InspectorExecutorBridge {
        std::mutex mu;
        std::weak_ptr<WorkerExecutor> executor;
    };
    auto inspector_bridge = std::make_shared<InspectorExecutorBridge>();
    InspectorServiceOptions svc_opts;
    svc_opts.listen_spec = options_.inspector.listen;
    svc_opts.ready_fd = options_.inspector.ready_fd;
    svc_opts.print_banner = options_.inspector.print_banner;
    InspectorTransportSink sink;
    sink.send_control = [inspector_bridge](std::uint64_t target_id,
                                           workerlet::protocol::InspectorControlPayload ctrl) {
        std::shared_ptr<WorkerExecutor> exec;
        {
            std::lock_guard<std::mutex> lk(inspector_bridge->mu);
            exec = inspector_bridge->executor.lock();
        }
        return exec ? exec->submit_inspector_control(target_id, std::move(ctrl)) : false;
    };
    sink.send_message = [inspector_bridge](std::uint64_t target_id, std::uint32_t conn_seq,
                                           std::vector<std::uint8_t> utf8_msg) {
        std::shared_ptr<WorkerExecutor> exec;
        {
            std::lock_guard<std::mutex> lk(inspector_bridge->mu);
            exec = inspector_bridge->executor.lock();
        }
        return exec ? exec->submit_inspector_message(target_id, conn_seq, std::move(utf8_msg))
                    : false;
    };
    auto inspector_service =
        std::make_shared<InspectorService>(std::move(svc_opts), std::move(sink));
    std::string insp_err;
    if (!inspector_service->start(&insp_err)) {
        return fail_start(error, insp_err);
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        inspector_service_ = inspector_service;
    }
    pool_options->replace_exited_workers = false;
    const std::uint64_t attach_timeout_ms = options_.inspector.attach_timeout_ms;
    pool_options->configure_executor = [inspector_bridge, inspector_service, attach_timeout_ms](
                                           const std::shared_ptr<WorkerExecutor>& exec) {
        {
            std::lock_guard<std::mutex> lk(inspector_bridge->mu);
            inspector_bridge->executor = exec;
        }
        exec->set_inspector_attach_timeout_ms(attach_timeout_ms);
        exec->set_inspector_event_callback(
            [inspector_service](const workerlet::inspector::Event& ev) {
                inspector_service->on_worker_event(ev);
            });
    };
    *out_service = std::move(inspector_service);
    return true;
}

bool LocalDevHostImpl::start(const std::vector<std::uint8_t>* inline_bundle, std::string* error) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (started_ || stop_requested_.load(std::memory_order_acquire)) {
            return fail_start(error, "local host already started or stopped");
        }
        started_ = true;
    }

    const std::string app_id =
        options_.application.empty() ? std::string("local") : options_.application;
    if (!valid_application_id(app_id)) {
        return fail_start(error, "invalid application identifier: " + app_id);
    }
    const std::string bytecode_version =
        options_.bytecode_version.empty() ? std::string("local") : options_.bytecode_version;
    if (!is_valid_bytecode_version(bytecode_version)) {
        return fail_start(error, "invalid --bytecode-version: " + bytecode_version);
    }
    if (options_.inspector.enabled) {
#if !defined(WORKERLET_DEBUGGER_ENABLED) || !WORKERLET_DEBUGGER_ENABLED
        return fail_start(error, "debugger support is disabled (WORKERLET_ENABLE_DEBUGGER=OFF)");
#else
        std::string ep_err;
        if (!parse_inspector_loopback_endpoint(options_.inspector.listen, nullptr, nullptr,
                                               &ep_err)) {
            return fail_start(error, ep_err);
        }
#endif
    }

    std::string worker_path = options_.worker_path;
    if (worker_path.empty() && !discover_sibling_worker_path(&worker_path)) {
        return fail_start(error, "cannot locate workerlet-core; pass --worker <path>");
    }

    LoadedLocalArtifacts artifacts;
    if (!load_local_artifacts(inline_bundle, &artifacts, error)) {
        return false;
    }

    ResolvedLocalConfig resolved;
    if (!resolve_local_config_and_policy(app_id, bytecode_version, artifacts, &resolved, error)) {
        return false;
    }

    // Build long-lived LocalWorkerLaunchSpec for GenerationPool creation & replacements.
    auto spec = std::make_shared<LocalWorkerLaunchSpec>();
    spec->trusted_bytecode = resolved.use_trusted_bytecode;
    const char* source_name_env = std::getenv("WORKERLET_LOCAL_SOURCE_NAME");
    spec->source_name = !resolved.attested_source_name.empty()
                            ? resolved.attested_source_name
                            : (!options_.source_name.empty()
                                   ? options_.source_name
                                   : ((source_name_env != nullptr && source_name_env[0] != '\0')
                                          ? std::string(source_name_env)
                                          : make_file_url_from_path(artifacts.bundle_path)));
    const char* metrics_env = std::getenv("WORKERLET_HOST_IPC_METRICS");
    spec->ipc_metrics_enabled = metrics_env != nullptr && std::strcmp(metrics_env, "1") == 0;
    spec->bundle = resolved.use_trusted_bytecode ? std::move(*artifacts.qjsb_bytes)
                                                 : std::move(artifacts.bundle_bytes);
    const bool enable_local_bytecode_cache =
        !resolved.use_trusted_bytecode && !options_.inspector.enabled && !spec->bundle.empty() &&
        (options_.artifact_mode == LocalArtifactMode::kAuto ||
         (options_.artifact_mode == LocalArtifactMode::kSource &&
          !options_.explicit_artifact_mode && resolved.compiled.effective.workers > 1U &&
          spec->bundle.size() >= kMinLocalBytecodeCacheSourceBytes));
    if (enable_local_bytecode_cache) {
#if defined(__linux__)
        // An explicit local opt-out keeps Linux compiler restrictions best-effort.
        const bool strict_compile = options_.strict_sandbox.value_or(true);
#else
        const bool strict_compile = true;
#endif
        std::vector<std::uint8_t> compiled_qjsb;
        ImmutableRoSourceHandle ro_source;
        const bool compiled = compile_local_bytecode_cache(
            worker_path, spec->source_name, spec->bundle, strict_compile,
            kDefaultLocalCompileTimeoutMs, &compiled_qjsb, nullptr, &stop_requested_);
        if (compiled &&
            create_local_cache_mapping(spec->bundle, compiled_qjsb, &ro_source, nullptr)) {
            spec->bundle = std::move(compiled_qjsb);
            spec->trusted_bytecode = true;
            spec->borrowed_source = std::move(ro_source);
        } else if (!stop_requested_.load(std::memory_order_acquire)) {
            // Compiler stderr can contain application source. Only report the failed stage.
            emit_log(options_.log, LogLane::kControl,
                     {.level = "warn",
                      .event = log_events::kStartup,
                      .app = app_id,
                      .stage = compiled ? "source_mapping" : "bytecode_compile",
                      .result = "fallback",
                      .message = "Local bytecode cache unavailable. Loading module source."});
        }
    }
    spec->bindings = std::move(resolved.compiled_bindings);

    std::vector<std::pair<std::string, std::string>> env_values;
    env_values.reserve(resolved.compiled.effective.env.size());
    for (const EffectiveEnvEntry& entry : resolved.compiled.effective.env) {
        env_values.emplace_back(entry.name, entry.literal);
    }

    const std::uint32_t stream_window =
        resolve_initial_stream_window(options_.initial_stream_window);

    std::uint32_t isolation_required_mask = 0;
    if (resolved.compiled.effective.strict_sandbox && resolved.has_host_config) {
        ResolvedIsolationPolicy resolved_iso;
        std::string feature_error;
        if (!resolve_isolation_policy(resolved.host_cfg.isolation, options_.inspector.enabled,
                                      &resolved_iso, &feature_error)) {
            return fail_start(error, feature_error);
        }
        isolation_required_mask = resolved_iso.required_mask;
    }

    WorkerLaunchPlanInput plan_input;
    plan_input.worker_path = worker_path;
    plan_input.effective = resolved.compiled.effective;
    plan_input.env_values = std::move(env_values);
    plan_input.bindings = spec->bindings;
    plan_input.base_protocol = (!options_.protocol_explicit && resolved.has_host_config &&
                                resolved.host_cfg.channels.configured)
                                   ? ProtocolLaunch::from(resolved.host_cfg.channels)
                                   : options_.protocol;
    plan_input.initial_stream_window = stream_window;
    plan_input.isolation_required_mask = isolation_required_mask;
    plan_input.local_mode = true;
    plan_input.append_spawn_result_detail = true;
    if (options_.inspector.enabled) {
        plan_input.inspector_launch.enabled = true;
        plan_input.inspector_launch.wire_config.app_mode = options_.inspector.app_mode;
        plan_input.inspector_launch.wire_config.all_bindings =
            options_.inspector.all_bindings ? 1u : 0u;
        plan_input.inspector_launch.wire_config.brk_binding_id = options_.inspector.brk_binding_id;
        plan_input.inspector_launch.wire_config.binding_filter = options_.inspector.binding_filter;
    }

    std::string plan_err;
    if (!build_worker_launch_plan(plan_input, &spec->plan, &plan_err)) {
        return fail_start(error, plan_err);
    }
    const std::string limit_diag_fields =
        format_resource_limits_fields_json(spec->plan.diagnostics);

    WorkerExecutor::WorkerFactory factory = [spec](workerlet_worker** out_worker,
                                                   std::string* factory_error) -> bool {
        return spawn_and_load_worker(
            spec->plan, spec->bindings, spec->bundle, spec->trusted_bytecode, spec->source_name,
            spec->borrowed_source.valid() ? spec->borrowed_source.handle() : -1,
            spec->borrowed_source.valid() ? spec->borrowed_source.size() : 0, out_worker,
            factory_error);
    };
    factory.expected_ready = spec->plan.expected_ready;

    // 8. Start GenerationPool and ManagedListener, publish route, run startup health probe.
    std::shared_ptr<ServiceChannelBudget> channel_budget =
        options_.channel_service_budget
            ? options_.channel_service_budget
            : std::make_shared<ServiceChannelBudget>(resolved.service_limits);
    if (options_.metrics != nullptr) {
        options_.metrics->observe_channel_budget(channel_budget);
    }

    const std::uint64_t body_limit = options_.max_request_body_bytes_override.value_or(
        effective_max_request_body_bytes(resolved.compiled.effective.memory_bytes));

    OutboundDispatcherOptions outbound_opts;
    const std::size_t hc = static_cast<std::size_t>(std::thread::hardware_concurrency());
    outbound_opts.io_threads = std::clamp<std::size_t>(hc == 0 ? 1U : hc, 1U, 2U);
    std::shared_ptr<OutboundChannelDispatcher> outbound_dispatcher =
        OutboundChannelDispatcher::create(std::move(outbound_opts));

    GenerationPoolOptions pool_options;
    pool_options.application_id = app_id;
    pool_options.version = "local";
    pool_options.generation_digest = sha256_hex(spec->bundle);
    pool_options.workers = resolved.compiled.effective.workers;
    pool_options.has_min_ready = true;
    pool_options.min_ready = resolved.compiled.effective.min_ready;
    pool_options.idle_timeout_ms = resolved.compiled.effective.idle_timeout_ms;
    pool_options.factory = std::move(factory);
    pool_options.channel_budget = channel_budget;
    pool_options.outbound_dispatcher = outbound_dispatcher;
    pool_options.recovery = resolved.recovery_resolved.policy;
    pool_options.max_inflight_per_worker = resolved.compiled.effective.requests_per_worker;
    pool_options.max_queued_requests = resolved.compiled.effective.queue_requests;
    pool_options.queue_timeout_ms = resolved.compiled.effective.queue_timeout_ms;
    pool_options.max_request_body_bytes = body_limit;
    pool_options.replace_exited_workers = options_.replace_exited_workers;
    pool_options.round_robin_tie_break = true;
    pool_options.drain_deadline = options_.drain_deadline;
    pool_options.log = options_.log;
    pool_options.metrics = options_.metrics;
    pool_options.before_forced_shutdown = [weak = weak_from_this()] {
        if (const std::shared_ptr<LocalDevHostImpl> self = weak.lock()) {
            ManagedListener* listener_ptr = nullptr;
            {
                std::lock_guard<std::mutex> lock(self->state_mutex_);
                listener_ptr = self->listener_.get();
            }
            if (listener_ptr != nullptr) {
                auto done = std::make_shared<std::promise<void>>();
                auto settled = std::make_shared<std::atomic<bool>>(false);
                std::future<void> future = done->get_future();
                listener_ptr->request_stop([done, settled] {
                    if (!settled->exchange(true)) {
                        done->set_value();
                    }
                });
                future.wait_for(std::chrono::seconds(2));
            }
        }
    };
    pool_options.on_drain_complete = [weak = weak_from_this()] {
        if (const std::shared_ptr<LocalDevHostImpl> self = weak.lock()) {
            ManagedListener* listener_ptr = nullptr;
            {
                std::lock_guard<std::mutex> lock(self->state_mutex_);
                if (self->draining_) {
                    if (self->drain_had_live_workers_) {
                        self->drain_finished_ = true;
                        self->drain_ended_at_ = std::chrono::steady_clock::now();
                    }
                    listener_ptr = self->listener_.get();
                }
            }
            if (listener_ptr != nullptr) {
                listener_ptr->request_stop();
            }
        }
    };

    std::shared_ptr<InspectorService> inspector_service;
    if (!start_local_inspector_service(&pool_options, &inspector_service, error)) {
        return false;
    }

    struct StartRollback {
        LocalDevHostImpl* self = nullptr;
        std::shared_ptr<InspectorService>* inspector = nullptr;
        std::shared_ptr<GenerationPool>* pool = nullptr;
        std::shared_ptr<OutboundChannelDispatcher>* outbound_dispatcher = nullptr;
        std::unique_ptr<ManagedListener>* listener = nullptr;
        bool active = true;

        ~StartRollback() {
            if (!active) {
                return;
            }
            if (listener && *listener) {
                (*listener)->request_stop();
                std::string ignored;
                (*listener)->wait(&ignored);
                listener->reset();
            }
            if (pool && *pool) {
                (*pool)->stop_and_join();
                pool->reset();
            }
            if (outbound_dispatcher && *outbound_dispatcher) {
                (*outbound_dispatcher)->stop_and_join();
                outbound_dispatcher->reset();
            }
            if (inspector && *inspector) {
                (*inspector)->stop();
                if (self) {
                    std::lock_guard<std::mutex> lock(self->state_mutex_);
                    self->inspector_service_.reset();
                }
                inspector->reset();
            }
        }
    };

    std::string pool_error;
    std::shared_ptr<GenerationPool> pool;
    std::unique_ptr<ManagedListener> listener;
    StartRollback rollback{this, &inspector_service, &pool, &outbound_dispatcher, &listener, true};

    pool = GenerationPool::create(std::move(pool_options), &pool_error);
    if (pool == nullptr) {
        return fail_start(error, pool_error);
    }
    if (stop_requested_.load(std::memory_order_acquire)) {
        return fail_start(error, "local host stopped during startup");
    }

    routing_->publish(RoutingSnapshot::build({{app_id, pool}}));

    if (options_.metrics != nullptr) {
        std::weak_ptr<RoutingTable> weak_routing = routing_;
        options_.metrics->set_process_snapshot_provider(process_snapshot_provider([weak_routing] {
            if (const auto rt = weak_routing.lock()) {
                return static_cast<pid_t>(rt->worker_process_id());
            }
            return static_cast<pid_t>(0);
        }));
    }

    ListenerConfig listener_cfg = resolved.listener_cfg;
    if (!resolved.has_host_config && !options_.listener_override.has_value()) {
        if (options_.channel_listener_limits.channels != 0) {
            listener_cfg.limits.channels = options_.channel_listener_limits.channels;
        }
        if (options_.channel_listener_limits.queue_bytes != 0) {
            listener_cfg.limits.channel_queue_bytes = options_.channel_listener_limits.queue_bytes;
        }
    }

    ManagedListenerOptions listener_options;
    listener_options.config = listener_cfg;
    listener_options.routing = routing_;
    listener_options.expected_application = app_id;
    listener_options.log = options_.log;
    listener_options.metrics = options_.metrics;
    listener_options.channel_service_budget = channel_budget;
    listener_options.initial_stream_window = stream_window;
    listener_options.max_request_body_bytes = body_limit;
    listener_options.emit_channel_metrics = spec->ipc_metrics_enabled;
    listener = std::make_unique<ManagedListener>(std::move(listener_options));
    std::string listener_error;
    if (!listener->start(&listener_error)) {
        return fail_start(error, listener_error);
    }

    const std::uint16_t port = listener->bound_port();
    const std::string listen_host = extract_host_from_tcp(listener_cfg.tcp);

    if (resolved.compiled.effective.health_check.configured) {
        std::string target = resolved.compiled.effective.health_check.path;
        std::string host_hdr = format_host_port(probe_connect_address(listen_host), port);
        std::string extra_hdr_name;
        std::string extra_hdr_value;
        if (listener_cfg.routing.mode == "path") {
            target = "/@workerlet/" + app_id + resolved.compiled.effective.health_check.path;
        } else if (listener_cfg.routing.mode == "subdomain") {
            host_hdr = app_id + listener_cfg.routing.suffix + ":" + std::to_string(port);
        } else if (listener_cfg.routing.mode == "header") {
            extra_hdr_name =
                listener_cfg.routing.header.empty() ? "workerlet-app" : listener_cfg.routing.header;
            extra_hdr_value = app_id;
        }
        std::string probe_err;
        if (!probe_health_once(probe_connect_address(listen_host), port, target, host_hdr,
                               extra_hdr_name, extra_hdr_value,
                               resolved.compiled.effective.health_check.timeout_ms, &probe_err)) {
            start_exit_code_ = 1;
            return fail_start(error, "startup health check failed: " + probe_err);
        }
    }

    if (stop_requested_.load(std::memory_order_acquire)) {
        return fail_start(error, "local host stopped during startup");
    }

    if (options_.write_ready_record && options_.ready_fd >= 0) {
        std::string ready_error;
        if (!write_ready_line(options_.ready_fd, app_id, listen_host, port, &ready_error)) {
            start_exit_code_ = 1;
            return fail_start(error, ready_error);
        }
    }

    rollback.active = false;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        outbound_dispatcher_ = std::move(outbound_dispatcher);
        pool_ = std::move(pool);
        listener_ = std::move(listener);
        bound_port_.store(port, std::memory_order_release);
    }
    if (stop_requested_.load(std::memory_order_acquire)) {
        request_stop();
    }
    emit_log(options_.log, LogLane::kControl,
             {.event = log_events::kStartup,
              .app = app_id,
              .result = "ok",
              .fields = limit_diag_fields,
              .message = "listening on " + format_host_port(listen_host, port)});
    return true;
}

void LocalDevHostImpl::request_stop() {
    stop_requested_.store(true, std::memory_order_release);
#if defined(_WIN32)
    const HANDLE event = g_local_dev_term_event.load(std::memory_order_acquire);
    if (event != nullptr) {
        SetEvent(event);
    }
#endif
    std::shared_ptr<GenerationPool> pool;
    ManagedListener* listener_ptr = nullptr;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!draining_) {
            pool = pool_;
        }
        listener_ptr = listener_.get();
    }
    if (listener_ptr != nullptr) {
        listener_ptr->request_stop([pool] {
            if (pool != nullptr) {
                pool->request_stop();
            }
        });
    } else if (pool != nullptr) {
        pool->request_stop();
    }
}

void LocalDevHostImpl::begin_drain(std::uint64_t deadline_ms) {
    ManagedListener* listener_ptr = nullptr;
    std::shared_ptr<GenerationPool> pool;
    bool no_live_fixed_workers = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!started_ || draining_) {
            return;
        }
        draining_ = true;
        no_live_fixed_workers =
            !options_.replace_exited_workers && pool_ != nullptr && pool_->ready_workers() == 0;
        drain_had_live_workers_ = !no_live_fixed_workers;
        drain_began_at_ = std::chrono::steady_clock::now();
        drain_deadline_ms_ = deadline_ms;
        listener_ptr = listener_.get();
        pool = pool_;
    }
    if (listener_ptr != nullptr) {
        if (no_live_fixed_workers) {
            listener_ptr->request_stop();
        } else {
            listener_ptr->stop_accepting();
        }
    }
    if (pool != nullptr) {
        pool->request_drain(std::chrono::milliseconds(deadline_ms));
    }
}

bool LocalDevHostImpl::wait(std::string* error) {
    std::call_once(wait_once_, [this] {
        bool was_draining = false;
        ManagedListener* listener_ptr = nullptr;
        std::shared_ptr<GenerationPool> pool;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            was_draining = draining_;
            listener_ptr = listener_.get();
            pool = pool_;
        }
        if (was_draining) {
            if (pool != nullptr) {
                std::string pool_err;
                wait_result_ = pool->wait(&pool_err) && wait_result_;
            }
            if (listener_ptr != nullptr) {
                listener_ptr->request_stop();
                std::string listener_err;
                wait_result_ = listener_ptr->wait(&listener_err) && wait_result_;
            }
        } else {
            stop_requested_.store(true, std::memory_order_release);
            if (listener_ptr != nullptr) {
                listener_ptr->request_stop([pool] {
                    if (pool != nullptr) {
                        pool->request_stop();
                    }
                });
                std::string listener_err;
                wait_result_ = listener_ptr->wait(&listener_err) && wait_result_;
            } else if (pool != nullptr) {
                pool->request_stop();
            }
            if (pool != nullptr) {
                std::string pool_err;
                wait_result_ = pool->wait(&pool_err) && wait_result_;
            }
        }
        std::shared_ptr<InspectorService> inspector_service;
        std::shared_ptr<OutboundChannelDispatcher> outbound_dispatcher;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (pool_ != nullptr) {
                cached_exit_statuses_ = pool_->worker_exit_statuses();
                cached_forced_cancellations_ = pool_->forced_drain_cancellations();
            }
            listener_.reset();
            pool_.reset();
            outbound_dispatcher = std::move(outbound_dispatcher_);
            inspector_service = std::move(inspector_service_);
            bound_port_.store(0, std::memory_order_release);
        }
        if (outbound_dispatcher) {
            outbound_dispatcher->stop_and_join();
        }
        if (inspector_service) {
            inspector_service->stop();
        }
    });
    if (error != nullptr) {
        *error = wait_result_ ? "stopped" : "local host wait failed";
    }
    return wait_result_;
}

int LocalDevHostImpl::run(const std::vector<std::uint8_t>* inline_bundle) {
    std::string error;
#if !defined(_WIN32)
    asio::io_context signal_io;
    asio::signal_set signals(signal_io, SIGTERM, SIGINT);
    signals.async_wait([this](const boost::system::error_code& ec, int) {
        if (!ec) {
            request_stop();
        }
    });
#else
    HANDLE term_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (term_event == nullptr || done_event == nullptr) {
        if (term_event != nullptr) {
            CloseHandle(term_event);
        }
        if (done_event != nullptr) {
            CloseHandle(done_event);
        }
        emit_log(options_.log, LogLane::kControl,
                 {.level = "error",
                  .event = log_events::kStartup,
                  .result = "fail",
                  .message = "cannot install stop handler"});
        return 2;
    }
    g_local_dev_term_event.store(term_event, std::memory_order_release);
    g_local_dev_done_event.store(done_event, std::memory_order_release);
    if (SetConsoleCtrlHandler(&local_dev_console_handler, TRUE) == 0) {
        g_local_dev_term_event.store(nullptr, std::memory_order_release);
        g_local_dev_done_event.store(nullptr, std::memory_order_release);
        CloseHandle(term_event);
        CloseHandle(done_event);
        emit_log(options_.log, LogLane::kControl,
                 {.level = "error",
                  .event = log_events::kStartup,
                  .result = "fail",
                  .message = "cannot install stop handler"});
        return 2;
    }
    struct Win32EventGuard {
        HANDLE term;
        HANDLE done;
        ~Win32EventGuard() {
            SetEvent(done);
            (void)SetConsoleCtrlHandler(&local_dev_console_handler, FALSE);
            g_local_dev_term_event.store(nullptr, std::memory_order_release);
            g_local_dev_done_event.store(nullptr, std::memory_order_release);
            CloseHandle(term);
            CloseHandle(done);
        }
    } win32_event_guard{term_event, done_event};
#endif

    if (!start(inline_bundle, &error)) {
#if !defined(_WIN32)
        signals.cancel();
#endif
        emit_log(
            options_.log, LogLane::kControl,
            {.level = "error", .event = log_events::kStartup, .result = "fail", .message = error});
        return start_exit_code_;
    }

#if defined(_WIN32)
    bool wait_failed = false;
    while (!stop_requested_.load(std::memory_order_acquire)) {
        const DWORD res = WaitForSingleObject(term_event, 50);
        if (res == WAIT_OBJECT_0) {
            break;
        }
        if (res != WAIT_TIMEOUT) {
            wait_failed = true;
            break;
        }
    }
#else
    while (!stop_requested_.load(std::memory_order_acquire)) {
        signal_io.run_for(std::chrono::milliseconds(50));
    }
    signals.cancel();
#endif

    request_stop();
    if (!wait(&error)) {
        emit_log(
            options_.log, LogLane::kControl,
            {.level = "error", .event = log_events::kShutdown, .result = "fail", .message = error});
        return 1;
    }
#if defined(_WIN32)
    if (wait_failed) {
        emit_log(options_.log, LogLane::kControl,
                 {.level = "error",
                  .event = log_events::kShutdown,
                  .result = "fail",
                  .message = "cannot wait for stop event"});
        return 1;
    }
#endif
    return 0;
}

LocalDevHost::LocalDevHost(LocalDevHostOptions options)
    : impl_(std::make_shared<LocalDevHostImpl>(std::move(options))) {}

LocalDevHost::~LocalDevHost() {
    if (impl_) {
        impl_->request_stop();
        std::string ignored;
        impl_->wait(&ignored);
    }
}

bool LocalDevHost::start(std::string* error) { return impl_->start(nullptr, error); }

bool LocalDevHost::start(const std::vector<std::uint8_t>& bundle, std::string* error) {
    return impl_->start(&bundle, error);
}

void LocalDevHost::request_stop() { impl_->request_stop(); }

void LocalDevHost::begin_drain(std::uint64_t deadline_ms) { impl_->begin_drain(deadline_ms); }

bool LocalDevHost::wait(std::string* error) { return impl_->wait(error); }

int LocalDevHost::run() { return impl_->run(nullptr); }

int LocalDevHost::run(const std::vector<std::uint8_t>& bundle) { return impl_->run(&bundle); }

std::uint16_t LocalDevHost::bound_port() const { return impl_->bound_port(); }

std::uint16_t LocalDevHost::inspector_bound_port() const { return impl_->inspector_bound_port(); }

std::string LocalDevHost::inspector_http_base_url() const {
    return impl_->inspector_http_base_url();
}

std::string LocalDevHost::selected_artifact() const { return impl_->selected_artifact(); }

std::string LocalDevHost::fallback_reason() const { return impl_->fallback_reason(); }

std::size_t LocalDevHost::active_workers() const { return impl_->active_workers(); }

std::vector<workerlet::WorkerExitStatus> LocalDevHost::worker_exit_statuses() const {
    return impl_->worker_exit_statuses();
}

LocalDevHost::DrainMetrics LocalDevHost::drain_metrics() const { return impl_->drain_metrics(); }

} // namespace workerlet::host
