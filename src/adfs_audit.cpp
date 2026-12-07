#include "adfs/audit.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace adfs {
namespace {

void add_defect(AuditResult& result,
                DefectCode code,
                std::string message,
                std::uint64_t offset = 0,
                std::uint32_t zone = kUnknownIndex,
                std::uint32_t fragment = kUnknownIndex,
                std::string path = {}) {
    result.defects.push_back({code,
                              severity_for(code),
                              defect_code_name(code),
                              std::move(message),
                              offset,
                              zone,
                              fragment,
                              std::move(path)});
}

std::uint32_t rotate_right_13(std::uint32_t value) {
    return (value >> 13) | (value << 19);
}

std::uint32_t read_bits_lsb(const std::uint8_t* data,
                           std::size_t data_size,
                           std::uint32_t bit_position,
                           std::uint32_t bit_count) {
    std::uint32_t value = 0;
    for (std::uint32_t bit = 0; bit < bit_count; ++bit) {
        const std::uint32_t absolute_bit = bit_position + bit;
        const std::size_t byte_index = absolute_bit >> 3;
        if (byte_index >= data_size) {
            break;
        }
        if ((data[byte_index] >> (absolute_bit & 7u)) & 1u) {
            value |= (1u << bit);
        }
    }
    return value;
}

int find_next_set_bit(const std::uint8_t* data,
                      std::size_t data_size,
                      std::uint32_t start_bit,
                      std::uint32_t limit_bit) {
    if (start_bit >= limit_bit) {
        return -1;
    }
    for (std::uint32_t bit = start_bit; bit < limit_bit; ++bit) {
        const std::size_t byte_index = bit >> 3;
        if (byte_index >= data_size) {
            return -1;
        }
        if ((data[byte_index] >> (bit & 7u)) & 1u) {
            return static_cast<int>(bit);
        }
    }
    return -1;
}

bool intervals_overlap(std::uint64_t first_start,
                      std::uint64_t first_end,
                      std::uint64_t second_start,
                      std::uint64_t second_end) {
    return first_start < second_end && second_start < first_end;
}

std::string fixed_field(const std::uint8_t* data, std::size_t length) {
    std::size_t used = 0;
    while (used < length && data[used] != 0) {
        ++used;
    }
    return std::string(reinterpret_cast<const char*>(data), used);
}

struct ResolvedReference {
    bool has_fragment = false;
    bool offset_in_chain = false;
    std::uint32_t fragment_id = 0;
    std::uint64_t address = 0;
    std::uint64_t chain_start = 0;
    std::uint64_t chain_end = 0;
};

ResolvedReference resolve_reference(const AuditResult& result,
                                   std::uint32_t indirect_raw) {
    ResolvedReference resolved;
    resolved.fragment_id = (indirect_raw >> 8) & 0xFFFFu;
    const std::uint32_t sector_offset =
        (indirect_raw & 0xFFu) != 0 ? (indirect_raw & 0xFFu) - 1u : 0;

    std::vector<const FragmentRecord*> chain;
    for (const FragmentRecord& fragment : result.fragments) {
        if (fragment.id == resolved.fragment_id) {
            chain.push_back(&fragment);
        }
    }
    if (chain.empty()) {
        return resolved;
    }

    resolved.has_fragment = true;
    resolved.chain_start = chain.front()->physical_start;
    resolved.chain_end = chain.back()->physical_end;

    std::uint64_t map_units =
        static_cast<std::uint64_t>(sector_offset) * result.layout.sector_size /
        result.layout.allocation_size;

    for (const FragmentRecord* fragment : chain) {
        const std::uint64_t extent_units = fragment->span_bits;
        if (map_units < extent_units) {
            resolved.address =
                fragment->physical_start +
                map_units * result.layout.allocation_size;
            resolved.offset_in_chain = true;
            break;
        }
        map_units -= extent_units;
    }

    if (!resolved.offset_in_chain) {
        resolved.address =
            resolved.chain_start +
            static_cast<std::uint64_t>(sector_offset) * result.layout.sector_size;
    }
    return resolved;
}

bool parse_directory_block(AuditResult& result,
                           const std::uint8_t* image,
                           std::size_t image_size,
                           std::uint64_t offset,
                           const std::string& path) {
    if (offset > image_size || kDirectorySize > image_size - offset) {
        add_defect(result,
                   DefectCode::DirectoryTruncated,
                   "Directory block extends beyond the image",
                   offset,
                   kUnknownIndex,
                   kUnknownIndex,
                   path);
        return false;
    }

    const std::uint8_t* directory = image + offset;
    const std::uint8_t* tail = directory + (kDirectorySize - kDirectoryTailSize);

    DirectoryInfo info;
    info.image_offset = offset;
    info.path = path;
    info.start_sequence = directory[0];
    info.start_magic.assign(reinterpret_cast<const char*>(directory + 1), 4);
    info.end_sequence = tail[35];
    info.end_magic.assign(reinterpret_cast<const char*>(tail + 36), 4);
    info.stored_checksum = tail[40];
    info.parent_indirect = read_le24(tail + 3);
    info.title = fixed_field(tail + 6, 19);
    info.directory_name = fixed_field(tail + 25, 10);

    const std::optional<std::uint8_t> calculated =
        directory_checksum(directory, kDirectorySize);
    if (calculated.has_value()) {
        info.calculated_checksum = *calculated;
        info.checksum_valid = *calculated == info.stored_checksum;
    }
    info.magic_matches = info.start_magic == info.end_magic;
    info.sequence_matches = info.start_sequence == info.end_sequence;

    if (info.start_magic != "Hugo" && info.start_magic != "Nick") {
        add_defect(result,
                   DefectCode::DirectoryMagicInvalid,
                   "Directory start magic is neither Hugo nor Nick: " +
                       info.start_magic,
                   offset + 1,
                   kUnknownIndex,
                   kUnknownIndex,
                   path);
    }
    if (!info.magic_matches) {
        add_defect(result,
                   DefectCode::DirectoryMagicMismatch,
                   "Directory start magic '" + info.start_magic +
                       "' does not match end magic '" + info.end_magic + "'",
                   offset + (kDirectorySize - kDirectoryTailSize) + 36,
                   kUnknownIndex,
                   kUnknownIndex,
                   path);
    }
    if (!info.sequence_matches) {
        add_defect(result,
                   DefectCode::DirectorySequenceMismatch,
                   "Directory start/end sequence numbers differ",
                   offset + (kDirectorySize - kDirectoryTailSize) + 35,
                   kUnknownIndex,
                   kUnknownIndex,
                   path);
    }
    if (!info.checksum_valid) {
        add_defect(result,
                   DefectCode::DirectoryChecksumMismatch,
                   "Directory check byte mismatch: stored=0x" +
                       std::to_string(info.stored_checksum) + " calculated=0x" +
                       std::to_string(info.calculated_checksum),
                   offset + kDirectorySize - 1,
                   kUnknownIndex,
                   kUnknownIndex,
                   path);
    }
    if (tail[0] != 0 || tail[1] != 0 || tail[2] != 0) {
        add_defect(result,
                   DefectCode::DirectoryTailInvalid,
                   "Directory end marker or reserved tail bytes are nonzero",
                   offset + (kDirectorySize - kDirectoryTailSize),
                   kUnknownIndex,
                   kUnknownIndex,
                   path);
    }

    for (std::uint32_t entry_index = 0; entry_index < 47; ++entry_index) {
        const std::size_t entry_offset =
            kDirectoryHeaderSize + static_cast<std::size_t>(entry_index) * kDirectoryEntrySize;
        if (entry_offset + kDirectoryEntrySize > kDirectorySize) {
            break;
        }
        const std::uint8_t* entry = directory + entry_offset;
        if (entry[0] == 0) {
            break;
        }

        DirectoryEntryInfo entry_info;
        entry_info.index = entry_index;
        for (std::size_t name_index = 0; name_index < 10; ++name_index) {
            const unsigned char character = entry[name_index];
            if (character == 0 || character < 0x20) {
                break;
            }
            entry_info.name.push_back(static_cast<char>(character));
        }
        entry_info.load_address = read_le32(entry + 10);
        entry_info.exec_address = read_le32(entry + 14);
        entry_info.length = read_le32(entry + 18);
        entry_info.indirect_raw = read_le24(entry + 22);
        entry_info.attributes = entry[25];
        entry_info.is_directory = (entry_info.attributes & 0x08) != 0;

        if (entry_info.name.find('/') != std::string::npos ||
            entry_info.name.find('\\') != std::string::npos) {
            add_defect(result,
                       DefectCode::FilenameIllegalSeparator,
                       "Directory entry name contains an illegal path separator: " +
                           entry_info.name,
                       offset + entry_offset,
                       kUnknownIndex,
                       kUnknownIndex,
                       path + "/" + entry_info.name);
        }

        info.entries.push_back(std::move(entry_info));
    }

    result.directories.push_back(std::move(info));
    return true;
}

} // namespace

