#include "worker/worker_runtime_internal.h"
#include "common/node_builtin_modules.h"

#if defined(_WIN32)
#define WORKERLET_FS_ISREG(mode) (((mode) & _S_IFREG) != 0)
#define WORKERLET_FS_ISDIR(mode) (((mode) & _S_IFDIR) != 0)
#else
#define WORKERLET_FS_ISREG(mode) (S_ISREG(mode))
#define WORKERLET_FS_ISDIR(mode) (S_ISDIR(mode))
#endif

namespace workerlet {
namespace worker {

namespace {

const size_t kStorageNamespaceQuota = 64u * 1024u;
const size_t kStorageEntryLimit = 256u;
const size_t kStorageKeyLimit = 256u;
const size_t kStorageValueLimit = 16u * 1024u;
// Consumed by the workerlet:fs permission module on Linux, macOS and Windows.
const size_t kFsFileLimit = 1024u * 1024u;
const size_t kFsDirectoryEntryLimit = 1024u;

#if defined(_WIN32)
struct Win32StatInfo {
    bool is_directory = false;
    uint64_t size = 0;
};

std::string windows_fs_utf8(const std::wstring& wide) {
    std::string utf8;
    if (!workerlet::win32::wide_to_utf8(wide, &utf8)) {
        return {};
    }
    return utf8;
}

bool win32_normalized_final_path(HANDLE handle, std::string* out_path) {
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
    // Reject UNC final paths and strip \\?\ DOS device prefix.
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

// Walks a canonical Windows fs path without following any reparse point,
// opens the leaf with the requested access/flags, and re-verifies the opened
// handle's normalized final path (GetFinalPathNameByHandleW) against
// CapabilityPolicy to defeat NTFS 8.3 short-name DENY bypasses.
bool open_win32_handle_no_reparse(const std::string& canonical_path, DWORD leaf_access,
                                  DWORD leaf_flags, const workerlet::CapabilityPolicy& policy,
                                  HANDLE* out_handle) {
    if (!out_handle) {
        errno = EINVAL;
        return false;
    }
    *out_handle = INVALID_HANDLE_VALUE;
    std::string normalized;
    if (!normalize_windows_fs_path(canonical_path, &normalized) ||
        !workerlet::is_valid_policy_fs_path(normalized)) {
        errno = EINVAL;
        return false;
    }
    std::wstring wide;
    if (!workerlet::win32::utf8_to_wide(normalized, &wide) || wide.size() < 3) {
        errno = EINVAL;
        return false;
    }
    for (wchar_t& character : wide) {
        if (character == L'/') {
            character = L'\\';
        }
    }
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const auto reject_reparse = [](HANDLE handle) -> bool {
        FILE_ATTRIBUTE_TAG_INFO attributes = {};
        if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &attributes,
                                          sizeof(attributes))) {
            return true;
        }
        return (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    };
    const bool is_root_only = (wide.size() == 3);
    const DWORD root_access = is_root_only ? leaf_access : FILE_READ_ATTRIBUTES;
    const DWORD root_flags =
        (is_root_only ? (leaf_flags | FILE_FLAG_BACKUP_SEMANTICS) : FILE_FLAG_BACKUP_SEMANTICS) |
        FILE_FLAG_OPEN_REPARSE_POINT;
    std::wstring current = wide.substr(0, 3);
    HANDLE dir_handle = CreateFileW(current.c_str(), root_access, share, nullptr, OPEN_EXISTING,
                                    root_flags, nullptr);
    if (dir_handle == INVALID_HANDLE_VALUE) {
        const DWORD saved = GetLastError();
        errno = saved == ERROR_PATH_NOT_FOUND || saved == ERROR_FILE_NOT_FOUND ? ENOENT : EACCES;
        return false;
    }
    if (reject_reparse(dir_handle)) {
        CloseHandle(dir_handle);
        errno = ELOOP;
        return false;
    }
    HANDLE leaf_handle = dir_handle;
    std::size_t begin = 3;
    while (begin < wide.size()) {
        const std::size_t end = wide.find(L'\\', begin);
        const bool last = end == std::wstring::npos;
        const std::wstring component = wide.substr(begin, last ? std::wstring::npos : end - begin);
        if (component.empty()) {
            break;
        }
        if (!current.empty() && current.back() != L'\\') {
            current.push_back(L'\\');
        }
        current += component;
        const DWORD access = last ? leaf_access : FILE_READ_ATTRIBUTES;
        const DWORD flags =
            (last ? leaf_flags : FILE_FLAG_BACKUP_SEMANTICS) | FILE_FLAG_OPEN_REPARSE_POINT;
        const HANDLE next =
            CreateFileW(current.c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr);
        if (next == INVALID_HANDLE_VALUE) {
            const DWORD saved = GetLastError();
            CloseHandle(dir_handle);
            errno =
                saved == ERROR_PATH_NOT_FOUND || saved == ERROR_FILE_NOT_FOUND ? ENOENT : EACCES;
            return false;
        }
        if (reject_reparse(next)) {
            CloseHandle(next);
            CloseHandle(dir_handle);
            errno = ELOOP;
            return false;
        }
        CloseHandle(dir_handle);
        if (!last) {
            dir_handle = next;
            begin = end + 1;
            continue;
        }
        leaf_handle = next;
        break;
    }
    std::string final_path;
    if (!win32_normalized_final_path(leaf_handle, &final_path) ||
        policy.evaluate_final_path(WORKERLET_PERMISSION_READ, final_path).state !=
            WORKERLET_PERMISSION_STATE_GRANTED) {
        CloseHandle(leaf_handle);
        errno = EACCES;
        return false;
    }
    *out_handle = leaf_handle;
    return true;
}

// Opens a canonical Windows fs path without following any reparse point.
// directory=true opens a directory handle, otherwise a read-only file
// handle. On success the returned CRT fd owns the handle.
int open_win32_path_no_reparse(const std::string& canonical_path, bool directory,
                               const workerlet::CapabilityPolicy& policy) {
    HANDLE handle = INVALID_HANDLE_VALUE;
    if (!open_win32_handle_no_reparse(
            canonical_path, directory ? FILE_LIST_DIRECTORY : GENERIC_READ,
            directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, policy, &handle)) {
        return -1;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        errno = EMFILE;
        return -1;
    }
    return fd;
}

bool stat_win32_path_no_reparse(const std::string& canonical_path,
                                const workerlet::CapabilityPolicy& policy,
                                Win32StatInfo* out_stat) {
    if (!out_stat) {
        errno = EINVAL;
        return false;
    }
    HANDLE handle = INVALID_HANDLE_VALUE;
    if (!open_win32_handle_no_reparse(canonical_path, FILE_READ_ATTRIBUTES,
                                      FILE_FLAG_BACKUP_SEMANTICS, policy, &handle)) {
        return false;
    }
    const DWORD file_type = GetFileType(handle);
    if (file_type != FILE_TYPE_DISK) {
        CloseHandle(handle);
        errno = EINVAL;
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info = {};
    if (!GetFileInformationByHandle(handle, &info)) {
        CloseHandle(handle);
        errno = EIO;
        return false;
    }
    CloseHandle(handle);
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        errno = ELOOP;
        return false;
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) != 0) {
        errno = EINVAL;
        return false;
    }
    out_stat->is_directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out_stat->size = out_stat->is_directory ? 0u
                                            : ((static_cast<uint64_t>(info.nFileSizeHigh) << 32) |
                                               static_cast<uint64_t>(info.nFileSizeLow));
    return true;
}

bool list_windows_directory(const std::string& canonical_path,
                            const workerlet::CapabilityPolicy& policy,
                            std::vector<std::string>* entries) {
    const int fd = open_win32_path_no_reparse(canonical_path, true, policy);
    if (fd < 0) {
        return false;
    }
    const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    const DWORD needed =
        GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0) {
        _close(fd);
        errno = EIO;
        return false;
    }
    std::wstring directory(needed, L'\0');
    const DWORD written = GetFinalPathNameByHandleW(handle, &directory[0], needed,
                                                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (written == 0 || written >= needed) {
        _close(fd);
        errno = EIO;
        return false;
    }
    directory.resize(written);
    _close(fd);
    if (!directory.empty() && directory.back() != L'\\') {
        directory.push_back(L'\\');
    }
    directory.push_back(L'*');
    WIN32_FIND_DATAW find_data = {};
    const HANDLE find = FindFirstFileW(directory.c_str(), &find_data);
    if (find == INVALID_HANDLE_VALUE) {
        errno = GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : EIO;
        return false;
    }
    do {
        if (std::wcscmp(find_data.cFileName, L".") == 0 ||
            std::wcscmp(find_data.cFileName, L"..") == 0) {
            continue;
        }
        std::string name = windows_fs_utf8(find_data.cFileName);
        if (name.empty()) {
            FindClose(find);
            errno = EINVAL;
            return false;
        }
        entries->push_back(std::move(name));
    } while (FindNextFileW(find, &find_data) != 0);
    const DWORD saved = GetLastError();
    FindClose(find);
    if (saved != ERROR_NO_MORE_FILES) {
        errno = EIO;
        return false;
    }
    return true;
}
#endif

bool is_utility_module(const char* name) {
    static const char* const modules[] = {"workerlet:assert",  "workerlet:getopts",
                                          "workerlet:hashing", "workerlet:ipaddr",
                                          "workerlet:utils",   "workerlet:uuid"};
    if (!name) {
        return false;
    }
    for (size_t index = 0; index < sizeof(modules) / sizeof(modules[0]); ++index) {
        if (std::strcmp(name, modules[index]) == 0) {
            return true;
        }
    }
    return false;
}

const char* utility_implementation_module(const char* name) {
    struct Mapping {
        const char* public_name;
        const char* implementation_name;
    };
    static const Mapping mappings[] = {
        {"workerlet:assert", "tjs:assert"},   {"workerlet:getopts", "tjs:getopts"},
        {"workerlet:hashing", "tjs:hashing"}, {"workerlet:ipaddr", "tjs:ipaddr"},
        {"workerlet:utils", "tjs:utils"},     {"workerlet:uuid", "tjs:uuid"}};
    for (size_t index = 0; index < sizeof(mappings) / sizeof(mappings[0]); ++index) {
        if (name && std::strcmp(name, mappings[index].public_name) == 0) {
            return mappings[index].implementation_name;
        }
    }
    return NULL;
}

} // namespace

JSValue WorkerRuntime::js_permission_query(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
    if (!g_worker || argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "permission query requires a descriptor");
    }
    JSValue name_value = JS_GetPropertyStr(ctx, argv[0], "name");
    if (JS_IsException(name_value)) {
        return JS_EXCEPTION;
    }
    if (!JS_IsString(name_value)) {
        JS_FreeValue(ctx, name_value);
        return JS_ThrowTypeError(ctx, "permission name must be a string");
    }
    const std::string name = to_string(ctx, name_value);
    JS_FreeValue(ctx, name_value);

