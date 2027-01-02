#include "worker/worker_runtime_internal.h"

#include <cctype>

namespace workerlet {
namespace worker {

namespace {

// Pre-sandbox resolver pool warm-up. Strict sandboxes deny clone, while
// uv_getaddrinfo creates its process-global libuv worker threads on first
// submission; the first fetch would otherwise abort the process after the
// sandbox is installed. This blocks until one "localhost" lookup completes,
// so the pool threads are guaranteed to exist before apply_sandbox() runs.
void warm_resolve_callback(uv_getaddrinfo_t* request, int status, struct addrinfo* result) {
    (void)status;
    *static_cast<int*>(request->data) = 1;
    if (result != NULL) {
        uv_freeaddrinfo(result);
    }
}

void warm_work_noop_cb(uv_work_t* req) { (void)req; }

void warm_work_after_cb(uv_work_t* req, int status) {
    (void)status;
    *static_cast<int*>(req->data) = 1;
}

} // namespace

void warm_pre_sandbox_uv_threadpool(bool strict_sandbox,
                                    const workerlet::WorkerStartupCapabilities& caps) {
    // Configure libuv's process-global threadpool size before the first
    // work submission (respecting any explicit parent UV_THREADPOOL_SIZE):
    // pure compute/in-memory workers use 1 thread (saving 3 idle stacks),
    // while workers with outbound network or FS (User or Trusted Binding)
    // default to 2 so slow blocking DNS cannot head-of-line block
    // SubtleCrypto or Binding core.fs jobs.
    if (std::getenv("UV_THREADPOOL_SIZE") == NULL) {
        const char* pool_size_str = caps.default_uv_threadpool_size == 1 ? "1" : "2";
#if defined(_WIN32)
        (void)_putenv_s("UV_THREADPOOL_SIZE", pool_size_str);
#else
        (void)setenv("UV_THREADPOOL_SIZE", pool_size_str, 0);
#endif
    }
    // libuv's process-global work pool creates its threads on first
    // submission and aborts the process when creation fails; the strict
    // sandbox denies clone, so warm the pool before apply_sandbox().
    // Only run uv_getaddrinfo("localhost") to prime glibc NSS when User
    // egress OR any Trusted Binding allows outbound network; otherwise
    // use a zero-NSS no-op uv_queue_work barrier to avoid dirtying NSS
    // pages.
    if (!strict_sandbox) {
        return;
    }
    uv_loop_t warm_loop;
    int warm_done = 0;
    if (uv_loop_init(&warm_loop) == 0) {
        if (caps.any_network_allowed) {
            uv_getaddrinfo_t warm_req;
            struct addrinfo hints;
            std::memset(&hints, 0, sizeof(hints));
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            hints.ai_flags = AI_ADDRCONFIG | AI_V4MAPPED;
            warm_req.data = &warm_done;
            if (uv_getaddrinfo(&warm_loop, &warm_req, warm_resolve_callback, "localhost", NULL,
                               &hints) == 0) {
                while (warm_done == 0 && uv_run(&warm_loop, UV_RUN_ONCE) != 0) {
                }
            }
        } else {
            uv_work_t warm_work;
            warm_work.data = &warm_done;
            if (uv_queue_work(&warm_loop, &warm_work, warm_work_noop_cb, warm_work_after_cb) == 0) {
                while (warm_done == 0 && uv_run(&warm_loop, UV_RUN_ONCE) != 0) {
                }
            }
        }
        uv_loop_close(&warm_loop);
    }
}

#if defined(_WIN32)
bool normalize_windows_fs_path(const std::string& input, std::string* normalized) {
    if (!normalized || input.size() < 3 || input.size() > 4096 ||
        !std::isalpha(static_cast<unsigned char>(input[0])) || input[1] != ':' ||
        (input[2] != '/' && input[2] != '\\')) {
        return false;
    }
    std::vector<std::string> components;
    std::size_t start = 3;
    while (start <= input.size()) {
        const std::size_t end = input.find_first_of("/\\", start);
        const std::size_t component_end = end == std::string::npos ? input.size() : end;
        const std::string component = input.substr(start, component_end - start);
        if (component.empty()) {
            // Repeated or trailing separators normalize away for drive roots.
        } else if (component == "." || component == "..") {
            return false;
        } else {
            components.push_back(component);
        }
        if (component_end == input.size()) {
            break;
        }
        start = component_end + 1;
    }
    std::string out;
    out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(input[0]))));
    out += ":/";
    for (std::size_t index = 0; index < components.size(); ++index) {
        if (index != 0) {
            out.push_back('/');
        }
        out += components[index];
    }
    if (!workerlet::is_valid_policy_fs_path(out)) {
        return false;
    }
    *normalized = std::move(out);
    return true;
}

