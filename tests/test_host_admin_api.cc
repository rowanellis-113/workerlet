// Frozen M1D Unix Admin API RED suite (Linux, macOS, Windows).
//
// Freezes the internal Admin boundary that a managed executable owns:
// AF_UNIX listener creation, kernel peer credentials (SO_PEERCRED / getpeereid
// / SIO_AF_UNIX_GETPEERPID + TokenUser SID), one global authorization decision,
// four exact routes, bounded requests, and redacted errors.

#include "host_win32_test_fs.h"

#if __has_include("host/admin_api.h")
#include "host/admin_api.h"
#define WORKERLET_HAS_ADMIN_API 1
#else
#define WORKERLET_HAS_ADMIN_API 0
#endif

#include "host/managed_fs.h"
#include "host/managed_host.h"
#if defined(_WIN32)
#include "common/sandbox_win32_token.h"
#include "host/managed_listener.h"
#include "host/routing_snapshot.h"
#include <aclapi.h>
#include <afunix.h>
#include <sddl.h>
#endif

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& message) {
    std::cerr << "FAIL: " << message << std::endl;
    std::exit(1);
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        fail(message);
    }
}

#if WORKERLET_HAS_ADMIN_API

class FakeAdminBackend final : public workerlet::host::AdminBackend {
  public:
    workerlet::host::DeployOutcome deploy(const std::string& application,
                                          const std::string& version,
                                          workerlet::host::OperationStatus* status) override {
        return deploy(application, version, application, status);
    }

    workerlet::host::DeployOutcome deploy(const std::string& application,
                                          const std::string& version, const std::string& tenant,
                                          workerlet::host::OperationStatus* status) override {
        ++deploy_calls;
        last_application = application;
        last_version = version;
        last_tenant = tenant;
        workerlet::host::DeployOutcome outcome;
        outcome.operation_id = deploy_operation_id;
        status->operation_id = outcome.operation_id;
        status->version = version;
        if (throw_deploy) {
            throw std::runtime_error(sensitive_error);
        }
        if (fail_deploy) {
            outcome.error = sensitive_error;
            status->state = workerlet::host::OperationState::kFailed;
            status->error = sensitive_error;
            return outcome;
        }
        outcome.ok = true;
        status->state = workerlet::host::OperationState::kActive;
        return outcome;
    }

    workerlet::host::DeployOutcome retire(const std::string& application,
                                          workerlet::host::OperationStatus* status) override {
        ++retire_calls;
        last_application = application;
        workerlet::host::DeployOutcome outcome;
        outcome.ok = true;
        outcome.operation_id = "op-retire-1";
        status->operation_id = outcome.operation_id;
        status->state = workerlet::host::OperationState::kActive;
        return outcome;
    }

    workerlet::host::OperationStatus operation_status(const std::string& operation_id) override {
        ++operation_calls;
        last_operation = operation_id;
        workerlet::host::OperationStatus status;
        status.operation_id = operation_status_id.empty() ? operation_id : operation_status_id;
        if (operation_id == "missing") {
            status.state = workerlet::host::OperationState::kFailed;
            status.error = "operation not found";
            return status;
        }
        status.version = operation_status_version;
        status.state = workerlet::host::OperationState::kActive;
        return status;
    }

    workerlet::host::AppStatus app_status(const std::string& application) override {
        ++app_calls;
        last_application = application;
        if (app_status_override.has_value()) {
            return *app_status_override;
        }
        workerlet::host::AppStatus status;
        status.active = true;
        status.app = application;
        status.version = "v1";
        status.generation = "sha256:" + std::string(64, 'a');
        return status;
    }

    int total_calls() const { return deploy_calls + retire_calls + operation_calls + app_calls; }

    int deploy_calls = 0;
    int retire_calls = 0;
    int operation_calls = 0;
    int app_calls = 0;
    bool fail_deploy = false;
    bool throw_deploy = false;
    std::string sensitive_error;
    std::optional<workerlet::host::AppStatus> app_status_override;
    std::string deploy_operation_id = "op-deploy-1";
    std::string operation_status_id;
    std::string operation_status_version = "v1";
    std::string last_application;
    std::string last_version;
    std::string last_tenant;
    std::string last_operation;
};

workerlet::host::AdminApiOptions authorized_options() {
    workerlet::host::AdminApiOptions options;
#if defined(_WIN32)
    require(workerlet::test_fs::query_current_user_sid(&options.authorization.allowed_user_sid),
            "cannot query current Windows user SID");
#else
    options.authorization.allowed_uid = static_cast<std::uint64_t>(geteuid());
#endif
    options.max_header_bytes = 1024;
    options.max_body_bytes = 1024;
    return options;
}

workerlet::host::AdminPeerCredentials current_peer() {
    workerlet::host::AdminPeerCredentials peer;
#if defined(_WIN32)
    require(workerlet::test_fs::query_current_user_sid(&peer.user_sid),
            "cannot query current Windows peer SID");
#else
    peer.uid = static_cast<std::uint64_t>(geteuid());
    peer.gid = static_cast<std::uint64_t>(getegid());
#endif
    return peer;
}