    // §6.3: permission queries are worker-scope legal (module load)
    // but must be rejected from terminal requests.
    if (!g_worker->require_active_request(ctx, 0, false, true) && JS_HasException(ctx)) {
        return JS_EXCEPTION;
    }

    workerlet_permission_name permission = WORKERLET_PERMISSION_NONE;
    if (!permission_from_name(name, &permission)) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_QUERY, WORKERLET_AUDIT_UNAVAILABLE,
                             g_worker->active_request_id(), 0, "workerlet:permissions", name,
                             "unknown", std::string());
        return JS_ThrowRangeError(ctx, "unknown permission: %s", name.c_str());
    }

    std::string resource;
    uint16_t port = 0;
    const char* property = NULL;
    if (permission == WORKERLET_PERMISSION_NET) {
        JSValue host = JS_GetPropertyStr(ctx, argv[0], "host");
        JSValue port_value = JS_GetPropertyStr(ctx, argv[0], "port");
        if (JS_IsException(host) || JS_IsException(port_value)) {
            JS_FreeValue(ctx, host);
            JS_FreeValue(ctx, port_value);
            return JS_EXCEPTION;
        }
        const bool has_host = !JS_IsUndefined(host);
        const bool has_port = !JS_IsUndefined(port_value);
        if (has_host != has_port || (has_host && !JS_IsString(host))) {
            JS_FreeValue(ctx, host);
            JS_FreeValue(ctx, port_value);
            return JS_ThrowTypeError(ctx, "net query requires both host and port");
        }
        if (has_host) {
            resource = to_string(ctx, host);
            uint32_t port_number = 0;
            if (JS_ToUint32(ctx, &port_number, port_value) || port_number == 0 ||
                port_number > 65535) {
                JS_FreeValue(ctx, host);
                JS_FreeValue(ctx, port_value);
                return JS_ThrowRangeError(ctx, "invalid net query port");
            }
            port = static_cast<uint16_t>(port_number);
        }
        JS_FreeValue(ctx, host);
        JS_FreeValue(ctx, port_value);
    } else {
        switch (permission) {
        case WORKERLET_PERMISSION_READ:
        case WORKERLET_PERMISSION_WRITE:
        case WORKERLET_PERMISSION_FFI:
            property = "path";
            break;
        case WORKERLET_PERMISSION_ENV:
            property = "variable";
            break;
        case WORKERLET_PERMISSION_SYS:
            property = "kind";
            break;
        case WORKERLET_PERMISSION_STDIO:
            property = "stream";
            break;
        case WORKERLET_PERMISSION_STORAGE:
            property = "namespace";
            break;
        case WORKERLET_PERMISSION_ENGINE:
            property = "operation";
            break;
        case WORKERLET_PERMISSION_RAW_SOCKET:
        case WORKERLET_PERMISSION_NONE:
        case WORKERLET_PERMISSION_NET:
            break;
        }
        if (property) {
            JSValue value = JS_GetPropertyStr(ctx, argv[0], property);
            if (JS_IsException(value)) {
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(value)) {
                if (!JS_IsString(value)) {
                    JS_FreeValue(ctx, value);
                    return JS_ThrowTypeError(ctx, "permission resource must be a string");
                }
                resource = to_string(ctx, value);
            }
            JS_FreeValue(ctx, value);
        }
    }

    const workerlet::PermissionDecision decision =
        g_worker->effective_query(permission, resource, port);
    const std::string audit_resource = permission == WORKERLET_PERMISSION_NET && !resource.empty()
                                           ? resource + ":" + std::to_string(port)
                                           : resource;
    g_worker->emit_audit(WORKERLET_AUDIT_STAGE_QUERY, audit_decision(decision.state),
                         g_worker->active_request_id(), decision.rule_id, "workerlet:permissions",
                         workerlet::permission_name(permission),
                         workerlet::permission_resource_kind(permission), audit_resource);
    return JS_NewString(ctx, workerlet::permission_state_name(decision.state));
}