namespace {

bool win32_handle_final_policy_path(HANDLE handle, std::string* out_path) {
    if (!out_path || handle == NULL || handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    const DWORD needed =
        GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0) {
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    const DWORD written =
        GetFinalPathNameByHandleW(handle, &wide[0], needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (written == 0 || written >= needed) {
        return false;
    }
    wide.resize(static_cast<std::size_t>(written));
    if (wide.compare(0, 8, L"\\\\?\\UNC\\") == 0) {
        return false;
    }
    if (wide.compare(0, 4, L"\\\\?\\") == 0) {
        wide.erase(0, 4);
    }
    std::string utf8;
    if (!workerlet::win32::wide_to_utf8(wide, &utf8) || utf8.empty()) {
        return false;
    }
    std::string normalized;
    if (!normalize_windows_fs_path(utf8, &normalized)) {
        return false;
    }
    *out_path = std::move(normalized);
    return true;
}

// Re-verifies the opened OS handle's normalized final path (via
// GetFinalPathNameByHandleW) against CapabilityPolicy so NTFS 8.3 short names
// (e.g. SECRET~1) cannot bypass DENY rules on WASI preopens or Binding FS ops.
bool win32_verify_binding_final_path(const workerlet::CapabilityPolicy& policy,
                                     workerlet_permission_name permission,
                                     const std::string& path) {
    std::string normalized;
    if (!normalize_windows_fs_path(path, &normalized)) {
        return false;
    }
    std::string probe = normalized;
    std::string suffix;
    for (;;) {
        std::wstring wide;
        if (!workerlet::win32::utf8_to_wide(probe, &wide) || wide.empty()) {
            return false;
        }
        for (wchar_t& ch : wide) {
            if (ch == L'/') {
                ch = L'\\';
            }
        }
        const HANDLE handle = CreateFileW(
            wide.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            FILE_ATTRIBUTE_TAG_INFO tag_info = {};
            const bool tag_ok = GetFileInformationByHandleEx(handle, FileAttributeTagInfo,
                                                             &tag_info, sizeof(tag_info)) != 0;
            if (!tag_ok || (tag_info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                CloseHandle(handle);
                return false;
            }
            std::string final_prefix;
            const bool resolved_ok = win32_handle_final_policy_path(handle, &final_prefix);
            CloseHandle(handle);
            if (!resolved_ok) {
                return false;
            }
            std::string final_path = final_prefix;
            if (!suffix.empty()) {
                if (!final_path.empty() && final_path.back() == '/') {
                    final_path += suffix.substr(1);
                } else {
                    final_path += suffix;
                }
            }
            if (!workerlet::is_valid_policy_fs_path(final_path)) {
                return false;
            }
            return policy.evaluate_final_path(permission, final_path).state ==
                   WORKERLET_PERMISSION_STATE_GRANTED;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            return false;
        }
        if (probe.size() <= 3) {
            return false;
        }
        const std::size_t slash = probe.rfind('/');
        if (slash == std::string::npos || slash < 2) {
            return false;
        }
        suffix = probe.substr(slash) + suffix;
        probe = (slash == 2) ? probe.substr(0, 3) : probe.substr(0, slash);
    }
}

} // namespace
#endif

bool WorkerRuntime::configure_startup_policies_and_sandbox(uint32_t* sandbox_features,
                                                           uint32_t* sandbox_landlock_abi,
                                                           uint32_t* sandbox_seccomp_mode,
                                                           std::string* sandbox_namespace_identity,
                                                           std::string* error) {
    // §7.3: compile the per-Binding policies before any JavaScript runs. The
    // User policy stays exactly as the HELLO compiled it; Binding grants can
    // never widen it.
    std::string binding_policy_error;
    if (!binding_policies_.configure(bindings_, &binding_policy_error)) {
        *error = std::string("binding policy setup failed: ") + binding_policy_error;
        return false;
    }

    workerlet::SandboxConfig sandbox_config;
    sandbox_config.address_space_limit = config_.process_memory_limit;
    sandbox_config.file_descriptor_limit = config_.file_descriptor_limit;
    sandbox_config.strict = config_.strict_sandbox;
    sandbox_config.inspector_enabled = inspector_.is_enabled();
    sandbox_config.required_features = config_.sandbox_required_features;
    sandbox_config.preinstalled_features = config_.preinstalled_sandbox_features;
    sandbox_config.network_namespace_fd = network_namespace_fd_;
    if (config_.capability_policy.module_decision("workerlet:fs") == workerlet::kModuleGranted) {
        const std::vector<workerlet::CapabilityPolicy::Rule>& rules =
            config_.capability_policy.rules();
        for (std::vector<workerlet::CapabilityPolicy::Rule>::const_iterator rule = rules.begin();
             rule != rules.end(); ++rule) {
            if (rule->action == WORKERLET_PERMISSION_ALLOW &&
                rule->permission == WORKERLET_PERMISSION_READ) {
                sandbox_config.read_only_paths.push_back(rule->resource);
            }
        }
    }
    // §4.2: the process-level sandbox is the union of the User requirements
    // and every Binding's profile. Profiles never widen the per-origin Native
    // gates compiled above.
    for (std::vector<workerlet::WorkerBindingDescriptor>::const_iterator binding =
             bindings_.begin();
         binding != bindings_.end(); ++binding) {
        sandbox_config.binding_profiles.insert(sandbox_config.binding_profiles.end(),
                                               binding->profiles.begin(), binding->profiles.end());
    }
    // Binding fs paths enter the process-level Landlock union; the per-origin
    // Native gates stay authoritative.
    for (std::vector<workerlet::WorkerBindingDescriptor>::const_iterator binding =
             bindings_.begin();
         binding != bindings_.end(); ++binding) {
        sandbox_config.binding_read_paths.insert(sandbox_config.binding_read_paths.end(),
                                                 binding->fs_read.begin(), binding->fs_read.end());
        sandbox_config.binding_write_paths.insert(sandbox_config.binding_write_paths.end(),
                                                  binding->fs_write.begin(),
                                                  binding->fs_write.end());
    }

    *sandbox_namespace_identity = workerlet::network_namespace_identity(network_namespace_fd_);
    if (network_namespace_fd_ >= 0 && sandbox_namespace_identity->empty()) {
        *error = "sandbox setup failed: network namespace identity unavailable";
        return false;
    }

    const workerlet::WorkerStartupCapabilities startup_caps =
        workerlet::evaluate_worker_startup_capabilities(
            config_.egress_policy, config_.legacy_egress_configured, config_.capability_policy,
            bindings_, config_.nodejs_compat_enabled);
    sandbox_config.allow_network_client = startup_caps.any_network_allowed;
    warm_pre_sandbox_uv_threadpool(config_.strict_sandbox, startup_caps);

    std::string source_map_error;
    if (!map_borrowed_source(&source_map_error)) {
        *error = std::string("borrowed source mapping failed: ") + source_map_error;
        return false;
    }
    std::string ca_load_error;
    if (!preload_tls_ca_bundle(&ca_load_error)) {
        *error = std::string("TLS CA bundle preload failed: ") + ca_load_error;
        return false;
    }
    std::string sandbox_error;
    if (!workerlet::apply_sandbox(sandbox_config, sandbox_features, sandbox_landlock_abi,
                                  sandbox_seccomp_mode, &sandbox_error)) {
        *error = std::string("sandbox setup failed: ") + sandbox_error;
        return false;
    }
    return true;
}

uint32_t WorkerRuntime::compute_confirmed_capabilities() const {
    uint32_t caps =
        (config_.host_capabilities & workerlet::protocol::kCapChannelConfirm)
            ? workerlet::protocol::kCapDuplexChannel | workerlet::protocol::kCapUpgrade |
                  workerlet::protocol::kCapChannelLayoutA2 |
                  workerlet::protocol::kCapChannelConfirm |
                  (config_.host_capabilities & (workerlet::protocol::kCapChannelCloseFinal |
                                                workerlet::protocol::kCapFetchUpgrade |
                                                workerlet::protocol::kCapConnectionLifetime))
            : 0;
    if (inspector_.is_enabled()) {
        caps |= workerlet::protocol::kCapInspector;
    }
    if (config_.worker_memory_budget != UINT64_MAX) {
        caps |= workerlet::protocol::kCapWorkerMemory;
    }
    if (config_.module_worker_present) {
        caps |= workerlet::protocol::kCapModuleWorker;
    }
    if (config_.nodejs_compat_enabled) {
        caps |= workerlet::protocol::kCapNodejsCompat;
    }
    if (config_.service_worker_syntax_enabled) {
        caps |= workerlet::protocol::kCapServiceWorker;
    }
    return caps;
}

void WorkerRuntime::enforce_darwin_memory_limit() const {
#if defined(__APPLE__)
    if (config_.process_memory_limit != 0 &&
        workerlet::darwin_phys_footprint_bytes() > config_.process_memory_limit) {
        _exit(137);
    }
#endif
}

#if defined(_WIN32)
uint32_t WorkerRuntime::win32_handle_budget() const {
    static const uint32_t kWin32InternalHandleReserve = 16u;
    return config_.file_descriptor_limit > kWin32InternalHandleReserve
               ? (config_.file_descriptor_limit - kWin32InternalHandleReserve)
               : 0u;
}

void WorkerRuntime::snapshot_win32_baseline_handles() {
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count)) {
        win32_baseline_os_handles_ = count;
    }
}

bool WorkerRuntime::win32_handle_quota_allows(uint32_t additional) const {
    DWORD current_os_handles = 0;
    uint64_t os_delta = 0;
    if (win32_baseline_os_handles_ > 0 &&
        GetProcessHandleCount(GetCurrentProcess(), &current_os_handles) &&
        current_os_handles > win32_baseline_os_handles_) {
        os_delta = static_cast<uint64_t>(current_os_handles - win32_baseline_os_handles_);
    }
    const size_t active_channels = channels_ ? channels_->registry().live_count() : 0u;
    const size_t active_binding_objs = binding_handles_.size() + binding_streams_.active_streams();
    const uint64_t tracked =
        static_cast<uint64_t>(active_channels) + static_cast<uint64_t>(active_binding_objs);
    const uint64_t live =
        (std::max<uint64_t>)(os_delta, tracked) + static_cast<uint64_t>(additional);
    return live <= static_cast<uint64_t>(win32_handle_budget());
}
#endif

JSValue WorkerRuntime::js_wasm_dynamic_compile_allowed(JSContext* ctx, JSValueConst, int,
                                                       JSValueConst*) {
    const WorkerRuntime* self = g_worker;
    if (self != NULL) {
        return JS_NewBool(ctx, self->config_.capability_policy.engine_operation_allowed(
                                   ctx == self->ctx_ ? "wasm" : "binding-wasm"));
    }
    return JS_TRUE;
}

int WorkerRuntime::user_wasm_compile_check(void* opaque) {
    const WorkerRuntime* self = static_cast<const WorkerRuntime*>(opaque);
#if defined(__APPLE__)
    if (self != NULL && self->config_.process_memory_limit != 0) {
        self->enforce_darwin_memory_limit();
    }
#endif
    if (self != NULL && !self->config_.capability_policy.engine_operation_allowed("wasm")) {
        return -1;
    }
    return 0;
}

int WorkerRuntime::binding_wasm_compile_check(void* opaque) {
    const WorkerRuntime* self = static_cast<const WorkerRuntime*>(opaque);
#if defined(__APPLE__)
    if (self != NULL && self->config_.process_memory_limit != 0) {
        self->enforce_darwin_memory_limit();
    }
#endif
    if (self != NULL && !self->config_.capability_policy.engine_operation_allowed("binding-wasm")) {
        return -1;
    }
    return 0;
}

// Fills the diagnostic message a denied fetch reports to the app.
// The hook contract is: reason is written only on deny; callers zero
// it before the check.
void WorkerRuntime::set_egress_deny_reason(char* reason, size_t reason_size,
                                           const std::string& resource,
                                           workerlet::EgressDenyReason deny_reason) {
    if (!reason || reason_size == 0) {
        return;
    }
    switch (deny_reason) {
    case workerlet::EgressDenyReason::kProtected:
        snprintf(reason, reason_size,
                 "Network request denied by egress policy: address "
                 "'%s' is in a protected range and not explicitly "
                 "authorized",
                 resource.c_str());
        break;
    case workerlet::EgressDenyReason::kExplicitDeny:
        snprintf(reason, reason_size,
                 "Network request denied by egress policy: denied by "
                 "an explicit egress rule");
        break;
    case workerlet::EgressDenyReason::kNoMatch:
    case workerlet::EgressDenyReason::kNone:
    default:
        snprintf(reason, reason_size,
                 "Network request denied by egress policy: '%s' is "
                 "not authorized",
                 resource.c_str());
        break;
    }
}

// §7.7: the Binding Runtime's egress gate. The binding id comes from
// the dispatch window (current_binding_id_); no valid binding context
// fails closed before any syscall. The check consults only the named
// Binding policy — never the User policy.
int WorkerRuntime::binding_egress_check(void* opaque, const char* host, uint16_t port,
                                        const struct sockaddr* address, socklen_t address_len,
                                        char* reason, size_t reason_size) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    if (reason && reason_size != 0) {
        reason[0] = '\0';
    }
    if (!self || !self->binding_io_allowed() || (!host && !address)) {
        return 0;
    }
    const workerlet::BindingPolicy* policy =
        self->binding_policies_.policy(self->current_binding_id_);
    const bool dns_request = host != NULL && port == 0 && address == NULL;
    if (policy == NULL || !policy->has_net_policy) {
        if (reason && reason_size != 0) {
            const std::string text = dns_request
                                         ? "WORKERLET_DNS_EGRESS_DENIED: " + std::string(host)
                                         : "egress denied: no binding net policy";
            std::snprintf(reason, reason_size, "%s", text.c_str());
        }
        return 0;
    }
    if (dns_request) {
        const std::string host_text(host);
        const workerlet::EgressDecision dns = policy->egress.decide_host_any_port(host_text);
        if (!dns.allowed) {
            if (reason && reason_size != 0) {
                const std::string text = "WORKERLET_DNS_EGRESS_DENIED: " + host_text;
                std::snprintf(reason, reason_size, "%s", text.c_str());
            }
            return 0;
        }
        return 1;
    }

