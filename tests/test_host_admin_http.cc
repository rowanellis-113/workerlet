// Frozen M1D Unix Admin HTTP integration RED suite (Linux, macOS, Windows).
//
// Sends real HTTP/1 bytes over a connected AF_UNIX stream. The server boundary
// must accept one connection, bind authorization to kernel peer credentials
// before reading attacker-controlled bytes, use Boost.Beast framing authority,
// enforce wire-level limits/timeouts, serialize one bounded JSON response,
// close the accepted connection, and leave the listener owned by the caller.

#include "host_win32_test_fs.h"

#if __has_include("host/admin_http.h")
#include "host/admin_http.h"
#define WORKERLET_HAS_ADMIN_HTTP 1
#else
#define WORKERLET_HAS_ADMIN_HTTP 0
#endif

#include "host/admin_api.h"
#include "host/metrics.h"
#include "host/structured_log.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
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

#if !defined(_WIN32)
volatile sig_atomic_t sigpipe_count = 0;

void record_sigpipe(int) { sigpipe_count = 1; }
#endif

#if WORKERLET_HAS_ADMIN_HTTP

class FakeAdminBackend final : public workerlet::host::AdminBackend {
  public:
    workerlet::host::DeployOutcome deploy(const std::string& application,
                                          const std::string& version,
                                          workerlet::host::OperationStatus* status) override {
        ++deploy_calls;
        last_application = application;
        last_version = version;
        workerlet::host::DeployOutcome outcome;
        outcome.ok = true;
        outcome.operation_id = operation_id_override.empty() ? "op-http-1" : operation_id_override;
        status->operation_id = outcome.operation_id;
        status->version = version;
        status->state = workerlet::host::OperationState::kWarming;
        return outcome;
    }

    workerlet::host::DeployOutcome retire(const std::string& application,
                                          workerlet::host::OperationStatus* status) override {
        (void)application;
        (void)status;
        ++other_calls;
        return {};
    }

    workerlet::host::OperationStatus operation_status(const std::string& operation_id) override {
        (void)operation_id;
        ++other_calls;
        return {};
    }

    workerlet::host::AppStatus app_status(const std::string& application) override {
        ++other_calls;
        return {.active = false, .app = application};
    }

    int total_calls() const { return deploy_calls + other_calls; }

    int deploy_calls = 0;
    int other_calls = 0;
    std::string last_application;
    std::string last_version;
    std::string operation_id_override;
};

struct ListenerFixture {
    std::string directory;
    std::string path;
    int fd = -1;

    ListenerFixture() {
        directory = workerlet::test_fs::create_secure_temp_dir("wl-ah");
        require(!directory.empty(), "cannot create Admin HTTP fixture directory");
        path = directory + "/admin.sock";
        workerlet::host::AdminSocketOptions socket_options;
        socket_options.path = path;
        socket_options.mode = 0600;
        socket_options.backlog = 4;
        std::string error;
        require(workerlet::host::open_admin_listener(socket_options, &fd, &error),
                "cannot open Admin HTTP fixture listener: " + error);
    }

    ~ListenerFixture() {
        if (fd >= 0) {
            workerlet::test_fs::close_fd(fd);
        }
        if (!path.empty()) {
            (void)workerlet::test_fs::unlink_path(path);
        }
        workerlet::test_fs::remove_tree_best_effort(directory);
    }
};

workerlet::host::AdminHttpOptions http_options() {
    workerlet::host::AdminHttpOptions options;
#if defined(_WIN32)
    require(workerlet::test_fs::query_current_user_sid(&options.api.authorization.allowed_user_sid),
            "cannot query current Windows user SID");
#else
    options.api.authorization.allowed_uid = static_cast<std::uint64_t>(geteuid());
#endif
    options.api.max_header_bytes = 1024;
    options.api.max_body_bytes = 1024;
    options.header_timeout_ms = 1000;
    options.body_timeout_ms = 1000;
    options.write_timeout_ms = 1000;
    return options;
}