workerlet::host::AdminRequest request(std::string method, std::string target,
                                      std::string content_type = {}, std::string body = {}) {
    workerlet::host::AdminRequest value;
    value.method = std::move(method);
    value.target = std::move(target);
    value.content_type = std::move(content_type);
    value.body = std::move(body);
    value.header_bytes = 64;
    return value;
}

workerlet::host::AdminResponse dispatch(const workerlet::host::AdminApiOptions& options,
                                        const workerlet::host::AdminPeerCredentials& peer,
                                        const workerlet::host::AdminRequest& value,
                                        FakeAdminBackend* backend) {
    return workerlet::host::handle_admin_request(options, peer, value, backend);
}

void require_json_response(const workerlet::host::AdminResponse& response, unsigned status,
                           const std::string& label) {
    require(response.status == status, label + " returned HTTP " + std::to_string(response.status));
    require(response.content_type == "application/json",
            label + " did not return application/json");
    require(!response.body.empty() && response.body.front() == '{' && response.body.back() == '}',
            label + " did not return one JSON object");
}

#if !defined(_WIN32)
template <typename Options> bool configure_socket_group(Options* options, std::uint64_t gid) {
    if constexpr (requires(Options& value, std::uint64_t group) { value.group_gid = group; }) {
        options->group_gid = gid;
        return true;
    }
    (void)options;
    (void)gid;
    return false;
}
#endif

#endif

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    require(workerlet::win32::ensure_winsock(), "cannot initialize Winsock");
    workerlet::win32::set_binary_file_defaults();
    if (argc == 3 && std::strcmp(argv[1], "--win32-restricted-connect") == 0) {
        const SOCKET sock = socket(AF_UNIX, SOCK_STREAM, 0);
        if (sock == INVALID_SOCKET) {
            return 2;
        }
        struct sockaddr_un addr = {};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, argv[2], sizeof(addr.sun_path) - 1);
        if (connect(sock, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) != 0) {
            closesocket(sock);
            return 3;
        }
        const DWORD rcv_timeout = 3000;
        (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_timeout),
                         sizeof(rcv_timeout));
        char buf[16];
        (void)recv(sock, buf, sizeof(buf), 0);
        closesocket(sock);
        return 0;
    }
#endif
    require(argc == 2, "expected one Admin API test mode");
    const std::string mode = argv[1];

#if !WORKERLET_HAS_ADMIN_API
    fail("Unix Admin API is not implemented: " + mode);
