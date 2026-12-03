#include "TestLite.hpp"
#include "TestFixtures.hpp"

using namespace vsafe;
using namespace vsafe_test;

TEST_CASE("packed: flag bit encoding differs from split") {
    TL_CHECK_EQ(packed_desc::F_AVAIL, 0x0001u);
    TL_CHECK_EQ(packed_desc::F_USED, 0x0002u);
    TL_CHECK_EQ(packed_desc::F_NEXT, 0x0004u);
    TL_CHECK_EQ(packed_desc::F_WRITE, 0x0008u);
    TL_CHECK_EQ(packed_desc::F_INDIRECT, 0x0010u);
    TL_CHECK_EQ(split_desc::F_NEXT, 0x0001u);
    TL_CHECK_EQ(split_desc::F_WRITE, 0x0002u);
    TL_CHECK_EQ(split_desc::F_INDIRECT, 0x0004u);

    TL_CHECK_EQ(PackedQueueGuard::wrapBitsFor(1),
                static_cast<uint16_t>(packed_desc::F_AVAIL));
    TL_CHECK_EQ(PackedQueueGuard::wrapBitsFor(0),
                static_cast<uint16_t>(packed_desc::F_USED));
}

TEST_CASE("packed: wrap bit predicate truth table") {
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(packed_desc::F_AVAIL, 1),
                GuardError::Ok);
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(packed_desc::F_USED, 1),
                GuardError::PackedWrapMismatch);
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(
                    packed_desc::F_AVAIL | packed_desc::F_USED, 1),
                GuardError::PackedWrapMismatch);
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(0, 1),
                GuardError::PackedWrapMismatch);

    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(packed_desc::F_USED, 0),
                GuardError::Ok);
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(0, 0),
                GuardError::PackedWrapMismatch);
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(packed_desc::F_AVAIL, 0),
                GuardError::PackedWrapMismatch);
    TL_CHECK_EQ(PackedQueueGuard::checkWrapBits(
                    packed_desc::F_AVAIL | packed_desc::F_USED, 0),
                GuardError::PackedWrapMismatch);
}

TEST_CASE("packed: legal contiguous read-then-write chain, wrap=1") {
    PackedTestBed bed(8);
    FakeGuest& g = bed.guest;
    const uint16_t wrapBits = PackedQueueGuard::wrapBitsFor(1);

    // Index 0: device-readable element with NEXT (flags AVAIL|NEXT = 0x5).
    g.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 32, 100,
                    wrapBits | packed_desc::F_NEXT);
    // Index 1: device-writable final element (AVAIL|WRITE = 0x9).
    g.putPackedDesc(bed.cfg.descriptorTableGpa, 1, bed.writeBuf, 64, 100,
                    wrapBits | packed_desc::F_WRITE);

    ChainReport report = bed.guard.verifyChain(bed.cfg, 0, /*wrap=*/1);
    TL_CHECK_OK(report);
    TL_CHECK_EQ(report.segments.size(), 2u);
    TL_CHECK(!report.segments[0].deviceWritable);
    TL_CHECK_EQ(report.segments[0].descriptorIndex, 0u);
    TL_CHECK(report.segments[1].deviceWritable);
    TL_CHECK_EQ(report.segments[1].descriptorIndex, 1u);
    TL_CHECK_EQ(report.descriptorsChecked, 2u);

    PackedDescriptor decoded{};
    TL_CHECK(bed.guard.readDescriptor(bed.cfg, 1, decoded));
    TL_CHECK_EQ(decoded.addr, bed.writeBuf);
    TL_CHECK_EQ(decoded.len, 64u);
    TL_CHECK_EQ(decoded.id, 100u);
    TL_CHECK_EQ(decoded.flags,
                static_cast<uint16_t>(wrapBits | packed_desc::F_WRITE));
    TL_CHECK(!bed.guard.readDescriptor(bed.cfg, 8, decoded));
}

TEST_CASE("packed: legal chain under inverse wrap generation wrap=0") {
    PackedTestBed bed(8);
    FakeGuest& g = bed.guest;
    const uint16_t wrapBits = PackedQueueGuard::wrapBitsFor(0); // USED bit

    // Single read descriptor carrying the inverse polarity.
    g.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 1,
                    wrapBits);
    TL_CHECK_OK(bed.guard.verifyChain(bed.cfg, 0, 0));

    // Two-element read->write chain under the same generation.
    g.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 2,
                    wrapBits | packed_desc::F_NEXT);
    g.putPackedDesc(bed.cfg.descriptorTableGpa, 1, bed.writeBuf, 16, 2,
                    wrapBits | packed_desc::F_WRITE);
    ChainReport report = bed.guard.verifyChain(bed.cfg, 0, 0);
    TL_CHECK_OK(report);
    TL_CHECK_EQ(report.segments.size(), 2u);
    TL_CHECK(!report.segments[0].deviceWritable);
    TL_CHECK(report.segments[1].deviceWritable);
}

