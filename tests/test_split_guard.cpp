#include "TestLite.hpp"
#include "TestFixtures.hpp"

using namespace vsafe;
using namespace vsafe_test;

namespace {

void putSingleAvailHead(SplitTestBed& bed, uint16_t head, uint16_t availIdx = 1,
                        uint16_t lastIdx = 0) {
    std::vector<uint16_t> ring(bed.cfg.queueSize, 0);
    ring[lastIdx & (bed.cfg.queueSize - 1u)] = head;
    bed.guest.putSplitAvail(bed.cfg, availIdx, ring);
}

} // namespace

TEST_CASE("split: legal single device-readable chain") {
    SplitTestBed bed(8);
    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 64, 0, 0);
    putSingleAvailHead(bed, 0);

    ChainReport report = bed.guard.verifyAvailChain(bed.cfg, 1, 0);
    TL_CHECK_OK(report);
    TL_CHECK_EQ(report.segments.size(), 1u);
    TL_CHECK_EQ(report.segments[0].gpa, bed.readBuf);
    TL_CHECK_EQ(report.segments[0].length, 64u);
    TL_CHECK(!report.segments[0].deviceWritable);
    TL_CHECK_EQ(report.descriptorsChecked, 1u);
    TL_CHECK_EQ(report.indirectTablesExpanded, 0u);

    uint16_t idx = 0;
    TL_CHECK(bed.guard.readAvailIndex(bed.cfg, idx));
    TL_CHECK_EQ(idx, 1u);
    // The high-level entry decodes avail.idx from guest memory itself.
    TL_CHECK_OK(bed.guard.verifyNextAvailable(bed.cfg, 0));
}

TEST_CASE("split: legal read-before-write scatter-gather chain") {
    SplitTestBed bed(16);
    FakeGuest& g = bed.guest;
    const uint64_t table = bed.cfg.descriptorTableGpa;

    g.putSplitDesc(table, 0, bed.readBuf, 100, split_desc::F_NEXT, 1);
    g.putSplitDesc(table, 1, bed.readBuf + 0x200, 200, split_desc::F_NEXT, 2);
    g.putSplitDesc(table, 2, bed.writeBuf, 50,
                   split_desc::F_NEXT | split_desc::F_WRITE, 3);
    g.putSplitDesc(table, 3, bed.writeBuf + 0x200, 70, split_desc::F_WRITE, 0);
    putSingleAvailHead(bed, 0);

    ChainReport report = bed.guard.verifyAvailChain(bed.cfg, 1, 0);
    TL_CHECK_OK(report);
    TL_CHECK_EQ(report.segments.size(), 4u);
    TL_CHECK(!report.segments[0].deviceWritable);
    TL_CHECK(!report.segments[1].deviceWritable);
    TL_CHECK(report.segments[2].deviceWritable);
    TL_CHECK(report.segments[3].deviceWritable);
    TL_CHECK_EQ(report.segments[1].gpa, bed.readBuf + 0x200);
    TL_CHECK_EQ(report.descriptorsChecked, 4u);
}

TEST_CASE("split: legal single-level indirect expansion flattens segments") {
    SplitTestBed bed(8);
    FakeGuest& g = bed.guest;

    g.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 32,
                   split_desc::F_INDIRECT, 0);
    g.putSplitDesc(bed.indirectA, 0, bed.readBuf, 64, split_desc::F_NEXT, 1);
    g.putSplitDesc(bed.indirectA, 1, bed.writeBuf, 128, split_desc::F_WRITE, 0);
    putSingleAvailHead(bed, 0);

    ChainReport report = bed.guard.verifyAvailChain(bed.cfg, 1, 0);
    TL_CHECK_OK(report);
    TL_CHECK_EQ(report.segments.size(), 2u);
    TL_CHECK_EQ(report.indirectTablesExpanded, 1u);
    TL_CHECK_EQ(report.descriptorsChecked, 3u);
    TL_CHECK_EQ(report.segments[0].depth, 1u);
    TL_CHECK_EQ(report.segments[0].descriptorIndex, 0u);
    TL_CHECK(!report.segments[0].deviceWritable);
    TL_CHECK(report.segments[1].deviceWritable);
    TL_CHECK_EQ(report.segments[1].gpa, bed.writeBuf);
}