int connect_client(const std::string& path) {
    const int fd = workerlet::test_fs::connect_af_unix_client(path, 2000);
    require(fd >= 0, "cannot connect Admin HTTP client");
    return fd;
}

void send_all(int fd, const std::string& bytes) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const ssize_t count =
            workerlet::win32::send_fd(fd, bytes.data() + offset, bytes.size() - offset, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        require(count > 0, "cannot send Admin HTTP request");
        offset += static_cast<std::size_t>(count);
    }
}

std::string receive_to_eof(int fd) {
    std::string bytes;
    char buffer[4096];
    for (;;) {
        const ssize_t count = workerlet::win32::recv_fd(fd, buffer, sizeof(buffer), 0);
        if (count > 0) {
            bytes.append(buffer, static_cast<std::size_t>(count));
            require(bytes.size() <= 64U * 1024U, "Admin HTTP response exceeded the test ceiling");
            continue;
        }
        if (count == 0) {
            return bytes;
        }
        if (errno == EINTR) {
            continue;
        }
        fail("Admin HTTP server did not close its response promptly");
    }
}

unsigned response_status(const std::string& response) {
    const std::string prefix = "HTTP/1.1 ";
    require(response.compare(0, prefix.size(), prefix) == 0, "Admin HTTP response is not HTTP/1.1");
    require(response.size() >= prefix.size() + 3, "Admin HTTP response has no status code");
    return static_cast<unsigned>((response[prefix.size()] - '0') * 100 +
                                 (response[prefix.size() + 1] - '0') * 10 +
                                 (response[prefix.size() + 2] - '0'));
}

std::string response_body(const std::string& response) {
    const std::size_t delimiter = response.find("\r\n\r\n");
    require(delimiter != std::string::npos, "Admin HTTP response omitted its header terminator");
    return response.substr(delimiter + 4);
}

std::string exchange(const workerlet::host::AdminHttpOptions& options, FakeAdminBackend* backend,
                     const std::string& request_bytes, bool shutdown_request = true) {
    ListenerFixture listener;
    bool served = false;
    std::string server_error;
    std::thread server([&]() {
        served = workerlet::host::serve_one_admin_http_connection(listener.fd, options, backend,
                                                                  &server_error);
    });
    const int client = connect_client(listener.path);
    if (!request_bytes.empty()) {
        send_all(client, request_bytes);
    }
    if (shutdown_request) {
        require(workerlet::test_fs::shutdown_write_fd(client) == 0,
                "cannot finish Admin HTTP request stream");
    }
    const std::string response = receive_to_eof(client);
    workerlet::test_fs::close_fd(client);
    server.join();
    require(served, "Admin HTTP connection failed: " + server_error);
    return response;
}

std::string drip_exchange(const workerlet::host::AdminHttpOptions& options,
                          FakeAdminBackend* backend, const std::string& prefix,
                          const std::string& drip_bytes,
                          std::chrono::steady_clock::duration* elapsed) {
    ListenerFixture listener;
    bool served = false;
    std::string server_error;
    std::thread server([&]() {
        served = workerlet::host::serve_one_admin_http_connection(listener.fd, options, backend,
                                                                  &server_error);
    });
    const int client = connect_client(listener.path);
    if (!prefix.empty()) {
        send_all(client, prefix);
    }
    const auto started = std::chrono::steady_clock::now();
    for (const char byte : drip_bytes) {
        workerlet_pollfd pfd = {};
        pfd.fd = client;
        pfd.events = POLLIN;
        if (workerlet::win32::workerlet_poll(&pfd, 1, 0) > 0) {
            break;
        }
#if defined(MSG_NOSIGNAL)
        const ssize_t count = workerlet::win32::send_fd(client, &byte, 1, MSG_NOSIGNAL);
#else
        const ssize_t count = workerlet::win32::send_fd(client, &byte, 1, 0);
#endif
        if (count != 1) {
            break;
        }
        workerlet_pollfd wait_pfd = {};
        wait_pfd.fd = client;
        wait_pfd.events = POLLIN;
        if (workerlet::win32::workerlet_poll(&wait_pfd, 1, 40) > 0) {
            break;
        }
    }
    const std::string response = receive_to_eof(client);
    *elapsed = std::chrono::steady_clock::now() - started;
    workerlet::test_fs::close_fd(client);
    server.join();
    require(served, "Admin HTTP drip connection failed: " + server_error);
    return response;
}