#else
    if (mode == "host_admin_peer_credentials") {
        int sockets[2] = {-1, -1};
        require(workerlet::test_fs::create_af_unix_connected_pair(sockets),
                "cannot create Admin credential AF_UNIX pair");
        workerlet::host::AdminPeerCredentials peer;
        std::string error;
        require(workerlet::host::query_admin_peer_credentials(sockets[0], &peer, &error),
                "cannot query kernel Admin peer credentials: " + error);
        workerlet::test_fs::close_fd(sockets[0]);
        workerlet::test_fs::close_fd(sockets[1]);
#if defined(_WIN32)
        std::string expected_sid;
        require(workerlet::test_fs::query_current_user_sid(&expected_sid),
                "cannot query current Windows user SID");
        require(!peer.user_sid.empty() && peer.user_sid == expected_sid,
                "Admin peer SID did not match current process user SID");

        // WL-WM-P0-2 + WL-TC-P1-4: a same-user Restricted Token / Low-IL child
        // process shares TokenUser SID with the Host, yet must be rejected by
        // query_admin_peer_credentials() even when the socket is reachable.
        const std::string restricted_dir =
            workerlet::test_fs::create_sandbox_accessible_gate_dir("wl-adm-rt");
        require(!restricted_dir.empty(), "cannot create restricted peer fixture dir");

        const std::string restricted_sock_path = restricted_dir + "\\admin.sock";
        const SOCKET srv = socket(AF_UNIX, SOCK_STREAM, 0);
        require(srv != INVALID_SOCKET, "cannot create restricted peer AF_UNIX listener");
        struct sockaddr_un srv_addr = {};
        srv_addr.sun_family = AF_UNIX;
        std::strncpy(srv_addr.sun_path, restricted_sock_path.c_str(),
                     sizeof(srv_addr.sun_path) - 1);
        require(bind(srv, reinterpret_cast<const struct sockaddr*>(&srv_addr), sizeof(srv_addr)) ==
                    0,
                "cannot bind restricted peer AF_UNIX listener");
        require(listen(srv, 4) == 0, "cannot listen on restricted peer AF_UNIX listener");
        u_long nonblock = 1;
        require(ioctlsocket(srv, FIONBIO, &nonblock) == 0,
                "cannot set restricted peer AF_UNIX listener nonblocking");

        std::wstring self_exe(32768, L'\0');
        const DWORD exe_len =
            GetModuleFileNameW(nullptr, self_exe.data(), static_cast<DWORD>(self_exe.size()));
        require(exe_len > 0 && exe_len < self_exe.size(), "cannot locate test executable path");
        self_exe.resize(exe_len);
        std::wstring wide_sock_arg;
        require(workerlet::win32::utf8_to_wide(restricted_sock_path, &wide_sock_arg),
                "cannot widen restricted socket path");
        std::wstring cmdline =
            L"\"" + self_exe + L"\" --win32-restricted-connect \"" + wide_sock_arg + L"\"";
        std::vector<wchar_t> cmdline_buf(cmdline.begin(), cmdline.end());
        cmdline_buf.push_back(L'\0');

        workerlet::win32_sandbox::StrictTokenOptions token_opts;
        token_opts.keep_current_user = true;
        HANDLE restricted_token = nullptr;
        std::string token_err;
        require(workerlet::win32_sandbox::create_strict_primary_token(token_opts, &restricted_token,
                                                                      &token_err),
                "cannot create Restricted Token for Admin peer test: " + token_err);

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        const BOOL spawned =
            CreateProcessAsUserW(restricted_token, self_exe.c_str(), cmdline_buf.data(), nullptr,
                                 nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi);
        const DWORD spawn_err = spawned ? 0 : GetLastError();
        CloseHandle(restricted_token);
        require(spawned != FALSE, "cannot spawn Restricted Token helper process (win32=" +
                                      std::to_string(static_cast<unsigned long>(spawn_err)) + ")");

        SOCKET accepted = INVALID_SOCKET;
        int last_accept_err = 0;
        for (int attempt = 0; attempt < 250; ++attempt) {
            accepted = accept(srv, nullptr, nullptr);
            if (accepted != INVALID_SOCKET) {
                break;
            }
            last_accept_err = WSAGetLastError();
            if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
                accepted = accept(srv, nullptr, nullptr);
                if (accepted == INVALID_SOCKET) {
                    last_accept_err = WSAGetLastError();
                }
                break;
            }
        }
        if (accepted == INVALID_SOCKET) {
            DWORD child_exit = 0;
            (void)GetExitCodeProcess(pi.hProcess, &child_exit);
            if (child_exit == STILL_ACTIVE) {
                TerminateProcess(pi.hProcess, 99);
                (void)WaitForSingleObject(pi.hProcess, 2000);
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            closesocket(srv);
            (void)workerlet::test_fs::unlink_path(restricted_sock_path);
            workerlet::test_fs::remove_tree_best_effort(restricted_dir);
            fail("Restricted Token child did not connect to Low-IL AF_UNIX socket (child_exit=" +
                 std::to_string(static_cast<unsigned long>(child_exit)) +
                 ", accept_wsa=" + std::to_string(last_accept_err) + ")");
        }
        const int accepted_fd = workerlet::win32::wrap_socket_osfhandle(accepted);
        require(accepted_fd >= 0, "cannot wrap accepted Restricted Token socket");
        workerlet::host::AdminPeerCredentials restricted_peer;
        std::string restricted_error;
        const bool accepted_creds = workerlet::host::query_admin_peer_credentials(
            accepted_fd, &restricted_peer, &restricted_error);
        workerlet::test_fs::close_fd(accepted_fd);
        (void)WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        closesocket(srv);
        (void)workerlet::test_fs::unlink_path(restricted_sock_path);
        workerlet::test_fs::remove_tree_best_effort(restricted_dir);
        require(!accepted_creds, "Admin API accepted a same-user Restricted Token / Low-IL peer");
#else
        require(peer.uid == static_cast<std::uint64_t>(geteuid()) &&
                    peer.gid == static_cast<std::uint64_t>(getegid()),
                "Admin peer credentials were not sourced from the kernel");
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_socket_mode") {
        const std::string directory = workerlet::test_fs::create_secure_temp_dir("wl-adm");
        require(!directory.empty(), "cannot create Admin socket fixture directory");
        const std::string path = directory + "/admin.sock";
        workerlet::host::AdminSocketOptions options;
        options.path = path;
        options.mode = 0600;
        options.backlog = 4;
        int listener = -1;
        std::string error;
        require(workerlet::host::open_admin_listener(options, &listener, &error),
                "cannot open Admin listener: " + error);
        require(listener >= 0 && workerlet::test_fs::is_socket_nofollow(path),
                "Admin listener did not publish its AF_UNIX socket");
#if defined(_WIN32)
        std::wstring wide_path;
        require(workerlet::win32::utf8_to_wide(path, &wide_path), "cannot widen socket path");
        const HANDLE h_sock =
            CreateFileW(wide_path.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        require(h_sock != INVALID_HANDLE_VALUE, "cannot inspect bound AF_UNIX socket ACL");
        std::string acl_error;
        const bool acl_ok =
            workerlet::host::validate_win32_owner_only_dacl(h_sock, "admin socket", &acl_error);
        CloseHandle(h_sock);
        require(acl_ok, "Admin listener socket failed owner-only DACL check: " + acl_error);
        DWORD handle_flags = 0;
        require(GetHandleInformation(reinterpret_cast<HANDLE>(_get_osfhandle(listener)),
                                     &handle_flags) != 0 &&
                    (handle_flags & HANDLE_FLAG_INHERIT) == 0,
                "Admin listener handle can leak across worker CreateProcessW");
#else
        struct stat metadata = {};
        require(lstat(path.c_str(), &metadata) == 0, "cannot stat Admin listener socket");
        require(S_ISSOCK(metadata.st_mode), "Admin listener path is not a socket");
        require((metadata.st_mode & 0777) == 0600,
                "Admin listener ignored the configured 0600 mode");
        require(metadata.st_uid == geteuid(), "Admin listener is not owned by the Host euid");
        const int descriptor_flags = fcntl(listener, F_GETFD);
        require(descriptor_flags >= 0 && (descriptor_flags & FD_CLOEXEC) != 0,
                "Admin listener can leak across worker exec");
#endif
        workerlet::test_fs::close_fd(listener);
        require(workerlet::test_fs::unlink_path(path), "cannot remove Admin listener fixture");
        workerlet::test_fs::remove_tree_best_effort(directory);
#if defined(_WIN32)
        // WL-WM-P0-1: Windows listening sockets must set SO_EXCLUSIVEADDRUSE
        // (never SO_REUSEADDR) so duplicate binds and local unprivileged port
        // hijacking fail closed.
        {
            auto routing = std::make_shared<workerlet::host::RoutingTable>();
            workerlet::host::ManagedListenerOptions first_opts;
            first_opts.config.name = "excl-test-1";
            first_opts.config.tcp = "127.0.0.1:0";
            first_opts.config.public_scheme = "http";
            first_opts.config.public_authority = "127.0.0.1:0";
            first_opts.config.public_origin_auto = true;
            first_opts.config.routing.mode = "single";
            first_opts.config.routing.single_app = "orders";
            first_opts.routing = routing;
            workerlet::host::ManagedListener first_listener(std::move(first_opts));
            std::string listen_err;
            require(first_listener.start(&listen_err),
                    "cannot start ManagedListener for SO_EXCLUSIVEADDRUSE check: " + listen_err);
            const std::uint16_t port = first_listener.bound_port();
            require(port > 0, "ManagedListener bound port was zero");

            // 1. Competing ManagedListener on the exact same port must fail.
            workerlet::host::ManagedListenerOptions dup_opts;
            dup_opts.config.name = "excl-test-2";
            dup_opts.config.tcp = "127.0.0.1:" + std::to_string(port);
            dup_opts.config.public_scheme = "http";
            dup_opts.config.public_authority = dup_opts.config.tcp;
            dup_opts.config.routing.mode = "single";
            dup_opts.config.routing.single_app = "orders";
            dup_opts.routing = routing;
            workerlet::host::ManagedListener dup_listener(std::move(dup_opts));
            std::string dup_err;
            require(!dup_listener.start(&dup_err),
                    "duplicate ManagedListener unexpectedly bound the same Windows port");

            // 2. Raw local socket requesting SO_REUSEADDR must also be blocked.
            const SOCKET hijacker = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            require(hijacker != INVALID_SOCKET, "cannot create hijacker probe socket");
            const BOOL reuse = TRUE;
            (void)setsockopt(hijacker, SOL_SOCKET, SO_REUSEADDR,
                             reinterpret_cast<const char*>(&reuse), sizeof(reuse));
            struct sockaddr_in sin = {};
            sin.sin_family = AF_INET;
            sin.sin_port = htons(port);
            sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            const int hijack_rc =
                bind(hijacker, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin));
            const int hijack_err = hijack_rc != 0 ? WSAGetLastError() : 0;
            closesocket(hijacker);
            require(hijack_rc != 0 && (hijack_err == WSAEACCES || hijack_err == WSAEADDRINUSE),
                    "SO_REUSEADDR hijacker bound a ManagedListener port (rc=" +
                        std::to_string(hijack_rc) + ", wsa=" + std::to_string(hijack_err) + ")");

            first_listener.request_stop();
            std::string stop_err;
            (void)first_listener.wait(&stop_err);
        }
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_global_authorization") {
        workerlet::host::AdminApiOptions options = authorized_options();
#if defined(_WIN32)
        options.authorization.allowed_user_sid = "S-1-5-18";
#else
        options.authorization.allowed_uid = static_cast<std::uint64_t>(geteuid()) + 1U;
        options.authorization.allowed_gid = std::nullopt;
#endif
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;
        const workerlet::host::AdminRequest requests[] = {
            request("POST", "/v1/deploy", "application/json",
                    "{\"app\":\"orders\",\"version\":\"v1\"}"),
            request("POST", "/v1/apps/orders/retire"),
            request("GET", "/v1/operations/op-deploy-1"),
            request("GET", "/v1/apps/orders"),
        };
        for (const workerlet::host::AdminRequest& value : requests) {
            require_json_response(dispatch(options, peer, value, &backend), 403,
                                  "unauthorized Admin endpoint");
        }
        require(backend.total_calls() == 0,
                "unauthorized Admin peer reached a coordinator callback");

#if defined(_WIN32)
        // WL-WM-P0-2: empty Windows SIDs must fail closed (never fall through to
        // POSIX uid == uid comparison where 0 == 0).
        {
            workerlet::host::AdminAuthorization empty_auth;
            workerlet::host::AdminPeerCredentials empty_peer;
            require(!workerlet::host::admin_peer_authorized(empty_auth, empty_peer),
                    "empty Windows Admin authorization and peer SID failed open");
            require(!workerlet::host::admin_peer_authorized(empty_auth, peer),
                    "empty Windows Admin allowed SID failed open");
            require(!workerlet::host::admin_peer_authorized(options.authorization, empty_peer),
                    "empty Windows Admin peer SID failed open");
        }
        options.authorization.allowed_user_sid = peer.user_sid;
        require(workerlet::host::admin_peer_authorized(options.authorization, peer),
                "configured Admin user SID did not authorize its peer");
#else
        // A configured management group is an OR authority, not a per-App
        // ACL: the same peer becomes authorized for every endpoint.
        options.authorization.allowed_gid = peer.gid;
        require(workerlet::host::admin_peer_authorized(options.authorization, peer),
                "configured Admin group did not authorize its peer");
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_four_endpoints") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;

        const workerlet::host::AdminResponse deployed =
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &backend);
        require_json_response(deployed, 202, "deploy endpoint");
        require(backend.deploy_calls == 1 && backend.last_application == "orders" &&
                    backend.last_version == "v1",
                "deploy endpoint changed App/Version dispatch");
        require(deployed.body.find("op-deploy-1") != std::string::npos &&
                    deployed.body.find("orders") != std::string::npos &&
                    deployed.body.find("v1") != std::string::npos,
                "deploy response omitted its operation identity");

        const workerlet::host::AdminResponse retired =
            dispatch(options, peer, request("POST", "/v1/apps/orders/retire"), &backend);
        require_json_response(retired, 202, "retire endpoint");
        require(backend.retire_calls == 1 && backend.last_application == "orders",
                "retire endpoint dispatched the wrong App");

        const workerlet::host::AdminResponse operation =
            dispatch(options, peer, request("GET", "/v1/operations/op-deploy-1"), &backend);
        require_json_response(operation, 200, "operation endpoint");
        require(backend.operation_calls == 1 && backend.last_operation == "op-deploy-1" &&
                    operation.body.find("op-deploy-1") != std::string::npos,
                "operation endpoint returned the wrong operation");

        const workerlet::host::AdminResponse app =
            dispatch(options, peer, request("GET", "/v1/apps/orders"), &backend);
        require_json_response(app, 200, "App endpoint");
        require(backend.app_calls == 1 && backend.last_application == "orders" &&
                    app.body.find("\"app\":\"orders\"") != std::string::npos,
                "App endpoint returned another App's state");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_request_limits") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;

        workerlet::host::AdminRequest large_header = request("GET", "/v1/apps/orders");
        large_header.header_bytes = options.max_header_bytes + 1;
        require_json_response(dispatch(options, peer, large_header, &backend), 431,
                              "oversized Admin header");
        require_json_response(dispatch(options, peer,
                                       request("POST", "/v1/deploy", "application/json",
                                               std::string(options.max_body_bytes + 1, 'x')),
                                       &backend),
                              413, "oversized Admin body");
        require_json_response(
            dispatch(options, peer, request("POST", "/v1/deploy", "text/plain", "{}"), &backend),
            415, "wrong Admin content type");
        require_json_response(
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json; charset=iso-8859-1",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &backend),
            415, "non-UTF-8 Admin JSON charset");
        require_json_response(dispatch(options, peer,
                                       request("POST", "/v1/deploy", "application/json;",
                                               "{\"app\":\"orders\",\"version\":\"v1\"}"),
                                       &backend),
                              415, "malformed Admin content type parameter");
        require_json_response(
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json; ext=\"unterminated",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &backend),
            415, "unterminated quoted Admin content type parameter");
        require(backend.total_calls() == 0,
                "bounded Admin rejection reached a coordinator callback");

        require_json_response(
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json; charset=utf-8",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &backend),
            202, "Admin JSON with charset=utf-8");
        require_json_response(dispatch(options, peer,
                                       request("POST", "/v1/deploy",
                                               "Application/JSON; ext=\"a;b\"; CHARSET=\"UTF-8\"",
                                               "{\"app\":\"orders\",\"version\":\"v2\"}"),
                                       &backend),
                              202, "Admin JSON with quoted extension and uppercase charset");
        require(backend.deploy_calls == 2,
                "valid parameterized application/json deploy requests did not reach backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_strict_requests_and_redaction") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;
        const std::string bad_bodies[] = {
            "{",
            "{\"app\":\"orders\",\"app\":\"other\",\"version\":\"v1\"}",
            "{\"app\":\"orders\",\"version\":\"v1\",\"mystery\":true}",
            "{\"app\":\"../orders\",\"version\":\"v1\"}",
            "{\"app\":\"orders\",\"version\":\"../v1\"}",
        };
        for (const std::string& body : bad_bodies) {
            require_json_response(dispatch(options, peer,
                                           request("POST", "/v1/deploy", "application/json", body),
                                           &backend),
                                  400, "strict deploy request");
        }
        require_json_response(
            dispatch(options, peer, request("GET", "/v1/apps/orders", {}, "not-empty"), &backend),
            400, "GET request body");
        require(backend.total_calls() == 0,
                "malformed Admin request reached a coordinator callback");

        const std::string canary = "secret-canary-and-bundle-bytes-must-not-reach-admin";
        backend.fail_deploy = true;
        backend.sensitive_error = canary;
        const workerlet::host::AdminResponse failed =
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &backend);
        require(failed.status >= 400 && failed.status <= 599,
                "failed coordinator operation returned success");
        require(failed.body.find(canary) == std::string::npos,
                "Admin response leaked an internal/secret error");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_identifier_grammar") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;
        const std::string bad_deploy_bodies[] = {
            "{\"app\":\"Orders\",\"version\":\"v1\"}",
            "{\"app\":\"oRders\",\"version\":\"v1\"}",
            "{\"app\":\"orders?debug\",\"version\":\"v1\"}",
            "{\"app\":\"orders\\\\other\",\"version\":\"v1\"}",
            "{\"app\":\"orders\\u0000other\",\"version\":\"v1\"}",
            "{\"app\":\"" + std::string(64, 'a') + "\",\"version\":\"v1\"}",
            "{\"app\":\"orders\",\"version\":\"v1?debug\"}",
            "{\"app\":\"orders\",\"version\":\"" + std::string(129, 'v') + "\"}",
        };
        for (const std::string& body : bad_deploy_bodies) {
            require_json_response(dispatch(options, peer,
                                           request("POST", "/v1/deploy", "application/json", body),
                                           &backend),
                                  400, "invalid Admin App/Version ID");
        }
        const std::string bad_targets[] = {
            "/v1/apps/Orders",
            "/v1/apps/orders%2fother",
            "/v1/apps/" + std::string(64, 'a'),
            "/v1/operations/op.bad",
            "/v1/operations/" + std::string(65, 'a'),
        };
        for (const std::string& target : bad_targets) {
            require_json_response(dispatch(options, peer, request("GET", target), &backend), 400,
                                  "invalid Admin path identifier");
        }
        require(backend.total_calls() == 0,
                "invalid Admin identifier reached a coordinator callback");

        const std::string bad_tenant_bodies[] = {
            "{\"app\":\"orders\",\"version\":\"v1\",\"tenant\":\"Bad_Tenant\"}",
            "{\"app\":\"orders\",\"version\":\"v1\",\"tenant\":\"\"}",
            "{\"app\":\"orders\",\"version\":\"v1\",\"tenant\":123}",
            "{\"app\":\"orders\",\"version\":\"v1\",\"tenant\":\"a\\u0000b\"}",
        };
        for (const std::string& body : bad_tenant_bodies) {
            require_json_response(dispatch(options, peer,
                                           request("POST", "/v1/deploy", "application/json", body),
                                           &backend),
                                  400, "invalid Admin Tenant ID");
        }
        require(backend.total_calls() == 0,
                "invalid Admin Tenant ID reached a coordinator callback");

        FakeAdminBackend bad_status_tenant_backend;
        bad_status_tenant_backend.app_status_override = workerlet::host::AppStatus{
            .active = true,
            .app = "orders",
            .tenant = "Bad_Tenant",
            .version = "v1",
            .generation = "sha256:" + std::string(64, 'a'),
        };
        require_json_response(
            dispatch(options, peer, request("GET", "/v1/apps/orders"), &bad_status_tenant_backend),
            500, "invalid backend App status tenant");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_backend_output_validation") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        const std::string canary = "secret-canary-from-invalid-backend-output";

        FakeAdminBackend deploy_backend;
        deploy_backend.deploy_operation_id = canary + ".invalid";
        const workerlet::host::AdminResponse deploy =
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &deploy_backend);
        require_json_response(deploy, 500, "invalid backend operation ID");
        require(deploy.body.find(canary) == std::string::npos,
                "Admin API reflected an invalid backend operation ID");

        FakeAdminBackend operation_backend;
        operation_backend.operation_status_version = canary + "?invalid";
        const workerlet::host::AdminResponse operation = dispatch(
            options, peer, request("GET", "/v1/operations/op-deploy-1"), &operation_backend);
        require_json_response(operation, 500, "invalid backend operation status");
        require(operation.body.find(canary) == std::string::npos,
                "Admin API reflected invalid operation status data");

        FakeAdminBackend app_backend;
        app_backend.app_status_override = workerlet::host::AppStatus{
            .active = true,
            .app = "payments",
            .version = "v1",
            .generation = "sha256:" + std::string(64, 'a'),
        };
        require_json_response(
            dispatch(options, peer, request("GET", "/v1/apps/orders"), &app_backend), 500,
            "mismatched backend App status");

        FakeAdminBackend app_version_backend;
        app_version_backend.app_status_override = workerlet::host::AppStatus{
            .active = true,
            .app = "orders",
            .version = canary + "?invalid",
            .generation = "sha256:" + std::string(64, 'a'),
        };
        const workerlet::host::AdminResponse app_version =
            dispatch(options, peer, request("GET", "/v1/apps/orders"), &app_version_backend);
        require_json_response(app_version, 500, "invalid backend App version");
        require(app_version.body.find(canary) == std::string::npos,
                "Admin API reflected an invalid App status version");

        const workerlet::host::AppStatus bad_diagnostic_statuses[] = {
            {.active = false, .app = "orders", .evictions = {{"bogus_" + canary, 1}}},
            {.active = false, .app = "orders", .evictions = {{"global_lru", 0}}},
            {.active = false, .app = "orders", .last_eviction_reason = canary},
            {.active = false, .app = "orders", .rejections = {{"bogus_" + canary, 1}}},
            {.active = false, .app = "orders", .rejections = {{"tenant_hard_memory", 0}}},
            {.active = false, .app = "orders", .last_rejection_reason = canary},
        };
        for (const workerlet::host::AppStatus& bad_status : bad_diagnostic_statuses) {
            FakeAdminBackend bad_diag;
            bad_diag.app_status_override = bad_status;
            const workerlet::host::AdminResponse resp =
                dispatch(options, peer, request("GET", "/v1/apps/orders"), &bad_diag);
            require_json_response(resp, 500, "invalid backend App pool diagnostics");
            require(resp.body.find(canary) == std::string::npos,
                    "Admin API reflected invalid App pool diagnostics canary");
        }
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_submission_status") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;
        const workerlet::host::AdminResponse response =
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json",
                             "{\"app\":\"orders\",\"version\":\"v1\"}"),
                     &backend);
        require_json_response(response, 202, "Admin deployment submission");
        require(response.body.find("\"status\":\"active\"") != std::string::npos,
                "Admin deployment response omitted its submitted status");
        require(backend.last_tenant == "orders",
                "omitted tenant did not default to application ID");

        const workerlet::host::AdminResponse tenanted =
            dispatch(options, peer,
                     request("POST", "/v1/deploy", "application/json",
                             "{\"app\":\"orders\",\"version\":\"v2\",\"tenant\":\"vip-acme\"}"),
                     &backend);
        require_json_response(tenanted, 202, "Admin tenanted deployment submission");
        require(backend.last_tenant == "vip-acme", "explicit deploy tenant did not reach backend");

        backend.app_status_override = workerlet::host::AppStatus{
            .active = true,
            .app = "orders",
            .tenant = "vip-acme",
            .version = "v2",
            .generation = "sha256:" + std::string(64, 'b'),
            .evictions = {{"tenant_overshare", 2}},
            .last_eviction_reason = "tenant_overshare",
            .rejections = {{"tenant_hard_memory", 1}},
            .last_rejection_reason = "tenant_hard_memory",
        };
        const workerlet::host::AdminResponse app_status =
            dispatch(options, peer, request("GET", "/v1/apps/orders"), &backend);
        require_json_response(app_status, 200, "tenanted App status with pool diagnostics");
        require(app_status.body.find("\"tenant\":\"vip-acme\"") != std::string::npos &&
                    app_status.body.find("\"evictions\":{\"tenant_overshare\":2}") !=
                        std::string::npos &&
                    app_status.body.find("\"lastEvictionReason\":\"tenant_overshare\"") !=
                        std::string::npos &&
                    app_status.body.find("\"rejections\":{\"tenant_hard_memory\":1}") !=
                        std::string::npos &&
                    app_status.body.find("\"lastRejectionReason\":\"tenant_hard_memory\"") !=
                        std::string::npos,
                "tenanted App status dropped canonical pool diagnostic fields: " + app_status.body);
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_bodyless_routes_and_safe_status") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;
        require_json_response(
            dispatch(options, peer,
                     request("POST", "/v1/apps/orders/retire", "application/json", "{}"), &backend),
            400, "retire request body");
        require(backend.total_calls() == 0, "body-carrying retire reached the coordinator");

        const std::string canary = "secret-canary-must-not-cross-app-status-boundary";
        backend.app_status_override = workerlet::host::AppStatus{
            .active = false,
            .app = "orders",
            .generation = canary,
        };
        const workerlet::host::AdminResponse status =
            dispatch(options, peer, request("GET", "/v1/apps/orders"), &backend);
        require_json_response(status, 500, "unsafe App status document");
        require(status.body.find(canary) == std::string::npos,
                "Admin API reflected unsafe backend App status data");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_backend_exception_redacted") {
        const workerlet::host::AdminApiOptions options = authorized_options();
        const workerlet::host::AdminPeerCredentials peer = current_peer();
        FakeAdminBackend backend;
        const std::string canary = "secret-canary-from-throwing-admin-backend";
        backend.throw_deploy = true;
        backend.sensitive_error = canary;
        workerlet::host::AdminResponse response;
        try {
            response = dispatch(options, peer,
                                request("POST", "/v1/deploy", "application/json",
                                        "{\"app\":\"orders\",\"version\":\"v1\"}"),
                                &backend);
        } catch (...) {
            fail("Admin backend exception crossed the request boundary");
        }
        require_json_response(response, 500, "throwing Admin backend");
        require(response.body.find(canary) == std::string::npos,
                "Admin response reflected a backend exception");
        std::cout << "PASS" << std::endl;
        return 0;
    }

