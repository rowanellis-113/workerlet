// Zero-Host Embedded Integration Smoke Test (Stage S4 + Stage 7.4.2 TC-05):
// Compiled WITHOUT workerlet_host_core (zero Boost, zero OpenSSL, zero Jansson).
// Verifies embedded integration topologies and sandbox hardening under
// strict_sandbox = 1 on Linux, macOS, and Windows:
//   1. Standard sidecar embedding (installed workerlet::runtime + workerlet-core) +
//      workerlet_compile_module_bytecode() + workerlet_immutable_source_create().
//   2. Single-binary self-spawn embedding (workerlet::runtime +
//      workerlet::worker_core via include/workerlet/worker_embed.h) where this
//      executable spawns ITSELF as the OS-sandboxed strict worker process!
//   3. Compile subprocess unapproved-handle exclusion + closed-pipes deadline
//      enforcement on Linux, macOS, and Windows.
//   4. Windows compile trampoline positive + --compile-trampolined exit 108
//      negative test, plus map_borrowed_source writable section (PAGE_READWRITE)
//      fail-closed enforcement.
//   5. Owner-only Unicode directory (unicode-雪-self) self-spawn + sibling
//      unauthorized read denial test.

#include "common/win32_compat.h"

#include "workerlet/runtime.h"
#include "workerlet/worker_embed.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include "common/sandbox_win32_token.h"
#include <aclapi.h>
#include <sddl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
        std::exit(1);
    }
}

void require_ok(workerlet_result r, const char* op) {
    if (r != WORKERLET_OK) {
        const char* detail = workerlet_last_error();
        std::cerr << "FAIL: " << op << " -> " << workerlet_result_string(r)
                  << (detail ? (std::string(" (") + detail + ")") : std::string()) << std::endl;
        std::exit(1);
    }
}

// These probes run at executable entry, before the Worker closes inherited FDs.
int run_compile_probe(const char* name) {
#if defined(_WIN32)
    if (std::strncmp(name, "check-handle-", 13) == 0) {
        const unsigned long long raw = std::strtoull(name + 13, NULL, 10);
        const HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(raw));
        DWORD child_flags = 0;
        if (raw == 0 || SetEvent(h) != FALSE || GetHandleInformation(h, &child_flags) != FALSE) {
            return 1;
        }
        (void)_setmode(_fileno(stdout), _O_BINARY);
        return _write(_fileno(stdout), "ok", 2) == 2 ? 0 : 1;
    }
    if (std::strcmp(name, "closed-pipes") == 0) {
        (void)_setmode(_fileno(stdout), _O_BINARY);
        if (_write(_fileno(stdout), "partial", 7) != 7) {
            return 1;
        }
        for (int fd = 0; fd <= 2; ++fd) {
            if (_get_osfhandle(fd) != -1) {
                _close(fd);
            }
        }
        SetStdHandle(STD_INPUT_HANDLE, NULL);
        SetStdHandle(STD_OUTPUT_HANDLE, NULL);
        SetStdHandle(STD_ERROR_HANDLE, NULL);
        Sleep(3000);
        return 0;
    }
#else
    if (std::strncmp(name, "check-fd-", 9) == 0) {
        const int fd = std::atoi(name + 9);
        if (fcntl(fd, F_GETFD) >= 0 || errno != EBADF) {
            return 1;
        }
        return write(STDOUT_FILENO, "ok", 2) == 2 ? 0 : 1;
    }
    if (std::strcmp(name, "closed-pipes") == 0) {
        if (write(STDOUT_FILENO, "partial", 7) != 7) {
            return 1;
        }
        close(STDIN_FILENO);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);
        sleep(3);
        return 0;
    }
#endif
    return -1;
}

void check_compile_lifetime(const char* self) {
    workerlet_compile_options opts;
    require_ok(workerlet_compile_options_init(&opts, sizeof(opts)), "compile_options_init");
    opts.worker_path = self;
    const uint8_t source[] = {';'};
    workerlet_compile_result result = {};

#if defined(_WIN32)
    // Reserve dummy handles so our unapproved inheritable event handle occupies
    // a high handle slot that child startup DLLs will never collide with.
    std::vector<HANDLE> pad_handles;
    for (int i = 0; i < 128; ++i) {
        HANDLE pad = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (pad != NULL) {
            pad_handles.push_back(pad);
        }
    }
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE unapproved = CreateEventW(&sa, TRUE, FALSE, NULL);
    require(unapproved != NULL, "create inheritable Win32 event handle");
    DWORD hflags = 0;
    require(GetHandleInformation(unapproved, &hflags) && (hflags & HANDLE_FLAG_INHERIT) != 0,
            "parent handle is marked inheritable");
    const std::string probe =
        "check-handle-" +
        std::to_string(static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(unapproved)));
    opts.source_name = probe.c_str();
    require_ok(workerlet_compile_module_bytecode(&opts, source, sizeof(source), &result),
               "compiler must start without the unapproved host handle");
    require(result.size == 2 && std::memcmp(result.data, "ok", 2) == 0, "compiler probe output");
    workerlet_compile_result_free(&result);
    hflags = 0;
    require(GetHandleInformation(unapproved, &hflags) && (hflags & HANDLE_FLAG_INHERIT) != 0,
            "parent handle must remain open and inheritable");
    CloseHandle(unapproved);
    for (size_t i = 0; i < pad_handles.size(); ++i) {
        CloseHandle(pad_handles[i]);
    }
#else
    const int fd = fcntl(STDOUT_FILENO, F_DUPFD, 32);
    require(fd >= 0, "create inheritable descriptor");
    const std::string probe = "check-fd-" + std::to_string(fd);
    opts.source_name = probe.c_str();
    require_ok(workerlet_compile_module_bytecode(&opts, source, sizeof(source), &result),
               "compiler must start without the host descriptor");
    require(result.size == 2 && std::memcmp(result.data, "ok", 2) == 0, "compiler probe output");
    workerlet_compile_result_free(&result);
    require(fcntl(fd, F_GETFD) == 0, "parent descriptor must remain open and inheritable");
    close(fd);
#endif

    opts.source_name = "closed-pipes";
    opts.timeout_ms = 300;
    const auto start = std::chrono::steady_clock::now();
    const workerlet_result rc =
        workerlet_compile_module_bytecode(&opts, source, sizeof(source), &result);
    const char* detail = workerlet_last_error();
    require(rc == WORKERLET_CHILD_ERROR && detail && std::strstr(detail, "timed out"),
            "closed pipes must not end the compile deadline");
    require(std::chrono::steady_clock::now() - start < std::chrono::seconds(2),
            "compile waited for late process exit");
    require(!result.data && result.size == 0, "timeout published a partial result");
