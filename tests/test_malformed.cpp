#include "test_framework.hpp"
#include "xz_builder.hpp"

#include "xz_audit/xz_audit.hpp"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#ifndef XZ_AUDIT_FIXTURE_DIR
#define XZ_AUDIT_FIXTURE_DIR "tests/fixtures"
#endif

using namespace xz_audit;
using namespace xzbuild;

namespace {

AuditResult audit(const Bytes &b, const Limits &limits = Limits{}) {
    return audit_xz(b.data(), b.size(), limits);
}

Bytes payload(std::size_t n, std::uint8_t seed = 7) {
    Bytes p(n);
    for (std::size_t i = 0; i < n; ++i)
        p[i] = static_cast<std::uint8_t>((i * 97 + seed * 31) & 0xFF);
    return p;
}

// Build one complete Block (LZMA2 uncompressed chunks + padding + check) and
// report its Index Unpadded Size.
std::pair<Bytes, std::uint64_t> make_block(const Bytes &p,
                                          std::uint8_t check_type = 4) {
    const Bytes compressed = lzma2_uncompressed(p);
    const Bytes header =
        build_block_header({{0x21, Bytes{0x16}}}, false, 0, false, 0);
    Bytes block = header;
    block.insert(block.end(), compressed.begin(), compressed.end());
    const std::size_t header_plus_data = header.size() + compressed.size();
    const unsigned padding =
        static_cast<unsigned>((4u - (header_plus_data % 4u)) % 4u);
    block.insert(block.end(), padding, 0x00);
    const Bytes check = check_field(p, check_type);
    block.insert(block.end(), check.begin(), check.end());
    const std::uint64_t unpadded =
        static_cast<std::uint64_t>(header.size() + compressed.size() +
                                   check.size());
    return {block, unpadded};
}

} // namespace

XZ_TEST(malformed_empty_and_tiny_inputs) {
    XZ_CHECK_EQ(audit(Bytes{}).code, ErrorCode::InputEmpty);

    const Bytes partial_header = {0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00,
                                 0x00, 0x04};
    XZ_CHECK_EQ(audit(partial_header).code, ErrorCode::Truncated);

    const Bytes zeros(12, 0x00);
    XZ_CHECK_EQ(audit(zeros).code, ErrorCode::BadMagic);

    Bytes bad_crc_header = build_stream({payload(8)}, 4).bytes;
    bad_crc_header[8] ^= 0xFF;
    XZ_CHECK_EQ(audit(bad_crc_header).code, ErrorCode::HeaderCrcMismatch);
}

XZ_TEST(malformed_stream_header_flags_and_magic) {
    Bytes b = build_stream({payload(16)}, 4).bytes;
    flip_byte(b, 0); // magic first byte
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BadMagic);

    b = build_stream({payload(16)}, 4).bytes;
    b[6] = 0x01; // first Flags byte must be zero
    write_u32le(b, 8, crc32_ieee(b.data() + 6, 2));
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BadStreamFlagsReserved);

    b = build_stream({payload(16)}, 4).bytes;
    b[7] = 0x14; // high nibble of second Flags byte is reserved
    write_u32le(b, 8, crc32_ieee(b.data() + 6, 2));
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BadStreamFlagsReserved);

    b = build_stream({payload(16)}, 4).bytes;
    b[7] = 0x02; // reserved/unsupported check type 2
    write_u32le(b, 8, crc32_ieee(b.data() + 6, 2));
    XZ_CHECK_EQ(audit(b).code, ErrorCode::UnsupportedCheckType);
}

XZ_TEST(malformed_stream_footer) {
    Bytes b = build_stream({payload(24)}, 4).bytes;
    flip_byte(b, last_footer_offset(b)); // Footer CRC field
    XZ_CHECK_EQ(audit(b).code, ErrorCode::FooterCrcMismatch);

    b = build_stream({payload(24)}, 4).bytes;
    flip_byte(b, b.size() - 2); // Footer magic 'Y'
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BadMagic);

    // Head/tail Flags disagreement with a valid recomputed Footer CRC.
    b = build_stream({payload(24)}, 1).bytes; // header flags check=CRC32
    const std::size_t footer = last_footer_offset(b);
    b[footer + 9] = 0x04; // footer advertises CRC64
    recompute_last_footer_crc(b);
    XZ_CHECK_EQ(audit(b).code, ErrorCode::StreamFlagsMismatch);

    // Forged Backward Size with recomputed Footer CRC.
    b = build_stream({payload(24)}, 4).bytes;
    const std::size_t f2 = last_footer_offset(b);
    write_u32le(b, f2 + 4, 12345);
    recompute_last_footer_crc(b);
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BackwardSizeMismatch);
}

