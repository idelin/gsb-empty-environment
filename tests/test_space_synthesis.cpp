#include "parisc20/protection.hpp"
#include "test_framework.hpp"

using namespace parisc20;

namespace {

SpaceUnit make_unit() {
    SpaceUnit unit;
    for (unsigned i = 0; i < kSpaceRegisterCount; ++i) {
        unit.set_space_register(i, 0x1000u + i);
    }
    return unit;
}

} // namespace

TEST_CASE(space_implicit_selection_uses_top_two_offset_bits) {
    SpaceUnit unit = make_unit();

    const std::uint64_t base = 0x0000000000001234ull;
    const std::uint64_t sr0 = base;
    // Bits 63..62 encode the implicit SR index: 00->SR0, 01->SR1, 10->SR2,
    // 11->SR3.
    const std::uint64_t sr1 = base | (1ull << 62);
    const std::uint64_t sr2 = base | (1ull << 63);
    const std::uint64_t sr3 = base | (3ull << 62);

    GlobalVirtualAddress gva{};
    CHECK_EQ(unit.synthesize(sr0, false, 0, gva), TrapCode::Ok);
    CHECK_EQ(gva.space_id, 0x1000u);
    CHECK_EQ(gva.offset, sr0);

    CHECK_EQ(unit.synthesize(sr1, false, 0, gva), TrapCode::Ok);
    CHECK_EQ(gva.space_id, 0x1001u);

    CHECK_EQ(unit.synthesize(sr2, false, 0, gva), TrapCode::Ok);
    CHECK_EQ(gva.space_id, 0x1002u);

    CHECK_EQ(unit.synthesize(sr3, false, 0, gva), TrapCode::Ok);
    CHECK_EQ(gva.space_id, 0x1003u);
}

TEST_CASE(space_explicit_field_selects_any_sr) {
    SpaceUnit unit = make_unit();

    for (unsigned sr = 0; sr < kSpaceRegisterCount; ++sr) {
        GlobalVirtualAddress gva{};
        // Explicit space overrides whatever the offset top bits encode.
        const std::uint64_t offset = 0xC000000000000000ull;
        CHECK_EQ(unit.synthesize(offset, true, sr, gva), TrapCode::Ok);
        CHECK_EQ(gva.space_id, 0x1000u + sr);
        CHECK_EQ(gva.offset, offset);
    }
}

TEST_CASE(space_explicit_index_out_of_range_rejected) {
    SpaceUnit unit = make_unit();
    GlobalVirtualAddress gva{};
    CHECK_EQ(unit.synthesize(0x0, true, 8, gva),
             TrapCode::InvalidSpaceRegister);
}

TEST_CASE(space_canonical_packing) {
    GlobalVirtualAddress gva{0x3ABCDEF0u, 0x123456789ull};
    // Low 30 space bits and low 34 offset bits.
    const std::uint64_t expected =
        ((static_cast<std::uint64_t>(0x3ABCDEF0u) & ((1ull << 30) - 1))
         << 34) |
        (0x123456789ull & ((1ull << 34) - 1));
    CHECK_EQ(gva.to_canonical(), expected);
}

TEST_CASE(space_select_matches_synthesize) {
    SpaceUnit unit = make_unit();
    unsigned selected = 99;
    CHECK_EQ(unit.select(0x4000000000000000ull, false, 0, selected),
             TrapCode::Ok);
    CHECK_EQ(selected, 1u);

    CHECK_EQ(unit.select(0x0, true, 6, selected), TrapCode::Ok);
    CHECK_EQ(selected, 6u);
}
