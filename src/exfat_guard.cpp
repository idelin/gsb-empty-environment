#include "exfat_guard/exfat_guard.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace exfat_guard {

namespace {

constexpr std::size_t kSectorSize = 512;
constexpr std::size_t kBootRegionBytes = kSectorSize * 11;          // 5632
constexpr std::uint64_t kChecksumSectorOffset = kSectorSize * 11;  // 5632
constexpr std::uint64_t kBackupBootOffset = kSectorSize * 12;     // 6144
constexpr std::uint64_t kBackupRegionStart = kSectorSize * 12;     // 6144
constexpr std::uint64_t kBackupChecksumOffset = kSectorSize * 23;  // 11776
constexpr std::uint64_t kBootRegionEnd = kSectorSize * 24;         // 12288

constexpr std::size_t kEntrySize = 32;
constexpr std::uint32_t kFatEof = 0xFFFFFFFFu;
constexpr std::uint32_t kFatBadCluster = 0xFFFFFFF7u;
constexpr std::uint32_t kClusterFirst = 2;
constexpr std::uint64_t kMaxClusterBytes = 32ull * 1024ull * 1024ull;

std::string hex_u64(std::uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

std::string hex_u8(std::uint8_t value) {
    static const char* digits = "0123456789abcdef";
    return std::string("0x") + digits[value >> 4] + digits[value & 0x0F];
}

std::string hex_u16(std::uint16_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

std::uint16_t load_le16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t load_le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_le64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return value;
}

bool checked_mul(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) {
        return false;
    }
    result = a * b;
    return true;
}

bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& result) {
    if (a > std::numeric_limits<std::uint64_t>::max() - b) {
        return false;
    }
    result = a + b;
    return true;
}

