#include "iopmp/iopmp_policy.hpp"
#include "test_framework.hpp"

using namespace iopmp;

namespace {

AddressGeometry geom32() {
    return AddressGeometry::create(32, 0).value();
}

Iopmp makeController() {
    auto controller = Iopmp::create(IopmpConfig{geom32(), 2, 4, 3});
    return std::move(controller.value());
}

}  // namespace

TEST_CASE(geometry_factory_rejects_empty_tables) {
    REQUIRE(!Iopmp::create(IopmpConfig{geom32(), 0, 4, 3}));
    REQUIRE(!Iopmp::create(IopmpConfig{geom32(), 2, 0, 3}));
    REQUIRE(!Iopmp::create(IopmpConfig{geom32(), 2, 4, 0}));
}

TEST_CASE(domain_first_match_wins_and_default_denies) {
    auto domain = MemoryDomain::create(4, geom32()).value();

    // entry 0: TOR [0x0000, 0x2000) read-only (base 0, no preceding entry)
    REQUIRE(domain.programEntry(
        0, EntryConfig{AddressMode::Tor,
                       encodeTorTop(0x2000, geom32()).value(),
                       true, false}) == Status::Ok);
    // entry 1: TOR [0x2000, 0x4000) read-write; lower bound is entry 0's top
    REQUIRE(domain.programEntry(
        1, EntryConfig{AddressMode::Tor,
                       encodeTorTop(0x4000, geom32()).value(),
                       true, true}) == Status::Ok);

    Decision readLow = domain.check(0x1000, AccessType::Read);
    REQUIRE(readLow.allowed);
    REQUIRE(readLow.matchIndex == 0);

    Decision writeLow = domain.check(0x1000, AccessType::Write);
    REQUIRE(!writeLow.allowed);
    REQUIRE(writeLow.matched);  // matched entry 0, which forbids writes

    Decision writeHigh = domain.check(0x3000, AccessType::Write);
    REQUIRE(writeHigh.allowed);
    REQUIRE(writeHigh.matchIndex == 1);

    Decision outside = domain.check(0x5000, AccessType::Read);
    REQUIRE(!outside.allowed);
    REQUIRE(!outside.matched);  // default-deny, no entry matched
}

TEST_CASE(mdlock_freezes_every_domain_entry) {
    auto domain = MemoryDomain::create(2, geom32()).value();
    domain.lockDomain();

    REQUIRE(domain.locked());
    REQUIRE(domain.entry(0).locked());
    REQUIRE(domain.programEntry(
        0, EntryConfig{AddressMode::Tor,
                       encodeTorTop(0x1000, geom32()).value(), true, true}) ==
            Status::DomainLocked);
    REQUIRE(domain.lockEntry(1) == Status::DomainLocked);
}

TEST_CASE(priority_analysis_flags_shadowed_conflicting_entry) {
    auto domain = MemoryDomain::create(3, geom32()).value();
    // entry 0 covers [0, 0x4000) RO
    REQUIRE(domain.programEntry(
        0, EntryConfig{AddressMode::Tor,
                       encodeTorTop(0x4000, geom32()).value(),
                       true, false}) == Status::Ok);
    // entry 1 is a 64-byte NAPOT region inside entry 0 and is shadowed
    REQUIRE(domain.programEntry(
        1, EntryConfig{AddressMode::Napot,
                       encodeNapot(0x1000, 64, geom32()).value(),
                       true, true}) == Status::Ok);

    PriorityReport report = domain.analyzePriority();
    REQUIRE(!report.wellOrdered);
    REQUIRE(report.issues.size() == 1);
    REQUIRE(report.issues[0].higher == 0);
    REQUIRE(report.issues[0].lower == 1);
    REQUIRE(report.issues[0].overlap.base == 0x1000);
    REQUIRE(report.issues[0].overlap.top == 0x1040);
}

TEST_CASE(identical_permission_overlap_is_not_a_conflict) {
    auto domain = MemoryDomain::create(2, geom32()).value();
    REQUIRE(domain.programEntry(
        0, EntryConfig{AddressMode::Tor,
                       encodeTorTop(0x4000, geom32()).value(),
                       true, true}) == Status::Ok);
    REQUIRE(domain.programEntry(
        1, EntryConfig{AddressMode::Napot,
                       encodeNapot(0x1000, 64, geom32()).value(),
                       true, true}) == Status::Ok);
    REQUIRE(domain.analyzePriority().wellOrdered);
}

TEST_CASE(srcmd_locks_block_mapping_rewrites) {
    auto table = SrcmdTable::create(2).value();
    REQUIRE(table.map(0, 1) == Status::Ok);
    REQUIRE(table.lockEntry(0) == Status::Ok);
    REQUIRE(table.map(0, 0) == Status::SrcmdLocked);

    table.lockAll();
    REQUIRE(table.globalLocked());
    REQUIRE(table.map(1, 0) == Status::SrcmdLocked);
    REQUIRE(table.resolve(0).value() == 1);
    REQUIRE(!table.resolve(7));  // out of range
}

TEST_CASE(enforce_resolves_rrid_then_domain) {
    Iopmp controller = makeController();

    REQUIRE(controller.programEntry(
        0, 0,
        EntryConfig{AddressMode::Tor,
                    encodeTorTop(0x1000, geom32()).value(), true, false}) ==
            Status::Ok);
    REQUIRE(controller.mapSource(2, 0) == Status::Ok);

    Decision allowed =
        controller.enforce(2, 0x800, AccessType::Read);
    REQUIRE(allowed.allowed);
    REQUIRE(allowed.domain == 0);

    Decision deniedWrite =
        controller.enforce(2, 0x800, AccessType::Write);
    REQUIRE(!deniedWrite.allowed);

    Decision unmapped =
        controller.enforce(0, 0x800, AccessType::Read);
    REQUIRE(!unmapped.allowed);
    REQUIRE(!unmapped.matched);
}

TEST_CASE(locked_controller_rejects_all_late_rewrites) {
    Iopmp controller = makeController();
    REQUIRE(controller.programEntry(
        1, 0,
        EntryConfig{AddressMode::Tor,
                    encodeTorTop(0x1000, geom32()).value(), true, true}) ==
            Status::Ok);
    REQUIRE(controller.mapSource(1, 1) == Status::Ok);
    controller.lockAll();

    REQUIRE(controller.programEntry(
        1, 0,
        EntryConfig{AddressMode::Tor,
                    encodeTorTop(0x2000, geom32()).value(), false, false}) ==
            Status::DomainLocked);
    REQUIRE(controller.mapSource(1, 0) == Status::SrcmdLocked);
    REQUIRE(controller.enforce(1, 0x500, AccessType::Read).allowed);
}

int main() {
    return iopmp_test::runAll();
}
