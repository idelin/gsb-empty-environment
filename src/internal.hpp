#pragma once

#include "msixaudit/msix_audit.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace msixaudit {
namespace detail {

struct Collector {
    AuditReport& report;

    void error(const char* code, const std::string& detail) {
        report.errors.push_back(Issue{code, detail});
    }
    void warning(const char* code, const std::string& detail) {
        report.warnings.push_back(Issue{code, detail});
    }
};

inline bool checked_add(std::size_t a, std::size_t b, std::size_t& out) {
    if (a > static_cast<std::size_t>(-1) - b) {
        return false;
    }
    out = a + b;
    return true;
}

inline std::uint16_t read_u16(ByteView view, std::size_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(view.data[offset]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(view.data[offset + 1]) << 8));
}

inline std::uint32_t read_u32(ByteView view, std::size_t offset) {
    return static_cast<std::uint32_t>(view.data[offset]) |
           (static_cast<std::uint32_t>(view.data[offset + 1]) << 8U) |
           (static_cast<std::uint32_t>(view.data[offset + 2]) << 16U) |
           (static_cast<std::uint32_t>(view.data[offset + 3]) << 24U);
}

inline std::uint64_t read_u64(ByteView view, std::size_t offset) {
    std::uint64_t value = 0;
    for (unsigned index = 0; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(view.data[offset + index]) << (index * 8U);
    }
    return value;
}

inline void write_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

inline void write_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

std::uint32_t crc32(ByteView data);

struct ZipEntry {
    std::string raw_name;
    std::string normalized_name;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint32_t crc = 0;
    std::uint64_t compressed_size = 0;
    std::uint64_t uncompressed_size = 0;
    std::uint64_t local_header_offset = 0;
    std::uint64_t local_header_size = 0;  // 30 + name length + extra length
    std::uint64_t data_offset = 0;
    std::uint64_t data_end = 0;
    std::uint64_t cd_record_offset = 0;
    std::uint64_t cd_record_size = 0;
    std::vector<std::uint8_t> uncompressed;

    ByteView data(ByteView archive) const {
        return ByteView(archive.data + static_cast<std::size_t>(data_offset),
                        static_cast<std::size_t>(compressed_size));
    }
    ByteView lfh(ByteView archive) const {
        return ByteView(archive.data + static_cast<std::size_t>(local_header_offset),
                        static_cast<std::size_t>(local_header_size));
    }
    ByteView cd_record(ByteView archive) const {
        return ByteView(archive.data + static_cast<std::size_t>(cd_record_offset),
                        static_cast<std::size_t>(cd_record_size));
    }
};

struct ZipArchive {
    std::vector<ZipEntry> entries;
    std::size_t cd_offset = 0;
    std::size_t cd_size = 0;
    std::size_t eocd_offset = 0;
    std::size_t zip64_eocd_offset = 0;
    bool has_zip64 = false;
};

bool parse_zip(ByteView archive, ZipArchive& out, Collector& collector);

bool inflate_raw_checked(ByteView compressed, std::size_t max_output,
                         std::vector<std::uint8_t>& output, std::string& error);

std::string normalize_package_path(const std::string& raw, std::string& error);
std::string ascii_lower(std::string value);
bool percent_decode(const std::string& input, std::string& output);

struct XmlAttribute {
    std::string name;
    std::string value;
};

struct XmlElement {
    std::string name;
    std::vector<XmlAttribute> attributes;
    std::vector<XmlElement> children;

    const std::string* attribute(const std::string& attr_name) const {
        for (const XmlAttribute& attr : attributes) {
            if (attr.name == attr_name) {
                return &attr.value;
            }
        }
        return nullptr;
    }
};

bool parse_xml(ByteView xml, XmlElement& root, std::string& error);
bool decode_xml_entities(const std::string& input, std::string& output);

enum class HashAlgorithm { Sha256, Sha384, Sha512 };

struct BlockMapBlock {
    std::uint64_t size = 0;
    std::vector<std::uint8_t> digest;
    std::string encoded_digest;
};

struct BlockMapFile {
    std::string raw_name;
    std::string normalized_name;
    std::uint64_t size = 0;
    std::uint64_t lfh_size = 0;
    std::vector<BlockMapBlock> blocks;
};

struct BlockMap {
    HashAlgorithm algorithm = HashAlgorithm::Sha256;
    std::string hash_method;
    std::vector<BlockMapFile> files;
};

bool parse_block_map(ByteView xml, BlockMap& out, std::string& error);

struct P7xDigestBinding {
    std::array<std::uint8_t, 32> value{};
    bool present = false;
};

struct P7xInfo {
    SignatureView view;
    std::vector<std::uint8_t> signed_content_storage;
    P7xDigestBinding axpc;
    P7xDigestBinding axcd;
    P7xDigestBinding axct;
    P7xDigestBinding axbm;
};

bool parse_p7x(ByteView p7x, P7xInfo& out, std::string& error);

bool constant_time_equal(ByteView left, ByteView right);
bool decode_base64(const std::string& input, std::vector<std::uint8_t>& output);
std::string encode_base64(ByteView input);

std::vector<std::uint8_t> hash_bytes(HashAlgorithm algorithm, ByteView data);
std::size_t digest_size(HashAlgorithm algorithm);

}  // namespace detail
}  // namespace msixaudit
