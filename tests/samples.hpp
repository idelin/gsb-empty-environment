// Catalog of deterministic UDIF images: three structurally valid images
// covering Zero/Raw/zlib/bzip2/LZFSE and twenty-five malicious samples, one
// per attack class from the task contract. Shared by the unit tests and the
// fixture generator tool.

#ifndef UDIF_GUARD_TESTS_SAMPLES_HPP
#define UDIF_GUARD_TESTS_SAMPLES_HPP

#include "fixture_builder.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace dmgtest {

struct SampleDef {
    const char* file;
    const char* expectation;  // "safe" or "malicious"
    const char* required_code;  // finding code name, or "-"
    const char* profile;     // AuditOptions profile
};

inline const std::vector<SampleDef>& sample_catalog() {
    static const std::vector<SampleDef> catalog = {
        {"valid_basic.dmg", "safe", "-", "tight"},
        {"valid_multi_table.dmg", "safe", "-", "tight"},
        {"valid_zero_runs.dmg", "safe", "-", "tight"},
        {"mal_tiny.dmg", "malicious", "image_too_small", "default"},
        {"mal_koly_bad_magic.dmg", "malicious", "koly_bad_magic", "default"},
        {"mal_koly_bad_version.dmg", "malicious", "koly_bad_version",
         "default"},
        {"mal_koly_bad_header_size.dmg", "malicious", "koly_bad_header_size",
         "default"},
        {"mal_koly_overflow.dmg", "malicious", "range_add_overflow",
         "default"},
        {"mal_koly_beyond_trailer.dmg", "malicious", "range_beyond_trailer",
         "default"},
        {"mal_forks_overlap.dmg", "malicious", "forks_overlap", "default"},
        {"mal_base64.dmg", "malicious", "base64_decode_error", "default"},
        {"mal_xml_no_mish.dmg", "malicious", "blkx_mish_not_found", "default"},
        {"mal_mish_bad_magic.dmg", "malicious", "mish_bad_magic", "default"},
        {"mal_mish_bad_version.dmg", "safe", "mish_bad_version", "default"},
        {"mal_mish_header_truncated.dmg", "malicious",
         "mish_header_truncated", "default"},
        {"mal_mish_table_truncated.dmg", "malicious", "mish_table_truncated",
         "default"},
        {"mal_mish_missing_end.dmg", "malicious", "mish_missing_end_marker",
         "default"},
        {"mal_mish_early_end.dmg", "malicious", "mish_early_end_marker",
         "default"},
        {"mal_sector_overlap.dmg", "malicious", "sector_interval_overlap",
         "default"},
        {"mal_sector_exceeds_koly.dmg", "malicious",
         "sector_exceeds_koly_limit", "default"},
        {"mal_sector_overflow.dmg", "malicious", "sector_range_overflow",
         "default"},
        {"mal_physical_outside_df.dmg", "malicious",
         "physical_outside_data_fork", "default"},
        {"mal_physical_overflow.dmg", "malicious", "physical_range_overflow",
         "default"},
        {"mal_physical_alias.dmg", "malicious", "physical_alias_reuse",
         "default"},
        {"mal_block_bomb.dmg", "malicious",
         "block_expansion_ratio_exceeded", "default"},
        {"mal_total_bomb.dmg", "malicious",
         "total_expansion_ratio_exceeded", "default"},
        {"mal_unknown_type.dmg", "malicious", "unknown_chunk_type",
         "default"},
        {"mal_data_chunk_empty.dmg", "malicious", "data_chunk_empty",
         "default"},
    };
    return catalog;
}

inline udif_guard::AuditOptions options_profile(const std::string& profile) {
    udif_guard::AuditOptions options;
    if (profile == "tight") {
        options.max_block_expansion_ratio = 100.0;
        options.max_total_expansion_ratio = 50.0;
    } else if (profile == "strict-bomb") {
        options.max_block_expansion_ratio = 10.0;
        options.max_total_expansion_ratio = 10.0;
    }
    return options;
}

// The canonical valid image: one blkx table with Zero/Raw/zlib/bzip2/LZFSE
// chunks tiled over 44 logical sectors and physically packed payloads.
inline ImageBuilder make_valid_builder() {
    ImageBuilder builder;
    const std::uint64_t raw_offset =
        builder.add_pattern_payload(2048, 0xA1);
    const std::uint64_t zlib_offset =
        builder.add_pattern_payload(128, 0xB2);
    const std::uint64_t bzip2_offset =
        builder.add_pattern_payload(96, 0xC3);
    const std::uint64_t lzfse_offset =
        builder.add_pattern_payload(160, 0xD4);

    const std::vector<ChunkSpec> chunks = {
        {udif_guard::kChunkZero, 0, 8, 0, 0},
        {udif_guard::kChunkRaw, 8, 4, raw_offset, 2048},
        {udif_guard::kChunkZlib, 12, 16, zlib_offset, 128},
        {udif_guard::kChunkBzip2, 28, 8, bzip2_offset, 96},
        {udif_guard::kChunkLzfse, 36, 8, lzfse_offset, 160},
    };
    builder.add_mish(build_mish(chunks, 0, 44));
    builder.sector_count = 44;
    return builder;
}