int WorkerRuntime::permissions_module_init(JSContext* ctx, JSModuleDef* module) {
    JSValue permissions = JS_NewObject(ctx);
    if (JS_IsException(permissions)) {
        return -1;
    }
    const int defined = JS_DefinePropertyValueStr(
        ctx, permissions, "query", JS_NewCFunction(ctx, js_permission_query, "query", 1),
        JS_PROP_ENUMERABLE);
    if (defined <= 0 || JS_FreezeObject(ctx, permissions) < 0) {
        JS_FreeValue(ctx, permissions);
        return -1;
    }
    return JS_SetModuleExport(ctx, module, "permissions", permissions);
}

JSValue WorkerRuntime::js_env_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!g_worker || argc < 1 || !JS_IsString(argv[0])) {
        return JS_ThrowTypeError(ctx, "environment variable name must be a string");
    }
    const std::string name = to_string(ctx, argv[0]);
    const workerlet::PermissionDecision decision =
        g_worker->config_.capability_policy.evaluate(WORKERLET_PERMISSION_ENV, name);
    if (decision.resource != name || name.find('*') != std::string::npos) {
        return JS_ThrowRangeError(ctx, "invalid environment variable name");
    }
    if (decision.state != WORKERLET_PERMISSION_STATE_GRANTED) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:env",
                             "env", "variable", decision.resource);
        return JS_ThrowReferenceError(ctx, "environment access denied: %s", name.c_str());
    }
    std::string value;
    const bool present = g_worker->config_.capability_policy.env_value(name, &value);
    g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_ALLOW,
                         g_worker->active_request_id(), decision.rule_id, "workerlet:env", "env",
                         "variable", decision.resource);
    if (!present) {
        return JS_UNDEFINED;
    }
    return JS_NewStringLen(ctx, value.data(), value.size());
}

int WorkerRuntime::env_module_init(JSContext* ctx, JSModuleDef* module) {
    JSValue environment = JS_NewObject(ctx);
    if (JS_IsException(environment)) {
        return -1;
    }
    const int defined = JS_DefinePropertyValueStr(
        ctx, environment, "get", JS_NewCFunction(ctx, js_env_get, "get", 1), JS_PROP_ENUMERABLE);
    if (defined <= 0 || JS_FreezeObject(ctx, environment) < 0) {
        JS_FreeValue(ctx, environment);
        return -1;
    }
    return JS_SetModuleExport(ctx, module, "env", environment);
}

JSValue WorkerRuntime::js_system_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!g_worker || argc < 1 || !JS_IsString(argv[0])) {
        return JS_ThrowTypeError(ctx, "system information kind must be a string");
    }
    const std::string kind = to_string(ctx, argv[0]);
    const bool supported = kind == "runtimeVersion" || kind == "featureFlags";
    if (!supported) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_UNAVAILABLE,
                             g_worker->active_request_id(), 0, "workerlet:system", "sys", "kind",
                             kind);
        return JS_ThrowRangeError(ctx, "system information is unavailable: %s", kind.c_str());
    }
    const workerlet::PermissionDecision decision =
        g_worker->config_.capability_policy.query(WORKERLET_PERMISSION_SYS, kind, 0);
    if (decision.state != WORKERLET_PERMISSION_STATE_GRANTED) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION,
                             decision.state == WORKERLET_PERMISSION_STATE_UNAVAILABLE
                                 ? WORKERLET_AUDIT_UNAVAILABLE
                                 : WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:system",
                             "sys", "kind", kind);
        return JS_ThrowReferenceError(ctx, "system information access denied: %s", kind.c_str());
    }
    g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_ALLOW,
                         g_worker->active_request_id(), decision.rule_id, "workerlet:system", "sys",
                         "kind", kind);
    if (kind == "runtimeVersion") {
        return JS_NewString(ctx, WORKERLET_RUNTIME_VERSION);
    }

    JSValue flags = JS_NewObject(ctx);
    if (JS_IsException(flags)) {
        return JS_EXCEPTION;
    }
    const int profile = JS_DefinePropertyValueStr(ctx, flags, "profile",
                                                  JS_NewString(ctx, "WORKERLET-MIN-2025-subset-v1"),
                                                  JS_PROP_ENUMERABLE);
    const int bytecode = JS_DefinePropertyValueStr(ctx, flags, "trustedBytecode",
                                                   JS_NewBool(ctx, true), JS_PROP_ENUMERABLE);
    const int wasm =
        JS_DefinePropertyValueStr(ctx, flags, "wasm", JS_NewBool(ctx, true), JS_PROP_ENUMERABLE);
    const int policy = JS_DefinePropertyValueStr(
        ctx, flags, "capabilityPolicyVersion",
        JS_NewUint32(ctx, WORKERLET_CAPABILITY_POLICY_VERSION), JS_PROP_ENUMERABLE);
    if (profile <= 0 || bytecode <= 0 || wasm <= 0 || policy <= 0 ||
        JS_FreezeObject(ctx, flags) < 0) {
        JS_FreeValue(ctx, flags);
        return JS_EXCEPTION;
    }
    return flags;
}

int WorkerRuntime::system_module_init(JSContext* ctx, JSModuleDef* module) {
    JSValue system = JS_NewObject(ctx);
    if (JS_IsException(system)) {
        return -1;
    }
    const int defined = JS_DefinePropertyValueStr(
        ctx, system, "get", JS_NewCFunction(ctx, js_system_get, "get", 1), JS_PROP_ENUMERABLE);
    if (defined <= 0 || JS_FreezeObject(ctx, system) < 0) {
        JS_FreeValue(ctx, system);
        return -1;
    }
    return JS_SetModuleExport(ctx, module, "system", system);
}

