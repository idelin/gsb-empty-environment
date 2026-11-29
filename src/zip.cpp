#include "internal.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace msixaudit {
namespace detail {

namespace {

constexpr std::uint32_t kEocdSignature = 0x06054b50U;
constexpr std::uint32_t kZip64EocdSignature = 0x06064b50U;
constexpr std::uint32_t kZip64LocatorSignature = 0x07064b50U;
constexpr std::uint32_t kCentralDirectorySignature = 0x02014b50U;
constexpr std::uint32_t kLocalFileHeaderSignature = 0x04034b50U;
constexpr std::uint16_t kZip64ExtraId = 0x0001U;
constexpr std::size_t kEocdSize = 22U;
constexpr std::size_t kCentralHeaderSize = 46U;
constexpr std::size_t kLocalHeaderSize = 30U;
constexpr std::size_t kZip64EocdMinimumSize = 56U;
constexpr std::size_t kZip64LocatorSize = 20U;

bool to_size(std::uint64_t value, std::size_t& output) {
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return false;
    }
    output = static_cast<std::size_t>(value);
    return true;
}

bool find_extra(ByteView extra, std::uint16_t wanted, ByteView& value,
                std::string& error) {
    std::size_t offset = 0;
    bool found = false;
    while (offset < extra.size) {
        if (extra.size - offset < 4U) {
            error = "truncated ZIP extra field";
            return false;
        }
        const std::uint16_t id = read_u16(extra, offset);
        const std::size_t length = read_u16(extra, offset + 2U);
        offset += 4U;
        if (length > extra.size - offset) {
            error = "ZIP extra field length exceeds record";
            return false;
        }
        if (id == wanted) {
            if (found) {
                error = "duplicate ZIP64 extra field";
                return false;
            }
            value = ByteView(extra.data + offset, length);
            found = true;
        }
        offset += length;
    }
    return true;
}

struct Zip64Sizes {
    bool has_uncompressed = false;
    bool has_compressed = false;
    bool has_offset = false;
    bool has_disk = false;
    std::uint64_t uncompressed = 0;
    std::uint64_t compressed = 0;
    std::uint64_t offset = 0;
    std::uint32_t disk = 0;
};

bool parse_zip64_extra(ByteView extra, bool need_uncompressed, bool need_compressed,
                       bool need_offset, bool need_disk, Zip64Sizes& out,
                       std::string& error) {
    ByteView zip64;
    if (!find_extra(extra, kZip64ExtraId, zip64, error)) {
        return false;
    }
    std::size_t offset = 0;
    auto read_required_u64 = [&](bool needed, std::uint64_t& value) -> bool {
        if (!needed) {
            return true;
        }
        if (zip64.size - offset < 8U) {
            error = "ZIP64 extra field is too short";
            return false;
        }
        value = read_u64(zip64, offset);
        offset += 8U;
        return true;
    };

    if (need_uncompressed && zip64.empty()) {
        error = "missing ZIP64 extra for uncompressed size";
        return false;
    }
    if (need_compressed && zip64.empty()) {
        error = "missing ZIP64 extra for compressed size";
        return false;
    }
    if (need_offset && zip64.empty()) {
        error = "missing ZIP64 extra for local header offset";
        return false;
    }
    if (need_disk && zip64.empty() && !need_uncompressed && !need_compressed &&
        !need_offset) {
        error = "missing ZIP64 extra for disk number";
        return false;
    }

    out.has_uncompressed = need_uncompressed;
    out.has_compressed = need_compressed;
    out.has_offset = need_offset;
    out.has_disk = need_disk;
    if (!read_required_u64(need_uncompressed, out.uncompressed) ||
        !read_required_u64(need_compressed, out.compressed) ||
        !read_required_u64(need_offset, out.offset)) {
        return false;
    }
    if (need_disk) {
        if (zip64.size - offset < 4U) {
            error = "ZIP64 extra field is too short for disk number";
            return false;
        }
        out.disk = read_u32(zip64, offset);
    }
    return true;
}

std::string describe(const char* prefix, std::uint64_t value) {
    return std::string(prefix) + std::to_string(value);
}

}  // namespace

