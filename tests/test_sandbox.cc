#include "worker/sandbox.h"
#include "worker/worker_runtime.h"
#include "workerlet/runtime.h"
#include "workerlet/worker_embed.h"
#include "common/protocol.h"
#include "win32_sandbox_test_helpers.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if defined(__linux__) || defined(__APPLE__)
#include <arpa/inet.h>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <sys/event.h>
#include <sys/random.h>
#endif

#if defined(__linux__)
#include <linux/openat2.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

#if defined(_WIN32)
#include "common/sandbox_win32_token.h"
#include <afunix.h>
#include <bcrypt.h>
#endif

// macOS does not define SOCK_CLOEXEC; these IPC pairs do not cross exec
// on the test paths, so a plain socket type is the portable fallback.
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif

#if defined(__SANITIZE_THREAD__)
#define WORKERLET_TEST_TSAN_BUILD 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WORKERLET_TEST_TSAN_BUILD 1
#endif
#endif
#if !defined(WORKERLET_TEST_TSAN_BUILD)
#define WORKERLET_TEST_TSAN_BUILD 0
#endif

namespace {

void fail(const std::string& message) {
    std::cerr << "FAIL: " << message << std::endl;
    std::exit(1);
}

void require(bool condition, const char* message) {
    if (!condition) {
        fail(message);
    }
}

#if defined(__APPLE__) || defined(_WIN32)
struct FsPolicyRuleSpec {
    workerlet_permission_action action;
    uint32_t rule_id;
    std::string resource;
};

void append_proto_str16(std::vector<uint8_t>* out, const std::string& s) {
    workerlet::protocol::append_u16(out, static_cast<uint16_t>(s.size()));
    out->insert(out->end(), s.begin(), s.end());
}

void append_proto_str32(std::vector<uint8_t>* out, const std::string& s) {
    workerlet::protocol::append_u32(out, static_cast<uint32_t>(s.size()));
    out->insert(out->end(), s.begin(), s.end());
}

void send_proto_frame(int fd, const workerlet::protocol::Frame& frame) {
    std::vector<uint8_t> wire;
    require(workerlet::protocol::encode(frame, &wire), "encode sandbox fs probe frame");
    size_t offset = 0;
    while (offset < wire.size()) {
        const ssize_t n =
            workerlet::win32::send_fd(fd, wire.data() + offset, wire.size() - offset, 0);
        require(n > 0, "send sandbox fs probe frame");
        offset += static_cast<size_t>(n);
    }
}

bool read_proto_frame(int fd, workerlet::protocol::Parser* parser,
                      workerlet::protocol::Frame* frame, int timeout_ms) {
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const workerlet::protocol::ParseResult parsed = parser->next(frame);
        if (parsed == workerlet::protocol::kParseFrame) {
            return true;
        }
        if (parsed == workerlet::protocol::kParseError) {
            fail("sandbox fs probe protocol parse error");
        }
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            fail("timed out waiting for sandbox fs probe frame");
        }
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        workerlet_pollfd pfd = {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int prc = workerlet::win32::workerlet_poll(&pfd, 1, remaining > 0 ? remaining : 1);
        if (prc < 0 && errno == EINTR) {
            continue;
        }
        if (prc < 0) {
            fail("poll failed in sandbox fs probe");
        }
        if (prc == 0) {
            continue;
        }
        uint8_t buf[4096];
        const ssize_t n = workerlet::win32::read_fd(fd, buf, sizeof(buf));
        if (n == 0) {
            return false;
        }
        require(n > 0, "read failed in sandbox fs probe");
        require(parser->append(buf, static_cast<size_t>(n)), "append sandbox fs probe frame");
    }
}

workerlet::protocol::Frame make_fs_strict_hello(const std::vector<FsPolicyRuleSpec>& rules) {
    workerlet::protocol::Frame hello;
    hello.type = workerlet::protocol::kHello;
    hello.flags = 0;
    hello.request_id = 0;
    workerlet::protocol::append_u32(&hello.payload, WORKERLET_ABI_VERSION);
    workerlet::protocol::append_u64(&hello.payload, 64u * 1024u * 1024u);
    workerlet::protocol::append_u64(&hello.payload, 0);
    workerlet::protocol::append_u32(&hello.payload, 64);
    workerlet::protocol::append_u64(&hello.payload, 5000);
    workerlet::protocol::append_u32(&hello.payload, 1024u * 1024u);
    workerlet::protocol::append_u32(&hello.payload, 4);
    workerlet::protocol::append_u32(&hello.payload, 64u * 1024u);
    workerlet::protocol::append_u32(&hello.payload, 64u * 1024u);
    workerlet::protocol::append_u32(&hello.payload, 4u * 1024u * 1024u);
    hello.payload.push_back(1); // strict_sandbox = true
    workerlet::protocol::append_u32(&hello.payload,
                                    workerlet::platform_strict_base_features(false));
    workerlet::protocol::append_u32(&hello.payload, 0); // preinstalled_sandbox_features
    workerlet::protocol::append_u16(&hello.payload, 0); // tls_ca_bundle_path
    workerlet::protocol::append_u64(&hello.payload, 0); // max_fetch_request_body_bytes
    workerlet::protocol::append_u64(&hello.payload, 0); // max_fetch_response_body_bytes
    workerlet::protocol::append_u32(&hello.payload, WORKERLET_EGRESS_DENY);
    workerlet::protocol::append_u32(&hello.payload, 0); // legacy egress rules
    hello.payload.push_back(0);                         // legacy_egress_configured
    // Capability policy v1 with workerlet:fs allowed and explicit read rules.
    workerlet::protocol::append_u32(&hello.payload, WORKERLET_CAPABILITY_POLICY_VERSION);
    append_proto_str16(&hello.payload, "sandbox-fs-regression");
    workerlet::protocol::append_u16(&hello.payload, 1); // allowed_module_count
    append_proto_str16(&hello.payload, "workerlet:fs");
    workerlet::protocol::append_u16(&hello.payload, static_cast<uint16_t>(rules.size()));
    for (size_t i = 0; i < rules.size(); ++i) {
        workerlet::protocol::append_u32(&hello.payload, static_cast<uint32_t>(rules[i].action));
        workerlet::protocol::append_u32(&hello.payload,
                                        static_cast<uint32_t>(WORKERLET_PERMISSION_READ));
        workerlet::protocol::append_u32(&hello.payload, rules[i].rule_id);
        append_proto_str16(&hello.payload, rules[i].resource);
    }
    workerlet::protocol::append_u32(&hello.payload, WORKERLET_EGRESS_DENY);
    workerlet::protocol::append_u32(&hello.payload, 0); // net rules
    workerlet::protocol::append_u16(&hello.payload, 0); // env entries
    workerlet::protocol::append_u32(&hello.payload, 0); // capabilities
    workerlet::protocol::append_u32(&hello.payload, 0); // reserved
    return hello;
}

std::string run_strict_fs_worker_probe(const std::vector<FsPolicyRuleSpec>& rules,
                                       const std::string& js_bundle) {
    int fds[2] = {-1, -1};
    require(workerlet::win32::create_socket_pair(fds, true),
            "create_socket_pair for strict fs probe");
#if defined(_WIN32)
    std::wstring self_exe;
    require(workerlet::win32::current_module_path_w(&self_exe),
            "current_module_path_w for strict fs probe");
    const HANDLE child_ipc = reinterpret_cast<HANDLE>(_get_osfhandle(fds[1]));
    require(child_ipc != NULL && child_ipc != INVALID_HANDLE_VALUE,
            "extract child IPC handle for strict fs probe");
    std::wstring cmd;
    workerlet::win32::append_windows_quoted_arg_w(&cmd, self_exe);
    cmd += L" --ipc-fd ";
    cmd += std::to_wstring(static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(child_ipc)));
    cmd += L" --close-stdio";
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');

    std::vector<wchar_t> env_block;
    require(workerlet::win32::build_system_root_env_block_w(&env_block),
            "build_system_root_env_block_w for strict fs probe");

    STARTUPINFOEXW si;
    std::memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    SIZE_T attr_size = 0;
    (void)InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    si.lpAttributeList =
        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, attr_size));
    HANDLE inherited[1] = {child_ipc};
    require(si.lpAttributeList != NULL &&
                InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size) != FALSE &&
                UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          inherited, sizeof(inherited), NULL, NULL) != FALSE,
            "setup handle list for strict fs probe");

    workerlet::win32_sandbox::StrictTokenOptions tok_opts;
    tok_opts.keep_current_user = true;
    HANDLE primary = NULL;
    HANDLE outer_job = NULL;
    std::string win_err;
    require(workerlet::win32_sandbox::create_strict_primary_token(tok_opts, &primary, &win_err),
            "create_strict_primary_token for strict fs probe");
    require(workerlet::win32_sandbox::create_strict_job_object(256ULL * 1024ULL * 1024ULL, true,
                                                               &outer_job, &win_err),
            "create_strict_job_object for strict fs probe");

    PROCESS_INFORMATION pi;
    std::memset(&pi, 0, sizeof(pi));
    const BOOL created =
        CreateProcessAsUserW(primary, self_exe.c_str(), &cmd_buf[0], NULL, NULL, TRUE,
                             EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT |
                                 DETACHED_PROCESS | CREATE_SUSPENDED,
                             &env_block[0], NULL, &si.StartupInfo, &pi);
    CloseHandle(primary);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    HeapFree(GetProcessHeap(), 0, si.lpAttributeList);
    _close(fds[1]);
    require(created != FALSE, "CreateProcessAsUserW for strict fs probe");
    require(AssignProcessToJobObject(outer_job, pi.hProcess) != FALSE,
            "AssignProcessToJobObject for strict fs probe");
    require(ResumeThread(pi.hThread) != static_cast<DWORD>(-1), "ResumeThread for strict fs probe");
    CloseHandle(pi.hThread);
#else
    const pid_t pid = fork();
    require(pid >= 0, "fork for strict fs probe");
    if (pid == 0) {
        close(fds[0]);
        char fd_arg[32];
        std::snprintf(fd_arg, sizeof(fd_arg), "%d", fds[1]);
        char arg0[] = "test-sandbox";
        char arg1[] = "--ipc-fd";
        char* child_argv[] = {arg0, arg1, fd_arg, NULL};
        _exit(workerlet_worker_main(3, child_argv, NULL));
    }
    close(fds[1]);
#endif

    const int parent_fd = fds[0];
    send_proto_frame(parent_fd, make_fs_strict_hello(rules));
    workerlet::protocol::Frame load;
    load.type = workerlet::protocol::kLoadBundle;
    load.flags = workerlet::protocol::kFlagStart | workerlet::protocol::kFlagEnd;
    load.request_id = 0;
    load.payload.assign(js_bundle.begin(), js_bundle.end());
    send_proto_frame(parent_fd, load);

    workerlet::protocol::Parser parser;
    workerlet::protocol::Frame frame;
    bool ready = false;
    for (int i = 0; i < 32; ++i) {
        require(read_proto_frame(parent_fd, &parser, &frame, 10000),
                "strict fs probe worker closed before READY");
        if (frame.type == workerlet::protocol::kReady) {
            ready = true;
            break;
        }
        if (frame.type == workerlet::protocol::kError) {
            const std::string msg(reinterpret_cast<const char*>(frame.payload.data()),
                                  frame.payload.size());
            fail("strict fs probe startup error: " + msg);
        }
    }
    require(ready, "strict fs probe worker did not report READY");

    workerlet::protocol::Frame req;
    req.type = workerlet::protocol::kRequestHead;
    req.flags = workerlet::protocol::kFlagRequestEnd;
    req.request_id = 1;
    append_proto_str16(&req.payload, "GET");
    append_proto_str32(&req.payload, "https://sandbox-fs.test/");
    workerlet::protocol::append_u16(&req.payload, 0);
    send_proto_frame(parent_fd, req);

    std::string body;
    bool ended = false;
    for (int i = 0; i < 64; ++i) {
        require(read_proto_frame(parent_fd, &parser, &frame, 10000),
                "strict fs probe response ended prematurely");
        if (frame.type == workerlet::protocol::kError && frame.request_id == 1) {
            const std::string msg(reinterpret_cast<const char*>(frame.payload.data()),
                                  frame.payload.size());
            fail("strict fs probe request error: " + msg);
        }
        if (frame.type == workerlet::protocol::kResponseBody && frame.request_id == 1) {
            body.append(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
        }
        if (frame.type == workerlet::protocol::kResponseEnd && frame.request_id == 1) {
            ended = true;
            break;
        }
    }
    require(ended, "strict fs probe request never ended");

#if defined(_WIN32)
    _close(parent_fd);
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hProcess);
    CloseHandle(outer_job);
#else
    close(parent_fd);
    int st = 0;
    waitpid(pid, &st, 0);
#endif
    return body;
}
#endif

#if defined(_WIN32)
std::wstring to_win32_wide_path(const std::string& utf8) {
    std::wstring wide;
    if (!workerlet::win32::utf8_to_wide(utf8, &wide)) {
        return std::wstring();
    }
    for (size_t i = 0; i < wide.size(); ++i) {
        if (wide[i] == L'/') {
            wide[i] = L'\\';
        }
    }
    return wide;
}

void write_test_file_bytes(const std::string& path, const char* data) {
    const std::wstring wpath = to_win32_wide_path(path);
    require(!wpath.empty(), "convert test fixture path to wide");
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    require(h != INVALID_HANDLE_VALUE, "open test fixture for writing");
    const DWORD len = static_cast<DWORD>(std::strlen(data));
    DWORD written = 0;
    const BOOL ok = (len == 0) || (WriteFile(h, data, len, &written, NULL) && written == len);
    CloseHandle(h);
    require(ok != FALSE, "write test fixture bytes");
}

int spawn_win32_binding_child(const std::string& submode, const std::string& mode_dir,
                              bool keep_current_user, uint16_t port, std::string* out_err) {
    char self_exe[MAX_PATH] = {};
    require(GetModuleFileNameA(NULL, self_exe, MAX_PATH) > 0, "GetModuleFileNameA");
    workerlet::win32_sandbox::StrictTokenOptions tok_opts;
    tok_opts.keep_current_user = keep_current_user;
    HANDLE primary = NULL;
    HANDLE outer_job = NULL;
    std::string win_err;
    require(workerlet::win32_sandbox::create_strict_primary_token(tok_opts, &primary, &win_err),
            "create_strict_primary_token for binding probe");
    require(workerlet::win32_sandbox::create_strict_job_object(256ULL * 1024ULL * 1024ULL, true,
                                                               &outer_job, &win_err),
            "create_strict_job_object for binding probe");
    SECURITY_ATTRIBUTES psa = {};
    psa.nLength = sizeof(psa);
    psa.bInheritHandle = TRUE;
    HANDLE err_rd = NULL;
    HANDLE err_wr = NULL;
    require(CreatePipe(&err_rd, &err_wr, &psa, 0) != FALSE, "CreatePipe for binding probe");
    SetHandleInformation(err_rd, HANDLE_FLAG_INHERIT, 0);

    std::string cmd = std::string("\"") + self_exe + "\" --win32-binding-child " + submode + " \"" +
                      mode_dir + "\" " + std::to_string(port);
    STARTUPINFOA si;
    std::memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = err_wr;
    si.hStdError = err_wr;
    PROCESS_INFORMATION pi;
    std::memset(&pi, 0, sizeof(pi));
    const BOOL ok = CreateProcessAsUserA(primary, self_exe, &cmd[0], NULL, NULL, TRUE,
                                         DETACHED_PROCESS | CREATE_SUSPENDED, NULL, NULL, &si, &pi);
    CloseHandle(primary);
    CloseHandle(err_wr);
    require(ok != FALSE, "CreateProcessAsUserA win32 binding probe");
    require(AssignProcessToJobObject(outer_job, pi.hProcess) != FALSE,
            "AssignProcessToJobObject win32 binding probe");
    require(ResumeThread(pi.hThread) != static_cast<DWORD>(-1), "ResumeThread win32 binding probe");
    CloseHandle(pi.hThread);
    require(WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0, "wait win32 binding probe");
    std::string child_err;
    char ebuf[512];
    DWORD er = 0;
    while (ReadFile(err_rd, ebuf, sizeof(ebuf), &er, NULL) && er > 0) {
        child_err.append(ebuf, er);
    }
    CloseHandle(err_rd);
    DWORD ec = 999;
    require(GetExitCodeProcess(pi.hProcess, &ec) != FALSE, "GetExitCodeProcess win32 binding");
    CloseHandle(pi.hProcess);
    CloseHandle(outer_job);
    if (out_err != NULL) {
        *out_err = child_err;
    }
    return static_cast<int>(ec);
}

