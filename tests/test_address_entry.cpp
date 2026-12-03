#include "iopmp/iopmp_policy.hpp"
#include "test_framework.hpp"

using namespace iopmp;

namespace {

AddressGeometry geom32() {
    return AddressGeometry::create(32, 0).value();
}

}  // namespace

TEST_CASE(geometry_rejects_invalid_width_and_granule) {
    REQUIRE(!AddressGeometry::create(3, 0));
    REQUIRE(AddressGeometry::create(3, 0).status() ==
            Status::UnsupportedGeometry);
    REQUIRE(!AddressGeometry::create(16, 20));
}

TEST_CASE(tor_encodes_and_decodes_aligned_region) {
    auto geom = geom32();
    auto low = encodeTorTop(0x1000, geom);
    auto high = encodeTorTop(0x2000, geom);
    REQUIRE(low);
    REQUIRE(high);
    auto region = decodeRegion(AddressMode::Tor, high.value(), low.value(),
                               geom);
    REQUIRE(region);
    REQUIRE(region.value().base == 0x1000);
    REQUIRE(region.value().top == 0x2000);
}

TEST_CASE(tor_rejects_misaligned_top) {
    auto geom = geom32();
    auto bad = encodeTorTop(0x1001, geom);
    REQUIRE(!bad);
    REQUIRE(bad.status() == Status::MisalignedBoundary);
}

TEST_CASE(tor_rejects_out_of_range_top) {
    auto geom = geom32();
    auto bad = encodeTorTop(geom.addressSpaceTop(), geom);
    REQUIRE(!bad);
    REQUIRE(bad.status() == Status::OutOfRange);
}

TEST_CASE(na4_round_trip) {
    auto geom = geom32();
    auto packed = encodeNa4(0x2000, geom);
    REQUIRE(packed);
    auto region =
        decodeRegion(AddressMode::Na4, packed.value(), 0, geom);
    REQUIRE(region);
    REQUIRE(region.value().base == 0x2000);
    REQUIRE(region.value().top == 0x2004);
}

TEST_CASE(na4_unsupported_when_granule_raised) {
    auto geom = AddressGeometry::create(32, 1).value();  // 8-byte granule
    REQUIRE(!encodeNa4(0x2000, geom));
    REQUIRE(encodeNa4(0x2000, geom).status() ==
            Status::ModeUnsupported);
}

TEST_CASE(napot_encodes_power_of_two_regions) {
    auto geom = geom32();

    auto eight = encodeNapot(0x1000, 8, geom);
    REQUIRE(eight);
    REQUIRE(eight.value() == 0x400);  // (0x1000>>2) | trailing-1 bit

    auto sixtyFour = encodeNapot(0x8000, 64, geom);
    REQUIRE(sixtyFour);
    auto decoded = decodeRegion(AddressMode::Napot, sixtyFour.value(), 0,
                                geom);
    REQUIRE(decoded);
    REQUIRE(decoded.value().base == 0x8000);
    REQUIRE(decoded.value().top == 0x8040);
}

TEST_CASE(napot_rejects_misaligned_base) {
    auto geom = geom32();
    auto bad = encodeNapot(0x1010, 64, geom);  // 64-byte region, base % 64 != 0
    REQUIRE(!bad);
    REQUIRE(bad.status() == Status::MisalignedBoundary);
}

TEST_CASE(napot_rejects_non_power_of_two_size) {
    auto geom = geom32();
    REQUIRE(!encodeNapot(0x1000, 12, geom));
}

TEST_CASE(napot_honours_raised_granule) {
    auto geom = AddressGeometry::create(32, 2).value();  // 16-byte granule
    auto packed = encodeNapot(0x4000, 32, geom);         // 2-granule region
    REQUIRE(packed);
    auto decoded =
        decodeRegion(AddressMode::Napot, packed.value(), 0, geom);
    REQUIRE(decoded);
    REQUIRE(decoded.value().base == 0x4000);
    REQUIRE(decoded.value().top == 0x4020);
}

TEST_CASE(tor_granule_alignment_and_decoding) {
    auto geom = AddressGeometry::create(32, 1).value();  // 8-byte granule

    // 4-byte aligned top is not aligned to the 8-byte granule.
    auto misaligned = encodeTorTop(0x1004, geom);
    REQUIRE(!misaligned);
    REQUIRE(misaligned.status() == Status::MisalignedBoundary);

    auto low = encodeTorTop(0x1000, geom);
    auto high = encodeTorTop(0x2000, geom);
    REQUIRE(low && high);
    auto region =
        decodeRegion(AddressMode::Tor, high.value(), low.value(), geom);
    REQUIRE(region);
    REQUIRE(region.value().base == 0x1000);
    REQUIRE(region.value().top == 0x2000);
}

TEST_CASE(entry_program_validates_then_locks_rewrites) {
    auto geom = geom32();
    IopmpEntry entry;
    auto top = encodeTorTop(0x2000, geom).value();

    REQUIRE(entry.program(EntryConfig{AddressMode::Tor, top, true, false},
                          encodeTorTop(0x1000, geom).value(), geom) ==
            Status::Ok);
    entry.lock();

    Status second = entry.program(
        EntryConfig{AddressMode::Tor, top, false, true},
        encodeTorTop(0x1000, geom).value(), geom);
    REQUIRE(second == Status::EntryLocked);
    REQUIRE(entry.readable());
    REQUIRE(!entry.writable());
}

TEST_CASE(entry_rejects_out_of_range_register_before_lock) {
    auto geom = geom32();
    IopmpEntry entry;
    EntryConfig config{AddressMode::Tor, geom.registerMask() + 1, false,
                       false};
    REQUIRE(entry.program(config, 0, geom) == Status::OutOfRange);
}

TEST_CASE(empty_tor_region_is_legal_but_never_matches) {
    auto geom = geom32();
    IopmpEntry entry;
    // top <= preceding base yields an empty, non-matching region
    REQUIRE(entry.program(
        EntryConfig{AddressMode::Tor, 0x10, true, true}, 0x20, geom) ==
            Status::Ok);
    auto region =
        decodeRegion(AddressMode::Tor, 0x10, 0x20, geom);
    REQUIRE(region);
    REQUIRE(region.value().empty());
}

int main() {
    return iopmp_test::runAll();
}