TEST_CASE("split: NEXT descriptor ring cycle is blocked by bitmap") {
    SplitTestBed bed(8);
    FakeGuest& g = bed.guest;
    const uint64_t table = bed.cfg.descriptorTableGpa;

    // 0 -> 1 -> 0 forms a ring.
    g.putSplitDesc(table, 0, bed.readBuf, 16, split_desc::F_NEXT, 1);
    g.putSplitDesc(table, 1, bed.readBuf, 16, split_desc::F_NEXT, 0);
    putSingleAvailHead(bed, 0);

    TL_CHECK_ERROR(bed.guard.verifyAvailChain(bed.cfg, 1, 0), GuardError::ChainLoop);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0), GuardError::ChainLoop);

    // Cycle 1 -> 2 -> 1 with a legitimate entry from head 0.
    g.putSplitDesc(table, 0, bed.readBuf, 16, split_desc::F_NEXT, 1);
    g.putSplitDesc(table, 1, bed.readBuf, 16, split_desc::F_NEXT, 2);
    g.putSplitDesc(table, 2, bed.readBuf, 16, split_desc::F_NEXT, 1);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0), GuardError::ChainLoop);
}

TEST_CASE("split: NEXT index beyond queue_size rejected") {
    SplitTestBed bed(8);
    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16,
                           split_desc::F_NEXT, 8);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::DescriptorIndexOutOfRange);
}

TEST_CASE("split: head index >= queue_size rejected") {
    SplitTestBed bed(8);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 8),
                   GuardError::HeadIndexOutOfRange);
    putSingleAvailHead(bed, 8);
    TL_CHECK_ERROR(bed.guard.verifyAvailChain(bed.cfg, 1, 0),
                   GuardError::HeadIndexOutOfRange);
}

TEST_CASE("split: avail count delta must not exceed queue_size") {
    SplitTestBed bed(8);
    TL_CHECK_ERROR(bed.guard.verifyAvailChain(bed.cfg, 10, 0),
                   GuardError::AvailCountExceeded);

    // Exactly queue_size pending is the allowed boundary.
    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 0, 0);
    putSingleAvailHead(bed, 0, /*availIdx=*/8, /*lastIdx=*/0);
    TL_CHECK_OK(bed.guard.verifyAvailChain(bed.cfg, 8, 0));

    // Modulo-2^16 wrap of the le16 avail cursor: 2 - 65534 == 4 pending.
    std::vector<uint16_t> ring(bed.cfg.queueSize, 0);
    ring[6] = 0; // slot = 65534 & 7
    bed.guest.putSplitAvail(bed.cfg, 2, ring);
    TL_CHECK_OK(bed.guard.verifyAvailChain(bed.cfg, 2, 65534));
}

TEST_CASE("split: queue_size must be a power of two within 1..32768") {
    SplitTestBed bed(8);

    SplitQueueConfig bad = bed.cfg;
    bad.queueSize = 3;
    TL_CHECK_ERROR(bed.guard.validateLayout(bad), GuardError::InvalidQueueSize);

    bad.queueSize = 0;
    TL_CHECK_ERROR(bed.guard.validateLayout(bad), GuardError::InvalidQueueSize);

    bad.queueSize = 32769;
    TL_CHECK_ERROR(bed.guard.validateLayout(bad), GuardError::InvalidQueueSize);

    bad.queueSize = 65535;
    TL_CHECK_ERROR(bed.guard.validateLayout(bad), GuardError::InvalidQueueSize);

    // Maximum legal Split size 32768 with adequately spaced zones.
    FakeGuest big;
    constexpr uint64_t base = 0x1000'0000ull;
    big.addRam(base, 0x40'0000ull); // 4 MiB
    SplitQueueConfig cfg;
    cfg.queueSize = 32768;
    cfg.descriptorTableGpa = base + 0x000'0000ull; // 16 * 32768 = 0x80000
    cfg.availableRingGpa = base + 0x10'0000ull;
    cfg.usedRingGpa = base + 0x20'0000ull;
    SplitQueueGuard guard(big.map);
    ChainReport layout = guard.validateLayout(cfg);
    TL_CHECK_OK(layout);
}

TEST_CASE("split: zone alignment and GPA containment enforced") {
    SplitTestBed bed(8);

    SplitQueueConfig cfg = bed.cfg;
    cfg.descriptorTableGpa = SplitTestBed::kRamBase + 0x2;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::BadAlignment);

    cfg = bed.cfg;
    cfg.availableRingGpa = SplitTestBed::kRamBase + 0x10001ull;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::BadAlignment);

    cfg = bed.cfg;
    cfg.usedRingGpa = SplitTestBed::kRamBase + 0x20002ull;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::BadAlignment);

    cfg = bed.cfg;
    cfg.descriptorTableGpa = 0xDEAD'0000ull;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::RegionOutOfGpa);
}