    uint16_t effective_port = port;
    if (effective_port == 0 && address != NULL) {
        if (address->sa_family == AF_INET &&
            address_len >= static_cast<socklen_t>(sizeof(sockaddr_in))) {
            effective_port = ntohs(reinterpret_cast<const sockaddr_in*>(address)->sin_port);
        } else if (address->sa_family == AF_INET6 &&
                   address_len >= static_cast<socklen_t>(sizeof(sockaddr_in6))) {
            effective_port = ntohs(reinterpret_cast<const sockaddr_in6*>(address)->sin6_port);
        }
    }
    if (effective_port == 0) {
        return 0;
    }

    if (host != NULL) {
        const std::string host_text(host);
        const workerlet::EgressDecision host_decision =
            policy->egress.decide_host(host_text, effective_port);
        if (!host_decision.allowed) {
            if (reason && reason_size != 0) {
                const std::string text = "egress denied by binding policy: " + host_text + ":" +
                                         std::to_string(effective_port);
                std::snprintf(reason, reason_size, "%s", text.c_str());
            }
            return 0;
        }
    }
    // A resolved/raw address is checked after its host/literal preflight.
    // Raw TCP/UDP call the same gate a second time with only sockaddr;
    // derive the embedded port so the second stage cannot accidentally
    // fail open or reject every explicitly allowed client connection.
    if (address != NULL) {
        const workerlet::EgressDecision address_decision =
            policy->egress.decide_resolved_address_authoritative(address, address_len,
                                                                 effective_port);
        if (!address_decision.allowed) {
            if (reason && reason_size != 0) {
                const std::string text = "egress denied by binding policy: resolved address";
                std::snprintf(reason, reason_size, "%s", text.c_str());
            }
            return 0;
        }
    }
    return 1;
}