std::string fragmented_exchange(const workerlet::host::AdminHttpOptions& options,
                                FakeAdminBackend* backend,
                                const std::vector<std::string>& fragments,
                                bool allow_early_response = false) {
    int sockets[2] = {-1, -1};
    require(workerlet::test_fs::create_af_unix_connected_pair(sockets),
            "cannot create fragmented Admin HTTP AF_UNIX fixture");
    require(workerlet::win32::setsockopt_recv_timeout_fd(sockets[1], 2000) == 0,
            "cannot bound fragmented Admin HTTP receive");
    std::atomic<bool> finished{false};
    std::atomic<bool> sent{false};
    bool served = false;
    std::string server_error;
    std::thread server([&]() {
        served = workerlet::host::serve_accepted_admin_http_connection(sockets[0], options, backend,
                                                                       &server_error);
        finished.store(true);
        while (!sent.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(workerlet::test_fs::drain_socket_nonblocking(sockets[0]),
                "cannot finish fragmented Admin HTTP fixture");
        workerlet::test_fs::close_fd(sockets[0]);
    });
    std::size_t fragments_sent = 0;
    for (const auto& fragment : fragments) {
        send_all(sockets[1], fragment);
        ++fragments_sent;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        for (;;) {
            int available = -1;
            require(workerlet::test_fs::socket_fionread(sockets[0], &available),
                    "cannot observe Admin HTTP fragment consumption");
            if (available == 0 || finished.load()) {
                break;
            }
            require(std::chrono::steady_clock::now() < deadline,
                    "Admin HTTP fragment was not consumed");
            std::this_thread::yield();
        }
        if (finished.load()) {
            break;
        }
    }
    require(allow_early_response || fragments_sent == fragments.size(),
            "Admin HTTP accepted a request before all fragments were sent");
    require(workerlet::test_fs::shutdown_write_fd(sockets[1]) == 0,
            "cannot finish fragmented Admin HTTP request");
    sent.store(true);
    const std::string response = receive_to_eof(sockets[1]);
    workerlet::test_fs::close_fd(sockets[1]);
    server.join();
    require(served, "fragmented Admin HTTP connection failed: " + server_error);
    return response;
}

std::vector<std::string> byte_fragments(const std::string& bytes) {
    std::vector<std::string> fragments;
    for (const char byte : bytes) {
        fragments.emplace_back(1, byte);
    }
    return fragments;
}

void require_json_http_response(const std::string& response, unsigned status) {
    const unsigned actual_status = response_status(response);
    require(actual_status == status, "Admin HTTP response expected status " +
                                         std::to_string(status) + ", got " +
                                         std::to_string(actual_status));
    require(response.find("\r\nContent-Type: application/json\r\n") != std::string::npos,
            "Admin HTTP response omitted its JSON content type");
    require(response.find("\r\nConnection: close\r\n") != std::string::npos,
            "Admin HTTP connection was not explicitly closed");
    const std::string body = response_body(response);
    require(!body.empty() && body.front() == '{' && body.back() == '}',
            "Admin HTTP body is not one JSON object");
    const std::string length_header = "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    require(response.find(length_header) != std::string::npos,
            "Admin HTTP Content-Length does not match its body");
}

#endif

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    require(workerlet::win32::ensure_winsock(), "cannot initialize Winsock");
    workerlet::win32::set_binary_file_defaults();
#endif
    require(argc == 2, "expected one Admin HTTP test mode");
    const std::string mode = argv[1];

#if !WORKERLET_HAS_ADMIN_HTTP
    fail("Unix Admin HTTP transport is not implemented: " + mode);