int run_win32_binding_child(const std::string& submode, const std::string& mode_dir,
                            uint16_t port) {
    const uint32_t expected_base = workerlet::platform_strict_base_features(false);
    auto make_cfg = [&](const std::vector<std::string>& profiles,
                        const std::vector<std::string>& ro_paths,
                        const std::vector<std::string>& rw_paths) {
        workerlet::SandboxConfig cfg;
        cfg.strict = true;
        cfg.address_space_limit = 256ULL * 1024ULL * 1024ULL;
        cfg.file_descriptor_limit = 64;
        cfg.required_features = expected_base;
        cfg.binding_profiles = profiles;
        cfg.binding_read_paths = ro_paths;
        cfg.binding_write_paths = rw_paths;
        return cfg;
    };
    auto verify_token_restricted_low_il = [&]() -> bool {
        bool restricted = false;
        DWORD rid = 0xFFFFFFFFu;
        DWORD privs = 0xFFFFFFFFu;
        std::string terr;
        return workerlet::win32_sandbox::query_current_token_state(&restricted, &rid, &privs,
                                                                   &terr) &&
               restricted && rid <= SECURITY_MANDATORY_LOW_RID && privs == 0;
    };
    auto check_acg_blocks_rwx = [&]() -> bool {
#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
        void* rwx = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (rwx != NULL) {
            VirtualFree(rwx, 0, MEM_RELEASE);
            return false;
        }
        return GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED;
#else
        return true;
#endif
    };
    auto check_acg_blocks_rx = [&]() -> bool {
#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
        void* rx = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READ);
        if (rx != NULL) {
            VirtualFree(rx, 0, MEM_RELEASE);
            return false;
        }
        return GetLastError() == ERROR_DYNAMIC_CODE_BLOCKED;
#else
        return true;
#endif
    };

    if (submode == "setup-error") {
        // 1. Missing read path fails closed.
        {
            workerlet::SandboxConfig cfg =
                make_cfg({"filesystem-read"}, {mode_dir + "/nonexistent"}, {});
            uint32_t features = 0;
            std::string err;
            if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                err.find("does not exist") == std::string::npos) {
                std::cerr << "setup-error missing path unexpected: " << err << std::endl;
                return 10;
            }
        }
        // 2. Medium-IL writable dir without Low-IL SACL fails closed.
        {
            workerlet::SandboxConfig cfg =
                make_cfg({"filesystem-write"}, {}, {mode_dir + "/medium_rw"});
            uint32_t features = 0;
            std::string err;
            if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                err.find("Low Mandatory Integrity Label") == std::string::npos) {
                std::cerr << "setup-error missing Low-IL unexpected: " << err << std::endl;
                return 11;
            }
        }
        // 3. Reparse point / junction read grant fails closed (BUG-6).
        {
            workerlet::SandboxConfig cfg =
                make_cfg({"filesystem-read"}, {mode_dir + "/junc_dir"}, {});
            uint32_t features = 0;
            std::string err;
            if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                err.find("must not be a symlink or reparse point") == std::string::npos) {
                std::cerr << "setup-error junction read unexpected: " << err << std::endl;
                return 12;
            }
        }
        // 4. Reparse point / junction write grant fails closed (BUG-6).
        {
            workerlet::SandboxConfig cfg =
                make_cfg({"filesystem-write"}, {}, {mode_dir + "/junc_dir"});
            uint32_t features = 0;
            std::string err;
            if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                err.find("must not be a symlink or reparse point") == std::string::npos) {
                std::cerr << "setup-error junction write unexpected: " << err << std::endl;
                return 13;
            }
        }
        return 0;
    }

    if (submode == "write") {
        const std::string rw = mode_dir + "/rw";
        const std::string ro = mode_dir + "/ro";
        workerlet::SandboxConfig cfg =
            make_cfg({"filesystem-read", "filesystem-write"}, {ro}, {rw});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 write apply_sandbox failed: " << err << std::endl;
            return 20;
        }
        if (!verify_token_restricted_low_il()) {
            return 21;
        }
        const std::wstring created = to_win32_wide_path(rw + "/created.txt");
        const std::wstring renamed = to_win32_wide_path(rw + "/renamed.txt");
        HANDLE h = CreateFileW(created.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            std::cerr << "win32 rw CreateFileW failed: " << GetLastError() << std::endl;
            return 22;
        }
        DWORD written = 0;
        const BOOL wok = WriteFile(h, "ok", 2, &written, NULL) && written == 2;
        CloseHandle(h);
        if (!wok || !MoveFileExW(created.c_str(), renamed.c_str(), MOVEFILE_REPLACE_EXISTING) ||
            !DeleteFileW(renamed.c_str())) {
            return 23;
        }
        const std::wstring existing = to_win32_wide_path(ro + "/existing.txt");
        HANDLE hr = CreateFileW(existing.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hr == INVALID_HANDLE_VALUE) {
            return 24;
        }
        CloseHandle(hr);
        const std::wstring denied = to_win32_wide_path(ro + "/denied.txt");
        HANDLE hd = CreateFileW(denied.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hd != INVALID_HANDLE_VALUE) {
            CloseHandle(hd);
            DeleteFileW(denied.c_str());
            return 25;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 26;
        }
        if (!check_acg_blocks_rwx()) {
            return 27;
        }
        return 0;
    }

    if (submode == "read") {
        const std::string ro = mode_dir + "/ro";
        if (!verify_token_restricted_low_il()) {
            return 30;
        }
        workerlet::SandboxConfig cfg = make_cfg({"filesystem-read"}, {ro}, {});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 read apply_sandbox failed: " << err << std::endl;
            return 31;
        }
        const std::wstring data_w = to_win32_wide_path(ro + "/data.txt");
        HANDLE hr = CreateFileW(data_w.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hr == INVALID_HANDLE_VALUE) {
            std::cerr << "win32 read ro/data.txt failed: " << GetLastError() << std::endl;
            return 32;
        }
        char buf[16] = {};
        DWORD got = 0;
        const BOOL rok = ReadFile(hr, buf, sizeof(buf), &got, NULL) && got > 0;
        CloseHandle(hr);
        if (!rok) {
            return 33;
        }
        const std::wstring hack_w = to_win32_wide_path(ro + "/hack.txt");
        HANDLE hw = CreateFileW(hack_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hw != INVALID_HANDLE_VALUE) {
            CloseHandle(hw);
            DeleteFileW(hack_w.c_str());
            return 34;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 35;
        }
        return 0;
    }

    if (submode == "watch") {
        const std::string watch_dir = mode_dir + "/watch";
        workerlet::SandboxConfig cfg =
            make_cfg({"filesystem-read", "filesystem-watch"}, {watch_dir}, {});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 watch apply_sandbox failed: " << err << std::endl;
            return 40;
        }
        const std::wstring dir_w = to_win32_wide_path(watch_dir);
        HANDLE dh =
            CreateFileW(dir_w.c_str(), FILE_LIST_DIRECTORY,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
        if (dh == INVALID_HANDLE_VALUE) {
            std::cerr << "win32 watch dir open failed: " << GetLastError() << std::endl;
            return 41;
        }
        char notify_buf[512] = {};
        OVERLAPPED ov;
        std::memset(&ov, 0, sizeof(ov));
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (ov.hEvent == NULL) {
            CloseHandle(dh);
            return 42;
        }
        DWORD bytes = 0;
        const BOOL watch_ok = ReadDirectoryChangesW(
            dh, notify_buf, sizeof(notify_buf), FALSE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE, &bytes, &ov, NULL);
        const DWORD watch_err = watch_ok ? ERROR_SUCCESS : GetLastError();
        CancelIo(dh);
        CloseHandle(ov.hEvent);
        CloseHandle(dh);
        if (!watch_ok && watch_err != ERROR_IO_PENDING) {
            std::cerr << "win32 ReadDirectoryChangesW failed: " << watch_err << std::endl;
            return 43;
        }
        const std::wstring denied_w = to_win32_wide_path(watch_dir + "/denied.txt");
        HANDLE hw = CreateFileW(denied_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hw != INVALID_HANDLE_VALUE) {
            CloseHandle(hw);
            DeleteFileW(denied_w.c_str());
            return 44;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 45;
        }
        return 0;
    }

    if (submode == "sqlite") {
        const std::string dbdir = mode_dir + "/dbdir";
        const std::string outside = mode_dir + "/outside";
        workerlet::SandboxConfig cfg =
            make_cfg({"filesystem-read", "filesystem-write", "sqlite"}, {dbdir}, {dbdir});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 sqlite apply_sandbox failed: " << err << std::endl;
            return 50;
        }
        const std::wstring db_w = to_win32_wide_path(dbdir + "/test.db");
        const std::wstring wal_w = to_win32_wide_path(dbdir + "/test.db-wal");
        const std::wstring shm_w = to_win32_wide_path(dbdir + "/test.db-shm");
        HANDLE db_h = CreateFileW(db_w.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        HANDLE wal_h = CreateFileW(wal_w.c_str(), GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, NULL);
        HANDLE shm_h = CreateFileW(shm_w.c_str(), GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, NULL);
        if (db_h == INVALID_HANDLE_VALUE || wal_h == INVALID_HANDLE_VALUE ||
            shm_h == INVALID_HANDLE_VALUE) {
            if (db_h != INVALID_HANDLE_VALUE)
                CloseHandle(db_h);
            if (wal_h != INVALID_HANDLE_VALUE)
                CloseHandle(wal_h);
            if (shm_h != INVALID_HANDLE_VALUE)
                CloseHandle(shm_h);
            return 51;
        }
        OVERLAPPED lov;
        std::memset(&lov, 0, sizeof(lov));
        const BOOL locked =
            LockFileEx(db_h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &lov);
        if (locked) {
            UnlockFileEx(db_h, 0, 1, 0, &lov);
        }
        DWORD wn = 0;
        const BOOL wal_ok =
            WriteFile(wal_h, "wal", 3, &wn, NULL) && wn == 3 && FlushFileBuffers(wal_h) != FALSE;
        LARGE_INTEGER shm_sz;
        shm_sz.QuadPart = 32768;
        bool shm_ok = false;
        if (SetFilePointerEx(shm_h, shm_sz, NULL, FILE_BEGIN) && SetEndOfFile(shm_h)) {
            HANDLE map_h = CreateFileMappingW(shm_h, NULL, PAGE_READWRITE, 0, 32768, NULL);
            if (map_h != NULL) {
                void* view = MapViewOfFile(map_h, FILE_MAP_ALL_ACCESS, 0, 0, 32768);
                if (view != NULL) {
                    static_cast<unsigned char*>(view)[0] = 0x5Au;
                    UnmapViewOfFile(view);
                    shm_ok = true;
                }
                CloseHandle(map_h);
            }
        }
        CloseHandle(db_h);
        CloseHandle(wal_h);
        CloseHandle(shm_h);
        if (!locked || !wal_ok || !shm_ok) {
            return 52;
        }
        const std::wstring escape_w = to_win32_wide_path(outside + "/escape.db");
        HANDLE he = CreateFileW(escape_w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (he != INVALID_HANDLE_VALUE) {
            CloseHandle(he);
            DeleteFileW(escape_w.c_str());
            return 53;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 54;
        }
        return 0;
    }

    if (submode == "network") {
        workerlet::SandboxConfig cfg = make_cfg({"network-client"}, {}, {});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 network apply_sandbox failed: " << err << std::endl;
            return 60;
        }
        if (!workerlet::win32::ensure_winsock()) {
            return 61;
        }
        const SOCKET cs = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, 0);
        if (cs == INVALID_SOCKET) {
            return 62;
        }
        struct sockaddr_in dst = {};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        dst.sin_port = htons(port);
        const int rc = connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
        closesocket(cs);
        if (rc != 0) {
            return 63;
        }
        STARTUPINFOA csi;
        std::memset(&csi, 0, sizeof(csi));
        csi.cb = sizeof(csi);
        PROCESS_INFORMATION cpi;
        std::memset(&cpi, 0, sizeof(cpi));
        char child_cmd[] = "cmd.exe /c exit 0";
        if (CreateProcessA(NULL, child_cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &csi,
                           &cpi)) {
            TerminateProcess(cpi.hProcess, 1);
            CloseHandle(cpi.hThread);
            CloseHandle(cpi.hProcess);
            return 64;
        }
        return 0;
    }

    if (submode == "wasi") {
        const std::string wasi_ro = mode_dir + "/wasi_ro";
        workerlet::SandboxConfig cfg = make_cfg({"filesystem-read", "wasi"}, {wasi_ro}, {});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 wasi apply_sandbox failed: " << err << std::endl;
            return 70;
        }
        BYTE rnd[16] = {};
        if (BCryptGenRandom(NULL, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return 71;
        }
        void* wasm_mem = VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (wasm_mem == NULL) {
            return 72;
        }
        static_cast<unsigned char*>(wasm_mem)[0] = 42;
        VirtualFree(wasm_mem, 0, MEM_RELEASE);
        const std::wstring input_w = to_win32_wide_path(wasi_ro + "/input.txt");
        HANDLE hr = CreateFileW(input_w.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hr == INVALID_HANDLE_VALUE) {
            return 73;
        }
        CloseHandle(hr);
        if (!check_acg_blocks_rx()) {
            return 74;
        }
        const std::wstring out_w = to_win32_wide_path(wasi_ro + "/out.txt");
        HANDLE hw = CreateFileW(out_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hw != INVALID_HANDLE_VALUE) {
            CloseHandle(hw);
            DeleteFileW(out_w.c_str());
            return 75;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 76;
        }
        return 0;
    }

    if (submode == "union") {
        const std::string ro = mode_dir + "/ro";
        const std::string rw = mode_dir + "/rw";
        workerlet::SandboxConfig cfg =
            make_cfg({"filesystem-read", "filesystem-write", "filesystem-watch", "network-client",
                      "sqlite", "wasi"},
                     {ro}, {rw});
        uint32_t features = 0;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
            (features & expected_base) != expected_base) {
            std::cerr << "win32 union apply_sandbox failed: " << err << std::endl;
            return 80;
        }
        const std::wstring data_w = to_win32_wide_path(ro + "/data.txt");
        HANDLE hr = CreateFileW(data_w.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hr == INVALID_HANDLE_VALUE) {
            return 81;
        }
        CloseHandle(hr);
        const std::wstring u_w = to_win32_wide_path(rw + "/union.txt");
        HANDLE hw = CreateFileW(u_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hw == INVALID_HANDLE_VALUE) {
            return 82;
        }
        CloseHandle(hw);
        DeleteFileW(u_w.c_str());
        if (!workerlet::win32::ensure_winsock()) {
            return 83;
        }
        const SOCKET cs = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, 0);
        if (cs == INVALID_SOCKET) {
            return 84;
        }
        struct sockaddr_in dst = {};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        dst.sin_port = htons(port);
        const int rc = connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
        closesocket(cs);
        if (rc != 0) {
            return 85;
        }
        const std::wstring denied_w = to_win32_wide_path(ro + "/denied.txt");
        HANDLE hd = CreateFileW(denied_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hd != INVALID_HANDLE_VALUE) {
            CloseHandle(hd);
            DeleteFileW(denied_w.c_str());
            return 86;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED || !check_acg_blocks_rwx()) {
            return 87;
        }
        return 0;
    }

    return 99;
}

