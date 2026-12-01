#pragma once

#include "tailer/types.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace tailer {

namespace detail {

constexpr std::uint64_t kFnv1a64Prime = 0x100000001b3ULL;
constexpr std::uint64_t kFnv1a64Basis = 0xcbf29ce484222325ULL;

inline std::uint64_t fnv1a64(const unsigned char* data, std::size_t len,
                            std::uint64_t basis) {
    std::uint64_t hash = basis;
    for (std::size_t i = 0; i < len; ++i) {
        hash ^= static_cast<std::uint64_t>(data[i]);
        hash *= kFnv1a64Prime;
    }
    return hash;
}

inline char hexNibble(unsigned value) {
    return static_cast<char>(value < 10U ? ('0' + value) : ('a' + (value - 10U)));
}

inline int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace detail

inline Fingerprint fingerprintBytes(const void* data, std::size_t len) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    Fingerprint fp;
    fp.h1 = detail::fnv1a64(bytes, len, detail::kFnv1a64Basis);
    // Second independent digest: same FNV construction with a different
    // offset basis, giving a 128-bit identity with negligible collision risk.
    fp.h2 = detail::fnv1a64(bytes, len, detail::kFnv1a64Basis ^ 0x9e3779b97f4a7c15ULL);
    return fp;
}

inline std::string Fingerprint::toHex() const {
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(h1),
                  static_cast<unsigned long long>(h2));
    return std::string(buf);
}

inline Fingerprint Fingerprint::fromHex(const std::string& hex) {
    Fingerprint fp;
    if (hex.size() != 32U) return fp;
    auto parse = [&](std::size_t pos) -> std::uint64_t {
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < 16U; ++i) {
            int nibble = detail::hexValue(hex[pos + i]);
            if (nibble < 0) return 0;
            value = (value << 4) | static_cast<std::uint64_t>(nibble);
        }
        return value;
    };
    fp.h1 = parse(0);
    fp.h2 = parse(16);
    return fp;
}

inline std::string CheckpointKey::toString() const {
    return std::to_string(inode) + ":" + fp.toHex();
}

}  // namespace tailer
