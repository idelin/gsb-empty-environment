#include "test_common.h"

using namespace cxl::hdm;

namespace {

void commitSuccessfully(ProgrammableDecoder& dec) {
    auto c = dec.setCommit(true);
    CHECK(c.ok());
    auto done = dec.completeCommit();
    CHECK(done.ok());
    CHECK(dec.config().control.committed);
}

}  // namespace

TEST_CASE(programmable_allows_configuration_before_commit) {
    ProgrammableDecoder dec(0);
    CHECK(dec.setBase(0x10000000ULL).ok());
    CHECK(dec.setSize(0x20000000ULL).ok());
    CHECK(dec.setInterleaveWays(2).ok());
    CHECK(dec.setInterleaveGranularity(1).ok());
    CHECK(dec.setTargetList(0b1111ULL).ok());
    CHECK(dec.enableLockOnCommit(false).ok());
    CHECK_EQ(dec.config().hpa_base, 0x10000000ULL);
    CHECK_EQ(dec.config().hpa_size, 0x20000000ULL);
}

TEST_CASE(programmable_commit_without_lock_still_reprogrammable) {
    ProgrammableDecoder dec(0);
    commitSuccessfully(dec);
    CHECK(!dec.locked());
    CHECK(dec.setBase(0x20000000ULL).ok());
    CHECK(dec.setCommit(false).ok());
    CHECK(!dec.config().control.commit);
}

TEST_CASE(programmable_blocks_all_mutations_when_locked) {
    ProgrammableDecoder dec(0);
    CHECK(dec.enableLockOnCommit(true).ok());
    commitSuccessfully(dec);
    CHECK(dec.locked());

    CHECK_EQ(dec.setBase(1).error().code, HdmCode::LockedDecoder);
    CHECK_EQ(dec.setSize(1).error().code, HdmCode::LockedDecoder);
    CHECK_EQ(dec.setInterleaveWays(1).error().code,
             HdmCode::LockedDecoder);
    CHECK_EQ(dec.setInterleaveGranularity(1).error().code,
             HdmCode::LockedDecoder);
    CHECK_EQ(dec.setTargetType(1).error().code, HdmCode::LockedDecoder);
    CHECK_EQ(dec.setTargetList(0x2ULL).error().code,
             HdmCode::LockedDecoder);
    CHECK_EQ(dec.enableLockOnCommit(false).error().code,
             HdmCode::LockedDecoder);
    CHECK_EQ(dec.setCommit(true).error().code, HdmCode::LockedDecoder);
    CHECK_EQ(dec.setCommit(false).error().code, HdmCode::LockedDecoder);
    CHECK_EQ(dec.completeCommit().error().code, HdmCode::LockedDecoder);

    // Register image must remain unchanged after the blocked attempts.
    CHECK_EQ(dec.config().hpa_base, 0ULL);
    CHECK(dec.config().control.lock_on_commit);
    CHECK(dec.config().control.committed);
}

TEST_CASE(programmable_complete_commit_requires_pending_commit) {
    ProgrammableDecoder dec(0);
    auto r = dec.completeCommit();
    CHECK(!r.ok());
    CHECK_EQ(r.error().code, HdmCode::CommitStateConflict);
}

TEST_CASE(programmable_reset_clears_lock) {
    ProgrammableDecoder dec(0);
    CHECK(dec.setSize(HPA_ALIGNMENT_256MB).ok());
    CHECK(dec.enableLockOnCommit(true).ok());
    commitSuccessfully(dec);
    CHECK(dec.locked());

    dec.reset();
    CHECK(!dec.locked());
    CHECK(!dec.config().control.committed);
    CHECK_EQ(dec.config().hpa_size, 0ULL);
    CHECK(dec.setBase(0x40000000ULL).ok());
}

TEST_CASE(programmable_raw_control_tracks_fields) {
    ProgrammableDecoder dec(0);
    CHECK(dec.setInterleaveWays(3).ok());  // 8-way
    CHECK(dec.enableLockOnCommit(true).ok());
    const DecoderControlFields decoded =
        decodeControl(dec.config().raw_control);
    CHECK_EQ(decoded.interleave_ways, 3);
    CHECK(decoded.lock_on_commit);
    CHECK(!decoded.reserved_bits_set);
}
