#include <array>
#include <cstdint>

#include "test_framework.h"
#include "zfsv/blkptr.h"

using zfsv::BlkptrInfo;
using zfsv::parse_blkptr;

TEST_CASE(blkptr_encode_parse_roundtrip) {
    BlkptrInfo bp;
    bp.empty = false;
    bp.dva[0].empty = false;
    bp.dva[0].asize_raw = 0x1234;
    bp.dva[0].vdev = 7;
    bp.dva[0].grid = 3;
    bp.dva[0].gang = true;
    bp.dva[0].offset_raw = 0x1ABCDEF;
    bp.dva[1].empty = false;
    bp.dva[1].asize_raw = 0x55;
    bp.dva[1].vdev = 2;
    bp.dva[1].offset_raw = 0x999;
    bp.lsize_raw = 0x1F;
    bp.psize_raw = 0x0F;
    bp.comp = 2;
    bp.embedded = true;
    bp.cksum = zfsv::kChecksumSha256;
    bp.type = 11;
    bp.lvl = 5;
    bp.dedup = true;
    bp.byteorder = true;
    bp.phys_birth = 41;
    bp.birth = 42;
    bp.fill = 100;
    bp.cksum_words = {{1, 2, 3, 4}};

    std::array<uint8_t, zfsv::kBlkptrSize> raw{};
    zfsv::encode_blkptr(bp, raw.data());
    const BlkptrInfo got = parse_blkptr(raw.data());

    CHECK(!got.empty);
    CHECK_EQ_U64(got.dva[0].asize_raw, 0x1234);
    CHECK_EQ_U64(got.dva[0].vdev, 7);
    CHECK_EQ_U64(got.dva[0].grid, 3);
    CHECK(got.dva[0].gang);
    CHECK_EQ_U64(got.dva[0].offset_raw, 0x1ABCDEF);
    CHECK_EQ_U64(got.dva[1].asize_raw, 0x55);
    CHECK_EQ_U64(got.dva[1].vdev, 2);
    CHECK_EQ_U64(got.dva[1].offset_raw, 0x999);
    CHECK(got.dva[2].empty);
    CHECK_EQ_U64(got.lsize_raw, 0x1F);
    CHECK_EQ_U64(got.psize_raw, 0x0F);
    CHECK_EQ_U64(got.comp, 2);
    CHECK(got.embedded);
    CHECK_EQ_U64(got.cksum, zfsv::kChecksumSha256);
    CHECK_EQ_U64(got.type, 11);
    CHECK_EQ_U64(got.lvl, 5);
    CHECK(got.dedup);
    CHECK(got.byteorder);
    CHECK_EQ_U64(got.phys_birth, 41);
    CHECK_EQ_U64(got.birth, 42);
    CHECK_EQ_U64(got.fill, 100);
    CHECK(got.cksum_words == bp.cksum_words);
    CHECK_EQ_U64(got.lsize_bytes(), (0x1F + 1) * 512);
    CHECK_EQ_U64(got.psize_bytes(), (0x0F + 1) * 512);
}

TEST_CASE(blkptr_empty_detection) {
    std::array<uint8_t, zfsv::kBlkptrSize> raw{};
    CHECK(parse_blkptr(raw.data()).empty);
    // Birth txg alone makes a blkptr non-empty (BP_IS_EMPTY semantics).
    zfsv::write_le64(raw.data() + 80, 9);
    CHECK(!parse_blkptr(raw.data()).empty);
}

TEST_CASE(blkptr_gang_bit_lives_in_offset_word) {
    BlkptrInfo bp;
    bp.empty = false;
    bp.dva[0].empty = false;
    bp.dva[0].asize_raw = 1;
    bp.dva[0].offset_raw = 0x100;
    bp.dva[0].gang = true;
    std::array<uint8_t, zfsv::kBlkptrSize> raw{};
    zfsv::encode_blkptr(bp, raw.data());
    // Bit 63 of dva word 1 (bytes 8..15 of the blkptr).
    CHECK_EQ_U64(zfsv::read_le64(raw.data() + 8) >> 63, 1);
    const BlkptrInfo got = parse_blkptr(raw.data());
    CHECK(got.dva[0].gang);
    CHECK_EQ_U64(got.dva[0].offset_raw, 0x100);
}

TEST_CASE(blkptr_metadata_type_classification) {
    CHECK(!zfsv::is_metadata_type(0));    // DMU_OT_NONE
    CHECK(zfsv::is_metadata_type(11));    // DMU_OT_OBJSET
    CHECK(zfsv::is_metadata_type(1));     // DMU_OT_OBJECT_DIRECTORY
    CHECK(!zfsv::is_metadata_type(0x40)); // DMU_OTN_* user types
    CHECK(!zfsv::is_metadata_type(0x80));
}