void check_write_directory_label(const wchar_t* label, bool expected) {
    wchar_t temp[MAX_PATH] = {};
    const DWORD count = GetTempPathW(MAX_PATH, temp);
    require(count > 0 && count < MAX_PATH, "get temp path for write label");
    std::wstring path =
        std::wstring(temp) + L"workerlet-\u76ee\u5f55-" + std::to_wstring(GetCurrentProcessId());
    require(CreateDirectoryW(path.c_str(), NULL) != 0, "create Unicode write directory");
    PSECURITY_DESCRIPTOR sd = NULL;
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(label, SDDL_REVISION_1, &sd,
                                                                 NULL) != 0,
            "parse write label");
    BOOL present = FALSE, defaulted = FALSE;
    PACL sacl = NULL;
    require(GetSecurityDescriptorSacl(sd, &present, &sacl, &defaulted) && present && sacl,
            "read write label");
    const DWORD rc = SetNamedSecurityInfoW(&path[0], SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION,
                                           NULL, NULL, NULL, sacl);
    LocalFree(sd);
    require(rc == ERROR_SUCCESS, "set write label");
    const int size = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, NULL, 0, NULL, NULL);
    require(size > 0, "size UTF-8 write directory");
    std::string utf8(static_cast<size_t>(size), '\0');
    require(WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, &utf8[0], size, NULL, NULL) == size,
            "encode UTF-8 write directory");
    utf8.pop_back();
    std::string error;
    const bool dir_ok = workerlet::win32_sandbox::target_allows_low_integrity_write(utf8, &error);
    const bool file_ok =
        workerlet::win32_sandbox::target_allows_low_integrity_write(utf8 + "/new-file", &error);
    require(RemoveDirectoryW(path.c_str()) != 0, "remove Unicode write directory");
    require(dir_ok == expected && !file_ok,
            "write grants require an existing target with its own effective mandatory label");
}
#endif

#if defined(__linux__)

// The diagnostic profile needs process creation for sanitizer tracing. Verify
// that allowance explicitly; the production profile must still deny fork.
bool fork_matches_profile() {
    errno = 0;
    const pid_t child = fork();
    if (child == 0) {
        _exit(0);
    }
#if defined(WORKERLET_SANITIZER_SANDBOX)
    if (child < 0) {
        return false;
    }
    int status = 0;
    return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
#else
    if (child > 0) {
        waitpid(child, NULL, 0);
    }
    return child < 0 && errno == EPERM;
#endif
}

bool executable_memory_matches_profile(bool succeeded, int failure_errno) {
#if defined(WORKERLET_SANITIZER_SANDBOX)
    (void)failure_errno;
    return succeeded;
#else
    return !succeeded && failure_errno == EPERM;
#endif
}