bool AuditResult::has(DefectCode code) const {
    return std::any_of(defects.begin(), defects.end(), [code](const Defect& defect) {
        return defect.code == code;
    });
}

std::size_t AuditResult::count(DefectCode code) const {
    return static_cast<std::size_t>(
        std::count_if(defects.begin(), defects.end(), [code](const Defect& defect) {
            return defect.code == code;
        }));
}

const char* defect_code_name(DefectCode code) {
    switch (code) {
        case DefectCode::ImageTooShort: return "IMAGE_TOO_SHORT";
        case DefectCode::InvalidDiscRecord: return "INVALID_DISC_RECORD";
        case DefectCode::BootChecksumMismatch: return "BOOT_CHECKSUM_MISMATCH";
        case DefectCode::MapBlockTruncated: return "MAP_BLOCK_TRUNCATED";
        case DefectCode::ZoneChecksumMismatch: return "ZONE_CHECKSUM_MISMATCH";
        case DefectCode::CrossCheckMismatch: return "CROSS_CHECK_MISMATCH";
        case DefectCode::FreeLinkOutOfBounds: return "FREE_LINK_OUT_OF_BOUNDS";
        case DefectCode::FreeLinkTargetInvalid: return "FREE_LINK_TARGET_INVALID";
        case DefectCode::FreeLinkCycle: return "FREE_LINK_CYCLE";
        case DefectCode::FreeLinkChainTooLong: return "FREE_LINK_CHAIN_TOO_LONG";
        case DefectCode::FragmentTerminatorMissing: return "FRAGMENT_TERMINATOR_MISSING";
        case DefectCode::AllocationAlias: return "ALLOCATION_ALIAS";
        case DefectCode::DirectoryTruncated: return "DIRECTORY_TRUNCATED";
        case DefectCode::DirectoryMagicInvalid: return "DIRECTORY_MAGIC_INVALID";
        case DefectCode::DirectoryMagicMismatch: return "DIRECTORY_MAGIC_MISMATCH";
        case DefectCode::DirectorySequenceMismatch: return "DIRECTORY_SEQUENCE_MISMATCH";
        case DefectCode::DirectoryChecksumMismatch: return "DIRECTORY_CHECKSUM_MISMATCH";
        case DefectCode::DirectoryTailInvalid: return "DIRECTORY_TAIL_INVALID";
        case DefectCode::FilenameIllegalSeparator: return "FILENAME_ILLEGAL_SEPARATOR";
        case DefectCode::IndirectAddressUnallocated: return "INDIRECT_ADDRESS_UNALLOCATED";
        case DefectCode::IndirectAddressBadFragment: return "INDIRECT_ADDRESS_BAD_FRAGMENT";
        case DefectCode::IndirectAddressFreeFragment: return "INDIRECT_ADDRESS_FREE_FRAGMENT";
        case DefectCode::DirectoryCycle: return "DIRECTORY_CYCLE";
        case DefectCode::RootDirectoryUnresolved: return "ROOT_DIRECTORY_UNRESOLVED";
    }
    return "UNKNOWN_DEFECT";
}