TEST_CASE("split: overlapping layout zones rejected") {
    SplitTestBed bed(8); // descriptor span is only 128 bytes.
    SplitQueueConfig cfg = bed.cfg;
    cfg.availableRingGpa = bed.cfg.descriptorTableGpa + 64;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::RegionsOverlap);

    cfg = bed.cfg;
    cfg.usedRingGpa = bed.cfg.availableRingGpa + 4;
    TL_CHECK_ERROR(bed.guard.validateLayout(cfg), GuardError::RegionsOverlap);
}

TEST_CASE("split: used ring in read-only GPA denied by layout check") {
    FakeGuest guest;
    guest.addRam(0x1000'0000ull, 0x1'0000ull, GpaAccess::ReadWrite); // desc+avail
    guest.addRam(0x1001'0000ull, 0x1'0000ull, GpaAccess::Read);      // used RO
    SplitQueueConfig cfg;
    cfg.queueSize = 8;
    cfg.descriptorTableGpa = 0x1000'0000ull;
    cfg.availableRingGpa = 0x1000'1000ull;
    cfg.usedRingGpa = 0x1001'0000ull;
    SplitQueueGuard guard(guest.map);
    TL_CHECK_ERROR(guard.validateLayout(cfg), GuardError::RegionAccessDenied);
}

TEST_CASE("split: double-layer indirect nesting rejected") {
    SplitTestBed bed(8);
    FakeGuest& g = bed.guest;

    // Main descriptor refers to table A (two entries).
    g.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 32,
                   split_desc::F_INDIRECT, 0);
    // Table A entry 0 is itself INDIRECT -> table B: the nested escape.
    g.putSplitDesc(bed.indirectA, 0, bed.indirectB, 16,
                   split_desc::F_INDIRECT, 0);
    g.putSplitDesc(bed.indirectA, 1, bed.readBuf, 16, 0, 0);
    putSingleAvailHead(bed, 0);

    TL_CHECK_ERROR(bed.guard.verifyAvailChain(bed.cfg, 1, 0),
                   GuardError::IndirectNested);
}

TEST_CASE("split: indirect flag combinations and length validated") {
    SplitTestBed bed(8);
    const uint64_t table = bed.cfg.descriptorTableGpa;

    bed.guest.putSplitDesc(table, 0, bed.indirectA, 32,
                           split_desc::F_INDIRECT | split_desc::F_NEXT, 1);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectNextForbidden);

    bed.guest.putSplitDesc(table, 0, bed.indirectA, 32,
                           split_desc::F_INDIRECT | split_desc::F_WRITE, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectWriteForbidden);

    bed.guest.putSplitDesc(table, 0, bed.indirectA, 0,
                           split_desc::F_INDIRECT, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectBadLength);

    bed.guest.putSplitDesc(table, 0, bed.indirectA, 30,
                           split_desc::F_INDIRECT, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectBadLength);

    // len/16 = 9 > queue_size 8.
    bed.guest.putSplitDesc(table, 0, bed.indirectA, 144,
                           split_desc::F_INDIRECT, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectBadLength);

    // Indirect table outside authorized GPA.
    bed.guest.putSplitDesc(table, 0, 0x5000'0000ull, 16,
                           split_desc::F_INDIRECT, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectTableUnreadable);
}