int verify_permanent_denies(int base, bool network = false) {
    if (!fork_matches_profile()) {
        return base + 1;
    }

    errno = 0;
    const int unix_socket = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (unix_socket >= 0 || errno != EPERM) {
        if (unix_socket >= 0) {
            close(unix_socket);
        }
        return base + 2;
    }

    errno = 0;
    const int raw_socket = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (raw_socket >= 0 || errno != EPERM) {
        if (raw_socket >= 0) {
            close(raw_socket);
        }
        return base + 3;
    }

    errno = 0;
    const int network_socket = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (!network) {
        if (network_socket >= 0 || errno != EPERM) {
            if (network_socket >= 0)
                close(network_socket);
            return base + 4;
        }
    } else {
        if (network_socket < 0) {
            return base + 4;
        }
        struct sockaddr_in local = {};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        local.sin_port = 0;
        errno = 0;
        if (bind(network_socket, reinterpret_cast<const struct sockaddr*>(&local), sizeof(local)) ==
                0 ||
            errno != EPERM) {
            close(network_socket);
            return base + 5;
        }
        close(network_socket);
    }
    errno = 0;
    void* const executable = reinterpret_cast<void*>(
        syscall(SYS_mmap, NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    const bool executable_matches =
        executable_memory_matches_profile(executable != MAP_FAILED, errno);
    if (executable != MAP_FAILED) {
        munmap(executable, 4096);
    }
    if (!executable_matches) {
        return base + 6;
    }
    return 0;
}

int apply_binding_profile(const std::vector<std::string>& profiles,
                          const std::vector<std::string>& read_paths,
                          const std::vector<std::string>& write_paths) {
    const uint32_t available_abi = workerlet::query_landlock_abi();
    if (available_abi == 0 || (!write_paths.empty() && available_abi < 3)) {
        std::cerr << "required Landlock ABI is unavailable" << std::endl;
        return 77;
    }
    workerlet::SandboxConfig config;
    config.address_space_limit = 0;
    config.file_descriptor_limit = 64;
    config.strict = true;
    config.required_features = WORKERLET_SANDBOX_FEATURE_STRICT_BASE;
    config.preinstalled_features = 0;
    config.binding_profiles = profiles;
    config.binding_read_paths = read_paths;
    config.binding_write_paths = write_paths;

    uint32_t features = 0;
    uint32_t landlock_abi = 0;
    uint32_t seccomp_mode = 0;
    std::string error;
    if (!workerlet::apply_sandbox(config, &features, &landlock_abi, &seccomp_mode, &error)) {
        std::cerr << "binding sandbox setup failed: " << error << std::endl;
        return 1;
    }
    if ((features & WORKERLET_SANDBOX_FEATURE_STRICT_BASE) !=
            WORKERLET_SANDBOX_FEATURE_STRICT_BASE ||
        landlock_abi == 0 || seccomp_mode != workerlet::kSeccompModeFilter) {
        return 76;
    }
    return 0;
}

int run_linux_probe(const std::string& allowed_path, const std::string& denied_path,
                    const std::string& allowed_dir) {
    workerlet::SandboxConfig config;
    config.address_space_limit = 0;
    config.file_descriptor_limit = 64;
    config.strict = true;
    config.required_features = WORKERLET_SANDBOX_FEATURE_STRICT_BASE;
    config.preinstalled_features = 0;
    config.allow_network_client = true;
    config.read_only_paths.push_back(allowed_path);
    config.read_only_paths.push_back(allowed_dir);

    uint32_t features = 0;
    std::string error;
    if (!workerlet::apply_sandbox(config, &features, NULL, NULL, &error)) {
        std::cerr << "sandbox setup failed: " << error << std::endl;
        return 10;
    }
    if ((features & WORKERLET_SANDBOX_FEATURE_STRICT_BASE) !=
        WORKERLET_SANDBOX_FEATURE_STRICT_BASE) {
        return 11;
    }
    if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) {
        return 12;
    }

    const int allowed = open(allowed_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (allowed < 0) {
        return 13;
    }
    close(allowed);

    errno = 0;
    const int denied = open(denied_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (denied >= 0 || (errno != EACCES && errno != EPERM)) {
        if (denied >= 0) {
            close(denied);
        }
        return 14;
    }

    errno = 0;
    const int writable = open(allowed_path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
    if (writable >= 0 || (errno != EACCES && errno != EPERM)) {
        if (writable >= 0) {
            close(writable);
        }
        return 15;
    }

#ifdef SYS_openat2
    struct open_how write_how = {};
    write_how.flags = O_WRONLY | O_APPEND | O_CLOEXEC;
    errno = 0;
    const int openat2_writable = static_cast<int>(
        syscall(SYS_openat2, AT_FDCWD, allowed_path.c_str(), &write_how, sizeof(write_how)));
    if (openat2_writable >= 0 || (errno != EACCES && errno != EPERM)) {
        if (openat2_writable >= 0) {
            close(openat2_writable);
        }
        return 20;
    }
#endif

    if (!fork_matches_profile()) {
        return 16;
    }

    errno = 0;
    const int unix_socket = socket(AF_UNIX, SOCK_STREAM, 0);
    if (unix_socket >= 0 || errno != EPERM) {
        if (unix_socket >= 0) {
            close(unix_socket);
        }
        return 17;
    }

    const int network_socket = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (network_socket < 0) {
        return 18;
    }

    errno = 0;
    const int raw_socket = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (raw_socket >= 0 || errno != EPERM) {
        if (raw_socket >= 0) {
            close(raw_socket);
        }
        close(network_socket);
        return 19;
    }

    struct sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    errno = 0;
    const int bind_result =
        bind(network_socket, reinterpret_cast<const struct sockaddr*>(&address), sizeof(address));
    if (bind_result == 0 || errno != EPERM) {
        close(network_socket);
        return 20;
    }

    errno = 0;
    if (listen(network_socket, 1) == 0 || errno != EPERM) {
        close(network_socket);
        return 21;
    }

    errno = 0;
    if (accept(network_socket, NULL, NULL) >= 0 || errno != EPERM) {
        close(network_socket);
        return 22;
    }
    close(network_socket);

    errno = 0;
    void* const executable = reinterpret_cast<void*>(
        syscall(SYS_mmap, NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    const int executable_errno = errno;
    const bool executable_matches =
        executable_memory_matches_profile(executable != MAP_FAILED, executable_errno);
    if (executable != MAP_FAILED) {
        munmap(executable, 4096);
    }
    if (!executable_matches) {
        return 23;
    }

    void* const writable_mapping =
        mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (writable_mapping == MAP_FAILED) {
        return 24;
    }
    errno = 0;
    const long protected_result =
        syscall(SYS_mprotect, writable_mapping, 4096, PROT_READ | PROT_EXEC);
    const int protected_errno = errno;
    munmap(writable_mapping, 4096);
    if (!executable_memory_matches_profile(protected_result == 0, protected_errno)) {
        return 25;
    }

    // Regression (D3-P2-5): O_TMPFILE includes O_DIRECTORY on Linux; seccomp must
    // mask off O_DIRECTORY so read-only opendir() on a Landlock-permitted
    // directory succeeds in Release as well as Sanitizer builds while O_TMPFILE
    // remains rejected.
    DIR* const dir_handle = opendir(allowed_dir.c_str());
    if (dir_handle == NULL) {
        return 26;
    }
    closedir(dir_handle);

#ifdef O_TMPFILE
    errno = 0;
    const int tmpfile_rw =
        openat(AT_FDCWD, allowed_dir.c_str(), O_RDWR | O_TMPFILE | O_CLOEXEC, 0600);
    if (tmpfile_rw >= 0 || errno != EPERM) {
        if (tmpfile_rw >= 0) {
            close(tmpfile_rw);
        }
        return 27;
    }
    errno = 0;
    const int tmpfile_ro =
        openat(AT_FDCWD, allowed_dir.c_str(), O_RDONLY | O_TMPFILE | O_CLOEXEC, 0600);
    if (tmpfile_ro >= 0 || errno != EPERM) {
        if (tmpfile_ro >= 0) {
            close(tmpfile_ro);
        }
        return 28;
    }
#endif

#ifdef SYS_prlimit64
    // Regression (D3-P1-4): prlimit64 only permits read-only self queries
    // (pid == 0 && new_limit == NULL); mutations or non-zero pid targets must fail
    // closed with EPERM. Use a plain 64-bit kernel ABI struct so Alpine musl 1.2.5+
    // (which removed glibc LFS64 struct rlimit64) compiles cleanly.
    struct KernelRlimit64 {
        uint64_t rlim_cur;
        uint64_t rlim_max;
    };
    KernelRlimit64 old_limit = {};
    if (syscall(SYS_prlimit64, 0L, RLIMIT_NOFILE, static_cast<void*>(nullptr), &old_limit) != 0) {
        return 29;
    }
    KernelRlimit64 lowered_limit = {0, 0};
    errno = 0;
    if (syscall(SYS_prlimit64, 0L, RLIMIT_NOFILE, &lowered_limit, static_cast<void*>(nullptr)) ==
            0 ||
        errno != EPERM) {
        return 30;
    }
    errno = 0;
    if (syscall(SYS_prlimit64, static_cast<long>(getpid()), RLIMIT_NOFILE,
                static_cast<void*>(nullptr), &old_limit) == 0 ||
        errno != EPERM) {
        return 31;
    }
    errno = 0;
    if (syscall(SYS_prlimit64, 1L, RLIMIT_NOFILE, &lowered_limit, static_cast<void*>(nullptr)) ==
            0 ||
        errno != EPERM) {
        return 32;
    }
    if (sizeof(long) >= 8) {
        errno = 0;
        if (syscall(SYS_prlimit64, static_cast<long>(0x100000000ULL), RLIMIT_NOFILE,
                    static_cast<void*>(nullptr), &old_limit) == 0 ||
            errno != EPERM) {
            return 33;
        }
        errno = 0;
        if (syscall(SYS_prlimit64, 0L, RLIMIT_NOFILE,
                    reinterpret_cast<void*>(static_cast<uintptr_t>(0x100000000ULL)),
                    &old_limit) == 0 ||
            errno != EPERM) {
            return 34;
        }
    }
#endif

    return 0;
}

int run_linux_namespace_probe() {
    const uint32_t namespace_features =
        WORKERLET_SANDBOX_FEATURE_USER_NAMESPACE | WORKERLET_SANDBOX_FEATURE_MOUNT_NAMESPACE |
        WORKERLET_SANDBOX_FEATURE_IPC_NAMESPACE | WORKERLET_SANDBOX_FEATURE_UTS_NAMESPACE;
    workerlet::SandboxConfig config;
    config.address_space_limit = 0;
    config.file_descriptor_limit = 64;
    config.strict = true;
    config.required_features = WORKERLET_SANDBOX_FEATURE_STRICT_BASE | namespace_features;
    config.preinstalled_features = 0;

    uint32_t features = 0;
    std::string error;
    if (!workerlet::apply_sandbox(config, &features, NULL, NULL, &error)) {
        std::cerr << "namespace sandbox unavailable: " << error << std::endl;
        return 77;
    }
    return (features & namespace_features) == namespace_features ? 0 : 20;
}

// Binding v1 §7.9: profile conformance probes. Each probe runs in a fresh
// forked child with the binding profiles under test; the parent holds the
// listener and the authorized directory.
int run_binding_write_probe(const std::string& authorized_dir) {
    const int setup = apply_binding_profile({"filesystem-write"}, {}, {authorized_dir});
    if (setup != 0) {
        return setup;
    }
    // Write inside the authorized directory succeeds.
    const std::string inside = authorized_dir + "/binding-probe.txt";
    const int fd = open(inside.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return 31;
    }
    if (write(fd, "ok", 2) != 2) {
        close(fd);
        return 32;
    }
    close(fd);
    if (unlink(inside.c_str()) != 0) {
        return 33;
    }
    const std::string first = authorized_dir + "/rename-first.txt";
    const std::string second = authorized_dir + "/rename-second.txt";
    const int rename_fd = open(first.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (rename_fd < 0) {
        return 36;
    }
    close(rename_fd);
    if (rename(first.c_str(), second.c_str()) != 0 || unlink(second.c_str()) != 0) {
        return 37;
    }
    const std::string directory = authorized_dir + "/binding-probe-dir";
    if (mkdir(directory.c_str(), 0700) != 0 || rmdir(directory.c_str()) != 0) {
        return 38;
    }
    // Writing outside the authorized directory fails (Landlock).
    errno = 0;
    const int escape_fd =
        open("/tmp/workerlet-binding-escape-probe", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    const int escape_errno = errno;
    if (escape_fd >= 0) {
        close(escape_fd);
        unlink("/tmp/workerlet-binding-escape-probe");
        return 34;
    }
    if (escape_errno != EACCES && escape_errno != EPERM) {
        return 35;
    }
    return verify_permanent_denies(40);
}

int run_binding_read_probe(const std::string& authorized_path, const std::string& denied_path) {
    const int setup = apply_binding_profile({"filesystem-read"}, {authorized_path}, {});
    if (setup != 0) {
        return setup;
    }
    const int allowed = open(authorized_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (allowed < 0) {
        return 50;
    }
    char byte = 0;
    const ssize_t count = read(allowed, &byte, 1);
    close(allowed);
    if (count != 1) {
        return 51;
    }
    errno = 0;
    const int denied = open(denied_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (denied >= 0 || (errno != EACCES && errno != EPERM)) {
        if (denied >= 0) {
            close(denied);
        }
        return 52;
    }
    return verify_permanent_denies(52);
}

int run_binding_watch_probe(const std::string& authorized_path) {
    const int setup =
        apply_binding_profile({"filesystem-read", "filesystem-watch"}, {authorized_path}, {});
    if (setup != 0) {
        return setup;
    }
    const int watcher = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watcher < 0) {
        return 60;
    }
    const int watch = inotify_add_watch(watcher, authorized_path.c_str(), IN_MODIFY | IN_ATTRIB);
    if (watch < 0) {
        close(watcher);
        return 61;
    }
    if (inotify_rm_watch(watcher, watch) != 0) {
        close(watcher);
        return 62;
    }
    close(watcher);
    return verify_permanent_denies(62);
}

int run_binding_sqlite_probe(const std::string& authorized_dir, const std::string& authorized_path,
                             const std::string& denied_path) {
    const int setup = apply_binding_profile({"filesystem-read", "filesystem-write", "sqlite"},
                                            {authorized_dir}, {authorized_dir});
    if (setup != 0) {
        return setup;
    }
    const int database = open(authorized_path.c_str(), O_RDWR | O_CLOEXEC);
    if (database < 0) {
        return 70;
    }
    if (pwrite(database, "sqlite", 6, 0) != 6 || fsync(database) != 0 ||
        ftruncate(database, 6) != 0 || flock(database, LOCK_EX) != 0 ||
        flock(database, LOCK_UN) != 0) {
        close(database);
        return 71;
    }
    close(database);
    errno = 0;
    const int denied = open(denied_path.c_str(), O_RDWR | O_CLOEXEC);
    if (denied >= 0 || (errno != EACCES && errno != EPERM)) {
        if (denied >= 0) {
            close(denied);
        }
        return 72;
    }
    return verify_permanent_denies(72);
}

int run_binding_network_probe(int listener_fd) {
    const int setup = apply_binding_profile({"network-client"}, {}, {});
    if (setup != 0) {
        return setup;
    }
    // A client connect to the parent's listener succeeds.
    struct sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(0);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // Learn the parent listener port via the inherited fd? The parent
    // binds port 0 and passes the port number via the probe's argv in the
    // fork wrapper — simpler: the probe reconnects to the port recorded in
    // the environment-free global below.
    (void)listener_fd;
    extern int binding_probe_listener_port;
    address.sin_port = htons(static_cast<uint16_t>(binding_probe_listener_port));
    const int client = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (client < 0) {
        return 40;
    }
    if (connect(client, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) != 0) {
        close(client);
        return 41;
    }
    close(client);
    // Server syscalls stay permanently denied even with network-client.
    return verify_permanent_denies(80, true);
}

int run_binding_wasi_probe(const std::string& authorized_path) {
    const int setup = apply_binding_profile({"filesystem-read", "wasi"}, {authorized_path}, {});
    if (setup != 0) {
        return setup;
    }
    // The full tjs:wasi module executes a wasm fd_close workload in
    // test_worker_zero_binding. At the kernel profile boundary, exercise
    // the controlled-preopen primitive itself: an authorized descriptor
    // can be opened and read with pread.
    const int preopen = open(authorized_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (preopen < 0) {
        return 90;
    }
    char byte = 0;
    const ssize_t count = pread(preopen, &byte, 1, 0);
    close(preopen);
    if (count != 1) {
        return 91;
    }
    return verify_permanent_denies(91);
}

int run_binding_union_probe(const std::string& authorized_dir, const std::string& authorized_path,
                            const std::string& denied_path) {
    const int setup =
        apply_binding_profile({"filesystem-read", "filesystem-write", "filesystem-watch",
                               "network-client", "sqlite", "wasi"},
                              {authorized_dir}, {authorized_dir});
    if (setup != 0) {
        return setup;
    }

    const int database = open(authorized_path.c_str(), O_RDWR | O_CLOEXEC);
    if (database < 0 || pwrite(database, "union", 5, 0) != 5 || fsync(database) != 0 ||
        flock(database, LOCK_EX) != 0 || flock(database, LOCK_UN) != 0) {
        if (database >= 0) {
            close(database);
        }
        return 100;
    }
    close(database);

    const int watcher = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watcher < 0) {
        return 101;
    }
    const int watch = inotify_add_watch(watcher, authorized_path.c_str(), IN_MODIFY);
    if (watch < 0 || inotify_rm_watch(watcher, watch) != 0) {
        close(watcher);
        return 102;
    }
    close(watcher);

    errno = 0;
    const int denied = open(denied_path.c_str(), O_RDWR | O_CLOEXEC);
    if (denied >= 0 || (errno != EACCES && errno != EPERM)) {
        if (denied >= 0) {
            close(denied);
        }
        return 103;
    }
    return verify_permanent_denies(103, true);
}

int binding_probe_listener_port = 0;

#endif

} // namespace

int main(int argc, char** argv) {
    if (workerlet_is_worker_cli(argc, argv)) {
        return workerlet_worker_cli_main(argc, argv);
    }
#if defined(__linux__)
#if defined(WORKERLET_SANITIZER_SANDBOX)
    std::cout << "Sandbox probe profile: sanitizer (not production)" << std::endl;
#else
    std::cout << "Sandbox probe profile: production" << std::endl;
#endif
    if (argc == 2 && std::string(argv[1]) == "--binding-setup-error") {
        if (workerlet::query_landlock_abi() == 0) {
            std::cerr << "Landlock is unavailable for the setup-error control" << std::endl;
            return 77;
        }
        char directory[] = "/tmp/workerlet-binding-setup-error-XXXXXX";
        require(mkdtemp(directory) != NULL, "setup-error directory created");
        const std::string missing = std::string(directory) + "/absent";
        const int result = apply_binding_profile({"filesystem-read"}, {missing}, {});
        rmdir(directory);
        require(result == 1, "missing fixture must fail setup, never pass or skip");
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--namespaces") {
#if WORKERLET_TEST_TSAN_BUILD
        // This CTest command already owns a dedicated process. TSan
        // restarts a background thread after fork, making the child
        // ineligible for unshare(CLONE_NEWUSER). Execute the same real
        // namespace/profile/feature-mask probe before that extra fork.
        return run_linux_namespace_probe();
#else
        const pid_t pid = fork();
        require(pid >= 0, "namespace sandbox probe forked");
        if (pid == 0) {
            _exit(run_linux_namespace_probe());
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "namespace sandbox probe reaped");
        if (WIFEXITED(status)) {
            return WEXITSTATUS(status);
        }
        fail("namespace sandbox probe terminated by signal");
#endif
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-write") {
        const pid_t pid = fork();
        require(pid >= 0, "binding write probe forked");
        if (pid == 0) {
            _exit(run_binding_write_probe(argv[2]));
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "binding write probe reaped");
        return WIFEXITED(status) ? WEXITSTATUS(status) : 60;
    }
    if (argc == 4 && std::string(argv[1]) == "--binding-read") {
        const pid_t pid = fork();
        require(pid >= 0, "binding read probe forked");
        if (pid == 0) {
            _exit(run_binding_read_probe(argv[2], argv[3]));
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "binding read probe reaped");
        return WIFEXITED(status) ? WEXITSTATUS(status) : 63;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-watch") {
        const pid_t pid = fork();
        require(pid >= 0, "binding watch probe forked");
        if (pid == 0) {
            _exit(run_binding_watch_probe(argv[2]));
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "binding watch probe reaped");
        return WIFEXITED(status) ? WEXITSTATUS(status) : 64;
    }
    if (argc == 5 && std::string(argv[1]) == "--binding-sqlite") {
        // An existing database file is a valid exact write grant. Exercise
        // both it and the directory grant without granting any sibling access.
        for (int index : {2, 3}) {
            const pid_t pid = fork();
            require(pid >= 0, "binding sqlite probe forked");
            if (pid == 0) {
                _exit(run_binding_sqlite_probe(argv[index], argv[3], argv[4]));
            }
            int status = 0;
            require(waitpid(pid, &status, 0) == pid, "binding sqlite probe reaped");
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                return WIFEXITED(status) ? WEXITSTATUS(status) : 65;
            }
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--binding-network") {
        // Parent holds a listener; the child connects to it.
        const int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        require(listener >= 0, "binding listener created");
        struct sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(0);
        require(bind(listener, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) == 0,
                "binding listener bound");
        socklen_t length = sizeof(address);
        require(getsockname(listener, reinterpret_cast<struct sockaddr*>(&address), &length) == 0,
                "binding listener named");
        require(listen(listener, 4) == 0, "binding listener listening");
        binding_probe_listener_port = ntohs(address.sin_port);
        const pid_t pid = fork();
        require(pid >= 0, "binding network probe forked");
        if (pid == 0) {
            close(listener);
            _exit(run_binding_network_probe(-1));
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "binding network probe reaped");
        close(listener);
        return WIFEXITED(status) ? WEXITSTATUS(status) : 61;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-wasi") {
        const pid_t pid = fork();
        require(pid >= 0, "binding wasi probe forked");
        if (pid == 0) {
            _exit(run_binding_wasi_probe(argv[2]));
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "binding wasi probe reaped");
        return WIFEXITED(status) ? WEXITSTATUS(status) : 62;
    }
    if (argc == 5 && std::string(argv[1]) == "--binding-union") {
        const pid_t pid = fork();
        require(pid >= 0, "binding union probe forked");
        if (pid == 0) {
            _exit(run_binding_union_probe(argv[2], argv[3], argv[4]));
        }
        int status = 0;
        require(waitpid(pid, &status, 0) == pid, "binding union probe reaped");
        return WIFEXITED(status) ? WEXITSTATUS(status) : 66;
    }
    if (argc != 1) {
        fail("unknown sandbox test option");
    }
    char allowed_template[] = "/tmp/workerlet-sandbox-allowed-XXXXXX";
    char denied_template[] = "/tmp/workerlet-sandbox-denied-XXXXXX";
    char allowed_dir_template[] = "/tmp/workerlet-sandbox-dir-XXXXXX";
    const int allowed = mkstemp(allowed_template);
    const int denied = mkstemp(denied_template);
    require(allowed >= 0 && denied >= 0, "temporary probe files created");
    require(mkdtemp(allowed_dir_template) != NULL, "temporary probe directory created");
    require(write(allowed, "allowed", 7) == 7, "allowed probe initialized");
    require(write(denied, "denied", 6) == 6, "denied probe initialized");
    close(allowed);
    close(denied);

    const pid_t pid = fork();
    require(pid >= 0, "sandbox probe forked");
    if (pid == 0) {
        _exit(run_linux_probe(allowed_template, denied_template, allowed_dir_template));
    }
    int status = 0;
    require(waitpid(pid, &status, 0) == pid, "sandbox probe reaped");
    unlink(allowed_template);
    unlink(denied_template);
    rmdir(allowed_dir_template);
    if (!WIFEXITED(status)) {
        fail(std::string("sandbox probe terminated by signal ") + std::to_string(WTERMSIG(status)));
    }
    if (WEXITSTATUS(status) != 0) {
        fail(std::string("sandbox probe failed with code ") + std::to_string(WEXITSTATUS(status)));
    }
#elif defined(__APPLE__)
    if (argc == 2 && std::string(argv[1]) == "--namespaces") {
        return 77;
    }
    const uint32_t darwin_expected_base = workerlet::platform_strict_base_features(false);
    auto write_darwin_file = [](const std::string& p, const char* content) {
        std::ofstream out(p.c_str(), std::ios::binary | std::ios::trunc);
        require(out.good(), "create darwin fixture file");
        out << content;
        out.flush();
        require(out.good(), "write darwin fixture file");
    };
    auto bind_darwin_loopback = [](uint16_t* out_port) -> int {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        require(fd >= 0, "create darwin loopback listener");
        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        require(bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0,
                "bind darwin loopback listener");
        require(listen(fd, 4) == 0, "listen darwin loopback listener");
        socklen_t len = sizeof(addr);
        require(getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr), &len) == 0,
                "getsockname darwin loopback listener");
        *out_port = ntohs(addr.sin_port);
        return fd;
    };

    if (argc == 2 && std::string(argv[1]) == "--binding-setup-error") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-setup-err");
        require(!mode_dir.empty(), "create darwin setup-error dir");
        const std::string bad_link = mode_dir + "/bad_link";
        require(symlink("/etc/passwd", bad_link.c_str()) == 0, "create darwin symlink fixture");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin setup-error probe");
        if (pid == 0) {
            // 1. Missing path must fail closed.
            {
                workerlet::SandboxConfig cfg;
                cfg.strict = true;
                cfg.required_features = darwin_expected_base;
                cfg.binding_profiles.push_back("filesystem-read");
                cfg.binding_read_paths.push_back(mode_dir + "/nonexistent");
                uint32_t features = 0;
                std::string err;
                if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                    err.find("does not exist") == std::string::npos) {
                    std::cerr << "darwin missing path error unexpected: " << err << std::endl;
                    _exit(10);
                }
            }
            // 2. Symlink read grant must fail closed (BUG-6).
            {
                workerlet::SandboxConfig cfg;
                cfg.strict = true;
                cfg.required_features = darwin_expected_base;
                cfg.binding_profiles.push_back("filesystem-read");
                cfg.binding_read_paths.push_back(bad_link);
                uint32_t features = 0;
                std::string err;
                if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                    err.find("Seatbelt path must not be a symlink") == std::string::npos) {
                    std::cerr << "darwin symlink read error unexpected: " << err << std::endl;
                    _exit(11);
                }
            }
            // 3. Symlink write grant must fail closed (BUG-6).
            {
                workerlet::SandboxConfig cfg;
                cfg.strict = true;
                cfg.required_features = darwin_expected_base;
                cfg.binding_profiles.push_back("filesystem-write");
                cfg.binding_write_paths.push_back(bad_link);
                uint32_t features = 0;
                std::string err;
                if (workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                    err.find("Seatbelt path must not be a symlink") == std::string::npos) {
                    std::cerr << "darwin symlink write error unexpected: " << err << std::endl;
                    _exit(12);
                }
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin setup-error probe");
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 67;
    }

    if (argc == 3 && std::string(argv[1]) == "--binding-write") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-bwrite");
        require(!mode_dir.empty(), "create darwin write dir");
        const std::string rw = mode_dir + "/rw";
        const std::string ro = mode_dir + "/ro";
        require(workerlet_sandbox_test::make_test_subdir(rw) &&
                    workerlet_sandbox_test::make_test_subdir(ro),
                "create darwin rw/ro subdirs");
        write_darwin_file(ro + "/existing.txt", "ro-data");
        write_darwin_file(mode_dir + "/outside.txt", "outside");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin binding write probe");
        if (pid == 0) {
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.required_features = darwin_expected_base;
            cfg.binding_profiles.push_back("filesystem-read");
            cfg.binding_profiles.push_back("filesystem-write");
            cfg.binding_read_paths.push_back(ro);
            cfg.binding_write_paths.push_back(rw);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                (features & darwin_expected_base) != darwin_expected_base) {
                std::cerr << "darwin binding-write apply_sandbox: " << err << std::endl;
                _exit(10);
            }
            const std::string created = rw + "/created.txt";
            const std::string renamed = rw + "/renamed.txt";
            const int fd = open(created.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
            if (fd < 0 || write(fd, "ok", 2) != 2) {
                if (fd >= 0)
                    close(fd);
                _exit(11);
            }
            close(fd);
            if (rename(created.c_str(), renamed.c_str()) != 0 || unlink(renamed.c_str()) != 0) {
                _exit(12);
            }
            const int rofd = open((ro + "/existing.txt").c_str(), O_RDONLY);
            if (rofd < 0) {
                _exit(13);
            }
            close(rofd);
            errno = 0;
            const int denied_w = open((ro + "/denied.txt").c_str(), O_CREAT | O_WRONLY, 0600);
            if (denied_w >= 0 || errno != EPERM) {
                if (denied_w >= 0)
                    close(denied_w);
                _exit(14);
            }
            errno = 0;
            const int outside_r = open((mode_dir + "/outside.txt").c_str(), O_RDONLY);
            if (outside_r >= 0 || errno != EPERM) {
                if (outside_r >= 0)
                    close(outside_r);
                _exit(15);
            }
            void* jit_rw =
                mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
            if (jit_rw != MAP_FAILED) {
                munmap(jit_rw, 4096);
                _exit(16);
            }
            void* jit_rwx = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                 MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
            if (jit_rwx != MAP_FAILED) {
                munmap(jit_rwx, 4096);
                _exit(17);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin binding write");
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 60;
    }

    if (argc == 4 && std::string(argv[1]) == "--binding-read") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-bread");
        require(!mode_dir.empty(), "create darwin read dir");
        const std::string ro = mode_dir + "/ro";
        const std::string secret = mode_dir + "/secret";
        require(workerlet_sandbox_test::make_test_subdir(ro) &&
                    workerlet_sandbox_test::make_test_subdir(secret),
                "create darwin ro/secret subdirs");
        write_darwin_file(ro + "/data.txt", "allowed-read");
        write_darwin_file(secret + "/nope.txt", "secret-read");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin binding read probe");
        if (pid == 0) {
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.required_features = darwin_expected_base;
            cfg.binding_profiles.push_back("filesystem-read");
            cfg.binding_read_paths.push_back(ro);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                (features & darwin_expected_base) != darwin_expected_base) {
                std::cerr << "darwin binding-read apply_sandbox: " << err << std::endl;
                _exit(20);
            }
            const int fd = open((ro + "/data.txt").c_str(), O_RDONLY);
            char b = 0;
            if (fd < 0 || read(fd, &b, 1) != 1) {
                if (fd >= 0)
                    close(fd);
                _exit(21);
            }
            close(fd);
            struct stat st = {};
            if (stat(mode_dir.c_str(), &st) != 0) {
                _exit(22);
            }
            errno = 0;
            DIR* d = opendir(mode_dir.c_str());
            if (d != NULL || (errno != EPERM && errno != EACCES)) {
                if (d != NULL)
                    closedir(d);
                _exit(23);
            }
            errno = 0;
            const int sfd = open((secret + "/nope.txt").c_str(), O_RDONLY);
            if (sfd >= 0 || errno != EPERM) {
                if (sfd >= 0)
                    close(sfd);
                _exit(24);
            }
            errno = 0;
            const int wfd = open((ro + "/data.txt").c_str(), O_RDWR);
            if (wfd >= 0 || errno != EPERM) {
                if (wfd >= 0)
                    close(wfd);
                _exit(25);
            }
            errno = 0;
            const int nfd = open((ro + "/new.txt").c_str(), O_CREAT | O_WRONLY, 0600);
            if (nfd >= 0 || errno != EPERM) {
                if (nfd >= 0)
                    close(nfd);
                _exit(26);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin binding read");
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 61;
    }

    if (argc == 3 && std::string(argv[1]) == "--binding-watch") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-bwatch");
        require(!mode_dir.empty(), "create darwin watch dir");
        const std::string watch_dir = mode_dir + "/watch";
        const std::string unwatched = mode_dir + "/unwatched";
        require(workerlet_sandbox_test::make_test_subdir(watch_dir) &&
                    workerlet_sandbox_test::make_test_subdir(unwatched),
                "create darwin watch subdirs");
        write_darwin_file(watch_dir + "/watched.txt", "watch");
        write_darwin_file(unwatched + "/secret.txt", "secret");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin binding watch probe");
        if (pid == 0) {
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.required_features = darwin_expected_base;
            cfg.binding_profiles.push_back("filesystem-read");
            cfg.binding_profiles.push_back("filesystem-watch");
            cfg.binding_read_paths.push_back(watch_dir);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                (features & darwin_expected_base) != darwin_expected_base) {
                std::cerr << "darwin binding-watch apply_sandbox: " << err << std::endl;
                _exit(30);
            }
            const int kq = kqueue();
            const int wfd = open((watch_dir + "/watched.txt").c_str(), O_EVTONLY);
            if (kq < 0 || wfd < 0) {
                if (wfd >= 0)
                    close(wfd);
                if (kq >= 0)
                    close(kq);
                _exit(31);
            }
            struct kevent ev;
            EV_SET(&ev, static_cast<uintptr_t>(wfd), EVFILT_VNODE, EV_ADD | EV_CLEAR,
                   NOTE_WRITE | NOTE_ATTRIB, 0, NULL);
            const int krc = kevent(kq, &ev, 1, NULL, 0, NULL);
            close(wfd);
            close(kq);
            if (krc != 0) {
                _exit(32);
            }
            errno = 0;
            const int ufd = open((unwatched + "/secret.txt").c_str(), O_EVTONLY);
            if (ufd >= 0 || errno != EPERM) {
                if (ufd >= 0)
                    close(ufd);
                _exit(33);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin binding watch");
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 62;
    }

    if (argc == 5 && std::string(argv[1]) == "--binding-sqlite") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-bsqlite");
        require(!mode_dir.empty(), "create darwin sqlite dir");
        const std::string dbdir = mode_dir + "/dbdir";
        require(workerlet_sandbox_test::make_test_subdir(dbdir), "create darwin dbdir");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin binding sqlite probe");
        if (pid == 0) {
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.required_features = darwin_expected_base;
            cfg.binding_profiles.push_back("filesystem-read");
            cfg.binding_profiles.push_back("filesystem-write");
            cfg.binding_profiles.push_back("sqlite");
            cfg.binding_read_paths.push_back(dbdir);
            cfg.binding_write_paths.push_back(dbdir);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                (features & darwin_expected_base) != darwin_expected_base) {
                std::cerr << "darwin binding-sqlite apply_sandbox: " << err << std::endl;
                _exit(40);
            }
            const int db_fd = open((dbdir + "/test.db").c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
            const int wal_fd =
                open((dbdir + "/test.db-wal").c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
            const int shm_fd =
                open((dbdir + "/test.db-shm").c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
            if (db_fd < 0 || wal_fd < 0 || shm_fd < 0) {
                _exit(41);
            }
            struct flock fl = {};
            fl.l_type = F_WRLCK;
            fl.l_whence = SEEK_SET;
            fl.l_start = 0;
            fl.l_len = 0;
            const bool lock_ok = (fcntl(db_fd, F_SETLK, &fl) == 0);
            fl.l_type = F_UNLCK;
            (void)fcntl(db_fd, F_SETLK, &fl);
            const bool wal_ok = (write(wal_fd, "wal", 3) == 3 && fsync(wal_fd) == 0);
            bool shm_ok = false;
            if (ftruncate(shm_fd, 32768) == 0) {
                void* m = mmap(NULL, 32768, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
                if (m != MAP_FAILED) {
                    static_cast<unsigned char*>(m)[0] = 0x5Au;
                    munmap(m, 32768);
                    shm_ok = true;
                }
            }
            close(db_fd);
            close(wal_fd);
            close(shm_fd);
            if (!lock_ok || !wal_ok || !shm_ok) {
                _exit(42);
            }
            errno = 0;
            const int esc = open((mode_dir + "/outside.db").c_str(), O_CREAT | O_RDWR, 0600);
            if (esc >= 0 || errno != EPERM) {
                if (esc >= 0)
                    close(esc);
                _exit(43);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin binding sqlite");
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 63;
    }

    if (argc == 2 && std::string(argv[1]) == "--binding-network") {
        uint16_t net_port = 0;
        const int lfd = bind_darwin_loopback(&net_port);
        // Child 1: network denied when network-client profile is absent.
        {
            const pid_t pid = fork();
            require(pid >= 0, "fork darwin net-deny probe");
            if (pid == 0) {
                close(lfd);
                workerlet::SandboxConfig cfg;
                cfg.strict = true;
                cfg.allow_network_client = false;
                cfg.required_features = darwin_expected_base;
                uint32_t features = 0;
                std::string err;
                if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err)) {
                    _exit(50);
                }
                const int cs = socket(AF_INET, SOCK_STREAM, 0);
                if (cs >= 0) {
                    struct sockaddr_in dst = {};
                    dst.sin_family = AF_INET;
                    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    dst.sin_port = htons(net_port);
                    const int rc =
                        connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
                    close(cs);
                    if (rc == 0) {
                        _exit(51);
                    }
                }
                _exit(0);
            }
            int st = 0;
            require(waitpid(pid, &st, 0) == pid, "wait darwin net-deny");
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                close(lfd);
                return WIFEXITED(st) ? WEXITSTATUS(st) : 64;
            }
        }
        // Child 2: outbound connect permitted with network-client profile, inbound bind denied.
        {
            const pid_t pid = fork();
            require(pid >= 0, "fork darwin net-allow probe");
            if (pid == 0) {
                close(lfd);
                workerlet::SandboxConfig cfg;
                cfg.strict = true;
                cfg.required_features = darwin_expected_base;
                cfg.binding_profiles.push_back("network-client");
                uint32_t features = 0;
                std::string err;
                if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err)) {
                    _exit(52);
                }
                const int cs = socket(AF_INET, SOCK_STREAM, 0);
                if (cs < 0) {
                    _exit(53);
                }
                struct sockaddr_in dst = {};
                dst.sin_family = AF_INET;
                dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                dst.sin_port = htons(net_port);
                const int rc = connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
                close(cs);
                if (rc != 0) {
                    _exit(54);
                }
                const int bs = socket(AF_INET, SOCK_STREAM, 0);
                if (bs >= 0) {
                    struct sockaddr_in ba = {};
                    ba.sin_family = AF_INET;
                    ba.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    ba.sin_port = 0;
                    const int brc = bind(bs, reinterpret_cast<struct sockaddr*>(&ba), sizeof(ba));
                    close(bs);
                    if (brc == 0) {
                        _exit(55);
                    }
                }
                _exit(0);
            }
            int st = 0;
            require(waitpid(pid, &st, 0) == pid, "wait darwin net-allow");
            close(lfd);
            return WIFEXITED(st) ? WEXITSTATUS(st) : 64;
        }
    }

    if (argc == 3 && std::string(argv[1]) == "--binding-wasi") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-bwasi");
        require(!mode_dir.empty(), "create darwin wasi dir");
        const std::string wasi_ro = mode_dir + "/wasi_ro";
        require(workerlet_sandbox_test::make_test_subdir(wasi_ro), "create darwin wasi_ro");
        write_darwin_file(wasi_ro + "/input.txt", "wasi-input");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin binding wasi probe");
        if (pid == 0) {
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.required_features = darwin_expected_base;
            cfg.binding_profiles.push_back("filesystem-read");
            cfg.binding_profiles.push_back("wasi");
            cfg.binding_read_paths.push_back(wasi_ro);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                (features & darwin_expected_base) != darwin_expected_base) {
                _exit(60);
            }
            struct timespec ts = {};
            if (clock_gettime(CLOCK_REALTIME, &ts) != 0 ||
                clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
                _exit(61);
            }
            unsigned char rnd[16] = {};
            if (getentropy(rnd, sizeof(rnd)) != 0) {
                _exit(62);
            }
            const int fd = open((wasi_ro + "/input.txt").c_str(), O_RDONLY);
            char b = 0;
            if (fd < 0 || pread(fd, &b, 1, 0) != 1) {
                if (fd >= 0)
                    close(fd);
                _exit(63);
            }
            close(fd);
            // Wasm linear memory without MAP_JIT succeeds under Seatbelt.
            void* mem = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (mem == MAP_FAILED) {
                _exit(64);
            }
            static_cast<unsigned char*>(mem)[0] = 42;
            munmap(mem, 65536);
            errno = 0;
            const int out_fd = open((wasi_ro + "/out.txt").c_str(), O_CREAT | O_WRONLY, 0600);
            if (out_fd >= 0 || errno != EPERM) {
                if (out_fd >= 0)
                    close(out_fd);
                _exit(65);
            }
            void* jit =
                mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
            if (jit != MAP_FAILED) {
                munmap(jit, 4096);
                _exit(66);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin binding wasi");
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 65;
    }

    if (argc == 5 && std::string(argv[1]) == "--binding-union") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-darwin-bunion");
        require(!mode_dir.empty(), "create darwin union dir");
        const std::string ro = mode_dir + "/ro";
        const std::string rw = mode_dir + "/rw";
        require(workerlet_sandbox_test::make_test_subdir(ro) &&
                    workerlet_sandbox_test::make_test_subdir(rw),
                "create darwin union subdirs");
        write_darwin_file(ro + "/data.txt", "union-ro");
        write_darwin_file(mode_dir + "/outside.txt", "outside");
        uint16_t union_port = 0;
        const int lfd = bind_darwin_loopback(&union_port);
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin binding union probe");
        if (pid == 0) {
            close(lfd);
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.required_features = darwin_expected_base;
            cfg.binding_profiles = {"filesystem-read", "filesystem-write", "filesystem-watch",
                                    "network-client",  "sqlite",           "wasi"};
            cfg.binding_read_paths.push_back(ro);
            cfg.binding_write_paths.push_back(rw);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err) ||
                (features & darwin_expected_base) != darwin_expected_base) {
                _exit(70);
            }
            const int rfd = open((ro + "/data.txt").c_str(), O_RDONLY);
            if (rfd < 0) {
                _exit(71);
            }
            close(rfd);
            const std::string ufile = rw + "/union.txt";
            const int wfd = open(ufile.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
            if (wfd < 0 || write(wfd, "u", 1) != 1) {
                if (wfd >= 0)
                    close(wfd);
                _exit(72);
            }
            close(wfd);
            unlink(ufile.c_str());
            const int cs = socket(AF_INET, SOCK_STREAM, 0);
            if (cs < 0) {
                _exit(73);
            }
            struct sockaddr_in dst = {};
            dst.sin_family = AF_INET;
            dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            dst.sin_port = htons(union_port);
            const int crc = connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
            close(cs);
            if (crc != 0) {
                _exit(74);
            }
            errno = 0;
            const int bad_ro_w = open((ro + "/nope.txt").c_str(), O_CREAT | O_WRONLY, 0600);
            if (bad_ro_w >= 0 || errno != EPERM) {
                if (bad_ro_w >= 0)
                    close(bad_ro_w);
                _exit(75);
            }
            errno = 0;
            const int bad_out = open((mode_dir + "/outside.txt").c_str(), O_RDONLY);
            if (bad_out >= 0 || errno != EPERM) {
                if (bad_out >= 0)
                    close(bad_out);
                _exit(76);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "wait darwin binding union");
        close(lfd);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        return WIFEXITED(st) ? WEXITSTATUS(st) : 66;
    }
    if (argc != 1) {
        fail("unknown sandbox test option");
    }

    require(workerlet::darwin_phys_footprint_bytes() > 0,
            "darwin_phys_footprint_bytes must report positive footprint");

    char allowed_file[] = "/tmp/workerlet-darwin-ro-XXXXXX";
    const int afd = mkstemp(allowed_file);
    require(afd >= 0, "create allowed ro file");
    require(write(afd, "ok\n", 3) == 3, "write allowed ro file");
    close(afd);

    char denied_file[] = "/tmp/workerlet-darwin-deny-XXXXXX";
    const int dfd = mkstemp(denied_file);
    require(dfd >= 0, "create denied file");
    require(write(dfd, "no\n", 3) == 3, "write denied file");
    close(dfd);

    char sqlite_file[] = "/tmp/workerlet-darwin-db-XXXXXX";
    const int dbfd = mkstemp(sqlite_file);
    require(dbfd >= 0, "create exact SQLite file");
    close(dbfd);

    char rw_dir[] = "/tmp/workerlet-darwin-rwdir-XXXXXX";
    require(mkdtemp(rw_dir) != NULL, "create rw dir");

    // Loopback TCP listener for outbound allow vs deny checks.
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    require(listener >= 0, "create loopback listener");
    struct sockaddr_in laddr = {};
    laddr.sin_family = AF_INET;
    laddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    laddr.sin_port = 0;
    require(bind(listener, reinterpret_cast<struct sockaddr*>(&laddr), sizeof(laddr)) == 0,
            "bind loopback listener");
    require(listen(listener, 4) == 0, "listen loopback listener");
    socklen_t llen = sizeof(laddr);
    require(getsockname(listener, reinterpret_cast<struct sockaddr*>(&laddr), &llen) == 0,
            "getsockname loopback listener");
    const uint16_t listen_port = ntohs(laddr.sin_port);

    // Host AF_UNIX listener for strict-sandbox AF_UNIX connect denial checks (WL-TC-P1-4).
    const std::string darwin_unix_sock =
        "/tmp/wl-sb-unix-" + std::to_string(static_cast<long long>(getpid())) + ".sock";
    unlink(darwin_unix_sock.c_str());
    const int unix_listener = socket(AF_UNIX, SOCK_STREAM, 0);
    require(unix_listener >= 0, "create darwin AF_UNIX listener");
    struct sockaddr_un unix_laddr = {};
    unix_laddr.sun_family = AF_UNIX;
    require(darwin_unix_sock.size() < sizeof(unix_laddr.sun_path),
            "darwin AF_UNIX socket path fits sockaddr_un");
    std::memcpy(unix_laddr.sun_path, darwin_unix_sock.c_str(), darwin_unix_sock.size() + 1);
    require(bind(unix_listener, reinterpret_cast<struct sockaddr*>(&unix_laddr),
                 sizeof(unix_laddr)) == 0,
            "bind darwin AF_UNIX listener");
    require(listen(unix_listener, 4) == 0, "listen darwin AF_UNIX listener");

    // 1. Serving strict sandbox (zero network, RO file, RW dir):
    {
        int sv[2] = {-1, -1};
        require(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin serving probe");
        if (pid == 0) {
            close(sv[0]);
            close(listener);
            close(unix_listener);
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.allow_network_client = false;
            cfg.file_descriptor_limit = 64;
            cfg.required_features = WORKERLET_SANDBOX_FEATURE_DARWIN_STRICT_BASE;
            cfg.read_only_paths.push_back(allowed_file);
            cfg.binding_write_paths.push_back(rw_dir);
            cfg.binding_profiles.push_back("sqlite");
            cfg.binding_write_paths.push_back(sqlite_file);
            uint32_t features = 0, ll_abi = 99, sc_mode = 99;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, &ll_abi, &sc_mode, &err)) {
                std::cerr << "darwin apply_sandbox failed: " << err << std::endl;
                _exit(10);
            }
            if ((features & WORKERLET_SANDBOX_FEATURE_DARWIN_STRICT_BASE) !=
                    WORKERLET_SANDBOX_FEATURE_DARWIN_STRICT_BASE ||
                ll_abi != 0 || sc_mode != 0) {
                _exit(11);
            }
            // Inherited AF_UNIX socketpair still works without network-outbound.
            const char ping = 'P';
            if (write(sv[1], &ping, 1) != 1) {
                _exit(12);
            }
            // Authorized RO file succeeds.
            const int ro = open(allowed_file, O_RDONLY);
            if (ro < 0) {
                _exit(13);
            }
            close(ro);
            // Unauthorized file read fails.
            if (open(denied_file, O_RDONLY) >= 0) {
                _exit(14);
            }
            if (open("/etc/passwd", O_RDONLY) >= 0) {
                _exit(15);
            }
            const int exact = open(sqlite_file, O_RDWR);
            if (exact < 0) {
                _exit(31);
            }
            close(exact);
            for (const char* suffix : {"-wal", "-shm", "-journal"}) {
                const std::string sibling = std::string(sqlite_file) + suffix;
                if (open(sibling.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600) >= 0) {
                    unlink(sibling.c_str());
                    _exit(32);
                }
            }
            // Authorized RW dir write succeeds.
            const std::string good_write = std::string(rw_dir) + "/ok.txt";
            const int gw = open(good_write.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (gw < 0) {
                _exit(16);
            }
            close(gw);
            unlink(good_write.c_str());
            // Unauthorized write outside RW dir fails.
            const int bw =
                open("/tmp/workerlet-darwin-escape.tmp", O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (bw >= 0) {
                close(bw);
                unlink("/tmp/workerlet-darwin-escape.tmp");
                _exit(17);
            }
            // fork() denied.
            const pid_t sub = fork();
            if (sub == 0) {
                _exit(0);
            }
            if (sub > 0) {
                _exit(18);
            }
            // Dynamic code generation (MAP_JIT on all Darwin; RWX also on arm64) denied.
            void* jit = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                             MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
            if (jit != MAP_FAILED) {
                munmap(jit, 4096);
                _exit(19);
            }
#if defined(__aarch64__)
            void* rwx =
                mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (rwx != MAP_FAILED) {
                munmap(rwx, 4096);
                _exit(19);
            }
#endif
            // Outbound TCP connect denied when !allow_network_client.
            const int cs = socket(AF_INET, SOCK_STREAM, 0);
            if (cs >= 0) {
                struct sockaddr_in dst = {};
                dst.sin_family = AF_INET;
                dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                dst.sin_port = htons(listen_port);
                const int crc = connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst));
                close(cs);
                if (crc == 0) {
                    _exit(20);
                }
            }
            // Inbound bind denied.
            const int bs = socket(AF_INET, SOCK_STREAM, 0);
            if (bs >= 0) {
                struct sockaddr_in ba = {};
                ba.sin_family = AF_INET;
                ba.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                ba.sin_port = 0;
                const int brc = bind(bs, reinterpret_cast<struct sockaddr*>(&ba), sizeof(ba));
                close(bs);
                if (brc == 0) {
                    _exit(21);
                }
            }
            // AF_UNIX connect to host socket denied under Seatbelt (WL-TC-P1-4).
            const int us = socket(AF_UNIX, SOCK_STREAM, 0);
            if (us >= 0) {
                struct sockaddr_un uaddr = {};
                uaddr.sun_family = AF_UNIX;
                std::memcpy(uaddr.sun_path, darwin_unix_sock.c_str(), darwin_unix_sock.size() + 1);
                errno = 0;
                const int urc =
                    connect(us, reinterpret_cast<struct sockaddr*>(&uaddr), sizeof(uaddr));
                const int uerr = errno;
                close(us);
                if (urc == 0 || (uerr != EPERM && uerr != EACCES)) {
                    _exit(22);
                }
            }
            _exit(0);
        }
        close(sv[1]);
        char pong = 0;
        require(read(sv[0], &pong, 1) == 1 && pong == 'P', "darwin inherited socketpair echo");
        close(sv[0]);
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "waitpid darwin serving probe");
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fail(std::string("darwin serving strict sandbox probe failed: exited=") +
                 std::to_string(WIFEXITED(st) ? 1 : 0) +
                 " code=" + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st)));
        }
    }

    // 2. Serving strict sandbox with allow_network_client == true:
    {
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin net probe");
        if (pid == 0) {
            close(listener);
            close(unix_listener);
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.allow_network_client = true;
            cfg.file_descriptor_limit = 64;
            cfg.required_features = WORKERLET_SANDBOX_FEATURE_DARWIN_STRICT_BASE;
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err)) {
                std::cerr << "darwin net apply_sandbox failed: " << err << std::endl;
                _exit(30);
            }
            struct addrinfo hints = {};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            struct addrinfo* res = NULL;
            if (getaddrinfo("localhost", NULL, &hints, &res) != 0 || res == NULL) {
                _exit(31);
            }
            freeaddrinfo(res);
            const int cs = socket(AF_INET, SOCK_STREAM, 0);
            if (cs < 0) {
                _exit(32);
            }
            struct sockaddr_in dst = {};
            dst.sin_family = AF_INET;
            dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            dst.sin_port = htons(listen_port);
            if (connect(cs, reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst)) != 0) {
                close(cs);
                _exit(33);
            }
            close(cs);
            // Inbound bind STILL denied even when allow_network_client == true.
            const int bs = socket(AF_INET, SOCK_STREAM, 0);
            if (bs >= 0) {
                struct sockaddr_in ba = {};
                ba.sin_family = AF_INET;
                ba.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                ba.sin_port = 0;
                const int brc = bind(bs, reinterpret_cast<struct sockaddr*>(&ba), sizeof(ba));
                close(bs);
                if (brc == 0) {
                    _exit(34);
                }
            }
            // Arbitrary host AF_UNIX connect STILL denied even with allow_network_client == true.
            const int us = socket(AF_UNIX, SOCK_STREAM, 0);
            if (us >= 0) {
                struct sockaddr_un uaddr = {};
                uaddr.sun_family = AF_UNIX;
                std::memcpy(uaddr.sun_path, darwin_unix_sock.c_str(), darwin_unix_sock.size() + 1);
                errno = 0;
                const int urc =
                    connect(us, reinterpret_cast<struct sockaddr*>(&uaddr), sizeof(uaddr));
                const int uerr = errno;
                close(us);
                if (urc == 0 || (uerr != EPERM && uerr != EACCES)) {
                    _exit(35);
                }
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "waitpid darwin net probe");
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fail(std::string("darwin allow_network_client probe failed: exited=") +
                 std::to_string(WIFEXITED(st) ? 1 : 0) +
                 " code=" + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st)));
        }
    }

    // 3. Pure-compute compile sandbox (apply_compile_sandbox(true)):
    {
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin compile probe");
        if (pid == 0) {
            close(listener);
            close(unix_listener);
            std::string err;
            if (!workerlet::apply_compile_sandbox(true, &err)) {
                std::cerr << "darwin apply_compile_sandbox failed: " << err << std::endl;
                _exit(40);
            }
            if (open("/dev/urandom", O_RDONLY) >= 0) {
                _exit(41);
            }
            if (open(allowed_file, O_RDONLY) >= 0) {
                _exit(42);
            }
            const pid_t sub = fork();
            if (sub == 0)
                _exit(0);
            if (sub > 0)
                _exit(43);
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "waitpid darwin compile probe");
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fail(std::string("darwin compile strict sandbox probe failed: exited=") +
                 std::to_string(WIFEXITED(st) ? 1 : 0) +
                 " code=" + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st)));
        }
    }

    // 4. Inspector strict sandbox (PT_DENY_ATTACH exempted, Seatbelt + dynamic-code-generation enforced):
    {
        const pid_t pid = fork();
        require(pid >= 0, "fork darwin inspector probe");
        if (pid == 0) {
            close(listener);
            close(unix_listener);
            workerlet::SandboxConfig cfg;
            cfg.strict = true;
            cfg.inspector_enabled = true;
            cfg.file_descriptor_limit = 64;
            cfg.required_features = workerlet::platform_strict_base_features(true);
            uint32_t features = 0;
            std::string err;
            if (!workerlet::apply_sandbox(cfg, &features, NULL, NULL, &err)) {
                std::cerr << "darwin inspector apply_sandbox failed: " << err << std::endl;
                _exit(50);
            }
            if ((features & WORKERLET_SANDBOX_FEATURE_SEATBELT) == 0 ||
                (features & WORKERLET_SANDBOX_FEATURE_NO_NEW_PRIVS) != 0) {
                _exit(51);
            }
            if (open(denied_file, O_RDONLY) >= 0) {
                _exit(52);
            }
            void* jit = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                             MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
            if (jit != MAP_FAILED) {
                munmap(jit, 4096);
                _exit(53);
            }
            _exit(0);
        }
        int st = 0;
        require(waitpid(pid, &st, 0) == pid, "waitpid darwin inspector probe");
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fail(std::string("darwin inspector strict sandbox probe failed: exited=") +
                 std::to_string(WIFEXITED(st) ? 1 : 0) +
                 " code=" + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st)));
        }
    }

    close(unix_listener);
    unlink(darwin_unix_sock.c_str());
    close(listener);
    unlink(allowed_file);
    unlink(denied_file);
    unlink(sqlite_file);
    rmdir(rw_dir);

    // 5. macOS workerlet:fs /tmp <-> /private/tmp canonicalization & cross-alias DENY (WL-WM-P1-2):
    {
        const std::string alias_dir =
            "/tmp/wl-darwin-fs-" + std::to_string(static_cast<long long>(getpid()));
        const std::string private_dir = "/private" + alias_dir;
        workerlet_sandbox_test::remove_test_tree(private_dir);
        require(mkdir(alias_dir.c_str(), 0700) == 0, "create darwin /tmp fs probe dir");
        require(mkdir((alias_dir + "/secret").c_str(), 0700) == 0,
                "create darwin /tmp fs secret subdir");
        write_darwin_file(alias_dir + "/hello.txt", "hello-darwin");
        write_darwin_file(alias_dir + "/secret/token.txt", "top-secret");

        const std::string fs_probe_js =
            "import { fs } from 'workerlet:fs';\n"
            "const aliasDir = '" +
            alias_dir +
            "';\n"
            "const privateDir = '" +
            private_dir +
            "';\n"
            "export default { fetch() {\n"
            "  const readAlias = fs.readText(aliasDir + '/hello.txt');\n"
            "  const readPrivate = fs.readText(privateDir + '/hello.txt');\n"
            "  const statDirAlias = fs.stat(aliasDir);\n"
            "  const statFileAlias = fs.stat(aliasDir + '/hello.txt');\n"
            "  let denyAlias = false;\n"
            "  try { fs.readText(aliasDir + '/secret/token.txt'); }\n"
            "  catch (e) { denyAlias = String(e).includes('filesystem access denied'); }\n"
            "  let denyPrivate = false;\n"
            "  try { fs.readText(privateDir + '/secret/token.txt'); }\n"
            "  catch (e) { denyPrivate = String(e).includes('filesystem access denied'); }\n"
            "  return new Response([\n"
            "    readAlias === 'hello-darwin',\n"
            "    readPrivate === 'hello-darwin',\n"
            "    statDirAlias.type === 'directory',\n"
            "    statFileAlias.type === 'file' && statFileAlias.size === 12,\n"
            "    denyAlias,\n"
            "    denyPrivate\n"
            "  ].join('|'));\n"
            "} };\n";

        const std::string res_alias_allow =
            run_strict_fs_worker_probe({{WORKERLET_PERMISSION_ALLOW, 1, alias_dir},
                                        {WORKERLET_PERMISSION_DENY, 2, private_dir + "/secret"}},
                                       fs_probe_js);
        if (res_alias_allow != "true|true|true|true|true|true") {
            workerlet_sandbox_test::remove_test_tree(private_dir);
            fail("darwin /tmp allow + /private/tmp deny failed: " + res_alias_allow);
        }

        const std::string res_private_allow =
            run_strict_fs_worker_probe({{WORKERLET_PERMISSION_ALLOW, 1, private_dir},
                                        {WORKERLET_PERMISSION_DENY, 2, alias_dir + "/secret"}},
                                       fs_probe_js);
        workerlet_sandbox_test::remove_test_tree(private_dir);
        if (res_private_allow != "true|true|true|true|true|true") {
            fail("darwin /private/tmp allow + /tmp deny failed: " + res_private_allow);
        }
    }
