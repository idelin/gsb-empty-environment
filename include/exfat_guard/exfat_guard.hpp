// exfat_guard.hpp - embeddable, mount-free static exFAT image detector.
//
// C++17, standard library only. The analyzer never mounts the image and never
// trusts on-disk lengths: every read is bounds checked and all cluster / sector
// arithmetic is overflow safe.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace exfat_guard {

enum class Severity : std::uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Critical = 3,
};

// Stable alert identifiers. New codes may be appended but never renumbered so
// embedders and test harnesses can rely on them.
enum class AlertCode : std::uint32_t {
    None = 0,
    ImageTooSmall,
    ImageReadFailed,
    BootSignatureInvalid,
    BootMagicInvalid,
    BootRegionTruncated,
    BootChecksumMismatch,
    BootChecksumPatternInvalid,
    BackupBootMismatch,
    BackupBootChecksumMismatch,
    BytesPerSectorShiftInvalid,
    SectorsPerClusterShiftInvalid,
    ClusterSizeTooLarge,
    NumberOfFatsInvalid,
    FatOffsetInvalid,
    FatLengthInvalid,
    FatRegionOutOfImage,
    FatRegionOverlapsBoot,
    FatHeapOverlap,
    ClusterHeapOffsetInvalid,
    ClusterCountInvalid,
    ClusterHeapOutOfImage,
    RootClusterInvalid,
    FatTableTruncated,
    FatClusterOutOfRange,
    FatBadMarker,
    FatChainLoop,
    CrossLinkedCluster,
    NoFatChainLengthOverflow,
    DirectoryReadFailed,
    DirectoryEntrySetTruncated,
    UnexpectedSecondaryEntry,
    SecondaryCountMismatch,
    NameLengthInvalid,
    FileNameCapacityConflict,
    EntrySetChecksumMismatch,
    DirectoryTreeCycle,
    DirectoryLimitReached,
    AllocationBitmapMissing,
    AllocationBitmapTooSmall,
    AllocationBitmapOverflow,
    AllocationBitmapConflict,
    ScanLimitReached,
};

const char* alert_code_name(AlertCode code);
const char* severity_name(Severity severity);
Severity default_severity(AlertCode code);

struct Alert {
    AlertCode code = AlertCode::None;
    Severity severity = Severity::Error;
    std::string code_name;   // stable snake_case identifier, e.g. FAT_CHAIN_LOOP
    std::string message;     // human readable, includes concrete values
    std::uint64_t offset = 0; // best-effort image byte offset of the evidence
    std::uint32_t cluster = 0; // related exFAT cluster number (0 = none)
    std::string path;        // related directory path, e.g. "/dir/file.txt"
};

// Parsed volume geometry, exposed so embedders can log / reuse it.
struct Geometry {
    std::uint8_t bytes_per_sector_shift = 0;
    std::uint8_t sectors_per_cluster_shift = 0;
    std::uint64_t bytes_per_sector = 0;   // 1 << BytesPerSectorShift
    std::uint64_t sectors_per_cluster = 0;  // 1 << SectorsPerClusterShift
    std::uint64_t cluster_size = 0;       // bytes per cluster
    std::uint32_t fat_offset_sectors = 0;
    std::uint32_t fat_length_sectors = 0;
    std::uint64_t fat_start = 0;
    std::uint64_t fat_size = 0;
    std::uint64_t fat_end = 0;
    std::uint32_t cluster_heap_offset_sectors = 0;
    std::uint64_t cluster_heap_start = 0;
    std::uint32_t cluster_count = 0;
    std::uint64_t cluster_heap_end = 0;
    std::uint32_t root_cluster = 0;
    std::uint8_t number_of_fats = 0;
    std::uint16_t volume_flags = 0;
    std::uint8_t percent_in_use = 0;
    // True only when shifts/ranges are inside the spec envelope and the deep
    // FAT/directory/bitmap analyses were attempted with safe bounds.
    bool geometry_usable = false;
};

struct ScanOptions {
    bool verify_boot_checksum = true;
    bool verify_backup_boot = true;
    bool analyze_fat_chains = true;
    bool analyze_directories = true;
    bool analyze_allocation_bitmap = true;
    // Safety caps against pathological metadata; a hit raises a *_LIMIT alert.
    std::uint32_t max_directory_clusters = 65536;
    std::uint32_t max_chain_clusters = 1'000'000;
    std::uint32_t max_directory_depth = 256;
};

struct ScanReport {
    std::vector<Alert> alerts;
    Geometry geometry;
    std::uint64_t image_size = 0;
    bool completed = false; // false only for an unrecoverable input failure

    bool clean() const { return alerts.empty(); }
    bool has(AlertCode code) const;
    std::size_t count(AlertCode code) const;
    std::vector<const Alert*> by_code(AlertCode code) const;
    std::vector<const Alert*> by_severity(Severity severity) const;
};

// Non-owning read-only byte view (C++17 replacement for std::span).
class ByteView {
public:
    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    const std::uint8_t& operator[](std::size_t index) const { return data_[index]; }

    ByteView subview(std::size_t offset, std::size_t count) const {
        return ByteView(data_ + offset, count);
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

inline ByteView make_byte_view(const std::vector<std::uint8_t>& bytes) {
    return ByteView(bytes.data(), bytes.size());
}

// Block-read interface for images that are not resident in memory (devices,
// streamed images). Implementations must return false on short / failed reads.
class IBlockReader {
public:
    virtual ~IBlockReader() = default;
    virtual std::uint64_t size() const = 0;
    virtual bool read_at(std::uint64_t offset, void* buffer, std::size_t size) = 0;
};

// Analyze an in-memory image. The view must stay valid for the duration of the
// call; the report owns all of its strings.
ScanReport scan_image(ByteView image, const ScanOptions& options = {});

// Analyze through a block reader.
ScanReport scan_reader(IBlockReader& reader, const ScanOptions& options = {});

// Convenience helper that reads a file into memory and scans it. Standard
// library only; an unreadable path yields an ImageReadFailed alert.
ScanReport scan_file(const std::string& path, const ScanOptions& options = {});

// Spec checksum primitives, exposed for tooling and independent builders.
// Boot checksum: byte-wise rotate-right-32 accumulator over 11 512-byte boot
// sectors, skipping byte indices 106, 107 (VolumeFlags) and 112
// (PercentInUse) of the first boot sector. Returns the UInt32 pattern repeated
// in the Boot Checksum Sector.
std::uint32_t exfat_boot_checksum(const std::uint8_t* region, std::size_t length);

// Directory entry-set checksum: byte-wise rotate-right-16 accumulator over the
// whole set, skipping global byte indices 2 and 3 (the SetChecksum field).
std::uint16_t exfat_entry_set_checksum(const std::uint8_t* entries, std::size_t set_bytes);

} // namespace exfat_guard