void append_utf8(std::string& out, std::uint32_t codepoint) {
    if (codepoint < 0x80) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

// Decode a UTF-16LE name built from File Name entries (15 code units each).
std::string decode_name(const std::uint8_t* name_entries, std::uint32_t name_entry_count,
                        std::uint8_t name_length) {
    const std::uint32_t capacity = 15u * name_entry_count;
    const std::uint32_t count = std::min<std::uint32_t>(name_length, capacity);
    std::u16string units;
    units.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t entry = i / 15u;
        const std::size_t slot = i % 15u;
        const std::uint8_t* p = name_entries + entry * kEntrySize + 2 + slot * 2;
        units.push_back(static_cast<char16_t>(load_le16(p)));
    }
    // File names never contain NUL; drop zero padding left in name slots when
    // NameLength disagrees with the declared entry capacity.
    while (!units.empty() && units.back() == static_cast<char16_t>(0)) {
        units.pop_back();
    }

    std::string utf8;
    for (std::size_t i = 0; i < units.size(); ++i) {
        std::uint32_t cp = static_cast<std::uint32_t>(units[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units.size()) {
            const std::uint32_t low = static_cast<std::uint32_t>(units[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                ++i;
            } else {
                cp = 0xFFFD;
            }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        append_utf8(utf8, cp);
    }
    return utf8;
}

// Abstract read-only byte source so the same engine backs both ByteView and
// IBlockReader inputs.
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual std::uint64_t size() const = 0;
    virtual bool read(std::uint64_t offset, std::uint8_t* destination, std::size_t length) const = 0;
};

class SpanSource final : public ByteSource {
public:
    explicit SpanSource(ByteView view) : view_(view) {}
    std::uint64_t size() const override { return static_cast<std::uint64_t>(view_.size()); }
    bool read(std::uint64_t offset, std::uint8_t* destination, std::size_t length) const override {
        if (length == 0) {
            return true;
        }
        if (offset >= view_.size() || length > view_.size() - static_cast<std::size_t>(offset)) {
            return false;
        }
        std::memcpy(destination, view_.data() + static_cast<std::size_t>(offset), length);
        return true;
    }

private:
    ByteView view_;
};

class ReaderSource final : public ByteSource {
public:
    explicit ReaderSource(IBlockReader& reader) : reader_(reader) {}
    std::uint64_t size() const override { return reader_.size(); }
    bool read(std::uint64_t offset, std::uint8_t* destination, std::size_t length) const override {
        return reader_.read_at(offset, destination, length);
    }

private:
    IBlockReader& reader_;
};

struct DirRef {
    std::uint32_t cluster = 0;
    std::string path;
    std::uint64_t entry_offset = 0;
    bool no_fat_chain = false;
    std::uint64_t data_length = 0;
};

class Engine {
public:
    Engine(const ByteSource& source, const ScanOptions& options)
        : source_(source), options_(options) {}

    ScanReport run() {
        report_.image_size = source_.size();

        if (source_.size() < kSectorSize) {
            add(AlertCode::ImageTooSmall,
                "image is " + std::to_string(source_.size()) +
                    " bytes; the exFAT main boot sector requires at least 512 bytes");
            report_.completed = true;
            return finish();
        }

        if (!source_.read(0, boot_.data(), kSectorSize)) {
            add(AlertCode::ImageReadFailed, "failed to read the 512-byte main boot sector");
            report_.completed = false;
            return finish();
        }

        parse_boot_sector();
        if (options_.verify_boot_checksum) {
            check_main_boot_checksum();
        }
        if (options_.verify_backup_boot) {
            check_backup_boot();
        }
        validate_geometry();

        if (geometry_.geometry_usable &&
            (options_.analyze_directories || options_.analyze_fat_chains ||
             options_.analyze_allocation_bitmap)) {
            load_fat();
        }

        if (options_.analyze_directories && fat_loaded_ &&
            geometry_.root_cluster >= kClusterFirst &&
            static_cast<std::uint64_t>(geometry_.root_cluster) <=
                static_cast<std::uint64_t>(geometry_.cluster_count) + 1) {
            std::vector<std::uint32_t> ancestors{geometry_.root_cluster};
            DirRef root_ref{geometry_.root_cluster, "/", 0, false, 0};
            parse_directory(root_ref, ancestors, 0);
            root_scan_completed_ = true;
        }

        if (options_.analyze_allocation_bitmap && options_.analyze_directories &&
            geometry_.geometry_usable && root_scan_completed_) {
            analyze_bitmap();
        }

        report_.completed = true;
        return finish();
    }

private:
    const ByteSource& source_;
    ScanOptions options_;
    ScanReport report_;
    Geometry geometry_;
    std::array<std::uint8_t, kSectorSize> boot_{};
    std::vector<std::uint8_t> fat_;
    bool fat_loaded_ = false;
    std::unordered_map<std::uint32_t, std::string> cluster_owner_;
    std::uint32_t directory_clusters_seen_ = 0;
    bool root_scan_completed_ = false;
    bool bitmap_seen_ = false;
    std::uint32_t bitmap_cluster_ = 0;
    std::uint64_t bitmap_data_length_ = 0;
    std::uint64_t bitmap_entry_offset_ = 0;

    void add(AlertCode code, std::string message, std::uint64_t offset = 0,
             std::uint32_t cluster = 0, std::string path = {}) {
        Alert alert;
        alert.code = code;
        alert.severity = default_severity(code);
        alert.code_name = alert_code_name(code);
        alert.message = std::move(message);
        alert.offset = offset;
        alert.cluster = cluster;
        alert.path = std::move(path);
        report_.alerts.push_back(std::move(alert));
    }

    ScanReport finish() {
        std::sort(report_.alerts.begin(), report_.alerts.end(),
                  [](const Alert& a, const Alert& b) {
                      if (a.offset != b.offset) {
                          return a.offset < b.offset;
                      }
                      return static_cast<std::uint32_t>(a.code) <
                             static_cast<std::uint32_t>(b.code);
                  });
        report_.geometry = geometry_;
        return std::move(report_);
    }

    std::uint64_t cluster_heap_offset(std::uint32_t cluster) const {
        return geometry_.cluster_heap_start +
               static_cast<std::uint64_t>(cluster - kClusterFirst) * geometry_.cluster_size;
    }

    void parse_boot_sector() {
        static const char kFileSystemName[8] = {'E', 'X', 'F', 'A', 'T', ' ', ' ', ' '};
        if (std::memcmp(boot_.data() + 0x03, kFileSystemName, 8) != 0) {
            add(AlertCode::BootSignatureInvalid,
                "FileSystemName at offset 0x03 is not the required 'EXFAT   ' signature", 0x03);
        }
        if (boot_[0x1FE] != 0x55 || boot_[0x1FF] != 0xAA) {
            add(AlertCode::BootMagicInvalid,
                "boot signature at offset 0x1FE is not 0x55AA (found " +
                    hex_u8(boot_[0x1FE]) + " " + hex_u8(boot_[0x1FF]) + ")", 0x1FE);
        }

        geometry_.volume_flags = load_le16(boot_.data() + 0x6A);
        geometry_.bytes_per_sector_shift = boot_[0x6C];
        geometry_.sectors_per_cluster_shift = boot_[0x6D];
        geometry_.number_of_fats = boot_[0x6E];
        geometry_.percent_in_use = boot_[0x70];
        geometry_.fat_offset_sectors = load_le32(boot_.data() + 0x50);
        geometry_.fat_length_sectors = load_le32(boot_.data() + 0x54);
        geometry_.cluster_heap_offset_sectors = load_le32(boot_.data() + 0x58);
        geometry_.cluster_count = load_le32(boot_.data() + 0x5C);
        geometry_.root_cluster = load_le32(boot_.data() + 0x60);

        if (geometry_.bytes_per_sector_shift < 9 || geometry_.bytes_per_sector_shift > 12) {
            add(AlertCode::BytesPerSectorShiftInvalid,
                "BytesPerSectorShift=" + std::to_string(geometry_.bytes_per_sector_shift) +
                    " is outside the spec range 9..12 (512..4096 bytes per sector)", 0x6C);
        }
        if (geometry_.number_of_fats != 1 && geometry_.number_of_fats != 2) {
            add(AlertCode::NumberOfFatsInvalid,
                "NumberOfFats=" + std::to_string(geometry_.number_of_fats) +
                    " must be 1 or 2", 0x6E);
        }
    }

    void verify_checksum_pattern(std::uint64_t sector_offset, const std::uint8_t* sector,
                                 std::uint32_t expected_checksum, AlertCode mismatch_code,
                                 AlertCode pattern_code, const char* region_name) {
        const std::uint32_t stored = load_le32(sector);
        if (stored != expected_checksum) {
            add(mismatch_code,
                std::string(region_name) + " checksum sector at " + hex_u64(sector_offset) +
                    " stores " + hex_u64(stored) + " but the computed region checksum is " +
                    hex_u64(expected_checksum),
                sector_offset);
        }
        for (std::size_t i = 1; i < kSectorSize / 4; ++i) {
            if (load_le32(sector + i * 4) != stored) {
                add(pattern_code,
                    std::string(region_name) + " checksum sector is not a repeated 4-byte "
                                                 "checksum pattern; word at +" +
                        std::to_string(i * 4) + " differs from the first word",
                    sector_offset + i * 4);
                break;
            }
        }
    }

    void check_main_boot_checksum() {
        if (source_.size() < kChecksumSectorOffset + kSectorSize) {
            add(AlertCode::BootRegionTruncated,
                "image is smaller than 6144 bytes; the boot checksum sector at sector 11 "
                "cannot be read",
                kChecksumSectorOffset);
            return;
        }
        std::vector<std::uint8_t> region(kBootRegionBytes);
        if (!source_.read(0, region.data(), region.size())) {
            add(AlertCode::ImageReadFailed, "failed to read the first 11 boot sectors");
            return;
        }
        const std::uint32_t computed = exfat_boot_checksum(region.data(), region.size());
        std::array<std::uint8_t, kSectorSize> checksum_sector{};
        if (!source_.read(kChecksumSectorOffset, checksum_sector.data(), kSectorSize)) {
            add(AlertCode::BootRegionTruncated, "failed to read the main boot checksum sector",
                kChecksumSectorOffset);
            return;
        }
        verify_checksum_pattern(kChecksumSectorOffset, checksum_sector.data(), computed,
                                AlertCode::BootChecksumMismatch,
                                AlertCode::BootChecksumPatternInvalid, "main boot region");
    }

    void check_backup_boot() {
        if (source_.size() < kBackupChecksumOffset + kSectorSize) {
            return; // Backup boot region is optional to inspect on truncated inputs.
        }
        std::array<std::uint8_t, kSectorSize> backup_boot{};
        if (source_.read(kBackupBootOffset, backup_boot.data(), kSectorSize) &&
            std::memcmp(boot_.data(), backup_boot.data(), kSectorSize) != 0) {
            add(AlertCode::BackupBootMismatch,
                "backup boot sector at sector 12 (" + hex_u64(kBackupBootOffset) +
                    ") is not byte-identical to the main boot sector at sector 0",
                kBackupBootOffset);
        }

        std::vector<std::uint8_t> region(kBootRegionBytes);
        if (!source_.read(kBackupRegionStart, region.data(), region.size())) {
            return;
        }
        const std::uint32_t computed = exfat_boot_checksum(region.data(), region.size());
        std::array<std::uint8_t, kSectorSize> checksum_sector{};
        if (!source_.read(kBackupChecksumOffset, checksum_sector.data(), kSectorSize)) {
            return;
        }
        verify_checksum_pattern(kBackupChecksumOffset, checksum_sector.data(), computed,
                                 AlertCode::BackupBootChecksumMismatch,
                                 AlertCode::BootChecksumPatternInvalid, "backup boot region");
    }

    void validate_geometry() {
        bool usable = true;
        const std::uint8_t bps_shift = geometry_.bytes_per_sector_shift;
        geometry_.bytes_per_sector =
            (bps_shift <= 63) ? (std::uint64_t(1) << bps_shift)
                              : std::numeric_limits<std::uint64_t>::max();

        const int cluster_shift_sum =
            static_cast<int>(geometry_.bytes_per_sector_shift) +
            static_cast<int>(geometry_.sectors_per_cluster_shift);
        if (geometry_.sectors_per_cluster_shift <= 63) {
            geometry_.sectors_per_cluster =
                std::uint64_t(1) << geometry_.sectors_per_cluster_shift;
        }
        std::uint64_t cluster_size = 0;
        bool cluster_size_known = false;
        if (cluster_shift_sum >= 0 && cluster_shift_sum <= 63) {
            cluster_size = std::uint64_t(1) << cluster_shift_sum;
            cluster_size_known = true;
        }
        geometry_.cluster_size = cluster_size;

        if (geometry_.bytes_per_sector_shift < 9 || geometry_.bytes_per_sector_shift > 12) {
            usable = false;
        }
        if (!cluster_size_known || cluster_shift_sum > 25 || cluster_size > kMaxClusterBytes) {
            add(AlertCode::ClusterSizeTooLarge,
                "BytesPerSectorShift=" + std::to_string(geometry_.bytes_per_sector_shift) +
                    " plus SectorsPerClusterShift=" +
                    std::to_string(geometry_.sectors_per_cluster_shift) + " gives shift sum " +
                    std::to_string(cluster_shift_sum) +
                    "; the exFAT limit is 25 (cluster size <= 32 MiB)",
                0x6D);
            usable = false;
        }

        if (geometry_.fat_length_sectors == 0) {
            add(AlertCode::FatLengthInvalid, "FatLength is 0", 0x54);
            usable = false;
        }

        std::uint64_t fat_start = 0;
        std::uint64_t fat_size = 0;
        std::uint64_t fat_end = 0;
        if (!checked_mul(geometry_.bytes_per_sector, geometry_.fat_offset_sectors, fat_start) ||
            !checked_mul(geometry_.bytes_per_sector, geometry_.fat_length_sectors, fat_size) ||
            !checked_add(fat_start, fat_size, fat_end)) {
            add(AlertCode::FatOffsetInvalid,
                "FatOffset/FatLength sector arithmetic overflows", 0x50);
            usable = false;
        } else {
            geometry_.fat_start = fat_start;
            geometry_.fat_size = fat_size;
            geometry_.fat_end = fat_end;
            if (fat_end > source_.size()) {
                add(AlertCode::FatRegionOutOfImage,
                    "FAT region [" + hex_u64(fat_start) + ", " + hex_u64(fat_end) +
                        ") (FatOffset=" + std::to_string(geometry_.fat_offset_sectors) +
                        ", FatLength=" + std::to_string(geometry_.fat_length_sectors) +
                        " sectors) exceeds image size " + std::to_string(source_.size()),
                    fat_start);
                usable = false;
            }
            if (fat_start < kBootRegionEnd && fat_end > 0) {
                add(AlertCode::FatRegionOverlapsBoot,
                    "FAT region starts at " + hex_u64(fat_start) + " and overlaps the 24-sector "
                    "boot region ending at " + hex_u64(kBootRegionEnd),
                    fat_start);
            }
        }

        std::uint64_t heap_start = 0;
        if (!checked_mul(geometry_.bytes_per_sector,
                         geometry_.cluster_heap_offset_sectors, heap_start)) {
            add(AlertCode::ClusterHeapOffsetInvalid,
                "ClusterHeapOffset sector arithmetic overflows", 0x58);
            usable = false;
        } else {
            geometry_.cluster_heap_start = heap_start;
            if (heap_start >= source_.size()) {
                add(AlertCode::ClusterHeapOffsetInvalid,
                    "ClusterHeapOffset=" +
                        std::to_string(geometry_.cluster_heap_offset_sectors) +
                        " sectors resolves to " + hex_u64(heap_start) +
                        ", beyond the image size " + std::to_string(source_.size()),
                    heap_start);
                usable = false;
            }
        }

        std::uint64_t heap_capacity = 0;
        std::uint64_t heap_end = 0;
        if (geometry_.cluster_count == 0) {
            add(AlertCode::ClusterCountInvalid, "ClusterCount is 0", 0x5C);
            usable = false;
        }
        if (cluster_size_known &&
            checked_mul(cluster_size, geometry_.cluster_count, heap_capacity) &&
            checked_add(heap_start, heap_capacity, heap_end)) {
            geometry_.cluster_heap_end = heap_end;
            if (heap_end > source_.size()) {
                add(AlertCode::ClusterHeapOutOfImage,
                    "cluster heap [" + hex_u64(heap_start) + ", " + hex_u64(heap_end) +
                        ") (ClusterCount=" + std::to_string(geometry_.cluster_count) +
                        ", clusterSize=" + std::to_string(cluster_size) +
                        ") exceeds image size " + std::to_string(source_.size()),
                    heap_start);
                usable = false;
            }
        } else {
            usable = false;
        }

        if (geometry_.fat_end > geometry_.fat_start && heap_end > heap_start &&
            geometry_.fat_start < heap_end && heap_start < geometry_.fat_end) {
            add(AlertCode::FatHeapOverlap,
                "FAT region [" + hex_u64(geometry_.fat_start) + ", " +
                    hex_u64(geometry_.fat_end) + ") overlaps cluster heap [" +
                    hex_u64(heap_start) + ", " + hex_u64(heap_end) +
                    "); FatOffset=" + std::to_string(geometry_.fat_offset_sectors) +
                    ", FatLength=" + std::to_string(geometry_.fat_length_sectors) +
                    ", ClusterHeapOffset=" +
                    std::to_string(geometry_.cluster_heap_offset_sectors),
                std::max(geometry_.fat_start, heap_start));
        }

        const std::uint64_t max_valid_cluster =
            static_cast<std::uint64_t>(geometry_.cluster_count) + 1;
        if (static_cast<std::uint64_t>(geometry_.root_cluster) < kClusterFirst ||
            static_cast<std::uint64_t>(geometry_.root_cluster) > max_valid_cluster) {
            add(AlertCode::RootClusterInvalid,
                "FirstClusterOfRootDirectory=" + std::to_string(geometry_.root_cluster) +
                    " is outside the valid cluster range [2, " +
                    std::to_string(max_valid_cluster) + "]",
                0x60, geometry_.root_cluster);
        }

        geometry_.geometry_usable = usable;
    }

    void load_fat() {
        if (geometry_.fat_size == 0 || geometry_.fat_end > source_.size()) {
            return;
        }
        // Only the entries covering clusters 0..ClusterCount+1 can be referenced,
        // so load that prefix instead of trusting FatLength.
        const std::uint64_t needed_bytes =
            (static_cast<std::uint64_t>(geometry_.cluster_count) + 2) * 4u;
        const std::uint64_t load_bytes = std::min(geometry_.fat_size, needed_bytes);
        fat_.resize(static_cast<std::size_t>(load_bytes));
        if (!source_.read(geometry_.fat_start, fat_.data(), fat_.size())) {
            add(AlertCode::FatTableTruncated, "failed to read the FAT region prefix",
                geometry_.fat_start);
            fat_.clear();
            return;
        }
        fat_loaded_ = true;
    }

    bool fat_entry(std::uint32_t cluster, std::uint32_t& value) const {
        const std::size_t offset = static_cast<std::size_t>(cluster) * 4u;
        if (offset + 4 > fat_.size()) {
            return false;
        }
        value = load_le32(fat_.data() + offset);
        return true;
    }

    void claim_cluster(std::uint32_t cluster, const std::string& owner,
                       std::uint64_t evidence_offset) {
        auto it = cluster_owner_.find(cluster);
        if (it != cluster_owner_.end() && it->second != owner) {
            add(AlertCode::CrossLinkedCluster,
                "physical cluster " + std::to_string(cluster) + " is shared by '" + owner +
                    "' and '" + it->second + "' (cross-linked chain)",
                cluster_heap_offset(cluster), cluster, owner);
            (void)evidence_offset;
        } else {
            cluster_owner_[cluster] = owner;
        }
    }

    // Walk a FAT chain with per-chain loop detection, cluster range checks and
    // global cross-link accounting. Returns the visited clusters.
    std::vector<std::uint32_t> walk_fat_chain(std::uint32_t start, const std::string& owner) {
        std::vector<std::uint32_t> clusters;
        std::unordered_set<std::uint32_t> seen;
        std::uint32_t current = start;
        const std::uint64_t max_valid =
            static_cast<std::uint64_t>(geometry_.cluster_count) + 1;

        for (std::uint32_t step = 0; step < options_.max_chain_clusters; ++step) {
            if (static_cast<std::uint64_t>(current) < kClusterFirst ||
                static_cast<std::uint64_t>(current) > max_valid) {
                add(AlertCode::FatClusterOutOfRange,
                    "FAT chain of '" + owner + "' references illegal cluster " +
                        std::to_string(current) + " (valid range [2, " +
                        std::to_string(max_valid) + "])",
                    geometry_.fat_start + static_cast<std::uint64_t>(current) * 4u, current,
                    owner);
                return clusters;
            }
            if (!seen.insert(current).second) {
                add(AlertCode::FatChainLoop,
                    "FAT chain of '" + owner + "' contains a loop at cluster " +
                        std::to_string(current) + "; chain never reaches an end marker",
                    cluster_heap_offset(current), current, owner);
                return clusters;
            }
            claim_cluster(current, owner, 0);
            clusters.push_back(current);

            std::uint32_t next = 0;
            if (!fat_entry(current, next)) {
                add(AlertCode::FatTableTruncated,
                    "FAT entry for cluster " + std::to_string(current) +
                        " is not present in the readable FAT prefix",
                    geometry_.fat_start + static_cast<std::uint64_t>(current) * 4u, current,
                    owner);
                return clusters;
            }
            if (next == kFatEof || next >= 0xFFFFFFF8u) {
                return clusters; // end-of-chain marker
            }
            if (next == kFatBadCluster) {
                add(AlertCode::FatBadMarker,
                    "FAT chain of '" + owner + "' hits the bad-cluster marker 0xFFFFFFF7 at "
                    "cluster " + std::to_string(current),
                    geometry_.fat_start + static_cast<std::uint64_t>(current) * 4u, current,
                    owner);
                return clusters;
            }
            current = next;
        }

        add(AlertCode::ScanLimitReached,
            "FAT chain of '" + owner + "' exceeded the safety limit of " +
                std::to_string(options_.max_chain_clusters) + " steps without terminating",
            0, start, owner);
        return clusters;
    }

    // Validate and claim a NoFatChain contiguous extent. Returns its clusters
    // on success (empty for a zero-length extent).
    std::vector<std::uint32_t> claim_contiguous_extent(std::uint32_t first_cluster,
                                                        std::uint64_t data_length,
                                                        const std::string& owner,
                                                        std::uint64_t evidence_offset,
                                                        AlertCode overflow_code) {
        if (data_length == 0 && first_cluster == 0) {
            return {};
        }
        const std::uint64_t max_valid =
            static_cast<std::uint64_t>(geometry_.cluster_count) + 1;
        if (static_cast<std::uint64_t>(first_cluster) < kClusterFirst ||
            static_cast<std::uint64_t>(first_cluster) > max_valid) {
            add(AlertCode::FatClusterOutOfRange,
                "contiguous extent of '" + owner + "' starts at illegal cluster " +
                    std::to_string(first_cluster) + " (valid range [2, " +
                    std::to_string(max_valid) + "])",
                evidence_offset, first_cluster, owner);
            return {};
        }
        const std::uint64_t base =
            static_cast<std::uint64_t>(first_cluster - kClusterFirst) * geometry_.cluster_size;
        const std::uint64_t heap_capacity =
            geometry_.cluster_heap_end - geometry_.cluster_heap_start;
        std::uint64_t span_end = 0;
        if (!checked_add(base, data_length, span_end) || span_end > heap_capacity) {
            add(overflow_code,
                "contiguous (NoFatChain) allocation of '" + owner +
                    "' declares DataLength=" + std::to_string(data_length) +
                    " at FirstCluster=" + std::to_string(first_cluster) +
                    "; extent starting at heap offset " + hex_u64(base) +
                    " exceeds cluster heap capacity " + std::to_string(heap_capacity) +
                    " bytes",
                evidence_offset, first_cluster, owner);
            return {};
        }
        const std::uint64_t needed_clusters =
            (data_length + geometry_.cluster_size - 1) / geometry_.cluster_size;
        std::vector<std::uint32_t> clusters;
        clusters.reserve(static_cast<std::size_t>(needed_clusters));
        for (std::uint64_t k = 0; k < needed_clusters; ++k) {
            const std::uint32_t cluster = first_cluster + static_cast<std::uint32_t>(k);
            claim_cluster(cluster, owner, evidence_offset);
            clusters.push_back(cluster);
        }
        return clusters;
    }

    std::vector<std::uint32_t> resolve_chain(const DirRef& ref) {
        if (ref.data_length == 0 && ref.cluster == 0) {
            return {};
        }
        if (ref.no_fat_chain) {
            return claim_contiguous_extent(ref.cluster, ref.data_length, ref.path,
                                           ref.entry_offset + 0x1C,
                                           AlertCode::NoFatChainLengthOverflow);
        }
        return walk_fat_chain(ref.cluster, ref.path);
    }

    void parse_file_set(const std::uint8_t* set_bytes, std::size_t set_size,
                        std::uint64_t set_offset, const std::string& parent_path,
                        std::vector<DirRef>& subdirectories) {
        const std::uint8_t secondary_count = set_bytes[1];
        const std::uint8_t* stream = set_bytes + kEntrySize;

        if (secondary_count < 1) {
            add(AlertCode::SecondaryCountMismatch,
                "File entry set at " + hex_u64(set_offset) + " in '" + parent_path +
                    "' has SecondaryCount=0; it must be at least 1 (Stream Extension)",
                set_offset, 0, parent_path);
        } else if (stream[0] != 0xC0) {
            add(AlertCode::SecondaryCountMismatch,
                "File entry set at " + hex_u64(set_offset) + " in '" + parent_path +
                    "' is followed by entry type " + hex_u8(stream[0]) +
                    " but the first secondary entry must be 0xC0 Stream Extension",
                set_offset + kEntrySize, 0, parent_path);
        }

        const std::uint32_t name_entries_declared =
            secondary_count >= 1 ? static_cast<std::uint32_t>(secondary_count) - 1u : 0;
        for (std::uint32_t index = 2; index <= secondary_count; ++index) {
            const std::uint8_t* entry = set_bytes + static_cast<std::size_t>(index) * kEntrySize;
            if (entry[0] != 0xC1) {
                add(AlertCode::SecondaryCountMismatch,
                    "File entry set at " + hex_u64(set_offset) + " in '" + parent_path +
                        "' declares SecondaryCount=" + std::to_string(secondary_count) +
                        " but secondary entry #" + std::to_string(index) + " has type " +
                        hex_u8(entry[0]) + " instead of 0xC1 File Name",
                    set_offset + static_cast<std::uint64_t>(index) * kEntrySize, 0,
                    parent_path);
            }
        }

        const std::uint16_t stored_checksum = load_le16(set_bytes + 2);
        const std::uint16_t computed_checksum =
            exfat_entry_set_checksum(set_bytes, set_size);
        if (stored_checksum != computed_checksum) {
            add(AlertCode::EntrySetChecksumMismatch,
                "EntrySetChecksum at " + hex_u64(set_offset + 2) + " is " +
                    hex_u16(stored_checksum) + " but the computed checksum is " +
                    hex_u16(computed_checksum),
                set_offset, 0, parent_path);
        }

        // With SecondaryCount == 0 there is no Stream Extension entry, so none
        // of the stream fields below exist; the structural alert is enough.
        if (secondary_count < 1) {
            return;
        }

        const std::uint8_t stream_flags = stream[1];
        const std::uint8_t name_length = stream[3];
        const std::uint64_t data_length = load_le64(stream + 0x14);
        const std::uint32_t first_cluster = load_le32(stream + 0x1C);
        const std::uint16_t attributes = load_le16(set_bytes + 4);
        const bool is_directory = (attributes & 0x0010u) != 0;

        const std::string name =
            decode_name(set_bytes + 2 * kEntrySize, name_entries_declared, name_length);
        const std::string full_path =
            (parent_path == "/" ? std::string("/") : parent_path + "/") + name;

        if (name_length > 255) {
            add(AlertCode::NameLengthInvalid,
                "NameLength=" + std::to_string(name_length) + " exceeds the maximum 255 UTF-16 "
                "code units for '" + full_path + "'",
                set_offset + kEntrySize + 3, first_cluster, full_path);
        }
        const std::uint32_t name_capacity = 15u * name_entries_declared;
        if (name_length > name_capacity) {
            add(AlertCode::FileNameCapacityConflict,
                "NameLength=" + std::to_string(name_length) + " for '" + full_path +
                    "' exceeds the capacity " + std::to_string(name_capacity) +
                    " of the " + std::to_string(name_entries_declared) +
                    " File Name entry/entries (15 UTF-16 units each)",
                set_offset + kEntrySize + 3, first_cluster, full_path);
        }
        if (name_length == 0) {
            add(AlertCode::NameLengthInvalid, "file '" + full_path + "' has NameLength 0",
                set_offset + kEntrySize + 3, first_cluster, full_path);
        }

        const bool no_fat_chain = (stream_flags & 0x01u) != 0;
        if (is_directory) {
            subdirectories.push_back(
                DirRef{first_cluster, full_path, set_offset, no_fat_chain, data_length});
        } else {
            DirRef file_ref{first_cluster, full_path, set_offset, no_fat_chain, data_length};
            resolve_chain(file_ref);
        }
    }

    void parse_special_entry(const std::uint8_t* entry, std::uint64_t entry_offset,
                             const char* owner, AlertCode overflow_code) {
        const std::uint32_t first_cluster = load_le32(entry + 0x14);
        const std::uint64_t data_length = load_le64(entry + 0x18);
        claim_contiguous_extent(first_cluster, data_length, owner, entry_offset + 0x14,
                                overflow_code);
        if (std::strcmp(owner, "<allocation-bitmap>") == 0) {
            bitmap_seen_ = true;
            bitmap_cluster_ = first_cluster;
            bitmap_data_length_ = data_length;
            bitmap_entry_offset_ = entry_offset;
        }
    }

    void parse_directory(const DirRef& directory_ref,
                         std::vector<std::uint32_t>& ancestors, std::uint32_t depth) {
        const std::uint32_t directory_cluster = directory_ref.cluster;
        const std::string& path = directory_ref.path;
        if (depth > options_.max_directory_depth) {
            add(AlertCode::DirectoryLimitReached,
                "directory tree depth under '" + path + "' exceeded the safety limit " +
                    std::to_string(options_.max_directory_depth),
                directory_ref.entry_offset, directory_cluster, path);
            return;
        }

        std::vector<std::uint32_t> clusters = resolve_chain(directory_ref);
        if (clusters.empty()) {
            return; // Chain problems were already reported.
        }
        directory_clusters_seen_ += static_cast<std::uint32_t>(clusters.size());
        if (directory_clusters_seen_ > options_.max_directory_clusters) {
            add(AlertCode::DirectoryLimitReached,
                "total directory cluster count exceeded the safety limit " +
                    std::to_string(options_.max_directory_clusters),
                directory_ref.entry_offset, directory_cluster, path);
            return;
        }

        std::vector<std::uint8_t> directory_bytes;
        std::vector<std::uint32_t> loaded_segments;
        directory_bytes.reserve(clusters.size() * static_cast<std::size_t>(geometry_.cluster_size));
        for (std::uint32_t cluster : clusters) {
            const std::size_t cluster_bytes = static_cast<std::size_t>(geometry_.cluster_size);
            const std::size_t old_size = directory_bytes.size();
            directory_bytes.resize(old_size + cluster_bytes);
            if (!source_.read(cluster_heap_offset(cluster), directory_bytes.data() + old_size,
                              cluster_bytes)) {
                add(AlertCode::DirectoryReadFailed,
                    "failed to read directory cluster " + std::to_string(cluster) +
                    " of '" + path + "'",
                    cluster_heap_offset(cluster), cluster, path);
                directory_bytes.resize(old_size);
                continue;
            }
            loaded_segments.push_back(cluster);
        }

        const std::size_t cluster_bytes = static_cast<std::size_t>(geometry_.cluster_size);
        auto absolute_offset = [&](std::size_t position) -> std::uint64_t {
            const std::size_t segment = position / cluster_bytes;
            const std::size_t within = position % cluster_bytes;
            const std::uint32_t cluster =
                segment < loaded_segments.size() ? loaded_segments[segment] : directory_cluster;
            return cluster_heap_offset(cluster) + within;
        };

        std::vector<DirRef> subdirectories;
        std::size_t position = 0;
        while (position + kEntrySize <= directory_bytes.size()) {
            const std::uint8_t type = directory_bytes[position];
            const std::uint64_t entry_offset_here = absolute_offset(position);

            if (type == 0x00) {
                break; // End of directory marker.
            }
            if (type == 0x85) {
                const std::uint8_t secondary_count = directory_bytes[position + 1];
                const std::size_t set_bytes =
                    static_cast<std::size_t>(secondary_count + 1u) * kEntrySize;
                if (position + set_bytes > directory_bytes.size()) {
                    add(AlertCode::DirectoryEntrySetTruncated,
                        "directory entry set in '" + path + "' at " +
                            hex_u64(entry_offset_here) + " declares SecondaryCount=" +
                            std::to_string(secondary_count) + " (" +
                            std::to_string(secondary_count + 1u) + " entries, " +
                            std::to_string(set_bytes) + " bytes) but the directory chain "
                            "contains only " +
                            std::to_string(directory_bytes.size() - position) +
                            " bytes from this entry",
                        entry_offset_here, 0, path);
                    break;
                }
                parse_file_set(directory_bytes.data() + position, set_bytes, entry_offset_here,
                               path, subdirectories);
                position += set_bytes;
                continue;
            }
            if (type == 0x05) {
                // Deleted File entry: skip its declared set to keep alignment.
                const std::uint8_t secondary_count = directory_bytes[position + 1];
                const std::size_t set_bytes =
                    static_cast<std::size_t>(secondary_count + 1u) * kEntrySize;
                if (position + set_bytes > directory_bytes.size()) {
                    break;
                }
                position += set_bytes;
                continue;
            }
            if (type == 0x81) {
                parse_special_entry(directory_bytes.data() + position, entry_offset_here,
                                    "<allocation-bitmap>",
                                    AlertCode::AllocationBitmapOverflow);
                position += kEntrySize;
                continue;
            }
            if (type == 0x82) {
                parse_special_entry(directory_bytes.data() + position, entry_offset_here,
                                    "<up-case-table>", AlertCode::NoFatChainLengthOverflow);
                position += kEntrySize;
                continue;
            }
            if (type == 0x83) {
                position += kEntrySize; // Volume Label entry.
                continue;
            }
            if (type == 0xC0 || type == 0xC1) {
                add(AlertCode::UnexpectedSecondaryEntry,
                    "secondary entry type " + hex_u8(type) + " at " + hex_u64(entry_offset_here) +
                        " appears outside a File entry set in '" + path + "'",
                    entry_offset_here, 0, path);
                position += kEntrySize;
                continue;
            }
            // Unknown primary entry type: advance one slot and keep scanning.
            position += kEntrySize;
        }

        for (const DirRef& subdir : subdirectories) {
            const bool is_ancestor =
                std::find(ancestors.begin(), ancestors.end(), subdir.cluster) != ancestors.end();
            if (is_ancestor) {
                add(AlertCode::DirectoryTreeCycle,
                    "subdirectory '" + subdir.path + "' points to cluster " +
                        std::to_string(subdir.cluster) +
                        ", which is already an ancestor directory cluster; this creates a "
                        "directory tree cycle",
                    subdir.entry_offset, subdir.cluster, subdir.path);
                continue;
            }
            ancestors.push_back(subdir.cluster);
            parse_directory(subdir, ancestors, depth + 1);
            ancestors.pop_back();
        }
    }

    void analyze_bitmap() {
        if (!bitmap_seen_) {
            add(AlertCode::AllocationBitmapMissing,
                "root directory contains no 0x81 Allocation Bitmap entry", 0, 0, "/");
            return;
        }
        const std::uint32_t cluster_count = geometry_.cluster_count;
        const std::uint64_t required_bytes = (static_cast<std::uint64_t>(cluster_count) + 7) / 8;
        if (bitmap_data_length_ < required_bytes) {
            add(AlertCode::AllocationBitmapTooSmall,
                "Allocation Bitmap DataLength=" + std::to_string(bitmap_data_length_) +
                    " byte(s) cannot cover ClusterCount=" + std::to_string(cluster_count) +
                    " clusters; at least " + std::to_string(required_bytes) + " byte(s) are required",
                bitmap_entry_offset_ + 0x18, bitmap_cluster_, "/");
        }

        std::vector<std::uint8_t> bits(static_cast<std::size_t>(required_bytes), 0);
        if (bitmap_cluster_ >= kClusterFirst &&
            static_cast<std::uint64_t>(bitmap_cluster_) <=
                static_cast<std::uint64_t>(cluster_count) + 1) {
            if (!source_.read(cluster_heap_offset(bitmap_cluster_), bits.data(), bits.size())) {
                add(AlertCode::ImageReadFailed,
                    "failed to read the allocation bitmap bytes at cluster " +
                        std::to_string(bitmap_cluster_),
                    cluster_heap_offset(bitmap_cluster_), bitmap_cluster_, "/");
                return;
            }
        }

        for (const auto& [cluster, owner] : cluster_owner_) {
            if (static_cast<std::uint64_t>(cluster) < kClusterFirst ||
                static_cast<std::uint64_t>(cluster) >
                    static_cast<std::uint64_t>(cluster_count) + 1) {
                continue;
            }
            const std::uint64_t bit_index = static_cast<std::uint64_t>(cluster) - kClusterFirst;
            const std::size_t byte_index = static_cast<std::size_t>(bit_index / 8);
            const unsigned bit = static_cast<unsigned>(bit_index % 8);
            if (byte_index >= bits.size()) {
                continue; // Already reported as AllocationBitmapTooSmall.
            }
            if ((bits[byte_index] & static_cast<std::uint8_t>(1u << bit)) == 0) {
                add(AlertCode::AllocationBitmapConflict,
                    "cluster " + std::to_string(cluster) + " is occupied by '" + owner +
                        "' but its Allocation Bitmap bit is clear; bitmap/used-state "
                        "contradiction",
                    cluster_heap_offset(cluster) + byte_index, cluster, owner);
            }
        }
    }
};

} // namespace

std::uint32_t exfat_boot_checksum(const std::uint8_t* region, std::size_t length) {
    std::uint32_t checksum = 0;
    for (std::size_t index = 0; index < length; ++index) {
        // VolumeFlags (bytes 106-107) and PercentInUse (byte 112) are excluded.
        if (index == 106 || index == 107 || index == 112) {
            continue;
        }
        checksum = ((checksum & 1u) ? 0x80000000u : 0u) + (checksum >> 1) + region[index];
    }
    return checksum;
}

std::uint16_t exfat_entry_set_checksum(const std::uint8_t* entries, std::size_t set_bytes) {
    std::uint16_t checksum = 0;
    for (std::size_t index = 0; index < set_bytes; ++index) {
        // The SetChecksum field itself lives at bytes 2-3 of the File entry.
        if (index == 2 || index == 3) {
            continue;
        }
        const std::uint32_t rotated =
            (static_cast<std::uint32_t>(checksum) >> 1) |
            ((static_cast<std::uint32_t>(checksum) & 1u) << 15);
        checksum = static_cast<std::uint16_t>(rotated + entries[index]);
    }
    return checksum;
}

const char* alert_code_name(AlertCode code) {
    switch (code) {
        case AlertCode::None: return "NONE";
        case AlertCode::ImageTooSmall: return "IMAGE_TOO_SMALL";
        case AlertCode::ImageReadFailed: return "IMAGE_READ_FAILED";
        case AlertCode::BootSignatureInvalid: return "BOOT_SIGNATURE_INVALID";
        case AlertCode::BootMagicInvalid: return "BOOT_MAGIC_INVALID";
        case AlertCode::BootRegionTruncated: return "BOOT_REGION_TRUNCATED";
        case AlertCode::BootChecksumMismatch: return "BOOT_CHECKSUM_MISMATCH";
        case AlertCode::BootChecksumPatternInvalid: return "BOOT_CHECKSUM_PATTERN_INVALID";
        case AlertCode::BackupBootMismatch: return "BACKUP_BOOT_MISMATCH";
        case AlertCode::BackupBootChecksumMismatch: return "BACKUP_BOOT_CHECKSUM_MISMATCH";
        case AlertCode::BytesPerSectorShiftInvalid: return "BYTES_PER_SECTOR_SHIFT_INVALID";
        case AlertCode::SectorsPerClusterShiftInvalid: return "SECTORS_PER_CLUSTER_SHIFT_INVALID";
        case AlertCode::ClusterSizeTooLarge: return "CLUSTER_SIZE_TOO_LARGE";
        case AlertCode::NumberOfFatsInvalid: return "NUMBER_OF_FATS_INVALID";
        case AlertCode::FatOffsetInvalid: return "FAT_OFFSET_INVALID";
        case AlertCode::FatLengthInvalid: return "FAT_LENGTH_INVALID";
        case AlertCode::FatRegionOutOfImage: return "FAT_REGION_OUT_OF_IMAGE";
        case AlertCode::FatRegionOverlapsBoot: return "FAT_REGION_OVERLAPS_BOOT";
        case AlertCode::FatHeapOverlap: return "FAT_HEAP_OVERLAP";
        case AlertCode::ClusterHeapOffsetInvalid: return "CLUSTER_HEAP_OFFSET_INVALID";
        case AlertCode::ClusterCountInvalid: return "CLUSTER_COUNT_INVALID";
        case AlertCode::ClusterHeapOutOfImage: return "CLUSTER_HEAP_OUT_OF_IMAGE";
        case AlertCode::RootClusterInvalid: return "ROOT_CLUSTER_INVALID";
        case AlertCode::FatTableTruncated: return "FAT_TABLE_TRUNCATED";
        case AlertCode::FatClusterOutOfRange: return "FAT_CLUSTER_OUT_OF_RANGE";
        case AlertCode::FatBadMarker: return "FAT_BAD_MARKER";
        case AlertCode::FatChainLoop: return "FAT_CHAIN_LOOP";
        case AlertCode::CrossLinkedCluster: return "CROSS_LINKED_CLUSTER";
        case AlertCode::NoFatChainLengthOverflow: return "NO_FAT_CHAIN_LENGTH_OVERFLOW";
        case AlertCode::DirectoryReadFailed: return "DIRECTORY_READ_FAILED";
        case AlertCode::DirectoryEntrySetTruncated: return "DIRECTORY_ENTRY_SET_TRUNCATED";
        case AlertCode::UnexpectedSecondaryEntry: return "UNEXPECTED_SECONDARY_ENTRY";
        case AlertCode::SecondaryCountMismatch: return "SECONDARY_COUNT_MISMATCH";
        case AlertCode::NameLengthInvalid: return "NAME_LENGTH_INVALID";
        case AlertCode::FileNameCapacityConflict: return "FILE_NAME_CAPACITY_CONFLICT";
        case AlertCode::EntrySetChecksumMismatch: return "ENTRY_SET_CHECKSUM_MISMATCH";
        case AlertCode::DirectoryTreeCycle: return "DIRECTORY_TREE_CYCLE";
        case AlertCode::DirectoryLimitReached: return "DIRECTORY_LIMIT_REACHED";
        case AlertCode::AllocationBitmapMissing: return "ALLOCATION_BITMAP_MISSING";
        case AlertCode::AllocationBitmapTooSmall: return "ALLOCATION_BITMAP_TOO_SMALL";
        case AlertCode::AllocationBitmapOverflow: return "ALLOCATION_BITMAP_OVERFLOW";
        case AlertCode::AllocationBitmapConflict: return "ALLOCATION_BITMAP_CONFLICT";
        case AlertCode::ScanLimitReached: return "SCAN_LIMIT_REACHED";
    }
    return "UNKNOWN";
}

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARNING";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

Severity default_severity(AlertCode code) {
    switch (code) {
        case AlertCode::ImageTooSmall:
        case AlertCode::ImageReadFailed:
        case AlertCode::BootSignatureInvalid:
        case AlertCode::BootMagicInvalid:
        case AlertCode::BytesPerSectorShiftInvalid:
        case AlertCode::ClusterSizeTooLarge:
        case AlertCode::FatRegionOutOfImage:
        case AlertCode::FatHeapOverlap:
        case AlertCode::ClusterCountInvalid:
        case AlertCode::ClusterHeapOutOfImage:
        case AlertCode::RootClusterInvalid:
        case AlertCode::FatClusterOutOfRange:
        case AlertCode::FatChainLoop:
        case AlertCode::CrossLinkedCluster:
        case AlertCode::NoFatChainLengthOverflow:
        case AlertCode::DirectoryEntrySetTruncated:
        case AlertCode::DirectoryTreeCycle:
        case AlertCode::AllocationBitmapOverflow:
            return Severity::Critical;
        case AlertCode::BootChecksumMismatch:
        case AlertCode::BackupBootChecksumMismatch:
        case AlertCode::BootRegionTruncated:
        case AlertCode::SectorsPerClusterShiftInvalid:
        case AlertCode::FatOffsetInvalid:
        case AlertCode::FatLengthInvalid:
        case AlertCode::FatRegionOverlapsBoot:
        case AlertCode::ClusterHeapOffsetInvalid:
        case AlertCode::FatTableTruncated:
        case AlertCode::FatBadMarker:
        case AlertCode::DirectoryReadFailed:
        case AlertCode::SecondaryCountMismatch:
        case AlertCode::NameLengthInvalid:
        case AlertCode::FileNameCapacityConflict:
        case AlertCode::EntrySetChecksumMismatch:
        case AlertCode::AllocationBitmapTooSmall:
        case AlertCode::AllocationBitmapConflict:
            return Severity::Error;
        case AlertCode::BootChecksumPatternInvalid:
        case AlertCode::BackupBootMismatch:
        case AlertCode::NumberOfFatsInvalid:
        case AlertCode::UnexpectedSecondaryEntry:
        case AlertCode::AllocationBitmapMissing:
        case AlertCode::DirectoryLimitReached:
        case AlertCode::ScanLimitReached:
        case AlertCode::None:
            return Severity::Warning;
    }
    return Severity::Error;
}

bool ScanReport::has(AlertCode code) const {
    for (const Alert& alert : alerts) {
        if (alert.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t ScanReport::count(AlertCode code) const {
    std::size_t result = 0;
    for (const Alert& alert : alerts) {
        if (alert.code == code) {
            ++result;
        }
    }
    return result;
}

std::vector<const Alert*> ScanReport::by_code(AlertCode code) const {
    std::vector<const Alert*> result;
    for (const Alert& alert : alerts) {
        if (alert.code == code) {
            result.push_back(&alert);
        }
    }
    return result;
}

std::vector<const Alert*> ScanReport::by_severity(Severity severity) const {
    std::vector<const Alert*> result;
    for (const Alert& alert : alerts) {
        if (alert.severity == severity) {
            result.push_back(&alert);
        }
    }
    return result;
}

ScanReport scan_image(ByteView image, const ScanOptions& options) {
    SpanSource source(image);
    Engine engine(source, options);
    return engine.run();
}

ScanReport scan_reader(IBlockReader& reader, const ScanOptions& options) {
    ReaderSource source(reader);
    Engine engine(source, options);
    return engine.run();
}

ScanReport scan_file(const std::string& path, const ScanOptions& options) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        ScanReport report;
        report.image_size = 0;
        report.completed = false;
        Alert alert;
        alert.code = AlertCode::ImageReadFailed;
        alert.severity = Severity::Critical;
        alert.code_name = alert_code_name(AlertCode::ImageReadFailed);
        alert.message = "failed to open image file: " + path;
        report.alerts.push_back(std::move(alert));
        return report;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
    if (!file.good() && !file.eof()) {
        ScanReport report;
        report.image_size = static_cast<std::uint64_t>(data.size());
        report.completed = false;
        Alert alert;
        alert.code = AlertCode::ImageReadFailed;
        alert.severity = Severity::Critical;
        alert.code_name = alert_code_name(AlertCode::ImageReadFailed);
        alert.message = "failed to read image file: " + path;
        report.alerts.push_back(std::move(alert));
        return report;
    }
    return scan_image(make_byte_view(data), options);
}

} // namespace exfat_guard