bool WorkerRuntime::storage_arguments(JSContext* ctx, int argc, JSValueConst* argv, int required,
                                      std::string* storage_namespace, std::string* key,
                                      std::string* value) {
    if (g_worker && !g_worker->user_io_allowed()) {
        JS_ThrowInternalError(ctx, "request no longer allows I/O");
        return false;
    }
    if (!g_worker || argc < required || !JS_IsString(argv[0]) ||
        (required >= 2 && !JS_IsString(argv[1])) || (required >= 3 && !JS_IsString(argv[2]))) {
        JS_ThrowTypeError(ctx, "storage namespace, key, and value must be strings");
        return false;
    }
    if (!to_bytes(ctx, argv[0], storage_namespace)) {
        return false;
    }
    const workerlet::PermissionDecision decision = g_worker->config_.capability_policy.query(
        WORKERLET_PERMISSION_STORAGE, *storage_namespace, 0);
    if (decision.resource != *storage_namespace) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), 0, "workerlet:storage", "storage",
                             "namespace", "<invalid>");
        JS_ThrowRangeError(ctx, "invalid storage namespace");
        return false;
    }
    if (decision.state != WORKERLET_PERMISSION_STATE_GRANTED) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:storage",
                             "storage", "namespace", decision.resource);
        JS_ThrowReferenceError(ctx, "storage access denied: %s", storage_namespace->c_str());
        return false;
    }
    if (required >= 2) {
        if (!to_bytes(ctx, argv[1], key)) {
            return false;
        }
        if (key->empty() || key->size() > kStorageKeyLimit ||
            key->find('\0') != std::string::npos) {
            g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                                 g_worker->active_request_id(), decision.rule_id,
                                 "workerlet:storage", "storage", "namespace", decision.resource);
            JS_ThrowRangeError(ctx, "invalid storage key");
            return false;
        }
    }
    if (required >= 3) {
        if (!to_bytes(ctx, argv[2], value)) {
            return false;
        }
        if (value->size() > kStorageValueLimit) {
            g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                                 g_worker->active_request_id(), decision.rule_id,
                                 "workerlet:storage", "storage", "namespace", decision.resource);
            JS_ThrowRangeError(ctx, "storage value exceeds 16384 bytes");
            return false;
        }
    }
    if (g_worker->builtin_modules_.storage_allow_audited.insert(*storage_namespace).second) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_ALLOW,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:storage",
                             "storage", "namespace", decision.resource);
    }
    return true;
}

JSValue WorkerRuntime::js_storage_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string storage_namespace;
    std::string key;
    std::string unused;
    if (!storage_arguments(ctx, argc, argv, 2, &storage_namespace, &key, &unused)) {
        return JS_EXCEPTION;
    }
    const std::map<std::string, StorageNamespace>::const_iterator space =
        g_worker->builtin_modules_.storage.find(storage_namespace);
    if (space == g_worker->builtin_modules_.storage.end()) {
        return JS_UNDEFINED;
    }
    const std::map<std::string, std::string>::const_iterator entry =
        space->second.entries.find(key);
    if (entry == space->second.entries.end()) {
        return JS_UNDEFINED;
    }
    return JS_NewStringLen(ctx, entry->second.data(), entry->second.size());
}

JSValue WorkerRuntime::js_storage_set(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string storage_namespace;
    std::string key;
    std::string value;
    if (!storage_arguments(ctx, argc, argv, 3, &storage_namespace, &key, &value)) {
        return JS_EXCEPTION;
    }
    StorageNamespace& space = g_worker->builtin_modules_.storage[storage_namespace];
    const std::map<std::string, std::string>::iterator existing = space.entries.find(key);
    const size_t old_size =
        existing == space.entries.end() ? 0 : existing->first.size() + existing->second.size();
    const size_t new_size = key.size() + value.size();
    if ((existing == space.entries.end() && space.entries.size() >= kStorageEntryLimit) ||
        new_size > kStorageNamespaceQuota ||
        space.bytes - old_size > kStorageNamespaceQuota - new_size) {
        const workerlet::PermissionDecision decision = g_worker->config_.capability_policy.query(
            WORKERLET_PERMISSION_STORAGE, storage_namespace, 0);
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:storage",
                             "storage", "namespace", storage_namespace);
        return JS_ThrowRangeError(ctx, "storage quota exceeded");
    }
    space.bytes = space.bytes - old_size + new_size;
    space.entries[key] = value;
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::js_storage_delete(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
    std::string storage_namespace;
    std::string key;
    std::string unused;
    if (!storage_arguments(ctx, argc, argv, 2, &storage_namespace, &key, &unused)) {
        return JS_EXCEPTION;
    }
    std::map<std::string, StorageNamespace>::iterator space =
        g_worker->builtin_modules_.storage.find(storage_namespace);
    if (space == g_worker->builtin_modules_.storage.end()) {
        return JS_NewBool(ctx, false);
    }
    std::map<std::string, std::string>::iterator entry = space->second.entries.find(key);
    if (entry == space->second.entries.end()) {
        return JS_NewBool(ctx, false);
    }
    space->second.bytes -= entry->first.size() + entry->second.size();
    space->second.entries.erase(entry);
    if (space->second.entries.empty()) {
        g_worker->builtin_modules_.storage.erase(space);
    }
    return JS_NewBool(ctx, true);
}

JSValue WorkerRuntime::js_storage_clear(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv) {
    std::string storage_namespace;
    std::string unused_key;
    std::string unused_value;
    if (!storage_arguments(ctx, argc, argv, 1, &storage_namespace, &unused_key, &unused_value)) {
        return JS_EXCEPTION;
    }
    g_worker->builtin_modules_.storage.erase(storage_namespace);
    return JS_UNDEFINED;
}

JSValue WorkerRuntime::js_storage_keys(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string storage_namespace;
    std::string unused_key;
    std::string unused_value;
    if (!storage_arguments(ctx, argc, argv, 1, &storage_namespace, &unused_key, &unused_value)) {
        return JS_EXCEPTION;
    }
    JSValue keys = JS_NewArray(ctx);
    if (JS_IsException(keys)) {
        return keys;
    }
    uint32_t index = 0;
    const std::map<std::string, StorageNamespace>::const_iterator space =
        g_worker->builtin_modules_.storage.find(storage_namespace);
    if (space != g_worker->builtin_modules_.storage.end()) {
        for (std::map<std::string, std::string>::const_iterator entry =
                 space->second.entries.begin();
             entry != space->second.entries.end(); ++entry) {
            if (JS_SetPropertyUint32(
                    ctx, keys, index++,
                    JS_NewStringLen(ctx, entry->first.data(), entry->first.size())) < 0) {
                JS_FreeValue(ctx, keys);
                return JS_EXCEPTION;
            }
        }
    }
    if (JS_FreezeObject(ctx, keys) < 0) {
        JS_FreeValue(ctx, keys);
        return JS_EXCEPTION;
    }
    return keys;
}

int WorkerRuntime::storage_module_init(JSContext* ctx, JSModuleDef* module) {
    struct Method {
        const char* name;
        JSCFunction* function;
        int argc;
    };
    static const Method methods[] = {{"get", js_storage_get, 2},
                                     {"set", js_storage_set, 3},
                                     {"delete", js_storage_delete, 2},
                                     {"clear", js_storage_clear, 1},
                                     {"keys", js_storage_keys, 1}};
    JSValue storage = JS_NewObject(ctx);
    if (JS_IsException(storage)) {
        return -1;
    }
    for (size_t index = 0; index < sizeof(methods) / sizeof(methods[0]); ++index) {
        if (JS_DefinePropertyValueStr(ctx, storage, methods[index].name,
                                      JS_NewCFunction(ctx, methods[index].function,
                                                      methods[index].name, methods[index].argc),
                                      JS_PROP_ENUMERABLE) <= 0) {
            JS_FreeValue(ctx, storage);
            return -1;
        }
    }
    if (JS_FreezeObject(ctx, storage) < 0) {
        JS_FreeValue(ctx, storage);
        return -1;
    }
    return JS_SetModuleExport(ctx, module, "storage", storage);
}

