#pragma once

#include "erofs_guard/erofs_guard.hpp"

#include <cstdint>
#include <algorithm>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace erofs_guard_test {

using Bytes = std::vector<std::uint8_t>;

struct FixtureOffsets {
    std::size_t superblock = 1024;
    std::size_t checksum_field = 1028;
    std::size_t feature_compat_field = 1032;
    std::size_t block_bits_field = 1036;
    std::size_t root_nid_field = 1038;
    std::size_t blocks_field = 1056;
    std::size_t meta_block_field = 1060;
    std::size_t xattr_block_field = 1064;

    std::size_t root_inode = 4128;
    std::size_t plain_inode = 4160;
    std::size_t inline_inode = 4192;
    std::size_t inline_payload = 4224;
    std::size_t compressed_inode = 4288;
    std::size_t compressed_map = 4320;
    std::size_t compressed_algorithm_byte = 4326;
    std::size_t compressed_index0 = 4328;
    std::size_t compressed_pblk_field = 4332;
    std::size_t extended_inode = 4352;
    std::size_t chunk_inode = 4416;
    std::size_t chunk_array = 4448;
    std::size_t subfile_inode = 4480;
    std::size_t subdir_inode = 4512;

    std::size_t root_directory_block = 32768;
    std::size_t root_subdir_dirent_nid = 32828;
    std::size_t root_second_nameoff = 32788;
    std::size_t subdir_directory_block = 36864;
    std::size_t plain_data_block = 49152;
    std::size_t chunk_data_block = 57344;
    std::size_t subfile_data_block = 61440;
    std::size_t extended_data_block = 65536;
    std::size_t compressed_data_block = 73728;
};

struct BuiltImage {
    Bytes image;
    FixtureOffsets offsets;
};

inline void put_u16(Bytes& image, std::size_t offset, std::uint16_t value) {
    image[offset] = static_cast<std::uint8_t>(value & 0xffU);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
}

inline void put_u32(Bytes& image, std::size_t offset, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        image[offset + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU);
    }
}

inline void put_u64(Bytes& image, std::size_t offset, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        image[offset + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU);
    }
}

inline void seal_superblock_checksum(Bytes& image) {
    put_u32(image, 1028, 0);
    const std::uint32_t checksum =
        erofs_guard::crc32c_castagnoli(image.data() + 1024, erofs_guard::kSuperblockSize);
    put_u32(image, 1028, checksum);
}

inline void write_superblock(Bytes& image,
                            std::uint16_t root_nid = 1,
                            std::uint32_t block_count = 32,
                            std::uint32_t meta_blkaddr = 1,
                            std::uint32_t xattr_blkaddr = 2,
                            std::uint32_t feature_compat = 1,
                            std::uint8_t block_bits = 12) {
    put_u32(image, 1024, erofs_guard::kErofsMagic);
    put_u32(image, 1028, 0);
    put_u32(image, 1032, feature_compat);
    image[1036] = block_bits;
    image[1037] = 0;
    put_u16(image, 1038, root_nid);
    put_u16(image, 1040, 0);
    put_u16(image, 1042, 0);
    put_u32(image, 1052, 0);
    put_u32(image, 1056, block_count);
    put_u32(image, 1060, meta_blkaddr);
    put_u32(image, 1064, xattr_blkaddr);
    put_u32(image, 1100, 0);
    put_u16(image, 1104, 0);
}

inline void write_compact_inode(Bytes& image,
                               std::size_t offset,
                               std::uint16_t format,
                               std::uint16_t xattr_count,
                               std::uint16_t mode,
                               std::uint16_t nlink,
                               std::uint32_t size,
                               std::uint32_t inode_u0) {
    put_u16(image, offset + 0, format);
    put_u16(image, offset + 2, xattr_count);
    put_u16(image, offset + 4, mode);
    put_u16(image, offset + 6, nlink);
    put_u32(image, offset + 8, size);
    put_u32(image, offset + 12, 0);
    put_u32(image, offset + 16, inode_u0);
    put_u32(image, offset + 20, 0);
    put_u32(image, offset + 24, 0);
    put_u32(image, offset + 28, 0);
}