#elif defined(_WIN32)
    if (argc == 2 && std::string(argv[1]) == "--namespaces") {
        return 77;
    }
    if (argc == 5 && std::string(argv[1]) == "--win32-binding-child") {
        const uint16_t child_port = static_cast<uint16_t>(std::strtoul(argv[4], NULL, 10));
        return run_win32_binding_child(argv[2], argv[3], child_port);
    }
    if (argc == 2 && std::string(argv[1]) == "--binding-setup-error") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-setup-err");
        require(!mode_dir.empty(), "create win32 setup-error dir");
        const std::string medium_rw = mode_dir + "/medium_rw";
        const std::string real_dir = mode_dir + "/real_dir";
        const std::string junc_dir = mode_dir + "/junc_dir";
        require(workerlet_sandbox_test::make_test_subdir(medium_rw) &&
                    workerlet_sandbox_test::make_test_subdir(real_dir),
                "create win32 setup-error subdirs");
        require(workerlet_sandbox_test::grant_win32_low_il_writable_dir(medium_rw, false),
                "grant medium_rw DACL without Low-IL");
        require(workerlet_sandbox_test::grant_win32_low_il_writable_dir(real_dir, true),
                "grant real_dir Low-IL");
        require(workerlet_sandbox_test::create_win32_directory_junction(junc_dir, real_dir),
                "create win32 junction fixture");
        std::string child_err;
        const int ec = spawn_win32_binding_child("setup-error", mode_dir, true, 0, &child_err);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding setup-error failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-write") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-bwrite");
        require(!mode_dir.empty(), "create win32 write dir");
        const std::string rw = mode_dir + "/rw";
        const std::string ro = mode_dir + "/ro";
        require(workerlet_sandbox_test::make_test_subdir(rw) &&
                    workerlet_sandbox_test::make_test_subdir(ro),
                "create win32 rw/ro subdirs");
        require(workerlet_sandbox_test::grant_win32_low_il_writable_dir(rw, true),
                "stamp Low-IL writable rw dir");
        write_test_file_bytes(ro + "/existing.txt", "ro-data");
        std::string child_err;
        const int ec = spawn_win32_binding_child("write", mode_dir, true, 0, &child_err);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding-write failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--binding-read") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-bread");
        require(!mode_dir.empty(), "create win32 read dir");
        const std::string ro = mode_dir + "/ro";
        require(workerlet_sandbox_test::make_test_subdir(ro), "create win32 ro subdir");
        write_test_file_bytes(ro + "/data.txt", "allowed-read");
        std::string child_err;
        const int ec = spawn_win32_binding_child("read", mode_dir, true, 0, &child_err);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding-read failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-watch") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-bwatch");
        require(!mode_dir.empty(), "create win32 watch dir");
        const std::string watch_dir = mode_dir + "/watch";
        require(workerlet_sandbox_test::make_test_subdir(watch_dir), "create win32 watch subdir");
        write_test_file_bytes(watch_dir + "/watched.txt", "watch");
        std::string child_err;
        const int ec = spawn_win32_binding_child("watch", mode_dir, true, 0, &child_err);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding-watch failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 5 && std::string(argv[1]) == "--binding-sqlite") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-bsqlite");
        require(!mode_dir.empty(), "create win32 sqlite dir");
        const std::string dbdir = mode_dir + "/dbdir";
        const std::string outside = mode_dir + "/outside";
        require(workerlet_sandbox_test::make_test_subdir(dbdir) &&
                    workerlet_sandbox_test::make_test_subdir(outside),
                "create win32 sqlite subdirs");
        require(workerlet_sandbox_test::grant_win32_low_il_writable_dir(dbdir, true),
                "stamp Low-IL writable dbdir");
        std::string child_err;
        const int ec = spawn_win32_binding_child("sqlite", mode_dir, true, 0, &child_err);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding-sqlite failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--binding-network") {
        require(workerlet::win32::ensure_winsock(), "ensure_winsock for binding-network");
        const SOCKET lfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        require(lfd != INVALID_SOCKET, "create win32 loopback listener");
        struct sockaddr_in laddr = {};
        laddr.sin_family = AF_INET;
        laddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        laddr.sin_port = 0;
        require(bind(lfd, reinterpret_cast<struct sockaddr*>(&laddr), sizeof(laddr)) == 0,
                "bind win32 loopback listener");
        require(listen(lfd, 4) == 0, "listen win32 loopback listener");
        int llen = static_cast<int>(sizeof(laddr));
        require(getsockname(lfd, reinterpret_cast<struct sockaddr*>(&laddr), &llen) == 0,
                "getsockname win32 loopback listener");
        const uint16_t net_port = ntohs(laddr.sin_port);
        std::string child_err;
        const int ec = spawn_win32_binding_child("network", ".", false, net_port, &child_err);
        closesocket(lfd);
        if (ec != 0) {
            fail("win32 binding-network failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-wasi") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-bwasi");
        require(!mode_dir.empty(), "create win32 wasi dir");
        const std::string wasi_ro = mode_dir + "/wasi_ro";
        require(workerlet_sandbox_test::make_test_subdir(wasi_ro), "create win32 wasi_ro");
        write_test_file_bytes(wasi_ro + "/input.txt", "wasi-input");
        std::string child_err;
        const int ec = spawn_win32_binding_child("wasi", mode_dir, true, 0, &child_err);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding-wasi failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 5 && std::string(argv[1]) == "--binding-union") {
        const std::string mode_dir =
            workerlet_sandbox_test::make_unique_test_dir("workerlet-win-bunion");
        require(!mode_dir.empty(), "create win32 union dir");
        const std::string ro = mode_dir + "/ro";
        const std::string rw = mode_dir + "/rw";
        require(workerlet_sandbox_test::make_test_subdir(ro) &&
                    workerlet_sandbox_test::make_test_subdir(rw),
                "create win32 union subdirs");
        require(workerlet_sandbox_test::grant_win32_low_il_writable_dir(rw, true),
                "stamp Low-IL writable union rw dir");
        write_test_file_bytes(ro + "/data.txt", "union-ro");
        require(workerlet::win32::ensure_winsock(), "ensure_winsock for binding-union");
        const SOCKET lfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        require(lfd != INVALID_SOCKET, "create win32 union listener");
        struct sockaddr_in laddr = {};
        laddr.sin_family = AF_INET;
        laddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        laddr.sin_port = 0;
        require(bind(lfd, reinterpret_cast<struct sockaddr*>(&laddr), sizeof(laddr)) == 0,
                "bind win32 union listener");
        require(listen(lfd, 4) == 0, "listen win32 union listener");
        int llen = static_cast<int>(sizeof(laddr));
        require(getsockname(lfd, reinterpret_cast<struct sockaddr*>(&laddr), &llen) == 0,
                "getsockname win32 union listener");
        const uint16_t union_port = ntohs(laddr.sin_port);
        std::string child_err;
        const int ec = spawn_win32_binding_child("union", mode_dir, true, union_port, &child_err);
        closesocket(lfd);
        workerlet_sandbox_test::remove_test_tree(mode_dir);
        if (ec != 0) {
            fail("win32 binding-union failed with code " + std::to_string(ec) +
                 (child_err.empty() ? "" : (": " + child_err)));
        }
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--win32-child-unrestricted") {
        workerlet::SandboxConfig cfg;
        cfg.strict = true;
        cfg.address_space_limit = 256ULL * 1024ULL * 1024ULL;
        cfg.file_descriptor_limit = 64;
        cfg.required_features = WORKERLET_SANDBOX_FEATURE_WINDOWS_STRICT_BASE;
        uint32_t features = 0, ll_abi = 0, sc_mode = 0;
        std::string err;
        const bool ok = workerlet::apply_sandbox(cfg, &features, &ll_abi, &sc_mode, &err);
#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
        if (ok) {
            std::cerr << "win32 unrestricted child unexpectedly passed strict apply_sandbox"
                      << std::endl;
            return 20;
        }
        if ((features & WORKERLET_SANDBOX_FEATURE_RESTRICTED_TOKEN) != 0) {
            std::cerr << "win32 unrestricted child falsely reported RESTRICTED_TOKEN" << std::endl;
            return 21;
        }
#else
        (void)ok;
#endif
        return 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--win32-child") {
        const std::string secret_path = argv[2];
        const std::string unix_sock_path = argv[3];
        workerlet::SandboxConfig cfg;
        cfg.strict = true;
        cfg.address_space_limit = 256ULL * 1024ULL * 1024ULL;
        cfg.file_descriptor_limit = 64;
        cfg.required_features = WORKERLET_SANDBOX_FEATURE_WINDOWS_STRICT_BASE;
        uint32_t features = 0, ll_abi = 99, sc_mode = 99;
        std::string err;
        if (!workerlet::apply_sandbox(cfg, &features, &ll_abi, &sc_mode, &err)) {
            std::cerr << "win32 apply_sandbox failed: " << err << std::endl;
            return 10;
        }
        if ((features & WORKERLET_SANDBOX_FEATURE_WINDOWS_STRICT_BASE) !=
                WORKERLET_SANDBOX_FEATURE_WINDOWS_STRICT_BASE ||
            ll_abi != 0 || sc_mode != 0) {
            return 11;
        }
        // Verify token is restricted with 0 privileges and <= Low IL.
        bool restricted = false;
        DWORD rid = 0xFFFFFFFFu, privs = 0xFFFFFFFFu;
        if (!workerlet::win32_sandbox::query_current_token_state(&restricted, &rid, &privs, &err) ||
            !restricted || rid > SECURITY_MANDATORY_LOW_RID || privs != 0) {
            return 12;
        }
        // Verify %USERPROFILE% secret read fails with ERROR_ACCESS_DENIED (5).
        HANDLE hr = CreateFileA(secret_path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hr != INVALID_HANDLE_VALUE) {
            CloseHandle(hr);
            return 13;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 14;
        }
        // Verify disk write fails with ERROR_ACCESS_DENIED (5).
        const std::string write_probe = secret_path + ".write";
        HANDLE hw = CreateFileA(write_probe.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        if (hw != INVALID_HANDLE_VALUE) {
            CloseHandle(hw);
            DeleteFileA(write_probe.c_str());
            return 15;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) {
            return 16;
        }
#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
        // Verify RWX dynamic code fails with ERROR_DYNAMIC_CODE_BLOCKED (1655).
        void* rwx = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (rwx != NULL) {
            VirtualFree(rwx, 0, MEM_RELEASE);
            return 17;
        }
        if (GetLastError() != ERROR_DYNAMIC_CODE_BLOCKED) {
            return 18;
        }
#endif
        // Verify child process creation fails (ERROR_CHILD_PROCESS_BLOCKED=367 or
        // ERROR_NOT_ENOUGH_QUOTA=1816).
        STARTUPINFOA csi;
        std::memset(&csi, 0, sizeof(csi));
        csi.cb = sizeof(csi);
        PROCESS_INFORMATION cpi;
        std::memset(&cpi, 0, sizeof(cpi));
        char child_cmd[] = "cmd.exe /c exit 0";
        if (CreateProcessA(NULL, child_cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &csi,
                           &cpi)) {
            TerminateProcess(cpi.hProcess, 1);
            CloseHandle(cpi.hThread);
            CloseHandle(cpi.hProcess);
            return 19;
        }
        // Verify strict sandbox (Restricted Token + Low-IL) cannot connect to a
        // host AF_UNIX socket protected by owner-only DACL (WL-TC-P1-4).
        if (!workerlet::win32::ensure_winsock()) {
            return 20;
        }
        const SOCKET us = socket(AF_UNIX, SOCK_STREAM, 0);
        if (us != INVALID_SOCKET) {
            SOCKADDR_UN uaddr = {};
            uaddr.sun_family = AF_UNIX;
            if (unix_sock_path.size() >= sizeof(uaddr.sun_path)) {
                closesocket(us);
                return 21;
            }
            std::memcpy(uaddr.sun_path, unix_sock_path.c_str(), unix_sock_path.size() + 1);
            const int urc = connect(us, reinterpret_cast<struct sockaddr*>(&uaddr), sizeof(uaddr));
            const int wsa_err = WSAGetLastError();
            closesocket(us);
            if (urc == 0) {
                return 22;
            }
            if (wsa_err != WSAEACCES && wsa_err != WSAECONNREFUSED) {
                std::cerr << "win32 AF_UNIX connect unexpected wsa_err=" << wsa_err << std::endl;
                return 23;
            }
        }
        return 0;
    }
    if (argc != 1) {
        fail("unknown sandbox test option");
    }
    check_write_directory_label(L"S:(ML;OICI;NW;;;LW)", true);
    check_write_directory_label(L"S:(ML;OICIIO;NW;;;LW)", false);
    char up[MAX_PATH] = {};
    require(GetEnvironmentVariableA("USERPROFILE", up, MAX_PATH) > 0, "USERPROFILE env");
    const std::string secret_path = std::string(up) + "\\workerlet_test_sandbox_secret.txt";
    {
        HANDLE f = CreateFileA(secret_path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        require(f != INVALID_HANDLE_VALUE, "create secret fixture");
        DWORD w = 0;
        require(WriteFile(f, "secret", 6, &w, NULL) && w == 6, "write secret fixture");
        CloseHandle(f);
    }
    require(workerlet::win32::ensure_winsock(), "ensure_winsock for win32 AF_UNIX probe");
    const std::string unix_sock_path =
        std::string(up) + "\\wl_sb_" + std::to_string(GetCurrentProcessId()) + ".sock";
    DeleteFileA(unix_sock_path.c_str());
    const SOCKET unix_listener = socket(AF_UNIX, SOCK_STREAM, 0);
    require(unix_listener != INVALID_SOCKET, "create win32 AF_UNIX listener");
    {
        SOCKADDR_UN uaddr = {};
        uaddr.sun_family = AF_UNIX;
        require(unix_sock_path.size() < sizeof(uaddr.sun_path),
                "win32 AF_UNIX socket path fits SOCKADDR_UN");
        std::memcpy(uaddr.sun_path, unix_sock_path.c_str(), unix_sock_path.size() + 1);
        require(bind(unix_listener, reinterpret_cast<struct sockaddr*>(&uaddr), sizeof(uaddr)) == 0,
                "bind win32 AF_UNIX listener");
        require(listen(unix_listener, 4) == 0, "listen win32 AF_UNIX listener");
    }
    char self_exe[MAX_PATH] = {};
    require(GetModuleFileNameA(NULL, self_exe, MAX_PATH) > 0, "GetModuleFileNameA");
    workerlet::win32_sandbox::StrictTokenOptions tok_opts;
    HANDLE primary = NULL;
    HANDLE outer_job = NULL;
    std::string win_err;
    require(workerlet::win32_sandbox::create_strict_primary_token(tok_opts, &primary, &win_err),
            "create_strict_primary_token");
    require(workerlet::win32_sandbox::create_strict_job_object(256ULL * 1024ULL * 1024ULL, true,
                                                               &outer_job, &win_err),
            "create_strict_job_object");
    SECURITY_ATTRIBUTES psa = {};
    psa.nLength = sizeof(psa);
    psa.bInheritHandle = TRUE;
    HANDLE err_rd = NULL, err_wr = NULL;
    require(CreatePipe(&err_rd, &err_wr, &psa, 0) != FALSE, "CreatePipe");
    SetHandleInformation(err_rd, HANDLE_FLAG_INHERIT, 0);
    std::string cmd = std::string("\"") + self_exe + "\" --win32-child \"" + secret_path + "\" \"" +
                      unix_sock_path + "\"";
    STARTUPINFOA si;
    std::memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = err_wr;
    si.hStdError = err_wr;
    PROCESS_INFORMATION pi;
    std::memset(&pi, 0, sizeof(pi));
    const BOOL ok = CreateProcessAsUserA(primary, self_exe, &cmd[0], NULL, NULL, TRUE,
                                         DETACHED_PROCESS | CREATE_SUSPENDED, NULL, NULL, &si, &pi);
    CloseHandle(primary);
    CloseHandle(err_wr);
    require(ok != FALSE, "CreateProcessAsUserA win32 sandbox probe");
    require(AssignProcessToJobObject(outer_job, pi.hProcess) != FALSE, "AssignProcessToJobObject");
    require(ResumeThread(pi.hThread) != static_cast<DWORD>(-1), "ResumeThread");
    CloseHandle(pi.hThread);
    require(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0, "wait win32 probe");
    std::string child_err;
    char ebuf[512];
    DWORD er = 0;
    while (ReadFile(err_rd, ebuf, sizeof(ebuf), &er, NULL) && er > 0) {
        child_err.append(ebuf, er);
    }
    CloseHandle(err_rd);
    DWORD ec = 999;
    require(GetExitCodeProcess(pi.hProcess, &ec) != FALSE, "GetExitCodeProcess");
    CloseHandle(pi.hProcess);
    CloseHandle(outer_job);
    // Verify path_requires_current_user_read() uses real kernel DACL probe
    // instead of lexical USERPROFILE prefix matching (even with USERPROFILE unset).
    {
        require(workerlet::win32_sandbox::path_requires_current_user_read(secret_path),
                "path_requires_current_user_read must detect USERPROFILE file");
        const std::string saved_up(up);
        require(SetEnvironmentVariableA("USERPROFILE", NULL) != FALSE, "unset USERPROFILE");
        const bool secret_without_env =
            workerlet::win32_sandbox::path_requires_current_user_read(secret_path);
        const bool sys_without_env = workerlet::win32_sandbox::path_requires_current_user_read(
            "C:/Windows/System32/kernel32.dll");
        const bool missing_without_env = workerlet::win32_sandbox::path_requires_current_user_read(
            "C:/workerlet_definitely_nonexistent_probe_file_12345.txt");
        (void)SetEnvironmentVariableA("USERPROFILE", saved_up.c_str());
        require(secret_without_env,
                "path_requires_current_user_read must still detect user-owned path when "
                "USERPROFILE is unset");
        require(!sys_without_env,
                "path_requires_current_user_read must return false for Users-readable system path");
        require(!missing_without_env,
                "path_requires_current_user_read must fail closed for nonexistent path");
    }
    DeleteFileA(secret_path.c_str());
    closesocket(unix_listener);
    DeleteFileA(unix_sock_path.c_str());
    if (ec != 0) {
        fail(std::string("win32 sandbox probe failed with code ") + std::to_string(ec) +
             (child_err.empty() ? "" : (": " + child_err)));
    }
    // Windows workerlet:fs directory stat, NTFS 8.3 short-name DENY, and ADS/trailing
    // space/dot validation regressions (WL-WM-P1-1 & WL-WM-P2-3).
    {
        const std::string fs_dir = workerlet_sandbox_test::make_unique_test_dir("workerlet-win-fs");
        require(!fs_dir.empty(), "create win32 fs regression dir");
        const std::string sub_dir = fs_dir + "/sub";
        const std::string secret_dir = fs_dir + "/secret-directory";
        require(workerlet_sandbox_test::make_test_subdir(sub_dir) &&
                    workerlet_sandbox_test::make_test_subdir(secret_dir),
                "create win32 fs regression subdirs");
        write_test_file_bytes(fs_dir + "/hello.txt", "hello-win");
        write_test_file_bytes(sub_dir + "/nested.txt", "nested");
        write_test_file_bytes(secret_dir + "/api.key", "top-secret-key");

        std::string short_leaf_name;
        std::string short_secret_dir;
        const std::wstring secret_dir_w = to_win32_wide_path(secret_dir);
        const DWORD short_needed = GetShortPathNameW(secret_dir_w.c_str(), NULL, 0);
        if (short_needed > 0) {
            std::wstring short_w(static_cast<size_t>(short_needed), L'\0');
            const DWORD short_written =
                GetShortPathNameW(secret_dir_w.c_str(), &short_w[0], short_needed);
            if (short_written > 0 && short_written < short_needed) {
                short_w.resize(static_cast<size_t>(short_written));
                const size_t last_sep = short_w.find_last_of(L"\\/");
                const std::wstring short_leaf_w =
                    (last_sep == std::wstring::npos) ? short_w : short_w.substr(last_sep + 1);
                std::string short_leaf;
                if (workerlet::win32::wide_to_utf8(short_leaf_w, &short_leaf) &&
                    !short_leaf.empty() && short_leaf != "secret-directory") {
                    // Combine the long granted parent with ONLY the 8.3 short
                    // leaf name so lexical policy matches ALLOW fs_dir and
                    // GetFinalPathNameByHandleW re-verification is what blocks it.
                    short_leaf_name = short_leaf;
                    short_secret_dir = fs_dir + "/" + short_leaf;
                }
            }
        }

        const std::string fs_probe_js =
            "import { fs } from 'workerlet:fs';\n"
            "const root = '" +
            fs_dir +
            "';\n"
            "const shortSecretDir = '" +
            short_secret_dir +
            "';\n"
            "export default { fetch() {\n"
            "  const rootStat = fs.stat(root);\n"
            "  const subStat = fs.stat(root + '/sub');\n"
            "  const fileStat = fs.stat(root + '/hello.txt');\n"
            "  const text = fs.readText(root + '/hello.txt');\n"
            "  let denyDir = false;\n"
            "  try { fs.stat(root + '/secret-directory'); }\n"
            "  catch (e) { denyDir = String(e).includes('filesystem access denied'); }\n"
            "  let denyFile = false;\n"
            "  try { fs.readText(root + '/secret-directory/api.key'); }\n"
            "  catch (e) { denyFile = String(e).includes('filesystem access denied'); }\n"
            "  let denyShort = true;\n"
            "  if (shortSecretDir.length > 0) {\n"
            "    let shortStatBlocked = false;\n"
            "    try { fs.stat(shortSecretDir); } catch (_) { shortStatBlocked = true; }\n"
            "    let shortReadBlocked = false;\n"
            "    try { fs.readText(shortSecretDir + '/api.key'); } catch (_) { shortReadBlocked = true; }\n"
            "    let shortListBlocked = false;\n"
            "    try { fs.list(shortSecretDir); } catch (_) { shortListBlocked = true; }\n"
            "    denyShort = shortStatBlocked && shortReadBlocked && shortListBlocked;\n"
            "  }\n"
            "  let adsRejected = false;\n"
            "  try { fs.readText(root + '/hello.txt:stream'); }\n"
            "  catch (e) { adsRejected = String(e).includes('invalid filesystem path'); }\n"
            "  let spaceRejected = false;\n"
            "  try { fs.readText(root + '/hello.txt '); }\n"
            "  catch (e) { spaceRejected = String(e).includes('invalid filesystem path'); }\n"
            "  let dotRejected = false;\n"
            "  try { fs.readText(root + '/hello.txt.'); }\n"
            "  catch (e) { dotRejected = String(e).includes('invalid filesystem path'); }\n"
            "  return new Response([\n"
            "    rootStat.type === 'directory' && rootStat.size === 0,\n"
            "    subStat.type === 'directory',\n"
            "    fileStat.type === 'file' && fileStat.size === 9,\n"
            "    text === 'hello-win',\n"
            "    denyDir && denyFile && denyShort,\n"
            "    adsRejected && spaceRejected && dotRejected\n"
            "  ].join('|'));\n"
            "} };\n";

        const std::string fs_res = run_strict_fs_worker_probe(
            {{WORKERLET_PERMISSION_ALLOW, 1, fs_dir}, {WORKERLET_PERMISSION_DENY, 2, secret_dir}},
            fs_probe_js);
        if (fs_res != "true|true|true|true|true|true") {
            workerlet_sandbox_test::remove_test_tree(fs_dir);
            fail("win32 workerlet:fs directory stat / short-name / path check failed: " + fs_res);
        }

        // R3-P1-1: lowercase/mixed-case ALLOW rule must still succeed after
        // GetFinalPathNameByHandleW returns canonical NTFS on-disk casing,
        // while DENY (including 8.3 short-name bypass) remains blocked.
        std::string mixed_fs_dir = fs_dir;
        for (size_t i = 3; i < mixed_fs_dir.size(); ++i) {
            mixed_fs_dir[i] =
                static_cast<char>(std::tolower(static_cast<unsigned char>(mixed_fs_dir[i])));
        }
        if (mixed_fs_dir == fs_dir) {
            const size_t leaf_pos = mixed_fs_dir.rfind('/');
            if (leaf_pos != std::string::npos && leaf_pos + 1 < mixed_fs_dir.size()) {
                mixed_fs_dir[leaf_pos + 1] = static_cast<char>(
                    std::toupper(static_cast<unsigned char>(mixed_fs_dir[leaf_pos + 1])));
            }
        }
        const std::string mixed_short_secret_dir =
            short_leaf_name.empty() ? std::string() : (mixed_fs_dir + "/" + short_leaf_name);
        const std::string mixed_probe_js =
            "import { fs } from 'workerlet:fs';\n"
            "const root = '" +
            mixed_fs_dir +
            "';\n"
            "const shortSecretDir = '" +
            mixed_short_secret_dir +
            "';\n"
            "export default { fetch() {\n"
            "  const rootStat = fs.stat(root);\n"
            "  const text = fs.readText(root + '/hello.txt');\n"
            "  let denyDir = false;\n"
            "  try { fs.stat(root + '/secret-directory'); } catch (_) { denyDir = true; }\n"
            "  let denyShort = true;\n"
            "  if (shortSecretDir.length > 0) {\n"
            "    let shortStatBlocked = false;\n"
            "    try { fs.stat(shortSecretDir); } catch (_) { shortStatBlocked = true; }\n"
            "    let shortReadBlocked = false;\n"
            "    try { fs.readText(shortSecretDir + '/api.key'); } catch (_) { shortReadBlocked = true; }\n"
            "    denyShort = shortStatBlocked && shortReadBlocked;\n"
            "  }\n"
            "  return new Response([\n"
            "    rootStat.type === 'directory' && rootStat.size === 0,\n"
            "    text === 'hello-win',\n"
            "    denyDir && denyShort\n"
            "  ].join('|'));\n"
            "} };\n";
        const std::string mixed_res =
            run_strict_fs_worker_probe({{WORKERLET_PERMISSION_ALLOW, 1, mixed_fs_dir},
                                        {WORKERLET_PERMISSION_DENY, 2, secret_dir}},
                                       mixed_probe_js);
        workerlet_sandbox_test::remove_test_tree(fs_dir);
        if (mixed_res != "true|true|true") {
            fail("win32 workerlet:fs mixed-case ALLOW / 8.3 DENY check failed: " + mixed_res);
        }
    }
    // Negative control (NEW-P1-1): launching without CreateProcessAsUserA
    // restricted token must fail closed in apply_sandbox(strict=true).
    {
        std::string unres_cmd = std::string("\"") + self_exe + "\" --win32-child-unrestricted";
        STARTUPINFOA usi;
        std::memset(&usi, 0, sizeof(usi));
        usi.cb = sizeof(usi);
        PROCESS_INFORMATION upi;
        std::memset(&upi, 0, sizeof(upi));
        require(CreateProcessA(self_exe, &unres_cmd[0], NULL, NULL, FALSE, DETACHED_PROCESS, NULL,
                               NULL, &usi, &upi) != FALSE,
                "CreateProcessA unrestricted negative control");
        CloseHandle(upi.hThread);
        require(WaitForSingleObject(upi.hProcess, 10000) == WAIT_OBJECT_0,
                "wait unrestricted negative control");
        DWORD uec = 999;
        require(GetExitCodeProcess(upi.hProcess, &uec) != FALSE,
                "GetExitCodeProcess unrestricted negative control");
        CloseHandle(upi.hProcess);
        require(uec == 0, "unrestricted child failed closed verification");
    }
#else
    if (argc == 2 && std::string(argv[1]) == "--namespaces") {
        return 77;
    }
    // Binding v1 §7.9: profile conformance probes skip outside privileged
    // Linux; the Hosted Validity workflow treats skip 77 as a failure.
    if (argc == 2 && std::string(argv[1]) == "--binding-network") {
        return 77;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-wasi") {
        return 77;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-write") {
        return 77;
    }
    if (argc == 4 && std::string(argv[1]) == "--binding-read") {
        return 77;
    }
    if (argc == 3 && std::string(argv[1]) == "--binding-watch") {
        return 77;
    }
    if (argc == 5 && std::string(argv[1]) == "--binding-sqlite") {
        return 77;
    }
    if (argc == 5 && std::string(argv[1]) == "--binding-union") {
        return 77;
    }
    if (argc != 1) {
        fail("unknown sandbox test option");
    }
    workerlet::SandboxConfig config;
    config.address_space_limit = 0;
    config.file_descriptor_limit = 64;
    config.strict = true;
    config.required_features = WORKERLET_SANDBOX_FEATURE_STRICT_BASE;
    config.preinstalled_features = 0;
    uint32_t features = 0;
    std::string error;
    require(!workerlet::apply_sandbox(config, &features, NULL, NULL, &error),
            "strict sandbox remains fail-closed outside Linux");
    require(error.find("strict sandbox is unavailable") != std::string::npos,
            "unsupported platform error is explicit");
#endif
    return 0;
}