JSValue WorkerRuntime::js_stdio_write(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (g_worker && !g_worker->user_io_allowed()) {
        JS_ThrowInternalError(ctx, "request no longer allows I/O");
        return JS_EXCEPTION;
    }
    if (!g_worker || argc < 2 || !JS_IsString(argv[0]) || !JS_IsString(argv[1])) {
        return JS_ThrowTypeError(ctx, "stdio stream and message must be strings");
    }
    std::string stream;
    std::string message;
    if (!to_bytes(ctx, argv[0], &stream) || !to_bytes(ctx, argv[1], &message)) {
        return JS_EXCEPTION;
    }
    const workerlet::PermissionDecision decision =
        g_worker->config_.capability_policy.query(WORKERLET_PERMISSION_STDIO, stream, 0);
    if (decision.resource != stream ||
        (stream != "stdin" && stream != "stdout" && stream != "stderr")) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), 0, "workerlet:stdio", "stdio", "stream",
                             "<invalid>");
        return JS_ThrowRangeError(ctx, "invalid stdio stream");
    }
    if (decision.state == WORKERLET_PERMISSION_STATE_UNAVAILABLE) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_UNAVAILABLE,
                             g_worker->active_request_id(), 0, "workerlet:stdio", "stdio", "stream",
                             stream);
        return JS_ThrowReferenceError(ctx, "stdio stream is unavailable: %s", stream.c_str());
    }
    if (decision.state != WORKERLET_PERMISSION_STATE_GRANTED) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:stdio",
                             "stdio", "stream", stream);
        return JS_ThrowReferenceError(ctx, "stdio access denied: %s", stream.c_str());
    }
    if (message.size() > kStdioMessageLimit) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:stdio",
                             "stdio", "stream", stream);
        return JS_ThrowRangeError(ctx, "stdio message exceeds 16384 bytes");
    }
    if (g_worker->builtin_modules_.stdio_allow_audited.insert(stream).second) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_ALLOW,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:stdio",
                             "stdio", "stream", stream);
    }
    workerlet::protocol::Frame frame;
    frame.type = workerlet::protocol::kLog;
    frame.flags = 0;
    frame.request_id = g_worker->active_request_id();
    append_string16(&frame.payload, reinterpret_cast<const uint8_t*>(stream.data()), stream.size());
    frame.payload.insert(frame.payload.end(), message.begin(), message.end());
    if (!g_worker->queue_output(frame)) {
        return JS_ThrowInternalError(ctx, "stdio output queue is full");
    }
    return JS_UNDEFINED;
}

int WorkerRuntime::stdio_module_init(JSContext* ctx, JSModuleDef* module) {
    JSValue stdio = JS_NewObject(ctx);
    if (JS_IsException(stdio)) {
        return -1;
    }
    if (JS_DefinePropertyValueStr(ctx, stdio, "write",
                                  JS_NewCFunction(ctx, js_stdio_write, "write", 2),
                                  JS_PROP_ENUMERABLE) <= 0 ||
        JS_FreezeObject(ctx, stdio) < 0) {
        JS_FreeValue(ctx, stdio);
        return -1;
    }
    return JS_SetModuleExport(ctx, module, "stdio", stdio);
}

int WorkerRuntime::open_read_path(const std::string& path, int flags) {
#if defined(__linux__) && defined(SYS_openat2)
    struct open_how how = {};
    how.flags = static_cast<uint64_t>(flags | O_CLOEXEC | O_NONBLOCK);
    how.resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    return static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how)));
#elif defined(__APPLE__)
    // macOS has no openat2: canonicalize macOS's read-only system root
    // symlinks (/tmp, /var, /etc -> /private/{tmp,var,etc}) first via the
    // shared policy helper, then enforce no-symlink component traversal while
    // respecting Seatbelt's metadata-only ancestor grants.
    const std::string canonical_path = workerlet::canonicalize_darwin_system_symlink_path(path);
    if (canonical_path.empty() || canonical_path[0] != '/') {
        errno = EINVAL;
        return -1;
    }
    if (canonical_path == "/") {
        return open("/", flags | O_CLOEXEC | O_NONBLOCK);
    }
    std::vector<std::string> components;
    std::size_t begin = 1;
    while (begin <= canonical_path.size()) {
        const std::size_t end = canonical_path.find('/', begin);
        const std::string component = canonical_path.substr(
            begin, end == std::string::npos ? std::string::npos : end - begin);
        if (component.empty() || component == "." || component == "..") {
            errno = EINVAL;
            return -1;
        }
        components.push_back(component);
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    }
    if (components.empty()) {
        errno = EINVAL;
        return -1;
    }

    int dir_fd = -1;
    std::string prefix;
    for (std::size_t i = 0; i < components.size(); ++i) {
        const std::string& component = components[i];
        const bool last = (i + 1 == components.size());
        if (dir_fd < 0) {
            prefix.push_back('/');
            prefix += component;
            struct stat st = {};
            if (lstat(prefix.c_str(), &st) != 0) {
                return -1;
            }
            if (S_ISLNK(st.st_mode)) {
                errno = ELOOP;
                return -1;
            }
            if (last) {
                return open(prefix.c_str(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            }
            const int next =
                open(prefix.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            if (next >= 0) {
                dir_fd = next;
                continue;
            }
            if (errno == EACCES || errno == EPERM) {
                // Seatbelt allows only file-read-metadata on ancestors above
                // the granted root; verify this prefix is a directory and keep
                // walking until the granted root anchors dir_fd.
                if (!S_ISDIR(st.st_mode)) {
                    errno = ENOTDIR;
                    return -1;
                }
                continue;
            }
            return -1;
        }
        const int next =
            openat(dir_fd, component.c_str(),
                   (last ? flags : (O_RDONLY | O_DIRECTORY)) | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        int saved = errno;
        if (next < 0 && saved == ENOTDIR) {
            // macOS XNU evaluates O_DIRECTORY before O_NOFOLLOW and reports
            // ENOTDIR for symlinks when both flags are combined.
            struct stat link_st = {};
            if (fstatat(dir_fd, component.c_str(), &link_st, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISLNK(link_st.st_mode)) {
                saved = ELOOP;
            }
        }
        close(dir_fd);
        if (next < 0) {
            errno = saved;
            return -1;
        }
        if (last) {
            return next;
        }
        dir_fd = next;
    }
    if (dir_fd >= 0) {
        close(dir_fd);
    }
    errno = EINVAL;
    return -1;
#elif defined(_WIN32)
    // Drive-letter canonical path opened without following any
    // reparse point. O_DIRECTORY is handled by list_windows_directory.
    (void)flags;
    if (!g_worker) {
        errno = EACCES;
        return -1;
    }
    return open_win32_path_no_reparse(path, false, g_worker->config_.capability_policy);
#else
    (void)path;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

bool WorkerRuntime::fs_path(JSContext* ctx, int argc, JSValueConst* argv, std::string* path,
                            workerlet::PermissionDecision* decision) {
    if (g_worker && !g_worker->user_io_allowed()) {
        JS_ThrowInternalError(ctx, "request no longer allows I/O");
        return false;
    }
    if (!g_worker || argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "filesystem path must be a string");
        return false;
    }
    if (!to_bytes(ctx, argv[0], path)) {
        return false;
    }
#if defined(_WIN32)
    {
        std::string normalized;
        if (!normalize_windows_fs_path(*path, &normalized) ||
            !workerlet::is_valid_policy_fs_path(normalized)) {
            g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                                 g_worker->active_request_id(), 0, "workerlet:fs", "read", "path",
                                 "<invalid>");
            JS_ThrowRangeError(ctx, "invalid filesystem path");
            return false;
        }
        *path = std::move(normalized);
    }
#elif defined(__APPLE__)
    if (!workerlet::is_valid_policy_fs_path(*path)) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), 0, "workerlet:fs", "read", "path",
                             "<invalid>");
        JS_ThrowRangeError(ctx, "invalid filesystem path");
        return false;
    }
    *path = workerlet::canonicalize_darwin_system_symlink_path(*path);
#else
    if (!workerlet::is_valid_policy_fs_path(*path)) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), 0, "workerlet:fs", "read", "path",
                             "<invalid>");
        JS_ThrowRangeError(ctx, "invalid filesystem path");
        return false;
    }
