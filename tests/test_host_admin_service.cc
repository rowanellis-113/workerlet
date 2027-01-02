// Frozen M1D long-lived Admin service RED suite (Linux, macOS, Windows).
//
// Freezes the owning layer: bind before start returns, serve multiple
// connections, interrupt both an idle accept and an accepted slow client,
// join within a bounded time, and remove only the socket inode that the
// service itself created.

#include "host_win32_test_fs.h"

#if __has_include("host/admin_service.h")
#include "host/admin_service.h"
#define WORKERLET_HAS_ADMIN_SERVICE 1
#else
#define WORKERLET_HAS_ADMIN_SERVICE 0
#endif

#include "host/admin_api.h"

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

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

#if WORKERLET_HAS_ADMIN_SERVICE

class CountingBackend final : public workerlet::host::AdminBackend {
  public:
    workerlet::host::DeployOutcome deploy(const std::string& application,
                                          const std::string& version,
                                          workerlet::host::OperationStatus* status) override {
        const int call = deploy_calls.fetch_add(1) + 1;
        workerlet::host::DeployOutcome outcome;
        outcome.ok = true;
        outcome.operation_id = "op-service-" + std::to_string(call);
        status->operation_id = outcome.operation_id;
        status->version = version;
        status->state = workerlet::host::OperationState::kWarming;
        last_application = application;
        return outcome;
    }

    workerlet::host::DeployOutcome retire(const std::string&,
                                          workerlet::host::OperationStatus*) override {
        return {};
    }

    workerlet::host::OperationStatus operation_status(const std::string&) override { return {}; }

    workerlet::host::AppStatus app_status(const std::string& application) override {
        return {.active = false, .app = application};
    }

    std::atomic<int> deploy_calls{0};
    std::string last_application;
};

struct ServiceFixture {
    std::string directory;
    std::string path;
    CountingBackend backend;
    workerlet::host::AdminServiceOptions options;
    workerlet::host::AdminService service;
    bool joined = false;

    ServiceFixture() : directory(), path(), options(), service(make_options(), &backend) {}

    ~ServiceFixture() {
        if (!joined) {
            service.request_stop();
            std::string ignored;
            (void)service.wait(&ignored);
        }
        (void)workerlet::test_fs::unlink_path(path);
        workerlet::test_fs::remove_tree_best_effort(directory);
    }

    workerlet::host::AdminServiceOptions make_options() {
        directory = workerlet::test_fs::create_secure_temp_dir("wl-as");
        require(!directory.empty(), "cannot create Admin service fixture directory");
        path = directory + "/admin.sock";
        options.socket.path = path;
        options.socket.mode = 0600;
        options.socket.backlog = 8;
#if defined(_WIN32)
        require(workerlet::test_fs::query_current_user_sid(
                    &options.http.api.authorization.allowed_user_sid),
                "cannot query current Windows user SID");
#else
        options.http.api.authorization.allowed_uid = static_cast<std::uint64_t>(geteuid());
#endif
        options.http.api.max_header_bytes = 1024;
        options.http.api.max_body_bytes = 1024;
        options.http.header_timeout_ms = 5000;
        options.http.body_timeout_ms = 5000;
        options.http.write_timeout_ms = 1000;
        return options;
    }

    void start() {
        std::string error;
        require(service.start(&error), "cannot start Admin service: " + error);
        require(workerlet::test_fs::is_socket_nofollow(path),
                "Admin service start returned before its socket was bound");
    }

    void stop_and_wait() {
        service.request_stop();
        std::string error;
        require(service.wait(&error), "Admin service did not stop cleanly: " + error);
        joined = true;
    }
};

int connect_client(const std::string& path) {
    const int fd = workerlet::test_fs::connect_af_unix_client(path, 2000);
    require(fd >= 0, "cannot connect to Admin service");
    return fd;
}

void write_all(int fd, const std::string& bytes) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
#if defined(MSG_NOSIGNAL)
        const ssize_t count = workerlet::win32::send_fd(fd, bytes.data() + offset,
                                                        bytes.size() - offset, MSG_NOSIGNAL);
#else
        const ssize_t count =
            workerlet::win32::send_fd(fd, bytes.data() + offset, bytes.size() - offset, 0);
#endif
        if (count < 0 && errno == EINTR) {
            continue;
        }
        require(count > 0, "cannot write Admin service request");
        offset += static_cast<std::size_t>(count);
    }
}