std::string ascii_lower(std::string value) {
    for (char& character : value) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return value;
}

std::string normalize_package_path(const std::string& raw, std::string& error) {
    error.clear();
    if (raw.empty()) {
        error = "empty package path";
        return {};
    }
    if (raw[0] == '/' || raw[0] == '\\') {
        error = "absolute package path";
        return {};
    }
    if (raw.back() == '/' || raw.back() == '\\') {
        error = "directory entry in package path";
        return {};
    }

    std::string unified;
    unified.reserve(raw.size());
    for (char character : raw) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte == 0U) {
            error = "NUL byte in package path";
            return {};
        }
        if (byte < 0x20U || byte == 0x7FU) {
            error = "control character in package path";
            return {};
        }
        if (character == ':') {
            error = "drive letter or alternate data stream in package path";
            return {};
        }
        unified.push_back(character == '\\' ? '/' : character);
    }

    std::string normalized;
    std::size_t start = 0;
    while (start <= unified.size()) {
        const std::size_t slash = unified.find('/', start);
        const std::size_t end = slash == std::string::npos ? unified.size() : slash;
        const std::string component = unified.substr(start, end - start);
        if (component == "..") {
            error = "parent directory traversal in package path";
            return {};
        }
        if (!component.empty() && component != ".") {
            if (component.back() == '.' || component.back() == ' ') {
                error = "Windows-trimmable path component";
                return {};
            }
            const std::string lowered = ascii_lower(component);
            const std::string stem =
                lowered.substr(0U, lowered.find('.'));
            static const char* const reserved[] = {
                "con", "prn", "aux", "nul", "com1", "com2", "com3", "com4",
                "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3",
                "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
            };
            for (const char* device : reserved) {
                if (stem == device) {
                    error = "reserved Windows device name in package path";
                    return {};
                }
            }
            if (!normalized.empty()) {
                normalized.push_back('/');
            }
            normalized += component;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1U;
    }

    if (normalized.empty()) {
        error = "package path normalizes to empty";
        return {};
    }
    return ascii_lower(normalized);
}