#endif
    *decision = g_worker->config_.capability_policy.query(WORKERLET_PERMISSION_READ, *path, 0);
    if (decision->resource != *path) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), 0, "workerlet:fs", "read", "path",
                             "<invalid>");
        JS_ThrowRangeError(ctx, "invalid filesystem path");
        return false;
    }
    if (decision->state != WORKERLET_PERMISSION_STATE_GRANTED) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision->rule_id, "workerlet:fs",
                             "read", "path", decision->resource);
        JS_ThrowReferenceError(ctx, "filesystem access denied: %s", path->c_str());
        return false;
    }
    if (g_worker->builtin_modules_.fs_allow_audited.insert(*path).second) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_ALLOW,
                             g_worker->active_request_id(), decision->rule_id, "workerlet:fs",
                             "read", "path", decision->resource);
    }
    return true;
}

JSValue WorkerRuntime::fs_open_error(JSContext* ctx, const std::string& path,
                                     const workerlet::PermissionDecision& decision,
                                     int error_number) {
    g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                         g_worker->active_request_id(), decision.rule_id, "workerlet:fs", "read",
                         "path", path);
    if (error_number == ELOOP) {
        return JS_ThrowReferenceError(ctx, "filesystem symlinks are disabled");
    }
    if (error_number == ENOSYS) {
        return JS_ThrowReferenceError(ctx, "secure filesystem access is unavailable");
    }
    return JS_ThrowReferenceError(ctx, "filesystem operation failed");
}

JSValue WorkerRuntime::js_fs_read_text(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string path;
    workerlet::PermissionDecision decision;
    if (!fs_path(ctx, argc, argv, &path, &decision)) {
        return JS_EXCEPTION;
    }
#if defined(_WIN32)
    if (!g_worker->win32_handle_quota_allows(1u)) {
        return fs_open_error(ctx, path, decision, EMFILE);
    }
#endif
    const int descriptor = open_read_path(path, O_RDONLY);
    if (descriptor < 0) {
        return fs_open_error(ctx, path, decision, errno);
    }
    struct stat info = {};
    if (fstat(descriptor, &info) != 0 || !WORKERLET_FS_ISREG(info.st_mode)) {
        const int saved = errno == 0 ? EINVAL : errno;
        close(descriptor);
        return fs_open_error(ctx, path, decision, saved);
    }
    if (info.st_size < 0 || static_cast<uint64_t>(info.st_size) > kFsFileLimit) {
        close(descriptor);
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:fs",
                             "read", "path", path);
        return JS_ThrowRangeError(ctx, "filesystem file exceeds 1048576 bytes");
    }
    std::string contents;
    contents.resize(static_cast<size_t>(info.st_size));
    size_t offset = 0;
    while (offset < contents.size()) {
#if defined(_WIN32)
        // MSVC read() takes an unsigned int count; the 1 MiB cap keeps
        // the cast lossless.
        const ssize_t count = read(descriptor, &contents[offset],
                                   static_cast<unsigned int>(contents.size() - offset));
#else
        const ssize_t count = read(descriptor, &contents[offset], contents.size() - offset);
#endif
        if (count > 0) {
            offset += static_cast<size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && errno == EAGAIN) {
            continue;
        }
        if (count == 0) {
            contents.resize(offset);
            break;
        }
        const int saved = errno;
        close(descriptor);
        return fs_open_error(ctx, path, decision, saved);
    }
    close(descriptor);
    return JS_NewStringLen(ctx, contents.data(), contents.size());
}

JSValue WorkerRuntime::js_fs_stat(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string path;
    workerlet::PermissionDecision decision;
    if (!fs_path(ctx, argc, argv, &path, &decision)) {
        return JS_EXCEPTION;
    }
    bool is_directory = false;
    int64_t file_size = 0;
#if defined(_WIN32)
    if (!g_worker->win32_handle_quota_allows(1u)) {
        return fs_open_error(ctx, path, decision, EMFILE);
    }
    Win32StatInfo win_info;
    if (!stat_win32_path_no_reparse(path, g_worker->config_.capability_policy, &win_info)) {
        return fs_open_error(ctx, path, decision, errno);
    }
    is_directory = win_info.is_directory;
    file_size = win_info.size > static_cast<uint64_t>((std::numeric_limits<int64_t>::max)())
                    ? (std::numeric_limits<int64_t>::max)()
                    : static_cast<int64_t>(win_info.size);
#else
    const int descriptor = open_read_path(path, O_RDONLY);
    if (descriptor < 0) {
        return fs_open_error(ctx, path, decision, errno);
    }
    struct stat info = {};
    if (fstat(descriptor, &info) != 0 ||
        (!WORKERLET_FS_ISREG(info.st_mode) && !WORKERLET_FS_ISDIR(info.st_mode))) {
        const int saved = errno == 0 ? EINVAL : errno;
        close(descriptor);
        return fs_open_error(ctx, path, decision, saved);
    }
    close(descriptor);
    is_directory = WORKERLET_FS_ISDIR(info.st_mode);
    file_size = static_cast<int64_t>(info.st_size);
#endif
    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) {
        return result;
    }
    const char* type = is_directory ? "directory" : "file";
    if (JS_DefinePropertyValueStr(ctx, result, "type", JS_NewString(ctx, type),
                                  JS_PROP_ENUMERABLE) <= 0 ||
        JS_DefinePropertyValueStr(ctx, result, "size", JS_NewInt64(ctx, file_size),
                                  JS_PROP_ENUMERABLE) <= 0 ||
        JS_FreezeObject(ctx, result) < 0) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    return result;
}