inline Bytes build_valid_basic() { return make_valid_builder().build(); }

inline Bytes build_valid_multi_table() {
    ImageBuilder builder;
    const std::uint64_t map_raw = builder.add_pattern_payload(4096, 0x11);
    const std::uint64_t hfs_zlib = builder.add_pattern_payload(256, 0x22);

    const std::vector<ChunkSpec> map_chunks = {
        {udif_guard::kChunkZero, 0, 8, 0, 0},
        {udif_guard::kChunkRaw, 8, 8, map_raw, 4096},
    };
    builder.add_mish(build_mish(map_chunks, 0, 16));

    const std::vector<ChunkSpec> hfs_chunks = {
        {udif_guard::kChunkZero, 0, 32, 0, 0},
        {udif_guard::kChunkZlib, 32, 32, hfs_zlib, 256},
    };
    builder.add_mish(build_mish(hfs_chunks, 16, 64));
    builder.sector_count = 80;
    builder.include_partition_plist = true;
    return builder.build();
}

inline Bytes build_valid_zero_runs() {
    ImageBuilder builder;
    const std::uint64_t raw_offset =
        builder.add_pattern_payload(1536, 0x44);
    const std::uint64_t zlib_offset =
        builder.add_pattern_payload(200, 0x55);
    const std::vector<ChunkSpec> chunks = {
        {udif_guard::kChunkZero, 0, 96, 0, 0},
        {udif_guard::kChunkRaw, 96, 3, raw_offset, 1536},
        {udif_guard::kChunkZlib, 99, 29, zlib_offset, 200},
    };
    builder.add_mish(build_mish(chunks, 0, 128));
    builder.sector_count = 128;
    return builder.build();
}

