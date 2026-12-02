#include "test_common.h"

using namespace cxl::hdm;

namespace {

DecoderConfig interleavedDecoder(int index,
                                 std::uint64_t base,
                                 std::uint64_t size,
                                 std::uint8_t ig,
                                 std::uint8_t iw,
                                 std::uint64_t targets) {
    return hdmt::makeDecoder(
        index, base, size, hdmt::makeFields(ig, iw, true), targets);
}

}  // namespace

TEST_CASE(route_one_way_identity_mapping) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0x10000000ULL, 0x10000000ULL, true);
    auto r = routeHpa(dec, 0x10000000ULL + 0x1234ULL);
    CHECK(r.ok());
    CHECK_EQ(r.value().decoder_index, 0);
    CHECK_EQ(r.value().target_port, 0u);
    CHECK_EQ(r.value().dpa_offset, 0x1234ULL);
}

TEST_CASE(route_rejects_hpa_outside_decoder) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0x10000000ULL, 0x10000000ULL, true);
    auto r = routeHpa(dec, 0x20000000ULL);
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::HpaNotMapped);
}

TEST_CASE(route_accepts_last_byte_and_rejects_uncommitted) {
    DecoderConfig dec = hdmt::oneWayDecoder(
        0, 0x10000000ULL, 0x10000000ULL, true);
    const std::uint64_t last =
        0x10000000ULL + 0x10000000ULL - 1ULL;
    auto ok = routeHpa(dec, last);
    CHECK(ok.ok());
    CHECK_EQ(ok.value().dpa_offset, 0xFFFFFFFULL);

    DecoderConfig off = hdmt::oneWayDecoder(
        0, 0x10000000ULL, 0x10000000ULL, false);
    auto blocked = routeHpa(off, 0x10000000ULL);
    CHECK(!blocked.ok());
    CHECK_EQ(blocked.error().code, HdmCode::HpaNotMapped);
}

TEST_CASE(route_two_way_xormap_sequence) {
    // IG=0 (256B), 2-way. Per the CXL xormap (y = index / 8) the sequence
    // is 0,1,0,1,0,1,0,1 over the first 8 granularity blocks.
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 0, /*iw=*/1, 0b11ULL);
    const unsigned expected[8] = {0, 1, 0, 1, 0, 1, 0, 1};
    for (unsigned i = 0; i < 8; ++i) {
        auto r = routeHpa(dec, static_cast<std::uint64_t>(i) * 256ULL);
        CHECK(r.ok());
        CHECK_EQ(r.value().target_port, expected[i]);
    }
    CHECK_EQ(routeHpa(dec, 256).value().dpa_offset, 128ULL);
}

TEST_CASE(route_two_way_xormap_y_term_flips_target) {
    // The y term of the xormap flips once the granularity index crosses the
    // 256-block byte boundary (index 256 -> HPA offset 256 * 256B = 64KiB).
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 0, /*iw=*/1, 0b11ULL);
    CHECK_EQ(routeHpa(dec, 0).value().target_port, 0u);
    CHECK_EQ(routeHpa(dec, 256 * 256ULL).value().target_port, 1u);
    CHECK_EQ(routeHpa(dec, 257 * 256ULL).value().target_port, 0u);
}

TEST_CASE(route_four_way_xormap_sequence) {
    // CXL xormap 4-way: bit0 alternates every block, bit1 every two blocks.
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 0, /*iw=*/2, 0b1111ULL);
    const unsigned expected[8] = {0, 1, 0, 1, 2, 3, 2, 3};
    for (unsigned i = 0; i < 8; ++i) {
        auto r = routeHpa(dec, static_cast<std::uint64_t>(i) * 256ULL);
        CHECK(r.ok());
        CHECK_EQ(r.value().target_port, expected[i]);
    }
}

TEST_CASE(route_eight_way_xormap_sequence) {
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 0, /*iw=*/3, 0xFFULL);
    const unsigned expected[8] = {0, 1, 0, 1, 2, 3, 2, 3};
    for (unsigned i = 0; i < 8; ++i) {
        auto r = routeHpa(dec, static_cast<std::uint64_t>(i) * 256ULL);
        CHECK(r.ok());
        CHECK_EQ(r.value().target_port, expected[i]);
    }
}

TEST_CASE(route_sixteen_way_xormap_sequence) {
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x40000000ULL, 0, /*iw=*/4, 0xFFFFULL);
    const unsigned expected[16] = {0, 1, 0, 1, 2, 3, 2, 3,
                                   0, 1, 0, 1, 2, 3, 2, 3};
    for (unsigned i = 0; i < 16; ++i) {
        auto r = routeHpa(dec, static_cast<std::uint64_t>(i) * 256ULL);
        CHECK(r.ok());
        CHECK_EQ(r.value().target_port, expected[i]);
    }
}

TEST_CASE(route_three_way_modulo_map) {
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 0, /*iw=*/5, 0b111ULL);
    for (unsigned i = 0; i < 9; ++i) {
        auto r = routeHpa(dec, static_cast<std::uint64_t>(i) * 256ULL);
        CHECK(r.ok());
        CHECK_EQ(r.value().target_port, i % 3);
    }
}

TEST_CASE(route_twelve_way_modulo_map) {
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x40000000ULL, 0, /*iw=*/7,
        (1u << 12) - 1u);
    for (unsigned i = 0; i < 24; ++i) {
        auto r = routeHpa(dec, static_cast<std::uint64_t>(i) * 256ULL);
        CHECK(r.ok());
        CHECK_EQ(r.value().target_port, i % 12);
    }
}

TEST_CASE(route_respects_granularity) {
    // IG=1 (512B), 2-way: consecutive 256B sub-blocks share a target.
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 1, /*iw=*/1, 0b11ULL);
    auto a = routeHpa(dec, 0);
    auto b = routeHpa(dec, 256);
    CHECK(a.ok() && b.ok());
    CHECK_EQ(a.value().target_port, b.value().target_port);
    auto c = routeHpa(dec, 512);
    CHECK(c.ok());
    CHECK(c.value().target_port != a.value().target_port);
}

TEST_CASE(route_rejects_disabled_target) {
    // 2-way decoder but target 1 missing from the target list.
    DecoderConfig dec = interleavedDecoder(
        0, 0, 0x10000000ULL, 0, /*iw=*/1, 0b01ULL);
    auto r = routeHpa(dec, 256);  // index 1 -> target 1
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::UnknownTargetPort);
}

TEST_CASE(route_selects_owning_decoder_from_set) {
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x10000000ULL, 0x10000000ULL, true),
        hdmt::oneWayDecoder(1, 0x20000000ULL, 0x10000000ULL, true),
    });
    auto r = routeHpa(cap, 0x28000000ULL);
    CHECK(r.ok());
    CHECK_EQ(r.value().decoder_index, 1);
    CHECK_EQ(r.value().dpa_offset, 0x8000000ULL);

    auto miss = routeHpa(cap, 0x40000000ULL);
    CHECK(!miss.ok());
    CHECK_EQ(miss.error().code, HdmCode::HpaNotMapped);
}

TEST_CASE(route_reports_overlap_as_security_error) {
    HdmCapability cap = hdmt::makeCapability({
        hdmt::oneWayDecoder(0, 0x10000000ULL, 0x20000000ULL, true),
        hdmt::oneWayDecoder(1, 0x18000000ULL, 0x20000000ULL, true),
    });
    auto r = routeHpa(cap, 0x1C000000ULL);
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::HpaRangeOverlap);
}