const char* defect_message(DefectCode code) {
    switch (code) {
        case DefectCode::ImageTooShort: return "Image is too small to contain the ADFS boot block";
        case DefectCode::InvalidDiscRecord: return "Disc Record contains an unsupported or inconsistent field";
        case DefectCode::BootChecksumMismatch: return "Boot block carry-fold checksum does not match";
        case DefectCode::MapBlockTruncated: return "Zone map block is outside the image";
        case DefectCode::ZoneChecksumMismatch: return "Zone header check byte does not match the map block";
        case DefectCode::CrossCheckMismatch: return "XOR of all zone cross-check bytes is not 0xFF";
        case DefectCode::FreeLinkOutOfBounds: return "Free-link bit offset leaves the zone map boundary";
        case DefectCode::FreeLinkTargetInvalid: return "Free-link target is not a fragment start";
        case DefectCode::FreeLinkCycle: return "Free-link chain revisits a fragment";
        case DefectCode::FreeLinkChainTooLong: return "Free-link chain exceeds the traversal limit";
        case DefectCode::FragmentTerminatorMissing: return "Fragment termination bit is missing before the zone boundary";
        case DefectCode::AllocationAlias: return "Distinct objects claim overlapping physical allocation units";
        case DefectCode::DirectoryTruncated: return "Directory block is outside the image";
        case DefectCode::DirectoryMagicInvalid: return "Directory start magic is not Hugo or Nick";
        case DefectCode::DirectoryMagicMismatch: return "Directory head and tail magics differ";
        case DefectCode::DirectorySequenceMismatch: return "Directory head and tail sequence numbers differ";
        case DefectCode::DirectoryChecksumMismatch: return "Directory check byte does not match";
        case DefectCode::DirectoryTailInvalid: return "Directory tail marker or reserved bytes are invalid";
        case DefectCode::FilenameIllegalSeparator: return "Filename contains an illegal path separator";
        case DefectCode::IndirectAddressUnallocated: return "Indirect address references an unknown/unallocated fragment";
        case DefectCode::IndirectAddressBadFragment: return "Indirect address references a bad-block fragment";
        case DefectCode::IndirectAddressFreeFragment: return "Indirect address references a free fragment";
        case DefectCode::DirectoryCycle: return "Directory nesting contains a cycle";
        case DefectCode::RootDirectoryUnresolved: return "Disc Record root address cannot be resolved in the zone map";
    }
    return "Unknown defect";
}

