// Spec-correct .xz fixture builder for unit tests (pure standard library;
// LZMA2 payloads are emitted as legal uncompressed chunks, so the containers
// are structurally valid and can be cross-checked against liblzma-generated
// golden files). Also provides targeted mutation helpers.
#pragma once

#include "xz_audit/crc.hpp"
#include "xz_audit/vli.hpp"
#include "xz_audit/xz_audit.hpp"

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <vector>

namespace xzbuild {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kStreamMagic[6] = {0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00};
constexpr std::uint8_t kFooterMagic[2] = {0x59, 0x5A};

inline void append_u32le(Bytes &out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
}

inline void write_u32le(Bytes &out, std::size_t offset, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out[offset + i] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline std::uint32_t read_u32le(const Bytes &b, std::size_t offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, b.data() + offset, sizeof(value));
    return value;
}

inline void append_vli(Bytes &out, std::uint64_t value) {
    std::uint8_t encoded[xz_audit::kVliMaxBytes];
    const std::size_t n = xz_audit::encode_vli(value, encoded);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(encoded[i]);
    }
}

inline void append_be16(Bytes &out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

inline Bytes bytes_of(const std::string &text) {
    return Bytes(text.begin(), text.end());
}

// Wrap raw payload in legal LZMA2 uncompressed chunks (control 0x01/0x02)
// terminated by the 0x00 end marker. Chunks carry at most 65536 raw bytes.
inline Bytes lzma2_uncompressed(const Bytes &payload) {
    Bytes stream;
    if (payload.empty()) {
        stream.push_back(0x00);
        return stream;
    }
    std::size_t offset = 0;
    bool first_chunk = true;
    while (offset < payload.size()) {
        const std::size_t chunk =
            std::min<std::size_t>(65536, payload.size() - offset);
        stream.push_back(first_chunk ? 0x01 : 0x02);
        append_be16(stream, static_cast<std::uint16_t>(chunk - 1));
        stream.insert(stream.end(), payload.begin() + static_cast<long>(offset),
                      payload.begin() + static_cast<long>(offset + chunk));
        offset += chunk;
        first_chunk = false;
    }
    stream.push_back(0x00);
    return stream;
}

struct FilterSpec {
    std::uint64_t id;
    Bytes properties;
};

// Assemble a Block Header with correct size code, 4-byte alignment padding
// and CRC32. `filters` must contain 1..4 entries; flags encode count-1 in
// bits 0..1.
inline Bytes build_block_header(const std::vector<FilterSpec> &filters,
                                bool with_compressed_size,
                                std::uint64_t compressed_size,
                                bool with_uncompressed_size,
                                std::uint64_t uncompressed_size) {
    Bytes content;
    content.push_back(0x00); // size code placeholder
    std::uint8_t flags =
        static_cast<std::uint8_t>((filters.size() - 1) & 0x03u);
    if (with_compressed_size) flags |= 0x40u;
    if (with_uncompressed_size) flags |= 0x80u;
    content.push_back(flags);
    if (with_compressed_size) append_vli(content, compressed_size);
    if (with_uncompressed_size) append_vli(content, uncompressed_size);
    for (const FilterSpec &filter : filters) {
        append_vli(content, filter.id);
        append_vli(content, filter.properties.size());
        content.insert(content.end(), filter.properties.begin(),
                        filter.properties.end());
    }

    const std::size_t code = (content.size() + 3) / 4;
    while (content.size() < code * 4) {
        content.push_back(0x00); // Header Padding
    }
    content[0] = static_cast<std::uint8_t>(code & 0xFFu);

    Bytes header = content;
    append_u32le(header, xz_audit::crc32_ieee(header.data(), header.size()));
    return header;
}

inline Bytes check_field(const Bytes &uncompressed, std::uint8_t check_type) {
    Bytes check;
    if (check_type == 0) {
        return check;
    }
    if (check_type == 1) {
        append_u32le(check,
                     xz_audit::crc32_ieee(uncompressed.data(),
                                          uncompressed.size()));
        return check;
    }
    if (check_type == 4) {
        const std::uint64_t crc =
            xz_audit::crc64_ecma(uncompressed.data(), uncompressed.size());
        for (int i = 0; i < 8; ++i) {
            check.push_back(
                static_cast<std::uint8_t>((crc >> (8 * i)) & 0xFFULL));
        }
        return check;
    }
    // SHA-256 fixtures are supplied as pre-generated golden files; the
    // builder only emits none/crc32/crc64.
    return check;
}

struct BuiltStream {
    Bytes bytes;
    std::size_t index_offset = 0;
    std::size_t footer_offset = 0;
    std::uint64_t index_size = 0;
};

// Build one valid Stream containing one Block per payload.
inline BuiltStream build_stream(const std::vector<Bytes> &payloads,
                                std::uint8_t check_type = 4,
                                bool block_header_sizes = false,
                                std::uint8_t lzma2_dict_byte = 0x16) {
    BuiltStream result;
    Bytes &out = result.bytes;

    out.insert(out.end(), kStreamMagic, kStreamMagic + 6);
    out.push_back(0x00); // Stream Flags byte 0 (reserved)
    out.push_back(check_type);
    append_u32le(out, xz_audit::crc32_ieee(out.data() + 6, 2));

    struct Record {
        std::uint64_t unpadded;
        std::uint64_t uncompressed;
    };
    std::vector<Record> records;

    for (const Bytes &payload : payloads) {
        const Bytes compressed = lzma2_uncompressed(payload);
        const FilterSpec lzma2{0x21, Bytes{lzma2_dict_byte}};
        const Bytes header = build_block_header(
            {lzma2}, block_header_sizes, compressed.size(),
            block_header_sizes, payload.size());

        Bytes block = header;
        block.insert(block.end(), compressed.begin(), compressed.end());
        const std::size_t header_plus_data = header.size() + compressed.size();
        const unsigned padding =
            static_cast<unsigned>((4u - (header_plus_data % 4u)) % 4u);
        block.insert(block.end(), padding, 0x00);
        const Bytes check = check_field(payload, check_type);
        block.insert(block.end(), check.begin(), check.end());

        out.insert(out.end(), block.begin(), block.end());
        records.push_back(
            {static_cast<std::uint64_t>(header.size() + compressed.size() +
                                        check.size()),
             static_cast<std::uint64_t>(payload.size())});
    }

    Bytes index;
    index.push_back(0x00); // Index Indicator
    append_vli(index, records.size());
    for (const Record &record : records) {
        append_vli(index, record.unpadded);
        append_vli(index, record.uncompressed);
    }
    const unsigned index_padding =
        static_cast<unsigned>((4u - (index.size() % 4u)) % 4u);
    index.insert(index.end(), index_padding, 0x00);
    append_u32le(index, xz_audit::crc32_ieee(index.data(), index.size()));

    result.index_offset = out.size();
    result.index_size = index.size();
    out.insert(out.end(), index.begin(), index.end());

    // Footer CRC32 covers Backward Size + Stream Flags only (6 bytes); the
    // "YZ" magic is appended and checked separately.
    Bytes footer_crc_body;
    append_u32le(footer_crc_body,
                 static_cast<std::uint32_t>(index.size() / 4 - 1));
    footer_crc_body.push_back(0x00);
    footer_crc_body.push_back(check_type);

    result.footer_offset = out.size();
    append_u32le(out, xz_audit::crc32_ieee(footer_crc_body.data(),
                                          footer_crc_body.size()));
    out.insert(out.end(), footer_crc_body.begin(), footer_crc_body.end());
    out.insert(out.end(), kFooterMagic, kFooterMagic + 2);
    return result;
}

// Concatenate already-built streams, optionally inserting null padding whose
// length must be a multiple of four.
inline Bytes concatenate(const std::vector<Bytes> &streams,
                         const Bytes &padding = Bytes{}) {
    Bytes out;
    for (std::size_t i = 0; i < streams.size(); ++i) {
        out.insert(out.end(), streams[i].begin(), streams[i].end());
        if (i + 1 < streams.size()) {
            out.insert(out.end(), padding.begin(), padding.end());
        }
    }
    return out;
}

// --- Mutation helpers (operate on single-stream fixtures) ------------------

inline std::size_t last_footer_offset(const Bytes &b) { return b.size() - 12; }

inline std::size_t last_index_offset(const Bytes &b) {
    const std::size_t footer = last_footer_offset(b);
    const std::uint32_t code = read_u32le(b, footer + 4);
    const std::uint64_t index_size = (static_cast<std::uint64_t>(code) + 1) * 4;
    return footer - static_cast<std::size_t>(index_size);
}

// Recompute the last Stream Footer CRC32 over its 6-byte body.
inline void recompute_last_footer_crc(Bytes &b) {
    const std::size_t footer = last_footer_offset(b);
    write_u32le(b, footer, xz_audit::crc32_ieee(b.data() + footer + 4, 6));
}

// Recompute the last Index CRC32.
inline void recompute_last_index_crc(Bytes &b) {
    const std::size_t index = last_index_offset(b);
    const std::size_t footer = last_footer_offset(b);
    const std::size_t crc_offset = footer - 4;
    write_u32le(b, crc_offset,
                xz_audit::crc32_ieee(b.data() + index, crc_offset - index));
}

inline void flip_byte(Bytes &b, std::size_t offset, std::uint8_t mask = 0xFF) {
    b[offset] ^= mask;
}

// Build a raw Block Header from already-encoded field bytes (everything between
// the Flags byte and the Header Padding/CRC), with correct size alignment and
// CRC32. Useful for declaring filter counts that do not match the records.
inline Bytes build_raw_block_header(std::uint8_t flags, const Bytes &fields) {
    Bytes content;
    content.push_back(0x00); // size code placeholder
    content.push_back(flags);
    content.insert(content.end(), fields.begin(), fields.end());
    const std::size_t code = (content.size() + 3) / 4;
    while (content.size() < code * 4) {
        content.push_back(0x00);
    }
    content[0] = static_cast<std::uint8_t>(code & 0xFFu);
    append_u32le(content, xz_audit::crc32_ieee(content.data(), content.size()));
    return content;
}

// Build an Index field (indicator + count + records + padding + CRC32).
inline Bytes build_index(const std::vector<std::pair<std::uint64_t, std::uint64_t>> &records) {
    Bytes index;
    index.push_back(0x00);
    append_vli(index, records.size());
    for (const auto &record : records) {
        append_vli(index, record.first);
        append_vli(index, record.second);
    }
    const unsigned padding =
        static_cast<unsigned>((4u - (index.size() % 4u)) % 4u);
    index.insert(index.end(), padding, 0x00);
    append_u32le(index, xz_audit::crc32_ieee(index.data(), index.size()));
    return index;
}

// Build a 12-byte Stream Footer for an Index of the given size and flags.
inline Bytes build_footer(std::uint8_t check_type, std::size_t index_size) {
    Bytes crc_body;
    append_u32le(crc_body,
                 static_cast<std::uint32_t>(index_size / 4 - 1));
    crc_body.push_back(0x00);
    crc_body.push_back(check_type);
    Bytes footer;
    append_u32le(footer, xz_audit::crc32_ieee(crc_body.data(), crc_body.size()));
    footer.insert(footer.end(), crc_body.begin(), crc_body.end());
    footer.insert(footer.end(), kFooterMagic, kFooterMagic + 2);
    return footer;
}

// Build a 12-byte Stream Header for a check type.
inline Bytes build_stream_header(std::uint8_t check_type) {
    Bytes header;
    header.insert(header.end(), kStreamMagic, kStreamMagic + 6);
    header.push_back(0x00);
    header.push_back(check_type);
    append_u32le(header, xz_audit::crc32_ieee(header.data() + 6, 2));
    return header;
}

// Assemble a complete Stream from pre-built Block bytes and an explicit Index.
inline Bytes assemble_stream(std::uint8_t check_type, const Bytes &blocks,
                            const Bytes &index) {
    Bytes out = build_stream_header(check_type);
    out.insert(out.end(), blocks.begin(), blocks.end());
    out.insert(out.end(), index.begin(), index.end());
    const Bytes footer = build_footer(check_type, index.size());
    out.insert(out.end(), footer.begin(), footer.end());
    return out;
}

} // namespace xzbuild
