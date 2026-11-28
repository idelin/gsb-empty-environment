#ifndef SRV6_BYTES_HPP
#define SRV6_BYTES_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace srv6 {

using Bytes = std::vector<std::uint8_t>;

inline std::uint16_t readBe16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(p[0]) << 8) |
        static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t readBe32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void writeBe16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v >> 8);
    p[1] = static_cast<std::uint8_t>(v & 0xFFu);
}

inline void writeBe32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(v & 0xFFu);
}

inline void appendBe16(Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

inline void appendBe32(Bytes& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 24));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

inline const char* toHexByte(std::uint8_t v) noexcept {
    static const char* table = "0123456789abcdef";
    static thread_local char buf[3];
    buf[0] = table[(v >> 4) & 0x0Fu];
    buf[1] = table[v & 0x0Fu];
    buf[2] = '\0';
    return buf;
}

inline std::string toHex(const Bytes& data) {
    std::string out;
    out.reserve(data.size() * 2u);
    static const char* table = "0123456789abcdef";
    for (const std::uint8_t b : data) {
        out.push_back(table[(b >> 4) & 0x0Fu]);
        out.push_back(table[b & 0x0Fu]);
    }
    return out;
}

}  // namespace srv6

#endif  // SRV6_BYTES_HPP
