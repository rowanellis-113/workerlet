// End-to-end C++11 SDK & ABI runtime wrapper tests (Stage 7.4.2 TC-05 / R-12).
// Exercises workerlet::Worker ctors/move/methods/cancel_request, workerlet::Error
// carrying workerlet_last_error(), CapabilityPolicyBuilder::{deny, net_default},
// recommended_worker_count/available_cpus, workerlet_channel_event_init_sized,
// workerlet_worker_channel_half_close, workerlet_worker_channel_close_bytes
// (embedded '\0'), WORKERLET_SPAWN_FLAG_WIN32_USER_FS, workerlet_is_worker_cli
// "--" stop, and > 16 MiB source rejection.

#include "common/win32_compat.h"

#include "common/protocol.h"
#include "workerlet/runtime.hpp"
#include "workerlet/worker_embed.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

void require_ok(workerlet_result r, const char* message) {
    if (r != WORKERLET_OK) {
        const char* detail = workerlet_last_error();
        std::fprintf(stderr, "FAIL: %s -> %s (%s)\n", message, workerlet_result_string(r),
                     detail ? detail : "no detail");
        std::exit(1);
    }
}

// In-binary FetchRPC v4 peer mode used when this test executable spawns ITSELF
// to verify exact wire bytes for workerlet_worker_channel_half_close,
// workerlet_worker_channel_close_bytes (embedded '\0'), and Worker channel
// wrapper methods (upgrade, send, grant, close, cancel, confirm).
int run_wire_peer(int ipc_fd) {
    namespace p = workerlet::protocol;
    auto read_exact = [ipc_fd](size_t count, std::vector<uint8_t>* out) -> bool {
        out->resize(count);
        size_t got = 0;
        while (got < count) {
            const ssize_t n = workerlet::win32::recv_fd(ipc_fd, &(*out)[0] + got, count - got, 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return false;
            }
            got += static_cast<size_t>(n);
        }
        return true;
    };
    auto read_frame = [&](p::Frame* frame) -> bool {
        std::vector<uint8_t> hdr;
        if (!read_exact(p::kHeaderSize, &hdr)) {
            return false;
        }
        const uint32_t plen = p::load_u32_at(&hdr[0] + 20);
        std::vector<uint8_t> payload;
        if (plen > 0 && !read_exact(plen, &payload)) {
            return false;
        }
        frame->version = p::load_u16_at(&hdr[0] + 4);
        frame->type = p::load_u16_at(&hdr[0] + 6);
        frame->flags = p::load_u32_at(&hdr[0] + 8);
        frame->request_id = p::load_u32_at(&hdr[0] + 12) |
                            (static_cast<uint64_t>(p::load_u32_at(&hdr[0] + 16)) << 32);
        frame->payload.swap(payload);
        return true;
    };
    auto send_frame = [ipc_fd](uint16_t type, uint32_t flags, uint64_t rid,
                               const std::vector<uint8_t>& payload) -> bool {
        p::Frame f;
        f.version = p::kVersion;
        f.type = type;
        f.flags = flags;
        f.request_id = rid;
        f.payload = payload;
        std::vector<uint8_t> wire;
        if (!p::encode_versioned(p::kVersion, f, &wire)) {
            return false;
        }
        size_t off = 0;
        while (off < wire.size()) {
            const ssize_t n =
                workerlet::win32::send_fd(ipc_fd, &wire[0] + off, wire.size() - off, 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return false;
            }
            off += static_cast<size_t>(n);
        }
        return true;
    };

    p::Frame hello;
    if (!read_frame(&hello) || hello.type != p::kHello || hello.payload.size() < 8) {
        return 10;
    }
    const uint32_t host_caps = p::load_u32_at(&hello.payload[0] + hello.payload.size() - 8);
    workerlet_build_info build_info;
    std::memset(&build_info, 0, sizeof(build_info));
    workerlet_build_info_init(&build_info);
    if (workerlet_runtime_build_info(&build_info) != WORKERLET_OK ||
        build_info.compatibility_id == nullptr) {
        return 12;
    }
    const std::string compat(build_info.compatibility_id);
    std::vector<uint8_t> ready_payload(compat.begin(), compat.end());
    p::append_u32(&ready_payload, host_caps);
    p::append_u32(&ready_payload, 0);
    if (!send_frame(p::kReady, 0, 0, ready_payload)) {
        return 11;
    }

    // Dial 101 (to be cancelled before accept -> confirm) and Dial 102 (to be
    // accepted on channel 1 for half_close + close_bytes with embedded NUL).
    {
        p::ChannelOpenPayload open1;
        open1.dial_id = 101;
        open1.owner_kind = p::kOwnerStandalone;
        open1.channel_kind = p::kChannelKindWebSocket;
        open1.max_message_bytes = 1024U * 1024U;
        open1.url = "wss://wrapper.test/cancel";
        std::vector<uint8_t> pay1;
        if (!p::encode_channel_open(open1, &pay1) || !send_frame(p::kChannelOpen, 0, 0, pay1)) {
            return 12;
        }
        p::ChannelCancelPayload can1;
        can1.dial_id = 101;
        std::vector<uint8_t> cpay1;
        if (!p::encode_channel_cancel(can1, &cpay1) ||
            !send_frame(p::kChannelCancel, 0, 0, cpay1)) {
            return 13;
        }
    }

    bool saw_confirm_101 = false;
    bool saw_upgrade_req = false;
    bool saw_data = false;
    bool saw_grant = false;
    bool saw_half_close = false;
    bool saw_close_embedded_nul = false;
    bool saw_channel_2_close = false;
    bool saw_channel_3_cancel = false;

    p::Frame f;
    while (read_frame(&f)) {
        if (f.type == p::kChannelAck && !saw_confirm_101) {
            p::ChannelAckPayload ack;
            std::string err;
            if (!p::decode_channel_ack(&f.payload[0], f.payload.size(), &ack, &err) ||
                ack.dial_id != 101 || ack.kind != p::kAckCancel) {
                return 14;
            }
            saw_confirm_101 = true;
            // Open Dial 102 -> accepted as channel 1, and Dial 103 -> channel 2, Dial 104 -> channel 3.
            for (uint64_t did = 102; did <= 104; ++did) {
                p::ChannelOpenPayload op;
                op.dial_id = did;
                op.owner_kind = p::kOwnerStandalone;
                op.channel_kind = p::kChannelKindWebSocket;
                op.max_message_bytes = 1024U * 1024U;
                op.url = "wss://wrapper.test/ch";
                std::vector<uint8_t> pay;
                if (!p::encode_channel_open(op, &pay) || !send_frame(p::kChannelOpen, 0, 0, pay)) {
                    return 15;
                }
            }
        } else if (f.type == p::kChannelAccept) {
            p::ChannelAcceptPayload acc;
            std::string err;
            if (!p::decode_channel_accept(&f.payload[0], f.payload.size(), &acc, &err, host_caps)) {
                return 16;
            }
            p::ChannelAckPayload ack;
            ack.channel_id = acc.channel_id;
            ack.dial_id = acc.dial_id;
            ack.kind = p::kAckDialResult;
            std::vector<uint8_t> pay;
            if (!p::encode_channel_ack(ack, &pay) || !send_frame(p::kChannelAck, 0, 0, pay)) {
                return 17;
            }
        } else if (f.type == p::kRequestHead) {
            p::UpgradeTail tail;
            std::string err;
            if (!p::decode_upgrade_head(f, &tail, &err)) {
                return 18;
            }
            saw_upgrade_req = true;
            std::vector<uint8_t> resp;
            p::append_u16(&resp, 101);
            p::append_u16(&resp, 0);
            p::append_u16(&resp, 0);
            p::encode_upgrade_tail(tail, &resp);
            if (!send_frame(p::kResponseHead, p::kFlagResponseUpgrade, f.request_id, resp)) {
                return 19;
            }
        } else if (f.type == p::kChannelData) {
            saw_data = true;
        } else if (f.type == p::kChannelCredit) {
            saw_grant = true;
        } else if (f.type == p::kChannelHalfClose) {
            if (f.payload.size() != 4 || p::load_u32_at(&f.payload[0]) != 1u) {
                return 20;
            }
            saw_half_close = true;
        } else if (f.type == p::kChannelClose) {
            p::ChannelClosePayload cl;
            std::string err;
            if (!p::decode_channel_close(&f.payload[0], f.payload.size(), &cl, &err)) {
                return 21;
            }
            if (cl.channel_id == 1u) {
                const char kExpectedReason[5] = {'a', '\0', 'b', '\0', 'c'};
                if (cl.code != 1000 || cl.reason.size() != 5 ||
                    std::memcmp(cl.reason.data(), kExpectedReason, 5) != 0) {
                    return 22;
                }
                saw_close_embedded_nul = true;
                // Echo final result signal back on channel 1 DATA before closing so parent knows!
                std::vector<uint8_t> echo;
                p::append_u32(&echo, 1u);
                const char ok_msg[] = "nul-ok";
                echo.insert(echo.end(), ok_msg, ok_msg + sizeof(ok_msg) - 1);
                if (!send_frame(p::kChannelData, p::kFlagStart | p::kFlagEnd | p::kFlagChanText, 0,
                                echo)) {
                    return 23;
                }
            } else if (cl.channel_id == 2u) {
                saw_channel_2_close = true;
            }
        } else if (f.type == p::kChannelCancel) {
            p::ChannelCancelPayload can;
            std::string err;
            if (!p::decode_channel_cancel(&f.payload[0], f.payload.size(), &can, &err)) {
                return 24;
            }
            if (can.channel_id == 3u) {
                saw_channel_3_cancel = true;
                p::ChannelAckPayload ack;
                ack.channel_id = 3u;
                ack.kind = p::kAckCancel;
                std::vector<uint8_t> pay;
                if (!p::encode_channel_ack(ack, &pay) || !send_frame(p::kChannelAck, 0, 0, pay)) {
                    return 25;
                }
            }
        } else if (f.type == p::kShutdown) {
            break;
        }
    }
    return (saw_confirm_101 && saw_upgrade_req && saw_data && saw_grant && saw_half_close &&
            saw_close_embedded_nul && saw_channel_2_close && saw_channel_3_cancel)
               ? 0
               : 26;
}

