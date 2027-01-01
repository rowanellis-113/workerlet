#include "host/async_resolver.h"
#include "host/outbound_channel_dispatcher.h"
#include "host/websocket_dialer.h"
#include "host/channel_ledger.h"
#include "helpers/host_ws_peer.h"
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#ifdef _WIN32
#include <mstcpip.h>
#ifdef X509_NAME
#undef X509_NAME
#endif
#ifdef X509_EXTENSIONS
#undef X509_EXTENSIONS
#endif
#ifdef X509_CERT_PAIR
#undef X509_CERT_PAIR
#endif
#ifdef PKCS7_SIGNER_INFO
#undef PKCS7_SIGNER_INFO
#endif
#ifdef OCSP_REQUEST
#undef OCSP_REQUEST
#endif
#ifdef OCSP_RESPONSE
#undef OCSP_RESPONSE
#endif
#endif

using namespace workerlet_test;
using namespace workerlet::host;
namespace protocol = workerlet::protocol;
#ifdef WORKERLET_TEST_WRAP_CONNECT
namespace {
std::atomic<bool> capture_connects{false};
std::atomic<uint16_t> dns_port{0};
std::atomic<unsigned> non_dns_connects{0};
}
extern "C" int __real_connect(int, const sockaddr*, socklen_t);
extern "C" int __wrap_connect(int fd, const sockaddr* address, socklen_t size) {
    if (capture_connects && address &&
        (address->sa_family == AF_INET || address->sa_family == AF_INET6)) {
        const uint16_t port =
            address->sa_family == AF_INET
                ? ntohs(reinterpret_cast<const sockaddr_in*>(address)->sin_port)
                : ntohs(reinterpret_cast<const sockaddr_in6*>(address)->sin6_port);
        if (port != dns_port)
            ++non_dns_connects;
    }
    return __real_connect(fd, address, size);
}
#endif
namespace {
struct DnsPeer {
    asio::io_context io;
    asio::ip::udp::socket socket{io, {asio::ip::address_v4::loopback(), 0}};
    struct Packet {
        std::vector<uint8_t> bytes;
        asio::ip::udp::endpoint from;
    };
    DnsPeer() {
#ifdef _WIN32
        // Late replies deliberately target canceled resolver sockets. A UDP
        // server must not turn their ICMP Port Unreachable into a failed
        // receive of its next, unrelated DNS query. Actual packets and every
        // other socket error are still checked below.
        // https://learn.microsoft.com/en-us/windows/win32/winsock/winsock-ioctls#sio_udp_connreset-opcode-setting-i-t3
        BOOL report_unreachable = FALSE;
        DWORD returned = 0;
        require(WSAIoctl(socket.native_handle(), SIO_UDP_CONNRESET, &report_unreachable,
                         static_cast<DWORD>(sizeof(report_unreachable)), nullptr, 0, &returned,
                         nullptr, nullptr) == 0,
                "configure late-reply DNS peer: " + std::to_string(WSAGetLastError()));
#endif
        socket.non_blocking(true);
    }
    std::string server() { return "127.0.0.1:" + std::to_string(socket.local_endpoint().port()); }
    std::vector<Packet> receive() {
        std::vector<Packet> result;
        for (;;) {
            std::vector<uint8_t> bytes(4096);
            asio::ip::udp::endpoint from;
            boost::system::error_code error;
            const auto size = socket.receive_from(asio::buffer(bytes), from, 0, error);
            if (error == asio::error::would_block || error == asio::error::try_again)
                break;
            require(!error && size >= 12,
                    "received actual DNS query: " + std::to_string(error.value()) + "/" +
                        error.message() + ", bytes=" + std::to_string(size));
            bytes.resize(size);
            result.push_back({std::move(bytes), from});
        }
        return result;
    }
    static std::string question(const Packet& packet) {
        const auto& bytes = packet.bytes;
        std::string name;
        size_t offset = 12;
        while (offset < bytes.size() && bytes[offset]) {
            const size_t size = bytes[offset++];
            require(size <= 63 && size <= bytes.size() - offset, "valid DNS question label");
            if (!name.empty())
                name += '.';
            name.append(reinterpret_cast<const char*>(bytes.data() + offset), size);
            offset += size;
        }
        require(offset + 5 <= bytes.size(), "complete DNS question");
        return name;
    }
    void answer(const Packet& packet, bool nxdomain = false) {
        auto bytes = packet.bytes;
        size_t end = 12;
        while (end < bytes.size() && bytes[end])
            end += bytes[end] + 1;
        require(end + 5 <= bytes.size(), "well formed DNS question");
        const uint16_t type = uint16_t(bytes[end + 1]) * 256 + bytes[end + 2];
        end += 5;
        bytes.resize(end);
        bytes[2] = 0x81;
        bytes[3] = nxdomain ? 0x83 : 0x80;
        bytes[6] = 0;
        bytes[7] = nxdomain ? 0 : 1;
        bytes[8] = bytes[9] = bytes[10] = bytes[11] = 0;
        if (!nxdomain) {
            bytes.insert(bytes.end(), {0xc0, 0x0c, 0, uint8_t(type), 0, 1, 0, 0, 0, 1, 0,
                                       uint8_t(type == 28 ? 16 : 4)});
            if (type == 28) {
                bytes.insert(bytes.end(), 15, 0);
                bytes.push_back(1);
            } else
                bytes.insert(bytes.end(), {127, 0, 0, 1});
        }
        boost::system::error_code error;
        socket.send_to(asio::buffer(bytes), packet.from, 0, error);
        require(!error, "DNS reply sent");
    }
};
#ifdef __linux__
size_t entries(const char* path) {
    return std::distance(std::filesystem::directory_iterator(path),
                         std::filesystem::directory_iterator{});
}
#endif
void resolver_lifecycle() {
    DnsPeer dns;
    asio::io_context io;
    AsyncResolver resolver(io);
#ifdef WORKERLET_TEST_WRAP_CONNECT
    dns_port = dns.socket.local_endpoint().port();
    capture_connects = true;
    non_dns_connects = 0;
#endif
    int callbacks = 0;
    bool success = false;
    auto pump = [&] {
        io.restart();
        io.poll();
    };
    auto completed = [&](boost::system::error_code error, std::vector<tcp::endpoint> endpoints) {
        ++callbacks;
        success = !error && endpoints.size() == 2;
        for (const auto& ep : endpoints)
            require(ep.port() == 32123, "numeric service port preserved");
    };
    // Controlled DNS questions are absolute. Native search domains must
    // not change the name whose wire packets this peer asserts.
    resolver.resolve("dns.workerlet.test.", 32123, completed, dns.server());
    require(wait_until([&] {
                pump();
                for (const auto& packet : dns.receive())
                    dns.answer(packet);
                return callbacks == 1;
            }),
            "A/AAAA resolution completes");
    require(success, "both actual DNS families returned");
#ifdef WORKERLET_TEST_WRAP_CONNECT
    require(non_dns_connects == 0,
            "resolver does not probe/connect returned addresses before egress authorization");
#endif
    resolver.cancel();
    pump();
#ifdef __linux__
    const auto initial_fds = entries("/proc/self/fd"), initial_threads = entries("/proc/self/task");
#endif
    callbacks = 0;
    for (int iteration = 0; iteration < 64; ++iteration) {
        const std::string host = "stalled-" + std::to_string(iteration) + ".workerlet.test";
        resolver.resolve(host + ".", 32123, completed, dns.server());
        std::vector<DnsPeer::Packet> packets;
        require(wait_until([&] {
                    pump();
                    for (auto& packet : dns.receive()) {
                        if (DnsPeer::question(packet) == host)
                            packets.push_back(std::move(packet));
                        else
                            dns.answer(
                                packet); // an older canceled lookup cannot satisfy this barrier
                    }
                    return !packets.empty();
                }),
                "this lookup's actual DNS query is on wire before cancel");
        resolver.cancel();
        for (const auto& packet : packets)
            dns.answer(packet); // late result must be discarded
        pump();
        require(callbacks == 0, "no callback after cancel or late DNS reply");
    }
    resolver.resolve("127.0.0.1", 32123, completed); // completed inline, notification still queued
    resolver.cancel();
    pump();
    require(callbacks == 0, "cancel suppresses already queued completion");
    resolver.resolve("missing.workerlet.test.", 32123, completed, dns.server());
    require(wait_until([&] {
                pump();
                for (const auto& packet : dns.receive())
                    dns.answer(packet, true);
                return callbacks == 1;
            }),
            "NXDOMAIN completes exactly once");
    require(!success, "NXDOMAIN reported as failure");
    resolver.cancel();
    pump();
    const auto before = Clock::now();
    io.restart();
    io.run();
    require(Clock::now() - before < std::chrono::seconds(1),
            "resolver event loop drains without background lookup");
#ifdef __linux__
    require(entries("/proc/self/fd") == initial_fds,
            "all DNS descriptors returned after 64 cancellations");
    require(entries("/proc/self/task") == initial_threads, "DNS created no resolver thread");
#endif
#ifdef WORKERLET_TEST_WRAP_CONNECT
    capture_connects = false;
#endif
    std::puts(
        "resolver: real A/AAAA, NXDOMAIN, 64 cancel/late replies, queued completion cancellation PASS");
}
struct Recorder {
    std::mutex mutex;
    std::vector<Command> commands;
    std::map<uint64_t, DialPhase> phases;
    std::atomic<size_t> released{0};
    bool send(Command command) {
        std::lock_guard<std::mutex> lock(mutex);
        commands.push_back(std::move(command));
        return true;
    }
    void phase(uint64_t id, DialPhase value) {
        std::lock_guard<std::mutex> lock(mutex);
        phases[id] = value;
    }
    bool at(uint64_t id, DialPhase value) {
        std::lock_guard<std::mutex> lock(mutex);
        return phases.count(id) && phases[id] == value;
    }
    std::vector<Command> take() {
        std::lock_guard<std::mutex> lock(mutex);
        auto result = std::move(commands);
        commands.clear();
        return result;
    }
};
workerlet::EgressPolicy authority() {
    workerlet_egress_rule rules[2];
    for (auto& rule : rules)
        workerlet_egress_rule_init(&rule);
    rules[0].action = rules[1].action = WORKERLET_EGRESS_ALLOW;
    rules[0].target = "127.0.0.0/8";
    rules[1].target = "stalled.workerlet.test";
    workerlet_egress_policy policy;
    workerlet_egress_policy_init(&policy);
    policy.rules = rules;
    policy.rule_count = 2;
    workerlet::EgressPolicy result;
    std::string error;
    require(result.configure(&policy, &error), error);
    return result;
}
enum class Action { Cancel, Timeout, Stop };
void reserved_invalid_lifecycle() {
    DnsPeer dns;
    asio::io_context io;
    AsyncResolver resolver(io);
    unsigned callbacks = 0;
    auto pump = [&] {
        io.restart();
        io.poll();
    };
    for (const auto* host : {"invalid", "invalid.", "INVALID", "a.invalid", "a.b.InVaLiD.",
                             "does-not-exist.invalid"}) {
        const auto before = callbacks;
        resolver.resolve(
            host, 32123,
            [&](auto error, auto endpoints) {
                ++callbacks;
                require(error == asio::error::host_not_found && endpoints.empty(),
                        "reserved invalid name returns a negative result");
            },
            dns.server());
        require(callbacks == before, "reserved negative completion is posted, never inline");
        pump();
        require(callbacks == before + 1,
                "one loop dispatch delivers the immediate negative result");
        require(dns.receive().empty(), "reserved invalid name must send no actual DNS query");
        resolver.cancel();
        pump();
    }
    resolver.resolve("cancelled.invalid", 32123, [&](auto, auto) { ++callbacks; }, dns.server());
    resolver.cancel();
    pump();
    require(callbacks == 6, "cancel suppresses an already queued reserved-name result");
    {
        AsyncResolver retired(io);
        retired.resolve("retired.invalid", 32123, [&](auto, auto) { ++callbacks; }, dns.server());
    }
    pump();
    require(callbacks == 6 && dns.receive().empty(),
            "destruction suppresses queued notification without DNS");
    for (const auto* host : {"notinvalid.workerlet.test", "invalid.workerlet.test",
                             "almost-invalid.workerlet.test", "missing.workerlet.test"}) {
        const bool negative = std::string(host) == "missing.workerlet.test";
        bool done = false;
        unsigned packets = 0;
        resolver.resolve(
            std::string(host) + ".", 32123,
            [&](auto error, auto endpoints) {
                require(negative ? error == asio::error::host_not_found && endpoints.empty()
                                 : !error && endpoints.size() == 2,
                        "ordinary names keep actual positive and NXDOMAIN resolution");
                done = true;
            },
            dns.server());
        require(!done, "ordinary hostname is not replaced by the reserved-name fast path");
        require(wait_until([&] {
                    pump();
                    for (const auto& packet : dns.receive()) {
                        require(DnsPeer::question(packet) == host,
                                "exact ordinary hostname reaches the local DNS peer");
                        ++packets;
                        dns.answer(packet, negative);
                    }
                    return done;
                }),
                "controlled A/AAAA or NXDOMAIN completion");
        require(packets == 2, "both actual address-family DNS queries are observed");
        resolver.cancel();
        pump();
    }
    // Keep an actual NXDOMAIN response through the complete dialer path.
    // The reserved-zone behavior must not replace this network control.
    Recorder recorder;
    protocol::ChannelLimits limits;
    limits.dial_timeout_ms = 1000;
    WebSocketDialerOptions options;
    options.dns_servers = dns.server();
    const auto budget = default_channel_budget();
    const auto channels = budget->channels(), dials = budget->dials(),
               bytes = budget->queued_bytes();
    WebSocketDialer dialer(
        authority(), limits, [&](Command command) { return recorder.send(std::move(command)); },
        [](size_t) {}, std::move(options));
    WorkerEvent event;
    event.type = WorkerEvent::Type::kChannelDial;
    event.dial_id = 29;
    event.channel_max_message = 1024 * 1024;
    event.text = "ws://stalled.workerlet.test.:32123/";
    dialer.post(std::move(event));
    unsigned packets = 0;
    std::vector<Command> commands;
    require(wait_until([&] {
                for (const auto& packet : dns.receive()) {
                    require(DnsPeer::question(packet) == "stalled.workerlet.test",
                            "dialer asks the controlled DNS peer");
                    ++packets;
                    dns.answer(packet, true);
                }
                commands = recorder.take();
                return !commands.empty();
            }),
            "real NXDOMAIN reaches the dial result");
    require(packets == 2 && commands.size() == 1 && commands[0].type == CommandType::kDialReject &&
                commands[0].dial_id == 29 && commands[0].channel_flags == 2 &&
                commands[0].close_reason_view() == "WebSocket DNS failed",
            "actual NXDOMAIN reports the exact DNS rejection, never a dial timeout");
    dialer.stop_and_join();
    require(recorder.take().empty() && budget->channels() == channels && budget->dials() == dials &&
                budget->queued_bytes() == bytes,
            "DNS rejection returns its complete resource reservations");
    std::puts(
        "reserved invalid: posted negatives without DNS, boundaries, cancellation, real A/AAAA and NXDOMAIN PASS");
}
void dial_stage(DialPhase stage, Action action) {
    Peer peer;
    DnsPeer dns;
    std::vector<std::unique_ptr<tcp::socket>> fillers;
    if (stage == DialPhase::kTcp) {
#ifdef __linux__
        // Linux listen(1) has two completed connection slots. Fill both;
        // the dial's next SYN cannot complete until one is accepted.
        peer.acceptor.listen(1);
        for (int i = 0; i < 2; ++i) {
            auto filler = std::make_unique<tcp::socket>(peer.io);
            bool done = false;
            filler->async_connect({asio::ip::address_v4::loopback(), peer.port()},
                                  [&](boost::system::error_code error) {
                                      require(!error, "fill TCP backlog");
                                      done = true;
                                  });
            require(wait_until([&] {
                        peer.io.restart();
                        peer.io.poll();
                        return done;
                    }),
                    "TCP backlog filler connected");
            fillers.push_back(std::move(filler));
        }
#else
        std::puts("TCP stall fixture is Linux-only");
        return;
#endif
    }
    Recorder recorder;
    protocol::ChannelLimits limits;
    limits.dial_timeout_ms = 1000;
    limits.close_timeout_ms = 200;
    WebSocketDialerOptions options;
    options.dns_servers = dns.server();
    options.on_phase = [&](uint64_t id, DialPhase value) { recorder.phase(id, value); };
    const auto budget = default_channel_budget();
    const auto initial_channels = budget->channels(), initial_dials = budget->dials(),
               initial_bytes = budget->queued_bytes();
    WebSocketDialer dialer(
        authority(), limits, [&](Command command) { return recorder.send(std::move(command)); },
        [&](size_t size) { recorder.released += size; }, std::move(options));
    WorkerEvent event;
    event.type = WorkerEvent::Type::kChannelDial;
    event.dial_id = 1;
    event.channel_charge = 73;
    event.channel_max_message = 1024 * 1024;
    event.text = std::string(stage == DialPhase::kTls ? "wss://" : "ws://") +
                 (stage == DialPhase::kDns ? "stalled.workerlet.test" : "127.0.0.1") + ":" +
                 std::to_string(peer.port()) + "/";
    dialer.post(std::move(event));
    require(wait_until([&] {
                return recorder.at(1, stage == DialPhase::kProvisional ? DialPhase::kHandshake
                                                                       : stage);
            }),
            "dial reached requested stage");
    if (stage == DialPhase::kDns)
        require(wait_until([&] { return !dns.receive().empty(); }),
                "DNS query observed before lifecycle action");
    if (stage == DialPhase::kTls || stage == DialPhase::kHandshake ||
        stage == DialPhase::kProvisional)
        require(wait_until([&] { return peer.accept(); }), "actual TCP connection accepted");
    if (stage == DialPhase::kHandshake)
        require(wait_until([&] { return peer.read_head(); }), "actual HTTP handshake received");
    if (stage == DialPhase::kProvisional) {
        peer.upgrade();
        // on_phase runs before the dialer's send callback. The phase marker
        // is not a publication barrier: wait for the actual command in the
        // same original wait window, preserving cardinality/type checks.
        std::vector<Command> commands;
        require(wait_until([&] {
                    if (commands.empty())
                        commands = recorder.take();
                    return recorder.at(1, stage) && !commands.empty();
                }),
                "provisional ACCEPT reached");
        require(commands.size() == 1 && commands[0].type == CommandType::kDialAccept,
                "exactly one ACCEPT");
        WorkerEvent ready;
        ready.type = WorkerEvent::Type::kChannelReady;
        ready.dial_id = 1;
        ready.channel_id = 71;
        dialer.post(std::move(ready));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        require(peer.socket->available() == 0 && recorder.at(1, DialPhase::kProvisional),
                "no network WS IO before result ACK");
    }
    if (action == Action::Cancel) {
        WorkerEvent cancel;
        cancel.type = WorkerEvent::Type::kChannelCancel;
        cancel.dial_id = 1;
        if (stage == DialPhase::kProvisional)
            cancel.channel_id = 71;
        dialer.post(std::move(cancel));
        std::vector<Command> commands;
        require(wait_until([&] {
                    commands = recorder.take();
                    return !commands.empty();
                }),
                "cancel promptly acknowledged");
        require(commands.size() == 1 && commands[0].type == CommandType::kChannelConfirm &&
                    commands[0].channel_flags == 1 &&
                    commands[0].channel_id == (stage == DialPhase::kProvisional ? 71U : 0U) &&
                    commands[0].dial_id == (stage == DialPhase::kProvisional ? 0U : 1U),
                "correlated cancellation ACK, no result");
        require(budget->channels() == initial_channels && budget->dials() == initial_dials &&
                    budget->queued_bytes() == initial_bytes,
                "cancellation returns reservations before owner shutdown");
        // Keep the owner alive past the original deadline. A canceled
        // socket/query/timer must not later produce ACCEPT or REJECT.
        std::this_thread::sleep_for(std::chrono::milliseconds(1050));
        require(recorder.take().empty(), "no late result after cancel at original deadline");
    } else if (action == Action::Timeout) {
        std::vector<Command> commands;
        require(wait_until([&] {
                    commands = recorder.take();
                    return !commands.empty();
                }),
                "stage times out");
        require(commands.size() == 1 && commands[0].type == CommandType::kDialReject &&
                    commands[0].channel_flags == 7 && commands[0].dial_id == 1,
                "negotiated deadline rejects stalled stage exactly once");
        WorkerEvent ack;
        ack.type = WorkerEvent::Type::kChannelAck;
        ack.dial_id = 1;
        ack.ack_kind = 0;
        dialer.post(std::move(ack));
    }
    const auto before = Clock::now();
    dialer.stop_and_join();
    require(Clock::now() - before < std::chrono::seconds(1),
            "DNS/TCP/TLS/handshake/provisional stop bounded");
    require(budget->channels() == initial_channels && budget->dials() == initial_dials &&
                budget->queued_bytes() == initial_bytes,
            "stage returns all service reservations");
    require(recorder.released == 73, "owned input event charge released once");
    require(recorder.take().empty(), "no result or callback after stop");
    if (peer.socket)
        require(wait_until([&] { return peer.closed(); }), "real network socket closed");
    std::printf("dial phase=%d action=%d bounded cleanup PASS\n", int(stage), int(action));
}
void open_close_deadline() {
    Peer peer;
    Recorder recorder;
    protocol::ChannelLimits limits;
    limits.close_timeout_ms = 150;
    WebSocketDialerOptions options;
    options.on_phase = [&](uint64_t id, DialPhase phase) { recorder.phase(id, phase); };
    WebSocketDialer dialer(
        authority(), limits, [&](Command command) { return recorder.send(std::move(command)); },
        [](size_t) {}, std::move(options));
    const auto budget = default_channel_budget();
    const auto channels = budget->channels(), dials = budget->dials(),
               bytes = budget->queued_bytes();
    WorkerEvent dial;
    dial.type = WorkerEvent::Type::kChannelDial;
    dial.dial_id = 1;
    dial.channel_max_message = 1024 * 1024;
    dial.text = "ws://127.0.0.1:" + std::to_string(peer.port()) + "/";
    dialer.post(std::move(dial));
    peer.upgrade();
    require(wait_until([&] { return !recorder.take().empty(); }), "open test ACCEPT");
    WorkerEvent ready;
    ready.type = WorkerEvent::Type::kChannelReady;
    ready.channel_id = 1;
    ready.dial_id = 1;
    dialer.post(std::move(ready));
    WorkerEvent ack;
    ack.type = WorkerEvent::Type::kChannelAck;
    ack.channel_id = 1;
    ack.ack_kind = 0;
    dialer.post(std::move(ack));
    require(wait_until([&] { return recorder.at(1, DialPhase::kOpen); }),
            "result ACK starts live network session");
    WorkerEvent close;
    close.type = WorkerEvent::Type::kChannelClose;
    close.channel_id = 1;
    close.close_code = 1000;
    close.close_kind = 0;
    dialer.post(std::move(close));
    bool canceled = false;
    require(wait_until([&] {
                for (const auto& command : recorder.take())
                    if (command.type == CommandType::kChannelCancel)
                        canceled = true;
                return canceled;
            }),
            "unanswered Close cancels transport at close deadline");
    require(wait_until([&] { return peer.closed(); }), "close timeout closes real socket");
    dialer.stop_and_join();
    require(budget->channels() == channels && budget->dials() == dials &&
                budget->queued_bytes() == bytes,
            "live session/timer/queue leases returned");
    std::puts("result ACK activation and unanswered Close deadline PASS");
}
void shared_pending_dial_budget() {
    Peer a, b;
    Recorder ra, rb;
    protocol::ChannelLimits limits;
    auto budget = std::make_shared<ServiceChannelBudget>(ChannelBudgetLimits{3, 1, 65536});
    WebSocketDialerOptions options;
    options.budget = budget;
    WebSocketDialer da(
        authority(), limits, [&](Command c) { return ra.send(std::move(c)); }, [](size_t) {},
        options);
    WebSocketDialer db(
        authority(), limits, [&](Command c) { return rb.send(std::move(c)); }, [](size_t) {},
        options);
    const auto dial = [&](WebSocketDialer& d, Peer& peer, uint64_t id) {
        WorkerEvent event;
        event.type = WorkerEvent::Type::kChannelDial;
        event.dial_id = id;
        event.channel_max_message = 1024 * 1024;
        event.text = "ws://127.0.0.1:" + std::to_string(peer.port()) + "/";
        d.post(std::move(event));
    };
    dial(da, a, 1);
    require(wait_until([&] { return a.read_head(); }),
            "first pending network handshake owns dial reservation");
    dial(db, b, 2);
    std::vector<Command> refused;
    require(wait_until([&] {
                refused = rb.take();
                return !refused.empty();
            }),
            "second executor refused by common pending dial ceiling");
    require(refused.size() == 1 && refused[0].type == CommandType::kDialReject &&
                refused[0].channel_flags == 8 && !b.accept(),
            "pending dial quota refuses before TCP connect");
    WorkerEvent reject_ack;
    reject_ack.type = WorkerEvent::Type::kChannelAck;
    reject_ack.dial_id = 2;
    db.post(std::move(reject_ack));
    WorkerEvent cancel;
    cancel.type = WorkerEvent::Type::kChannelCancel;
    cancel.dial_id = 1;
    da.post(std::move(cancel));
    require(wait_until([&] { return budget->dials() == 0 && budget->channels() == 0; }),
            "pending cancellation restores common service dial/channel quotas");
    dial(db, b, 3);
    require(wait_until([&] { return b.read_head(); }),
            "other executor can dial after capacity returns");
    da.stop_and_join();
    db.stop_and_join();
    require(budget->channels() == 0 && budget->dials() == 0 && budget->queued_bytes() == 0 &&
                budget->snapshot().dials.rejected == 1,
            "stop returns shared resources and records one rejected dial");
    std::puts("shared pending dial quota, refusal before connect and cancel/reuse PASS");
}
void fetch_upgrade_host_header_and_active_stop() {
    Peer peer;
    Recorder recorder;
    protocol::ChannelLimits limits;
    WebSocketDialerOptions options;
    options.on_phase = [&](uint64_t id, DialPhase phase) { recorder.phase(id, phase); };
    WebSocketDialer dialer(
        authority(), limits, [&](Command command) { return recorder.send(std::move(command)); },
        [](size_t) {}, std::move(options));
    const auto budget = default_channel_budget();
    const auto channels = budget->channels(), dials = budget->dials(),
               bytes = budget->queued_bytes();
    WorkerEvent dial;
    dial.type = WorkerEvent::Type::kChannelDial;
    dial.dial_id = 1;
    dial.channel_kind = protocol::kChannelKindFetchUpgrade;
    dial.channel_max_message = 1024 * 1024;
    dial.text = "http://127.0.0.1:" + std::to_string(peer.port()) + "/ws";
    dial.ensure_dial_extra().http_request.headers = {
        {"Host", "internal.corp"},
        {"X-Probe", "kept"},
    };
    dialer.post(std::move(dial));
    peer.upgrade();
    const std::string expected_host = "Host: 127.0.0.1:" + std::to_string(peer.port()) + "\r\n";
    require(peer.head.find(expected_host) != std::string::npos,
            "fetch WebSocket upgrade must keep authorized target authority in Host header: " +
                peer.head);
    require(peer.head.find("internal.corp") == std::string::npos,
            "fetch WebSocket upgrade must not allow caller Host override: " + peer.head);
    require(peer.head.find("X-Probe: kept\r\n") != std::string::npos,
            "fetch WebSocket upgrade must preserve non-forbidden caller headers");
    require(wait_until([&] { return !recorder.take().empty(); }), "fetch upgrade ACCEPT");
    WorkerEvent ready;
    ready.type = WorkerEvent::Type::kChannelReady;
    ready.channel_id = 1;
    ready.dial_id = 1;
    dialer.post(std::move(ready));
    WorkerEvent ack;
    ack.type = WorkerEvent::Type::kChannelAck;
    ack.channel_id = 1;
    ack.ack_kind = 0;
    dialer.post(std::move(ack));
    require(wait_until([&] { return recorder.at(1, DialPhase::kOpen); }),
            "fetch upgrade ACK starts live WebSocketSession");
    // Write a server text frame right before tearing down the dialer so the
    // session's weak_ptr<Dial> send callback is exercised during shutdown.
    const unsigned char frame[] = {0x81, 0x02, 'o', 'k'};
    boost::system::error_code write_err;
    asio::write(*peer.socket, asio::buffer(frame, sizeof(frame)), write_err);
    dialer.stop_and_join();
    require(budget->channels() == channels && budget->dials() == dials &&
                budget->queued_bytes() == bytes,
            "fetch upgrade stop returns all shared resources");
    std::puts("fetch upgrade Host-header guard and live-session stop PASS");
}

void set_tls_env_var(const char* name, const char* value) {
#ifdef _WIN32
    require(_putenv_s(name, value != nullptr ? value : "") == 0, std::string("update env ") + name);
#else
    if (value != nullptr) {
        require(::setenv(name, value, 1) == 0, std::string("setenv ") + name);
    } else {
        require(::unsetenv(name) == 0, std::string("unsetenv ") + name);
    }
#endif
}

struct ScopedTlsEnvGuard {
    std::string file_env = X509_get_default_cert_file_env();
    std::string dir_env = X509_get_default_cert_dir_env();
    std::optional<std::string> prev_file;
    std::optional<std::string> prev_dir;