inline void write_extended_inode(Bytes& image,
                               std::size_t offset,
                               std::uint16_t format,
                               std::uint16_t mode,
                               std::uint16_t nlink,
                               std::uint64_t size,
                               std::uint32_t inode_u0) {
    put_u16(image, offset + 0, format);
    put_u16(image, offset + 2, 0);
    put_u16(image, offset + 4, mode);
    put_u16(image, offset + 6, nlink);
    put_u64(image, offset + 8, size);
    put_u32(image, offset + 16, inode_u0);
    put_u32(image, offset + 20, 0);
    put_u32(image, offset + 24, 0);
    put_u32(image, offset + 28, 0);
    put_u64(image, offset + 32, 0);
    put_u32(image, offset + 40, 0);
    put_u32(image, offset + 44, 0);
    put_u64(image, offset + 48, 0);
    put_u32(image, offset + 56, 0);
    put_u32(image, offset + 60, 0);
}

struct DirectorySpec {
    std::uint64_t nid;
    std::uint8_t file_type;
    std::string name;
};

inline void write_directory_block(Bytes& image,
                                 std::size_t block_offset,
                                 const std::vector<DirectorySpec>& entries) {
    const std::size_t count = entries.size();
    std::size_t name_cursor = count * 12U;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t dirent_offset = block_offset + i * 12U;
        put_u64(image, dirent_offset + 0, entries[i].nid);
        put_u16(image, dirent_offset + 8, static_cast<std::uint16_t>(name_cursor));
        image[dirent_offset + 10] = entries[i].file_type;
        image[dirent_offset + 11] = 0;
        std::size_t name_offset = block_offset + name_cursor;
        for (char ch : entries[i].name) {
            image[name_offset++] = static_cast<std::uint8_t>(ch);
        }
        name_cursor += entries[i].name.size();
    }
}

inline void fill_block(Bytes& image, std::size_t block_offset, std::uint8_t value) {
    std::fill(image.begin() + static_cast<std::ptrdiff_t>(block_offset),
              image.begin() + static_cast<std::ptrdiff_t>(block_offset + 4096U), value);
}

inline BuiltImage build_valid_image() {
    constexpr std::uint32_t block_size = 4096;
    constexpr std::uint32_t block_count = 32;
    BuiltImage result;
    result.image.assign(static_cast<std::size_t>(block_size) * block_count, 0);
    const FixtureOffsets& off = result.offsets;
    Bytes& image = result.image;

    write_superblock(image, 1, block_count, 1, 2, 1, 12);

    constexpr std::uint16_t mode_directory = 0x41EDU;
    constexpr std::uint16_t mode_regular = 0x81A4U;

    write_compact_inode(image, off.root_inode, 0x0000, 0, mode_directory, 2,
                        block_size, 8);
    write_compact_inode(image, off.plain_inode, 0x0000, 0, mode_regular, 1, 100, 12);
    write_compact_inode(image, off.inline_inode, 0x0004, 0, mode_regular, 1, 16, 0);
    write_compact_inode(image, off.compressed_inode, 0x0006, 0, mode_regular, 1, 8192, 1);
    write_extended_inode(image, off.extended_inode, 0x0001, mode_regular, 1, 32, 16);
    write_compact_inode(image, off.chunk_inode, 0x0008, 0, mode_regular, 1, 4096, 0);
    write_compact_inode(image, off.subfile_inode, 0x0000, 0, mode_regular, 1, 64, 15);
    write_compact_inode(image, off.subdir_inode, 0x0000, 0, mode_directory, 2,
                        block_size, 9);

    const std::string inline_data = "inline-tail-data";
    for (std::size_t i = 0; i < inline_data.size(); ++i) {
        image[off.inline_payload + i] = static_cast<std::uint8_t>(inline_data[i]);
    }
    std::fill(image.begin() + off.plain_data_block,
              image.begin() + off.plain_data_block + 100, 'P');
    std::fill(image.begin() + off.extended_data_block,
              image.begin() + off.extended_data_block + 32, 'E');
    fill_block(image, off.chunk_data_block, 0x43);
    std::fill(image.begin() + off.subfile_data_block,
              image.begin() + off.subfile_data_block + 64, 'S');
    fill_block(image, off.compressed_data_block, 0x5a);

    put_u32(image, off.chunk_array, 14);

    write_directory_block(image, off.subdir_directory_block,
                          {{12, erofs_guard::kErofsFileTypeRegular, "child.txt"}});

    write_directory_block(image, off.root_directory_block, {
        {10, erofs_guard::kErofsFileTypeRegular, "chunk.bin"},
        {6, erofs_guard::kErofsFileTypeRegular, "compressed.bin"},
        {8, erofs_guard::kErofsFileTypeRegular, "extended.txt"},
        {3, erofs_guard::kErofsFileTypeRegular, "inline.txt"},
        {2, erofs_guard::kErofsFileTypeRegular, "plain.txt"},
        {13, erofs_guard::kErofsFileTypeDirectory, "subdir"},
    });

    image[off.compressed_map + 4] = 0;
    image[off.compressed_map + 5] = 0;
    image[off.compressed_algorithm_byte] = 0x00;
    image[off.compressed_map + 7] = 0x00;

    put_u16(image, off.compressed_index0 + 0, 1);
    put_u16(image, off.compressed_index0 + 2, 0);
    put_u32(image, off.compressed_pblk_field, 18);

    const std::size_t second_index = off.compressed_index0 + 8;
    put_u16(image, second_index + 0, 2);
    put_u16(image, second_index + 2, 0);
    put_u32(image, second_index + 4, 1);

    seal_superblock_checksum(image);
    return result;
}