template <class Fn> void pump_until(workerlet_worker* w, Fn on_event) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        const workerlet_result fl = workerlet_worker_flush(w);
        require(fl == WORKERLET_OK || fl == WORKERLET_WOULD_BLOCK, "flush");
        workerlet_event ev;
        std::memset(&ev, 0, sizeof(ev));
        ev.struct_size = sizeof(ev);
        const workerlet_result rc = workerlet_worker_next_event(w, &ev);
        if (rc == WORKERLET_OK) {
            if (on_event(ev)) {
                return;
            }
            continue;
        }
        require(rc == WORKERLET_WOULD_BLOCK, "next_event");
        workerlet_pollfd pfd;
        std::memset(&pfd, 0, sizeof(pfd));
        pfd.fd = workerlet_worker_fd(w);
        pfd.events = POLLIN | (fl == WORKERLET_WOULD_BLOCK ? POLLOUT : 0);
        (void)workerlet::win32::workerlet_poll(&pfd, 1, 20);
    }
    require(false, "timed out waiting for worker event");
}

void test_is_worker_cli_double_dash() {
    char a0[] = "host-app";
    char dash[] = "--";
    char ipc[] = "--ipc-fd";
    char ipc_eq[] = "--ipc-fd=8";
    char num[] = "8";
    char comp[] = "--compile-module";
    char user_flag[] = "--port=8080";

    char* before1[] = {a0, ipc, num, NULL};
    require(workerlet_is_worker_cli(3, before1) == 1, "--ipc-fd before --");

    char* before2[] = {a0, user_flag, ipc_eq, NULL};
    require(workerlet_is_worker_cli(3, before2) == 1, "--ipc-fd= before --");

    char* before3[] = {a0, comp, NULL};
    require(workerlet_is_worker_cli(2, before3) == 1, "--compile-module before --");

    char* after1[] = {a0, dash, ipc, num, NULL};
    require(workerlet_is_worker_cli(4, after1) == 0, "-- stops scanning before --ipc-fd");

    char* after2[] = {a0, user_flag, dash, ipc_eq, NULL};
    require(workerlet_is_worker_cli(4, after2) == 0, "-- stops scanning before --ipc-fd=");

    char* after3[] = {a0, dash, comp, NULL};
    require(workerlet_is_worker_cli(3, after3) == 0, "-- stops scanning before --compile-module");
}