std::string read_to_close(int fd) {
    std::string response;
    char buffer[1024];
    for (;;) {
        const ssize_t count =
            workerlet::test_fs::recv_af_unix_eof_aware(fd, buffer, sizeof(buffer), 2000);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            fail("Admin service response timed out");
        }
        require(count >= 0, "cannot read Admin service response");
        if (count == 0) {
            return response;
        }
        response.append(buffer, static_cast<std::size_t>(count));
    }
}

std::string deploy_request(const std::string& version) {
    const std::string body = "{\"app\":\"orders\",\"version\":\"" + version + "\"}";
    return "POST /v1/deploy HTTP/1.1\r\nHost: local\r\n"
           "Content-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + body;
}

void round_trip(const std::string& path, const std::string& request) {
    const int client = connect_client(path);
    write_all(client, request);
    require(workerlet::test_fs::shutdown_write_fd(client) == 0,
            "cannot finish Admin service request");
    const std::string response = read_to_close(client);
    workerlet::test_fs::close_fd(client);
    require(response.rfind("HTTP/1.1 202 ", 0) == 0,
            "Admin service returned an unexpected response: " + response);
}

void run_start_stop_race_inner() {
    for (int round = 0; round < 50; ++round) {
        ServiceFixture fixture;
        std::thread racer([&]() {
            std::this_thread::sleep_for(std::chrono::microseconds((round % 5) * 100));
            fixture.service.request_stop();
        });
        std::string error;
        const bool started = fixture.service.start(&error);
        racer.join();
        fixture.service.request_stop();
        require(fixture.service.wait(&error),
                "start/stop race wedged Admin service wait: " + error);
        fixture.joined = true;
        require(!workerlet::test_fs::path_exists_nofollow(fixture.path),
                "start/stop race left the socket pathname behind");
        (void)started;
    }
}

void run_stop_burst_inner() {
    ServiceFixture fixture;
    fixture.start();
    for (std::size_t index = 0; index < 100000; ++index) {
        fixture.service.request_stop();
    }
    fixture.stop_and_wait();
}

void run_with_watchdog(const std::string& mode, unsigned timeout_seconds, const char* timeout_msg) {
#if defined(_WIN32)
    std::wstring exe_path;
    require(workerlet::win32::current_module_path_w(&exe_path), "cannot resolve current test exe");
    std::wstring wide_mode;
    require(workerlet::win32::utf8_to_wide(mode, &wide_mode), "cannot widen mode");
    std::wstring cmdline;
    workerlet::win32::append_windows_quoted_arg_w(&cmdline, exe_path);
    cmdline.push_back(L' ');
    workerlet::win32::append_windows_quoted_arg_w(&cmdline, wide_mode);
    cmdline.push_back(L' ');
    workerlet::win32::append_windows_quoted_arg_w(&cmdline, L"--watchdog-inner");

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    require(CreateProcessW(exe_path.c_str(), cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr,
                           nullptr, &si, &pi) != 0,
            "cannot spawn Windows watchdog child");
    CloseHandle(pi.hThread);
    const DWORD wait_rc = WaitForSingleObject(pi.hProcess, timeout_seconds * 1000U);
    if (wait_rc == WAIT_TIMEOUT) {
        (void)TerminateProcess(pi.hProcess, 1);
        (void)WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hProcess);
        fail(timeout_msg);
    }
    require(wait_rc == WAIT_OBJECT_0, "cannot wait for Windows watchdog child");
    DWORD exit_code = 1;
    require(GetExitCodeProcess(pi.hProcess, &exit_code) != 0 && exit_code == 0,
            "Admin service watchdog child failed (exit " + std::to_string(exit_code) + ")");
    CloseHandle(pi.hProcess);