TEST_CASE("packed: forged AVAIL wrap bit rejected") {
    PackedTestBed bed(8);
    // Descriptor with no wrap bits at all while the backend expects wrap=1.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 1,
                            0);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::PackedWrapMismatch);

    // Presenting the wrap=0 polarity (USED set, AVAIL clear) under wrap=1.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 1,
                            packed_desc::F_USED);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::PackedWrapMismatch);
}

TEST_CASE("packed: half-synchronized AVAIL/USED bits rejected") {
    PackedTestBed bed(8);
    // AVAIL matches wrap=1 but USED is also asserted instead of inverted.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 1,
                            packed_desc::F_AVAIL | packed_desc::F_USED);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::PackedWrapMismatch);

    // Under wrap=0 a zeroed descriptor has USED clear (not inverted).
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 1,
                            0);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 0),
                   GuardError::PackedWrapMismatch);
}

TEST_CASE("packed: forged wrap bit on a mid-chain descriptor is caught") {
    PackedTestBed bed(8);
    const uint16_t wrapBits = PackedQueueGuard::wrapBitsFor(1);
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 1,
                            wrapBits | packed_desc::F_NEXT);
    // Middle descriptor loses its wrap coordination bits.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 1, bed.readBuf, 16, 1,
                            packed_desc::F_NEXT);
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 2, bed.writeBuf, 16, 1,
                            wrapBits | packed_desc::F_WRITE);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::PackedWrapMismatch);
}

TEST_CASE("packed: contiguous NEXT ring cycle blocked") {
    PackedTestBed bed(4);
    const uint16_t flags = PackedQueueGuard::wrapBitsFor(1) |
                           packed_desc::F_NEXT; // 0x5 on every slot
    for (uint32_t i = 0; i < 4; ++i) {
        bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, i, bed.readBuf, 16,
                                static_cast<uint16_t>(i), flags);
    }
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::ChainLoop);
}

TEST_CASE("packed: head and queue_size bounds") {
    PackedTestBed bed(8);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 8, 1),
                   GuardError::HeadIndexOutOfRange);

    PackedQueueConfig bad = bed.cfg;
    bad.queueSize = 0;
    TL_CHECK_ERROR(bed.guard.validateLayout(bad), GuardError::InvalidQueueSize);

    bad.queueSize = 32769;
    TL_CHECK_ERROR(bed.guard.validateLayout(bad), GuardError::InvalidQueueSize);

    PackedTestBed single(1);
    single.guest.putPackedDesc(single.cfg.descriptorTableGpa, 0,
                               single.readBuf, 16, 1,
                               PackedQueueGuard::wrapBitsFor(1));
    TL_CHECK_OK(single.guard.verifyChain(single.cfg, 0, 1));

    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 2),
                   GuardError::InvalidArgument);
}

TEST_CASE("packed: event suppression region boundaries and alignment") {
    PackedTestBed bed(8);

    PackedQueueConfig cfg = bed.cfg;
    cfg.driverEventGpa = 0x9000'0000ull;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::RegionOutOfGpa);

    cfg = bed.cfg;
    cfg.driverEventGpa = bed.cfg.descriptorTableGpa + 8;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::RegionsOverlap);

    cfg = bed.cfg;
    cfg.driverEventGpa = PackedTestBed::kRamBase + 0x10001ull;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::BadAlignment);

    cfg = bed.cfg;
    cfg.descriptorTableGpa = PackedTestBed::kRamBase + 0x2;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::BadAlignment);
}

TEST_CASE("packed: device event suppression area needs write GPA") {
    FakeGuest guest;
    guest.addRam(0x2000'0000ull, 0x1'0000ull, GpaAccess::ReadWrite); // ring+drv ev
    guest.addRam(0x2001'0000ull, 0x1'0000ull, GpaAccess::Read);      // dev ev RO
    PackedQueueConfig cfg;
    cfg.queueSize = 8;
    cfg.descriptorTableGpa = 0x2000'0000ull;
    cfg.driverEventGpa = 0x2000'1000ull;
    cfg.deviceEventGpa = 0x2001'0000ull;
    PackedQueueGuard guard(guest.map);
    TL_CHECK_ERROR(guard.validateLayout(cfg), GuardError::RegionAccessDenied);
}

TEST_CASE("packed: read-after-write inversion rejected with packed bits") {
    PackedTestBed bed(8);
    const uint16_t wrapBits = PackedQueueGuard::wrapBitsFor(1);
    // d0: writable + NEXT (0x1 | 0x8 | 0x4 = 0x0D).
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.writeBuf, 64, 1,
                            wrapBits | packed_desc::F_WRITE |
                                packed_desc::F_NEXT);
    // d1: plain readable final descriptor.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 1, bed.readBuf, 64, 1,
                            wrapBits);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::ReadWriteOrderViolation);
}