void test_error_detail_and_size_caps(const char* worker_exe) {
    // 1. Compile failure populates workerlet_last_error() and workerlet::Error::what().
    workerlet_compile_options copts;
    require_ok(workerlet_compile_options_init(&copts, sizeof(copts)), "compile_options_init");
    copts.worker_path = worker_exe;
    copts.source_name = "file:///bad-syntax.js";
    const char bad_js[] = "export default { fetch( {";
    workerlet_compile_result cres = {NULL, 0};
    const workerlet_result crc = workerlet_compile_module_bytecode(
        &copts, reinterpret_cast<const uint8_t*>(bad_js), sizeof(bad_js) - 1, &cres);
    require(crc == WORKERLET_CHILD_ERROR, "syntax error returns WORKERLET_CHILD_ERROR");
    const char* detail = workerlet_last_error();
    require(detail != NULL && detail[0] != '\0', "compile error sets workerlet_last_error()");
    workerlet::Error err_obj(crc);
    const std::string what_str(err_obj.what());
    require(err_obj.result() == WORKERLET_CHILD_ERROR &&
                what_str.find("worker process error: ") == 0 && what_str.size() > 22,
            "workerlet::Error carries workerlet_last_error()");

    // 2. > 16 MiB rejection on both compile_module_bytecode and immutable_source_create.
    const size_t kOver16MiB = 16U * 1024U * 1024U + 1U;
    std::vector<uint8_t> huge(kOver16MiB, static_cast<uint8_t>(';'));
    require(workerlet_compile_module_bytecode(&copts, &huge[0], huge.size(), &cres) ==
                    WORKERLET_INVALID_ARGUMENT &&
                workerlet_last_error() != NULL,
            "compile_module_bytecode > 16 MiB rejected");
    int64_t handle = -1;
    require(workerlet_immutable_source_create(&huge[0], huge.size(), &handle) ==
                    WORKERLET_INVALID_ARGUMENT &&
                workerlet_last_error() != NULL,
            "immutable_source_create > 16 MiB rejected");

    // 3. workerlet::Worker constructor throws workerlet::Error on invalid config / bad UTF-8 path.
    workerlet_worker_config bad_cfg;
    workerlet_worker_config_init(&bad_cfg);
    bad_cfg.abi_version = 0;
    bool caught = false;
    try {
        workerlet::Worker bad_worker(bad_cfg);
    } catch (const workerlet::Error& e) {
        caught = (e.result() == WORKERLET_INVALID_ARGUMENT);
    }
    require(caught, "Worker ctor throws workerlet::Error on bad config");

#if defined(_WIN32)
    workerlet_worker_config bad_utf8_cfg;
    workerlet_worker_config_init(&bad_utf8_cfg);
    const char invalid_utf8_path[] = {'C', ':', '/', '\xFF', '\xFE', '\0'};
    bad_utf8_cfg.worker_path = invalid_utf8_path;
    bool caught_utf8 = false;
    try {
        workerlet::Worker w_utf8(bad_utf8_cfg);
    } catch (const workerlet::Error& e) {
        caught_utf8 = (e.result() == WORKERLET_INVALID_ARGUMENT &&
                       std::string(e.what()).find("invalid UTF-8") != std::string::npos);
    }
    require(caught_utf8, "Worker ctor throws workerlet::Error with UTF-8 detail on Windows");
#endif
}

