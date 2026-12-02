#pragma once

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "mcbin/protocol.h"

namespace mctest {

struct Response {
    mcbin::Opcode opcode;
    mcbin::Status status;
    uint8_t extras_length;
    uint16_t key_length;
    uint32_t opaque;
    uint64_t cas;
    std::string extras;
    std::string key;
    std::string value;
};

inline int& failure_count() {
    static int failures = 0;
    return failures;
}

inline int& check_count() {
    static int checks = 0;
    return checks;
}

#define CHECK(cond)                                                                   \
    do {                                                                              \
        ++mctest::check_count();                                                      \
        if (!(cond)) {                                                                \
            ++mctest::failure_count();                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                             \
    } while (0)

#define CHECK_EQ(a, b)                                                                \
    do {                                                                              \
        ++mctest::check_count();                                                      \
        if (!((a) == (b))) {                                                          \
            ++mctest::failure_count();                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a,   \
                         #b);                                                         \
        }                                                                             \
    } while (0)

inline std::vector<uint8_t> make_store(mcbin::Opcode op, std::string_view key,
                                       std::string_view value, uint32_t flags,
                                       uint32_t ttl, uint64_t cas, uint32_t opaque) {
    uint8_t extras[8];
    mcbin::write_be32(extras, flags);
    mcbin::write_be32(extras + 4, ttl);
    std::vector<uint8_t> out;
    mcbin::encode_request(
        out, op, key,
        std::string_view(reinterpret_cast<const char*>(extras), sizeof(extras)),
        value, cas, opaque);
    return out;
}

inline std::vector<uint8_t> make_simple(mcbin::Opcode op, std::string_view key,
                                        uint64_t cas = 0, uint32_t opaque = 0) {
    std::vector<uint8_t> out;
    mcbin::encode_request(out, op, key, {}, {}, cas, opaque);
    return out;
}

inline std::vector<uint8_t> make_arith(mcbin::Opcode op, std::string_view key,
                                       uint64_t delta, uint64_t initial,
                                       uint32_t initial_ttl, uint64_t cas,
                                       uint32_t opaque) {
    uint8_t extras[20];
    mcbin::write_be64(extras, delta);
    mcbin::write_be64(extras + 8, initial);
    mcbin::write_be32(extras + 16, initial_ttl);
    std::vector<uint8_t> out;
    mcbin::encode_request(
        out, op, key,
        std::string_view(reinterpret_cast<const char*>(extras), sizeof(extras)),
        {}, cas, opaque);
    return out;
}

inline std::vector<uint8_t> make_gat(mcbin::Opcode op, std::string_view key,
                                     uint32_t ttl, uint32_t opaque) {
    uint8_t extras[4];
    mcbin::write_be32(extras, ttl);
    std::vector<uint8_t> out;
    mcbin::encode_request(
        out, op, key,
        std::string_view(reinterpret_cast<const char*>(extras), sizeof(extras)), {}, 0,
        opaque);
    return out;
}

inline std::vector<uint8_t> make_noop(uint32_t opaque) {
    std::vector<uint8_t> out;
    mcbin::encode_request(out, mcbin::Opcode::Noop, {}, {}, {}, 0, opaque);
    return out;
}

// Parse exactly one response frame; returns false when not enough bytes.
// `consumed` receives the frame length on success.
inline bool parse_response(const std::vector<uint8_t>& bytes, std::size_t offset,
                           Response& out, std::size_t& consumed) {
    if (bytes.size() - offset < mcbin::kHeaderSize) return false;
    const uint8_t* h = bytes.data() + offset;
    if (h[0] != static_cast<uint8_t>(mcbin::Magic::Response)) return false;
    out.opcode = static_cast<mcbin::Opcode>(h[1]);
    out.key_length = mcbin::read_be16(h + 2);
    out.extras_length = h[4];
    out.status = static_cast<mcbin::Status>(mcbin::read_be16(h + 6));
    const uint32_t body = mcbin::read_be32(h + 8);
    out.opaque = mcbin::read_be32(h + 12);
    out.cas = mcbin::read_be64(h + 16);
    if (bytes.size() - offset < mcbin::kHeaderSize + body) return false;
    const uint8_t* p = h + mcbin::kHeaderSize;
    out.extras.assign(reinterpret_cast<const char*>(p), out.extras_length);
    p += out.extras_length;
    out.key.assign(reinterpret_cast<const char*>(p), out.key_length);
    p += out.key_length;
    const std::size_t value_len = body - out.extras_length - out.key_length;
    out.value.assign(reinterpret_cast<const char*>(p), value_len);
    consumed = mcbin::kHeaderSize + body;
    return true;
}

inline std::vector<Response> parse_all(const std::vector<uint8_t>& bytes) {
    std::vector<Response> result;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        Response resp;
        std::size_t consumed = 0;
        if (!parse_response(bytes, offset, resp, consumed)) {
            ++failure_count();
            std::fprintf(stderr, "FAIL parse_all: truncated response at %zu\n",
                         offset);
            break;
        }
        result.push_back(resp);
        offset += consumed;
    }
    return result;
}

inline int report(const char* suite) {
    std::printf("[%s] %d checks, %d failures\n", suite, check_count(),
                failure_count());
    return failure_count() == 0 ? 0 : 1;
}

} // namespace mctest