// Check the original path, before any normalization could erase a link.
// New children may be absent. The actual open also rejects a linked leaf.
bool WorkerRuntime::binding_path_allowed(const std::string& path) {
#if defined(__linux__) && defined(SYS_openat2)
    struct open_how how = {};
    how.flags = O_PATH | O_CLOEXEC;
    how.resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    const int fd =
        static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how)));
    if (fd < 0) {
        return errno == ENOENT;
    }
    close(fd);
    return true;
#else
#if defined(_WIN32)
    std::string normalized;
    if (!normalize_windows_fs_path(path, &normalized))
        return false;
    std::string original = path;
    std::replace(original.begin(), original.end(), '\\', '/');
    original[0] = normalized[0];
    if (original != normalized)
        return false;
    size_t pos = 3;
#elif defined(__APPLE__)
    const std::string normalized = workerlet::canonicalize_darwin_system_symlink_path(path);
    size_t pos = 1;
#else
    const std::string& normalized = path;
    size_t pos = 1;
#endif
    while (pos < normalized.size()) {
        const size_t end = normalized.find('/', pos);
        const std::string prefix = normalized.substr(0, end);
#if defined(_WIN32)
        std::wstring wide;
        if (!workerlet::win32::utf8_to_wide(prefix, &wide) || wide.empty())
            return false;
        const DWORD attrs = GetFileAttributesW(wide.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            const DWORD code = GetLastError();
            return code == ERROR_PATH_NOT_FOUND || code == ERROR_FILE_NOT_FOUND;
        }
        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT)
            return false;