#if !defined(_WIN32)
    int status = 0;
    require(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "compiler was not reaped");
#endif
}

template <class Fn> void pump_until(workerlet_worker* worker, Fn on_event) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        const workerlet_result flush = workerlet_worker_flush(worker);
        require(flush == WORKERLET_OK || flush == WORKERLET_WOULD_BLOCK, "flush failed");
        workerlet_event ev;
        std::memset(&ev, 0, sizeof(ev));
        ev.struct_size = sizeof(ev);
        const workerlet_result rc = workerlet_worker_next_event(worker, &ev);
        if (rc == WORKERLET_OK) {
            if (ev.type == WORKERLET_EVENT_EXIT) {
                require(false, std::string("worker exited unexpectedly (status=") +
                                   std::to_string(ev.status) +
                                   ", flags=" + std::to_string(ev.flags) + ")");
            }
            if (ev.type == WORKERLET_EVENT_ERROR) {
                std::string msg(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
                require(false, "worker error: " + msg);
            }
            if (on_event(ev)) {
                return;
            }
            continue;
        }
        require(rc == WORKERLET_WOULD_BLOCK,
                std::string("next_event failed: ") + workerlet_result_string(rc));
        workerlet_pollfd pfd;
        std::memset(&pfd, 0, sizeof(pfd));
        pfd.fd = workerlet_worker_fd(worker);
        pfd.events = POLLIN | (flush == WORKERLET_WOULD_BLOCK ? POLLOUT : 0);
        require(workerlet::win32::workerlet_poll(&pfd, 1, 50) >= 0, "poll failed");
    }
    require(false, "timed out waiting for worker event");
}

void run_strict_worker_roundtrip(const char* worker_exe, const char* label,
                                 bool use_compiled_bytecode) {
    const std::string js = "function greet(name) { return 'strict:' + name; }\n"
                           "export default { fetch(req) { return new Response(greet('" +
                           std::string(label) +
                           "') + '|' + greet.toString().includes('strict:')); } };\n";

    workerlet_protocol_options opts;
    require_ok(workerlet_protocol_options_init(&opts, sizeof(opts)), "protocol_options_init");
    opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2;
    opts.capabilities = WORKERLET_PROTOCOL_CAP_MODULE_WORKER;

    workerlet_compile_result compiled = {NULL, 0};
    int64_t ro_source = -1;
    if (use_compiled_bytecode) {
        workerlet_compile_options copts;
        require_ok(workerlet_compile_options_init(&copts, sizeof(copts)), "compile_options_init");
        copts.worker_path = worker_exe;
        copts.source_name = "file:///embedded-strict.js";
        copts.strict_sandbox = 1u;
        require_ok(workerlet_compile_module_bytecode(
                       &copts, reinterpret_cast<const uint8_t*>(js.data()), js.size(), &compiled),
                   "workerlet_compile_module_bytecode");
        require(compiled.data != NULL && compiled.size > 0, "compiled bytecode non-empty");
        require_ok(workerlet_immutable_source_create(reinterpret_cast<const uint8_t*>(js.data()),
                                                     js.size(), &ro_source),
                   "workerlet_immutable_source_create");
        opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_3;
        opts.borrowed_source_handle = ro_source;
        opts.borrowed_source_size = static_cast<uint64_t>(js.size());
    }

    workerlet_worker_config cfg;
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = worker_exe;
    cfg.strict_sandbox = 1u;

    workerlet_worker* worker = NULL;
    require_ok(workerlet_worker_spawn_ex(&cfg, &opts, &worker), "spawn strict embedded worker");
    if (ro_source >= 0) {
        workerlet_immutable_source_close(ro_source);
        ro_source = -1;
    }

    if (use_compiled_bytecode) {
        require_ok(workerlet_worker_load_trusted_bytecode_named(
                       worker, compiled.data, compiled.size, "file:///embedded-strict.js"),
                   "load trusted bytecode");
        workerlet_compile_result_free(&compiled);
    } else {
        require_ok(workerlet_worker_load_bundle_named(worker,
                                                      reinterpret_cast<const uint8_t*>(js.data()),
                                                      js.size(), "file:///embedded-strict.js"),
                   "load source bundle");
    }

    uint32_t ready_flags = 0;
    pump_until(worker, [&ready_flags](const workerlet_event& ev) {
        if (ev.type != WORKERLET_EVENT_READY) {
            return false;
        }
        ready_flags = ev.flags;
        return true;
    });
    const uint32_t expected_base = WORKERLET_SANDBOX_FEATURE_PLATFORM_STRICT_BASE;
    require((ready_flags & expected_base) == expected_base,
            std::string(label) + ": READY flags missing PLATFORM_STRICT_BASE");

    require_ok(workerlet_worker_begin_bodyless_request(worker, 1, "GET", "https://embedded.test/",
                                                       NULL, 0),
               "begin request");
    std::string body;
    pump_until(worker, [worker, &body](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_RESPONSE_BODY) {
            body.append(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
            require_ok(workerlet_worker_grant_response_credit(
                           worker, ev.request_id, static_cast<uint32_t>(ev.payload.size)),
                       "grant credit");
        }
        return ev.type == WORKERLET_EVENT_RESPONSE_END;
    });
    const std::string expected_body = std::string("strict:") + label + "|true";
    require(body == expected_body, std::string(label) + ": body mismatch, got '" + body +
                                       "' expected '" + expected_body + "'");

    require_ok(workerlet_worker_shutdown(worker), "shutdown");
    workerlet_worker_destroy(worker);
}

#if defined(_WIN32)
std::wstring make_win32_temp_subdir(const wchar_t* prefix) {
    const DWORD needed = GetTempPathW(0, NULL);
    require(needed > 0, "GetTempPathW size");
    std::vector<wchar_t> buf(static_cast<size_t>(needed) + 1U, L'\0');
    const DWORD len = GetTempPathW(static_cast<DWORD>(buf.size()), &buf[0]);
    require(len > 0 && len < buf.size(), "GetTempPathW");
    std::wstring dir(&buf[0], static_cast<size_t>(len));
    dir += prefix;
    dir += L"-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    require(CreateDirectoryW(dir.c_str(), NULL) != 0, "CreateDirectoryW temp subdir");
    return dir;
}