#if !defined(_WIN32)
    if (mode == "host_admin_socket_group") {
        const std::string directory = workerlet::test_fs::create_secure_temp_dir("wl-admg");
        require(!directory.empty(), "cannot create grouped Admin socket fixture");
        const std::string path = directory + "/admin.sock";
        workerlet::host::AdminSocketOptions options;
        options.path = path;
        options.mode = 0660;
        options.backlog = 4;
        const int group_count = getgroups(0, nullptr);
        require(group_count >= 0, "cannot enumerate Admin test groups");
        std::vector<gid_t> groups(static_cast<std::size_t>(group_count));
        if (group_count > 0) {
            require(getgroups(group_count, groups.data()) == group_count,
                    "cannot read Admin test groups");
        }
        gid_t expected_group = getegid();
        for (const gid_t group : groups) {
            if (group != getegid()) {
                expected_group = group;
                break;
            }
        }
        if (expected_group == getegid()) {
            workerlet::test_fs::remove_tree_best_effort(directory);
            std::cout << "PASS" << std::endl;
            return 0;
        }
        const bool has_group =
            configure_socket_group(&options, static_cast<std::uint64_t>(expected_group));
        if (!has_group) {
            workerlet::test_fs::remove_tree_best_effort(directory);
        }
        require(has_group, "Admin socket options do not expose the fixed management group");
        int listener = -1;
        std::string error;
        require(workerlet::host::open_admin_listener(options, &listener, &error),
                "cannot open grouped Admin listener: " + error);
        struct stat metadata = {};
        require(lstat(path.c_str(), &metadata) == 0 && S_ISSOCK(metadata.st_mode),
                "grouped Admin listener path is not a socket");
        const bool exact_identity = metadata.st_uid == geteuid() &&
                                    metadata.st_gid == expected_group &&
                                    (metadata.st_mode & 0777) == 0660;
        close(listener);
        require(unlink(path.c_str()) == 0, "cannot unlink grouped Admin socket fixture");
        workerlet::test_fs::remove_tree_best_effort(directory);
        require(exact_identity, "Admin listener did not apply its exact owner/group/mode");
        std::cout << "PASS" << std::endl;
        return 0;
    }
