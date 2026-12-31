// RFC 6455 codec tests (FetchRPC v4 / WS-C3).
//
// Contract: docs/reference/fetchrpc-v4.md (D1 — the host owns framing) and
// docs/reference/websocket-semantics.md §5. Covers Sec-WebSocket-Accept
// derivation, client nonce validation, role-aware frame encoding, and
// round-trip decoding through StreamDecoder.
#include "host/ws_codec.h"
#include "host/ws_stream.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int failures = 0;

void require(bool condition, const std::string& message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message.c_str());
        ++failures;
    }
}

std::vector<uint8_t> bytes(const std::string& hex) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

bool hex_eq(const std::vector<uint8_t>& a, const std::string& hex) { return a == bytes(hex); }

workerlet::host::ws::Frame text_frame(const std::string& s) {
    workerlet::host::ws::Frame f;
    f.fin = true;
    f.opcode = workerlet::host::ws::kText;
    f.payload.assign(s.begin(), s.end());
    return f;
}

bool decode_all(const std::vector<uint8_t>& wire, workerlet::host::ws::Role role,
                uint64_t max_message, std::vector<uint8_t>* data_out,
                std::vector<workerlet::host::ws::StreamDecoder::Item>* controls_out,
                uint16_t* err_code_out = nullptr) {
    using workerlet::host::ws::StreamDecoder;
    StreamDecoder decoder(max_message, role);
    data_out->clear();
    controls_out->clear();
    size_t offset = 0;
    for (;;) {
        size_t consumed = 0;
        StreamDecoder::Item item;
        const auto st = decoder.consume(offset < wire.size() ? wire.data() + offset : nullptr,
                                        wire.size() - offset, &consumed, 65536, &item);
        offset += consumed;
        if (st == StreamDecoder::Error) {
            if (err_code_out != nullptr) {
                *err_code_out = decoder.error_code();
            }
            return false;
        }
        if (st == StreamDecoder::ItemReady) {
            if (item.opcode >= 8) {
                controls_out->push_back(std::move(item));
            } else {
                data_out->insert(data_out->end(), item.payload.begin(), item.payload.end());
            }
            continue;
        }
        if (offset == wire.size()) {
            return true;
        }
    }
}

} // namespace