#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
void check_win32_compile_trampoline(const char* sidecar_worker) {
    std::wstring wide_worker;
    require(workerlet::win32::utf8_to_wide(std::string(sidecar_worker), &wide_worker),
            "widen sidecar_worker");
    std::vector<wchar_t> env_block;
    require(workerlet::win32::build_system_root_env_block_w(&env_block),
            "build_system_root_env_block_w");

    auto run_direct_compile = [&](bool pass_trampolined_flag, const std::string& js_source,
                                  DWORD* out_exit_code, std::vector<uint8_t>* out_stdout) {
        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
        require(CreatePipe(&in_r, &in_w, &sa, 0) && CreatePipe(&out_r, &out_w, &sa, 0) &&
                    CreatePipe(&err_r, &err_w, &sa, 0) &&
                    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0) &&
                    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0) &&
                    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0),
                "CreatePipe trampoline test");

        std::wstring cmd;
        workerlet::win32::append_windows_quoted_arg_w(&cmd, wide_worker);
        cmd += L" --compile-module --source-name \"file:///trampoline-test.js\" --strict-sandbox";
        if (pass_trampolined_flag) {
            cmd += L" --compile-trampolined";
        }
        std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
        cmd_buf.push_back(L'\0');

        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = err_w;
        PROCESS_INFORMATION pi = {};
        const BOOL ok = CreateProcessW(wide_worker.c_str(), &cmd_buf[0], NULL, NULL, TRUE,
                                       CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, &env_block[0],
                                       NULL, &si, &pi);
        CloseHandle(in_r);
        CloseHandle(out_w);
        CloseHandle(err_w);
        require(ok != FALSE, "CreateProcessW trampoline test");
        CloseHandle(pi.hThread);

        if (!js_source.empty()) {
            DWORD written = 0;
            (void)WriteFile(in_w, js_source.data(), static_cast<DWORD>(js_source.size()), &written,
                            NULL);
        }
        CloseHandle(in_w);

        std::thread err_drain([err_r]() {
            char buf[512];
            DWORD n = 0;
            while (ReadFile(err_r, buf, sizeof(buf), &n, NULL) && n > 0) {
            }
            CloseHandle(err_r);
        });
        out_stdout->clear();
        uint8_t buf[4096];
        DWORD n = 0;
        while (ReadFile(out_r, buf, sizeof(buf), &n, NULL) && n > 0) {
            out_stdout->insert(out_stdout->end(), buf, buf + n);
        }
        CloseHandle(out_r);
        err_drain.join();

        require(WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0,
                "wait trampoline test child");
        *out_exit_code = 1;
        require(GetExitCodeProcess(pi.hProcess, out_exit_code) != FALSE, "GetExitCodeProcess");
        CloseHandle(pi.hProcess);
    };

    // 1. Negative: passing --compile-trampolined without a restricted token must exit 108.
    DWORD neg_exit = 0;
    std::vector<uint8_t> neg_out;
    run_direct_compile(true, "export default {};\n", &neg_exit, &neg_out);
    require(neg_exit == 108 && neg_out.empty(),
            "--compile-trampolined without restricted token must exit 108 (got " +
                std::to_string(neg_exit) + ")");

    // 2. Positive: --strict-sandbox without --compile-trampolined invokes
    //    run_win32_compile_trampoline, emits valid .qjsb bytecode, and loads cleanly.
    DWORD pos_exit = 1;
    std::vector<uint8_t> pos_bytecode;
    const std::string pos_js =
        "export default { fetch() { return new Response('trampoline-ok'); } };\n";
    run_direct_compile(false, pos_js, &pos_exit, &pos_bytecode);
    require(pos_exit == 0 && !pos_bytecode.empty(),
            "run_win32_compile_trampoline positive compile failed (exit=" +
                std::to_string(pos_exit) + ")");

    int64_t ro_source = -1;
    require_ok(workerlet_immutable_source_create(reinterpret_cast<const uint8_t*>(pos_js.data()),
                                                 pos_js.size(), &ro_source),
               "workerlet_immutable_source_create trampoline");

    workerlet_protocol_options opts;
    require_ok(workerlet_protocol_options_init(&opts, sizeof(opts)), "opts trampoline load");
    opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_3;
    opts.capabilities = WORKERLET_PROTOCOL_CAP_MODULE_WORKER;
    opts.borrowed_source_handle = ro_source;
    opts.borrowed_source_size = static_cast<uint64_t>(pos_js.size());
    workerlet_worker_config cfg;
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = sidecar_worker;
    cfg.strict_sandbox = 1u;
    workerlet_worker* worker = NULL;
    require_ok(workerlet_worker_spawn_ex(&cfg, &opts, &worker), "spawn worker for trampoline bc");
    workerlet_immutable_source_close(ro_source);
    require_ok(workerlet_worker_load_trusted_bytecode_named(
                   worker, &pos_bytecode[0], pos_bytecode.size(), "file:///trampoline-test.js"),
               "load trampoline-compiled bytecode");
    pump_until(worker, [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
    require_ok(workerlet_worker_begin_bodyless_request(worker, 1, "GET", "https://trampoline.test/",
                                                       NULL, 0),
               "begin trampoline request");
    std::string body;
    pump_until(worker, [&](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_RESPONSE_BODY) {
            body.append(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
        }
        return ev.type == WORKERLET_EVENT_RESPONSE_END;
    });
    require(body == "trampoline-ok", "trampoline bytecode response mismatch: " + body);
    workerlet_worker_destroy(worker);
}
#endif

void check_win32_writable_borrowed_source_rejected(const char* sidecar_worker) {
    // 1. Direct host-side rejection in resolve_protocol_options (R-11):
    //    passing a writable PAGE_READWRITE section handle as borrowed_source_handle
    //    to workerlet_worker_spawn_ex must fail closed before spawning any worker.
    {
        HANDLE rw_section =
            CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 64, NULL);
        require(rw_section != NULL, "CreateFileMappingW PAGE_READWRITE for spawn_ex negative test");
        workerlet_protocol_options opts;
        require_ok(workerlet_protocol_options_init(&opts, sizeof(opts)),
                   "protocol_options_init rw negative");
        opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_3;
        opts.capabilities = WORKERLET_PROTOCOL_CAP_MODULE_WORKER;
        opts.borrowed_source_handle = static_cast<int64_t>(reinterpret_cast<uintptr_t>(rw_section));
        opts.borrowed_source_size = 64u;

        workerlet_worker_config cfg;
        workerlet_worker_config_init(&cfg);
        cfg.worker_path = sidecar_worker;
        cfg.strict_sandbox = 1u;

        workerlet_worker* worker = NULL;
        const workerlet_result rc = workerlet_worker_spawn_ex(&cfg, &opts, &worker);
        const char* detail = workerlet_last_error();
        CloseHandle(rw_section);
        require(rc == WORKERLET_INVALID_ARGUMENT && worker == NULL && detail != NULL &&
                    std::strstr(detail, "write access") != NULL,
                std::string("workerlet_worker_spawn_ex must reject PAGE_READWRITE "
                            "borrowed_source_handle (rc=") +
                    workerlet_result_string(rc) + ", err='" + (detail ? detail : "") + "')");
    }

    // 2. Worker-side defense-in-depth rejection in WorkerRuntime::map_borrowed_source.
    std::wstring self_w;
    require(workerlet::win32::current_module_path_w(&self_w), "current_module_path_w");
    const std::wstring dir = make_win32_temp_subdir(L"workerlet-rw-source");
    const std::wstring probe_exe = dir + L"\\rw-section-probe.exe";
    BOOL staged = CreateHardLinkW(probe_exe.c_str(), self_w.c_str(), NULL);
    if (!staged) {
        staged = CopyFileW(self_w.c_str(), probe_exe.c_str(), FALSE);
    }
    require(staged != FALSE, "stage rw-section-probe.exe");
    std::string probe_utf8;
    require(workerlet::win32::wide_to_utf8(probe_exe, &probe_utf8), "probe_utf8");

    workerlet_worker_config cfg;
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = probe_utf8.c_str();
    cfg.strict_sandbox = 0u;
    workerlet_worker* worker = NULL;
    require_ok(workerlet_worker_spawn_ex(&cfg, NULL, &worker), "spawn rw-section-probe");
    const char js[] = "export default { fetch() { return new Response('rw'); } };";
    require_ok(workerlet_worker_load_bundle_named(worker, reinterpret_cast<const uint8_t*>(js),
                                                  sizeof(js) - 1, "file:///rw-probe.js"),
               "load rw-probe bundle");

    bool saw_error = false;
    bool saw_ready = false;
    std::string err_msg;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        const workerlet_result fl = workerlet_worker_flush(worker);
        require(fl == WORKERLET_OK || fl == WORKERLET_WOULD_BLOCK || fl == WORKERLET_CLOSED,
                "flush rw-probe");
        workerlet_event ev;
        std::memset(&ev, 0, sizeof(ev));
        ev.struct_size = sizeof(ev);
        const workerlet_result rc = workerlet_worker_next_event(worker, &ev);
        if (rc == WORKERLET_OK) {
            if (ev.type == WORKERLET_EVENT_READY) {
                saw_ready = true;
                break;
            }
            if (ev.type == WORKERLET_EVENT_ERROR) {
                saw_error = true;
                err_msg.assign(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
                break;
            }
            if (ev.type == WORKERLET_EVENT_EXIT) {
                break;
            }
            continue;
        }
        if (rc == WORKERLET_CLOSED) {
            break;
        }
        require(rc == WORKERLET_WOULD_BLOCK, "next_event rw-probe");
        workerlet_pollfd pfd = {};
        pfd.fd = workerlet_worker_fd(worker);
        pfd.events = POLLIN | (fl == WORKERLET_WOULD_BLOCK ? POLLOUT : 0);
        (void)workerlet::win32::workerlet_poll(&pfd, 1, 50);
    }
    workerlet_worker_destroy(worker);
    (void)DeleteFileW(probe_exe.c_str());
    (void)RemoveDirectoryW(dir.c_str());

    require(!saw_ready && saw_error &&
                err_msg.find("borrowed source mapping failed") != std::string::npos,
            "PAGE_READWRITE borrowed source section must fail closed (ready=" +
                std::to_string(saw_ready) + ", err='" + err_msg + "')");
}
#endif