XZ_TEST(malformed_index_crc_padding_and_records) {
    Bytes b = build_stream({payload(10)}, 4).bytes;
    flip_byte(b, last_footer_offset(b) - 4); // Index CRC field
    XZ_CHECK_EQ(audit(b).code, ErrorCode::IndexCrcMismatch);

    // Forged Unpadded Size record with recomputed Index CRC.
    b = build_stream({payload(10)}, 4).bytes;
    const std::size_t idx = last_index_offset(b);
    XZ_CHECK_EQ(b[idx + 2], 0x22u); // U = 12 + 14 + 8 = 34
    b[idx + 2] = 0x23;
    recompute_last_index_crc(b);
    XZ_CHECK_EQ(audit(b).code, ErrorCode::IndexRecordMismatch);

    // Forged Uncompressed Size in the Index while the Block Header also carries
    // the authoritative optional Uncompressed Size.
    b = build_stream({payload(1234)}, 4, /*header_sizes=*/true).bytes;
    const std::size_t idx2 = last_index_offset(b);
    b[idx2 + 4] ^= 0x01; // low group of the US VLI (1234 -> 1235)
    recompute_last_index_crc(b);
    XZ_CHECK_EQ(audit(b).code, ErrorCode::IndexRecordMismatch);

    // Non-zero Index Padding byte, CRC recomputed so padding check is isolated.
    b = build_stream({payload(110)}, 4).bytes;
    const std::size_t footer = last_footer_offset(b);
    b[footer - 5] = 0x01; // last Index Padding byte
    recompute_last_index_crc(b);
    XZ_CHECK_EQ(audit(b).code, ErrorCode::IndexPaddingNonZero);
}

XZ_TEST(index_count_forgery_both_directions) {
    const auto [block1, u1] = make_block(payload(10));
    const auto [block2, u2] = make_block(payload(20));

    // Two real Blocks but the Index declares one record.
    Bytes blocks = block1;
    blocks.insert(blocks.end(), block2.begin(), block2.end());
    Bytes index_one = build_index({{u1, 10}});
    Bytes forged = assemble_stream(4, blocks, index_one);
    XZ_CHECK_EQ(audit(forged).code, ErrorCode::IndexCountMismatch);

    // One real Block but the Index declares two records.
    Bytes index_two = build_index({{u1, 10}, {u1, 10}});
    Bytes forged2 = assemble_stream(4, block1, index_two);
    XZ_CHECK_EQ(audit(forged2).code, ErrorCode::IndexCountMismatch);
}

XZ_TEST(malformed_vli_fields) {
    const auto [block, u] = make_block(payload(10));

    // Index count VLI truncated (file ends right after the continuation byte).
    Bytes truncated_count = build_stream_header(4);
    truncated_count.insert(truncated_count.end(), block.begin(), block.end());
    truncated_count.push_back(0x00); // Index Indicator
    truncated_count.push_back(0x80);  // incomplete count VLI
    XZ_CHECK_EQ(audit(truncated_count).code, ErrorCode::VliTruncated);

    // Index count VLI needs a tenth byte (9 continuation bytes).
    Bytes overflow_count = build_stream_header(4);
    overflow_count.insert(overflow_count.end(), block.begin(), block.end());
    overflow_count.push_back(0x00);
    const Bytes ten_bytes = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                             0xFF, 0xFF, 0xFF, 0xFF, 0x01};
    overflow_count.insert(overflow_count.end(), ten_bytes.begin(),
                          ten_bytes.end());
    XZ_CHECK_EQ(audit(overflow_count).code, ErrorCode::VliOverflow);

    // Non-canonical Index count encoding (0 as 80 00).
    Bytes noncanon = build_stream_header(4);
    noncanon.insert(noncanon.end(), block.begin(), block.end());
    noncanon.push_back(0x00);
    noncanon.push_back(0x80);
    noncanon.push_back(0x00);
    XZ_CHECK_EQ(audit(noncanon).code, ErrorCode::VliNonCanonical);
}