#else
    if (mode == "host_admin_http_authorized_round_trip") {
        FakeAdminBackend backend;
        const std::string body = "{\"app\":\"orders\",\"version\":\"v1\"}";
        const std::string request = "POST /v1/deploy HTTP/1.1\r\n"
                                    "Host: localhost\r\n"
                                    "Content-Type: application/json\r\n"
                                    "Content-Length: " +
                                    std::to_string(body.size()) + "\r\n\r\n" + body;
        const std::string response = exchange(http_options(), &backend, request);
        require_json_http_response(response, 202);
        require(response.rfind("HTTP/1.1 202 Accepted\r\n", 0) == 0,
                "Admin HTTP response did not emit standard HTTP reason phrase");
        require(backend.deploy_calls == 1 && backend.last_application == "orders" &&
                    backend.last_version == "v1",
                "Admin HTTP changed deploy dispatch");
        require(response_body(response).find("op-http-1") != std::string::npos,
                "Admin HTTP response omitted operation identity");

        const std::string charset_request = "POST /v1/deploy HTTP/1.1\r\n"
                                            "Host: localhost\r\n"
                                            "Content-Type: application/json; charset=utf-8\r\n"
                                            "Content-Length: " +
                                            std::to_string(body.size()) + "\r\n\r\n" + body;
        const std::string charset_response = exchange(http_options(), &backend, charset_request);
        require_json_http_response(charset_response, 202);
        require(backend.deploy_calls == 2,
                "Admin HTTP rejected application/json; charset=utf-8 deploy");

        workerlet::host::MetricsRegistry metrics;
        workerlet::host::AdminHttpOptions metrics_options = http_options();
        metrics_options.api.metrics = &metrics;
        const std::string metrics_request = "GET /metrics HTTP/1.1\r\n"
                                            "Host: localhost\r\n\r\n";
        const std::string metrics_response = exchange(metrics_options, &backend, metrics_request);
        require(response_status(metrics_response) == 200,
                "Admin HTTP /metrics did not return 200 OK");
        require(metrics_response.find(
                    "\r\nContent-Type: text/plain; version=0.0.4; charset=utf-8\r\n") !=
                    std::string::npos,
                "Admin HTTP /metrics did not preserve Prometheus text/plain Content-Type: " +
                    metrics_response);
        require(metrics_response.find("\r\nContent-Type: application/json\r\n") ==
                    std::string::npos,
                "Admin HTTP /metrics leaked application/json Content-Type");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_fragmented_headers") {
        FakeAdminBackend backend;
        const std::string body = "{\"app\":\"orders\",\"version\":\"v1\"}";
        const std::string request = "POST /v1/deploy HTTP/1.1\r\nHost: localhost\r\n"
                                    "Content-Type: application/json\r\nContent-Length: " +
                                    std::to_string(body.size()) + "\r\n\r\n" + body;
        require_json_http_response(
            fragmented_exchange(http_options(), &backend, byte_fragments(request)), 202);
        require(backend.deploy_calls == 1 && backend.last_application == "orders" &&
                    backend.last_version == "v1",
                "fragmented Admin request changed deploy dispatch");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_chunked_requests") {
        const std::string body = "{\"app\":\"orders\",\"version\":\"v1\"}";
        require(body.size() == 31, "chunk fixture length changed");
        const std::string request =
            "POST /v1/deploy HTTP/1.1\r\nHost: localhost\r\n"
            "Content-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n"
            "10;part=first\r\n" +
            body.substr(0, 16) + "\r\nf\r\n" + body.substr(16) + "\r\n0\r\nX-End: yes\r\n\r\n";
        for (const bool fragmented : {false, true}) {
            FakeAdminBackend backend;
            const auto fragments =
                fragmented ? byte_fragments(request) : std::vector<std::string>{request};
            require_json_http_response(fragmented_exchange(http_options(), &backend, fragments),
                                       202);
            require(backend.deploy_calls == 1 && backend.last_application == "orders" &&
                        backend.last_version == "v1",
                    "chunked Admin request changed deploy dispatch");
        }
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_chunked_errors") {
        const std::string header =
            "POST /v1/deploy HTTP/1.1\r\nHost: localhost\r\n"
            "Content-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n";
        for (const bool fragmented : {false, true}) {
            for (const auto& body : {std::string("Z\r\n"), std::string("1\r\nx!\r\n0\r\n\r\n")}) {
                FakeAdminBackend backend;
                const auto fragments = fragmented ? byte_fragments(header + body)
                                                  : std::vector<std::string>{header + body};
                require_json_http_response(
                    fragmented_exchange(http_options(), &backend, fragments, true), 400);
                require(backend.total_calls() == 0,
                        "invalid chunked Admin request reached the backend");
            }
        }
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_fragmented_limits") {
        auto options = http_options();
        options.api.max_header_bytes = 128;
        options.api.max_body_bytes = 32;
        FakeAdminBackend backend;
        const std::string header =
            "GET /v1/apps/orders HTTP/1.1\r\nX-Pad: " + std::string(160, 'x') + "\r\n\r\n";
        require_json_http_response(
            fragmented_exchange(options, &backend, byte_fragments(header), true), 431);
        const std::string chunked =
            "POST /v1/deploy HTTP/1.1\r\n"
            "Content-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n"
            "10\r\n" +
            std::string(16, 'x') + "\r\n11\r\n" + std::string(17, 'x') + "\r\n0\r\n\r\n";
        require_json_http_response(
            fragmented_exchange(options, &backend, byte_fragments(chunked), true), 413);
        require(backend.total_calls() == 0, "fragmented Admin limit reached the backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_buffer_boundaries") {
        auto options = http_options();
        options.api.max_header_bytes = 8192;
        options.api.max_body_bytes = 8192;
        const std::string body = "{\"app\":\"orders\",\"version\":\"v1\"}";
        const std::string header =
            "POST /v1/deploy HTTP/1.1\r\nHost: localhost\r\nX-Pad: " + std::string(5000, 'x') +
            "\r\nContent-Type: application/json\r\nContent-Length: 8192\r\n\r\n";
        const std::string request =
            header + body + std::string(options.api.max_body_bytes - body.size(), ' ');
        std::vector<std::string> fragments;
        for (std::size_t offset = 0; offset < request.size(); offset += 997) {
            fragments.push_back(request.substr(offset, 997));
        }
        FakeAdminBackend backend;
        require_json_http_response(fragmented_exchange(options, &backend, fragments), 202);
        require(backend.deploy_calls == 1 && backend.last_application == "orders" &&
                    backend.last_version == "v1",
                "Admin buffer boundary changed deploy dispatch");

        const std::string chunk_header =
            "POST /v1/deploy HTTP/1.1\r\n"
            "Content-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n";
        fragments = {chunk_header, "1;pad="};
        for (unsigned index = 0; index < 7; ++index) {
            fragments.push_back(std::string(512, 'x'));
        }
        fragments.push_back(std::string(4096 - 6 - 7 * 512, 'x'));
        FakeAdminBackend rejected;
        require_json_http_response(fragmented_exchange(http_options(), &rejected, fragments, true),
                                   400);
        require(rejected.total_calls() == 0, "oversized Admin chunk metadata reached the backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_peer_rejected_before_read") {
        workerlet::host::AdminHttpOptions options = http_options();
#if defined(_WIN32)
        options.api.authorization.allowed_user_sid = "S-1-5-18";
#else
        options.api.authorization.allowed_uid = static_cast<std::uint64_t>(geteuid()) + 1U;
        options.api.authorization.allowed_gid = std::nullopt;
#endif
        std::vector<std::string> log_lines;
        workerlet::host::StructuredLog log(
            [&](const std::string& line) { log_lines.push_back(line); });
        options.api.log = &log;
        FakeAdminBackend backend;
        const std::string response = exchange(options, &backend, {}, false);
        log.flush();
        require_json_http_response(response, 403);
        require(backend.total_calls() == 0, "unauthorized Admin HTTP peer reached the backend");
        bool saw_admin_auth_forbidden = false;
        for (const std::string& line : log_lines) {
            if (line.find("\"event\":\"admin_auth\"") != std::string::npos &&
                line.find("\"result\":\"forbidden\"") != std::string::npos) {
                saw_admin_auth_forbidden = true;
                break;
            }
        }
        require(saw_admin_auth_forbidden,
                "unauthorized Admin HTTP peer did not emit control-plane admin_auth audit log");

        ListenerFixture cloexec_listener;
        int accepted_fd = -1;
        std::thread acceptor(
            [&]() { accepted_fd = workerlet::host::accept_admin_connection(cloexec_listener.fd); });
        const int probe_client = connect_client(cloexec_listener.path);
        acceptor.join();
        workerlet::test_fs::close_fd(probe_client);
        require(accepted_fd >= 0, "accept_admin_connection failed on valid AF_UNIX socket");
#if defined(_WIN32)
        DWORD handle_flags = 0;
        const bool info_ok =
            GetHandleInformation(reinterpret_cast<HANDLE>(_get_osfhandle(accepted_fd)),
                                 &handle_flags) != 0;
        workerlet::test_fs::close_fd(accepted_fd);
        require(info_ok && (handle_flags & HANDLE_FLAG_INHERIT) == 0,
                "accept_admin_connection left accepted handle inheritable");
#else
        const int fd_flags = fcntl(accepted_fd, F_GETFD);
        close(accepted_fd);
        require(fd_flags >= 0 && (fd_flags & FD_CLOEXEC) != 0,
                "accept_admin_connection did not set FD_CLOEXEC on accepted fd");
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_framing_limits") {
        workerlet::host::AdminHttpOptions options = http_options();
        options.api.max_header_bytes = 128;
        options.api.max_body_bytes = 32;
        FakeAdminBackend backend;
        const std::string large_header =
            "GET /v1/apps/orders HTTP/1.1\r\nHost: localhost\r\nX-Pad: " + std::string(160, 'x') +
            "\r\n\r\n";
        require_json_http_response(exchange(options, &backend, large_header), 431);
        const std::string declared_large_body = "POST /v1/deploy HTTP/1.1\r\n"
                                                "Host: localhost\r\n"
                                                "Content-Type: application/json\r\n"
                                                "Content-Length: 4096\r\n\r\n";
        require_json_http_response(exchange(options, &backend, declared_large_body), 413);
        require(backend.total_calls() == 0, "wire-level Admin limit reached the backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_smuggling_rejected") {
        FakeAdminBackend backend;
        const std::string request = "POST /v1/deploy HTTP/1.1\r\n"
                                    "Host: localhost\r\n"
                                    "Content-Type: application/json\r\n"
                                    "Content-Length: 2\r\n"
                                    "Transfer-Encoding: chunked\r\n\r\n"
                                    "0\r\n\r\n";
        require_json_http_response(exchange(http_options(), &backend, request), 400);
        require(backend.total_calls() == 0, "ambiguous Admin framing reached the backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_slow_header_timeout") {
        workerlet::host::AdminHttpOptions options = http_options();
        options.header_timeout_ms = 100;
        FakeAdminBackend backend;
        const auto started = std::chrono::steady_clock::now();
        const std::string response =
            exchange(options, &backend, "POST /v1/deploy HTTP/1.1\r\nHost: local", false);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        require_json_http_response(response, 408);
        require(elapsed < std::chrono::seconds(2),
                "slow Admin header was not bounded by its deadline");
        require(backend.total_calls() == 0, "partial Admin header reached the backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_slow_drip_deadlines") {
        workerlet::host::AdminHttpOptions options = http_options();
        options.header_timeout_ms = 100;
        options.body_timeout_ms = 100;
        FakeAdminBackend backend;

        std::chrono::steady_clock::duration header_elapsed = {};
        const std::string header_response = drip_exchange(options, &backend,
                                                          "GET /v1/apps/orders HTTP/1.1\r\n"
                                                          "Host: localhost\r\n"
                                                          "X-Drip: ",
                                                          std::string(20, 'x'), &header_elapsed);
        require_json_http_response(header_response, 408);
        require(header_elapsed < std::chrono::milliseconds(600),
                "Admin header deadline was reset by slow drip bytes");

        const std::string body_prefix = "POST /v1/deploy HTTP/1.1\r\n"
                                        "Host: localhost\r\n"
                                        "Content-Type: application/json\r\n"
                                        "Content-Length: 32\r\n\r\n";
        std::chrono::steady_clock::duration body_elapsed = {};
        const std::string body_response =
            drip_exchange(options, &backend, body_prefix, std::string(20, 'x'), &body_elapsed);
        require_json_http_response(body_response, 408);
        require(body_elapsed < std::chrono::milliseconds(600),
                "Admin body deadline was reset by slow drip bytes");
        require(backend.total_calls() == 0, "slow-drip Admin request reached the backend");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_accepted_fd_remains_caller_owned") {
        int sockets[2] = {-1, -1};
        require(workerlet::test_fs::create_af_unix_connected_pair(sockets),
                "cannot create accepted-fd ownership AF_UNIX fixture");
        FakeAdminBackend backend;
        bool served = false;
        std::string server_error;
        std::thread server([&]() {
            served = workerlet::host::serve_accepted_admin_http_connection(
                sockets[0], http_options(), &backend, &server_error);
        });
        const std::string body = "{\"app\":\"orders\",\"version\":\"v1\"}";
        const std::string request = "POST /v1/deploy HTTP/1.1\r\nHost: local\r\n"
                                    "Content-Type: application/json\r\nContent-Length: " +
                                    std::to_string(body.size()) + "\r\n\r\n" + body;
        send_all(sockets[1], request);
        require(workerlet::test_fs::shutdown_write_fd(sockets[1]) == 0,
                "cannot finish accepted-fd ownership request");
        server.join();
        require(served, "accepted-fd transport failed: " + server_error);
        require(workerlet::test_fs::is_fd_open(sockets[0]),
                "accepted-fd transport closed its caller-owned descriptor");
        workerlet::test_fs::close_fd(sockets[0]);
        workerlet::test_fs::close_fd(sockets[1]);
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_http_closed_peer_does_not_raise_sigpipe") {
        int sockets[2] = {-1, -1};
        require(workerlet::test_fs::create_af_unix_connected_pair(sockets),
                "cannot create Admin closed-peer AF_UNIX fixture");
        const std::string body = "{\"app\":\"orders\",\"version\":\"v1\"}";
        const std::string request = "POST /v1/deploy HTTP/1.1\r\nHost: local\r\n"
                                    "Content-Type: application/json\r\nContent-Length: " +
                                    std::to_string(body.size()) + "\r\n\r\n" + body;
        send_all(sockets[1], request);
        workerlet::test_fs::close_fd(sockets[1]);

#if !defined(_WIN32)
        struct sigaction action = {};
        action.sa_handler = record_sigpipe;
        sigemptyset(&action.sa_mask);
        struct sigaction previous = {};
        require(sigaction(SIGPIPE, &action, &previous) == 0,
                "cannot install Admin SIGPIPE observer");
        sigpipe_count = 0;
#endif
        FakeAdminBackend backend;
#if defined(_WIN32)
        // Winsock AF_UNIX can buffer a small (~170-byte) send() locally even
        // after the peer has closed; return a response larger than the kernel
        // socket buffer so write_all_bounded observes the closed-peer error.
        backend.operation_id_override.assign(256U * 1024U, 'x');
#endif
        std::string server_error;
        const bool served = workerlet::host::serve_accepted_admin_http_connection(
            sockets[0], http_options(), &backend, &server_error);
#if !defined(_WIN32)
        const sig_atomic_t observed = sigpipe_count;
        require(sigaction(SIGPIPE, &previous, nullptr) == 0,
                "cannot restore Admin SIGPIPE disposition");
#endif
        workerlet::test_fs::close_fd(sockets[0]);
        require(!served, "closed Admin peer unexpectedly accepted a response");
#if !defined(_WIN32)
        require(observed == 0, "closed Admin peer raised SIGPIPE in the Host");
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    fail("unknown Admin HTTP test mode: " + mode);
#endif
}