void check_unicode_owner_only_self_spawn_and_sibling_denial(const char* self_exe_arg) {
#if defined(_WIN32)
    (void)self_exe_arg;
    std::wstring self_w;
    require(workerlet::win32::current_module_path_w(&self_w), "current_module_path_w unicode");

    // Query current process TokenUser SID and LogonSID.
    HANDLE proc_tok = NULL;
    require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &proc_tok) != 0,
            "OpenProcessToken(TOKEN_QUERY)");
    DWORD user_len = 0;
    (void)GetTokenInformation(proc_tok, TokenUser, NULL, 0, &user_len);
    std::vector<BYTE> user_buf(user_len);
    require(user_len > 0 &&
                GetTokenInformation(proc_tok, TokenUser, &user_buf[0], user_len, &user_len) != 0,
            "GetTokenInformation(TokenUser)");
    PSID user_sid = reinterpret_cast<TOKEN_USER*>(&user_buf[0])->User.Sid;

    DWORD grp_len = 0;
    (void)GetTokenInformation(proc_tok, TokenGroups, NULL, 0, &grp_len);
    std::vector<BYTE> grp_buf(grp_len);
    require(grp_len > 0 &&
                GetTokenInformation(proc_tok, TokenGroups, &grp_buf[0], grp_len, &grp_len) != 0,
            "GetTokenInformation(TokenGroups)");
    TOKEN_GROUPS* tg = reinterpret_cast<TOKEN_GROUPS*>(&grp_buf[0]);
    PSID logon_sid = NULL;
    for (DWORD i = 0; i < tg->GroupCount; ++i) {
        if ((tg->Groups[i].Attributes & SE_GROUP_LOGON_ID) != 0) {
            logon_sid = tg->Groups[i].Sid;
            break;
        }
    }
    CloseHandle(proc_tok);

    PSID users_sid = NULL;
    require(ConvertStringSidToSidW(L"S-1-5-32-545", &users_sid) != 0, "BUILTIN\\Users SID");

    // 1) TokenUser-only Protected DACL (for the directory and sibling secret file).
    EXPLICIT_ACCESSW user_ea = {};
    user_ea.grfAccessPermissions = GENERIC_ALL;
    user_ea.grfAccessMode = SET_ACCESS;
    user_ea.grfInheritance = NO_INHERITANCE;
    user_ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    user_ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    user_ea.Trustee.ptstrName = static_cast<LPWSTR>(user_sid);
    PACL user_only_dacl = NULL;
    require(SetEntriesInAclW(1, &user_ea, NULL, &user_only_dacl) == ERROR_SUCCESS,
            "SetEntriesInAclW(user_only_dacl)");

    // 2) Exe Protected DACL: TokenUser=GENERIC_ALL, BUILTIN\Users (+ LogonSID)=RX
    //    so CreateProcessAsUserW with keep_current_user=false can load the PE image.
    EXPLICIT_ACCESSW exe_eas[3] = {};
    exe_eas[0] = user_ea;
    exe_eas[1].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
    exe_eas[1].grfAccessMode = SET_ACCESS;
    exe_eas[1].grfInheritance = NO_INHERITANCE;
    exe_eas[1].Trustee.TrusteeForm = TRUSTEE_IS_SID;
    exe_eas[1].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    exe_eas[1].Trustee.ptstrName = static_cast<LPWSTR>(users_sid);
    ULONG exe_ea_count = 2;
    if (logon_sid != NULL) {
        exe_eas[2].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        exe_eas[2].grfAccessMode = SET_ACCESS;
        exe_eas[2].grfInheritance = NO_INHERITANCE;
        exe_eas[2].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        exe_eas[2].Trustee.TrusteeType = TRUSTEE_IS_GROUP;
        exe_eas[2].Trustee.ptstrName = static_cast<LPWSTR>(logon_sid);
        exe_ea_count = 3;
    }
    PACL exe_dacl = NULL;
    require(SetEntriesInAclW(exe_ea_count, exe_eas, NULL, &exe_dacl) == ERROR_SUCCESS,
            "SetEntriesInAclW(exe_dacl)");

    // Create owner-only Unicode directory containing "unicode-雪-self".
    const std::wstring unicode_dir = make_win32_temp_subdir(L"unicode-\u96ea-self");
    const std::wstring copied_exe = unicode_dir + L"\\self-\u96ea.exe";
    const std::wstring secret_file = unicode_dir + L"\\secret-\u96ea.txt";

    require(CopyFileW(self_w.c_str(), copied_exe.c_str(), FALSE) != 0,
            "CopyFileW Unicode self exe");
    {
        FILE* sf = _wfopen(secret_file.c_str(), L"wb");
        require(sf != NULL, "create Unicode sibling secret file");
        const char kSecret[] = "top-secret-unicode-payload";
        require(std::fwrite(kSecret, 1, sizeof(kSecret) - 1, sf) == sizeof(kSecret) - 1,
                "write Unicode sibling secret file");
        std::fclose(sf);
    }

    // Apply Protected DACLs: exe gets TokenUser + Users/LogonSID RX; secret file
    // and directory get strictly TokenUser-only!
    std::vector<wchar_t> mut_exe(copied_exe.begin(), copied_exe.end());
    mut_exe.push_back(L'\0');
    std::vector<wchar_t> mut_secret(secret_file.begin(), secret_file.end());
    mut_secret.push_back(L'\0');
    std::vector<wchar_t> mut_dir(unicode_dir.begin(), unicode_dir.end());
    mut_dir.push_back(L'\0');
    require(SetNamedSecurityInfoW(&mut_exe[0], SE_FILE_OBJECT,
                                  DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                  NULL, NULL, exe_dacl, NULL) == ERROR_SUCCESS,
            "SetNamedSecurityInfoW(copied_exe)");
    require(SetNamedSecurityInfoW(&mut_secret[0], SE_FILE_OBJECT,
                                  DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                  NULL, NULL, user_only_dacl, NULL) == ERROR_SUCCESS,
            "SetNamedSecurityInfoW(secret_file)");
    require(SetNamedSecurityInfoW(&mut_dir[0], SE_FILE_OBJECT,
                                  DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                  NULL, NULL, user_only_dacl, NULL) == ERROR_SUCCESS,
            "SetNamedSecurityInfoW(unicode_dir)");

    std::string exe_utf8, secret_utf8, dir_utf8;
    require(workerlet::win32::wide_to_utf8(copied_exe, &exe_utf8) &&
                workerlet::win32::wide_to_utf8(secret_file, &secret_utf8) &&
                workerlet::win32::wide_to_utf8(unicode_dir, &dir_utf8),
            "wide_to_utf8 Unicode paths");
    for (size_t i = 0; i < secret_utf8.size(); ++i) {
        if (secret_utf8[i] == '\\')
            secret_utf8[i] = '/';
    }
    for (size_t i = 0; i < dir_utf8.size(); ++i) {
        if (dir_utf8[i] == '\\')
            dir_utf8[i] = '/';
    }

    // A) Full strict self-spawn roundtrip (including bytecode compile + immutable source)
    //    from the owner-only Unicode directory (keep_current_user = false)!
    run_strict_worker_roundtrip(exe_utf8.c_str(), "unicode-self-bc", true);

    // B) Verify sibling secret file read & directory listing are denied!
    auto probe_sibling_denial = [&](const char* allowed_scope, const char* expected_substring) {
        const std::string probe_js =
            "import { fs } from 'workerlet:fs';\n"
            "export default { fetch() {\n"
            "  let winIni = 'err';\n"
            "  try { winIni = fs.readText('C:/Windows/win.ini').length > 0 ? 'ok' : 'empty'; } "
            "catch (e) { winIni = String(e?.message || e); }\n"
            "  let secretRes = 'UNEXPECTED_ALLOW';\n"
            "  try { fs.readText(" +
            std::string("\"") + secret_utf8 +
            "\"); } catch (e) { secretRes = String(e?.message || e); }\n"
            "  let dirRes = 'UNEXPECTED_ALLOW';\n"
            "  try { fs.list(" +
            std::string("\"") + dir_utf8 +
            "\"); } catch (e) { dirRes = String(e?.message || e); }\n"
            "  return new Response(winIni + '|' + secretRes + '|' + dirRes);\n"
            "} };\n";
        const char* fs_mod = "workerlet:fs";
        workerlet_permission_rule rules[2];
        workerlet_permission_rule_init(&rules[0]);
        rules[0].action = WORKERLET_PERMISSION_ALLOW;
        rules[0].permission = WORKERLET_PERMISSION_READ;
        rules[0].resource = "C:/Windows";
        rules[0].rule_id = 1u;
        uint32_t rule_count = 1u;
        if (std::strcmp(allowed_scope, "C:/Windows") != 0) {
            workerlet_permission_rule_init(&rules[1]);
            rules[1].action = WORKERLET_PERMISSION_ALLOW;
            rules[1].permission = WORKERLET_PERMISSION_READ;
            rules[1].resource = allowed_scope;
            rules[1].rule_id = 2u;
            rule_count = 2u;
        }
        workerlet_capability_policy cap;
        workerlet_capability_policy_init(&cap);
        cap.application_identity = "unicode-self-isolation";
        cap.allowed_modules = &fs_mod;
        cap.allowed_module_count = 1u;
        cap.rules = rules;
        cap.rule_count = rule_count;

        workerlet_worker_config cfg;
        workerlet_worker_config_init(&cfg);
        cfg.worker_path = exe_utf8.c_str();
        cfg.strict_sandbox = 1u;
        cfg.capability_policy = &cap;
        workerlet_worker* worker = NULL;
        require_ok(workerlet_worker_spawn_ex(&cfg, NULL, &worker),
                   "spawn unicode isolation worker");
        require_ok(workerlet_worker_load_bundle_named(
                       worker, reinterpret_cast<const uint8_t*>(probe_js.data()), probe_js.size(),
                       "file:///unicode-isolation.js"),
                   "load unicode isolation bundle");
        pump_until(worker,
                   [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
        require_ok(workerlet_worker_begin_bodyless_request(worker, 1, "GET",
                                                           "https://unicode.test/", NULL, 0),
                   "begin unicode isolation request");
        std::string body;
        pump_until(worker, [&](const workerlet_event& ev) {
            if (ev.type == WORKERLET_EVENT_RESPONSE_BODY) {
                body.append(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
            }
            return ev.type == WORKERLET_EVENT_RESPONSE_END;
        });
        workerlet_worker_destroy(worker);
        require(body.find("ok|") == 0 && body.find("UNEXPECTED_ALLOW") == std::string::npos &&
                    body.find(expected_substring) != std::string::npos,
                std::string("unicode sibling read denial failed for scope ") + allowed_scope +
                    ": " + body);
    };

    // 1. Policy-level unauthorized sibling read denial.
    probe_sibling_denial("C:/Windows", "filesystem access denied");

#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
    // 2. Kernel Restricted-Token DACL denial even when drive root is policy-allowed
    //    (keep_current_user remains false, and TokenUser-only DACL blocks open!).
    if (dir_utf8.size() >= 3 && dir_utf8[1] == ':' && dir_utf8[2] == '/') {
        const std::string drive_root = dir_utf8.substr(0, 3);
        if (!workerlet::win32_sandbox::path_requires_current_user_read(drive_root)) {
            probe_sibling_denial(drive_root.c_str(), "filesystem operation failed");
        }
    }
#endif

    (void)DeleteFileW(secret_file.c_str());
    (void)DeleteFileW(copied_exe.c_str());
    (void)RemoveDirectoryW(unicode_dir.c_str());
    LocalFree(user_only_dacl);
    LocalFree(exe_dacl);
    LocalFree(users_sid);
#else
    const char* tmp_env = std::getenv("TMPDIR");
    std::string base = (tmp_env != NULL && tmp_env[0] != '\0') ? std::string(tmp_env) : "/tmp";
    while (base.size() > 1 && base[base.size() - 1] == '/') {
        base.pop_back();
    }
    std::string tmpl = base + "/unicode-\xE9\x9B\xAA-self-XXXXXX";
    std::vector<char> dir_buf(tmpl.begin(), tmpl.end());
    dir_buf.push_back('\0');
    require(mkdtemp(&dir_buf[0]) != NULL, "mkdtemp unicode-雪-self");
    const std::string unicode_dir(&dir_buf[0]);
    require(chmod(unicode_dir.c_str(), 0700) == 0, "chmod 0700 unicode_dir");

    const std::string copied_exe = unicode_dir + "/self-\xE9\x9B\xAA";
    const std::string secret_file = unicode_dir + "/secret-\xE9\x9B\xAA.txt";
    const std::string allowed_file = unicode_dir + "/allowed-\xE9\x9B\xAA.txt";

    {
        FILE* src = std::fopen(self_exe_arg, "rb");
        require(src != NULL, "open self_exe_arg");
        const int dst_fd = open(copied_exe.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0700);
        require(dst_fd >= 0, "create copied_exe");
        uint8_t buf[65536];
        for (;;) {
            const size_t n = std::fread(buf, 1, sizeof(buf), src);
            if (n > 0) {
                size_t off = 0;
                while (off < n) {
                    const ssize_t w = write(dst_fd, buf + off, n - off);
                    require(w > 0, "write copied_exe");
                    off += static_cast<size_t>(w);
                }
            }
            if (n < sizeof(buf)) {
                break;
            }
        }
        std::fclose(src);
        require(close(dst_fd) == 0, "close copied_exe");
    }
    {
        const int sfd = open(secret_file.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        require(sfd >= 0 && write(sfd, "secret", 6) == 6 && close(sfd) == 0, "write secret_file");
        const int afd = open(allowed_file.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        require(afd >= 0 && write(afd, "allowed-ok", 10) == 10 && close(afd) == 0,
                "write allowed_file");
    }

    run_strict_worker_roundtrip(copied_exe.c_str(), "unicode-self-bc", true);

    const std::string probe_js = "import { fs } from 'workerlet:fs';\n"
                                 "export default { fetch() {\n"
                                 "  const ok = fs.readText('" +
                                 allowed_file +
                                 "');\n"
                                 "  let denied = 'UNEXPECTED_ALLOW';\n"
                                 "  try { fs.readText('" +
                                 secret_file +
                                 "'); } catch (e) { denied = String(e?.message || e); }\n"
                                 "  return new Response(ok + '|' + denied);\n"
                                 "} };\n";
    const char* fs_mod = "workerlet:fs";
    workerlet_permission_rule allow_rule;
    workerlet_permission_rule_init(&allow_rule);
    allow_rule.action = WORKERLET_PERMISSION_ALLOW;
    allow_rule.permission = WORKERLET_PERMISSION_READ;
    allow_rule.resource = allowed_file.c_str();
    allow_rule.rule_id = 1u;
    workerlet_capability_policy cap;
    workerlet_capability_policy_init(&cap);
    cap.application_identity = "unicode-self-posix";
    cap.allowed_modules = &fs_mod;
    cap.allowed_module_count = 1u;
    cap.rules = &allow_rule;
    cap.rule_count = 1u;

    workerlet_worker_config cfg;
    workerlet_worker_config_init(&cfg);
    cfg.worker_path = copied_exe.c_str();
    cfg.strict_sandbox = 1u;
    cfg.capability_policy = &cap;
    workerlet_worker* worker = NULL;
    require_ok(workerlet_worker_spawn_ex(&cfg, NULL, &worker), "spawn posix unicode worker");
    require_ok(workerlet_worker_load_bundle_named(worker,
                                                  reinterpret_cast<const uint8_t*>(probe_js.data()),
                                                  probe_js.size(), "file:///unicode-posix.js"),
               "load posix unicode bundle");
    pump_until(worker, [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
    require_ok(
        workerlet_worker_begin_bodyless_request(worker, 1, "GET", "https://unicode.test/", NULL, 0),
        "begin posix unicode request");
    std::string body;
    pump_until(worker, [&](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_RESPONSE_BODY) {
            body.append(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
        }
        return ev.type == WORKERLET_EVENT_RESPONSE_END;
    });
    workerlet_worker_destroy(worker);
    require(body.find("allowed-ok|") == 0 && body.find("UNEXPECTED_ALLOW") == std::string::npos &&
                body.find("filesystem access denied") != std::string::npos,
            "posix unicode sibling read denial failed: " + body);

    (void)unlink(secret_file.c_str());
    (void)unlink(allowed_file.c_str());
    (void)unlink(copied_exe.c_str());
    require(rmdir(unicode_dir.c_str()) == 0, "rmdir unicode_dir");
#endif
}

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    std::vector<std::string> utf8_storage;
    std::vector<char*> utf8_argv;
    if (!workerlet::win32::parse_wide_command_line_utf8(&utf8_storage, &utf8_argv)) {
        return 2;
    }
    argc = static_cast<int>(utf8_storage.size());
    argv = &utf8_argv[0];
#endif
    if (argc >= 4 && std::strcmp(argv[1], "--compile-module") == 0 &&
        std::strcmp(argv[2], "--source-name") == 0) {
        const int probe = run_compile_probe(argv[3]);
        if (probe >= 0) {
            return probe;
        }
    }
#if defined(_WIN32)
    // Probe mode for testing WorkerRuntime::map_borrowed_source fail-closed
    // rejection of a writable PAGE_READWRITE section handle on Windows.
    if (argc >= 2 && argv[0] != NULL && std::strstr(argv[0], "rw-section-probe") != NULL &&
        workerlet_is_worker_cli(argc, argv)) {
        bool has_src_fd = false;
        for (int i = 1; i < argc; ++i) {
            if (argv[i] && std::strncmp(argv[i], "--source-fd", 11) == 0) {
                has_src_fd = true;
            }
        }
        if (!has_src_fd) {
            HANDLE rw_section =
                CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 64, NULL);
            if (rw_section == NULL) {
                return 91;
            }
            std::string handle_str = std::to_string(
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(rw_section)));
            char flag_fd[] = "--source-fd";
            char flag_len[] = "--source-len";
            char val_len[] = "64";
            std::vector<char*> patched;
            for (int i = 0; i < argc; ++i) {
                patched.push_back(argv[i]);
            }
            patched.push_back(flag_fd);
            patched.push_back(&handle_str[0]);
            patched.push_back(flag_len);
            patched.push_back(val_len);
            patched.push_back(NULL);
            return workerlet_worker_cli_main(static_cast<int>(patched.size() - 1), &patched[0]);
        }
    }
#endif
    // Single-binary dispatch: when spawned as a child worker or --compile-module
    // subprocess, immediately enter the worker CLI entrypoint!
    if (workerlet_is_worker_cli(argc, argv)) {
        return workerlet_worker_cli_main(argc, argv);
    }
    require(argc == 2, "usage: test-embedded-worker-sandbox <workerlet-core>");
    const char* sidecar_worker = argv[1];
    const char* self_exe = argv[0];

    check_compile_lifetime(self_exe);

    // 1. Sidecar workerlet-core (source + compiled bytecode w/ borrowed RO source)
    run_strict_worker_roundtrip(sidecar_worker, "sidecar-src", false);
    run_strict_worker_roundtrip(sidecar_worker, "sidecar-bc", true);

    // 2. Single-binary self-spawn (this executable IS the sandboxed worker!)
    run_strict_worker_roundtrip(self_exe, "singlebin-src", false);
    run_strict_worker_roundtrip(self_exe, "singlebin-bc", true);

#if defined(__APPLE__) && !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_TSAN_BUILD) &&      \
    !defined(WORKERLET_SANITIZER_SANDBOX)
    // 3. macOS in-worker phys_footprint memory ceiling enforcement (Stage S2):
    // Configure js_heap_limit = 32 MiB and process_memory_limit = 32 MiB, then
    // progressively dirty 1 MiB Uint8Array pages inside JS so total process
    // phys_footprint (native runtime + JS buffers) crosses 32 MiB BEFORE JS
    // hits js_heap_limit. The worker must terminate itself via _exit(137).
    {
        const std::string oom_js =
            "const keep = [];\n"
            "export default { fetch() {\n"
            "  for (let n = 0; n < 31; ++n) {\n"
            "    const b = new Uint8Array(1024 * 1024);\n"
            "    for (let i = 0; i < b.length; i += 4096) b[i] = (n + i) & 255;\n"
            "    keep.push(b);\n"
            "    let s = 0; for (let k = 0; k < 50000; ++k) s += b[k];\n"
            "  }\n"
            "  return new Response('survived:' + keep.length);\n"
            "} };\n";
        workerlet_worker_config cfg;
        workerlet_worker_config_init(&cfg);
        cfg.worker_path = sidecar_worker;
        cfg.strict_sandbox = 1u;
        cfg.js_heap_limit = 32ULL * 1024ULL * 1024ULL;
        cfg.process_memory_limit = 32ULL * 1024ULL * 1024ULL;
        workerlet_worker* worker = NULL;
        require_ok(workerlet_worker_spawn_ex(&cfg, NULL, &worker),
                   "spawn darwin phys_footprint worker");
        require_ok(workerlet_worker_load_bundle_named(
                       worker, reinterpret_cast<const uint8_t*>(oom_js.data()), oom_js.size(),
                       "file:///darwin-oom.js"),
                   "load darwin oom bundle");
        pump_until(worker,
                   [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
        require_ok(
            workerlet_worker_begin_bodyless_request(worker, 1, "GET", "https://oom.test/", NULL, 0),
            "begin darwin oom request");
        bool saw_exit = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline && !saw_exit) {
            const workerlet_result fl = workerlet_worker_flush(worker);
            require(fl == WORKERLET_OK || fl == WORKERLET_WOULD_BLOCK || fl == WORKERLET_CLOSED,
                    "flush darwin oom");
            workerlet_event ev;
            std::memset(&ev, 0, sizeof(ev));
            ev.struct_size = sizeof(ev);
            const workerlet_result rc = workerlet_worker_next_event(worker, &ev);
            if (rc == WORKERLET_OK) {
                if (ev.type == WORKERLET_EVENT_EXIT) {
                    saw_exit = true;
                    break;
                }
                if (ev.type == WORKERLET_EVENT_ERROR) {
                    std::string emsg(reinterpret_cast<const char*>(ev.payload.data),
                                     ev.payload.size);
                    require(false,
                            "darwin phys_footprint worker errored instead of exiting: " + emsg);
                }
                require(ev.type != WORKERLET_EVENT_RESPONSE_END,
                        "darwin phys_footprint ceiling failed to terminate over-budget worker");
                continue;
            }
            if (rc == WORKERLET_CLOSED) {
                saw_exit = true;
                break;
            }
            require(rc == WORKERLET_WOULD_BLOCK, "next_event darwin oom");
            workerlet_pollfd pfd = {};
            pfd.fd = workerlet_worker_fd(worker);
            pfd.events = POLLIN | (fl == WORKERLET_WOULD_BLOCK ? POLLOUT : 0);
            (void)workerlet::win32::workerlet_poll(&pfd, 1, 50);
        }
        workerlet_worker_destroy(worker);
        require(saw_exit, "darwin phys_footprint worker did not exit when exceeding memory limit");
    }
#endif

#if defined(_WIN32)
#if !defined(WORKERLET_ASAN_BUILD) && !defined(WORKERLET_SANITIZER_SANDBOX)
    check_win32_compile_trampoline(sidecar_worker);
#endif
    check_win32_writable_borrowed_source_rejected(sidecar_worker);

    // 4. Windows in-worker handle-quota enforcement (NEW-P1-2):
    // Verify file_descriptor_limit <= reserve (budget 0) fails workerlet:fs
    // readText/stat/list with EMFILE, while default budget (64) succeeds.
    {
        const std::string fs_js =
            "import { fs } from 'workerlet:fs';\n"
            "export default { fetch() {\n"
            "  const results = {};\n"
            "  for (const [k, fn] of [\n"
            "    ['read', () => fs.readText('C:/Windows/win.ini').length > 0 ? 'ok' : 'empty'],\n"
            "    ['stat', () => fs.stat('C:/Windows/win.ini').type],\n"
            "    ['list', () => Array.isArray(fs.list('C:/Windows')) ? 'ok' : 'bad'],\n"
            "  ]) {\n"
            "    try { results[k] = fn(); } catch (e) { results[k] = String(e?.message || e); }\n"
            "  }\n"
            "  return new Response(JSON.stringify(results));\n"
            "} };\n";
        const char* fs_module = "workerlet:fs";
        workerlet_permission_rule read_rule;
        std::memset(&read_rule, 0, sizeof(read_rule));
        read_rule.struct_size = sizeof(read_rule);
        read_rule.action = WORKERLET_PERMISSION_ALLOW;
        read_rule.permission = WORKERLET_PERMISSION_READ;
        read_rule.resource = "C:/Windows";
        read_rule.rule_id = 1u;

        workerlet_capability_policy cap_policy;
        workerlet_capability_policy_init(&cap_policy);
        cap_policy.application_identity = "win32-fd-quota";
        cap_policy.allowed_modules = &fs_module;
        cap_policy.allowed_module_count = 1u;
        cap_policy.rules = &read_rule;
        cap_policy.rule_count = 1u;

        auto run_fs_case = [&](uint32_t fd_limit) -> std::string {
            workerlet_worker_config cfg;
            workerlet_worker_config_init(&cfg);
            workerlet_resource_limits limits;
            workerlet_resource_limits_init(&limits);
            limits.enabled_fields = WORKERLET_RESOURCE_LIMIT_FILE_DESCRIPTORS;
            limits.file_descriptors = fd_limit;
            cfg.worker_path = sidecar_worker;
            cfg.strict_sandbox = 1u;
            cfg.resource_limits = &limits;
            cfg.capability_policy = &cap_policy;
            workerlet_worker* worker = NULL;
            require_ok(workerlet_worker_spawn_ex(&cfg, NULL, &worker),
                       "spawn win32 fd-quota worker");
            require_ok(workerlet_worker_load_bundle_named(
                           worker, reinterpret_cast<const uint8_t*>(fs_js.data()), fs_js.size(),
                           "file:///win32-fd-quota.js"),
                       "load win32 fd-quota bundle");
            pump_until(worker,
                       [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
            require_ok(workerlet_worker_begin_bodyless_request(worker, 1, "GET",
                                                               "https://quota.test/", NULL, 0),
                       "begin win32 fd-quota request");
            std::string body;
            bool ended = false;
            while (!ended) {
                pump_until(worker, [&](const workerlet_event& ev) {
                    if (ev.type == WORKERLET_EVENT_RESPONSE_BODY) {
                        body.append(reinterpret_cast<const char*>(ev.payload.data),
                                    ev.payload.size);
                        return false;
                    }
                    if (ev.type == WORKERLET_EVENT_RESPONSE_END) {
                        ended = true;
                        return true;
                    }
                    require(ev.type != WORKERLET_EVENT_EXIT,
                            "unexpected worker exit during win32 fd-quota test");
                    return false;
                });
            }
            workerlet_worker_destroy(worker);
            return body;
        };

        const std::string tight_body = run_fs_case(16u);
        require(tight_body ==
                    "{\"read\":\"filesystem operation failed\",\"stat\":\"filesystem operation "
                    "failed\",\"list\":\"filesystem operation failed\"}",
                "win32 tight fd quota (16) failed to reject workerlet:fs ops: " + tight_body);
        const std::string normal_body = run_fs_case(64u);
        require(normal_body.find("\"read\":\"ok\"") != std::string::npos &&
                    normal_body.find("\"stat\":\"file\"") != std::string::npos &&
                    normal_body.find("\"list\":\"ok\"") != std::string::npos,
                "win32 normal fd quota (64) unexpectedly failed workerlet:fs ops: " + normal_body);
    }
#endif

    // 5. Owner-only Unicode directory (unicode-雪-self) self-spawn + sibling
    //    unauthorized read denial test.
    check_unicode_owner_only_self_spawn_and_sibling_denial(self_exe);

    std::cout << "PASS test-embedded-worker-sandbox (sidecar + single-binary strict)" << std::endl;
    return 0;
}
