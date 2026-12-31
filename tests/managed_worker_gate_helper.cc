// Portable C++ worker gate helper replacing #!/bin/sh wrapper scripts in
// test-host-managed and test-host-managed-executable across Linux, macOS,
// and Windows.
//
// Configured via a sidecar file `<executable_path>.cfg` with `key=value` lines:
//   mode=block       Sleep 30s without emitting READY.
//   mode=pid_log     Append `<pid>\n` to `pid_log`, then run real worker in-process.
//   mode=fail_on_nth Atomically claim slot 1..N under `slots_dir`, append `<pid>\n`
//                    to `pid_log`, exit `exit_code` (default 42) when slot >= `fail_index`,
//                    else run real worker in-process.
//   mode=warm_hang   Atomically create `marker`: first invocation runs real worker
//                    in-process; subsequent invocations sleep 30s without READY.
//   mode=gate        When `arm` exists and atomic `claim` dir creation succeeds,
//                    write `<pid>\n` to `held_pid`, wait up to 10s for `release`
//                    (exit 90 on timeout), then run real worker in-process.
//
// Invoking `workerlet_worker_cli_main(argc, argv)` directly in-process keeps
// the exact same PID across all 3 OSes and works inside Windows strict-sandbox
// JobObjects (ActiveProcessLimit=1) with zero child-process spawning.

#include "workerlet/worker_embed.h"

#include "common/win32_compat.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

std::int64_t current_pid() {
#if defined(_WIN32)
    return static_cast<std::int64_t>(GetCurrentProcessId());
#else
    return static_cast<std::int64_t>(getpid());
#endif
}

std::string current_exe_path(const char* argv0) {
#if defined(_WIN32)
    std::wstring wide;
    if (workerlet::win32::current_module_path_w(&wide)) {
        std::string utf8;
        if (workerlet::win32::wide_to_utf8(wide, &utf8)) {
            return utf8;
        }
    }
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            return std::string(buf.c_str());
        }
    }
#else
    char buf[PATH_MAX] = {};
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        return std::string(buf, static_cast<std::size_t>(len));
    }
#endif
    return argv0 != nullptr ? std::string(argv0) : std::string();
}

std::map<std::string, std::string> load_cfg(const std::string& path) {
    std::map<std::string, std::string> cfg;
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in.is_open()) {
        return cfg;
    }
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        cfg[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return cfg;
}

bool append_line(const std::string& path, const std::string& line) {
    if (path.empty()) {
        return true;
    }
    const std::string payload = line + "\n";
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    const HANDLE h = CreateFileW(wide_path.c_str(), FILE_APPEND_DATA,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok =
        WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr);
    CloseHandle(h);
    return ok != 0 && written == payload.size();
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const ssize_t n = write(fd, payload.data(), payload.size());
    const bool closed = close(fd) == 0;
    return n == static_cast<ssize_t>(payload.size()) && closed;
#endif
}

bool write_text(const std::string& path, const std::string& text) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    const HANDLE h = CreateFileW(wide_path.c_str(), GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(h);
    return ok != 0 && written == text.size();
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    const ssize_t n = write(fd, text.data(), text.size());
    const bool closed = close(fd) == 0;
    return n == static_cast<ssize_t>(text.size()) && closed;
#endif
}

bool try_create_exclusive_file(const std::string& path) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    const HANDLE h = CreateFileW(wide_path.c_str(), GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(h);
    return true;
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    close(fd);
    return true;
#endif
}

bool try_mkdir_exclusive(const std::string& path) {
#if defined(_WIN32)
    std::wstring wide_path;
    if (!workerlet::win32::utf8_to_wide(path, &wide_path)) {
        return false;
    }
    return CreateDirectoryW(wide_path.c_str(), nullptr) != 0;
#else
    return mkdir(path.c_str(), 0700) == 0;
#endif
}

bool path_exists(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(path), ec);
}

void sleep_blocking(int seconds) {
    for (int i = 0; i < seconds * 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

} // namespace

int main(int argc, char** argv) {
    // Pass compile-only sub-invocations straight through without consuming
    // test gate slots or polluting worker PID logs.
    for (int i = 1; i < argc; ++i) {
        if (argv[i] != nullptr && std::strcmp(argv[i], "--compile-module") == 0) {
            return workerlet_worker_cli_main(argc, argv);
        }
    }

    const std::string exe_path = current_exe_path(argc > 0 ? argv[0] : nullptr);
    const std::map<std::string, std::string> cfg = load_cfg(exe_path + ".cfg");
    const auto get = [&](const char* key) -> std::string {
        const auto it = cfg.find(key);
        return it == cfg.end() ? std::string() : it->second;
    };

    const std::string mode = get("mode");
    const std::string pid_text = std::to_string(current_pid());

    if (mode == "block") {
        sleep_blocking(30);
        return 0;
    }

    if (mode == "pid_log") {
        (void)append_line(get("pid_log"), pid_text);
        return workerlet_worker_cli_main(argc, argv);
    }

    if (mode == "fail_on_nth") {
        const std::string slots_dir = get("slots_dir");
        const int fail_index = std::atoi(get("fail_index").c_str());
        const int exit_code = get("exit_code").empty() ? 42 : std::atoi(get("exit_code").c_str());
        (void)append_line(get("pid_log"), pid_text);
        int claimed = fail_index;
        for (int idx = 1; idx < fail_index; ++idx) {
            if (try_mkdir_exclusive(slots_dir + "/slot-" + std::to_string(idx))) {
                claimed = idx;
                break;
            }
        }
        if (claimed >= fail_index) {
            return exit_code;
        }
        return workerlet_worker_cli_main(argc, argv);
    }

    if (mode == "warm_hang") {
        if (!try_create_exclusive_file(get("marker"))) {
            sleep_blocking(30);
            return 0;
        }
        return workerlet_worker_cli_main(argc, argv);
    }

    if (mode == "gate") {
        const std::string arm = get("arm");
        const std::string claim = get("claim");
        const std::string held_pid = get("held_pid");
        const std::string release = get("release");
        if (path_exists(arm) && try_mkdir_exclusive(claim)) {
            (void)write_text(held_pid, pid_text + "\n");
            bool released = false;
            for (int count = 0; count < 1000; ++count) {
                if (path_exists(release)) {
                    released = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!released) {
                return 90;
            }
        }
        return workerlet_worker_cli_main(argc, argv);
    }

    return workerlet_worker_cli_main(argc, argv);
}
