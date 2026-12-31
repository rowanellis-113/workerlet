// Fake worker-side IPC peer for the channel ABI tests (GLM T07).
//
// Spawned through workerlet_worker_spawn_ex with worker_path pointing at
// this binary: the client treats it as a worker process. The peer
// speaks the worker side of FetchRPC v4 from --ipc-fd, drives a
// scenario from explicit test-only argv (or a Windows .exe.cfg sidecar),
// and appends one hex line per received frame (type, flags, request_id,
// payload) to the file named by --test-log so the test can assert exact
// wire bytes. No ambient settings are inherited across the production
// spawn boundary.
#include "common/win32_compat.h"

#include "build_identity.h"
#include "common/protocol.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

int ipc_fd = -1;
std::string log_path;
FILE* log_file = nullptr;

void wait_until_killed() {
#if defined(_WIN32)
    Sleep(60000);
#else
    pause();
#endif
}

void log_frame(const workerlet::protocol::Frame& frame) {
    if (log_file == nullptr) {
        return;
    }
    std::fprintf(log_file, "type=%u flags=%u rid=%llu payload=", frame.type, frame.flags,
                 static_cast<unsigned long long>(frame.request_id));
    for (size_t i = 0; i < frame.payload.size(); ++i) {
        std::fprintf(log_file, "%02x", frame.payload[i]);
    }
    std::fprintf(log_file, "\n");
    std::fflush(log_file);
}

void send_frame(uint16_t type, uint32_t flags, uint64_t request_id,
                const std::vector<uint8_t>& payload) {
    workerlet::protocol::Frame frame;
    frame.type = type;
    frame.flags = flags;
    frame.request_id = request_id;
    frame.version = workerlet::protocol::kVersion;
    frame.payload = payload;
    std::vector<uint8_t> wire;
    if (!workerlet::protocol::encode_versioned(4, frame, &wire)) {
        _exit(3);
    }
    size_t written = 0;
    while (written < wire.size()) {
        const ssize_t n =
            workerlet::win32::send_fd(ipc_fd, wire.data() + written, wire.size() - written, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            _exit(4);
        }
        written += static_cast<size_t>(n);
    }
}

void send_ready(uint32_t caps) {
    // Emit the real 71-byte compatibility id + 8-byte v4 capability tail.
    const std::string compat(WORKERLET_BUILD_COMPATIBILITY_ID);
    std::vector<uint8_t> payload(compat.begin(), compat.end());
    workerlet::protocol::append_u32(&payload, caps);
    workerlet::protocol::append_u32(&payload, 0);
    send_frame(workerlet::protocol::kReady, 0, 0, payload);
}

