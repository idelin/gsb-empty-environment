#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "dotnet_audit/dotnet_audit.hpp"
#include "dotnet_audit/detail/table_layout.hpp"

namespace dotnet_audit {
namespace detail {

using u64 = uint64_t;
using u32 = uint32_t;
using u16 = uint16_t;
using u8 = uint8_t;
using size_t_ = std::size_t;

inline u16 narrow16(u32 value) { return static_cast<u16>(value); }
inline u8 narrow8(u32 value) { return static_cast<u8>(value); }

struct Range {
    u64 start = 0;
    u64 length = 0;

    u64 end() const { return start + length; }
};

// 64-bit overflow-safe overlap check.
inline bool ranges_overlap(const Range& a, const Range& b) {
    if (a.length == 0 || b.length == 0) {
        return false;
    }
    if (a.start > a.start + a.length || b.start > b.start + b.length) {
        return true;  // wraparound itself is treated as a violation
    }
    return a.start < b.start + b.length && b.start < a.start + a.length;
}

inline bool range_within(const Range& inner, const Range& outer) {
    if (inner.start > inner.start + inner.length ||
        outer.start > outer.start + outer.length) {
        return false;
    }
    return inner.start >= outer.start &&
           inner.start + inner.length <= outer.start + outer.length;
}

// Bounds-checked little-endian reader over an immutable image.
class ByteReader {
public:
    ByteReader(const u8* data, std::size_t size)
        : data_(data), size_(size), pos_(0) {}

    bool seek(std::size_t offset) {
        if (offset > size_) {
            return false;
        }
        pos_ = offset;
        return true;
    }

    bool skip(std::size_t delta) {
        if (delta > size_ - pos_) {
            pos_ = size_;
            return false;
        }
        pos_ += delta;
        return true;
    }

    bool can_read(std::size_t count) const {
        return count <= size_ - pos_;
    }

    std::size_t position() const { return pos_; }
    std::size_t remaining() const { return size_ - pos_; }
    const u8* current() const { return data_ + pos_; }
    const u8* base() const { return data_; }
    std::size_t size() const { return size_; }

    bool read_u8(u8* out) {
        if (!can_read(1)) {
            return false;
        }
        *out = data_[pos_];
        ++pos_;
        return true;
    }

    bool read_u16(u16* out) {
        if (!can_read(2)) {
            return false;
        }
        *out = static_cast<u16>(
            static_cast<u16>(data_[pos_]) |
            (static_cast<u16>(data_[pos_ + 1]) << 8));
        pos_ += 2;
        return true;
    }

    bool read_u32(u32* out) {
        if (!can_read(4)) {
            return false;
        }
        *out = static_cast<u32>(data_[pos_]) |
               (static_cast<u32>(data_[pos_ + 1]) << 8) |
               (static_cast<u32>(data_[pos_ + 2]) << 16) |
               (static_cast<u32>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    bool read_u64(u64* out) {
        u32 low = 0;
        u32 high = 0;
        if (!read_u32(&low) || !read_u32(&high)) {
            return false;
        }
        *out = static_cast<u64>(low) | (static_cast<u64>(high) << 32);
        return true;
    }

    bool read_bytes(std::size_t count, std::vector<u8>* out) {
        if (!can_read(count)) {
            return false;
        }
        out->assign(data_ + pos_, data_ + pos_ + count);
        pos_ += count;
        return true;
    }

private:
    const u8* data_;
    std::size_t size_;
    std::size_t pos_;
};

inline bool add_overflow(u64 a, u64 b) {
    return a > UINT64_MAX - b;
}

struct SectionInfo {
    u32 rva = 0;
    u32 virtual_size = 0;
    u32 raw_offset = 0;
    u32 raw_size = 0;
    u32 characteristics = 0;
};

struct StreamHeader {
    std::string name;
    u32 offset = 0;  // relative to metadata root
    u32 size = 0;
    std::size_t file_offset = 0;
};

struct PeContext {
    bool pe32_plus = false;
    u32 file_alignment = 0;
    u32 section_alignment = 0;
    u32 size_of_headers = 0;
    std::vector<SectionInfo> sections;

    // IMAGE_COR20_HEADER information (file offsets and raw RVAs).
    u32 cor20_offset = 0;
    u32 cor20_cb = 0;
    u32 cor20_flags = 0;
    u32 entry_point = 0;
    u32 metadata_rva = 0;
    u32 metadata_size = 0;
    u32 metadata_file_offset = 0;
    u32 strong_name_rva = 0;
    u32 strong_name_size = 0;
    u32 strong_name_file_offset = 0;
    u32 clr_directory_size = 0;
};

struct MetadataContext {
    std::vector<StreamHeader> streams;
    const StreamHeader* strings = nullptr;
    const StreamHeader* blob = nullptr;
    const StreamHeader* guid = nullptr;
    const StreamHeader* tables = nullptr;  // #~ or #-
    bool tables_is_minimal = false;       // true for #-

    u8 heap_sizes = 0;
    u64 valid_mask = 0;
    u64 sorted_mask = 0;
    u32 row_counts[kTableCount] = {};
    std::size_t tables_data_offset = 0;  // first row byte in the image
    std::size_t tables_stream_size = 0;

    std::size_t string_index_size = 2;
    std::size_t guid_index_size = 2;
    std::size_t blob_index_size = 2;
};

inline void add_finding(AuditReport* report, Severity severity,
                        const char* code, const std::string& message) {
    report->findings.push_back(Finding{severity, code, message});
}

inline void add_error(AuditReport* report, const char* code,
                      const std::string& message) {
    add_finding(report, Severity::Error, code, message);
}

bool parse_pe(ByteReader& reader, AuditReport* report, PeContext* ctx);
bool map_rva_range(const PeContext& ctx, u32 rva, u32 size,
                   std::size_t* file_offset);

bool parse_metadata(ByteReader& reader, const PeContext& pe,
                    AuditReport* report, MetadataContext* md);
bool audit_tables(ByteReader& reader, const PeContext& pe,
                  MetadataContext* md, AuditReport* report,
                  std::vector<u8>* public_key_blob);
void audit_strong_name_and_policy(ByteReader& reader, const PeContext& pe,
                                  const MetadataContext& md,
                                  const AuditPolicy& policy,
                                  const std::vector<u8>& public_key_blob,
                                  AuditReport* report);

}  // namespace detail
}  // namespace dotnet_audit