TEST_CASE("split: read-after-write ordering inversion rejected") {
    SplitTestBed bed(8);
    const uint64_t table = bed.cfg.descriptorTableGpa;

    bed.guest.putSplitDesc(table, 0, bed.writeBuf, 64,
                           split_desc::F_WRITE | split_desc::F_NEXT, 1);
    bed.guest.putSplitDesc(table, 1, bed.readBuf, 64, 0, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::ReadWriteOrderViolation);

    // Same inversion hidden inside an expanded indirect table.
    bed.guest.putSplitDesc(table, 0, bed.indirectA, 32,
                           split_desc::F_INDIRECT, 0);
    bed.guest.putSplitDesc(bed.indirectA, 0, bed.writeBuf, 16,
                           split_desc::F_WRITE | split_desc::F_NEXT, 1);
    bed.guest.putSplitDesc(bed.indirectA, 1, bed.readBuf, 16, 0, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::ReadWriteOrderViolation);
}

TEST_CASE("split: 64-bit addr+len wrap rejected") {
    SplitTestBed bed(8);
    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0,
                           0xFFFF'FFFF'FFFF'FFF0ull, 64, 0, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::SegmentOverflow);

    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0,
                           UINT64_MAX, 1, 0, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::SegmentOverflow);
}

TEST_CASE("split: segment outside GPA map rejected") {
    SplitTestBed bed(8);
    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0,
                           0x5000'0000ull, 16, 0, 0);
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0),
                   GuardError::SegmentGpaDenied);
}

TEST_CASE("split: writable segment in read-only GPA rejected, read allowed") {
    FakeGuest guest;
    guest.addRam(0x1000'0000ull, 0x20'0000ull, GpaAccess::ReadWrite);
    guest.addRam(0x3000'0000ull, 0x1'0000ull, GpaAccess::Read);

    SplitQueueConfig cfg;
    cfg.queueSize = 8;
    cfg.descriptorTableGpa = 0x1000'0000ull;
    cfg.availableRingGpa = 0x1001'0000ull;
    cfg.usedRingGpa = 0x1002'0000ull;
    SplitQueueGuard guard(guest.map);

    guest.putSplitDesc(cfg.descriptorTableGpa, 0, 0x3000'0000ull, 64,
                       split_desc::F_WRITE, 0);
    TL_CHECK_ERROR(guard.verifyChainHead(cfg, 0), GuardError::SegmentWriteDenied);

    guest.putSplitDesc(cfg.descriptorTableGpa, 0, 0x3000'0000ull, 64, 0, 0);
    ChainReport ok = guard.verifyChainHead(cfg, 0);
    TL_CHECK_OK(ok);
    TL_CHECK_EQ(ok.segments.size(), 1u);
    TL_CHECK(!ok.segments[0].deviceWritable);
}

TEST_CASE("split: read callback failure surfaces as ReadFault") {
    SplitTestBed bed(8);
    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.readBuf, 16, 0, 0);
    const uint64_t table = bed.cfg.descriptorTableGpa;
    bed.guest.readFaultHook = [table](uint64_t gpa, uint64_t) {
        return gpa >= table && gpa < table + 16;
    };
    TL_CHECK_ERROR(bed.guard.verifyChainHead(bed.cfg, 0), GuardError::ReadFault);
}

TEST_CASE("split: policy can disable indirect expansion") {
    SplitTestBed bed(8);
    VirtqueuePolicy policy;
    policy.allowIndirect = false;
    SplitQueueGuard guard(bed.guest.map, policy);

    bed.guest.putSplitDesc(bed.cfg.descriptorTableGpa, 0, bed.indirectA, 16,
                           split_desc::F_INDIRECT, 0);
    TL_CHECK_ERROR(guard.verifyChainHead(bed.cfg, 0),
                   GuardError::IndirectNotAllowed);
}

TEST_CASE("split: guard without memory map reports NotConfigured") {
    SplitQueueGuard guard;
    SplitQueueConfig cfg{};
    cfg.queueSize = 8;
    TL_CHECK_ERROR(guard.validateLayout(cfg), GuardError::NotConfigured);
    TL_CHECK_ERROR(guard.verifyChainHead(cfg, 0), GuardError::NotConfigured);
}