XZ_TEST(malformed_block_header_structure) {
    // Size code 0x00 is illegal.
    Bytes b = build_stream({payload(16)}, 4).bytes;
    b[12] = 0x00;
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BadBlockHeaderSize);

    // Block Header CRC mismatch.
    b = build_stream({payload(16)}, 4).bytes;
    flip_byte(b, 20); // minimal LZMA2 header H=12 -> CRC at 12+8
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BlockHeaderCrcMismatch);

    // Reserved Block Header Flags bit with recomputed header CRC.
    b = build_stream({payload(16)}, 4).bytes;
    b[13] |= 0x04;
    write_u32le(b, 20, crc32_ieee(b.data() + 12, 8));
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BadBlockHeaderFlags);

    // Declare 4 filters but provide only one filter record before padding.
    const Bytes one_lzma_record = {0x21, 0x01, 0x16};
    const Bytes raw_header = build_raw_block_header(0x03, one_lzma_record);
    Bytes f = build_stream_header(4);
    f.insert(f.end(), raw_header.begin(), raw_header.end());
    f.insert(f.end(), 128, 0xAA);
    const AuditResult r = audit(f);
    XZ_CHECK(!r.ok);
    XZ_CHECK(r.code == ErrorCode::VliTruncated ||
             r.code == ErrorCode::FilterTruncated ||
             r.code == ErrorCode::VliOverflow);

    // LZMA2 not at chain end: [LZMA2, filter id 0x03 with no properties].
    const Bytes bad_chain_header = build_block_header(
        {{0x21, Bytes{0x16}}, {0x03, Bytes{}}}, false, 0, false, 0);
    f = build_stream_header(4);
    f.insert(f.end(), bad_chain_header.begin(), bad_chain_header.end());
    f.insert(f.end(), 256, 0xBB);
    XZ_CHECK_EQ(audit(f).code, ErrorCode::Lzma2NotLast);

    // LZMA2 properties size != 1.
    const Bytes bad_props_header =
        build_block_header({{0x21, Bytes{0x16, 0x00}}}, false, 0, false, 0);
    f = build_stream_header(4);
    f.insert(f.end(), bad_props_header.begin(), bad_props_header.end());
    f.insert(f.end(), 256, 0xCC);
    XZ_CHECK_EQ(audit(f).code, ErrorCode::BadLzma2Properties);

    // LZMA2 dictionary byte out of legal range (> 40).
    const Bytes bad_dict_header =
        build_block_header({{0x21, Bytes{41}}}, false, 0, false, 0);
    f = build_stream_header(4);
    f.insert(f.end(), bad_dict_header.begin(), bad_dict_header.end());
    f.insert(f.end(), 256, 0xDD);
    XZ_CHECK_EQ(audit(f).code, ErrorCode::BadLzma2Properties);
}

XZ_TEST(optional_compressed_size_huge_is_rejected) {
    // Header declares a gigantic Compressed Size while the real LZMA2 stream
    // is tiny; the actual-vs-declared cross-check must reject it.
    const Bytes real_compressed = lzma2_uncompressed(payload(8));
    const Bytes header = build_block_header(
        {{0x21, Bytes{0x16}}}, true, kVliMaxValue, false, 0);
    Bytes f = build_stream_header(4);
    f.insert(f.end(), header.begin(), header.end());
    f.insert(f.end(), real_compressed.begin(), real_compressed.end());
    const AuditResult r = audit(f);
    XZ_CHECK(!r.ok);
    XZ_CHECK(r.code == ErrorCode::BlockSizeMismatch ||
             r.code == ErrorCode::OptionalSizeOverflow ||
             r.code == ErrorCode::Truncated);
}

XZ_TEST(block_padding_nonzero_detected) {
    // payload(5) -> H=12, C=9, H+C=21 -> 3 Block Padding bytes at offset 33.
    Bytes b = build_stream({payload(5)}, 4).bytes;
    XZ_CHECK_EQ(b.size() > 35u, true);
    b[33] = 0x01;
    XZ_CHECK_EQ(audit(b).code, ErrorCode::BlockPaddingNonZero);
}