#endif

    if (mode == "host_admin_stale_socket_recovery") {
        const std::string directory = workerlet::test_fs::create_secure_temp_dir("wl-adms");
        require(!directory.empty(), "cannot create stale Admin socket fixture");
        const std::string path = directory + "/admin.sock";
        workerlet::host::AdminSocketOptions options;
        options.path = path;
        options.mode = 0600;
        options.backlog = 4;
        int first = -1;
        std::string error;
        require(workerlet::host::open_admin_listener(options, &first, &error),
                "cannot create initial Admin listener: " + error);
        workerlet::test_fs::close_fd(first); // crash residue: pathname remains, no live listener

        int replacement = -1;
        const bool recovered = workerlet::host::open_admin_listener(options, &replacement, &error);
        if (!recovered) {
            (void)workerlet::test_fs::unlink_path(path);
            workerlet::test_fs::remove_tree_best_effort(directory);
        }
        require(recovered, "Host-owned stale Admin socket was not recovered: " + error);

        // A second opener must recognize that replacement as live and must
        // neither steal nor unlink it.
        int competing = -1;
        require(!workerlet::host::open_admin_listener(options, &competing, &error),
                "active Admin listener was replaced as stale");
        require(competing == -1, "failed Admin listener unexpectedly returned an fd");
        require(workerlet::test_fs::is_socket_nofollow(path),
                "active Admin listener pathname was removed");
        const int client = workerlet::test_fs::connect_af_unix_client(path, 2000);
        require(client >= 0, "preserved Admin listener no longer accepts connections");
        workerlet::test_fs::close_fd(client);
        workerlet::test_fs::close_fd(replacement);
        require(workerlet::test_fs::unlink_path(path), "cannot unlink stale Admin socket fixture");
        workerlet::test_fs::remove_tree_best_effort(directory);
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_socket_path_fail_closed") {
        const std::string directory = workerlet::test_fs::create_secure_temp_dir("wl-admp");
        require(!directory.empty(), "cannot create Admin path fixture");
        const std::string path = directory + "/admin.sock";
#if defined(_WIN32)
        require(workerlet::test_fs::grant_win32_well_known_sid_on_path(
                    directory, WinAuthenticatedUserSid, FILE_GENERIC_READ | FILE_GENERIC_WRITE),
                "cannot make Admin parent intentionally insecure");
#else
        require(chmod(directory.c_str(), 0777) == 0,
                "cannot make Admin parent intentionally insecure");
#endif
        workerlet::host::AdminSocketOptions options;
        options.path = path;
        options.mode = 0600;
        int listener = -1;
        std::string error;
        const bool insecure_opened =
            workerlet::host::open_admin_listener(options, &listener, &error);
        if (listener >= 0) {
            workerlet::test_fs::close_fd(listener);
        }
        (void)workerlet::test_fs::unlink_path(path);
#if defined(_WIN32)
        require(workerlet::test_fs::apply_win32_owner_only_dacl_on_path(directory),
                "cannot restore Admin parent fixture DACL");
#else
        require(chmod(directory.c_str(), 0700) == 0, "cannot restore Admin parent fixture mode");
#endif
        if (insecure_opened) {
            workerlet::test_fs::remove_tree_best_effort(directory);
        }
        require(!insecure_opened, "Admin listener accepted an insecure parent directory");

        require(workerlet::test_fs::write_file_owner_only(path, "collision"),
                "cannot create Admin collision fixture");
        listener = -1;
        require(!workerlet::host::open_admin_listener(options, &listener, &error),
                "Admin listener replaced a non-socket pathname");
        require(workerlet::test_fs::is_regular_file_nofollow(path),
                "Admin listener removed or changed a collision file");
        require(workerlet::test_fs::unlink_path(path), "cannot remove Admin collision fixture");
        workerlet::test_fs::remove_tree_best_effort(directory);
        std::cout << "PASS" << std::endl;
        return 0;
    }

    fail("unknown Admin API test mode: " + mode);
#endif
}