JSValue WorkerRuntime::js_fs_list(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    std::string path;
    workerlet::PermissionDecision decision;
    if (!fs_path(ctx, argc, argv, &path, &decision)) {
        return JS_EXCEPTION;
    }
    std::vector<std::string> entries;
#if defined(_WIN32)
    if (!g_worker->win32_handle_quota_allows(1u)) {
        return fs_open_error(ctx, path, decision, EMFILE);
    }
    if (!list_windows_directory(path, g_worker->config_.capability_policy, &entries)) {
        if (errno == 0) {
            entries.clear();
        } else {
            return fs_open_error(ctx, path, decision, errno);
        }
    }
#else
    const int descriptor = open_read_path(path, O_RDONLY | O_DIRECTORY);
    if (descriptor < 0) {
        return fs_open_error(ctx, path, decision, errno);
    }
    DIR* directory = fdopendir(descriptor);
    if (!directory) {
        const int saved = errno;
        close(descriptor);
        return fs_open_error(ctx, path, decision, saved);
    }
    errno = 0;
    for (;;) {
        struct dirent* entry = readdir(directory);
        if (!entry) {
            break;
        }
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        entries.push_back(entry->d_name);
    }
    const int read_error = errno;
    closedir(directory);
    if (read_error != 0) {
        return fs_open_error(ctx, path, decision, read_error);
    }
#endif
    if (entries.size() > kFsDirectoryEntryLimit) {
        g_worker->emit_audit(WORKERLET_AUDIT_STAGE_OPERATION, WORKERLET_AUDIT_DENY,
                             g_worker->active_request_id(), decision.rule_id, "workerlet:fs",
                             "read", "path", path);
        return JS_ThrowRangeError(ctx, "filesystem directory exceeds 1024 entries");
    }
    std::sort(entries.begin(), entries.end());
    JSValue result = JS_NewArray(ctx);
    if (JS_IsException(result)) {
        return result;
    }
    for (uint32_t index = 0; index < entries.size(); ++index) {
        if (JS_SetPropertyUint32(
                ctx, result, index,
                JS_NewStringLen(ctx, entries[index].data(), entries[index].size())) < 0) {
            JS_FreeValue(ctx, result);
            return JS_EXCEPTION;
        }
    }
    if (JS_FreezeObject(ctx, result) < 0) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    return result;
}

int WorkerRuntime::fs_module_init(JSContext* ctx, JSModuleDef* module) {
    struct Method {
        const char* name;
        JSCFunction* function;
    };
    static const Method methods[] = {
        {"readText", js_fs_read_text}, {"stat", js_fs_stat}, {"list", js_fs_list}};
    JSValue fs = JS_NewObject(ctx);
    if (JS_IsException(fs)) {
        return -1;
    }
    for (size_t index = 0; index < sizeof(methods) / sizeof(methods[0]); ++index) {
        if (JS_DefinePropertyValueStr(
                ctx, fs, methods[index].name,
                JS_NewCFunction(ctx, methods[index].function, methods[index].name, 1),
                JS_PROP_ENUMERABLE) <= 0) {
            JS_FreeValue(ctx, fs);
            return -1;
        }
    }
    if (JS_FreezeObject(ctx, fs) < 0) {
        JS_FreeValue(ctx, fs);
        return -1;
    }
    return JS_SetModuleExport(ctx, module, "fs", fs);
}

JSModuleDef* WorkerRuntime::module_load(JSContext* ctx, const char* name, void*,
                                        JSValueConst attributes) {
    (void)attributes;
    if (is_utility_module(name)) {
        JSModuleDef* module = tjs__load_builtin(ctx, utility_implementation_module(name));
        if (!module) {
            JS_ThrowReferenceError(ctx, "module is unavailable: %s", name ? name : "<unknown>");
        }
        return module;
    }
    if (name && std::strcmp(name, "tjs:internal/core") == 0) {
        return tjs_module_loader(ctx, name, NULL, attributes);
    }
    if (name && std::strcmp(name, "workerlet:env") == 0) {
        JSModuleDef* module = JS_NewCModule(ctx, name, env_module_init);
        if (!module || JS_AddModuleExport(ctx, module, "env") < 0) {
            return NULL;
        }
        return module;
    }
    if (name && std::strcmp(name, "workerlet:system") == 0) {
        JSModuleDef* module = JS_NewCModule(ctx, name, system_module_init);
        if (!module || JS_AddModuleExport(ctx, module, "system") < 0) {
            return NULL;
        }
        return module;
    }
    if (name && std::strcmp(name, "workerlet:storage") == 0) {
        JSModuleDef* module = JS_NewCModule(ctx, name, storage_module_init);
        if (!module || JS_AddModuleExport(ctx, module, "storage") < 0) {
            return NULL;
        }
        return module;
    }
    if (name && std::strcmp(name, "workerlet:stdio") == 0) {
        JSModuleDef* module = JS_NewCModule(ctx, name, stdio_module_init);
        if (!module || JS_AddModuleExport(ctx, module, "stdio") < 0) {
            return NULL;
        }
        return module;
    }
    if (name && std::strcmp(name, "workerlet:fs") == 0) {
        JSModuleDef* module = JS_NewCModule(ctx, name, fs_module_init);
        if (!module || JS_AddModuleExport(ctx, module, "fs") < 0) {
            return NULL;
        }
        return module;
    }
    if (name && std::strncmp(name, "workerlet:binding/", 18) == 0) {
        return binding_facade_load(ctx, name, NULL, attributes);
    }
    if (g_worker && g_worker->config_.nodejs_compat_enabled && g_worker->node_compat_ && name &&
        std::strncmp(name, "node:", 5) == 0) {
        JSModuleDef* mod = g_worker->node_compat_->load_esm_module(ctx, name);
        if (!mod && !JS_HasException(ctx)) {
            JS_ThrowReferenceError(ctx, "ERR_UNSUPPORTED_NODE_MODULE: %s", name);
        }
        return mod;
    }
    if (!name || std::strcmp(name, "workerlet:permissions") != 0) {
        JS_ThrowReferenceError(ctx, "module is unavailable: %s", name ? name : "<unknown>");
        return NULL;
    }
    JSModuleDef* module = JS_NewCModule(ctx, name, permissions_module_init);
    if (!module || JS_AddModuleExport(ctx, module, "permissions") < 0) {
        return NULL;
    }
    return module;
}

JSModuleDef* WorkerRuntime::binding_facade_load(JSContext* ctx, const char* name, void* opaque,
                                                JSValueConst attributes) {
    (void)opaque;
    (void)attributes;
    // normalize_module already verified the binding is declared.
    JSModuleDef* module = JS_NewCModule(ctx, name, binding_facade_init);
    if (module == NULL || JS_AddModuleExport(ctx, module, "default") < 0) {
        return NULL;
    }
    return module;
}