    ScopedTlsEnvGuard() {
        if (const char* f = std::getenv(file_env.c_str())) {
            prev_file = std::string(f);
        }
        if (const char* d = std::getenv(dir_env.c_str())) {
            prev_dir = std::string(d);
        }
    }

    ~ScopedTlsEnvGuard() {
        set_tls_env_var(file_env.c_str(), prev_file ? prev_file->c_str() : nullptr);
        set_tls_env_var(dir_env.c_str(), prev_dir ? prev_dir->c_str() : nullptr);
    }
};

bool verify_cert_against_ctx(SSL_CTX* ctx, X509* cert) {
    X509_STORE* store = SSL_CTX_get_cert_store(ctx);
    if (store == nullptr || cert == nullptr) {
        return false;
    }
    X509_STORE_CTX* vctx = X509_STORE_CTX_new();
    require(vctx != nullptr, "allocate X509_STORE_CTX");
    const bool ok =
        X509_STORE_CTX_init(vctx, store, cert, nullptr) == 1 && X509_verify_cert(vctx) == 1;
    X509_STORE_CTX_free(vctx);
    ERR_clear_error();
    return ok;
}

X509* make_ephemeral_self_signed_ca(std::string* out_pem) {
    EVP_PKEY* pkey = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
    require(pkey != nullptr, "generate ephemeral Ed25519 CA key");
    X509* cert = X509_new();
    require(cert != nullptr, "allocate X509");
    require(X509_set_version(cert, 2) == 1, "set X509v3 version");
    require(ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1, "set X509 serial");
    require(X509_gmtime_adj(X509_getm_notBefore(cert), -60) != nullptr, "set notBefore");
    require(X509_gmtime_adj(X509_getm_notAfter(cert), 3600) != nullptr, "set notAfter");
    require(X509_set_pubkey(cert, pkey) == 1, "set X509 pubkey");

    X509_NAME* subj = X509_get_subject_name(cert);
    require(subj != nullptr && X509_NAME_add_entry_by_txt(subj, "CN", MBSTRING_ASC,
                                                          reinterpret_cast<const unsigned char*>(
                                                              "workerlet-ephemeral-test-ca"),
                                                          -1, -1, 0) == 1,
            "set X509 subject CN");
    require(X509_set_issuer_name(cert, subj) == 1, "set X509 issuer");

    X509V3_CTX ext_ctx;
    X509V3_set_ctx_nodb(&ext_ctx);
    X509V3_set_ctx(&ext_ctx, cert, cert, nullptr, nullptr, 0);
    X509_EXTENSION* bc =
        X509V3_EXT_conf_nid(nullptr, &ext_ctx, NID_basic_constraints, "critical,CA:TRUE");
    require(bc != nullptr && X509_add_ext(cert, bc, -1) == 1, "add basicConstraints CA:TRUE");
    X509_EXTENSION_free(bc);

    X509_EXTENSION* ku =
        X509V3_EXT_conf_nid(nullptr, &ext_ctx, NID_key_usage, "critical,keyCertSign,cRLSign");
    require(ku != nullptr && X509_add_ext(cert, ku, -1) == 1, "add keyUsage");
    X509_EXTENSION_free(ku);

    require(X509_sign(cert, pkey, nullptr) > 0, "sign ephemeral Ed25519 X509 CA");
    EVP_PKEY_free(pkey);

    BIO* bio = BIO_new(BIO_s_mem());
    require(bio != nullptr && PEM_write_bio_X509(bio, cert) == 1, "serialize CA to PEM");
    BUF_MEM* mem = nullptr;
    BIO_get_mem_ptr(bio, &mem);
    require(mem != nullptr && mem->length > 0, "non-empty CA PEM");
    out_pem->assign(mem->data, mem->length);
    BIO_free(bio);
    ERR_clear_error();
    return cert;
}

void tls_trust_store_contract() {
    ScopedTlsEnvGuard env_guard;
    set_tls_env_var(env_guard.file_env.c_str(), nullptr);
    set_tls_env_var(env_guard.dir_env.c_str(), nullptr);

    require(configure_tls_trust_store(nullptr).ok == false,
            "configure_tls_trust_store(nullptr) fails closed");

    // 1. Default OS/system trust store when SSL_CERT_FILE / SSL_CERT_DIR are unset.
    SSL_CTX* sys_ctx = SSL_CTX_new(TLS_client_method());
    require(sys_ctx != nullptr, "allocate system SSL_CTX");
    const TlsTrustStoreResult sys_res = configure_tls_trust_store(sys_ctx);
    require(sys_res.ok && !sys_res.used_env_override && sys_res.certs_loaded > 0,
            "configure_tls_trust_store loads OS/system roots when env vars are unset");

    X509* system_root = nullptr;
    if (STACK_OF(X509_OBJECT)* objs = X509_STORE_get1_objects(SSL_CTX_get_cert_store(sys_ctx))) {
        const int count = sk_X509_OBJECT_num(objs);
        for (int i = 0; i < count; ++i) {
            X509* candidate = X509_OBJECT_get0_X509(sk_X509_OBJECT_value(objs, i));
            if (candidate != nullptr && verify_cert_against_ctx(sys_ctx, candidate)) {
                require(X509_up_ref(candidate) == 1, "retain live system root cert");
                system_root = candidate;
                break;
            }
        }
        sk_X509_OBJECT_pop_free(objs, X509_OBJECT_free);
    }
    require(system_root != nullptr,
            "configured OS/system TLS store must verify a live system root certificate");

    std::string custom_pem;
    X509* custom_ca = make_ephemeral_self_signed_ca(&custom_pem);
    require(!verify_cert_against_ctx(sys_ctx, custom_ca),
            "untrusted ephemeral CA must not verify against OS/system trust store");
    SSL_CTX_free(sys_ctx);

    // 2. Explicit SSL_CERT_FILE override trusts ONLY custom_ca and never mixes OS roots.
    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() /
        ("workerlet-tls-trust-test-" + std::to_string(std::rand()));
    std::error_code fs_ec;
    require(std::filesystem::create_directories(temp_dir, fs_ec), "create temp TLS dir");
    const std::filesystem::path custom_ca_file = temp_dir / "custom-ca.pem";
    {
        std::ofstream out(custom_ca_file, std::ios::binary | std::ios::trunc);
        out.write(custom_pem.data(), static_cast<std::streamsize>(custom_pem.size()));
        out.flush();
        require(static_cast<bool>(out), "write custom-ca.pem");
    }

    const std::string custom_ca_str = custom_ca_file.string();
    set_tls_env_var(env_guard.file_env.c_str(), custom_ca_str.c_str());
    SSL_CTX* env_ctx = SSL_CTX_new(TLS_client_method());
    require(env_ctx != nullptr, "allocate env-override SSL_CTX");
    const TlsTrustStoreResult env_res = configure_tls_trust_store(env_ctx);
    require(env_res.ok && env_res.used_env_override && env_res.certs_loaded == 1,
            "SSL_CERT_FILE override loads exact custom CA count");
    require(verify_cert_against_ctx(env_ctx, custom_ca),
            "SSL_CERT_FILE override verifies custom CA");
    require(!verify_cert_against_ctx(env_ctx, system_root),
            "SSL_CERT_FILE override must not mix OS roots into explicit trust store");
    SSL_CTX_free(env_ctx);

    // 3. Nonexistent SSL_CERT_FILE fails closed with a clean OpenSSL error queue.
    const std::string missing_ca_str = (temp_dir / "missing-ca.pem").string();
    set_tls_env_var(env_guard.file_env.c_str(), missing_ca_str.c_str());
    ERR_clear_error();
    SSL_CTX* bad_ctx = SSL_CTX_new(TLS_client_method());
    require(bad_ctx != nullptr, "allocate fail-closed SSL_CTX");
    const TlsTrustStoreResult bad_res = configure_tls_trust_store(bad_ctx);
    require(!bad_res.ok && bad_res.used_env_override && bad_res.certs_loaded == 0,
            "nonexistent SSL_CERT_FILE must fail closed");
    require(ERR_peek_error() == 0, "failed configure_tls_trust_store clears OpenSSL error queue");
    SSL_CTX_free(bad_ctx);

    X509_free(custom_ca);
    X509_free(system_root);
    std::filesystem::remove_all(temp_dir, fs_ec);
    std::puts(
        "TLS trust store: OS roots, X509_verify_cert, SSL_CERT_FILE isolation, and fail-closed PASS");
}

void shared_dispatcher_multi_endpoint_lifecycle() {
    auto budget = std::make_shared<ServiceChannelBudget>(ChannelBudgetLimits{16, 8, 1024 * 1024});
    OutboundDispatcherOptions disp_opts;
    disp_opts.io_threads = 2;
    auto dispatcher = OutboundChannelDispatcher::create(std::move(disp_opts));
    require(!dispatcher->is_started() && dispatcher->io_thread_count() == 0 &&
                dispatcher->shared_tls_context() == nullptr,
            "shared OutboundChannelDispatcher starts lazily with zero threads and zero SSL_CTX");

    Peer peer_a, peer_b;
    Recorder rec_a, rec_b;
    protocol::ChannelLimits limits;
    limits.dial_timeout_ms = 2000;
    limits.close_timeout_ms = 200;

    OutboundEndpointOptions opts_a;
    opts_a.budget = budget;
    opts_a.on_phase = [&](uint64_t id, DialPhase phase) { rec_a.phase(id, phase); };
    auto ep_a = dispatcher->open_worker_endpoint(
        authority(), limits, [&](Command c) { return rec_a.send(std::move(c)); },
        [&](size_t n) { rec_a.released += n; }, std::move(opts_a));

    require(dispatcher->is_started() && dispatcher->io_thread_count() == 2,
            "first endpoint lazily starts bounded I/O pool");
    const auto shared_tls = dispatcher->shared_tls_context();
    require(shared_tls != nullptr && shared_tls->ready() && shared_tls->native_handle() != nullptr,
            "shared OutboundChannelDispatcher initializes one ready SharedTlsContext");

    OutboundEndpointOptions opts_b;
    opts_b.budget = budget;
    opts_b.on_phase = [&](uint64_t id, DialPhase phase) { rec_b.phase(id, phase); };
    auto ep_b = dispatcher->open_worker_endpoint(
        authority(), limits, [&](Command c) { return rec_b.send(std::move(c)); },
        [&](size_t n) { rec_b.released += n; }, std::move(opts_b));

    require(dispatcher->shared_tls_context() == shared_tls &&
                dispatcher->shared_tls_context()->native_handle() == shared_tls->native_handle() &&
                dispatcher->io_thread_count() == 2,
            "second endpoint shares the exact same SSL_CTX and bounded thread pool");

    auto open_session = [](OutboundChannelEndpoint& ep, Peer& peer, Recorder& rec, uint64_t dial_id,
                           uint32_t channel_id) {
        WorkerEvent dial;
        dial.type = WorkerEvent::Type::kChannelDial;
        dial.dial_id = dial_id;
        dial.channel_charge = 41;
        dial.channel_max_message = 65536;
        dial.text = "ws://127.0.0.1:" + std::to_string(peer.port()) + "/";
        ep.post(std::move(dial));
        peer.upgrade();
        std::vector<Command> cmds;
        require(wait_until([&] {
                    cmds = rec.take();
                    return !cmds.empty();
                }),
                "shared dispatcher endpoint receives ACCEPT");
        require(cmds.size() == 1 && cmds[0].type == CommandType::kDialAccept &&
                    cmds[0].dial_id == dial_id,
                "exact ACCEPT on shared dispatcher endpoint");
        WorkerEvent ready;
        ready.type = WorkerEvent::Type::kChannelReady;
        ready.dial_id = dial_id;
        ready.channel_id = channel_id;
        ep.post(std::move(ready));
        WorkerEvent ack;
        ack.type = WorkerEvent::Type::kChannelAck;
        ack.channel_id = channel_id;
        ack.ack_kind = 0;
        ep.post(std::move(ack));
        require(wait_until([&] { return rec.at(dial_id, DialPhase::kOpen); }),
                "shared dispatcher endpoint transitions to open WebSocketSession");
    };

    open_session(*ep_a, peer_a, rec_a, 101, 11);
    open_session(*ep_b, peer_b, rec_b, 202, 22);
    require(budget->channels() == 2 && budget->dials() == 0,
            "both concurrent endpoints hold active channel leases");

    // Tear down endpoint A while endpoint B remains live on the shared pool.
    ep_a->stop_and_join();
    ep_a.reset();
    require(wait_until([&] { return peer_a.closed(); }),
            "stopping endpoint A closes only peer A socket");
    require(rec_a.released == 41 && budget->channels() == 1,
            "stopping endpoint A releases only endpoint A resources");

    // Endpoint B must continue receiving frames on the shared dispatcher.
    const unsigned char frame[] = {0x81, 0x04, 'p', 'i', 'n', 'g'};
    boost::system::error_code write_err;
    asio::write(*peer_b.socket, asio::buffer(frame, sizeof(frame)), write_err);
    require(!write_err, "write frame to surviving endpoint B");
    bool got_b_data = false;
    require(wait_until([&] {
                for (const auto& cmd : rec_b.take()) {
                    if (cmd.type == CommandType::kChannelData && cmd.channel_id == 22 &&
                        cmd.body == std::vector<uint8_t>({'p', 'i', 'n', 'g'})) {
                        got_b_data = true;
                    }
                }
                return got_b_data;
            }),
            "surviving endpoint B continues delivering WebSocket messages after sibling stop");

    ep_b->stop_and_join();
    ep_b.reset();
    require(wait_until([&] { return peer_b.closed(); }), "stopping endpoint B closes peer B");
    dispatcher->stop_and_join();
    require(rec_b.released == 41 && budget->channels() == 0 && budget->dials() == 0 &&
                budget->queued_bytes() == 0,
            "shared dispatcher teardown returns all reservations cleanly");
    std::puts(
        "shared dispatcher: lazy start, 1 SSL_CTX, 2 IO threads, isolated endpoint teardown PASS");
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--reserved-invalid") {
        reserved_invalid_lifecycle();
        return 0;
    }
    require(argc == 1, "supported DNS lifecycle scenario");
    tls_trust_store_contract();
    resolver_lifecycle();
    shared_pending_dial_budget();
    shared_dispatcher_multi_endpoint_lifecycle();
    for (auto stage : {DialPhase::kDns, DialPhase::kTcp, DialPhase::kTls, DialPhase::kHandshake})
        for (auto action : {Action::Cancel, Action::Timeout, Action::Stop})
            dial_stage(stage, action);
    dial_stage(DialPhase::kProvisional, Action::Cancel);
    dial_stage(DialPhase::kProvisional, Action::Stop);
    open_close_deadline();
    fetch_upgrade_host_header_and_active_stop();
}