#else
        struct stat st = {};
        if (lstat(prefix.c_str(), &st) < 0)
            return errno == ENOENT;
        if (S_ISLNK(st.st_mode))
            return false;
#endif
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    return true;
#endif
}

// §3.1: the Binding Runtime's FS gate consults the current binding's policy; no
// valid binding context fails closed before the syscall.
int WorkerRuntime::binding_fs_check(void* opaque, const char* path, int access_kind, char* reason,
                                    size_t reason_size) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    if (reason && reason_size != 0) {
        reason[0] = '\0';
    }
    if (!self || !self->binding_io_allowed()) {
        return 0;
    }
    // Already-open files and directories have passed the path and owner checks.
    if (access_kind == 3) {
        return 1;
    }
    if (!path) {
        return 0;
    }
    const workerlet::BindingPolicy* policy =
        self->binding_policies_.policy(self->current_binding_id_);
    const bool is_watch = access_kind == 2;
    const bool watch_profile =
        policy != NULL && std::find(policy->profiles.begin(), policy->profiles.end(),
                                    "filesystem-watch") != policy->profiles.end();
    if (policy == NULL || (is_watch && !watch_profile)) {
        if (reason && reason_size != 0) {
            const std::string text = is_watch && policy != NULL ? "WORKERLET_FSWATCH_PROFILE_DENIED"
                                                                : "fs denied: no binding policy";
            std::snprintf(reason, reason_size, "%s", text.c_str());
        }
        return 0;
    }
    const workerlet_permission_name permission =
        access_kind == 1 ? WORKERLET_PERMISSION_WRITE : WORKERLET_PERMISSION_READ;