inline BuiltImage build_crc_tampered_image() {
    BuiltImage result = build_valid_image();
    result.image[1024 + 60] ^= 0xffU;
    return result;
}

inline BuiltImage build_non_monotonic_nameoff_image() {
    BuiltImage result = build_valid_image();
    put_u16(result.image, result.offsets.root_second_nameoff, 72);
    return result;
}

inline BuiltImage build_path_traversal_image() {
    BuiltImage result = build_valid_image();
    Bytes& image = result.image;
    const std::size_t root_block = result.offsets.root_directory_block;
    std::fill(image.begin() + static_cast<std::ptrdiff_t>(root_block),
              image.begin() + static_cast<std::ptrdiff_t>(root_block + 4096), 0);
    write_directory_block(image, root_block, {
        {13, erofs_guard::kErofsFileTypeDirectory, "../escape"},
        {2, erofs_guard::kErofsFileTypeRegular, "ok"},
    });
    return result;
}

inline BuiltImage build_directory_cycle_image() {
    BuiltImage result = build_valid_image();
    put_u64(result.image, result.offsets.root_subdir_dirent_nid, 1);
    return result;
}

inline BuiltImage build_directory_hardlink_image() {
    BuiltImage result = build_valid_image();
    Bytes& image = result.image;
    const std::size_t root_block = result.offsets.root_directory_block;
    std::fill(image.begin() + static_cast<std::ptrdiff_t>(root_block),
              image.begin() + static_cast<std::ptrdiff_t>(root_block + 4096), 0);
    write_directory_block(image, root_block, {
        {13, erofs_guard::kErofsFileTypeDirectory, "subdir"},
        {13, erofs_guard::kErofsFileTypeDirectory, "again"},
    });
    return result;
}

inline BuiltImage build_invalid_block_bits_image() {
    BuiltImage result = build_valid_image();
    result.image[result.offsets.block_bits_field] = 20;
    seal_superblock_checksum(result.image);
    return result;
}

inline BuiltImage build_meta_block_out_of_range_image() {
    BuiltImage result = build_valid_image();
    put_u32(result.image, result.offsets.meta_block_field, 100);
    seal_superblock_checksum(result.image);
    return result;
}

inline BuiltImage build_compression_fixture(std::uint64_t logical_size,
                                            std::uint32_t physical_block,
                                            std::uint8_t algorithm = 0,
                                            std::uint8_t cluster_bits = 0,
                                            std::uint32_t block_count = 32) {
    BuiltImage result;
    result.image.assign(static_cast<std::size_t>(4096U) * block_count, 0);
    Bytes& image = result.image;

    write_superblock(image, 1, block_count, 1, 2, 1, 12);
    write_compact_inode(image, 4128, 0x0000, 0, 0x41EDU, 2, 4096, 20);
    write_compact_inode(image, 4160, 0x0006, 0, 0x81A4U, 1,
                        static_cast<std::uint32_t>(logical_size), 1);
    write_directory_block(image, 20U * 4096U,
                          {{2, erofs_guard::kErofsFileTypeRegular, "bomb.bin"}});

    const std::size_t map_offset = 4192;
    image[map_offset + 6] = algorithm;
    image[map_offset + 7] = cluster_bits;

    const std::uint64_t logical_cluster_size = 1ULL << (12 + (cluster_bits & 0x07U));
    const std::uint32_t cluster_count =
        static_cast<std::uint32_t>((logical_size + logical_cluster_size - 1) /
                                   logical_cluster_size);
    const std::size_t index_offset = map_offset + 8;
    for (std::uint32_t i = 0; i < cluster_count; ++i) {
        const std::size_t entry_offset = index_offset + static_cast<std::size_t>(i) * 8U;
        if (i == 0) {
            put_u16(image, entry_offset + 0, 1);
            put_u16(image, entry_offset + 2, 0);
            put_u32(image, entry_offset + 4, physical_block);
        } else {
            put_u16(image, entry_offset + 0, 2);
            put_u32(image, entry_offset + 4, 0);
        }
    }

    if (physical_block < block_count) {
        fill_block(image, static_cast<std::size_t>(physical_block) * 4096U, 0x5a);
    }

    result.offsets.compressed_inode = 4160;
    result.offsets.compressed_map = map_offset;
    result.offsets.compressed_algorithm_byte = map_offset + 6;
    result.offsets.compressed_index0 = index_offset;
    result.offsets.compressed_pblk_field = index_offset + 4;
    seal_superblock_checksum(image);
    return result;
}

