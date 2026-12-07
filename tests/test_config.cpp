#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace uwb_sts;
using namespace uwb_test;

UWB_TEST_CASE(config_mode_codes_and_segment_counts) {
    UWB_CHECK_EQ(stsSegmentCountForMode(StsMode::Sp0), 0u);
    UWB_CHECK_EQ(stsSegmentCountForMode(StsMode::Sp1), 1u);
    UWB_CHECK_EQ(stsSegmentCountForMode(StsMode::Sp2), 2u);
    UWB_CHECK_EQ(stsSegmentCountForMode(StsMode::Sp3), 3u);

    UWB_CHECK(stsModeFromCode(0).has_value());
    UWB_CHECK(stsModeFromCode(3).has_value());
    UWB_CHECK(!stsModeFromCode(4).has_value());
    UWB_CHECK_EQ(stsModeName(StsMode::Sp0), std::string("SP0"));
    UWB_CHECK_EQ(stsModeName(StsMode::Sp3), std::string("SP3"));
}

UWB_TEST_CASE(config_canonical_layouts_for_sp1_sp2_sp3) {
    const StsFrameConfig sp1 = makeCanonicalConfig(StsMode::Sp1, {2});
    UWB_CHECK(sp1.isValid());
    UWB_CHECK_EQ(sp1.segment_count, 1u);
    UWB_CHECK_EQ(sp1.totalStsBlocks(), 2u);
    UWB_CHECK_EQ(sp1.totalStsBytes(), 32u);
    UWB_CHECK_EQ(sp1.segments[0].frame_offset_symbols, 128u);
    UWB_CHECK_EQ(sp1.segments[0].duration_symbols, 256u);

    const StsFrameConfig sp2 = makeCanonicalConfig(StsMode::Sp2, {3, 1});
    UWB_CHECK(sp2.isValid());
    UWB_CHECK_EQ(sp2.segment_count, 2u);
    UWB_CHECK_EQ(sp2.totalStsBlocks(), 4u);
    UWB_CHECK_EQ(sp2.segments[0].duration_symbols, 384u);
    UWB_CHECK_EQ(sp2.segments[1].frame_offset_symbols, 576u); // 128 + 384 + 64 gap
    UWB_CHECK_EQ(sp2.segments[1].duration_symbols, 128u);

    const StsFrameConfig sp3 = makeCanonicalConfig(StsMode::Sp3, {2, 1, 2});
    UWB_CHECK(sp3.isValid());
    UWB_CHECK_EQ(sp3.segment_count, 3u);
    UWB_CHECK_EQ(sp3.totalStsBlocks(), 5u);
    UWB_CHECK_EQ(sp3.totalStsBytes(), 80u);
    UWB_CHECK_EQ(sp3.segments[1].frame_offset_symbols, 448u); // 128 + 256 + 64
    UWB_CHECK_EQ(sp3.segments[2].frame_offset_symbols, 640u); // 448 + 128 + 64

    const StsFrameConfig sp0 = makeCanonicalConfig(StsMode::Sp0, {});
    UWB_CHECK(sp0.isValid());
    UWB_CHECK_EQ(sp0.totalStsBlocks(), 0u);
}

UWB_TEST_CASE(config_descriptor_serialize_deserialize_roundtrip) {
    StsFrameConfig config;
    config.mode = StsMode::Sp3;
    config.segment_count = 3;
    config.segments[0] = StsSegmentLayout{100, 256, 2};
    config.segments[1] = StsSegmentLayout{1000, 128, 1};
    config.segments[2] = StsSegmentLayout{2000, 256, 2};
    UWB_CHECK(config.isValid());

    const std::vector<std::uint8_t> bytes = config.serialize();
    UWB_CHECK_EQ(bytes.size(), kConfigDescriptorSize);

    const auto restored = StsFrameConfig::deserialize(bytes);
    UWB_CHECK(restored.has_value());
    if (restored.has_value()) {
        UWB_CHECK(restored->mode == config.mode);
        UWB_CHECK_EQ(restored->segment_count, config.segment_count);
        for (std::uint8_t i = 0; i < 3; ++i) {
            UWB_CHECK(restored->segments[i] == config.segments[i]);
        }
        UWB_CHECK(restored->isValid());
    }

    UWB_CHECK(!StsFrameConfig::deserialize(bytes.data(), bytes.size() - 1).has_value());
    UWB_CHECK(!StsFrameConfig::deserialize(nullptr, 0).has_value());
    std::vector<std::uint8_t> bad_magic = bytes;
    bad_magic[0] ^= 0xFFu;
    UWB_CHECK(!StsFrameConfig::deserialize(bad_magic).has_value());
    std::vector<std::uint8_t> bad_version = bytes;
    bad_version[4] = 99;
    UWB_CHECK(!StsFrameConfig::deserialize(bad_version).has_value());
}