#if defined(__APPLE__)
    const std::string checked_path = workerlet::canonicalize_darwin_system_symlink_path(path);
#else
    const std::string checked_path(path);
#endif
    const workerlet::PermissionDecision decision =
        policy->capability.evaluate(permission, checked_path);
    if (decision.state != WORKERLET_PERMISSION_STATE_GRANTED || !binding_path_allowed(checked_path)
#if defined(_WIN32)
        || !win32_verify_binding_final_path(policy->capability, permission, checked_path)
#endif
    ) {
        if (reason && reason_size != 0) {
            const std::string text = std::string("fs denied by binding policy: ") + path;
            std::snprintf(reason, reason_size, "%s", text.c_str());
        }
        return 0;
    }
#if defined(_WIN32)
    if (!self->win32_handle_quota_allows(1u)) {
        if (reason && reason_size != 0) {
            std::snprintf(reason, reason_size, "EMFILE: worker handle quota exceeded");
        }
        return 0;
    }
#endif
    return 1;
}

// WASI receives only the conventional stream whose exact public name is
// present in the current Binding policy. The stream and Binding origin
// both come from native code, never from a caller-supplied origin value.
int WorkerRuntime::binding_stdio_check(void* opaque, const char* stream, char* reason,
                                       size_t reason_size) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    if (reason && reason_size != 0) {
        reason[0] = '\0';
    }
    if (!self || !self->binding_io_allowed() || !stream) {
        return 0;
    }
    const workerlet::BindingPolicy* policy =
        self->binding_policies_.policy(self->current_binding_id_);
    if (policy != NULL &&
        std::find(policy->stdio.begin(), policy->stdio.end(), stream) != policy->stdio.end()) {
        return 1;
    }
    if (reason && reason_size != 0) {
        const std::string text = std::string("stdio denied by binding policy: ") + stream;
        std::snprintf(reason, reason_size, "%s", text.c_str());
    }
    return 0;
}

uint64_t WorkerRuntime::user_wasm_deadline(void* opaque) {
    const auto* self = static_cast<const WorkerRuntime*>(opaque);
    if (self->poisoned_) {
        return self->poison_deadline_ns_;
    }
    const auto* token = self->current_token_;
    if (!token || self->inspector_.is_paused()) {
        return 0;
    }
    return token->hard_terminated || token->http_failed_hard ? 1 : token->deadline_ns;
}

// SQLite runs synchronously on this thread. Do not re-enter JS, poll IPC or
// mark a cooperative database interruption as a fatal QuickJS unwind.
uint64_t WorkerRuntime::sqlite_deadline(void* opaque) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    if (self->binding_shutdown_deadline_ns_) {
        return self->binding_shutdown_deadline_ns_;
    }
    if (self->binding_disposal_state_.deadline_ns) {
        return self->binding_disposal_state_.deadline_ns;
    }
    if (self->poisoned_) {
        return self->poison_deadline_ns_;
    }
    if (self->inspector_.is_paused()) {
        return 0;
    }
    // The call scope follows Promise reactions and timers, unlike the
    // dispatch stack. A retired scope must never start more database work.
    const BindingCallScope* scope = self->current_binding_call_scope_;
    if (!scope) {
        return 0;
    }
    if (scope->retired || scope->cancelled) {
        return 1;
    }
    // Console jobs share the synthetic scope of their inspector connection.
    if (self->inspector_.is_active_synth_eval_scope(scope->call_id)) {
        return 0;
    }
    const auto found = self->pending_binding_calls_.find(scope->call_id);
    if (found == self->pending_binding_calls_.end() ||
        found->second.state == BindingCallState::kCanceling) {
        return 1;
    }
    return found->second.deadline_ns;
}

// A cancelled operation may still release resources and settle promises.
// It cannot initiate more I/O. Successful calls may own live streams.
bool WorkerRuntime::binding_io_allowed() const {
    const BindingCallScope* scope = current_binding_call_scope_;
    if (!scope) {
        return true;
    }
    if (scope->retired || scope->cancelled) {
        return false;
    }
    const auto found = pending_binding_calls_.find(scope->call_id);
    return found == pending_binding_calls_.end() || inspector_.is_paused() ||
           !workerlet::is_binding_call_expired(uv_hrtime(), found->second.deadline_ns);
}