bool parse_zip(ByteView archive, ZipArchive& out, Collector& collector) {
    out = ZipArchive{};
    if (archive.size < kEocdSize) {
        collector.error("zip.too_small", "buffer is smaller than an EOCD record");
        return false;
    }
    if (archive.data == nullptr) {
        collector.error("zip.invalid_buffer", "null archive pointer");
        return false;
    }

    const std::size_t search_lower =
        archive.size > (kEocdSize + 65535U) ? archive.size - (kEocdSize + 65535U) : 0U;
    std::size_t eocd_offset = 0;
    bool found_eocd = false;
    for (std::size_t position = archive.size - kEocdSize + 1U;
         position > search_lower;) {
        --position;
        if (read_u32(archive, position) != kEocdSignature) {
            continue;
        }
        if (position + kEocdSize > archive.size) {
            continue;
        }
        const std::size_t comment_length = read_u16(archive, position + 20U);
        if (position + kEocdSize + comment_length == archive.size) {
            eocd_offset = position;
            found_eocd = true;
            break;
        }
    }
    if (!found_eocd) {
        collector.error("zip.eocd_not_at_end",
                        "no EOCD whose comment ends exactly at EOF (trailing data?)");
        return false;
    }

    const std::uint16_t disk_number = read_u16(archive, eocd_offset + 4U);
    const std::uint16_t cd_disk = read_u16(archive, eocd_offset + 6U);
    const std::uint16_t entries_this_disk = read_u16(archive, eocd_offset + 8U);
    const std::uint16_t total_entries_16 = read_u16(archive, eocd_offset + 10U);
    const std::uint32_t cd_size_32 = read_u32(archive, eocd_offset + 12U);
    const std::uint32_t cd_offset_32 = read_u32(archive, eocd_offset + 16U);
    const std::uint16_t comment_length = read_u16(archive, eocd_offset + 20U);
    if (comment_length != 0U) {
        collector.error("zip.eocd_comment",
                        "EOCD comments are not permitted (unindexed trailing data)");
        return false;
    }

    if (disk_number != 0U || cd_disk != 0U) {
        collector.error("zip.multi_disk", "multi-disk ZIP archives are not permitted");
        return false;
    }
    if (entries_this_disk != total_entries_16) {
        collector.error("zip.entry_count_mismatch",
                        "EOCD entry counts for this disk and total differ");
        return false;
    }

    std::uint64_t total_entries = total_entries_16;
    std::uint64_t cd_size = cd_size_32;
    std::uint64_t cd_offset = cd_offset_32;
    std::size_t cd_end_limit = eocd_offset;

    const bool any_sentinel = entries_this_disk == 0xFFFFU ||
                              total_entries_16 == 0xFFFFU ||
                              cd_size_32 == 0xFFFFFFFFU ||
                              cd_offset_32 == 0xFFFFFFFFU;
    bool has_locator = false;
    if (eocd_offset >= kZip64LocatorSize) {
        const std::size_t locator_offset = eocd_offset - kZip64LocatorSize;
        has_locator = read_u32(archive, locator_offset) == kZip64LocatorSignature;
    }

    if (any_sentinel && !has_locator) {
        collector.error("zip.zip64_locator_missing",
                        "ZIP64 sentinel present without a ZIP64 locator");
        return false;
    }

    if (has_locator) {
        const std::size_t locator_offset = eocd_offset - kZip64LocatorSize;
        const std::uint32_t zip64_disk = read_u32(archive, locator_offset + 4U);
        const std::uint64_t zip64_offset = read_u64(archive, locator_offset + 8U);
        const std::uint32_t total_disks = read_u32(archive, locator_offset + 16U);
        if (zip64_disk != 0U || total_disks != 1U) {
            collector.error("zip.zip64_multi_disk",
                            "ZIP64 locator references multiple disks");
            return false;
        }
        std::size_t zip64_position = 0;
        if (!to_size(zip64_offset, zip64_position) ||
            zip64_position > locator_offset ||
            locator_offset - zip64_position < kZip64EocdMinimumSize) {
            collector.error("zip.zip64_eocd_bounds",
                            "ZIP64 EOCD record is outside the archive");
            return false;
        }
        if (read_u32(archive, zip64_position) != kZip64EocdSignature) {
            collector.error("zip.zip64_eocd_signature",
                            "invalid ZIP64 EOCD signature");
            return false;
        }
        const std::uint64_t record_size = read_u64(archive, zip64_position + 4U);
        if (record_size != 44U || record_size > static_cast<std::uint64_t>(
                                                std::numeric_limits<std::size_t>::max())) {
            collector.error("zip.zip64_eocd_size", "invalid ZIP64 EOCD size");
            return false;
        }
        if (record_size >
            static_cast<std::uint64_t>(locator_offset - zip64_position - 12U)) {
            collector.error("zip.zip64_eocd_layout",
                            "ZIP64 EOCD extends past the ZIP64 locator");
            return false;
        }
        const std::size_t record_total = static_cast<std::size_t>(record_size) + 12U;
        if (record_total != locator_offset - zip64_position) {
            collector.error("zip.zip64_eocd_layout",
                            "ZIP64 EOCD does not abut the ZIP64 locator");
            return false;
        }

        const std::uint32_t z64_disk = read_u32(archive, zip64_position + 16U);
        const std::uint32_t z64_cd_disk = read_u32(archive, zip64_position + 20U);
        const std::uint64_t z64_entries_disk =
            read_u64(archive, zip64_position + 24U);
        const std::uint64_t z64_entries_total =
            read_u64(archive, zip64_position + 32U);
        const std::uint64_t z64_cd_size = read_u64(archive, zip64_position + 40U);
        const std::uint64_t z64_cd_offset = read_u64(archive, zip64_position + 48U);
        if (z64_disk != 0U || z64_cd_disk != 0U ||
            z64_entries_disk != z64_entries_total) {
            collector.error("zip.zip64_disk_mismatch",
                            "ZIP64 EOCD describes a multi-disk or inconsistent archive");
            return false;
        }
        if ((total_entries_16 != 0xFFFFU &&
             total_entries_16 != z64_entries_total) ||
            (cd_size_32 != 0xFFFFFFFFU && cd_size_32 != z64_cd_size) ||
            (cd_offset_32 != 0xFFFFFFFFU && cd_offset_32 != z64_cd_offset)) {
            collector.error("zip.zip64_eocd_mismatch",
                            "legacy EOCD fields disagree with ZIP64 EOCD");
            return false;
        }
        total_entries = z64_entries_total;
        cd_size = z64_cd_size;
        cd_offset = z64_cd_offset;
        cd_end_limit = zip64_position;
        out.has_zip64 = true;
        out.zip64_eocd_offset = zip64_position;
    } else if (any_sentinel) {
        collector.error("zip.zip64_missing", "ZIP64 metadata is unavailable");
        return false;
    }

    std::size_t cd_offset_size = 0;
    std::size_t cd_size_size = 0;
    if (!to_size(cd_offset, cd_offset_size) || !to_size(cd_size, cd_size_size)) {
        collector.error("zip.cd_bounds", "central directory size does not fit in memory");
        return false;
    }
    if (cd_offset_size > cd_end_limit || cd_size_size > cd_end_limit - cd_offset_size) {
        collector.error("zip.cd_bounds", "central directory exceeds its container");
        return false;
    }
    if (cd_offset_size + cd_size_size != cd_end_limit) {
        collector.error("zip.cd_gap",
                        "unindexed bytes exist between central directory and EOCD");
        return false;
    }
    if (total_entries > static_cast<std::uint64_t>(cd_size_size / kCentralHeaderSize)) {
        collector.error("zip.cd_entry_count",
                        "central directory is too small for the declared entry count");
        return false;
    }

    out.cd_offset = cd_offset_size;
    out.cd_size = cd_size_size;
    out.eocd_offset = eocd_offset;

    std::map<std::string, std::size_t> normalized_names;
    std::size_t cursor = cd_offset_size;
    const std::size_t cd_limit = cd_offset_size + cd_size_size;
    for (std::uint64_t entry_index = 0; entry_index < total_entries; ++entry_index) {
        if (cd_limit - cursor < kCentralHeaderSize) {
            collector.error("zip.cd_truncated", "truncated central directory entry");
            return false;
        }
        if (read_u32(archive, cursor) != kCentralDirectorySignature) {
            collector.error("zip.cd_signature", "invalid central directory signature");
            return false;
        }
        const std::uint16_t flags = read_u16(archive, cursor + 8U);
        const std::uint16_t method = read_u16(archive, cursor + 10U);
        const std::uint32_t crc = read_u32(archive, cursor + 16U);
        const std::uint32_t compressed_32 = read_u32(archive, cursor + 20U);
        const std::uint32_t uncompressed_32 = read_u32(archive, cursor + 24U);
        const std::uint16_t name_length = read_u16(archive, cursor + 28U);
        const std::uint16_t extra_length = read_u16(archive, cursor + 30U);
        const std::uint16_t comment_length = read_u16(archive, cursor + 32U);
        const std::uint16_t disk_start_16 = read_u16(archive, cursor + 34U);
        const std::uint32_t local_offset_32 = read_u32(archive, cursor + 42U);

        const std::size_t variable_size =
            static_cast<std::size_t>(name_length) + extra_length + comment_length;
        if (variable_size > cd_limit - cursor - kCentralHeaderSize) {
            collector.error("zip.cd_truncated", "central directory variable data is truncated");
            return false;
        }
        const std::size_t record_size = kCentralHeaderSize + variable_size;
        const std::size_t name_offset = cursor + kCentralHeaderSize;
        const std::size_t extra_offset = name_offset + name_length;

        if ((flags & 0x0001U) != 0U || (flags & 0x0040U) != 0U ||
            (flags & 0x2000U) != 0U) {
            collector.error("zip.encrypted_entry",
                            "encrypted ZIP entries are not permitted");
            return false;
        }
        if ((flags & 0x0008U) != 0U) {
            collector.error("zip.data_descriptor",
                            "data-descriptor entries are not permitted in AppX/MSIX");
            return false;
        }
        if ((flags & 0x0020U) != 0U) {
            collector.error("zip.patched_entry", "patched ZIP entries are not permitted");
            return false;
        }
        if (method != 0U && method != 8U) {
            collector.error("zip.unsupported_method",
                            describe("unsupported compression method ", method));
            return false;
        }

        const bool need_uncompressed = uncompressed_32 == 0xFFFFFFFFU;
        const bool need_compressed = compressed_32 == 0xFFFFFFFFU;
        const bool need_offset = local_offset_32 == 0xFFFFFFFFU;
        const bool need_disk = disk_start_16 == 0xFFFFU;
        Zip64Sizes zip64;
        if (need_uncompressed || need_compressed || need_offset || need_disk) {
            const ByteView extra(archive.data + extra_offset, extra_length);
            std::string extra_error;
            if (!parse_zip64_extra(extra, need_uncompressed, need_compressed, need_offset,
                                   need_disk, zip64, extra_error)) {
                collector.error("zip.zip64_extra", extra_error);
                return false;
            }
        }
        if (zip64.has_disk && zip64.disk != 0U) {
            collector.error("zip.multi_disk", "entry starts on a non-zero disk");
            return false;
        }
        const std::uint64_t compressed_size =
            need_compressed ? zip64.compressed : compressed_32;
        const std::uint64_t uncompressed_size =
            need_uncompressed ? zip64.uncompressed : uncompressed_32;
        const std::uint64_t local_offset = need_offset ? zip64.offset : local_offset_32;

        ZipEntry entry;
        entry.flags = flags;
        entry.method = method;
        entry.crc = crc;
        entry.compressed_size = compressed_size;
        entry.uncompressed_size = uncompressed_size;
        entry.local_header_offset = local_offset;
        entry.cd_record_offset = cursor;
        entry.cd_record_size = record_size;
        entry.raw_name.assign(
            reinterpret_cast<const char*>(archive.data + name_offset), name_length);

        std::string path_error;
        entry.normalized_name = normalize_package_path(entry.raw_name, path_error);
        if (!path_error.empty()) {
            collector.error("zip.unsafe_path",
                            std::string(path_error) + ": " + entry.raw_name);
        } else {
            const auto inserted =
                normalized_names.insert(std::make_pair(entry.normalized_name,
                                                       out.entries.size()));
            if (!inserted.second) {
                collector.error(
                    "zip.duplicate_normalized_path",
                    "case/slash-colliding duplicate ZIP entry: " + entry.raw_name);
            }
        }

        out.entries.push_back(std::move(entry));
        cursor += record_size;
    }
    if (cursor != cd_limit) {
        collector.error("zip.cd_size_mismatch",
                        "central directory contains unindexed trailing records");
    }
    if (!collector.report.errors.empty()) {
        return false;
    }

    std::vector<std::size_t> local_order(out.entries.size());
    for (std::size_t index = 0; index < local_order.size(); ++index) {
        local_order[index] = index;
    }
    std::sort(local_order.begin(), local_order.end(),
              [&out](std::size_t left, std::size_t right) {
                  return out.entries[left].local_header_offset <
                         out.entries[right].local_header_offset;
              });

    std::uint64_t expected_local_offset = 0;
    for (std::size_t order_index = 0; order_index < local_order.size(); ++order_index) {
        ZipEntry& entry = out.entries[local_order[order_index]];
        if (entry.local_header_offset != expected_local_offset) {
            collector.error("zip.local_gap",
                            describe("unindexed gap before local header at offset ",
                                     entry.local_header_offset));
            return false;
        }
        std::size_t local_position = 0;
        if (!to_size(entry.local_header_offset, local_position)) {
            collector.error("zip.local_bounds", "local header offset is too large");
            return false;
        }
        if (local_position > cd_offset_size ||
            kLocalHeaderSize > cd_offset_size - local_position) {
            collector.error("zip.local_bounds", "local header overlaps central directory");
            return false;
        }
        if (read_u32(archive, local_position) != kLocalFileHeaderSignature) {
            collector.error("zip.local_signature",
                            describe("invalid local file header signature at offset ",
                                     entry.local_header_offset));
            return false;
        }
        const std::uint16_t local_flags = read_u16(archive, local_position + 6U);
        const std::uint16_t local_method = read_u16(archive, local_position + 8U);
        const std::uint32_t local_crc = read_u32(archive, local_position + 14U);
        const std::uint32_t local_compressed_32 = read_u32(archive, local_position + 18U);
        const std::uint32_t local_uncompressed_32 =
            read_u32(archive, local_position + 22U);
        const std::uint16_t local_name_length = read_u16(archive, local_position + 26U);
        const std::uint16_t local_extra_length = read_u16(archive, local_position + 28U);

        const std::size_t local_variable =
            static_cast<std::size_t>(local_name_length) + local_extra_length;
        if (local_variable > cd_offset_size - local_position - kLocalHeaderSize) {
            collector.error("zip.local_truncated",
                            "local file header variable data crosses the central directory");
            return false;
        }
        const std::size_t local_name_offset = local_position + kLocalHeaderSize;
        const std::size_t local_extra_offset = local_name_offset + local_name_length;
        const std::uint64_t local_header_size =
            static_cast<std::uint64_t>(kLocalHeaderSize) + local_variable;
        entry.local_header_size = local_header_size;
        entry.data_offset = entry.local_header_offset + local_header_size;
        std::size_t data_offset = 0;
        std::size_t data_size = 0;
        if (!to_size(entry.data_offset, data_offset) ||
            !to_size(entry.compressed_size, data_size) ||
            data_offset > cd_offset_size || data_size > cd_offset_size - data_offset) {
            collector.error("zip.local_bounds",
                            "entry payload crosses the central directory");
            return false;
        }
        entry.data_end = entry.data_offset + entry.compressed_size;

        if (local_flags != entry.flags) {
            collector.error("zip.lfh_flags_mismatch",
                            "LFH and central directory flags differ: " + entry.raw_name);
        }
        if (local_method != entry.method) {
            collector.error("zip.lfh_method_mismatch",
                            "LFH and central directory compression methods differ: " +
                                entry.raw_name);
        }
        if (local_crc != entry.crc) {
            collector.error("zip.lfh_crc_mismatch",
                            "LFH and central directory CRC-32 differ: " + entry.raw_name);
        }
        if (local_name_length != entry.raw_name.size() ||
            !std::equal(entry.raw_name.begin(), entry.raw_name.end(),
                        reinterpret_cast<const char*>(archive.data + local_name_offset))) {
            collector.error("zip.lfh_name_mismatch",
                            "LFH and central directory filenames differ: " +
                                entry.raw_name);
        }

        const bool local_need_uncompressed = local_uncompressed_32 == 0xFFFFFFFFU;
        const bool local_need_compressed = local_compressed_32 == 0xFFFFFFFFU;
        Zip64Sizes local_zip64;
        if (local_need_uncompressed || local_need_compressed) {
            const ByteView extra(archive.data + local_extra_offset, local_extra_length);
            std::string extra_error;
            if (!parse_zip64_extra(extra, local_need_uncompressed, local_need_compressed,
                                   false, false, local_zip64, extra_error)) {
                collector.error("zip.local_zip64_extra", extra_error);
                return false;
            }
        }
        const std::uint64_t local_compressed =
            local_need_compressed ? local_zip64.compressed : local_compressed_32;
        const std::uint64_t local_uncompressed =
            local_need_uncompressed ? local_zip64.uncompressed : local_uncompressed_32;
        if (local_compressed != entry.compressed_size) {
            collector.error("zip.lfh_size_mismatch",
                            "LFH and central directory compressed sizes differ: " +
                                entry.raw_name);
        }
        if (local_uncompressed != entry.uncompressed_size) {
            collector.error("zip.lfh_size_mismatch",
                            "LFH and central directory uncompressed sizes differ: " +
                                entry.raw_name);
        }

        expected_local_offset = entry.data_end;
        if (order_index + 1U < local_order.size()) {
            const ZipEntry& next = out.entries[local_order[order_index + 1U]];
            if (next.local_header_offset < expected_local_offset) {
                collector.error("zip.overlapping_entries",
                                "local entry data ranges overlap");
                return false;
            }
        }
    }
    if (expected_local_offset != cd_offset_size) {
        collector.error("zip.local_gap",
                        "unindexed bytes exist between local entries and central directory");
        return false;
    }

    return collector.report.errors.empty();
}

}  // namespace detail
}  // namespace msixaudit
