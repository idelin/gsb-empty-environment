#pragma once

#include "zstd_audit/zstd_audit.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <vector>

namespace zstd_audit_test {

using Bytes = std::vector<std::uint8_t>;

inline void put_u8(Bytes& out, std::uint8_t value) { out.push_back(value); }

inline void put_le16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

inline void put_le24(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
}

inline void put_le32(Bytes& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu));
}

inline void put_le64(Bytes& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu));
}

inline void append_bytes(Bytes& out, const Bytes& in) { out.insert(out.end(), in.begin(), in.end()); }

inline Bytes le32_bytes(std::uint32_t value) {
    Bytes out;
    put_le32(out, value);
    return out;
}

// 3-byte Block_Header. type: 0 Raw, 1 RLE, 2 Compressed, 3 reserved.
inline Bytes block_header(bool last, int type, std::uint32_t block_size) {
    const std::uint32_t word = (block_size << 3) |
                              (static_cast<std::uint32_t>(type & 0x3) << 1) |
                              (last ? 1u : 0u);
    Bytes out;
    put_le24(out, word);
    return out;
}

// Standard zstd frame: magic + FHD + remaining header fields + block bytes
// + optional 4-byte checksum.
inline Bytes standard_frame(std::uint8_t fhd, const Bytes& header_tail, const Bytes& body,
                            bool checksum = false, std::uint32_t checksum_value = 0x12345678u) {
    Bytes out = le32_bytes(0xFD2FB528u);
    out.push_back(fhd);
    append_bytes(out, header_tail);
    append_bytes(out, body);
    if (checksum) put_le32(out, checksum_value);
    return out;
}

inline Bytes skippable_frame(std::uint32_t magic_variant, const Bytes& payload) {
    Bytes out = le32_bytes(magic_variant);
    put_le32(out, static_cast<std::uint32_t>(payload.size()));
    append_bytes(out, payload);
    return out;
}

// FHD=0x20: Single_Segment, FCS_Flag=0 -> one-byte FCS. Builds a frame
// containing one last Raw block with exactly `content` as payload.
inline Bytes raw_frame_single_byte_fcs(const Bytes& content, std::uint8_t fhd_extra = 0) {
    REQUIRE(content.size() <= 0xff);
    Bytes header_tail;
    header_tail.push_back(static_cast<std::uint8_t>(content.size()));  // FCS
    Bytes body = block_header(true, 0, static_cast<std::uint32_t>(content.size()));
    append_bytes(body, content);
    return standard_frame(static_cast<std::uint8_t>(0x20u | fhd_extra), header_tail, body);
}

// Build a Compressed_Block payload from its literals + sequences sections
// (caller supplies fully formed section bytes).
inline Bytes compressed_block(bool last, const Bytes& payload) {
    Bytes body = block_header(last, 2, static_cast<std::uint32_t>(payload.size()));
    append_bytes(body, payload);
    return body;
}

inline const zstd_audit::Finding* find_code(const zstd_audit::Report& report,
                                            zstd_audit::Code code) {
    for (const auto& f : report.findings) {
        if (f.code == code) return &f;
    }
    return nullptr;
}

inline bool has_code(const zstd_audit::Report& report, zstd_audit::Code code) {
    return find_code(report, code) != nullptr;
}

// Deterministic single-byte mutation sweep helper.
inline Bytes mutate_byte(const Bytes& in, std::size_t index, std::uint8_t value) {
    Bytes out = in;
    if (index < out.size()) out[index] = value;
    return out;
}

}  // namespace zstd_audit_test