inline BuiltImage build_compressed_out_of_range_image() {
    return build_compression_fixture(8192, 999, 0, 0, 32);
}

inline BuiltImage build_compression_bomb_image() {
    return build_compression_fixture(16ULL * 1024ULL * 1024ULL, 21, 0, 0, 32);
}

inline BuiltImage build_invalid_algorithm_image() {
    return build_compression_fixture(8192, 21, 9, 0, 32);
}

inline BuiltImage build_deep_chain_image(std::uint32_t chain_directory_count) {
    constexpr std::uint32_t block_size = 4096;
    constexpr std::uint32_t block_count = 64;
    BuiltImage result;
    result.image.assign(static_cast<std::size_t>(block_size) * block_count, 0);
    Bytes& image = result.image;

    write_superblock(image, 1, block_count, 1, 2, 1, 12);
    constexpr std::uint16_t mode_directory = 0x41EDU;
    constexpr std::uint16_t mode_regular = 0x81A4U;

    write_compact_inode(image, 4128, 0x0000, 0, mode_directory, 2, block_size, 8);
    write_directory_block(image, 8U * block_size,
                          {{2, erofs_guard::kErofsFileTypeDirectory, "chain"}});

    for (std::uint32_t index = 0; index < chain_directory_count; ++index) {
        const std::uint64_t nid = 2ULL + index;
        const std::size_t inode_offset = 4096 + static_cast<std::size_t>(nid) * 32U;
        const std::uint32_t directory_block = 10U + index;
        write_compact_inode(image, inode_offset, 0x0000, 0, mode_directory, 2,
                            block_size, directory_block);

        const std::size_t directory_offset = static_cast<std::size_t>(directory_block) *
                                             block_size;
        if (index + 1 < chain_directory_count) {
            write_directory_block(image, directory_offset,
                                  {{nid + 1, erofs_guard::kErofsFileTypeDirectory, "next"}});
        } else {
            write_compact_inode(image, 4096 + 100U * 32U, 0x0000, 0, mode_regular, 1,
                                32, 30);
            std::fill(image.begin() + 30U * block_size,
                      image.begin() + 30U * block_size + 32, 'L');
            write_directory_block(image, directory_offset,
                                  {{100, erofs_guard::kErofsFileTypeRegular, "leaf.txt"}});
        }
    }

    seal_superblock_checksum(image);
    return result;
}

inline void write_fixture_file(const std::filesystem::path& directory,
                               const std::string& name,
                               const Bytes& image) {
    std::ofstream output(directory / name, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("cannot write fixture: " + name);
    }
    output.write(reinterpret_cast<const char*>(image.data()),
                 static_cast<std::streamsize>(image.size()));
}

inline void write_all_fixtures(const std::string& directory_path) {
    const std::filesystem::path directory(directory_path);
    std::filesystem::create_directories(directory);
    write_fixture_file(directory, "valid.ero", build_valid_image().image);
    write_fixture_file(directory, "crc-tampered.ero", build_crc_tampered_image().image);
    write_fixture_file(directory, "non-monotonic-nameoff.ero",
                       build_non_monotonic_nameoff_image().image);
    write_fixture_file(directory, "path-traversal.ero", build_path_traversal_image().image);
    write_fixture_file(directory, "directory-cycle.ero", build_directory_cycle_image().image);
    write_fixture_file(directory, "directory-hardlink.ero",
                       build_directory_hardlink_image().image);
    write_fixture_file(directory, "invalid-block-bits.ero",
                       build_invalid_block_bits_image().image);
    write_fixture_file(directory, "meta-block-out-of-range.ero",
                       build_meta_block_out_of_range_image().image);
    write_fixture_file(directory, "compress-out-of-range.ero",
                       build_compressed_out_of_range_image().image);
    write_fixture_file(directory, "compress-bomb.ero", build_compression_bomb_image().image);
    write_fixture_file(directory, "invalid-algorithm.ero",
                       build_invalid_algorithm_image().image);
}

}  // namespace erofs_guard_test