XZ_TEST(stream_padding_alignment_and_trailing_smuggling) {
    const Bytes good = build_stream({payload(32)}, 4).bytes;

    Bytes bad_padding = good;
    bad_padding.insert(bad_padding.end(), 6, 0x00); // not multiple of four
    XZ_CHECK_EQ(audit(bad_padding).code, ErrorCode::StreamPaddingInvalid);

    Bytes smuggle = good;
    const Bytes junk = {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11, 0x22, 0x33,
                       0x41, 0x42, 0x43, 0x44};
    smuggle.insert(smuggle.end(), junk.begin(), junk.end());
    XZ_CHECK_EQ(audit(smuggle).code, ErrorCode::TrailingData);

    // Appending a truncated second Stream is rejected.
    const Bytes second = build_stream({payload(8)}, 1).bytes;
    Bytes truncated_second = good;
    truncated_second.insert(truncated_second.end(), second.begin(),
                             second.begin() + 8);
    XZ_CHECK_EQ(audit(truncated_second).code, ErrorCode::Truncated);

    // Appending a full second Stream with a corrupt Header CRC is rejected.
    Bytes two = concatenate({good, second});
    two[good.size() + 8] ^= 0xFF;
    XZ_CHECK_EQ(audit(two).code, ErrorCode::HeaderCrcMismatch);
}

XZ_TEST(decompression_bomb_ratio_and_limits) {
    // Tiny real Block with an Index claiming ~100 MiB uncompressed.
    const Bytes p = payload(10);
    const auto [block, u] = make_block(p, 4);
    const Bytes huge_us_index = build_index({{u, 100u * 1024u * 1024u}});
    const Bytes bomb = assemble_stream(4, block, huge_us_index);

    Limits ratio_limits;
    ratio_limits.max_block_uncompressed = 2ULL * 1024 * 1024 * 1024;
    ratio_limits.max_total_uncompressed = 2ULL * 1024 * 1024 * 1024;
    ratio_limits.max_block_expansion_ratio = 10;
    ratio_limits.max_total_expansion_ratio = 10;
    XZ_CHECK_EQ(audit(bomb, ratio_limits).code,
                ErrorCode::ExpansionRatioExceeded);

    Limits abs_limits;
    abs_limits.max_block_uncompressed = 1024;
    abs_limits.max_block_expansion_ratio = 0;
    XZ_CHECK_EQ(audit(bomb, abs_limits).code,
                ErrorCode::UncompressedLimitExceeded);

    // A real highly-compressed golden file trips a tight ratio policy.
    bool opened = false;
    const std::string path =
        std::string(XZ_AUDIT_FIXTURE_DIR) + "/golden/golden_crc32_zeros_200k.xz";
    std::ifstream file(path, std::ios::binary);
    opened = static_cast<bool>(file);
    XZ_CHECK(opened);
    Bytes golden((std::istreambuf_iterator<char>(file)),
                 std::istreambuf_iterator<char>());
    Limits tight_ratio;
    tight_ratio.max_block_expansion_ratio = 10;
    tight_ratio.max_total_expansion_ratio = 10;
    const AuditResult r = audit(golden, tight_ratio);
    XZ_CHECK(!r.ok);
    XZ_CHECK_EQ(r.code, ErrorCode::ExpansionRatioExceeded);
}

XZ_TEST(truncation_sweep_never_accepts_or_crashes) {
    const Bytes good = build_stream({payload(200)}, 4).bytes;
    const std::size_t cuts[] = {1, 6, 11, 12, 24, 30, 40, good.size() / 2,
                                good.size() - 13, good.size() - 1};
    for (std::size_t cut : cuts) {
        if (cut > good.size()) continue;
        Bytes t(good.begin(), good.begin() + static_cast<long>(cut));
        const AuditResult r = audit(t);
        XZ_CHECK(!r.ok);
        XZ_CHECK(r.code != ErrorCode::Ok);
    }
}

XZ_TEST(random_mutation_sweep_is_safe) {
    const Bytes good = build_stream({payload(200)}, 4).bytes;
    std::uint64_t state = 0x123456789ABCDEF0ULL;
    auto rnd = [&state]() -> std::uint64_t {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    for (int i = 0; i < 120; ++i) {
        Bytes mutated = good;
        const std::size_t offset =
            static_cast<std::size_t>(rnd() % mutated.size());
        mutated[offset] = static_cast<std::uint8_t>(
            mutated[offset] ^ static_cast<std::uint8_t>(rnd() & 0xFFu));
        if (i % 7 == 0) {
            mutated.resize(static_cast<std::size_t>(rnd() % mutated.size()));
        }
        const AuditResult result = audit(mutated);
        XZ_CHECK(static_cast<int>(result.code) >= 0);
    }

    // audit_file() smoke test against a committed golden fixture.
    const AuditResult from_file = audit_file(
        std::string(XZ_AUDIT_FIXTURE_DIR) + "/golden/golden_crc64_repeat.xz");
    XZ_CHECK(from_file.ok);
}