Severity severity_for(DefectCode code) {
    switch (code) {
        case DefectCode::ImageTooShort:
        case DefectCode::BootChecksumMismatch:
        case DefectCode::ZoneChecksumMismatch:
        case DefectCode::CrossCheckMismatch:
        case DefectCode::FreeLinkCycle:
        case DefectCode::FragmentTerminatorMissing:
        case DefectCode::AllocationAlias:
        case DefectCode::DirectoryMagicMismatch:
        case DefectCode::DirectoryCycle:
        case DefectCode::IndirectAddressBadFragment:
        case DefectCode::RootDirectoryUnresolved:
            return Severity::Critical;
        case DefectCode::FreeLinkOutOfBounds:
        case DefectCode::FreeLinkTargetInvalid:
        case DefectCode::DirectoryChecksumMismatch:
        case DefectCode::IndirectAddressUnallocated:
        case DefectCode::IndirectAddressFreeFragment:
        case DefectCode::MapBlockTruncated:
        case DefectCode::DirectoryTruncated:
            return Severity::High;
        case DefectCode::InvalidDiscRecord:
        case DefectCode::DirectoryMagicInvalid:
        case DefectCode::DirectorySequenceMismatch:
        case DefectCode::DirectoryTailInvalid:
        case DefectCode::FilenameIllegalSeparator:
        case DefectCode::FreeLinkChainTooLong:
            return Severity::Medium;
    }
    return Severity::Low;
}

FragmentClass classify_fragment_id(std::uint32_t id) {
    if (id == 0) return FragmentClass::Free;
    if (id == 1) return FragmentClass::BadBlock;
    if (id == 2) return FragmentClass::RootAndMap;
    if (id >= 3) return FragmentClass::Object;
    return FragmentClass::Unknown;
}

const char* fragment_class_name(FragmentClass classification) {
    switch (classification) {
        case FragmentClass::Free: return "free";
        case FragmentClass::BadBlock: return "bad-block";
        case FragmentClass::RootAndMap: return "root-and-map";
        case FragmentClass::Object: return "object";
        case FragmentClass::Unknown: return "unknown";
    }
    return "unknown";
}

Layout make_layout(const DiscRecord& record) {
    Layout layout;
    layout.sector_size =
        (record.log2_secsize >= 8 && record.log2_secsize <= 12)
            ? static_cast<std::uint32_t>(1u << record.log2_secsize)
            : 512u;
    layout.allocation_size =
        record.log2_bpmb <= 20
            ? static_cast<std::uint32_t>(1u << record.log2_bpmb)
            : 512u;
    const std::uint32_t block_bits = layout.sector_size * 8u;
    layout.zone_bit_capacity =
        record.zone_spare <= block_bits ? block_bits - record.zone_spare : block_bits;
    layout.zone_byte_span =
        static_cast<std::uint64_t>(layout.zone_bit_capacity) * layout.allocation_size;
    layout.middle_zone = record.nzones / 2;
    layout.map_region_offset =
        static_cast<std::uint64_t>(layout.middle_zone) * layout.zone_byte_span;
    return layout;
}

std::uint8_t boot_checksum(const std::uint8_t* boot_block) {
    std::uint32_t sum = 0;
    for (std::size_t index = 0; index < kBootBlockSize - 1; ++index) {
        sum = (sum & 0xFFu) + (sum >> 8) + boot_block[index];
    }
    return static_cast<std::uint8_t>(sum & 0xFFu);
}

std::uint8_t zone_checksum(const std::uint8_t* zone_block, std::uint32_t block_size) {
    if (zone_block == nullptr || block_size < 4) {
        return 0;
    }

    std::uint32_t v0 = 0;
    std::uint32_t v1 = 0;
    std::uint32_t v2 = 0;
    std::uint32_t v3 = 0;

    for (int rover = static_cast<int>(block_size) - 4; rover != 0; rover -= 4) {
        v0 += zone_block[rover + 0] + (v3 >> 8);
        v3 &= 0xFFu;
        v1 += zone_block[rover + 1] + (v0 >> 8);
        v0 &= 0xFFu;
        v2 += zone_block[rover + 2] + (v1 >> 8);
        v1 &= 0xFFu;
        v3 += zone_block[rover + 3] + (v2 >> 8);
        v2 &= 0xFFu;
    }

    v0 += v3 >> 8;
    v1 += zone_block[1] + (v0 >> 8);
    v2 += zone_block[2] + (v1 >> 8);
    v3 += zone_block[3] + (v2 >> 8);

    return static_cast<std::uint8_t>((v0 ^ v1 ^ v2 ^ v3) & 0xFFu);
}

std::optional<std::uint8_t> directory_checksum(const std::uint8_t* directory,
                                               std::size_t directory_size) {
    if (directory == nullptr || directory_size < kDirectoryHeaderSize + kDirectoryEntrySize) {
        return std::nullopt;
    }

    std::uint32_t check = 0;
    int last_entry_start = static_cast<int>(kDirectoryHeaderSize) -
                           static_cast<int>(kDirectoryEntrySize);
    int byte_index = 0;

    for (int guard = 0; guard < 10000; ++guard) {
        last_entry_start += static_cast<int>(kDirectoryEntrySize);
        if (last_entry_start < 0 ||
            static_cast<std::size_t>(last_entry_start) >= directory_size) {
            return std::nullopt;
        }

        const int whole_word_end = last_entry_start & ~3;
        while (byte_index < whole_word_end) {
            if (byte_index < 0 || static_cast<std::size_t>(byte_index + 4) > directory_size) {
                return std::nullopt;
            }
            const std::uint32_t word = read_le32(directory + byte_index);
            check = word ^ rotate_right_13(check);
            byte_index += 4;
        }

        if (directory[static_cast<std::size_t>(last_entry_start)] == 0) {
            break;
        }
    }

    if (byte_index != last_entry_start) {
        if (byte_index < 0 || byte_index > last_entry_start ||
            static_cast<std::size_t>(last_entry_start) > directory_size) {
            return std::nullopt;
        }
        for (; byte_index < last_entry_start; ++byte_index) {
            check = directory[static_cast<std::size_t>(byte_index)] ^
                    rotate_right_13(check);
        }
    }

    return static_cast<std::uint8_t>(
        (check ^ (check >> 8) ^ (check >> 16) ^ (check >> 24)) & 0xFFu);
}