bool WorkerRuntime::user_io_allowed() const {
    const auto* token = current_token_;
    return !poisoned_ && (!token || (!token->terminal && !token->hard_terminated &&
                                     !token->http_failed_hard && token->registered));
}

int WorkerRuntime::egress_check(void* opaque, const char* host, uint16_t port,
                                const struct sockaddr* address, socklen_t address_len, char* reason,
                                size_t reason_size) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    if (reason && reason_size != 0) {
        reason[0] = '\0';
    }
    if (!self || !self->user_io_allowed() || !host || port == 0) {
        return 0;
    }
    const std::string host_text(host);
    const std::string resource = host_text + ":" + std::to_string(port);
    workerlet::EgressDecision decision;
    if (self->config_.capability_policy.enabled()) {
        decision = self->config_.capability_policy.net_policy().decide_host(host_text, port);
    } else {
        decision = self->config_.egress_policy.decide_host(host_text, port);
    }
    if (!decision.allowed) {
        self->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                         self->active_request_id(), decision.rule_id, std::string(), "net", "host",
                         resource);
        set_egress_deny_reason(reason, reason_size, resource, decision.deny_reason);
        return 0;
    }
    if (self->config_.capability_policy.enabled() && self->config_.legacy_egress_configured) {
        const workerlet::EgressDecision legacy =
            self->config_.egress_policy.decide_host(host_text, port);
        if (!legacy.allowed) {
            self->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             self->active_request_id(), legacy.rule_id, std::string(), "net",
                             "host", resource);
            set_egress_deny_reason(reason, reason_size, resource, legacy.deny_reason);
            return 0;
        }
    }
    if (address) {
        // The hostname passed the host stage, so the address being connected
        // came from the fetch engine's own resolution of that authorized
        // hostname: only explicit address rules may still deny it. This applies
        // equally to public and internal DNS names, including when they resolve
        // into a protected range.
        if (self->config_.capability_policy.enabled()) {
            decision =
                self->config_.capability_policy.net_policy().decide_resolved_address_authoritative(
                    address, address_len, port);
        } else {
            decision = self->config_.egress_policy.decide_resolved_address_authoritative(
                address, address_len, port);
        }
        if (!decision.allowed) {
            self->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             self->active_request_id(), decision.rule_id, std::string(), "net",
                             "address", resource);
            set_egress_deny_reason(reason, reason_size, resource, decision.deny_reason);
            return 0;
        }
        if (self->config_.capability_policy.enabled() && self->config_.legacy_egress_configured) {
            const workerlet::EgressDecision legacy =
                self->config_.egress_policy.decide_resolved_address_authoritative(
                    address, address_len, port);
            if (!legacy.allowed) {
                self->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                                 self->active_request_id(), legacy.rule_id, std::string(), "net",
                                 "address", resource);
                set_egress_deny_reason(reason, reason_size, resource, legacy.deny_reason);
                return 0;
            }
        }
    } else {
        self->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_ALLOW,
                         self->active_request_id(), decision.rule_id, std::string(), "net", "host",
                         resource);
    }
    return 1;
}

workerlet_audit_decision WorkerRuntime::audit_decision(workerlet_permission_state state) {
    switch (state) {
    case WORKERLET_PERMISSION_STATE_GRANTED:
        return WORKERLET_AUDIT_ALLOW;
    case WORKERLET_PERMISSION_STATE_PARTIAL:
        return WORKERLET_AUDIT_PARTIAL;
    case WORKERLET_PERMISSION_STATE_UNAVAILABLE:
        return WORKERLET_AUDIT_UNAVAILABLE;
    case WORKERLET_PERMISSION_STATE_DENIED:
        return WORKERLET_AUDIT_DENY;
    }
    return WORKERLET_AUDIT_DENY;
}

