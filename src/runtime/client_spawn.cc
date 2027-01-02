#include "runtime/client_internal.h"
#include "runtime/client_memory.h"

#include "common/ipc_validation.h"

#include <errno.h>

#if defined(_WIN32)
#include "common/sandbox_win32_token.h"
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include "common/cgroup_io.h"
#include <linux/magic.h>
#include <linux/nsfs.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/vfs.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace {

const uint32_t kCgroupResourceLimitFields =
    WORKERLET_RESOURCE_LIMIT_CGROUP_CPU_MAX | WORKERLET_RESOURCE_LIMIT_CGROUP_CPU_WEIGHT |
    WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_HIGH | WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_MAX |
    WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_SWAP_MAX | WORKERLET_RESOURCE_LIMIT_CGROUP_PIDS_MAX;

uint64_t default_u64(uint64_t value, uint64_t fallback) { return value ? value : fallback; }

uint32_t default_u32(uint32_t value, uint32_t fallback) { return value ? value : fallback; }

bool set_nonblocking_cloexec(int fd) {
#if defined(_WIN32)
    // Windows has no FD_CLOEXEC: handles cross the process boundary only
    // through the explicit inheritable-handle list at spawn time.
    return workerlet::win32::set_socket_nonblocking(fd);
#else
    const int status_flags = fcntl(fd, F_GETFL, 0);
    const int descriptor_flags = fcntl(fd, F_GETFD, 0);
    return status_flags >= 0 && descriptor_flags >= 0 &&
           fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) == 0 &&
           fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC) == 0;
#endif
}

#if defined(__linux__)
using workerlet::cgroup_read_at;
using workerlet::cgroup_value_matches;
using workerlet::cgroup_write_at;

struct CgroupSetting {
    std::string name;
    std::string desired;
    std::string original;
    bool applied;

    CgroupSetting(const char* setting_name, const std::string& setting_value)
        : name(setting_name), desired(setting_value), applied(false) {}
};

std::string cgroup_limit_value(uint64_t value) {
    return value == WORKERLET_RESOURCE_UNLIMITED ? std::string("max") : std::to_string(value);
}

bool cgroup_pid_list_contains(const std::string& members, const std::string& pid) {
    size_t begin = 0;
    while (begin <= members.size()) {
        const size_t end = members.find('\n', begin);
        const size_t length = end == std::string::npos ? members.size() - begin : end - begin;
        if (length == pid.size() && members.compare(begin, length, pid) == 0) {
            return true;
        }
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    }
    return false;
}

void rollback_cgroup_settings(int directory, std::vector<CgroupSetting>* settings) {
    for (std::vector<CgroupSetting>::reverse_iterator it = settings->rbegin();
         it != settings->rend(); ++it) {
        if (it->applied) {
            cgroup_write_at(directory, it->name.c_str(), it->original);
        }
    }
}

bool configure_and_attach_cgroup_v2(pid_t pid, const char* path,
                                    const workerlet_resource_limits& limits) {
    const int directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) {
        return false;
    }
    struct statfs filesystem;
    if (fstatfs(directory, &filesystem) != 0 ||
        static_cast<unsigned long>(filesystem.f_type) !=
            static_cast<unsigned long>(CGROUP2_SUPER_MAGIC)) {
        close(directory);
        errno = ENOTSUP;
        return false;
    }

    std::vector<CgroupSetting> settings;
    if ((limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_CPU_MAX) != 0) {
        settings.push_back(
            CgroupSetting("cpu.max", cgroup_limit_value(limits.cgroup_cpu_quota_us) + " " +
                                         std::to_string(limits.cgroup_cpu_period_us)));
    }
    if ((limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_CPU_WEIGHT) != 0) {
        settings.push_back(CgroupSetting("cpu.weight", std::to_string(limits.cgroup_cpu_weight)));
    }
    if ((limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_HIGH) != 0) {
        settings.push_back(
            CgroupSetting("memory.high", cgroup_limit_value(limits.cgroup_memory_high_bytes)));
    }
    if ((limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_MAX) != 0) {
        settings.push_back(
            CgroupSetting("memory.max", cgroup_limit_value(limits.cgroup_memory_max_bytes)));
    }
    if ((limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_SWAP_MAX) != 0) {
        settings.push_back(CgroupSetting("memory.swap.max",
                                         cgroup_limit_value(limits.cgroup_memory_swap_max_bytes)));
    }
    if ((limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_PIDS_MAX) != 0) {
        settings.push_back(
            CgroupSetting("pids.max", limits.cgroup_pids_max == WORKERLET_RESOURCE_PIDS_UNLIMITED
                                          ? std::string("max")
                                          : std::to_string(limits.cgroup_pids_max)));
    }

    for (std::vector<CgroupSetting>::iterator it = settings.begin(); it != settings.end(); ++it) {
        if (!cgroup_read_at(directory, it->name.c_str(), &it->original)) {
            close(directory);
            return false;
        }
    }
    for (std::vector<CgroupSetting>::iterator it = settings.begin(); it != settings.end(); ++it) {
        /*
         * Mark it before the write so even an unexpected short controller
         * write is restored from the value captured above.
         */
        it->applied = true;
        if (!cgroup_write_at(directory, it->name.c_str(), it->desired)) {
            const int failure = errno;
            rollback_cgroup_settings(directory, &settings);
            close(directory);
            errno = failure;
            return false;
        }
        std::string actual;
        const bool read_back = cgroup_read_at(directory, it->name.c_str(), &actual);
        if (!read_back || !cgroup_value_matches(it->name, it->desired, actual)) {
            const int failure = read_back ? EIO : errno;
            rollback_cgroup_settings(directory, &settings);
            close(directory);
            errno = failure;
            return false;
        }
    }

    const std::string value = std::to_string(pid);
    if (!cgroup_write_at(directory, "cgroup.procs", value)) {
        const int failure = errno;
        rollback_cgroup_settings(directory, &settings);
        close(directory);
        errno = failure;
        return false;
    }
    std::string members;
    const bool membership_read = cgroup_read_at(directory, "cgroup.procs", &members);
    if (!membership_read || !cgroup_pid_list_contains(members, value)) {
        const int failure = membership_read ? EIO : errno;
        rollback_cgroup_settings(directory, &settings);
        close(directory);
        errno = failure;
        return false;
    }
    close(directory);
    return true;
}
#endif