UWB_TEST_CASE(config_rejects_mode_layout_violations) {
    std::string error;

    StsFrameConfig sp0_with_segment;
    sp0_with_segment.mode = StsMode::Sp0;
    sp0_with_segment.segment_count = 0;
    sp0_with_segment.segments[0] = StsSegmentLayout{0, 128, 1};
    UWB_CHECK(!sp0_with_segment.isValid(&error));
    UWB_CHECK(!error.empty());

    StsFrameConfig count_mismatch = makeCanonicalConfig(StsMode::Sp1, {1});
    count_mismatch.segment_count = 2;
    count_mismatch.segments[1] = StsSegmentLayout{400, 128, 1};
    UWB_CHECK(!count_mismatch.isValid());

    StsFrameConfig duration_mismatch = makeCanonicalConfig(StsMode::Sp1, {1});
    duration_mismatch.segments[0].duration_symbols = 64;
    UWB_CHECK(!duration_mismatch.isValid());

    StsFrameConfig overlap = makeCanonicalConfig(StsMode::Sp2, {1, 1});
    overlap.segments[1].frame_offset_symbols = 130; // inside segment 0 [128, 256)
    UWB_CHECK(!overlap.isValid());

    StsFrameConfig block_count_too_large = makeCanonicalConfig(StsMode::Sp1, {1});
    block_count_too_large.segments[0].sts_blocks = 129;
    block_count_too_large.segments[0].duration_symbols =
        static_cast<std::uint16_t>(129u * kStsSymbolsPerBlock);
    UWB_CHECK(!block_count_too_large.isValid());

    std::vector<std::uint8_t> unknown_mode_bytes =
        makeCanonicalConfig(StsMode::Sp1, {1}).serialize();
    unknown_mode_bytes[5] = 9;
    UWB_CHECK(!StsFrameConfig::deserialize(unknown_mode_bytes).has_value());
}

UWB_TEST_CASE(config_word_packing_and_strict_parsing) {
    UWB_CHECK_EQ(encodeStsConfigWord(makeCanonicalConfig(StsMode::Sp0, {})), 0u);
    UWB_CHECK_EQ(encodeStsConfigWord(makeCanonicalConfig(StsMode::Sp1, {2})), 0x00000009u);
    UWB_CHECK_EQ(encodeStsConfigWord(makeCanonicalConfig(StsMode::Sp2, {3, 1})), 0x0000010Eu);
    UWB_CHECK_EQ(encodeStsConfigWord(makeCanonicalConfig(StsMode::Sp3, {2, 1, 2})), 0x0000810Bu);

    const auto sp1 = parseStsConfigWord(0x00000009u);
    UWB_CHECK(sp1.has_value());
    UWB_CHECK(sp1->mode == StsMode::Sp1);
    UWB_CHECK_EQ(sp1->segments[0].sts_blocks, 2u);

    const auto sp2 = parseStsConfigWord(0x0000010Eu);
    UWB_CHECK(sp2.has_value());
    UWB_CHECK_EQ(sp2->segment_count, 2u);
    UWB_CHECK_EQ(sp2->segments[0].sts_blocks, 3u);
    UWB_CHECK_EQ(sp2->segments[1].sts_blocks, 1u);

    const auto sp3 = parseStsConfigWord(0x0000810Bu);
    UWB_CHECK(sp3.has_value());
    UWB_CHECK(sp3->isValid());
    UWB_CHECK_EQ(sp3->totalStsBlocks(), 5u);

    const auto sp0 = parseStsConfigWord(0);
    UWB_CHECK(sp0.has_value());
    UWB_CHECK(sp0->mode == StsMode::Sp0);

    UWB_CHECK(!parseStsConfigWord(0x00100000u).has_value()); // reserved bit 20
    UWB_CHECK(!parseStsConfigWord(0x00000004u).has_value()); // SP0 with segment count
    UWB_CHECK(!parseStsConfigWord(0xFFFFFFFFu).has_value());
}
