// exfat_micro_image.hpp - self-contained builder for a canonical, spec-shaped
// 24 KiB exFAT micro image plus targeted corruptions used by the unit tests and
// the sample generator. Only the C++ standard library is used.
//
// Layout (all sector offsets are 512-byte units, BytesPerSectorShift=9,
// SectorsPerClusterShift=0 -> cluster size 512):
//   sectors  0..11  main boot region (boot sector 0, checksum sector 11)
//   sectors 12..23  backup boot region (backup boot 12, checksum 23)
//   sectors 24      FAT (FatOffset=24, FatLength=1)
//   sectors 25..40 cluster heap (ClusterHeapOffset=25, ClusterCount=16)
//     cluster 2 (sec 25) Allocation Bitmap
//     cluster 3 (sec 26) Up-Case Table
//     cluster 4 (sec 27) root directory
//     cluster 5 (sec 28) /hello.txt data
//     cluster 6 (sec 29) /subdir directory
//     cluster 7 (sec 30) /subdir/inside.bin data
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace exfat_test {

constexpr std::uint32_t kSectorSize = 512;
constexpr std::uint32_t kEntrySize = 32;
constexpr std::uint32_t kImageSectorCount = 48;
constexpr std::uint32_t kImageSize = kImageSectorCount * kSectorSize; // 24576

constexpr std::uint32_t kFatOffsetSectors = 24;
constexpr std::uint32_t kFatLengthSectors = 1;
constexpr std::uint32_t kHeapOffsetSectors = 25;
constexpr std::uint32_t kClusterCount = 16;
constexpr std::uint32_t kRootCluster = 4;

constexpr std::uint32_t kBitmapCluster = 2;
constexpr std::uint32_t kUpcaseCluster = 3;
constexpr std::uint32_t kRootDirCluster = 4;
constexpr std::uint32_t kHelloCluster = 5;
constexpr std::uint32_t kSubdirCluster = 6;
constexpr std::uint32_t kInsideCluster = 7;

template <typename Buffer>
inline void put8(Buffer& buffer, std::size_t offset, std::uint8_t value) {
    buffer[offset] = value;
}

template <typename Buffer>
inline void put16(Buffer& buffer, std::size_t offset, std::uint16_t value) {
    buffer[offset + 0] = static_cast<std::uint8_t>(value & 0xFFu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

template <typename Buffer>
inline void put32(Buffer& buffer, std::size_t offset, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        buffer[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

template <typename Buffer>
inline void put64(Buffer& buffer, std::size_t offset, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        buffer[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

// Independent copy of the spec boot checksum (byte-wise rotate-right-32).
inline std::uint32_t boot_checksum(const std::uint8_t* region, std::size_t length) {
    std::uint32_t checksum = 0;
    for (std::size_t index = 0; index < length; ++index) {
        if (index == 106 || index == 107 || index == 112) {
            continue;
        }
        checksum = ((checksum & 1u) ? 0x80000000u : 0u) + (checksum >> 1) + region[index];
    }
    return checksum;
}

// Independent copy of the spec entry-set checksum (byte-wise rotate-right-16).
inline std::uint16_t entry_checksum(const std::uint8_t* entries, std::size_t set_bytes) {
    std::uint16_t checksum = 0;
    for (std::size_t index = 0; index < set_bytes; ++index) {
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

struct EntryOffsets {
    std::size_t label_entry = 0;
    std::size_t bitmap_entry = 0;
    std::size_t upcase_entry = 0;
    std::size_t hello_set = 0;
    std::size_t hello_stream = 0;
    std::size_t hello_name = 0;
    std::size_t subdir_set = 0;
    std::size_t subdir_stream = 0;
    std::size_t subdir_name = 0;
    std::size_t inside_set = 0;
    std::size_t inside_stream = 0;
    std::size_t inside_name = 0;
    std::size_t fat_start = 0;
};

class MicroImage {
public:
    std::vector<std::uint8_t> image;
    EntryOffsets offsets;

    MicroImage() { build_valid_image(); }

    std::uint64_t fat_byte_offset() const {
        return static_cast<std::uint64_t>(kFatOffsetSectors) * kSectorSize;
    }

    std::uint64_t cluster_byte_offset(std::uint32_t cluster) const {
        return static_cast<std::uint64_t>(kHeapOffsetSectors) * kSectorSize +
               static_cast<std::uint64_t>(cluster - 2) * kSectorSize;
    }

    void write_checksum_pattern(std::uint64_t sector_offset, std::uint32_t checksum) {
        for (std::size_t word = 0; word < kSectorSize / 4; ++word) {
            put32(image, static_cast<std::size_t>(sector_offset + word * 4), checksum);
        }
    }

    void fix_main_boot_checksum() {
        const std::uint32_t checksum = boot_checksum(image.data(), 11 * kSectorSize);
        write_checksum_pattern(11 * kSectorSize, checksum);
    }

    void fix_backup_boot_checksum() {
        const std::uint32_t checksum =
            boot_checksum(image.data() + 12 * kSectorSize, 11 * kSectorSize);
        write_checksum_pattern(23 * kSectorSize, checksum);
    }

    void fix_all_boot_checksums() {
        fix_main_boot_checksum();
        fix_backup_boot_checksum();
    }

    void fix_entry_set_checksum(std::size_t set_start) {
        const std::uint8_t secondary_count = image[set_start + 1];
        const std::size_t set_bytes = static_cast<std::size_t>(secondary_count + 1u) * 32;
        put16(image, set_start + 2, entry_checksum(image.data() + set_start, set_bytes));
    }

    // ---- targeted malicious mutations -------------------------------------

    void mutate_boot_signature_bad() { image[0x03] = 'X'; }

    void mutate_boot_magic_bad() { image[0x1FE] = 0x00; }

    // Corrupt a byte in main extended boot sector 1 (covered by the main boot
    // checksum but not by the main/backup 512-byte boot comparison).
    void mutate_main_boot_region_byte() { image[kSectorSize + 0x40] ^= 0xFFu; }

    void mutate_checksum_sector_byte() { image[11 * kSectorSize] ^= 0xFFu; }

    void mutate_backup_boot_byte() { image[12 * kSectorSize + 0x80] ^= 0xFFu; }

    // FatLength grows from 1 to 4 sectors: FAT bytes cross ClusterHeapOffset.
    void mutate_fat_heap_overlap() {
        put32(image, 0x54, 4);
        put32(image, 12 * kSectorSize + 0x54, 4);
        fix_all_boot_checksums();
    }

    void mutate_bytes_per_sector_shift(std::uint8_t shift) {
        image[0x6C] = shift;
        image[12 * kSectorSize + 0x6C] = shift;
        fix_all_boot_checksums();
    }

    void mutate_sectors_per_cluster_shift(std::uint8_t shift) {
        image[0x6D] = shift;
        image[12 * kSectorSize + 0x6D] = shift;
        fix_all_boot_checksums();
    }

    // Repoint /hello.txt at free clusters 8<->9 forming a FAT loop, and mark
    // both clusters allocated in the bitmap so no bitmap contradiction fires.
    void mutate_fat_chain_loop() {
        put32(image, offsets.hello_stream + 0x1C, 8);
        fix_entry_set_checksum(offsets.hello_set);
        put32(image, static_cast<std::size_t>(fat_byte_offset() + 8 * 4), 9);
        put32(image, static_cast<std::size_t>(fat_byte_offset() + 9 * 4), 8);
        image[static_cast<std::size_t>(cluster_byte_offset(kBitmapCluster))] |= 0xC0u;
    }

    // /subdir/inside.bin shares cluster 5 with /hello.txt.
    void mutate_cross_link() {
        put32(image, offsets.inside_stream + 0x1C, kHelloCluster);
        fix_entry_set_checksum(offsets.inside_set);
    }

    // /subdir points back at the root directory cluster.
    void mutate_directory_tree_cycle() {
        put32(image, offsets.subdir_stream + 0x1C, kRootCluster);
        fix_entry_set_checksum(offsets.subdir_set);
    }

    // Declare a gigantic entry set that cannot fit the directory chain.
    void mutate_entry_set_truncated() { image[offsets.hello_set + 1] = 255; }

    // Declare SecondaryCount=4 while only one File Name entry follows before
    // the next File set; re-seal the checksum over the declared span.
    void mutate_secondary_count_mismatch() {
        image[offsets.hello_set + 1] = 4;
        fix_entry_set_checksum(offsets.hello_set);
    }

    // SecondaryCount=0: a File entry with no Stream Extension at all.
    void mutate_secondary_count_zero() { image[offsets.hello_set + 1] = 0; }

    // NameLength=255 with a single 15-char File Name entry.
    void mutate_name_length_overflow() {
        image[offsets.hello_stream + 3] = 255;
        fix_entry_set_checksum(offsets.hello_set);
    }

    void mutate_entry_set_bad_checksum() { image[offsets.hello_name + 2] ^= 0x01u; }

    void mutate_bitmap_too_small() {
        put64(image, offsets.bitmap_entry + 0x18, 1); // need ceil(16/8)=2
    }

    void mutate_bitmap_overflow() {
        put64(image, offsets.bitmap_entry + 0x18, 0xFFFFFFFFFFFFFFF0ull);
    }

    // Clear the bitmap bit of cluster 5 (/hello.txt).
    void mutate_bitmap_conflict() {
        const std::size_t bitmap =
            static_cast<std::size_t>(cluster_byte_offset(kBitmapCluster));
        image[bitmap] &= static_cast<std::uint8_t>(~(1u << (kHelloCluster - 2)));
    }

    // Mark /hello.txt as NoFatChain and declare a length past the heap end.
    void mutate_no_fat_chain_overflow() {
        image[offsets.hello_stream + 1] |= 0x01u;
        put64(image, offsets.hello_stream + 0x14, 8192);
        fix_entry_set_checksum(offsets.hello_set);
    }

    void mutate_fat_cluster_out_of_range() {
        put32(image, offsets.hello_stream + 0x1C, 200);
        fix_entry_set_checksum(offsets.hello_set);
    }

    // A chain root pointing at reserved cluster 1 (below the legal minimum 2).
    void mutate_fat_cluster_below_minimum() {
        put32(image, offsets.hello_stream + 0x1C, 1);
        fix_entry_set_checksum(offsets.hello_set);
    }

    void mutate_root_cluster_invalid() {
        put32(image, 0x60, 99);
        put32(image, 12 * kSectorSize + 0x60, 99);
        fix_all_boot_checksums();
    }

private:
    void write_file_set(std::size_t set_start, const std::string& name, std::uint8_t name_length,
                        std::uint32_t first_cluster, std::uint64_t data_length,
                        std::uint16_t file_attributes, bool no_fat_chain, const void* data,
                        std::size_t data_size) {
        const std::size_t file_entry = set_start;
        const std::size_t stream_entry = set_start + kEntrySize;
        const std::size_t name_entry = set_start + 2 * kEntrySize;

        image[file_entry + 0] = 0x85; // File directory entry
        image[file_entry + 1] = 2;    // SecondaryCount: Stream + one File Name
        put16(image, file_entry + 4, file_attributes);

        image[stream_entry + 0] = 0xC0; // Stream Extension
        image[stream_entry + 1] = static_cast<std::uint8_t>(no_fat_chain ? 0x01 : 0x00);
        image[stream_entry + 3] = name_length;
        put64(image, stream_entry + 0x08, data_length); // ValidDataLength
        put64(image, stream_entry + 0x14, data_length); // DataLength
        put32(image, stream_entry + 0x1C, first_cluster);

        image[name_entry + 0] = 0xC1; // File Name entry
        image[name_entry + 1] = 0x00;
        for (std::uint32_t i = 0; i < name_length; ++i) {
            put16(image, name_entry + 2 + i * 2,
                  static_cast<std::uint16_t>(static_cast<unsigned char>(name[i])));
        }

        fix_entry_set_checksum(set_start);

        if (data != nullptr && data_size != 0) {
            const std::size_t data_position =
                static_cast<std::size_t>(cluster_byte_offset(first_cluster));
            std::memcpy(image.data() + data_position, data, data_size);
        }
    }

    void build_valid_image() {
        image.assign(kImageSize, 0);

        std::array<std::uint8_t, kSectorSize> boot{};
        boot[0] = 0xEB;
        boot[1] = 0x76;
        boot[2] = 0x90;
        std::memcpy(boot.data() + 0x03, "EXFAT   ", 8);
        put64(boot, 0x40, 0);                                  // PartitionOffset
        put64(boot, 0x48, kImageSectorCount);                  // VolumeLength (sectors)
        put32(boot, 0x50, kFatOffsetSectors);                   // FatOffset
        put32(boot, 0x54, kFatLengthSectors);                   // FatLength
        put32(boot, 0x58, kHeapOffsetSectors);                  // ClusterHeapOffset
        put32(boot, 0x5C, kClusterCount);                      // ClusterCount
        put32(boot, 0x60, kRootCluster);                        // FirstClusterOfRootDirectory
        put32(boot, 0x64, 0xA1B2C3D4u);                         // VolumeSerialNumber
        put16(boot, 0x68, 0x0100);                              // FileSystemRevision 1.0 (LE bytes 00 01)
        put16(boot, 0x6A, 0x0002);                              // VolumeFlags (dirty bit; skipped)
        boot[0x6C] = 9;                                         // BytesPerSectorShift
        boot[0x6D] = 0;                                         // SectorsPerClusterShift
        boot[0x6E] = 1;                                         // NumberOfFats
        boot[0x6F] = 0x80;                                      // DriveSelect
        boot[0x70] = 77;                                        // PercentInUse (skipped)
        for (int i = 0; i < 64; ++i) {
            boot[0x78 + i] = static_cast<std::uint8_t>(0x40 + (i & 0x3F));
        }
        boot[0x1FE] = 0x55;
        boot[0x1FF] = 0xAA;

        std::memcpy(image.data() + 0, boot.data(), kSectorSize);
        std::memcpy(image.data() + 12 * kSectorSize, boot.data(), kSectorSize);
        fix_all_boot_checksums();

        // FAT: reserved entries and one end-of-chain marker per used cluster.
        offsets.fat_start = static_cast<std::size_t>(fat_byte_offset());
        put32(image, offsets.fat_start + 0 * 4, 0xFFFFFFFFu);
        put32(image, offsets.fat_start + 1 * 4, 0xFFFFFFFFu);
        put32(image, offsets.fat_start + kRootDirCluster * 4, 0xFFFFFFFFu);
        put32(image, offsets.fat_start + kHelloCluster * 4, 0xFFFFFFFFu);
        put32(image, offsets.fat_start + kSubdirCluster * 4, 0xFFFFFFFFu);
        put32(image, offsets.fat_start + kInsideCluster * 4, 0xFFFFFFFFu);

        // Allocation bitmap: bits 0..5 set for clusters 2..7.
        const std::size_t bitmap_position =
            static_cast<std::size_t>(cluster_byte_offset(kBitmapCluster));
        image[bitmap_position] = 0x3F;

        // Up-case table cluster stays all zero; its TableChecksum of zero is valid.

        // ---- Root directory cluster (cluster 4) -----------------------------
        const std::size_t root = static_cast<std::size_t>(cluster_byte_offset(kRootDirCluster));

        offsets.label_entry = root + 0 * kEntrySize;
        image[offsets.label_entry + 0] = 0x83; // Volume Label
        image[offsets.label_entry + 1] = 3;    // LabelLength
        put16(image, offsets.label_entry + 4 + 0 * 2, static_cast<std::uint16_t>(u'G'));
        put16(image, offsets.label_entry + 4 + 1 * 2, static_cast<std::uint16_t>(u'S'));
        put16(image, offsets.label_entry + 4 + 2 * 2, static_cast<std::uint16_t>(u'B'));

        offsets.bitmap_entry = root + 1 * kEntrySize;
        image[offsets.bitmap_entry + 0] = 0x81; // Allocation Bitmap
        image[offsets.bitmap_entry + 1] = 0x00; // BitmapFlags
        put32(image, offsets.bitmap_entry + 0x14, kBitmapCluster);
        put64(image, offsets.bitmap_entry + 0x18, (kClusterCount + 7) / 8); // 2 bytes

        offsets.upcase_entry = root + 2 * kEntrySize;
        image[offsets.upcase_entry + 0] = 0x82; // Up-Case Table
        put32(image, offsets.upcase_entry + 0x04, 0); // TableChecksum
        put32(image, offsets.upcase_entry + 0x14, kUpcaseCluster);
        put64(image, offsets.upcase_entry + 0x18, 64);

        offsets.hello_set = root + 3 * kEntrySize;
        offsets.hello_stream = offsets.hello_set + kEntrySize;
        offsets.hello_name = offsets.hello_set + 2 * kEntrySize;
        const char* hello_data = "Hello exFAT!\n"; // 13 bytes
        write_file_set(offsets.hello_set, "hello.txt", 9, kHelloCluster, 13, 0x0020, false,
                        hello_data, 13);

        offsets.subdir_set = root + 6 * kEntrySize;
        offsets.subdir_stream = offsets.subdir_set + kEntrySize;
        offsets.subdir_name = offsets.subdir_set + 2 * kEntrySize;
        write_file_set(offsets.subdir_set, "subdir", 6, kSubdirCluster, 128, 0x0010, false,
                        nullptr, 0);
        // Slot 9 is the all-zero end-of-directory marker.

        // ---- /subdir directory cluster (cluster 6) ---------------------------
        const std::size_t subdir =
            static_cast<std::size_t>(cluster_byte_offset(kSubdirCluster));
        offsets.inside_set = subdir + 0 * kEntrySize;
        offsets.inside_stream = offsets.inside_set + kEntrySize;
        offsets.inside_name = offsets.inside_set + 2 * kEntrySize;
        const unsigned char inside_data[8] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
        write_file_set(offsets.inside_set, "inside.bin", 10, kInsideCluster, 8, 0x0020, false,
                        inside_data, sizeof(inside_data));
        // Slot 3 is the end marker.
    }
};

} // namespace exfat_test