std::uint32_t read_le16(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8);
}

std::uint32_t read_le24(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16);
}

std::uint32_t read_le32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::vector<Defect> detect_fragment_aliases(
    const std::vector<FragmentRecord>& fragments) {
    std::vector<Defect> defects;
    for (std::size_t first = 0; first < fragments.size(); ++first) {
        const FragmentRecord& left = fragments[first];
        if (!left.terminator_found || left.id < 3) {
            continue;
        }
        for (std::size_t second = first + 1; second < fragments.size(); ++second) {
            const FragmentRecord& right = fragments[second];
            if (!right.terminator_found || right.id < 3 || left.id == right.id) {
                continue;
            }
            if (intervals_overlap(left.physical_start,
                                  left.physical_end,
                                  right.physical_start,
                                  right.physical_end)) {
                Defect defect;
                defect.code = DefectCode::AllocationAlias;
                defect.severity = severity_for(defect.code);
                defect.code_name = defect_code_name(defect.code);
                defect.message =
                    "Fragments " + std::to_string(left.id) + " (zone " +
                    std::to_string(left.zone) + ") and " +
                    std::to_string(right.id) + " (zone " +
                    std::to_string(right.zone) +
                    ") overlap physical allocation range [" +
                    std::to_string(std::min(left.physical_start, right.physical_start)) +
                    ", " +
                    std::to_string(std::max(left.physical_end, right.physical_end)) + ")";
                defect.offset = std::min(left.physical_start, right.physical_start);
                defect.zone = left.zone;
                defect.fragment = left.id;
                defects.push_back(std::move(defect));
            }
        }
    }
    return defects;
}