bool read_exact(size_t count, std::vector<uint8_t>* out) {
    out->resize(count);
    size_t got = 0;
    while (got < count) {
        const ssize_t n = workerlet::win32::recv_fd(ipc_fd, out->data() + got, count - got, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

// Reads one frame (blocking). Returns false on EOF/error.
bool read_frame(workerlet::protocol::Frame* frame) {
    std::vector<uint8_t> header;
    if (!read_exact(workerlet::protocol::kHeaderSize, &header)) {
        return false;
    }
    const uint32_t payload_size = workerlet::protocol::load_u32_at(header.data() + 20);
    std::vector<uint8_t> payload;
    if (payload_size > 0 && !read_exact(payload_size, &payload)) {
        return false;
    }
    frame->type = workerlet::protocol::load_u16_at(header.data() + 6);
    frame->flags = workerlet::protocol::load_u32_at(header.data() + 8);
    frame->request_id =
        workerlet::protocol::load_u32_at(header.data() + 12) |
        (static_cast<uint64_t>(workerlet::protocol::load_u32_at(header.data() + 16)) << 32);
    frame->version = workerlet::protocol::load_u16_at(header.data() + 4);
    frame->payload = payload;
    return true;
}

void send_dial(uint64_t dial_id, const char* url) {
    workerlet::protocol::ChannelOpenPayload open;
    open.channel_id = 0;
    open.dial_id = dial_id;
    open.owner_kind = workerlet::protocol::kOwnerStandalone;
    open.channel_kind = workerlet::protocol::kChannelKindWebSocket;
    open.max_message_bytes = 1024u * 1024u;
    open.url = url;
    open.protocols.push_back("chat");
    std::vector<uint8_t> payload;
    if (!workerlet::protocol::encode_channel_open(open, &payload)) {
        _exit(5);
    }
    send_frame(workerlet::protocol::kChannelOpen, 0, 0, payload);
}

#if defined(_WIN32)
bool load_win32_sidecar_config(std::string* out_scenario, std::string* out_log) {
    std::wstring self_path;
    if (!workerlet::win32::current_module_path_w(&self_path)) {
        return false;
    }
    const std::wstring cfg_path = self_path + L".cfg";
    FILE* f = _wfopen(cfg_path.c_str(), L"rb");
    if (!f) {
        return false;
    }
    std::string contents;
    char buf[512];
    for (;;) {
        const size_t n = std::fread(buf, 1, sizeof(buf), f);
        if (n > 0) {
            contents.append(buf, n);
        }
        if (n < sizeof(buf)) {
            break;
        }
    }
    std::fclose(f);
    const size_t nl = contents.find('\n');
    if (nl == std::string::npos) {
        return false;
    }
    std::string line1 = contents.substr(0, nl);
    std::string line2 = contents.substr(nl + 1);
    const size_t nl2 = line2.find('\n');
    if (nl2 != std::string::npos) {
        line2.resize(nl2);
    }
    if (!line1.empty() && line1[line1.size() - 1] == '\r') {
        line1.pop_back();
    }
    if (!line2.empty() && line2[line2.size() - 1] == '\r') {
        line2.pop_back();
    }
    if (line1.empty() || line2.empty()) {
        return false;
    }
    *out_scenario = line1;
    *out_log = line2;
    return true;
}
#endif

} // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    workerlet::win32::set_binary_file_defaults();
    (void)workerlet::win32::ensure_winsock();
    std::vector<std::string> utf8_argv_storage;
    std::vector<char*> utf8_argv_ptrs;
    if (!workerlet::win32::parse_wide_command_line_utf8(&utf8_argv_storage, &utf8_argv_ptrs)) {
        return 2;
    }
    argc = static_cast<int>(utf8_argv_storage.size());
    argv = &utf8_argv_ptrs[0];
#endif
    // The test's private launcher supplies fixture configuration explicitly.
    // The real spawn still supplies --ipc-fd and clears the parent environment.
    std::string early_mode;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--ipc-fd") == 0) {
            const char* raw = argv[++i];
#if defined(_WIN32)
            char* end = nullptr;
            errno = 0;
            const unsigned long long h = std::strtoull(raw, &end, 10);
            if (errno == 0 && end != raw && *end == '\0' && h != 0) {
                ipc_fd = _open_osfhandle(static_cast<intptr_t>(static_cast<uintptr_t>(h)),
                                         _O_RDWR | _O_BINARY);
            }
#else
            ipc_fd = std::atoi(raw);
#endif
        } else if (std::strcmp(argv[i], "--test-scenario") == 0) {
            early_mode = argv[++i];
        } else if (std::strcmp(argv[i], "--test-log") == 0) {
            log_path = argv[++i];
        }
    }
#if defined(_WIN32)
    if (early_mode.empty() || log_path.empty()) {
        (void)load_win32_sidecar_config(&early_mode, &log_path);
    }
#endif
    if (ipc_fd < 0 || early_mode.empty() || log_path.empty())
        return 2;
    if (std::getenv("WORKERLET_FAKE_PEER_SCENARIO") || std::getenv("WORKERLET_FAKE_PEER_LOG"))
        return 3;
#if defined(_WIN32)
    {
        std::wstring wlog;
        if (!workerlet::win32::utf8_to_wide(log_path, &wlog) || wlog.empty()) {
            return 4;
        }
        log_file = _wfopen(wlog.c_str(), L"wb");
    }
#else
    log_file = std::fopen(log_path.c_str(), "w");
