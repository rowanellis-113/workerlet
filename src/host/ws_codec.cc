#include "ws_codec.h"

#include <openssl/evp.h>

namespace workerlet {
namespace host {
namespace ws {
namespace {

bool is_control(uint8_t opcode) { return opcode >= 0x8; }

bool valid_opcode(uint8_t opcode) {
    return opcode == kContinuation || opcode == kText || opcode == kBinary || opcode == kClose ||
           opcode == kPing || opcode == kPong;
}

void append_u16_be(std::vector<uint8_t>* out, uint16_t value) {
    out->push_back(static_cast<uint8_t>(value >> 8));
    out->push_back(static_cast<uint8_t>(value));
}

void append_u64_be(std::vector<uint8_t>* out, uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        out->push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
}

} // namespace

std::string compute_accept_key(const std::string& client_key) {
    static constexpr char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const std::string input = client_key + kGuid;
    unsigned char digest[20] = {};
    unsigned int digest_len = 0;
    if (EVP_Digest(input.data(), input.size(), digest, &digest_len, EVP_sha1(), nullptr) != 1 ||
        digest_len != sizeof(digest)) {
        return {};
    }
    unsigned char encoded[29] = {};
    const int encoded_len = EVP_EncodeBlock(encoded, digest, static_cast<int>(sizeof(digest)));
    if (encoded_len != 28) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(encoded), static_cast<size_t>(encoded_len));
}

bool validate_client_key(const std::string& key) {
    if (key.size() != 24 || key[22] != '=' || key[23] != '=') {
        return false;
    }
    for (size_t i = 0; i < 22; ++i) {
        const char c = key[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '+' || c == '/';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool encode(const Frame& frame, Role role, uint32_t mask, std::vector<uint8_t>* output) {
    if (!output || !valid_opcode(frame.opcode)) {
        return false;
    }
    if (is_control(frame.opcode)) {
        if (!frame.fin) {
            return false; // fragmented control frame
        }
        if (frame.payload.size() > 125) {
            return false; // control payload limit
        }
    }
    if (role == kServer && mask != 0) {
        return false; // server frames must not be masked
    }
    // kClient is always masked; an all-zero mask key is legal. kServer
    // encodes unmasked. (mask is ignored for kServer.)
    output->clear();
    output->reserve(2 + 8 + frame.payload.size());
    uint8_t head0 = static_cast<uint8_t>(frame.fin ? 0x80 : 0x00) | (frame.opcode & 0x0F);
    output->push_back(head0);
    const bool masked = role == kClient;
    uint8_t head1 = masked ? 0x80 : 0x00;
    if (frame.payload.size() <= 125) {
        head1 |= static_cast<uint8_t>(frame.payload.size());
        output->push_back(head1);
    } else if (frame.payload.size() <= 0xFFFF) {
        head1 |= 126;
        output->push_back(head1);
        append_u16_be(output, static_cast<uint16_t>(frame.payload.size()));
    } else {
        head1 |= 127;
        output->push_back(head1);
        append_u64_be(output, frame.payload.size());
    }
    if (masked) {
        output->push_back(static_cast<uint8_t>(mask >> 24));
        output->push_back(static_cast<uint8_t>(mask >> 16));
        output->push_back(static_cast<uint8_t>(mask >> 8));
        output->push_back(static_cast<uint8_t>(mask));
        size_t i = 0;
        for (const uint8_t byte : frame.payload) {
            const size_t k = i % 4;
            const uint8_t mask_byte = static_cast<uint8_t>(mask >> (24 - k * 8));
            output->push_back(byte ^ mask_byte);
            ++i;
        }
    } else {
        output->insert(output->end(), frame.payload.begin(), frame.payload.end());
    }
    return true;
}

} // namespace ws
} // namespace host
} // namespace workerlet
