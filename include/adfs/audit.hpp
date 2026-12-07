#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace adfs {

inline constexpr std::size_t kBootBlockOffset = 0xC00;
inline constexpr std::size_t kBootBlockSize = 0x200;
inline constexpr std::size_t kDiscRecordOffsetInBoot = 0x1C0;
inline constexpr std::size_t kDiscRecordSize = 60;
inline constexpr std::size_t kZoneHeaderSize = 4;
inline constexpr std::size_t kDirectorySize = 2048;
inline constexpr std::size_t kDirectoryEntrySize = 26;
inline constexpr std::size_t kDirectoryHeaderSize = 5;
inline constexpr std::size_t kDirectoryTailSize = 41;
inline constexpr std::uint8_t kCrossCheckTarget = 0xFF;
inline constexpr std::uint32_t kUnknownIndex = 0xFFFFFFFFu;

enum class DefectCode {
    ImageTooShort,
    InvalidDiscRecord,
    BootChecksumMismatch,
    MapBlockTruncated,
    ZoneChecksumMismatch,
    CrossCheckMismatch,
    FreeLinkOutOfBounds,
    FreeLinkTargetInvalid,
    FreeLinkCycle,
    FreeLinkChainTooLong,
    FragmentTerminatorMissing,
    AllocationAlias,
    DirectoryTruncated,
    DirectoryMagicInvalid,
    DirectoryMagicMismatch,
    DirectorySequenceMismatch,
    DirectoryChecksumMismatch,
    DirectoryTailInvalid,
    FilenameIllegalSeparator,
    IndirectAddressUnallocated,
    IndirectAddressBadFragment,
    IndirectAddressFreeFragment,
    DirectoryCycle,
    RootDirectoryUnresolved
};

enum class Severity {
    Info,
    Low,
    Medium,
    High,
    Critical
};

enum class FragmentClass {
    Free,
    BadBlock,
    RootAndMap,
    Object,
    Unknown
};

struct Defect {
    DefectCode code = DefectCode::ImageTooShort;
    Severity severity = Severity::High;
    std::string code_name;
    std::string message;
    std::uint64_t offset = 0;
    std::uint32_t zone = kUnknownIndex;
    std::uint32_t fragment = kUnknownIndex;
    std::string path;
};

struct DiscRecord {
    std::array<std::uint8_t, kDiscRecordSize> raw{};
    std::uint8_t log2_secsize = 9;
    std::uint8_t secspertrack = 16;
    std::uint8_t heads = 2;
    std::uint8_t density = 2;
    std::uint8_t idlen = 12;
    std::uint8_t log2_bpmb = 9;
    std::uint8_t skew = 0;
    std::uint8_t bootoption = 0;
    std::uint8_t lowsector = 0;
    std::uint8_t nzones = 2;
    std::uint16_t zone_spare = 0;
    std::uint32_t root = 0;
    std::uint32_t disc_size = 0;
    std::uint16_t disc_id = 0;
    std::array<char, 10> disc_name{};
    std::uint32_t disc_type = 0;
    std::uint32_t disc_size_high = 0;
    std::uint8_t log2_share_size = 0;
    std::uint8_t flags_byte_41 = 0;
    std::uint8_t nzones_high = 0;
    std::uint32_t format_version = 0;
    std::uint32_t root_size = 0;
};

struct Layout {
    std::uint32_t sector_size = 512;
    std::uint32_t allocation_size = 512;
    std::uint32_t zone_bit_capacity = 4096;
    std::uint64_t zone_byte_span = 0;
    std::uint32_t middle_zone = 0;
    std::uint64_t map_region_offset = 0;
};

struct FragmentRecord {
    std::uint32_t zone = 0;
    std::uint32_t sequence = 0;
    std::uint32_t id = 0;
    std::uint32_t start_bit = 0;
    std::uint32_t terminator_bit = 0;
    std::uint32_t span_bits = 0;
    std::uint64_t physical_start = 0;
    std::uint64_t physical_end = 0;
    FragmentClass classification = FragmentClass::Unknown;
    bool terminator_found = false;
};

struct ZoneInfo {
    std::uint32_t index = 0;
    std::uint64_t image_offset = 0;
    std::uint8_t stored_zone_check = 0;
    std::uint8_t calculated_zone_check = 0;
    bool zone_check_valid = false;
    std::uint16_t free_link = 0;
    std::uint8_t cross_check = 0;
    std::uint32_t bit_limit = 0;
    std::vector<FragmentRecord> fragments;
};

struct DirectoryEntryInfo {
    std::uint32_t index = 0;
    std::string name;
    std::uint8_t attributes = 0;
    bool is_directory = false;
    std::uint32_t load_address = 0;
    std::uint32_t exec_address = 0;
    std::uint32_t length = 0;
    std::uint32_t indirect_raw = 0;
    std::uint32_t fragment_id = 0;
    std::uint32_t sector_offset = 0;
    std::uint64_t resolved_address = 0;
    bool address_resolved = false;
};

struct DirectoryInfo {
    std::uint64_t image_offset = 0;
    std::string path;
    std::uint8_t start_sequence = 0;
    std::string start_magic;
    std::uint8_t end_sequence = 0;
    std::string end_magic;
    std::uint8_t stored_checksum = 0;
    std::uint8_t calculated_checksum = 0;
    bool magic_matches = false;
    bool sequence_matches = false;
    bool checksum_valid = false;
    std::uint32_t parent_indirect = 0;
    std::string title;
    std::string directory_name;
    std::vector<DirectoryEntryInfo> entries;
};

struct AuditOptions {
    bool follow_directories = true;
    std::uint32_t max_directory_nodes = 256;
    std::uint32_t max_free_chain_steps = 4096;
};

struct AuditResult {
    bool image_readable = false;
    bool boot_block_present = false;
    DiscRecord record;
    Layout layout;
    std::vector<ZoneInfo> zones;
    std::vector<FragmentRecord> fragments;
    std::vector<DirectoryInfo> directories;
    std::vector<Defect> defects;

    bool has(DefectCode code) const;
    std::size_t count(DefectCode code) const;
    bool clean() const { return defects.empty(); }
};

const char* defect_code_name(DefectCode code);
const char* defect_message(DefectCode code);
Severity severity_for(DefectCode code);
const char* fragment_class_name(FragmentClass classification);
FragmentClass classify_fragment_id(std::uint32_t id);

Layout make_layout(const DiscRecord& record);

std::uint8_t boot_checksum(const std::uint8_t* boot_block);
std::uint8_t zone_checksum(const std::uint8_t* zone_block, std::uint32_t block_size);
std::optional<std::uint8_t> directory_checksum(const std::uint8_t* directory,
                                               std::size_t directory_size);
std::uint32_t read_le16(const std::uint8_t* bytes);
std::uint32_t read_le24(const std::uint8_t* bytes);
std::uint32_t read_le32(const std::uint8_t* bytes);

AuditResult audit_image(const std::uint8_t* image,
                        std::size_t image_size,
                        const AuditOptions& options = {});

AuditResult audit_image(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options = {});

std::vector<Defect> detect_fragment_aliases(const std::vector<FragmentRecord>& fragments);

} // namespace adfs