void WorkerRuntime::emit_audit(workerlet_audit_stage stage, workerlet_audit_decision decision,
                               uint64_t request_id, uint32_t rule_id, const std::string& module,
                               const std::string& capability, const std::string& resource_kind,
                               const std::string& resource) {
    const uint64_t now = uv_hrtime();
    if (audit_state_.window_started_ns == 0 ||
        now - audit_state_.window_started_ns >= UINT64_C(1000000000)) {
        audit_state_.window_started_ns = now;
        audit_state_.window_count = 0;
        audit_state_.repeat_key.clear();
        audit_state_.repeat_count = 0;
    }
    if (decision != WORKERLET_AUDIT_ALLOW) {
        // §6.3: the dedup key must carry request identity, otherwise one
        // repeated deny across two requests collapses into one audit.
        // Worker-scope audits (id 0) still dedup per rule.
        std::string repeat_key =
            std::to_string(request_id) + ":" + std::to_string(static_cast<uint32_t>(stage)) + ":" +
            std::to_string(static_cast<uint32_t>(decision)) + ":" + std::to_string(rule_id);
        const std::string* repeat_fields[] = {&module, &capability, &resource_kind, &resource};
        for (size_t index = 0; index < sizeof(repeat_fields) / sizeof(repeat_fields[0]); ++index) {
            repeat_key.push_back('\0');
            repeat_key.append(*repeat_fields[index]);
        }
        if (repeat_key == audit_state_.repeat_key) {
            ++audit_state_.repeat_count;
        } else {
            audit_state_.repeat_key.swap(repeat_key);
            audit_state_.repeat_count = 1;
        }
        if (audit_state_.repeat_count > 8) {
            return;
        }
    }
    // Audit output itself must not become an application-controlled DoS.
    if (audit_state_.window_count >= 64) {
        return;
    }
    ++audit_state_.window_count;

    workerlet::protocol::Frame frame;
    frame.type = workerlet::protocol::kAudit;
    frame.flags = 0;
    frame.request_id = request_id;
    workerlet::protocol::append_u32(&frame.payload, 1);
    workerlet::protocol::append_u32(&frame.payload, static_cast<uint32_t>(stage));
    workerlet::protocol::append_u32(&frame.payload, static_cast<uint32_t>(decision));
    workerlet::protocol::append_u64(&frame.payload,
#if defined(_WIN32)
                                    static_cast<uint64_t>(workerlet::win32::getpid()));
#else
                                    static_cast<uint64_t>(getpid()));
#endif
    workerlet::protocol::append_u32(&frame.payload, rule_id);
    workerlet::protocol::append_u32(&frame.payload, config_.capability_policy.enabled()
                                                        ? config_.capability_policy.version()
                                                        : 0);
    const std::string& application = config_.capability_policy.application_identity();
    const std::string manifest(workerlet::capability_manifest_hash());
    const std::string* fields[] = {&application,   &module,   &capability,
                                   &resource_kind, &resource, &manifest};
    for (size_t index = 0; index < sizeof(fields) / sizeof(fields[0]); ++index) {
        append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(fields[index]->data()),
                        fields[index]->size());
    }
    queue_output(frame);
}

bool WorkerRuntime::permission_from_name(const std::string& name,
                                         workerlet_permission_name* permission) {
    if (!permission) {
        return false;
    }
    struct Entry {
        const char* name;
        workerlet_permission_name permission;
    };
    static const Entry entries[] = {{"read", WORKERLET_PERMISSION_READ},
                                    {"write", WORKERLET_PERMISSION_WRITE},
                                    {"net", WORKERLET_PERMISSION_NET},
                                    {"env", WORKERLET_PERMISSION_ENV},
                                    {"sys", WORKERLET_PERMISSION_SYS},
                                    {"ffi", WORKERLET_PERMISSION_FFI},
                                    {"rawSocket", WORKERLET_PERMISSION_RAW_SOCKET},
                                    {"stdio", WORKERLET_PERMISSION_STDIO},
                                    {"storage", WORKERLET_PERMISSION_STORAGE},
                                    {"engine", WORKERLET_PERMISSION_ENGINE}};
    for (size_t index = 0; index < sizeof(entries) / sizeof(entries[0]); ++index) {
        if (name == entries[index].name) {
            *permission = entries[index].permission;
            return true;
        }
    }
    return false;
}

workerlet::PermissionDecision WorkerRuntime::effective_query(workerlet_permission_name permission,
                                                             const std::string& resource,
                                                             uint16_t port) const {
    workerlet::PermissionDecision decision =
        config_.capability_policy.query(permission, resource, port);
    if (permission != WORKERLET_PERMISSION_NET || !config_.legacy_egress_configured) {
        return decision;
    }
    if (resource.empty() || port == 0) {
        const workerlet_permission_state legacy = config_.egress_policy.query_state();
        if (decision.state == WORKERLET_PERMISSION_STATE_DENIED ||
            legacy == WORKERLET_PERMISSION_STATE_DENIED) {
            decision.state = WORKERLET_PERMISSION_STATE_DENIED;
        } else if (decision.state == WORKERLET_PERMISSION_STATE_GRANTED &&
                   legacy == WORKERLET_PERMISSION_STATE_GRANTED) {
            decision.state = WORKERLET_PERMISSION_STATE_GRANTED;
        } else {
            decision.state = WORKERLET_PERMISSION_STATE_PARTIAL;
        }
        decision.rule_id = 0;
        return decision;
    }
    const workerlet::EgressDecision legacy = config_.egress_policy.decide_host(resource, port);
    if (decision.state == WORKERLET_PERMISSION_STATE_GRANTED && !legacy.allowed) {
        decision.state = WORKERLET_PERMISSION_STATE_DENIED;
        decision.rule_id = legacy.rule_id;
    }
    return decision;
}

} // namespace worker
} // namespace workerlet
