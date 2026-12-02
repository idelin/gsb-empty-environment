#include "test_common.h"

using namespace cxl::hdm;

TEST_CASE(validator_accepts_clean_one_way_decoder) {
    HdmCapability cap = hdmt::makeCapability(
        {hdmt::oneWayDecoder(0, 0x10000000ULL, 0x10000000ULL, true)});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.ok());
}

TEST_CASE(validator_rejects_zero_size) {
    HdmCapability cap = hdmt::makeCapability(
        {hdmt::oneWayDecoder(0, 0x10000000ULL, 0, true)});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::SizeIsZero));
}

TEST_CASE(validator_rejects_unaligned_base) {
    HdmCapability cap = hdmt::makeCapability({hdmt::oneWayDecoder(
        0, 0x10000100ULL, HPA_ALIGNMENT_256MB, true)});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::BaseNot256MbAligned));
}

TEST_CASE(validator_rejects_unaligned_size) {
    HdmCapability cap = hdmt::makeCapability(
        {hdmt::oneWayDecoder(0, 0, 0x100000ULL, true)});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::SizeNot256MbAligned));
}

TEST_CASE(validator_rejects_64bit_wrap) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0xFFFFFFFFF0000000ULL, 0x20000000ULL, true);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::AddressRangeWraps64Bit));
}

TEST_CASE(validator_accepts_range_ending_at_top_of_address_space) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0xFFFFFFFFF0000000ULL, 0x10000000ULL, true);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(!r.contains(HdmCode::AddressRangeWraps64Bit));
}

TEST_CASE(validator_rejects_overlapping_committed_ranges) {
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0, 0x20000000ULL, true),
        hdmt::oneWayDecoder(1, 0x20000000ULL, 0x20000000ULL, true),
    });
    // Adjacent ranges are fine.
    CHECK(validateDecoderSet(cap).ok());

    HdmCapability overlap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0, 0x20000000ULL, true),
        hdmt::oneWayDecoder(1, 0x18000000ULL, 0x20000000ULL, true),
    });
    ValidationReport r = validateDecoderSet(overlap);
    CHECK(r.contains(HdmCode::HpaRangeOverlap));
}

TEST_CASE(validator_ignores_uncommitted_overlap) {
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x10000000ULL, 0x20000000ULL, true),
        hdmt::oneWayDecoder(1, 0x10000000ULL, 0x20000000ULL, false),
    });
    CHECK(validateDecoderSet(cap).ok());
}

TEST_CASE(validator_rejects_reserved_iw_code) {
    DecoderConfig dec = hdmt::makeDecoder(
        0, 0, HPA_ALIGNMENT_256MB,
        hdmt::makeFields(0, /*iw=*/8, true), 0x1ULL);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::InvalidInterleaveWays));
}

TEST_CASE(validator_rejects_ig_code_outside_defined_range) {
    DecoderConfig dec = hdmt::makeDecoder(
        0, 0, HPA_ALIGNMENT_256MB,
        hdmt::makeFields(/*ig=*/16, 0, true), 0x1ULL);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::InvalidInterleaveGranularity));
}

TEST_CASE(validator_rejects_target_count_mismatch) {
    // 4-way decoder but only 2 target ports listed.
    DecoderConfig dec = hdmt::makeDecoder(
        0, 0, 0x40000000ULL, hdmt::makeFields(0, /*iw=*/2, true),
        0b0011ULL);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::TargetCountMismatch));
}

TEST_CASE(validator_accepts_matching_target_count) {
    DecoderConfig dec = hdmt::makeDecoder(
        0, 0, 0x40000000ULL, hdmt::makeFields(0, /*iw=*/2, true),
        0b1111ULL);
    HdmCapability cap = hdmt::makeCapability({dec});
    CHECK(validateDecoderSet(cap).ok());
}

TEST_CASE(granularity_ways_stride_within_minimum_decoder_size) {
    // The largest legal stride (IG=15 -> 8MB, 16 ways -> 128MB) must fit in
    // the smallest legal decoder size (256MB), so the hardware invariant
    // "granularity * ways <= decoder size" is always satisfiable for
    // spec-aligned decoders. Lock this relationship down explicitly.
    const std::uint64_t g = interleaveGranularityBytes(15);
    CHECK_EQ(g, 8ULL * 1024 * 1024);
    CHECK(g * 16 <= HPA_ALIGNMENT_256MB);
}

TEST_CASE(validator_rejects_endpoint_multiway) {
    DecoderConfig dec = hdmt::makeDecoder(
        0, 0, 0x40000000ULL, hdmt::makeFields(0, /*iw=*/2, true),
        0b1111ULL);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap, /*is_endpoint=*/true,
                                            0x40000000ULL);
    CHECK(r.contains(HdmCode::EndpointMustBeOneWay));
}

TEST_CASE(validator_rejects_reserved_control_bits) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0, HPA_ALIGNMENT_256MB, true);
    dec.raw_control |= CTRL_RESERVED_MASK;
    dec.control = decodeControl(dec.raw_control);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::ReservedControlBitsSet));
}

TEST_CASE(validator_rejects_commit_state_conflict) {
    DecoderControlFields f = hdmt::makeFields(0, 0, /*committed=*/false);
    f.committing = true;
    DecoderConfig dec = hdmt::makeDecoder(0, 0, HPA_ALIGNMENT_256MB, f, 0);
    HdmCapability cap = hdmt::makeCapability({dec});
    ValidationReport r = validateDecoderSet(cap);
    CHECK(r.contains(HdmCode::CommitStateConflict));
}

TEST_CASE(endpoint_requires_prefix_commit_order) {
    const std::uint64_t MB256 = HPA_ALIGNMENT_256MB;
    // Decoder 0 uncommitted while decoder 1 is committed -> gap/skip.
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x40000000ULL, MB256, false),
        hdmt::oneWayDecoder(1, 0x40000000ULL, MB256, true),
    });
    ValidationReport r = validateDecoderSet(cap, true, 4 * MB256);
    CHECK(r.contains(HdmCode::DpaGapInCommitOrder));
}

TEST_CASE(endpoint_rejects_gap_after_committed_prefix) {
    const std::uint64_t MB256 = HPA_ALIGNMENT_256MB;
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x40000000ULL, MB256, true),
        // Decoder 1 skipped; decoder 2 committed out of order.
        hdmt::oneWayDecoder(1, 0x40000000ULL, MB256, false),
        hdmt::oneWayDecoder(2, 0x40000000ULL, MB256, true),
    });
    ValidationReport r = validateDecoderSet(cap, true, 4 * MB256);
    CHECK(r.contains(HdmCode::DpaGapInCommitOrder));
}

TEST_CASE(endpoint_accepts_contiguous_prefix) {
    const std::uint64_t MB256 = HPA_ALIGNMENT_256MB;
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x40000000ULL, MB256, true),
        hdmt::oneWayDecoder(1, 0x40000000ULL, MB256, true),
        hdmt::oneWayDecoder(2, 0x40000000ULL, MB256, false),
    });
    ValidationReport r = validateDecoderSet(cap, true, 4 * MB256);
    CHECK(r.ok());
}

TEST_CASE(endpoint_rejects_dpa_exceeding_capacity) {
    const std::uint64_t MB256 = HPA_ALIGNMENT_256MB;
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x40000000ULL, 2 * MB256, true)});
    ValidationReport r = validateDecoderSet(cap, true, MB256);
    CHECK(r.contains(HdmCode::DpaExceedsDeviceCapacity));
}