#if defined(_WIN32)
void kill_and_reap(HANDLE process) {
    if (!process) {
        return;
    }
    // TerminateProcess requests asynchronous completion. Failed spawn must
    // retain its owned handle until the kernel confirms the process exit.
    TerminateProcess(process, 1);
    WaitForSingleObject(process, INFINITE);
    CloseHandle(process);
}

// Probes whether the worker binary is readable and executable by the caller
// yet blocked for the strict Restricted Token (which drops CurrentUser and
// relies on BUILTIN\Users S-1-5-32-545 RX ACEs, e.g. under %USERPROFILE%).
bool worker_binary_lacks_users_rx(const std::wstring& wpath) {
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD access = FILE_READ_DATA | FILE_EXECUTE | FILE_READ_ATTRIBUTES;
    HANDLE caller_handle =
        CreateFileW(wpath.c_str(), access, share, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (caller_handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(caller_handle);

    workerlet::win32_sandbox::StrictTokenOptions opts;
    opts.keep_current_user = false;
    HANDLE restricted_primary = NULL;
    if (!workerlet::win32_sandbox::create_strict_primary_token(opts, &restricted_primary, NULL)) {
        return false;
    }
    HANDLE imp_token = NULL;
    const BOOL dup_ok = DuplicateTokenEx(restricted_primary, TOKEN_IMPERSONATE | TOKEN_QUERY, NULL,
                                         SecurityImpersonation, TokenImpersonation, &imp_token);
    CloseHandle(restricted_primary);
    if (!dup_ok || imp_token == NULL) {
        return false;
    }
    HANDLE prev_thread_token = NULL;
    const bool had_thread_token =
        OpenThreadToken(GetCurrentThread(), TOKEN_IMPERSONATE, TRUE, &prev_thread_token) != FALSE;
    if (!had_thread_token && GetLastError() != ERROR_NO_TOKEN) {
        CloseHandle(imp_token);
        return false;
    }
    if (!ImpersonateLoggedOnUser(imp_token)) {
        if (had_thread_token) {
            CloseHandle(prev_thread_token);
        }
        CloseHandle(imp_token);
        return false;
    }
    HANDLE probe =
        CreateFileW(wpath.c_str(), access, share, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    const DWORD err = (probe == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
    if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
    }
    if (had_thread_token) {
        (void)SetThreadToken(NULL, prev_thread_token);
        CloseHandle(prev_thread_token);
    } else {
        (void)RevertToSelf();
    }
    CloseHandle(imp_token);
    return probe == INVALID_HANDLE_VALUE && err == ERROR_ACCESS_DENIED;
}
#else
void kill_and_reap(pid_t pid) {
    if (pid <= 0) {
        return;
    }
    kill(pid, SIGKILL);
    pid_t result;
    do {
        result = waitpid(pid, NULL, 0);
    } while (result < 0 && errno == EINTR);
}
#endif

} // namespace

namespace workerlet {
namespace detail {

workerlet_result spawn_worker_internal(const workerlet_worker_config* input,
                                       const ResolvedProtocol& resolved,
                                       workerlet_worker** out_worker) {
    return workerlet::abi::guard_result(
        [&]() -> workerlet_result {
            if (!input || !out_worker || input->struct_size != sizeof(workerlet_worker_config) ||
                input->abi_version != WORKERLET_ABI_VERSION) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            // WP-06, spec §10.4: clear the output before ANY failure-capable body
            // step — policy validation and the Windows spawn preamble allocate
            // before the later null-out below, and an injected OOM there must
            // still leave the caller's pointer at NULL.
            *out_worker = NULL;

            workerlet_worker_config config = *input;
            workerlet::EgressPolicy validated_egress_policy;
            std::string egress_policy_error("");
            if (!validated_egress_policy.configure(config.egress_policy, &egress_policy_error)) {
                workerlet::abi::set_error(egress_policy_error.c_str());
                return WORKERLET_INVALID_ARGUMENT;
            }
            workerlet::CapabilityPolicy validated_capability_policy;
            std::string capability_policy_error("");
            const bool allow_injected_env =
                resolved.module_worker ||
                (resolved.capabilities & workerlet::protocol::kCapNodejsCompat) != 0;
            if (!validated_capability_policy.configure(
                    config.capability_policy, &capability_policy_error, allow_injected_env)) {
                workerlet::abi::set_error(capability_policy_error.c_str());
                return WORKERLET_INVALID_ARGUMENT;
            }
            size_t egress_rule_payload_size = 0;
            if (config.egress_policy) {
                for (uint32_t index = 0; index < config.egress_policy->rule_count; ++index) {
                    // §10.3: checked accumulation before any payload sizing.
                    size_t rule_size = 0;
                    if (!workerlet::abi::checked_add(
                            static_cast<size_t>(14),
                            std::strlen(config.egress_policy->rules[index].target), &rule_size) ||
                        !workerlet::abi::checked_add(egress_rule_payload_size, rule_size,
                                                     &egress_rule_payload_size)) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                }
            }
            size_t capability_payload_size = 0;
            if (config.capability_policy) {
                const workerlet_capability_policy& capability = *config.capability_policy;
                if (!workerlet::abi::checked_add(capability_payload_size,
                                                 std::strlen(capability.application_identity
                                                                 ? capability.application_identity
                                                                 : ""),
                                                 &capability_payload_size)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                for (uint32_t index = 0; index < capability.allowed_module_count; ++index) {
                    size_t module_size = 0;
                    if (!workerlet::abi::checked_add(static_cast<size_t>(2),
                                                     std::strlen(capability.allowed_modules[index]),
                                                     &module_size) ||
                        !workerlet::abi::checked_add(capability_payload_size, module_size,
                                                     &capability_payload_size)) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                }
                for (uint32_t index = 0; index < capability.rule_count; ++index) {
                    size_t rule_size = 0;
                    if (!workerlet::abi::checked_add(
                            static_cast<size_t>(14),
                            std::strlen(capability.rules[index].resource
                                            ? capability.rules[index].resource
                                            : ""),
                            &rule_size) ||
                        !workerlet::abi::checked_add(capability_payload_size, rule_size,
                                                     &capability_payload_size)) {
                        return WORKERLET_INVALID_ARGUMENT;
                    }
                }
                if (capability.net_policy) {
                    for (uint32_t index = 0; index < capability.net_policy->rule_count; ++index) {
                        size_t rule_size = 0;
                        if (!workerlet::abi::checked_add(
                                static_cast<size_t>(14),
                                std::strlen(capability.net_policy->rules[index].target),
                                &rule_size) ||
                            !workerlet::abi::checked_add(capability_payload_size, rule_size,
                                                         &capability_payload_size)) {
                            return WORKERLET_INVALID_ARGUMENT;
                        }
                    }
                }
            }
            const std::vector<std::pair<std::string, std::string>>& validated_environment =
                validated_capability_policy.env_entries();
            if (!workerlet::abi::checked_add(capability_payload_size, static_cast<size_t>(2),
                                             &capability_payload_size)) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            for (std::vector<std::pair<std::string, std::string>>::const_iterator it =
                     validated_environment.begin();
                 it != validated_environment.end(); ++it) {
                size_t entry_size = 0;
                if (!workerlet::abi::checked_add(static_cast<size_t>(4), it->first.size(),
                                                 &entry_size) ||
                    !workerlet::abi::checked_add(entry_size, it->second.size(), &entry_size) ||
                    !workerlet::abi::checked_add(capability_payload_size, entry_size,
                                                 &capability_payload_size)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
            }
            workerlet_resource_limits resource_limits;
            std::memset(&resource_limits, 0, sizeof(resource_limits));
            resource_limits.struct_size = sizeof(resource_limits);
            if (config.resource_limits) {
                if (config.resource_limits->struct_size != sizeof(workerlet_resource_limits)) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                resource_limits = *config.resource_limits;
            }
            uint32_t file_descriptor_limit = 64;
            if ((resource_limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_FILE_DESCRIPTORS) != 0) {
                file_descriptor_limit = resource_limits.file_descriptors;
            }
            config.js_heap_limit = default_u64(config.js_heap_limit, 64u * 1024u * 1024u);
            config.request_timeout_ms = default_u64(config.request_timeout_ms, 30000);
            config.js_stack_size = default_u32(config.js_stack_size, 1024u * 1024u);
            config.max_inflight_requests = default_u32(config.max_inflight_requests, 128);
            config.max_header_bytes = default_u32(config.max_header_bytes, 64u * 1024u);
            config.max_queued_bytes = default_u32(config.max_queued_bytes, 4u * 1024u * 1024u);
            config.initial_stream_window = default_u32(config.initial_stream_window, 256u * 1024u);
            const size_t ca_bundle_path_size =
                config.tls_ca_bundle_path ? std::strlen(config.tls_ca_bundle_path) : 0;
            const size_t cgroup_path_size =
                config.sandbox_cgroup_path ? std::strlen(config.sandbox_cgroup_path) : 0;
            const uint64_t max_safe_js_integer = UINT64_C(9007199254740991);
            workerlet::protocol::ModuleWorkerHelloExtension resolved_mw_ext =
                resolved.module_worker_ext;
            if (resolved.module_worker && resolved_mw_ext.max_active_tails == 0) {
                resolved_mw_ext.max_active_tails = static_cast<uint32_t>(std::min<uint64_t>(
                    std::max<uint64_t>(static_cast<uint64_t>(config.max_inflight_requests) * 2ULL,
                                       16ULL),
                    workerlet::protocol::kMaxModuleWorkerActiveTails));
            }
            const size_t mw_ext_wire_size =
                resolved.module_worker
                    ? (4u + workerlet::protocol::hello_module_worker_extension_body_size(
                                resolved_mw_ext))
                    : 0u;
            uint64_t memory_budget = resolved.memory_budget;
            if (resource_limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_MEMORY_MAX) {
                memory_budget = std::min(memory_budget, resource_limits.cgroup_memory_max_bytes);
            }
            const size_t hello_size =
                (memory_budget != UINT64_MAX ? sizeof(uint64_t) : 0) +
                workerlet::protocol::kHelloFixedPayloadSize + ca_bundle_path_size +
                egress_rule_payload_size + capability_payload_size +
                ((resolved.capabilities & workerlet::protocol::kCapChannelLayoutA2)
                     ? workerlet::protocol::kHelloA2ExtensionTotalSize
                     : 0) +
                mw_ext_wire_size;
            if (config.js_heap_limit > static_cast<uint64_t>(std::numeric_limits<int>::max()) ||
                (config.process_memory_limit != 0 &&
                 config.process_memory_limit < config.js_heap_limit) ||
                config.request_timeout_ms >
                    static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
                config.max_header_bytes < 8 ||
                config.max_header_bytes > workerlet::protocol::kMaxPayloadSize ||
                (resolved.module_worker && config.max_queued_bytes < 4096u) ||
                config.max_queued_bytes > workerlet::protocol::kMaxBufferedBytes ||
                ca_bundle_path_size > 4096 || hello_size > workerlet::protocol::kMaxPayloadSize ||
                workerlet::protocol::kHeaderSize + hello_size > config.max_queued_bytes ||
                config.max_fetch_request_body_bytes > max_safe_js_integer ||
                config.max_fetch_response_body_bytes > max_safe_js_integer ||
                config.strict_sandbox > 1 || config.sandbox_reserved != 0 ||
                config.egress_reserved != 0 || config.sandbox_network_namespace_fd < -1 ||
                (config.sandbox_required_features &
                 ~workerlet::platform_valid_sandbox_feature_mask()) != 0 ||
                (!config.strict_sandbox && config.sandbox_required_features != 0) ||
                cgroup_path_size > 4096 ||
                (cgroup_path_size != 0 && config.sandbox_cgroup_path[0] != '/') ||
                resource_limits.reserved != 0 ||
                (resource_limits.enabled_fields &
                 ~static_cast<uint32_t>(WORKERLET_RESOURCE_LIMIT_ALL)) != 0 ||
                ((resource_limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_FILE_DESCRIPTORS) !=
                     0 &&
                 file_descriptor_limit < 4) ||
                ((resource_limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_CPU_WEIGHT) !=
                     0 &&
                 (resource_limits.cgroup_cpu_weight < 1 ||
                  resource_limits.cgroup_cpu_weight > 10000)) ||
                ((resource_limits.enabled_fields & WORKERLET_RESOURCE_LIMIT_CGROUP_CPU_MAX) != 0 &&
                 (resource_limits.cgroup_cpu_period_us < 1000 ||
                  resource_limits.cgroup_cpu_period_us > 1000000 ||
                  resource_limits.cgroup_cpu_quota_us == 0 ||
                  (resource_limits.cgroup_cpu_quota_us != WORKERLET_RESOURCE_UNLIMITED &&
                   resource_limits.cgroup_cpu_quota_us < 1000)))) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (config.sandbox_network_namespace_fd >= 0) {
#if defined(__linux__)
                if (!config.strict_sandbox ||
                    ioctl(config.sandbox_network_namespace_fd, NS_GET_NSTYPE) != CLONE_NEWNET) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                config.sandbox_required_features |= WORKERLET_SANDBOX_FEATURE_NETWORK_NAMESPACE;
#else
                return WORKERLET_INVALID_ARGUMENT;
#endif
            } else if ((config.sandbox_required_features &
                        WORKERLET_SANDBOX_FEATURE_NETWORK_NAMESPACE) != 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if (config.strict_sandbox) {
                const bool inspector_requested =
                    (resolved.capabilities & workerlet::protocol::kCapInspector) != 0;
                config.sandbox_required_features |=
                    workerlet::platform_strict_base_features(inspector_requested);
            }
            if (cgroup_path_size != 0) {
#if !defined(__linux__)
                return WORKERLET_INVALID_ARGUMENT;
#else
                if (!config.strict_sandbox) {
                    return WORKERLET_INVALID_ARGUMENT;
                }
                config.sandbox_required_features |= WORKERLET_SANDBOX_FEATURE_CGROUP_V2;
#endif
            }
            if ((config.sandbox_required_features & WORKERLET_SANDBOX_FEATURE_CGROUP_V2) != 0 &&
                cgroup_path_size == 0) {
                return WORKERLET_INVALID_ARGUMENT;
            }
            if ((resource_limits.enabled_fields & kCgroupResourceLimitFields) != 0 &&
                (!config.strict_sandbox || cgroup_path_size == 0)) {
                return WORKERLET_INVALID_ARGUMENT;
            }

            const char* worker_path =
                config.worker_path ? config.worker_path : WORKERLET_WORKER_DEFAULT_PATH;
#if defined(_WIN32)
            std::wstring wide_worker_path;
            if (!workerlet::win32::utf8_to_wide(worker_path, std::strlen(worker_path),
                                                &wide_worker_path)) {
                workerlet::abi::set_error("invalid UTF-8 worker_path");
                return WORKERLET_INVALID_ARGUMENT;
            }
            std::wstring wide_ca_bundle_path;
            if (config.tls_ca_bundle_path != nullptr && config.tls_ca_bundle_path[0] != '\0') {
                if (!workerlet::win32::utf8_to_wide(config.tls_ca_bundle_path,
                                                    std::strlen(config.tls_ca_bundle_path),
                                                    &wide_ca_bundle_path) ||
                    wide_ca_bundle_path.empty()) {
                    workerlet::abi::set_error("invalid UTF-8 tls_ca_bundle_path");
                    return WORKERLET_INVALID_ARGUMENT;
                }
            }
#endif

            int sockets[2];
#if defined(_WIN32)
            // Windows worker IPC: a hardened loopback TCP socket pair replaces
            // socketpair(AF_UNIX, SOCK_STREAM). Both ends become CRT fds so the
            // shared read()/send() paths below stay identical to POSIX. Only the
            // child end is marked inheritable, and it is passed explicitly
            // through CreateProcess*W's PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
            if (!workerlet::win32::create_socket_pair(sockets, /*inherit_second=*/true)) {
                return WORKERLET_SYSTEM_ERROR;
            }
            if (!set_nonblocking_cloexec(sockets[0])) {
                close(sockets[0]);
                close(sockets[1]);
                return WORKERLET_SYSTEM_ERROR;
            }
#else
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) {
                return WORKERLET_SYSTEM_ERROR;
            }
#ifdef SO_NOSIGPIPE
            const int no_sigpipe = 1;
            if (setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) !=
                    0 ||
                setsockopt(sockets[1], SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) !=
                    0) {
                close(sockets[0]);
                close(sockets[1]);
                return WORKERLET_SYSTEM_ERROR;
            }
#endif
            if (!set_nonblocking_cloexec(sockets[0])) {
                close(sockets[0]);
                close(sockets[1]);
                return WORKERLET_SYSTEM_ERROR;
            }

            posix_spawn_file_actions_t actions;
            if (posix_spawn_file_actions_init(&actions) != 0) {
                close(sockets[0]);
                close(sockets[1]);
                return WORKERLET_SYSTEM_ERROR;
            }
            const int child_fd = 8;
            const int child_network_namespace_fd = 4;
            const int child_source_fd = 5;
            const int fd_floor =
                std::max(std::max(child_fd, child_network_namespace_fd), child_source_fd) + 1;
            int network_namespace_source_fd = -1;
            int borrowed_source_dup_fd = -1;
            if (config.sandbox_network_namespace_fd >= 0) {
                // Reserve duplicated descriptors strictly above every descriptor the
                // child will receive (8 = IPC, 4 = namespace, 5 = borrowed source):
                // fd_floor = 9 prevents F_DUPFD_CLOEXEC from colliding with child_fd = 8.
                network_namespace_source_fd =
                    fcntl(config.sandbox_network_namespace_fd, F_DUPFD_CLOEXEC, fd_floor);
                if (network_namespace_source_fd < 0) {
                    posix_spawn_file_actions_destroy(&actions);
                    close(sockets[0]);
                    close(sockets[1]);
                    return WORKERLET_SYSTEM_ERROR;
                }
            }
            if (resolved.borrowed_source_handle >= 0) {
                borrowed_source_dup_fd = fcntl(static_cast<int>(resolved.borrowed_source_handle),
                                               F_DUPFD_CLOEXEC, fd_floor);
                if (borrowed_source_dup_fd < 0) {
                    if (network_namespace_source_fd >= 0) {
                        close(network_namespace_source_fd);
                    }
                    posix_spawn_file_actions_destroy(&actions);
                    close(sockets[0]);
                    close(sockets[1]);
                    return WORKERLET_SYSTEM_ERROR;
                }
            }
            posix_spawn_file_actions_addclose(&actions, sockets[0]);
            posix_spawn_file_actions_adddup2(&actions, sockets[1], child_fd);
            if (sockets[1] != child_fd) {
                posix_spawn_file_actions_addclose(&actions, sockets[1]);
            }
            if (network_namespace_source_fd >= 0) {
                posix_spawn_file_actions_adddup2(&actions, network_namespace_source_fd,
                                                 child_network_namespace_fd);
                posix_spawn_file_actions_addclose(&actions, network_namespace_source_fd);
            }
            if (borrowed_source_dup_fd >= 0) {
                posix_spawn_file_actions_adddup2(&actions, borrowed_source_dup_fd, child_source_fd);
                posix_spawn_file_actions_addclose(&actions, borrowed_source_dup_fd);
            }
#if defined(__APPLE__)
            // POSIX_SPAWN_CLOEXEC_DEFAULT closes every descriptor not named in
            // file actions, including stdio (0/1/2). Inherit open stdio FDs
            // explicitly whenever --close-stdio is absent so worker stderr
            // diagnostics remain visible while preventing any host FD > 2 from
            // leaking into the child.
            if (!config.strict_sandbox) {
                for (int stdio_fd = STDIN_FILENO; stdio_fd <= STDERR_FILENO; ++stdio_fd) {
                    if (fcntl(stdio_fd, F_GETFD) >= 0) {
                        posix_spawn_file_actions_addinherit_np(&actions, stdio_fd);
                    }
                }
            }
#endif
#endif

#if defined(_WIN32)
            HANDLE dup_source_handle = NULL;
            HANDLE dup_tls_ca_handle = NULL;
            LPPROC_THREAD_ATTRIBUTE_LIST attr_list = NULL;
            bool attr_list_initialized = false;
            HANDLE primary_token = NULL;
            HANDLE outer_job_handle = NULL;
            struct Win32PreSpawnGuard {
                int* descriptors;
                HANDLE* dup_source;
                HANDLE* dup_tls_ca;
                LPPROC_THREAD_ATTRIBUTE_LIST* attr;
                bool* attr_inited;
                HANDLE* primary;
                HANDLE* outer_job;
                bool active;
                ~Win32PreSpawnGuard() {
                    if (!active) {
                        return;
                    }
                    if (*primary != NULL) {
                        CloseHandle(*primary);
                        *primary = NULL;
                    }
                    if (*outer_job != NULL) {
                        CloseHandle(*outer_job);
                        *outer_job = NULL;
                    }
                    if (*attr != NULL) {
                        if (*attr_inited) {
                            DeleteProcThreadAttributeList(*attr);
                            *attr_inited = false;
                        }
                        HeapFree(GetProcessHeap(), 0, *attr);
                        *attr = NULL;
                    }
                    if (*dup_source != NULL) {
                        CloseHandle(*dup_source);
                        *dup_source = NULL;
                    }
                    if (*dup_tls_ca != NULL) {
                        CloseHandle(*dup_tls_ca);
                        *dup_tls_ca = NULL;
                    }
                    if (descriptors[0] >= 0) {
                        close(descriptors[0]);
                        descriptors[0] = -1;
                    }
                    if (descriptors[1] >= 0) {
                        close(descriptors[1]);
                        descriptors[1] = -1;
                    }
                }
            } pre_spawn_guard = {sockets,
                                 &dup_source_handle,
                                 &dup_tls_ca_handle,
                                 &attr_list,
                                 &attr_list_initialized,
                                 &primary_token,
                                 &outer_job_handle,
                                 true};

            if (resolved.borrowed_source_handle > 0) {
                const HANDLE src_h = reinterpret_cast<HANDLE>(
                    static_cast<uintptr_t>(resolved.borrowed_source_handle));
                if (!DuplicateHandle(GetCurrentProcess(), src_h, GetCurrentProcess(),
                                     &dup_source_handle, FILE_MAP_READ, TRUE, 0)) {
                    return WORKERLET_SYSTEM_ERROR;
                }
            }
            if (!wide_ca_bundle_path.empty()) {
                SECURITY_ATTRIBUTES ca_sa = {};
                ca_sa.nLength = sizeof(ca_sa);
                ca_sa.bInheritHandle = TRUE;
                HANDLE ca_file = CreateFileW(wide_ca_bundle_path.c_str(), GENERIC_READ,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                             &ca_sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                if (ca_file == INVALID_HANDLE_VALUE) {
                    workerlet::abi::set_error("cannot open tls_ca_bundle_path");
                    return WORKERLET_SYSTEM_ERROR;
                }
                dup_tls_ca_handle = ca_file;
            }

            std::wstring command_line;
            workerlet::win32::append_windows_quoted_arg_w(&command_line, wide_worker_path);
            command_line += L" --ipc-fd ";
            command_line += std::to_wstring(static_cast<unsigned long long>(
                static_cast<uintptr_t>(_get_osfhandle(sockets[1]))));
            if (dup_source_handle != NULL) {
                command_line += L" --source-fd ";
                command_line += std::to_wstring(static_cast<unsigned long long>(
                    reinterpret_cast<uintptr_t>(dup_source_handle)));
                command_line += L" --source-len ";
                command_line +=
                    std::to_wstring(static_cast<unsigned long long>(resolved.borrowed_source_size));
            }
            if (dup_tls_ca_handle != NULL) {
                command_line += L" --tls-ca-fd ";
                command_line += std::to_wstring(static_cast<unsigned long long>(
                    reinterpret_cast<uintptr_t>(dup_tls_ca_handle)));
            }
            if (config.strict_sandbox) {
                command_line += L" --close-stdio";
            }
            std::vector<wchar_t> command_line_buf(command_line.begin(), command_line.end());
            command_line_buf.push_back(L'\0');

            // Winsock expands its provider path through SystemRoot. Supply that
            // one OS-derived value as a wide environment block, independently
            // of the parent's environment.
            std::vector<wchar_t> worker_environment;
            if (!workerlet::win32::build_system_root_env_block_w(&worker_environment)) {
                workerlet::abi::set_error("cannot resolve Windows system directory");
                return WORKERLET_SYSTEM_ERROR;
            }

            // EXTENDED_STARTUPINFO_PRESENT + PROC_THREAD_ATTRIBUTE_HANDLE_LIST:
            // only the listed inheritable handles cross the process boundary.
            STARTUPINFOEXW startup;
            std::memset(&startup, 0, sizeof(startup));
            startup.StartupInfo.cb = sizeof(startup);
            HANDLE inherited_handles[8];
            SIZE_T inherited_count = 0;
            const auto add_inherited_handle = [&](HANDLE h) {
                if (h == NULL || h == INVALID_HANDLE_VALUE) {
                    return;
                }
                for (SIZE_T j = 0; j < inherited_count; ++j) {
                    if (inherited_handles[j] == h) {
                        return;
                    }
                }
                if (inherited_count < 8) {
                    inherited_handles[inherited_count++] = h;
                }
            };
            add_inherited_handle(reinterpret_cast<HANDLE>(_get_osfhandle(sockets[1])));
            if (dup_source_handle != NULL) {
                add_inherited_handle(dup_source_handle);
            }
            if (dup_tls_ca_handle != NULL) {
                add_inherited_handle(dup_tls_ca_handle);
            }
            if (!config.strict_sandbox) {
                const HANDLE standard_handles[3] = {GetStdHandle(STD_INPUT_HANDLE),
                                                    GetStdHandle(STD_OUTPUT_HANDLE),
                                                    GetStdHandle(STD_ERROR_HANDLE)};
                for (size_t index = 0; index < 3; ++index) {
                    const HANDLE h = standard_handles[index];
                    if (h == NULL || h == INVALID_HANDLE_VALUE ||
                        GetFileType(h) == FILE_TYPE_UNKNOWN) {
                        continue;
                    }
                    DWORD handle_flags = 0;
                    if (!GetHandleInformation(h, &handle_flags) ||
                        (handle_flags & HANDLE_FLAG_INHERIT) == 0) {
                        continue;
                    }
                    add_inherited_handle(h);
                }
            }
            SIZE_T attribute_size = 0;
            (void)InitializeProcThreadAttributeList(NULL, 1, 0, &attribute_size);
            attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(
                HeapAlloc(GetProcessHeap(), 0, attribute_size));
            if (attr_list == NULL ||
                !InitializeProcThreadAttributeList(attr_list, 1, 0, &attribute_size)) {
                return WORKERLET_SYSTEM_ERROR;
            }
            attr_list_initialized = true;
            if (!UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                           inherited_handles, inherited_count * sizeof(HANDLE),
                                           NULL, NULL)) {
                return WORKERLET_SYSTEM_ERROR;
            }
            startup.lpAttributeList = attr_list;

            PROCESS_INFORMATION process_info;
            std::memset(&process_info, 0, sizeof(process_info));
            uint32_t win32_preinstalled_features = 0;
            BOOL created = FALSE;
            DWORD spawn_err = 0;
            const char* spawn_stage = "CreateProcessW";
#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
            if (config.strict_sandbox != 0) {
                workerlet::win32_sandbox::StrictTokenOptions token_opts;
                token_opts.keep_current_user =
                    (resolved.spawn_flags & WORKERLET_SPAWN_FLAG_WIN32_USER_FS) != 0;
                if (!token_opts.keep_current_user && config.capability_policy != NULL &&
                    config.capability_policy->rules != NULL) {
                    for (uint32_t ri = 0; ri < config.capability_policy->rule_count; ++ri) {
                        const workerlet_permission_rule& r = config.capability_policy->rules[ri];
                        if (r.action == WORKERLET_PERMISSION_ALLOW &&
                            (r.permission == WORKERLET_PERMISSION_READ ||
                             r.permission == WORKERLET_PERMISSION_WRITE) &&
                            r.resource != NULL &&
                            workerlet::win32_sandbox::path_requires_current_user_read(
                                std::string(r.resource))) {
                            token_opts.keep_current_user = true;
                            break;
                        }
                    }
                }
                std::string win_err;
                if (!workerlet::win32_sandbox::create_strict_primary_token(
                        token_opts, &primary_token, &win_err) ||
                    !workerlet::win32_sandbox::create_strict_job_object(
                        config.process_memory_limit,
                        /*kill_on_job_close=*/true, &outer_job_handle, &win_err)) {
                    workerlet::abi::set_error(win_err.c_str());
                    return WORKERLET_SYSTEM_ERROR;
                }
                spawn_stage = "CreateProcessAsUserW";
                created = CreateProcessAsUserW(
                    primary_token, wide_worker_path.c_str(), &command_line_buf[0], NULL, NULL, TRUE,
                    EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS |
                        CREATE_SUSPENDED,
                    &worker_environment[0], NULL, &startup.StartupInfo, &process_info);
                if (!created) {
                    spawn_err = GetLastError();
                }
                CloseHandle(primary_token);
                primary_token = NULL;
                if (created) {
                    if (!AssignProcessToJobObject(outer_job_handle, process_info.hProcess)) {
                        spawn_err = GetLastError();
                        spawn_stage = "AssignProcessToJobObject";
                        TerminateProcess(process_info.hProcess, 1);
                        WaitForSingleObject(process_info.hProcess, 5000);
                        CloseHandle(process_info.hThread);
                        CloseHandle(process_info.hProcess);
                        CloseHandle(outer_job_handle);
                        outer_job_handle = NULL;
                        created = FALSE;
                    } else if (ResumeThread(process_info.hThread) == static_cast<DWORD>(-1)) {
                        spawn_err = GetLastError();
                        spawn_stage = "ResumeThread";
                        TerminateProcess(process_info.hProcess, 1);
                        WaitForSingleObject(process_info.hProcess, 5000);
                        CloseHandle(process_info.hThread);
                        CloseHandle(process_info.hProcess);
                        CloseHandle(outer_job_handle);
                        outer_job_handle = NULL;
                        created = FALSE;
                    } else {
                        win32_preinstalled_features = WORKERLET_SANDBOX_FEATURE_JOB_OBJECT |
                                                      WORKERLET_SANDBOX_FEATURE_RESTRICTED_TOKEN;
                    }
                } else {
                    CloseHandle(outer_job_handle);
                    outer_job_handle = NULL;
                }
            } else {
                created = CreateProcessW(
                    wide_worker_path.c_str(), &command_line_buf[0], NULL, NULL, TRUE,
                    EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                    &worker_environment[0], NULL, &startup.StartupInfo, &process_info);
                if (!created) {
                    spawn_err = GetLastError();
                }
            }
#else
            created =
                CreateProcessW(wide_worker_path.c_str(), &command_line_buf[0], NULL, NULL, TRUE,
                               EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                               &worker_environment[0], NULL, &startup.StartupInfo, &process_info);
            if (!created) {
                spawn_err = GetLastError();
            }
#endif
            if (!created) {
                char err_msg[128];
                std::snprintf(err_msg, sizeof(err_msg), "%s failed (win32=%lu)", spawn_stage,
                              static_cast<unsigned long>(spawn_err));
                std::string detail(err_msg);
                if (config.strict_sandbox != 0 && spawn_err == ERROR_ACCESS_DENIED &&
                    std::strcmp(spawn_stage, "CreateProcessAsUserW") == 0 &&
                    worker_binary_lacks_users_rx(wide_worker_path)) {
                    detail += ": strict sandbox requires BUILTIN\\Users (S-1-5-32-545) "
                              "Read & Execute (RX) permission on workerlet-core.exe and its "
                              "parent directory (directories under %USERPROFILE% omit "
                              "BUILTIN\\Users by default; move the installation or grant RX "
                              "with icacls)";
                }
                workerlet::abi::set_error(detail.c_str());
                return WORKERLET_CHILD_ERROR;
            }
            // Spawn succeeded: release temporary startup handles while retaining
            // sockets[0], process_info.hProcess, and outer_job_handle.
            pre_spawn_guard.active = false;
            DeleteProcThreadAttributeList(attr_list);
            HeapFree(GetProcessHeap(), 0, attr_list);
            attr_list = NULL;
            if (dup_source_handle != NULL) {
                CloseHandle(dup_source_handle);
                dup_source_handle = NULL;
            }
            if (dup_tls_ca_handle != NULL) {
                CloseHandle(dup_tls_ca_handle);
                dup_tls_ca_handle = NULL;
            }
            close(sockets[1]);
            CloseHandle(process_info.hThread);
            // Named "pid" like the POSIX branch so the shared post-spawn paths
            // (cgroup rejection, worker construction, reap-on-failure) compile
            // against one identifier: a HANDLE here, pid_t elsewhere.
            HANDLE pid = process_info.hProcess;
#else
            char fd_argument[32];
            std::snprintf(fd_argument, sizeof(fd_argument), "%d", child_fd);
            char network_namespace_fd_argument[32];
            std::snprintf(network_namespace_fd_argument, sizeof(network_namespace_fd_argument),
                          "%d", child_network_namespace_fd);
            char source_fd_argument[32];
            std::snprintf(source_fd_argument, sizeof(source_fd_argument), "%d", child_source_fd);
            char source_len_argument[32];
            std::snprintf(source_len_argument, sizeof(source_len_argument), "%llu",
                          static_cast<unsigned long long>(resolved.borrowed_source_size));
            char* arguments[12];
            size_t argument_count = 0;
            arguments[argument_count++] = const_cast<char*>(worker_path);
            arguments[argument_count++] = const_cast<char*>("--ipc-fd");
            arguments[argument_count++] = fd_argument;
            if (network_namespace_source_fd >= 0) {
                arguments[argument_count++] = const_cast<char*>("--network-namespace-fd");
                arguments[argument_count++] = network_namespace_fd_argument;
            }
            if (borrowed_source_dup_fd >= 0) {
                arguments[argument_count++] = const_cast<char*>("--source-fd");
                arguments[argument_count++] = source_fd_argument;
                arguments[argument_count++] = const_cast<char*>("--source-len");
                arguments[argument_count++] = source_len_argument;
            }
            if (config.strict_sandbox) {
                arguments[argument_count++] = const_cast<char*>("--close-stdio");
            }
            arguments[argument_count] = NULL;

            // Never forward host variables, including WORKERLET_* diagnostic controls.
            // A non-null empty vector also avoids platform-dependent NULL semantics.
            char* worker_environment[] = {NULL};

            pid_t pid = -1;
#if defined(__APPLE__)
            posix_spawnattr_t spawn_attr;
            posix_spawnattr_t* spawn_attr_ptr = NULL;
            if (posix_spawnattr_init(&spawn_attr) == 0) {
                (void)posix_spawnattr_setflags(&spawn_attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
                spawn_attr_ptr = &spawn_attr;
            }
            const int spawn_result = posix_spawn(&pid, worker_path, &actions, spawn_attr_ptr,
                                                 arguments, worker_environment);
            if (spawn_attr_ptr != NULL) {
                posix_spawnattr_destroy(spawn_attr_ptr);
            }
#else
            const int spawn_result =
                posix_spawn(&pid, worker_path, &actions, NULL, arguments, worker_environment);
#endif
            posix_spawn_file_actions_destroy(&actions);
            if (network_namespace_source_fd >= 0) {
                close(network_namespace_source_fd);
            }
            if (borrowed_source_dup_fd >= 0) {
                close(borrowed_source_dup_fd);
            }
            close(sockets[1]);
            if (spawn_result != 0) {
                close(sockets[0]);
                return WORKERLET_CHILD_ERROR;
            }
#endif

            uint32_t preinstalled_sandbox_features = 0;
#if defined(_WIN32)
            preinstalled_sandbox_features = win32_preinstalled_features;
#endif
            if (cgroup_path_size != 0) {
#if defined(__linux__)
                bool cgroup_attached = false;
                try {
                    cgroup_attached = configure_and_attach_cgroup_v2(
                        pid, config.sandbox_cgroup_path, resource_limits);
                } catch (...) {
                    // WP-06: an allocating failure inside cgroup attach must not
                    // leak the freshly forked child.
                    close(sockets[0]);
                    kill_and_reap(pid);
                    throw;
                }
                if (!cgroup_attached) {
                    close(sockets[0]);
                    kill_and_reap(pid);
                    return WORKERLET_SYSTEM_ERROR;
                }
                preinstalled_sandbox_features |= WORKERLET_SANDBOX_FEATURE_CGROUP_V2;
#else
                close(sockets[0]);
                kill_and_reap(pid);
#if defined(_WIN32)
                if (outer_job_handle != NULL) {
                    CloseHandle(outer_job_handle);
                    outer_job_handle = NULL;
                }
#endif
                return WORKERLET_INVALID_ARGUMENT;
#endif
            }

            // WP-06, spec §10.4: a failing spawn must never leave a half-built
            // worker behind. The output is cleared before the body runs so every
            // failure path — including one that throws into the ABI guard — has a
            // well-defined out_worker value.
            *out_worker = NULL;

            // WP-06, spec §10.4: std::nothrow only protects the operator new
            // call itself. The workerlet_worker members (vector/map/set/deque/Parser)
            // allocate in the constructor, and a bad_alloc from those propagates
            // past the nothrow guard — the child would leak alive if this were not
            // caught and reaped. The new expression itself runs the matching
            // operator delete when the constructor throws, so only the child and
            // the IPC descriptor need cleanup here.
            workerlet_worker* worker = NULL;
            try {
                worker = new (std::nothrow) workerlet_worker();
            } catch (const std::bad_alloc&) {
                close(sockets[0]);
                kill_and_reap(pid);
#if defined(_WIN32)
                if (outer_job_handle != NULL) {
                    CloseHandle(outer_job_handle);
                }
#endif
                // Uniform OOM contract: same code and detail the ABI guard would
                // have produced.
                workerlet::abi::set_error("workerlet_worker_spawn_ex: out of memory");
                return WORKERLET_OUT_OF_MEMORY;
            } catch (...) {
                close(sockets[0]);
                kill_and_reap(pid);
#if defined(_WIN32)
                if (outer_job_handle != NULL) {
                    CloseHandle(outer_job_handle);
                }
#endif
                throw;
            }
            if (!worker) {
                close(sockets[0]);
                kill_and_reap(pid);
#if defined(_WIN32)
                if (outer_job_handle != NULL) {
                    CloseHandle(outer_job_handle);
                }
#endif
                // WP-06: a nothrow allocation failure is an OOM; report it with
                // the same code and detail the ABI guard would have produced, so
                // callers see a uniform WORKERLET_OUT_OF_MEMORY contract.
                workerlet::abi::set_error("workerlet_worker_spawn_ex: out of memory");
                return WORKERLET_OUT_OF_MEMORY;
            }
#if defined(_WIN32)
            worker->job_handle = outer_job_handle;
            outer_job_handle = NULL;
#endif
            worker->fd = sockets[0];
            // Protocol selection was resolved and validated from the options
            // descriptor BEFORE any OS side effect (spawn_ex); pin the stream
            // here once the worker object exists.
            worker->protocol_capabilities = resolved.capabilities;
            worker->memory_budget = memory_budget;
            if (memory_budget != UINT64_MAX) {
                worker->protocol_capabilities |= workerlet::protocol::kCapWorkerMemory;
            }
            worker->inspector_enabled =
                (resolved.capabilities & workerlet::protocol::kCapInspector) != 0;
            worker->module_worker_enabled = resolved.module_worker;
            try {
                worker->protocol_limits = resolved.limits;
                worker->module_worker_ext = std::move(resolved_mw_ext);
                worker->sandbox_netns_identity =
                    workerlet::network_namespace_identity(config.sandbox_network_namespace_fd);
                if ((worker->protocol_capabilities & workerlet::protocol::kCapDuplexChannel) != 0) {
                    // One registry instance validates both directions of the
                    // channel stream (options already passed the closure and
                    // limits validation).
                    workerlet::ChannelRegistry::Options options;
                    options.max_channels = resolved.limits.max_channels;
                    options.max_message_bytes = resolved.limits.max_message_bytes;
                    options.reassembly_budget_bytes = resolved.limits.reassembly_budget_bytes;
                    options.send_budget_bytes = resolved.limits.send_budget_bytes;
                    options.per_channel_queue_bytes = resolved.limits.per_channel_queue_bytes;
                    options.dial_timeout_ms = resolved.limits.dial_timeout_ms;
                    options.close_timeout_ms = resolved.limits.close_timeout_ms;
                    options.allow_tail_task_owner = resolved.module_worker;
                    worker->channel_registry = workerlet::ChannelRegistry(options);
                    worker->channel_registry_live = true;
                }
            } catch (...) {
                close(sockets[0]);
                kill_and_reap(pid);
                delete worker;
                throw;
            }
#if defined(_WIN32)
            worker->process = pid;
#else
            worker->pid = pid;
#endif
            worker->closed = false;
            worker->bundle_loaded = false;
            worker->strict_sandbox = config.strict_sandbox != 0;
            worker->sandbox_required_features = config.sandbox_required_features;
            worker->process_memory_limit = config.process_memory_limit;
            worker->has_cgroup_path = cgroup_path_size != 0;
            worker->request_timeout_ms = config.request_timeout_ms;
            worker->max_inflight_requests = config.max_inflight_requests;
            worker->max_header_bytes = config.max_header_bytes;
            worker->max_queued_bytes = config.max_queued_bytes;
            worker->write_offset = 0;

            // WP-06, spec §10.2/§10.4: allocations between fork and the first
            // wire frame (cgroup attach, hello encode/queue) may throw; the child
            // must be reaped before the exception reaches the ABI guard, or it
            // leaks as a zombie.
            workerlet_result hello_result = WORKERLET_INTERNAL_ERROR;
            try {
                // Copy the validated spawn-time authority, including capability
                // policy precedence. No caller-owned descriptor survives spawn.
                worker->user_egress_snapshot = validated_capability_policy.enabled()
                                                   ? validated_capability_policy.net_policy()
                                                   : validated_egress_policy;
                hello_result = send_hello(worker, config, validated_capability_policy,
                                          file_descriptor_limit, preinstalled_sandbox_features);
            } catch (...) {
                close(sockets[0]);
                kill_and_reap(pid);
                delete worker;
                throw;
            }
            if (hello_result != WORKERLET_OK) {
                workerlet_worker_destroy(worker);
                return hello_result;
            }
            *out_worker = worker;
            return WORKERLET_OK;
        },
        "workerlet_worker_spawn_ex: out of memory", "workerlet_worker_spawn_ex: internal error");
}

} // namespace detail

workerlet_result spawn_with_memory_budget(const workerlet_worker_config* config,
                                          const workerlet_protocol_options* options,
                                          uint64_t memory_bytes, workerlet_worker** out_worker) {
    if (out_worker) {
        *out_worker = nullptr;
    }
    // Every option field is validated BEFORE any process, socketpair,
    // cgroup, or handle is created: a rejected spawn leaves nothing
    // behind (design §2.2, plan T01/T02).
    detail::ResolvedProtocol resolved;
    const workerlet_result validation = workerlet::abi::guard_result(
        [&]() -> workerlet_result { return detail::resolve_protocol_options(options, &resolved); },
        "workerlet_worker_spawn_ex: out of memory", "workerlet_worker_spawn_ex: internal error");
    if (validation != WORKERLET_OK) {
        return validation;
    }
    resolved.memory_budget = memory_bytes;
    return detail::spawn_worker_internal(config, resolved, out_worker);
}

} // namespace workerlet

extern "C" {

workerlet_result workerlet_worker_spawn_ex(const workerlet_worker_config* config,
                                           const workerlet_protocol_options* options,
                                           workerlet_worker** out_worker) {
    return workerlet::spawn_with_memory_budget(config, options, UINT64_MAX, out_worker);
}

} // extern "C"