AuditResult audit_image(const std::uint8_t* image,
                        std::size_t image_size,
                        const AuditOptions& options) {
    AuditResult result;

    if (image == nullptr || image_size < kBootBlockOffset + kBootBlockSize) {
        add_defect(result,
                   DefectCode::ImageTooShort,
                   "ADFS boot block at 0xC00 requires 512 bytes",
                   image_size);
        return result;
    }

    result.image_readable = true;
    const std::uint8_t* boot = image + kBootBlockOffset;
    result.boot_block_present = true;

    const std::uint8_t stored_boot_check = boot[kBootBlockSize - 1];
    const std::uint8_t calculated_boot_check = boot_checksum(boot);
    if (stored_boot_check != calculated_boot_check) {
        add_defect(result,
                   DefectCode::BootChecksumMismatch,
                   "Boot carry-fold checksum mismatch: stored=0x" +
                       std::to_string(stored_boot_check) + " calculated=0x" +
                       std::to_string(calculated_boot_check),
                   kBootBlockOffset + kBootBlockSize - 1);
    }

    const std::uint8_t* record_bytes = boot + kDiscRecordOffsetInBoot;
    DiscRecord& record = result.record;
    std::copy(record_bytes, record_bytes + kDiscRecordSize, record.raw.begin());
    record.log2_secsize = record_bytes[0];
    record.secspertrack = record_bytes[1];
    record.heads = record_bytes[2];
    record.density = record_bytes[3];
    record.idlen = record_bytes[4];
    record.log2_bpmb = record_bytes[5];
    record.skew = record_bytes[6];
    record.bootoption = record_bytes[7];
    record.lowsector = record_bytes[8];
    record.nzones = record_bytes[9];
    record.zone_spare = static_cast<std::uint16_t>(read_le16(record_bytes + 10));
    record.root = read_le32(record_bytes + 12);
    record.disc_size = read_le32(record_bytes + 16);
    record.disc_id = static_cast<std::uint16_t>(read_le16(record_bytes + 20));
    std::copy(record_bytes + 22, record_bytes + 32, record.disc_name.begin());
    record.disc_type = read_le32(record_bytes + 32);
    record.disc_size_high = read_le32(record_bytes + 36);
    record.log2_share_size = static_cast<std::uint8_t>(record_bytes[40] & 0x0F);
    record.flags_byte_41 = record_bytes[41];
    record.nzones_high = record_bytes[42];
    record.format_version = read_le32(record_bytes + 43);
    record.root_size = read_le32(record_bytes + 47);

    std::uint32_t effective_idlen = record.idlen;
    if (record.log2_secsize < 8 || record.log2_secsize > 12) {
        add_defect(result,
                   DefectCode::InvalidDiscRecord,
                   "log2secsize must be in [8,12], got " +
                       std::to_string(record.log2_secsize),
                   kBootBlockOffset + kDiscRecordOffsetInBoot + 0);
    }
    if (record.idlen < 1 || record.idlen > 24) {
        add_defect(result,
                   DefectCode::InvalidDiscRecord,
                   "idlen must be in [1,24], got " + std::to_string(record.idlen),
                   kBootBlockOffset + kDiscRecordOffsetInBoot + 4);
        effective_idlen = 12;
    }
    if (record.nzones == 0) {
        add_defect(result,
                   DefectCode::InvalidDiscRecord,
                   "nzones must be nonzero",
                   kBootBlockOffset + kDiscRecordOffsetInBoot + 9);
        return result;
    }
    const std::uint32_t declared_sector_bits =
        record.log2_secsize <= 12 ? (1u << record.log2_secsize) * 8u : 4096u;
    if (record.zone_spare > declared_sector_bits) {
        add_defect(result,
                   DefectCode::InvalidDiscRecord,
                   "zone_spare exceeds the zone map block bit count",
                   kBootBlockOffset + kDiscRecordOffsetInBoot + 10);
    }

    result.layout = make_layout(record);
    const Layout& layout = result.layout;

    for (std::uint32_t zone_index = 0; zone_index < record.nzones; ++zone_index) {
        const std::uint64_t block_offset =
            layout.map_region_offset +
            static_cast<std::uint64_t>(zone_index) * layout.sector_size;

        ZoneInfo zone;
        zone.index = zone_index;
        zone.image_offset = block_offset;
        zone.bit_limit = layout.zone_bit_capacity;

        if (block_offset > image_size ||
            layout.sector_size > image_size - block_offset) {
            add_defect(result,
                       DefectCode::MapBlockTruncated,
                       "Zone " + std::to_string(zone_index) + " map block is truncated",
                       block_offset,
                       zone_index);
            result.zones.push_back(std::move(zone));
            continue;
        }

        const std::uint8_t* block = image + block_offset;
        zone.stored_zone_check = block[0];
        zone.calculated_zone_check = zone_checksum(block, layout.sector_size);
        zone.zone_check_valid =
            zone.stored_zone_check == zone.calculated_zone_check;
        zone.free_link = static_cast<std::uint16_t>(read_le16(block + 1) & 0x7FFFu);
        zone.cross_check = block[3];

        if (!zone.zone_check_valid) {
            add_defect(result,
                       DefectCode::ZoneChecksumMismatch,
                       "Zone " + std::to_string(zone_index) +
                           " zone_check mismatch: stored=0x" +
                           std::to_string(zone.stored_zone_check) +
                           " calculated=0x" +
                           std::to_string(zone.calculated_zone_check),
                       block_offset,
                       zone_index);
        }

        const std::uint64_t zone_physical_base =
            static_cast<std::uint64_t>(zone_index) * layout.zone_byte_span;
        std::uint32_t bit_position = kZoneHeaderSize * 8;
        std::uint32_t fragment_sequence = 0;

        while (bit_position + effective_idlen <= zone.bit_limit &&
               fragment_sequence < layout.sector_size * 8u + 1u) {
            const std::uint32_t fragment_id =
                read_bits_lsb(block, layout.sector_size, bit_position, effective_idlen);
            const std::uint32_t search_start = bit_position + effective_idlen;
            const int terminator_bit = find_next_set_bit(
                block, layout.sector_size, search_start, zone.bit_limit);

            FragmentRecord fragment;
            fragment.zone = zone_index;
            fragment.sequence = fragment_sequence;
            fragment.id = fragment_id;
            fragment.start_bit = bit_position;
            fragment.classification = classify_fragment_id(fragment_id);
            fragment.physical_start =
                zone_physical_base +
                static_cast<std::uint64_t>(bit_position - kZoneHeaderSize * 8) *
                    layout.allocation_size;

            if (terminator_bit < 0) {
                fragment.terminator_bit = zone.bit_limit;
                fragment.span_bits = zone.bit_limit - bit_position;
                fragment.terminator_found = false;
                fragment.physical_end =
                    fragment.physical_start +
                    static_cast<std::uint64_t>(fragment.span_bits) *
                        layout.allocation_size;

                add_defect(result,
                           DefectCode::FragmentTerminatorMissing,
                           "Zone " + std::to_string(zone_index) + " fragment #" +
                               std::to_string(fragment_sequence) +
                               " (id=" + std::to_string(fragment_id) +
                               ") has no termination bit before bit " +
                               std::to_string(zone.bit_limit),
                           block_offset + (bit_position >> 3),
                           zone_index,
                           fragment_id);

                result.fragments.push_back(fragment);
                zone.fragments.push_back(fragment);
                break;
            }

            fragment.terminator_bit = static_cast<std::uint32_t>(terminator_bit);
            fragment.span_bits = fragment.terminator_bit + 1u - bit_position;
            fragment.terminator_found = true;
            fragment.physical_end =
                fragment.physical_start +
                static_cast<std::uint64_t>(fragment.span_bits) *
                    layout.allocation_size;

            result.fragments.push_back(fragment);
            zone.fragments.push_back(fragment);

            bit_position = fragment.terminator_bit + 1u;
            ++fragment_sequence;
        }

        if (zone.free_link != 0) {
            std::unordered_set<std::uint32_t> visited_targets;
            std::uint32_t target_bit = 8u + zone.free_link;
            const std::uint32_t chain_limit =
                std::min(options.max_free_chain_steps,
                         static_cast<std::uint32_t>(zone.fragments.size()) + 2u);

            for (std::uint32_t step = 0; step < chain_limit; ++step) {
                if (target_bit >= zone.bit_limit) {
                    add_defect(result,
                               DefectCode::FreeLinkOutOfBounds,
                               "Zone " + std::to_string(zone_index) +
                                   " free_link target bit " +
                                   std::to_string(target_bit) +
                                   " is outside [0," +
                                   std::to_string(zone.bit_limit) + ")",
                               block_offset + 1,
                               zone_index);
                    break;
                }

                const FragmentRecord* chain_node = nullptr;
                for (const FragmentRecord& fragment : zone.fragments) {
                    if (fragment.start_bit == target_bit) {
                        chain_node = &fragment;
                        break;
                    }
                }
                if (chain_node == nullptr) {
                    add_defect(result,
                               DefectCode::FreeLinkTargetInvalid,
                               "Zone " + std::to_string(zone_index) +
                                   " free_link target bit " +
                                   std::to_string(target_bit) +
                                   " is not a fragment start",
                               block_offset + (target_bit >> 3),
                               zone_index);
                    break;
                }

                if (!visited_targets.insert(target_bit).second) {
                    add_defect(result,
                               DefectCode::FreeLinkCycle,
                               "Zone " + std::to_string(zone_index) +
                                   " free_link chain cycles at bit " +
                                   std::to_string(target_bit),
                               block_offset + 1,
                               zone_index,
                               chain_node->id);
                    break;
                }

                const std::uint32_t next_delta = chain_node->id & 0x7FFFu;
                target_bit += next_delta;
            }

            if (visited_targets.size() >= chain_limit &&
                !result.has(DefectCode::FreeLinkCycle)) {
                add_defect(result,
                           DefectCode::FreeLinkChainTooLong,
                           "Zone " + std::to_string(zone_index) +
                               " free_link chain exceeded " +
                               std::to_string(chain_limit) + " steps",
                           block_offset + 1,
                           zone_index);
            }
        }

        result.zones.push_back(std::move(zone));
    }

    std::uint8_t cross_xor = 0;
    for (const ZoneInfo& zone : result.zones) {
        cross_xor ^= zone.cross_check;
    }
    if (record.nzones > 0 && cross_xor != kCrossCheckTarget) {
        add_defect(result,
                   DefectCode::CrossCheckMismatch,
                   "XOR of zone cross_check bytes is 0x" +
                       std::to_string(cross_xor) + ", expected 0xFF",
                   layout.map_region_offset + 3);
    }

    std::vector<Defect> fragment_aliases = detect_fragment_aliases(result.fragments);
    result.defects.insert(result.defects.end(),
                          std::make_move_iterator(fragment_aliases.begin()),
                          std::make_move_iterator(fragment_aliases.end()));

    if (options.follow_directories) {
        struct QueuedDirectory {
            std::uint64_t offset;
            std::string path;
        };
        struct DirectoryClaim {
            std::string path;
            std::uint32_t fragment_id;
            std::uint64_t start;
            std::uint64_t end;
        };

        std::vector<QueuedDirectory> queue;
        std::unordered_set<std::uint64_t> discovered;
        std::unordered_set<std::uint64_t> visited;
        std::vector<DirectoryClaim> claims;

        const std::uint32_t root_raw = record.root & 0xFFFFFFu;
        const ResolvedReference root_reference = resolve_reference(result, root_raw);
        if (!root_reference.has_fragment) {
            add_defect(result,
                       DefectCode::RootDirectoryUnresolved,
                       "Disc Record root indirect address 0x" +
                           std::to_string(root_raw) +
                           " does not identify a map fragment",
                       kBootBlockOffset + kDiscRecordOffsetInBoot + 12,
                       kUnknownIndex,
                       root_reference.fragment_id);
        } else if (root_reference.fragment_id == 1) {
            add_defect(result,
                       DefectCode::IndirectAddressBadFragment,
                       "Disc Record root references bad-block fragment " +
                           std::to_string(root_reference.fragment_id),
                       kBootBlockOffset + kDiscRecordOffsetInBoot + 12,
                       kUnknownIndex,
                       root_reference.fragment_id);
        } else if (!root_reference.offset_in_chain) {
            add_defect(result,
                       DefectCode::RootDirectoryUnresolved,
                       "Disc Record root sector offset is outside its fragment chain",
                       kBootBlockOffset + kDiscRecordOffsetInBoot + 12,
                       kUnknownIndex,
                       root_reference.fragment_id);
        } else {
            queue.push_back({root_reference.address, "$"});
            discovered.insert(root_reference.address);
        }

        while (!queue.empty() && result.directories.size() < options.max_directory_nodes) {
            const QueuedDirectory current = queue.front();
            queue.erase(queue.begin());
            if (visited.count(current.offset) != 0) {
                continue;
            }
            visited.insert(current.offset);

            if (!parse_directory_block(result, image, image_size,
                                         current.offset, current.path)) {
                continue;
            }

            DirectoryInfo& directory = result.directories.back();
            for (DirectoryEntryInfo& entry : directory.entries) {
                const ResolvedReference reference =
                    resolve_reference(result, entry.indirect_raw);
                entry.fragment_id = reference.fragment_id;
                entry.sector_offset =
                    (entry.indirect_raw & 0xFFu) != 0
                        ? (entry.indirect_raw & 0xFFu) - 1u
                        : 0;
                entry.resolved_address = reference.address;
                entry.address_resolved = reference.offset_in_chain;

                const std::string entry_path = current.path + "/" + entry.name;
                if (!reference.has_fragment) {
                    add_defect(result,
                               DefectCode::IndirectAddressUnallocated,
                               "Entry '" + entry.name +
                                   "' references unknown fragment " +
                                   std::to_string(reference.fragment_id),
                               current.offset + kDirectoryHeaderSize +
                                   static_cast<std::uint64_t>(entry.index) *
                                       kDirectoryEntrySize + 22,
                               kUnknownIndex,
                               reference.fragment_id,
                               entry_path);
                } else if (reference.fragment_id == 1) {
                    add_defect(result,
                               DefectCode::IndirectAddressBadFragment,
                               "Entry '" + entry.name +
                                   "' references bad-block fragment " +
                                   std::to_string(reference.fragment_id),
                               current.offset + kDirectoryHeaderSize +
                                   static_cast<std::uint64_t>(entry.index) *
                                       kDirectoryEntrySize + 22,
                               kUnknownIndex,
                               reference.fragment_id,
                               entry_path);
                } else if (reference.fragment_id == 0) {
                    add_defect(result,
                               DefectCode::IndirectAddressFreeFragment,
                               "Entry '" + entry.name +
                                   "' references free fragment 0",
                               current.offset + kDirectoryHeaderSize +
                                   static_cast<std::uint64_t>(entry.index) *
                                       kDirectoryEntrySize + 22,
                               kUnknownIndex,
                               0,
                               entry_path);
                } else if (!reference.offset_in_chain) {
                    add_defect(result,
                               DefectCode::IndirectAddressUnallocated,
                               "Entry '" + entry.name +
                                   "' sector offset is outside fragment chain " +
                                   std::to_string(reference.fragment_id),
                               current.offset + kDirectoryHeaderSize +
                                   static_cast<std::uint64_t>(entry.index) *
                                       kDirectoryEntrySize + 22,
                               kUnknownIndex,
                               reference.fragment_id,
                               entry_path);
                } else if (reference.fragment_id >= 3) {
                    claims.push_back({entry_path,
                                      reference.fragment_id,
                                      reference.chain_start,
                                      reference.chain_end});
                }

                if (entry.is_directory && reference.offset_in_chain) {
                    const std::uint64_t child_offset = reference.address;
                    const std::size_t entry_offset =
                        kDirectoryHeaderSize +
                        static_cast<std::size_t>(entry.index) * kDirectoryEntrySize;
                    if (visited.count(child_offset) != 0) {
                        add_defect(result,
                                   DefectCode::DirectoryCycle,
                                   "Directory entry '" + entry.name +
                                       "' points back to an already visited directory at 0x" +
                                       std::to_string(child_offset),
                                   current.offset + entry_offset,
                                   kUnknownIndex,
                                   reference.fragment_id,
                                   entry_path);
                    } else if (discovered.insert(child_offset).second) {
                        queue.push_back({child_offset, entry_path});
                    }
                }
            }
        }

        std::unordered_map<std::uint32_t, std::vector<DirectoryClaim>> claims_by_fragment;
        for (const DirectoryClaim& claim : claims) {
            claims_by_fragment[claim.fragment_id].push_back(claim);
        }
        for (const auto& [fragment_id, fragment_claims] : claims_by_fragment) {
            if (fragment_claims.size() < 2) {
                continue;
            }
            for (std::size_t index = 1; index < fragment_claims.size(); ++index) {
                const DirectoryClaim& first = fragment_claims.front();
                const DirectoryClaim& alias = fragment_claims[index];
                add_defect(result,
                           DefectCode::AllocationAlias,
                           "Fragment " + std::to_string(fragment_id) +
                               " is aliased by directory objects '" + first.path +
                               "' and '" + alias.path + "'",
                           first.start,
                           kUnknownIndex,
                           fragment_id,
                           alias.path);
            }
        }
    }

    return result;
}

AuditResult audit_image(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options) {
    return audit_image(image.data(), image.size(), options);
}

} // namespace adfs
