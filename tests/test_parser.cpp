#include "test_common.h"

using namespace cxl::hdm;

TEST_CASE(parser_round_trip_single_decoder) {
    auto fields = hdmt::makeFields(/*ig=*/2, /*iw=*/1, /*committed=*/true);
    DecoderConfig dec =
        hdmt::makeDecoder(0, 0x40000000ULL, 0x10000000ULL, fields,
                          /*target_list=*/0b11ULL);
    HdmCapability cap = hdmt::makeCapability({dec});

    std::vector<Byte> image = hdmt::makeImage(cap);
    CHECK_EQ(image.size(), requiredImageSize(1));

    auto parsed = parseHdmImage(image.data(), image.size());
    CHECK(parsed.ok());
    const HdmCapability& got = parsed.value();
    CHECK_EQ(got.dvsec_id, HDM_DECODER_DVSEC_ID);
    CHECK_EQ(got.revision, 2);
    CHECK(got.decoder_enable);
    CHECK_EQ(got.decoders.size(), 1u);
    const DecoderConfig& d = got.decoders[0];
    CHECK_EQ(d.hpa_base, 0x40000000ULL);
    CHECK_EQ(d.hpa_size, 0x10000000ULL);
    CHECK_EQ(d.control.interleave_granularity, 2);
    CHECK_EQ(d.control.interleave_ways, 1);
    CHECK(d.control.committed);
    CHECK_EQ(d.target_list_low, 0b11ULL);
}

TEST_CASE(parser_rejects_truncated_image) {
    std::vector<Byte> tiny(8, 0);
    auto r = parseHdmImage(tiny.data(), tiny.size());
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::TruncatedImage);
}

TEST_CASE(parser_rejects_partial_block) {
    std::vector<Byte> image(OFF_DECODER_BLOCKS + 10, 0);
    auto r = parseHdmImage(image.data(), image.size());
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::TruncatedImage);
}

TEST_CASE(parser_rejects_foreign_dvsec) {
    HdmCapability cap = hdmt::makeCapability({hdmt::oneWayDecoder(
        0, 0, HPA_ALIGNMENT_256MB, true)});
    cap.dvsec_id = 0x0006;  // not the HDM decoder DVSEC
    std::vector<Byte> image = buildHdmImage(cap);
    auto r = parseHdmImage(image.data(), image.size());
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::UnsupportedCapability);
}

TEST_CASE(parser_rejects_bad_revision) {
    HdmCapability cap = hdmt::makeCapability({hdmt::oneWayDecoder(
        0, 0, HPA_ALIGNMENT_256MB, true)});
    cap.revision = 1;
    std::vector<Byte> image = buildHdmImage(cap);
    auto r = parseHdmImage(image.data(), image.size());
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::UnsupportedRevision);
}

TEST_CASE(parser_decodes_64bit_base_and_size) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0x7FFFFFFFF0000000ULL, 0x10000000ULL, true);
    HdmCapability cap = hdmt::makeCapability({dec});
    std::vector<Byte> image = buildHdmImage(cap);
    auto r = parseHdmImage(image.data(), image.size());
    CHECK(r.ok());
    CHECK_EQ(r.value().decoders[0].hpa_base, 0x7FFFFFFFF0000000ULL);
    CHECK_EQ(r.value().decoders[0].hpa_size, 0x10000000ULL);
}

TEST_CASE(control_field_encode_decode_roundtrip) {
    DecoderControlFields f;
    f.interleave_granularity = 9;
    f.interleave_ways = 7;  // 12-way
    f.target_type = 1;
    f.commit = true;
    f.committing = true;
    f.committed = false;
    f.lock_on_commit = true;
    f.commit_timeout = 0x1AA;
    const std::uint32_t raw = encodeControl(f);
    DecoderControlFields back = decodeControl(raw);
    CHECK_EQ(back.interleave_granularity, 9);
    CHECK_EQ(back.interleave_ways, 7);
    CHECK_EQ(back.target_type, 1);
    CHECK(back.commit);
    CHECK(back.committing);
    CHECK(!back.committed);
    CHECK(back.lock_on_commit);
    CHECK_EQ(back.commit_timeout, 0x1AA);
    CHECK(!back.reserved_bits_set);
}

TEST_CASE(parser_flags_reserved_control_bits) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0, HPA_ALIGNMENT_256MB, true);
    dec.raw_control |= CTRL_RESERVED_MASK;
    HdmCapability cap = hdmt::makeCapability({dec});
    std::vector<Byte> image = buildHdmImage(cap);
    auto r = parseHdmImage(image.data(), image.size());
    CHECK(r.ok());
    CHECK(r.value().decoders[0].control.reserved_bits_set);
}

TEST_CASE(ig_iw_code_tables) {
    CHECK_EQ(interleaveGranularityBytes(0), 256ULL);
    CHECK_EQ(interleaveGranularityBytes(1), 512ULL);
    CHECK_EQ(interleaveGranularityBytes(8), 65536ULL);
    CHECK_EQ(interleaveGranularityBytes(15), 0x800000ULL);  // 8 MiB
    CHECK_EQ(interleaveGranularityBytes(16), 0ULL);
    for (unsigned code = 0; code < 8; ++code) {
        CHECK(isValidInterleaveWaysCode(static_cast<std::uint8_t>(code)));
    }
    CHECK(!isValidInterleaveWaysCode(static_cast<std::uint8_t>(8)));
    CHECK_EQ(interleaveWaysCount(0), 1u);
    CHECK_EQ(interleaveWaysCount(4), 16u);
    CHECK_EQ(interleaveWaysCount(5), 3u);
    CHECK_EQ(interleaveWaysCount(7), 12u);
    CHECK_EQ(interleaveWaysCount(8), 0u);
}