#endif
    if (!log_file)
        return 4;

    workerlet::protocol::Frame frame;
    const bool hello_ok = read_frame(&frame) && frame.type == workerlet::protocol::kHello &&
                          frame.version == workerlet::protocol::kVersion;
    if (!hello_ok) {
        _exit(6);
    }
    log_frame(frame);
    // HELLO payload: [startup][A2 ext when announced][tail]; the tail
    // carries the negotiated host capabilities.
    const uint32_t caps =
        workerlet::protocol::load_u32_at(frame.payload.data() + frame.payload.size() - 8);

    const std::string mode = early_mode;
    if (mode == "ready-bad-caps") {
        send_ready(1u << 13); // unknown bit -> client protocol error
        wait_until_killed();
        return 0;
    }
    if (mode == "ready-short") {
        std::vector<uint8_t> payload(5, 0);
        send_frame(workerlet::protocol::kReady, 0, 0, payload);
        wait_until_killed();
        return 0;
    }
    if (mode == "ready-a2-without-duplex") {
        // closure violation on the READY tail
        send_ready(workerlet::protocol::kCapChannelLayoutA2);
        wait_until_killed();
        return 0;
    }

    const uint32_t full = workerlet::protocol::kCapChannelLayoutA2 |
                          workerlet::protocol::kCapDuplexChannel |
                          workerlet::protocol::kCapUpgrade | workerlet::protocol::kCapHalfClose;
    const bool confirm = mode == "confirm-pending" || mode == "confirm-crossed";
    send_ready(
        mode == "no-channels" ? 0 : full | (confirm ? workerlet::protocol::kCapChannelConfirm : 0));
    // mirror the host's own announcement so the effective set is the
    // intersection the test expects
    (void)caps;

    if (mode == "dial-flow" || mode == "queue-flow" || confirm) {
        send_dial(41, "wss://peer.test/echo");
    }
    if (mode == "confirm-pending") {
        workerlet::protocol::ChannelCancelPayload cancel;
        cancel.dial_id = 41;
        std::vector<uint8_t> payload;
        if (!workerlet::protocol::encode_channel_cancel(cancel, &payload))
            _exit(11);
        send_frame(workerlet::protocol::kChannelCancel, 0, 0, payload);
    }

    while (read_frame(&frame)) {
        log_frame(frame);
        if (mode == "confirm-crossed" && frame.type == workerlet::protocol::kChannelAccept) {
            workerlet::protocol::ChannelAckPayload ack;
            ack.channel_id = 1;
            ack.dial_id = 41;
            std::vector<uint8_t> payload;
            if (!workerlet::protocol::encode_channel_ack(ack, &payload))
                _exit(11);
            send_frame(workerlet::protocol::kChannelAck, 0, 0, payload);
            payload.clear();
            workerlet::protocol::append_u32(&payload, 1);
            payload.push_back('x');
            send_frame(workerlet::protocol::kChannelData, 3, 0, payload);
            workerlet::protocol::ChannelCancelPayload cancel;
            cancel.channel_id = 1;
            if (!workerlet::protocol::encode_channel_cancel(cancel, &payload))
                _exit(11);
            send_frame(workerlet::protocol::kChannelCancel, 0, 0, payload);
        }
        if (mode == "confirm-crossed" && frame.type == workerlet::protocol::kChannelCancel) {
            workerlet::protocol::ChannelAckPayload ack;
            ack.channel_id = 1;
            ack.kind = workerlet::protocol::kAckCancel;
            std::vector<uint8_t> payload;
            if (!workerlet::protocol::encode_channel_ack(ack, &payload))
                _exit(11);
            send_frame(workerlet::protocol::kChannelAck, 0, 0, payload);
        }
        if (confirm && frame.type == workerlet::protocol::kChannelAck) {
            workerlet::protocol::ChannelAckPayload ack;
            std::string error;
            if (!workerlet::protocol::decode_channel_ack(frame.payload.data(), frame.payload.size(),
                                                         &ack, &error) ||
                ack.kind != workerlet::protocol::kAckCancel)
                _exit(11);
            send_dial(42, "wss://peer.test/next");
        }
        if (confirm && frame.type == workerlet::protocol::kChannelReject) {
            workerlet::protocol::ChannelAckPayload ack;
            ack.dial_id = 42;
            std::vector<uint8_t> payload;
            if (!workerlet::protocol::encode_channel_ack(ack, &payload))
                _exit(11);
            send_frame(workerlet::protocol::kChannelAck, 0, 0, payload);
        }
        if ((mode == "upgrade-flow" || mode == "upgrade-reject") &&
            frame.type == workerlet::protocol::kRequestHead) {
            workerlet::protocol::UpgradeTail tail;
            std::string error;
            if (!workerlet::protocol::decode_upgrade_head(frame, &tail, &error))
                _exit(10);
            std::vector<uint8_t> response;
            workerlet::protocol::append_u16(
                &response, static_cast<uint16_t>(mode == "upgrade-flow" ? 101 : 403));
            workerlet::protocol::append_u16(&response, 0); // statusText length
            workerlet::protocol::append_u16(&response, 1);
            const std::string name = "sec-websocket-protocol", value = "chat";
            workerlet::protocol::append_u16(&response, static_cast<uint16_t>(name.size()));
            response.insert(response.end(), name.begin(), name.end());
            workerlet::protocol::append_u32(&response, static_cast<uint32_t>(value.size()));
            response.insert(response.end(), value.begin(), value.end());
            if (mode == "upgrade-flow")
                workerlet::protocol::encode_upgrade_tail(tail, &response);
            send_frame(workerlet::protocol::kResponseHead,
                       mode == "upgrade-flow" ? workerlet::protocol::kFlagResponseUpgrade : 0,
                       frame.request_id, response);
            if (mode == "upgrade-reject")
                send_frame(workerlet::protocol::kResponseEnd, 0, frame.request_id,
                           std::vector<uint8_t>());
        }
        if (mode == "upgrade-flow" && frame.type == workerlet::protocol::kChannelData) {
            send_frame(workerlet::protocol::kChannelData, frame.flags, 0, frame.payload);
        }
        if ((mode == "dial-flow" || mode == "queue-flow") &&
            frame.type == workerlet::protocol::kChannelData) {
            // echo the fragment back on the same channel
            send_frame(workerlet::protocol::kChannelData, frame.flags, 0, frame.payload);
        }
    }
    if (log_file != nullptr) {
        std::fclose(log_file);
    }
    return 0;
}