void test_worker_wrapper_lifecycle_and_cancel_request(const char* worker_exe) {
    // Exercise CapabilityPolicyBuilder::{deny, net_default}, Worker 1-arg & 2-arg
    // ctors, move ctor, move-assignment, WORKERLET_SPAWN_FLAG_WIN32_USER_FS,
    // topology helpers, and Worker::cancel_request().
    const uint32_t rec = workerlet::recommended_worker_count();
    const std::vector<uint32_t> cpus = workerlet::available_cpus();
    (void)rec;

    workerlet::CapabilityPolicyBuilder policy_builder;
    policy_builder.application_identity("cpp-wrapper-app")
        .allow_module("workerlet:env")
        .allow(WORKERLET_PERMISSION_ENV, "APP_*", 1)
        .deny(WORKERLET_PERMISSION_ENV, "APP_BLOCKED", 2)
        .deny(WORKERLET_PERMISSION_RAW_SOCKET, 3)
        .environment("APP_VISIBLE", "yes")
        .net_default(WORKERLET_EGRESS_DENY);

    workerlet_worker_config cfg1;
    require_ok(workerlet_worker_config_init(&cfg1), "config_init 1");
    cfg1.worker_path = worker_exe;

    // 1-arg ctor + move ctor
    workerlet::Worker w1(cfg1);
    require(w1.get() != NULL && w1.fd() >= 0 && w1.pid() > 0, "w1 valid after 1-arg ctor");
    const int64_t first_pid = w1.pid();
    workerlet::Worker w_moved(std::move(w1));
    require(w1.get() == NULL && w_moved.get() != NULL && w_moved.pid() == first_pid,
            "Worker move constructor transfers ownership");

    if (!cpus.empty()) {
        try {
            w_moved.set_cpu_affinity(cpus[0]);
        } catch (const workerlet::Error& e) {
#if defined(__APPLE__)
            require(e.result() == WORKERLET_SYSTEM_ERROR, "macOS set_cpu_affinity ENOTSUP");
#else
            (void)e;
            require(false, "set_cpu_affinity failed unexpectedly");
#endif
        }
    }

    // 2-arg ctor with CapabilityPolicyBuilder + WORKERLET_SPAWN_FLAG_WIN32_USER_FS + MODULE_WORKER
    workerlet_worker_config cfg2;
    require_ok(workerlet_worker_config_init(&cfg2), "config_init 2");
    cfg2.worker_path = worker_exe;
    cfg2.strict_sandbox = 1;
    cfg2.capability_policy = &policy_builder.descriptor();

    workerlet_protocol_options opts;
    require_ok(workerlet_protocol_options_init(&opts, sizeof(opts)), "protocol_options_init");
    opts.descriptor_version = WORKERLET_PROTOCOL_DESCRIPTOR_VERSION_2;
    opts.capabilities = WORKERLET_PROTOCOL_CAP_MODULE_WORKER;
    opts.spawn_flags = WORKERLET_SPAWN_FLAG_WIN32_USER_FS;

    // Verify unknown spawn_flags bit is rejected.
    workerlet_protocol_options bad_opts = opts;
    bad_opts.spawn_flags = static_cast<uint16_t>(1u << 15);
    bool rejected_flag = false;
    try {
        workerlet::Worker w_bad(cfg2, bad_opts);
    } catch (const workerlet::Error& e) {
        rejected_flag = (e.result() == WORKERLET_INVALID_ARGUMENT);
    }
    require(rejected_flag, "unknown spawn_flags bit rejected");

    workerlet::Worker w2(cfg2, opts);
    // Move-assign over w_moved (destroying & reaping the previous worker cleanly).
    w_moved = std::move(w2);
    require(w2.get() == NULL && w_moved.get() != NULL,
            "Worker move-assignment transfers ownership");

    const std::string js = "export default {\n"
                           "  async fetch(req, env) {\n"
                           "    if (req.url.endsWith('/hang')) {\n"
                           "      await new Promise(() => {});\n"
                           "    }\n"
                           "    return new Response('env=' + env.APP_VISIBLE);\n"
                           "  }\n"
                           "};\n";
    require_ok(workerlet_worker_load_bundle_named(w_moved.get(),
                                                  reinterpret_cast<const uint8_t*>(js.data()),
                                                  js.size(), "file:///wrapper-app.js"),
               "load_bundle_named");

    pump_until(w_moved.get(),
               [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
    const workerlet_protocol_info pinfo = w_moved.protocol_info();
    require(pinfo.wire_version == 4 &&
                (pinfo.effective_capabilities & WORKERLET_PROTOCOL_CAP_MODULE_WORKER) != 0,
            "Worker::protocol_info reports negotiated MODULE_WORKER");

    // Start a hanging request #1, cancel it via Worker::cancel_request(1), then complete request #2.
    require_ok(workerlet_worker_begin_bodyless_request(w_moved.get(), 1, "GET",
                                                       "https://wrapper.test/hang", NULL, 0),
               "begin hanging request 1");
    require_ok(workerlet_worker_flush(w_moved.get()), "flush hanging request 1");
    require_ok(w_moved.cancel_request(1), "Worker::cancel_request(1)");

    require_ok(workerlet_worker_begin_bodyless_request(w_moved.get(), 2, "GET",
                                                       "https://wrapper.test/ok", NULL, 0),
               "begin request 2");
    std::string body;
    pump_until(w_moved.get(), [&](const workerlet_event& ev) {
        if (ev.request_id == 2 && ev.type == WORKERLET_EVENT_RESPONSE_BODY) {
            body.append(reinterpret_cast<const char*>(ev.payload.data), ev.payload.size);
        }
        return ev.request_id == 2 && ev.type == WORKERLET_EVENT_RESPONSE_END;
    });
    require(body == "env=yes", "request 2 succeeded after cancel_request(1)");
    require_ok(workerlet_worker_shutdown(w_moved.get()), "shutdown w_moved");
}

void test_channel_wrapper_half_close_and_close_bytes(const char* self_exe, const char* worker_exe) {
    // 1. Verify workerlet_worker_channel_half_close is gated with WORKERLET_PROTOCOL_ERROR
    //    when HALF_CLOSE was not negotiated (against real workerlet-core).
    {
        workerlet_worker_config cfg;
        require_ok(workerlet_worker_config_init(&cfg), "cfg init real");
        cfg.worker_path = worker_exe;
        workerlet_protocol_options opts;
        require_ok(workerlet_protocol_options_init(&opts, sizeof(opts)), "opts init real");
        opts.capabilities = WORKERLET_PROTOCOL_CAP_CHANNEL_LAYOUT_A2 |
                            WORKERLET_PROTOCOL_CAP_DUPLEX_CHANNEL | WORKERLET_PROTOCOL_CAP_UPGRADE |
                            WORKERLET_PROTOCOL_CAP_CHANNEL_CONFIRM;
        workerlet::Worker w(cfg, opts);
        const char js[] = "export default { fetch() { return new Response('ok'); } };";
        require_ok(workerlet_worker_load_bundle(w.get(), reinterpret_cast<const uint8_t*>(js),
                                                sizeof(js) - 1),
                   "load bundle");
        pump_until(w.get(),
                   [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });
        require(workerlet_worker_channel_half_close(w.get(), 1) == WORKERLET_PROTOCOL_ERROR,
                "half_close gated when worker did not negotiate HALF_CLOSE");
    }

    // 2. Spawn self_exe in wire-peer mode with HALF_CLOSE + CHANNEL_CONFIRM + UPGRADE
    //    to exercise Worker::{confirm, upgrade, send, grant, close, cancel},
    //    workerlet_channel_event_init_sized, workerlet_worker_channel_half_close,
    //    and workerlet_worker_channel_close_bytes with embedded '\0' bytes.
    workerlet_worker_config cfg;
    require_ok(workerlet_worker_config_init(&cfg), "cfg init peer");
    cfg.worker_path = self_exe;
    workerlet_protocol_options opts;
    require_ok(workerlet_protocol_options_init(&opts, sizeof(opts)), "opts init peer");
    opts.capabilities = WORKERLET_PROTOCOL_CAP_CHANNEL_LAYOUT_A2 |
                        WORKERLET_PROTOCOL_CAP_DUPLEX_CHANNEL | WORKERLET_PROTOCOL_CAP_UPGRADE |
                        WORKERLET_PROTOCOL_CAP_HALF_CLOSE | WORKERLET_PROTOCOL_CAP_CHANNEL_CONFIRM;
    workerlet::Worker w(cfg, opts);
    pump_until(w.get(), [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_READY; });

    // Receive DIAL 101 + CANCEL 101, then confirm via Worker::confirm().
    bool saw_dial_101 = false;
    pump_until(w.get(), [&](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_CHANNEL_DIAL) {
            workerlet_channel_event cev;
            require_ok(workerlet_channel_event_init_sized(&cev, sizeof(cev)),
                       "channel_event_init_sized");
            require_ok(workerlet_channel_event_decode(&ev, &cev, sizeof(cev)), "decode dial 101");
            require(cev.dial_id == 101, "dial 101 id");
            saw_dial_101 = true;
            return false;
        }
        if (ev.type == WORKERLET_EVENT_CHANNEL_CANCEL) {
            workerlet_channel_event cev;
            require_ok(workerlet_channel_event_init_sized(&cev, sizeof(cev)),
                       "channel_event_init_sized cancel");
            require_ok(workerlet_channel_event_decode(&ev, &cev, sizeof(cev)), "decode cancel 101");
            require(saw_dial_101 && cev.channel_id == 0 && cev.dial_id == 101,
                    "pending cancel 101");
            return true;
        }
        return false;
    });
    require_ok(w.confirm(0, 101, WORKERLET_CHANNEL_ACK_CANCEL), "Worker::confirm(0, 101)");

    // Receive DIALs 102, 103, 104 -> accept onto channels 1, 2, 3 and await ACK_DIAL_RESULTs.
    int dials_seen = 0;
    pump_until(w.get(), [&](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_CHANNEL_DIAL) {
            ++dials_seen;
        }
        return dials_seen == 3;
    });
    require_ok(workerlet_worker_dial_accept(w.get(), 102, 1, 1024U * 1024U, ""), "accept 102->1");
    require_ok(workerlet_worker_dial_accept(w.get(), 103, 2, 1024U * 1024U, ""), "accept 103->2");
    require_ok(workerlet_worker_dial_accept(w.get(), 104, 3, 1024U * 1024U, ""), "accept 104->3");
    int acks_seen = 0;
    pump_until(w.get(), [&](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_CHANNEL_ACK) {
            ++acks_seen;
        }
        return acks_seen == 3;
    });

    // Exercise Worker::upgrade on request 10 -> channel 4, send, grant, close, cancel,
    // half_close, and close_bytes (embedded '\0').
    require_ok(w.upgrade(10, 4, 1024U * 1024U), "Worker::upgrade");
    require_ok(workerlet_worker_begin_bodyless_request(w.get(), 10, "GET",
                                                       "https://wrapper.test/ws", NULL, 0),
               "begin upgrade request");
    pump_until(w.get(), [](const workerlet_event& ev) {
        return ev.type == WORKERLET_EVENT_RESPONSE_HEAD && ev.status == 101 && ev.credit == 4;
    });

    const uint8_t payload_byte = 'z';
    require_ok(
        w.send(4, &payload_byte, 1, WORKERLET_CHANNEL_FLAG_START | WORKERLET_CHANNEL_FLAG_END),
        "Worker::send");
    require_ok(w.grant(1, 2048), "Worker::grant");
    require_ok(workerlet_worker_channel_half_close(w.get(), 1),
               "workerlet_worker_channel_half_close");
    // Sending after half_close on channel 1 must fail with WORKERLET_PROTOCOL_ERROR.
    require(
        w.send(1, &payload_byte, 1, WORKERLET_CHANNEL_FLAG_START | WORKERLET_CHANNEL_FLAG_END) ==
            WORKERLET_PROTOCOL_ERROR,
        "send rejected after half_close");

    // Close channel 1 with counted reason containing two embedded NUL bytes!
    const uint8_t embedded_nul_reason[5] = {'a', '\0', 'b', '\0', 'c'};
    require_ok(workerlet_worker_channel_close_bytes(w.get(), 1, 0, 1000, embedded_nul_reason,
                                                    sizeof(embedded_nul_reason)),
               "workerlet_worker_channel_close_bytes with embedded NUL");

    // Exercise Worker::close on channel 2 and Worker::cancel on channel 3.
    require_ok(w.close(2, 1000, "bye"), "Worker::close");
    require_ok(w.cancel(3, WORKERLET_CANCEL_REASON_LOCAL), "Worker::cancel");

    // Peer verifies exact embedded-NUL reason bytes and echoes "nul-ok" on channel 1,
    // plus sends terminal ACK for channel 3 cancel.
    bool saw_nul_ok = false;
    bool saw_cancel_ack = false;
    pump_until(w.get(), [&](const workerlet_event& ev) {
        if (ev.type == WORKERLET_EVENT_CHANNEL_DATA) {
            workerlet_channel_event cev;
            workerlet_channel_event_init(&cev);
            require_ok(workerlet_channel_event_decode(&ev, &cev, sizeof(cev)), "decode echo");
            const std::string msg(reinterpret_cast<const char*>(cev.message.data),
                                  cev.message.size);
            require(cev.channel_id == 1 && msg == "nul-ok",
                    "peer confirmed exact embedded-NUL reason");
            saw_nul_ok = true;
        } else if (ev.type == WORKERLET_EVENT_CHANNEL_ACK) {
            saw_cancel_ack = true;
        }
        return saw_nul_ok && saw_cancel_ack;
    });

    require_ok(workerlet_worker_shutdown(w.get()), "shutdown peer");
    pump_until(w.get(), [](const workerlet_event& ev) { return ev.type == WORKERLET_EVENT_EXIT; });
}

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    workerlet::win32::set_binary_file_defaults();
    (void)workerlet::win32::ensure_winsock();
    std::vector<std::string> utf8_storage;
    std::vector<char*> utf8_argv;
    if (!workerlet::win32::parse_wide_command_line_utf8(&utf8_storage, &utf8_argv)) {
        return 2;
    }
    argc = static_cast<int>(utf8_storage.size());
    argv = &utf8_argv[0];
#endif
    // Check if spawned as the in-binary wire peer (`--ipc-fd <fd>`).
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--ipc-fd") == 0) {
            const char* raw = argv[i + 1];
#if defined(_WIN32)
            char* end = NULL;
            const unsigned long long h = std::strtoull(raw, &end, 10);
            const int fd = _open_osfhandle(static_cast<intptr_t>(static_cast<uintptr_t>(h)),
                                           _O_RDWR | _O_BINARY);
#else
            const int fd = std::atoi(raw);
#endif
            if (fd < 0) {
                return 2;
            }
            return run_wire_peer(fd);
        }
    }

    require(argc == 2, "usage: test-cpp-runtime-wrapper <workerlet-core>");
    const char* self_exe = argv[0];
    const char* worker_exe = argv[1];

    test_is_worker_cli_double_dash();
    test_error_detail_and_size_caps(worker_exe);
    test_worker_wrapper_lifecycle_and_cancel_request(worker_exe);
    test_channel_wrapper_half_close_and_close_bytes(self_exe, worker_exe);

    std::puts("PASS test-cpp-runtime-wrapper");
    return 0;
}