TEST_CASE("packed: GPA wrap, out-of-map and write-permission checks") {
    PackedTestBed bed(8);
    const uint16_t flags = PackedQueueGuard::wrapBitsFor(1);

    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0,
                            0xFFFF'FFFF'FFFF'FFF0ull, 64, 1, flags);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::SegmentOverflow);

    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, 0x5000'0000ull, 16,
                            1, flags);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::SegmentGpaDenied);

    FakeGuest guest;
    guest.addRam(0x2000'0000ull, 0x20'0000ull, GpaAccess::ReadWrite);
    guest.addRam(0x3000'0000ull, 0x1'0000ull, GpaAccess::Read);
    PackedQueueConfig cfg;
    cfg.queueSize = 8;
    cfg.descriptorTableGpa = 0x2000'0000ull;
    cfg.driverEventGpa = 0x2001'0000ull;
    cfg.deviceEventGpa = 0x2002'0000ull;
    PackedQueueGuard guard(guest.map);
    guest.putPackedDesc(cfg.descriptorTableGpa, 0, 0x3000'0000ull, 64, 1,
                        PackedQueueGuard::wrapBitsFor(1) |
                            packed_desc::F_WRITE);
    TL_CHECK_ERROR(guard.verifyChain(cfg, 0, 1),
                   GuardError::SegmentWriteDenied);
}

TEST_CASE("packed: legal indirect table expansion") {
    PackedTestBed bed(8);
    FakeGuest& g = bed.guest;

    // Outer ring descriptor: wrap=1 AVAIL bit + PACKED_INDIRECT (0x11).
    g.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 32, 7,
                    PackedQueueGuard::wrapBitsFor(1) |
                        packed_desc::F_INDIRECT);
    // Inner packed table: contiguous read -> write chain (no wrap bits).
    g.putPackedDesc(bed.indirectA, 0, bed.readBuf, 32, 7,
                    packed_desc::F_NEXT);
    g.putPackedDesc(bed.indirectA, 1, bed.writeBuf, 64, 7,
                    packed_desc::F_WRITE);

    ChainReport report = bed.guard.verifyChain(bed.cfg, 0, 1);
    TL_CHECK_OK(report);
    TL_CHECK_EQ(report.segments.size(), 2u);
    TL_CHECK_EQ(report.indirectTablesExpanded, 1u);
    TL_CHECK_EQ(report.descriptorsChecked, 3u);
    TL_CHECK_EQ(report.segments[0].depth, 1u);
    TL_CHECK(!report.segments[0].deviceWritable);
    TL_CHECK(report.segments[1].deviceWritable);
}

TEST_CASE("packed: double indirect nesting and indirect validation") {
    PackedTestBed bed(8);
    const uint16_t wrap = PackedQueueGuard::wrapBitsFor(1);

    // Double-layer: outer INDIRECT -> table A; A[0] is again INDIRECT.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 32, 1,
                            wrap | packed_desc::F_INDIRECT);
    bed.guest.putPackedDesc(bed.indirectA, 0, bed.indirectB, 16, 1,
                            packed_desc::F_INDIRECT);
    bed.guest.putPackedDesc(bed.indirectA, 1, bed.readBuf, 16, 1, 0);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectNested);

    // INDIRECT combined with NEXT.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 32, 1,
                            wrap | packed_desc::F_INDIRECT |
                                packed_desc::F_NEXT);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectNextForbidden);

    // INDIRECT combined with WRITE.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 32, 1,
                            wrap | packed_desc::F_INDIRECT |
                                packed_desc::F_WRITE);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectWriteForbidden);

    // Bad indirect lengths.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 0, 1,
                            wrap | packed_desc::F_INDIRECT);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectBadLength);
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 30, 1,
                            wrap | packed_desc::F_INDIRECT);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectBadLength);
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 144, 1,
                            wrap | packed_desc::F_INDIRECT);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectBadLength);

    // Indirect table outside GPA.
    bed.guest.putPackedDesc(bed.cfg.descriptorTableGpa, 0, 0x5000'0000ull, 16,
                            1, wrap | packed_desc::F_INDIRECT);
    TL_CHECK_ERROR(bed.guard.verifyChain(bed.cfg, 0, 1),
                   GuardError::IndirectTableUnreadable);
}

TEST_CASE("packed: guard without memory map reports NotConfigured") {
    PackedQueueGuard guard;
    PackedQueueConfig cfg{};
    cfg.queueSize = 8;
    TL_CHECK_ERROR(guard.validateLayout(cfg), GuardError::NotConfigured);
    TL_CHECK_ERROR(guard.verifyChain(cfg, 0, 1), GuardError::NotConfigured);
}