inline Bytes build_sample(const std::string& name) {
    if (name == "valid_basic") return build_valid_basic();
    if (name == "valid_multi_table") return build_valid_multi_table();
    if (name == "valid_zero_runs") return build_valid_zero_runs();

    if (name == "mal_tiny") {
        return Bytes(128, 0x00);
    }

    if (name == "mal_koly_bad_magic") {
        Bytes image = make_valid_builder().build();
        patch_koly32(image, kKolyOffMagic, 0xDEADBEEFu);
        return image;
    }
    if (name == "mal_koly_bad_version") {
        Bytes image = make_valid_builder().build();
        patch_koly32(image, kKolyOffVersion, 3u);
        return image;
    }
    if (name == "mal_koly_bad_header_size") {
        Bytes image = make_valid_builder().build();
        patch_koly32(image, kKolyOffHeaderSize, 0u);
        return image;
    }
    if (name == "mal_koly_overflow") {
        Bytes image = make_valid_builder().build();
        patch_koly64(image, kKolyOffDataForkOffset,
                     static_cast<std::uint64_t>(-1));
        patch_koly64(image, kKolyOffDataForkLength, 1);
        return image;
    }
    if (name == "mal_koly_beyond_trailer") {
        Bytes image = make_valid_builder().build();
        patch_koly64(image, kKolyOffXmlLength, 100000);
        return image;
    }
    if (name == "mal_forks_overlap") {
        Bytes image = make_valid_builder().build();
        patch_koly64(image, kKolyOffXmlOffset, 64);
        return image;
    }

    if (name == "mal_base64") {
        ImageBuilder builder;
        builder.xml_override =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>\n"
            "<key>resource-fork</key><dict>\n"
            "<key>blkx</key><array><dict>\n"
            "<key>Data</key><data>\n@@@not valid base64@@@\n</data>\n"
            "</dict></array></dict></dict></plist>\n";
        return builder.build();
    }
    if (name == "mal_xml_no_mish") {
        ImageBuilder builder;
        builder.xml_override =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>\n"
            "<key>resource-fork</key><dict>\n"
            "<key>plst</key><array><dict>\n"
            "<key>Data</key><data>\naGVsbG8td29ybGQ=\n</data>\n"
            "</dict></array></dict></dict></plist>\n";
        return builder.build();
    }

    if (name == "mal_mish_bad_magic") {
        ImageBuilder builder = make_valid_builder();
        builder.mish_blobs[0][0] ^= 0xFFu;
        return builder.build();
    }
    if (name == "mal_mish_bad_version") {
        ImageBuilder builder = make_valid_builder();
        put_be32(builder.mish_blobs[0], 4, 2);
        return builder.build();
    }
    if (name == "mal_mish_header_truncated") {
        ImageBuilder builder = make_valid_builder();
        builder.mish_blobs[0].resize(40);
        return builder.build();
    }
    if (name == "mal_mish_table_truncated") {
        ImageBuilder builder;
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 4, 0, 2048},
            {udif_guard::kChunkZlib, 4, 8, 2048, 128},
        };
        builder.add_mish(build_mish(chunks, 0, 12, 6, false));
        builder.sector_count = 12;
        return builder.build();
    }
    if (name == "mal_mish_missing_end") {
        ImageBuilder builder;
        builder.add_pattern_payload(2048, 0x61);
        builder.add_pattern_payload(128, 0x62);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 4, 0, 2048},
            {udif_guard::kChunkZlib, 4, 8, 2048, 128},
            {udif_guard::kChunkBzip2, 12, 4, 2176, 96},
        };
        builder.add_mish(build_mish(chunks, 0, 16, 0, false));
        builder.sector_count = 16;
        return builder.build();
    }
    if (name == "mal_mish_early_end") {
        ImageBuilder builder;
        builder.add_pattern_payload(1024, 0x71);
        builder.add_pattern_payload(64, 0x72);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 2, 0, 1024},
            {udif_guard::kChunkEndMarker, 0, 0, 0, 0},
            {udif_guard::kChunkZlib, 2, 8, 1024, 64},
        };
        builder.add_mish(build_mish(chunks, 0, 10, 3, false));
        builder.sector_count = 10;
        return builder.build();
    }

    if (name == "mal_sector_overlap") {
        ImageBuilder builder;
        builder.add_pattern_payload(512, 0x01);
        builder.add_pattern_payload(512, 0x02);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 10, 0, 512},
            {udif_guard::kChunkRaw, 5, 10, 512, 512},
        };
        builder.add_mish(build_mish(chunks, 0, 20));
        builder.sector_count = 32;
        return builder.build();
    }
    if (name == "mal_sector_exceeds_koly") {
        ImageBuilder builder;
        builder.add_pattern_payload(4096, 0x03);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 64, 0, 4096},
        };
        builder.add_mish(build_mish(chunks, 0, 64));
        builder.sector_count = 32;
        return builder.build();
    }
    if (name == "mal_sector_overflow") {
        ImageBuilder builder;
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkZero, 10, 5, 0, 0},
        };
        builder.add_mish(
            build_mish(chunks, static_cast<std::uint64_t>(-1) - 4, 0));
        builder.sector_count = 100;
        return builder.build();
    }

    if (name == "mal_physical_outside_df") {
        ImageBuilder builder;
        builder.add_pattern_payload(64, 0x04);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 4, 0, 4096},
        };
        builder.add_mish(build_mish(chunks, 0, 4));
        builder.sector_count = 4;
        return builder.build();
    }
    if (name == "mal_physical_overflow") {
        ImageBuilder builder;
        builder.add_pattern_payload(16, 0x05);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 1,
             static_cast<std::uint64_t>(-1), 10},
        };
        builder.add_mish(build_mish(chunks, 0, 1));
        builder.sector_count = 1;
        return builder.build();
    }
    if (name == "mal_physical_alias") {
        ImageBuilder builder;
        builder.add_pattern_payload(1024, 0x07);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkRaw, 0, 1, 0, 1024},
            {udif_guard::kChunkRaw, 1, 1, 0, 1024},
        };
        builder.add_mish(build_mish(chunks, 0, 2));
        builder.sector_count = 2;
        return builder.build();
    }

    if (name == "mal_block_bomb") {
        ImageBuilder builder;
        builder.add_pattern_payload(64, 0x09);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkZlib, 0, 1ULL << 20, 0, 64},
        };
        builder.add_mish(build_mish(chunks, 0, 1ULL << 20));
        builder.sector_count = 1ULL << 20;
        return builder.build();
    }
    if (name == "mal_total_bomb") {
        ImageBuilder builder;
        const std::uint64_t raw_offset =
            builder.add_pattern_payload(512, 0x33);
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkZero, 0, 200000, 0, 0},
            {udif_guard::kChunkRaw, 200000, 1, raw_offset, 512},
        };
        builder.add_mish(build_mish(chunks, 0, 200001));
        builder.sector_count = 200001;
        return builder.build();
    }
    if (name == "mal_unknown_type") {
        ImageBuilder builder;
        builder.add_pattern_payload(32, 0x05);
        const std::vector<ChunkSpec> chunks = {
            {0x12345678u, 0, 2, 0, 32},
        };
        builder.add_mish(build_mish(chunks, 0, 2));
        builder.sector_count = 2;
        return builder.build();
    }
    if (name == "mal_data_chunk_empty") {
        ImageBuilder builder;
        const std::vector<ChunkSpec> chunks = {
            {udif_guard::kChunkZlib, 0, 4, 0, 0},
        };
        builder.add_mish(build_mish(chunks, 0, 4));
        builder.sector_count = 4;
        return builder.build();
    }

    return Bytes();
}

}  // namespace dmgtest

#endif  // UDIF_GUARD_TESTS_SAMPLES_HPP