int main() {
    using namespace workerlet::host::ws;

    // ---- accept key: the RFC 6455 §1.3 worked example ----
    require(compute_accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",
            "RFC 6455 accept-key example");
    require(compute_accept_key("x3JJHMbTw1kut5mHtJEnuA==") == "piLLsJNUU2uhcIeDL6bycTh7UEM=",
            "second accept-key vector (python-verified)");

    // ---- client key validation ----
    require(validate_client_key("dGhlIHNhbXBsZSBub25jZQ=="), "16-byte base64 nonce validates");
    require(!validate_client_key("short"), "short key rejected");
    require(!validate_client_key("!!!!!!!!!!!!!!!!!!!!!!=="), "non-base64 key rejected");

    // ---- server encode: RFC 6455 §5.7 unmasked Hello ----
    {
        std::vector<uint8_t> out;
        require(encode(text_frame("Hello"), kServer, 0, &out), "server text encodes");
        require(hex_eq(out, "810548656c6c6f"), "server frame matches RFC example");
        std::vector<uint8_t> payload;
        std::vector<StreamDecoder::Item> controls;
        require(decode_all(out, kClient, 1024, &payload, &controls),
                "server frame decodes at client");
        require(std::string(payload.begin(), payload.end()) == "Hello" && controls.empty(),
                "server frame payload matches");
    }

    // ---- client encode: masked, deterministic mask, round trip ----
    {
        std::vector<uint8_t> out;
        require(encode(text_frame("Hello"), kClient, 0x01020304u, &out), "client text encodes");
        require((out[1] & 0x80) != 0, "client frame is masked");
        require(out[2] == 0x01 && out[3] == 0x02 && out[4] == 0x03 && out[5] == 0x04,
                "deterministic mask key serialized big-endian");
        std::vector<uint8_t> payload;
        std::vector<StreamDecoder::Item> controls;
        require(decode_all(out, kServer, 1024, &payload, &controls), "masked frame decodes");
        require(std::string(payload.begin(), payload.end()) == "Hello",
                "masked round trip unmasks payload");
    }

    // ---- length forms (7-bit, 16-bit, 64-bit) ----
    {
        for (size_t len :
             {size_t{125}, size_t{126}, size_t{65535}, size_t{65536}, size_t{1000000}}) {
            Frame f;
            f.fin = true;
            f.opcode = kBinary;
            f.payload.assign(len, 0x5a);
            std::vector<uint8_t> out;
            require(encode(f, kServer, 0, &out), "length form encodes");
            std::vector<uint8_t> payload;
            std::vector<StreamDecoder::Item> controls;
            require(decode_all(out, kClient, len, &payload, &controls), "length form decodes");
            require(payload.size() == len, "payload length round trips: " + std::to_string(len));
        }
    }

    // ---- control frames ----
    {
        Frame ping;
        ping.fin = true;
        ping.opcode = kPing;
        ping.payload.assign(4, 0x11);
        Frame close;
        close.fin = true;
        close.opcode = kClose;
        const uint16_t code = 3000;
        close.payload.push_back(static_cast<uint8_t>(code >> 8));
        close.payload.push_back(static_cast<uint8_t>(code));
        const char* reason = "planned";
        close.payload.insert(close.payload.end(), reason, reason + 7);
        for (const Frame& f : {ping, close}) {
            std::vector<uint8_t> out;
            require(encode(f, kServer, 0, &out), "control encodes");
            std::vector<uint8_t> payload;
            std::vector<StreamDecoder::Item> controls;
            require(decode_all(out, kClient, 1024, &payload, &controls), "control decodes");
            require(controls.size() == 1 && controls[0].opcode == f.opcode,
                    "control opcode round trips");
        }
    }

    // ---- fragmentation (FIN=0 + continuation) ----
    {
        Frame first;
        first.fin = false;
        first.opcode = kText;
        first.payload.assign(3, 'a');
        Frame cont;
        cont.fin = true;
        cont.opcode = kContinuation;
        cont.payload.assign(2, 'b');
        std::vector<uint8_t> part1;
        std::vector<uint8_t> part2;
        require(encode(first, kServer, 0, &part1), "fragment encodes");
        require(encode(cont, kServer, 0, &part2), "continuation encodes");
        std::vector<uint8_t> wire = part1;
        wire.insert(wire.end(), part2.begin(), part2.end());
        std::vector<uint8_t> payload;
        std::vector<StreamDecoder::Item> controls;
        require(decode_all(wire, kClient, 1024, &payload, &controls), "fragmented decodes");
        require(std::string(payload.begin(), payload.end()) == "aaabb",
                "fragmented payload reassembles");
    }

    // ---- encoder and wire violations ----
    {
        Frame big_ping;
        big_ping.fin = true;
        big_ping.opcode = kPing;
        big_ping.payload.assign(126, 0);
        std::vector<uint8_t> out;
        require(!encode(big_ping, kServer, 0, &out), "oversized control frame does not encode");

        Frame frag_ping;
        frag_ping.fin = false;
        frag_ping.opcode = kPing;
        std::vector<uint8_t> out2;
        require(!encode(frag_ping, kServer, 0, &out2), "fragmented control frame does not encode");

        Frame reserved_op;
        reserved_op.fin = true;
        reserved_op.opcode = 3;
        std::vector<uint8_t> out3;
        require(!encode(reserved_op, kServer, 0, &out3), "reserved opcode does not encode");

        std::vector<uint8_t> payload;
        std::vector<StreamDecoder::Item> controls;
        uint16_t err_code = 0;
        require(
            !decode_all(bytes("810548656c6c6f"), kServer, 1024, &payload, &controls, &err_code) &&
                err_code == 1002,
            "unmasked client frame rejected by server");

        std::vector<uint8_t> masked;
        require(encode(text_frame("x"), kClient, 1, &masked), "masked frame encodes");
        require(!decode_all(masked, kClient, 1024, &payload, &controls, &err_code) &&
                    err_code == 1002,
                "masked server frame rejected by client");
    }

    // ---- all-zero mask with MASK bit set is legal ----
    {
        std::vector<uint8_t> out;
        require(encode(text_frame("z"), kClient, 0, &out),
                "client frame with all-zero mask encodes");
        require((out[1] & 0x80) != 0, "MASK bit is set");
        require(out[2] == 0 && out[3] == 0 && out[4] == 0 && out[5] == 0,
                "zero mask key serialized");
        std::vector<uint8_t> payload;
        std::vector<StreamDecoder::Item> controls;
        require(decode_all(out, kServer, 1024, &payload, &controls), "zero-mask frame decodes");
        require(std::string(payload.begin(), payload.end()) == "z",
                "zero-mask payload round trips");

        Frame server_frame = text_frame("s");
        std::vector<uint8_t> server_out;
        require(encode(server_frame, kServer, 0, &server_out), "server unmasked encodes");
        require((server_out[1] & 0x80) == 0, "server MASK bit clear");
    }

    if (failures > 0) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ws codec: PASS\n");
    return 0;
}