char* WorkerRuntime::normalize_module(JSContext* ctx, const char* base_name, const char* name,
                                      void* opaque) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    const std::string module = name ? name : "<unknown>";
    const bool trusted_utility_import =
        base_name && std::strcmp(base_name, "tjs:hashing") == 0 && module == "tjs:internal/core";
    if (trusted_utility_import) {
        self->emit_audit(WORKERLET_AUDIT_STAGE_MODULE, WORKERLET_AUDIT_ALLOW, 0, 0, module,
                         "trusted utility dependency", "specifier", module);
        return js_strdup(ctx, module.c_str());
    }
    if (module.compare(0, 18, "workerlet:binding/") == 0) {
        // §2.4/§7.6: Bindings are declared by LOAD_BINDING frames. A
        // declared import resolves to the synthetic facade; an
        // undeclared one fails here — it never lazily creates a
        // Binding Runtime.
        if (self->binding_table_index_.count(module.substr(18)) == 0) {
            self->builtin_modules_.denied_module = module;
            self->builtin_modules_.module_error = "binding is not declared: " + module;
            self->emit_audit(WORKERLET_AUDIT_STAGE_MODULE, WORKERLET_AUDIT_DENY, 0, 0, module,
                             "binding", "specifier", module);
            JS_ThrowReferenceError(ctx, "%s", self->builtin_modules_.module_error.c_str());
            return NULL;
        }
        self->emit_audit(WORKERLET_AUDIT_STAGE_MODULE, WORKERLET_AUDIT_ALLOW, 0, 0, module,
                         "binding", "specifier", module);
        return js_strdup(ctx, module.c_str());
    }
    if (self->config_.nodejs_compat_enabled) {
        std::string canonical_node;
        const workerlet::NodeBuiltinKind kind =
            workerlet::classify_node_builtin_specifier(module, &canonical_node);
        if (kind == workerlet::NodeBuiltinKind::kSupported) {
            self->emit_audit(WORKERLET_AUDIT_STAGE_MODULE, WORKERLET_AUDIT_ALLOW, 0, 0,
                             canonical_node, "nodejs_compat", "specifier", module);
            return js_strdup(ctx, canonical_node.c_str());
        }
        if (kind == workerlet::NodeBuiltinKind::kUnsupported) {
            self->builtin_modules_.denied_module = canonical_node;
            self->builtin_modules_.module_error =
                "ERR_UNSUPPORTED_NODE_MODULE: Node.js built-in module is not supported in "
                "workerlet: " +
                canonical_node;
            self->emit_audit(WORKERLET_AUDIT_STAGE_MODULE, WORKERLET_AUDIT_DENY, 0, 0,
                             canonical_node, "nodejs_compat", "specifier", module);
            (void)JS_ThrowReferenceError(ctx, "%s", self->builtin_modules_.module_error.c_str());
            JSValue exc = JS_GetException(ctx);
            if (JS_IsObject(exc)) {
                JS_DefinePropertyValueStr(ctx, exc, "code",
                                          JS_NewString(ctx, "ERR_UNSUPPORTED_NODE_MODULE"),
                                          JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
            }
            (void)JS_Throw(ctx, exc);
            return NULL;
        }
    }
    const workerlet::ModuleDecision decision =
        self->config_.capability_policy.module_decision(module);
    if (decision == workerlet::kModuleGranted) {
        self->emit_audit(WORKERLET_AUDIT_STAGE_MODULE, WORKERLET_AUDIT_ALLOW, 0, 0, module,
                         "module", "specifier", module);
        return js_strdup(ctx, module.c_str());
    }

    self->builtin_modules_.denied_module = module;
    workerlet_audit_stage stage = WORKERLET_AUDIT_STAGE_MODULE;
    workerlet_audit_decision audit = WORKERLET_AUDIT_DENY;
    if (decision == workerlet::kModuleUnavailable) {
        self->builtin_modules_.module_error = "module is unavailable: " + module;
        stage = WORKERLET_AUDIT_STAGE_BUILD;
        audit = WORKERLET_AUDIT_UNAVAILABLE;
    } else if (decision == workerlet::kModuleForbidden) {
        self->builtin_modules_.module_error = "module is forbidden: " + module;
    } else {
        self->builtin_modules_.module_error = "module is not authorized: " + module;
    }
    self->emit_audit(stage, audit, 0, 0, module, "module", "specifier", module);
    JS_ThrowReferenceError(ctx, "%s", self->builtin_modules_.module_error.c_str());
    return NULL;
}

int WorkerRuntime::deny_attributes(JSContext* ctx, void*, JSValueConst attributes) {
    JSPropertyEnum* properties = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &properties, &count, attributes,
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) {
        return -1;
    }
    JS_FreePropertyEnum(ctx, properties, count);
    if (count != 0) {
        JS_ThrowTypeError(ctx, "import attributes are disabled");
        return -1;
    }
    return 0;
}

void WorkerRuntime::seal_module_loader() {
    JS_SetModuleLoaderFunc2(JS_GetRuntime(ctx_), normalize_module, module_load, deny_attributes,
                            this);
}

bool WorkerRuntime::binding_implementation_module(const std::string& public_name,
                                                  std::string* implementation_name) {
    if (!workerlet::binding_module_known(public_name) ||
        public_name.compare(0, 10, "workerlet:") != 0) {
        return false;
    }
    *implementation_name = "tjs:" + public_name.substr(10);
    return true;
}

// TJS bytecode retains its upstream internal import names. Only these audited
// dependency edges may cross the private alias boundary; package source itself
// can name only the public workerlet:* side.
bool WorkerRuntime::binding_internal_dependency(const char* base_name,
                                                const std::string& requested_name,
                                                std::string* public_name) {
    struct Dependency {
        const char* base;
        const char* requested;
        const char* public_alias;
    };
    static const Dependency dependencies[] = {
        {"tjs:hashing", "tjs:internal/core", "workerlet:internal/core"},
        {"tjs:path", "tjs:internal/path", "workerlet:internal/path"},
        {"tjs:sqlite", "tjs:internal/core", "workerlet:internal/core"},
        {"tjs:wasi", "tjs:internal/core", "workerlet:internal/core"},
    };
    if (base_name == nullptr) {
        return false;
    }
    for (const Dependency& dependency : dependencies) {
        if (std::strcmp(base_name, dependency.base) == 0 &&
            requested_name == dependency.requested) {
            *public_name = dependency.public_alias;
            return true;
        }
    }
    return false;
}

// The Binding Runtime module gate authorizes the public workerlet name, then
// normalizes it to the private TJS implementation module. The package contract
// and policy never contain tjs:* names.
char* WorkerRuntime::binding_normalize_module(JSContext* ctx, const char* base_name,
                                              const char* name, void* opaque) {
    WorkerRuntime* self = static_cast<WorkerRuntime*>(opaque);
    const std::string module = name ? name : "";
    // Linking needs the package identity, but that identity must never become a
    // native-operation token. Dynamic imports during a method dispatch use the
    // active immutable Binding identity instead.
    const std::string& binding_id =
        !self->loading_binding_id_.empty() ? self->loading_binding_id_ : self->current_binding_id_;
    const workerlet::BindingPolicy* policy = self->binding_policies_.policy(binding_id);
    std::string public_module = module;
    std::string implementation_module;
    const bool public_import = binding_implementation_module(module, &implementation_module);
    const bool internal_dependency =
        !public_import && binding_internal_dependency(base_name, module, &public_module);
    if (internal_dependency) {
        implementation_module = module;
    }
    if ((!public_import && !internal_dependency) || policy == NULL ||
        policy->module_decision(public_module) != workerlet::kModuleGranted) {
        JS_ThrowReferenceError(ctx, "module is not authorized for this binding: %s",
                               module.c_str());
        return NULL;
    }
    return js_strdup(ctx, implementation_module.c_str());
}

JSModuleDef* WorkerRuntime::binding_module_load(JSContext* ctx, const char* name, void* opaque,
                                                JSValueConst attributes) {
    (void)opaque;
    // Normalization already authorized the public alias or an audited internal
    // dependency edge. The upstream loader sees only its private implementation
    // name.
    return tjs_module_loader(ctx, name, NULL, attributes);
}

void WorkerRuntime::seal_binding_module_loader(JSContext* binding_ctx) {
    JS_SetModuleLoaderFunc2(JS_GetRuntime(binding_ctx), binding_normalize_module,
                            binding_module_load, deny_attributes, this);
}

} // namespace worker
} // namespace workerlet