#else
    const pid_t child = fork();
    require(child >= 0, "cannot fork Admin watchdog probe");
    if (child == 0) {
        if (mode == "host_admin_service_start_stop_race") {
            run_start_stop_race_inner();
        } else {
            run_stop_burst_inner();
        }
        _exit(0);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
    int status = 0;
    for (;;) {
        const pid_t waited = waitpid(child, &status, WNOHANG);
        require(waited >= 0, "cannot wait for Admin watchdog probe");
        if (waited == child) {
            require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                    "Admin service watchdog probe failed");
            return;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            (void)kill(child, SIGKILL);
            (void)waitpid(child, &status, 0);
            fail(timeout_msg);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
#endif
}

#endif

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    require(workerlet::win32::ensure_winsock(), "cannot initialize Winsock");
    workerlet::win32::set_binary_file_defaults();
#endif
    require(argc == 2 || (argc == 3 && std::strcmp(argv[2], "--watchdog-inner") == 0),
            "expected one Admin service test mode");
    const std::string mode = argv[1];
    const bool watchdog_inner = argc == 3;

#if !WORKERLET_HAS_ADMIN_SERVICE
    (void)watchdog_inner;
    fail("long-lived Admin service is not implemented: " + mode);
#else
    if (mode == "host_admin_service_multiple_connections") {
        ServiceFixture fixture;
        fixture.start();
        round_trip(fixture.path, deploy_request("v1"));
        round_trip(fixture.path, deploy_request("v2"));
        require(fixture.backend.deploy_calls.load() == 2,
                "Admin service stopped after its first connection");
        fixture.stop_and_wait();
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_idle_stop") {
        ServiceFixture fixture;
        fixture.start();
        const auto started = std::chrono::steady_clock::now();
        fixture.stop_and_wait();
        const auto elapsed = std::chrono::steady_clock::now() - started;
        require(elapsed < std::chrono::seconds(1),
                "Admin service did not interrupt its blocked accept");
        require(!workerlet::test_fs::path_exists_nofollow(fixture.path),
                "Admin service left its socket pathname after stop");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_slow_client_stop") {
        ServiceFixture fixture;
        fixture.start();
        const int client = connect_client(fixture.path);
        write_all(client, "POST /v1/deploy HTTP/1.1\r\nHost: local\r\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto started = std::chrono::steady_clock::now();
        fixture.stop_and_wait();
        const auto elapsed = std::chrono::steady_clock::now() - started;
        workerlet::test_fs::close_fd(client);
        require(elapsed < std::chrono::seconds(1),
                "Admin stop waited for a slow client's HTTP deadline");
        require(fixture.backend.deploy_calls.load() == 0,
                "partial Admin request reached the backend during stop");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_preserves_replaced_path") {
        ServiceFixture fixture;
        fixture.start();
#if defined(_WIN32)
        const std::string displaced = fixture.directory + "/displaced.sock";
        std::wstring wide_src;
        std::wstring wide_dst;
        require(workerlet::win32::utf8_to_wide(fixture.path, &wide_src) &&
                    workerlet::win32::utf8_to_wide(displaced, &wide_dst),
                "cannot widen Admin socket paths");
        require(MoveFileExW(wide_src.c_str(), wide_dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0,
                "cannot displace open Win32 AF_UNIX socket pathname");
#else
        require(unlink(fixture.path.c_str()) == 0, "cannot detach Admin service socket pathname");
#endif
        require(workerlet::test_fs::write_file_owner_only(fixture.path, "replacement"),
                "cannot install replacement Admin pathname");
        fixture.stop_and_wait();
        require(workerlet::test_fs::is_regular_file_nofollow(fixture.path),
                "Admin shutdown unlinked a pathname it did not create");
#if defined(_WIN32)
        (void)workerlet::test_fs::unlink_path(displaced);
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_double_start_rejected") {
        ServiceFixture fixture;
        fixture.start();
        std::string error;
        require(!fixture.service.start(&error), "Admin service accepted a duplicate start");
        require(!error.empty(), "duplicate start produced no error text");
        round_trip(fixture.path, deploy_request("v1"));
        require(fixture.backend.deploy_calls.load() == 1,
                "Admin service broke after a rejected duplicate start");
        fixture.stop_and_wait();
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_stop_before_start_rejected") {
        ServiceFixture fixture;
        fixture.service.request_stop();
        std::string error;
        require(!fixture.service.start(&error), "Admin service started after a prior stop request");
        require(!error.empty(), "stop-before-start produced no error text");
        require(!workerlet::test_fs::path_exists_nofollow(fixture.path),
                "stop-before-start left a socket pathname behind");
        fixture.service.request_stop();
        require(fixture.service.wait(&error),
                "stopped-before-start service did not wait cleanly: " + error);
        fixture.joined = true;
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_start_stop_race") {
        if (watchdog_inner) {
            run_start_stop_race_inner();
            return 0;
        }
        run_with_watchdog(mode, 30, "Admin start/stop race never converged");
        std::cout << "PASS" << std::endl;
        return 0;
    }

    if (mode == "host_admin_service_stop_burst_is_nonblocking") {
        if (watchdog_inner) {
            run_stop_burst_inner();
            return 0;
        }
#if defined(_WIN32)
        run_with_watchdog(mode, 5, "repeated Admin request_stop calls blocked on wakeup I/O");
#else
        run_with_watchdog(mode, 1, "repeated Admin request_stop calls blocked on wakeup I/O");
#endif
        std::cout << "PASS" << std::endl;
        return 0;
    }

    fail("unknown Admin service test mode: " + mode);
#endif
}
