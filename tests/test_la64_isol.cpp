// Unit tests for the LA64/LVZ memory-isolation engine.
// Zero third-party dependencies: a tiny built-in assertion/registry harness.

#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

#include "la64_isol/engine.hpp"

using namespace la64iso;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            ++g_failures;                                                           \
            std::printf("  [CHECK FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                           \
    } while (0)

#define CHECK_EQ(a, b)                                                              \
    do {                                                                            \
        long long check_a_ = static_cast<long long>(a);                             \
        long long check_b_ = static_cast<long long>(b);                             \
        ++g_checks;                                                                 \
        if (check_a_ != check_b_) {                                                 \
            ++g_failures;                                                           \
            std::printf("  [CHECK EQ FAIL] %s:%d: %s == %s (%lld vs %lld)\n",       \
                        __FILE__, __LINE__, #a, #b, check_a_, check_b_);            \
        }                                                                           \
    } while (0)

struct TestCase {
    const char* name;
    void (*fn)();
};

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*fn)()) { testRegistry().push_back({name, fn}); }
};

#define TEST_CASE(name)                                                             \
    static void name();                                                             \
    static TestRegistrar registrar_##name(#name, name);                              \
    static void name()

PteAttrs makePte(u8 plv, bool rplv = false, bool dirty = true, bool nr = false,
                 bool nx = false, bool global = false, bool huge = false,
                 unsigned shift = PAGE_SHIFT_4K) {
    PteAttrs attrs;
    attrs.plv = plv;
    attrs.rplv = rplv;
    attrs.dirty = dirty;
    attrs.nr = nr;
    attrs.nx = nx;
    attrs.global = global;
    attrs.huge = huge;
    attrs.pageShift = shift;
    return attrs;
}

u8 memoryByte(IsolationEngine& engine, u64 addr) {
    u8 value = 0;
    engine.memory().read8(addr, value);
    return value;
}

// ---------------------------------------------------------------------------
// PTE bitfield codec matches the LA64 TLBELO layout.
// ---------------------------------------------------------------------------
TEST_CASE(test_pte_codec_layout) {
    PteAttrs attrs = makePte(3, true, true, true, true, false, false, PAGE_SHIFT_4K);
    attrs.frame = 0x0000'0000'00A0'0000ULL;
    u64 word = encodePte(attrs);

    CHECK((word & PTE_V) != 0);
    CHECK((word & PTE_D) != 0);
    CHECK_EQ((word >> PTE_PLV_SHIFT) & 0x3ULL, 3);
    CHECK((word & PTE_NR) != 0);
    CHECK((word & PTE_NX) != 0);
    CHECK((word & PTE_RPLV) != 0);
    CHECK((word & (1ULL << 61)) != 0);
    CHECK((word & (1ULL << 62)) != 0);
    CHECK((word & (1ULL << 63)) != 0);
    CHECK_EQ(word & PTE_PPN_MASK, attrs.frame & PTE_PPN_MASK);

    DecodedPte decoded = decodePte(word, PAGE_SHIFT_4K);
    CHECK(decoded.valid);
    CHECK(decoded.dirty);
    CHECK_EQ(decoded.plv, 3);
    CHECK(decoded.rplv);
    CHECK(decoded.nr);
    CHECK(decoded.nx);
    CHECK_EQ(decoded.frame4k, attrs.frame & PTE_PPN_MASK);

    // The G/H bit aliases bit 6; interpretation depends on the walk level.
    PteAttrs huge = makePte(0, false, true, false, false, false, true, PAGE_SHIFT_2M);
    huge.frame = 0x0000'0000'0100'0000ULL;
    u64 hugeWord = encodePte(huge);
    CHECK((hugeWord & PTE_G) != 0);

    DecodedPte atPmd = decodePte(hugeWord, PAGE_SHIFT_2M);
    CHECK(atPmd.huge);
    CHECK(!atPmd.global);

    DecodedPte atPte = decodePte(hugeWord, PAGE_SHIFT_4K);
    CHECK(atPte.global);
    CHECK(!atPte.huge);

    CHECK_EQ(architecturalEcode(FaultKind::Pil), 11);
    CHECK_EQ(architecturalEcode(FaultKind::PIS), 12);
    CHECK_EQ(architecturalEcode(FaultKind::PIF), 13);
    CHECK_EQ(architecturalEcode(FaultKind::PME), 14);
    CHECK_EQ(architecturalEcode(FaultKind::Ppi), 15);
    CHECK_EQ(architecturalEcode(FaultKind::Pnr), 16);
    CHECK_EQ(architecturalEcode(FaultKind::Pnx), 17);
}

// ---------------------------------------------------------------------------
// DMW VSEG / PLV enable parsing and matching.
// ---------------------------------------------------------------------------
TEST_CASE(test_dmw_parse_and_match) {
    // Documented LoongArch example: DMW0 = 0x9000_0000_0000_0011.
    DmwWindow window = DmwWindow::parse(0x9000'0000'0000'0011ULL);
    CHECK_EQ(window.vseg(), 9);
    CHECK_EQ(window.mat(), 1);
    CHECK(window.plvEnabled(0));
    CHECK(!window.plvEnabled(1));
    CHECK(!window.plvEnabled(2));
    CHECK(!window.plvEnabled(3));

    CHECK(window.matches(0x9000'0000'0000'0000ULL, 0));
    CHECK(!window.matches(0x8000'0000'0000'0000ULL, 0));
    CHECK(!window.matches(0x9000'0000'0000'0000ULL, 3));

    DmwWindow plv3Only = DmwWindow::parse((9ULL << 60) | (1ULL << 3));
    CHECK(plv3Only.plvEnabled(3));
    CHECK(!plv3Only.plvEnabled(0));
    CHECK(plv3Only.matches(0x9000'0000'0040'0000ULL, 3));
}

// ---------------------------------------------------------------------------
// Host-mode DMW bypasses paging and enforces its PLV enable bits.
// ---------------------------------------------------------------------------
TEST_CASE(test_dmw_host_direct_and_plv_gate) {
    IsolationEngine engine;
    engine.setDmw(0, (9ULL << 60) | (1ULL << 3));  // VSEG=9, PLV3 only
    const u64 va = 0x9000'0000'0040'0000ULL;        // direct PA = 0x400000

    engine.setPlv(3);
    u8 value = 0x7E;
    AccessResult ok = engine.write(va, &value, 1);
    CHECK(ok.ok);
    CHECK_EQ(memoryByte(engine, 0x400000), 0x7E);

    // PLV0 has no enable bit in this window: DMW does not match and the
    // empty primary page table yields PIS.
    engine.setPlv(0);
    u8 other = 0x11;
    AccessResult denied = engine.write(va, &other, 1);
    CHECK(!denied.ok);
    CHECK_EQ(denied.fault.kind, FaultKind::PIS);
    CHECK_EQ(memoryByte(engine, 0x400000), 0x7E);
}

// ---------------------------------------------------------------------------
// Headline requirement: RPLV=1 enforces exact PLV equality, so PLV0 cannot
// touch a PLV3 user page; the failed write is rolled back.
// ---------------------------------------------------------------------------
TEST_CASE(test_rplv_blocks_plv0_to_plv3) {
    IsolationEngine engine;
    engine.setPlv(0);  // super-admin / kernel context

    MapStatus mapped =
        engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL, makePte(3, true, true));
    CHECK_EQ(static_cast<int>(mapped), static_cast<int>(MapStatus::Ok));
    engine.memory().fill(0x0020'0000ULL, 0xAA, 4096);

    u8 writeValue = 0x5A;
    AccessResult result = engine.write(0x0010'0000ULL, &writeValue, 1);
    CHECK(!result.ok);
    CHECK_EQ(result.fault.kind, FaultKind::Ppi);
    CHECK_EQ(result.fault.ecode, 15);
    CHECK_EQ(result.fault.va, 0x0010'0000ULL);
    CHECK_EQ(result.fault.plv, 0);
    CHECK_EQ(memoryByte(engine, 0x0020'0000ULL), 0xAA);  // atomic: no byte landed

    // Read is equally denied.
    u8 readBack = 0;
    AccessResult readResult = engine.read(0x0010'0000ULL, &readBack, 1);
    CHECK(!readResult.ok);
    CHECK_EQ(readResult.fault.kind, FaultKind::Ppi);
    CHECK_EQ(readBack, 0);

    // Exact-match owner PLV3 may access.
    engine.setPlv(3);
    AccessResult allowed = engine.write(0x0010'0000ULL, &writeValue, 1);
    CHECK(allowed.ok);
    CHECK_EQ(memoryByte(engine, 0x0020'0000ULL), 0x5A);

    // With RPLV=0 the ordinary "not lower privilege" rule lets PLV0 touch
    // the PLV3 user page (the standard kernel-vs-user path).
    engine.setPlv(0);
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                                               makePte(3, false, true))),
             static_cast<int>(MapStatus::Ok));
    u8 kernelWrite = 0x3C;
    AccessResult normal = engine.write(0x0010'0000ULL, &kernelWrite, 1);
    CHECK(normal.ok);
    CHECK_EQ(memoryByte(engine, 0x0020'0000ULL), 0x3C);
}

// ---------------------------------------------------------------------------
// RPLV exactness in the reverse direction and the legacy PLV ordering rule.
// ---------------------------------------------------------------------------
TEST_CASE(test_rplv_reverse_and_legacy_order) {
    {
        IsolationEngine engine;
        engine.setPlv(3);
        engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL, makePte(0, true, true));
        u8 value = 1;
        AccessResult result = engine.write(0x0010'0000ULL, &value, 1);
        CHECK(!result.ok);
        CHECK_EQ(result.fault.kind, FaultKind::Ppi);
    }
    {
        IsolationEngine engine;
        engine.setPlv(3);
        engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL, makePte(0, false, true));
        u8 value = 1;
        AccessResult result = engine.write(0x0010'0000ULL, &value, 1);
        CHECK(!result.ok);
        CHECK_EQ(result.fault.kind, FaultKind::Ppi);  // PLV3 > PTE.PLV0
    }
    {
        IsolationEngine engine;
        engine.setPlv(2);
        engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL, makePte(2, true, true));
        u8 value = 1;
        CHECK(engine.write(0x0010'0000ULL, &value, 1).ok);  // exact PLV2 match
    }
}

// ---------------------------------------------------------------------------
// The seven architectural fault classes map to the right access semantics.
// ---------------------------------------------------------------------------
TEST_CASE(test_architectural_fault_classes) {
    {
        IsolationEngine engine;
        engine.setPlv(0);
        u8 buffer[8] = {};
        CHECK_EQ(engine.read(0x0010'0000ULL, buffer, 1).fault.kind, FaultKind::Pil);
        u8 value = 1;
        CHECK_EQ(engine.write(0x0010'0000ULL, &value, 1).fault.kind, FaultKind::PIS);
        CHECK_EQ(engine.fetch(0x0010'0000ULL, 4).fault.kind, FaultKind::PIF);
    }
    {
        // D=0: stores raise PME; loads are allowed.
        IsolationEngine engine;
        engine.setPlv(0);
        CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                                                   makePte(0, false, false))),
                 static_cast<int>(MapStatus::Ok));
        u8 value = 1;
        AccessResult store = engine.write(0x0010'0000ULL, &value, 1);
        CHECK(!store.ok);
        CHECK_EQ(store.fault.kind, FaultKind::PME);
        CHECK_EQ(store.fault.ecode, 14);
        u8 loaded = 0;
        CHECK(engine.read(0x0010'0000ULL, &loaded, 1).ok);
    }
    {
        // NR=1 blocks loads but not stores (D governs writability).
        IsolationEngine engine;
        engine.setPlv(0);
        engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                          makePte(0, false, true, true, false));
        u8 loaded = 0;
        AccessResult read = engine.read(0x0010'0000ULL, &loaded, 1);
        CHECK(!read.ok);
        CHECK_EQ(read.fault.kind, FaultKind::Pnr);
        CHECK_EQ(read.fault.ecode, 16);
        u8 value = 9;
        CHECK(engine.write(0x0010'0000ULL, &value, 1).ok);
        CHECK_EQ(memoryByte(engine, 0x0020'0000ULL), 9);
    }
    {
        // NX=1 blocks instruction fetch but not data reads.
        IsolationEngine engine;
        engine.setPlv(0);
        engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                          makePte(0, false, true, false, true));
        AccessResult fetch = engine.fetch(0x0010'0000ULL, 4);
        CHECK(!fetch.ok);
        CHECK_EQ(fetch.fault.kind, FaultKind::Pnx);
        CHECK_EQ(fetch.fault.ecode, 17);
        u8 loaded = 0;
        CHECK(engine.read(0x0010'0000ULL, &loaded, 1).ok);
    }
}

// ---------------------------------------------------------------------------
// Cross-page unaligned 8-byte write: second page invalid -> atomic rollback
// of the bytes already staged on the first page.
// ---------------------------------------------------------------------------
TEST_CASE(test_cross_page_write_rollback_on_invalid_page) {
    IsolationEngine engine;
    engine.setPlv(0);
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                                               makePte(0, false, true))),
             static_cast<int>(MapStatus::Ok));
    engine.memory().fill(0x0020'0FF9ULL, 0xAA, 7);

    const u64 va = 0x0010'0FF9ULL;  // 7 bytes in page 0x100000, 1 in 0x101000
    u8 source[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};

    AccessResult result = engine.write(va, source, sizeof(source));
    CHECK(!result.ok);
    CHECK_EQ(result.fault.kind, FaultKind::PIS);
    CHECK_EQ(result.fault.ecode, 12);
    CHECK_EQ(result.fault.va, 0x0010'1000ULL);
    CHECK(engine.rollbackCount() >= 1);

    u8 restored[7] = {};
    CHECK(engine.memory().readBytes(0x0020'0FF9ULL, restored, 7));
    for (u8 byte : restored) CHECK_EQ(byte, 0xAA);

    // After mapping the missing page, the same cross-page write commits and
    // reads back correctly across the boundary.
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'1000ULL, 0x0020'1000ULL,
                                               makePte(0, false, true))),
             static_cast<int>(MapStatus::Ok));
    AccessResult committed = engine.write(va, source, sizeof(source));
    CHECK(committed.ok);

    u8 direct[8] = {};
    CHECK(engine.memory().readBytes(0x0020'0FF9ULL, direct, 8));
    CHECK(std::memcmp(direct, source, 8) == 0);

    u8 readBack[8] = {};
    AccessResult read = engine.read(va, readBack, sizeof(readBack));
    CHECK(read.ok);
    CHECK(std::memcmp(readBack, source, 8) == 0);
}

// ---------------------------------------------------------------------------
// Cross-page write where the second page is a PLV3 RPLV page under PLV0:
// the PPI fault must roll back the first segment as well.
// ---------------------------------------------------------------------------
TEST_CASE(test_cross_page_rollback_on_rplv_violation) {
    IsolationEngine engine;
    engine.setPlv(0);
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                                               makePte(0, false, true))),
             static_cast<int>(MapStatus::Ok));
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'1000ULL, 0x0020'1000ULL,
                                               makePte(3, true, true))),
             static_cast<int>(MapStatus::Ok));
    engine.memory().fill(0x0020'0FF9ULL, 0xBB, 7);

    const u64 va = 0x0010'0FF9ULL;
    u8 source[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    AccessResult result = engine.write(va, source, 8);
    CHECK(!result.ok);
    CHECK_EQ(result.fault.kind, FaultKind::Ppi);
    CHECK_EQ(result.fault.ecode, 15);
    CHECK_EQ(result.fault.va, 0x0010'1000ULL);

    u8 restored[7] = {};
    CHECK(engine.memory().readBytes(0x0020'0FF9ULL, restored, 7));
    for (u8 byte : restored) CHECK_EQ(byte, 0xBB);
    CHECK_EQ(memoryByte(engine, 0x0020'1000ULL), 0);
}

// ---------------------------------------------------------------------------
// 64-bit address wraparound is rejected before any access.
// ---------------------------------------------------------------------------
TEST_CASE(test_address_wraparound_rejected) {
    IsolationEngine engine;
    u8 source[32] = {};
    AccessResult writeWrap = engine.write(0xFFFF'FFFF'FFFF'FFF0ULL, source, 32);
    CHECK(!writeWrap.ok);
    CHECK_EQ(writeWrap.fault.kind, FaultKind::AddressWrap);

    u8 destination[16] = {};
    AccessResult readWrap = engine.read(0xFFFF'FFFF'FFFF'FFF8ULL, destination, 16);
    CHECK(!readWrap.ok);
    CHECK_EQ(readWrap.fault.kind, FaultKind::AddressWrap);

    AccessResult zero = engine.write(0x1000ULL, source, 0);
    CHECK(zero.ok);
}

// ---------------------------------------------------------------------------
// TLB tags: strict GID, ASID unless G=1, invalidation.
// ---------------------------------------------------------------------------
TEST_CASE(test_tlb_gid_asid_tags) {
    Tlb tlb;
    PteAttrs attrs = makePte(3, false, true);
    tlb.insert(1, 0x100, 0x0010'0000ULL, PAGE_SHIFT_4K, 0x0020'0000ULL, attrs);

    CHECK(tlb.lookup(1, 0x100, 0x0010'0000ULL) != nullptr);
    CHECK(tlb.lookup(1, 0x101, 0x0010'0000ULL) == nullptr);  // ASID mismatch
    CHECK_EQ(tlb.asidMismatchRejects(), 1);
    CHECK(tlb.lookup(2, 0x100, 0x0010'0000ULL) == nullptr);  // GID mismatch
    CHECK_EQ(tlb.gidMismatchRejects(), 1);

    PteAttrs global = makePte(3, false, true, false, false, true);
    tlb.insert(1, 0x100, 0x0020'0000ULL, PAGE_SHIFT_4K, 0x0030'0000ULL, global);
    CHECK(tlb.lookup(1, 0x999, 0x0020'0000ULL) != nullptr);  // G ignores ASID
    CHECK(tlb.lookup(2, 0x999, 0x0020'0000ULL) == nullptr);  // G never ignores GID

    tlb.invalidateGid(1);
    CHECK(tlb.lookup(1, 0x100, 0x0010'0000ULL) == nullptr);
    CHECK(tlb.lookup(1, 0x999, 0x0020'0000ULL) == nullptr);
}

// ---------------------------------------------------------------------------
// Cross-GID alias interception through the full guest DMW + stage-2 path.
// ---------------------------------------------------------------------------
TEST_CASE(test_tlb_hit_rechecks_permissions) {
    // RPLV exactness is re-evaluated on a TLB hit with a new PLV context.
    {
        IsolationEngine engine;
        engine.setPlv(3);
        CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                                                   makePte(3, true, true))),
                 static_cast<int>(MapStatus::Ok));
        u8 value = 1;
        CHECK(engine.write(0x0010'0000ULL, &value, 1).ok);  // PLV3 caches entry
        CHECK(engine.tlb().hits() == 0);                     // first access is a miss

        engine.setPlv(0);  // super-admin now accesses the cached PLV3 RPLV page
        u8 intruder = 0x99;
        AccessResult result = engine.write(0x0010'0000ULL, &intruder, 1);
        CHECK(!result.ok);
        CHECK_EQ(result.fault.kind, FaultKind::Ppi);
        CHECK(engine.tlb().hits() >= 1);  // served from TLB but adjudicated
        CHECK_EQ(memoryByte(engine, 0x0020'0000ULL), 1);     // cached write only
    }
    // D=0 is re-checked on a TLB hit after a successful load populated it.
    {
        IsolationEngine engine;
        engine.setPlv(0);
        CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0020'0000ULL,
                                                   makePte(0, false, false))),
                 static_cast<int>(MapStatus::Ok));
        u8 loaded = 0;
        CHECK(engine.read(0x0010'0000ULL, &loaded, 1).ok);  // load caches D=0 entry
        u8 value = 1;
        AccessResult store = engine.write(0x0010'0000ULL, &value, 1);
        CHECK(!store.ok);
        CHECK_EQ(store.fault.kind, FaultKind::PME);
        CHECK(engine.tlb().hits() >= 1);
    }
}

// ---------------------------------------------------------------------------
// Cross-GID alias interception through the full guest DMW + stage-2 path.
// ---------------------------------------------------------------------------
TEST_CASE(test_cross_gid_alias_blocked) {
    IsolationEngine engine;
    engine.setPlv(3);
    engine.setGuest(true, 1);
    engine.setAsid(0x123);
    engine.setDmw(0, (9ULL << 60) | (1ULL << 3));
    const u64 va = 0x9000'0000'0040'0000ULL;  // DMW direct GPA = 0x400000

    CHECK_EQ(static_cast<int>(engine.mapStage2(1, 0x0040'0000ULL, 0x0050'0000ULL,
                                               makePte(3, false, true))),
             static_cast<int>(MapStatus::Ok));
    u8 patternGid1 = 0xA5;
    CHECK(engine.write(va, &patternGid1, 1).ok);
    CHECK_EQ(memoryByte(engine, 0x0050'0000ULL), 0xA5);

    // Switch to a different guest GID. The GID=1 TLB entry must not alias.
    engine.setGuest(true, 2);
    u8 patternGid2 = 0x5A;
    AccessResult intruder = engine.write(va, &patternGid2, 1);
    CHECK(!intruder.ok);
    CHECK_EQ(intruder.fault.kind, FaultKind::PIS);  // GID2 has no stage-2 map
    CHECK(engine.tlb().gidMismatchRejects() >= 1);
    CHECK_EQ(memoryByte(engine, 0x0050'0000ULL), 0xA5);  // GID1 frame untouched

    // Give GID2 its own stage-2 frame; the access must land there, never
    // in GID1's frame.
    CHECK_EQ(static_cast<int>(engine.mapStage2(2, 0x0040'0000ULL, 0x0060'0000ULL,
                                               makePte(3, false, true))),
             static_cast<int>(MapStatus::Ok));
    CHECK(engine.write(va, &patternGid2, 1).ok);
    CHECK_EQ(memoryByte(engine, 0x0060'0000ULL), 0x5A);
    CHECK_EQ(memoryByte(engine, 0x0050'0000ULL), 0xA5);
}

// ---------------------------------------------------------------------------
// Guest mode without DMW: full GVA -> GPA -> HPA two-stage translation.
// ---------------------------------------------------------------------------
TEST_CASE(test_two_stage_gva_gpa_hpa) {
    IsolationEngine engine;
    engine.setPlv(3);
    engine.setGuest(true, 1);
    engine.setAsid(0x007);

    CHECK_EQ(static_cast<int>(engine.mapStage1(0x0010'0000ULL, 0x0020'0000ULL,
                                               makePte(3, false, true))),
             static_cast<int>(MapStatus::Ok));
    CHECK_EQ(static_cast<int>(engine.mapStage2(1, 0x0020'0000ULL, 0x0030'0000ULL,
                                               makePte(3, false, true))),
             static_cast<int>(MapStatus::Ok));

    u8 source[4] = {'L', 'A', '6', '4'};
    AccessResult write = engine.write(0x0010'0000ULL, source, sizeof(source));
    CHECK(write.ok);

    u8 destination[4] = {};
    AccessResult read = engine.read(0x0010'0000ULL, destination, sizeof(destination));
    CHECK(read.ok);
    CHECK(std::memcmp(destination, source, sizeof(source)) == 0);

    u8 hpa[4] = {};
    CHECK(engine.memory().readBytes(0x0030'0000ULL, hpa, 4));
    CHECK(std::memcmp(hpa, source, sizeof(source)) == 0);

    // Unmapped stage-1 page faults before stage-2 is consulted.
    AccessResult missing = engine.write(0x0010'1000ULL, source, 1);
    CHECK(!missing.ok);
    CHECK_EQ(missing.fault.kind, FaultKind::PIS);
}

// ---------------------------------------------------------------------------
// In guest mode a DMW hit is still constrained by the stage-2 page table.
// ---------------------------------------------------------------------------
TEST_CASE(test_guest_dmw_forced_through_stage2) {
    IsolationEngine engine;
    engine.setPlv(3);
    engine.setGuest(true, 7);
    engine.setDmw(0, (9ULL << 60) | (1ULL << 3));
    const u64 va = 0x9000'0000'0040'0000ULL;  // GPA = 0x400000
    u8 value = 1;

    // No stage-2 mapping for GID7: stage-2 invalid -> PIS.
    AccessResult noStage2 = engine.write(va, &value, 1);
    CHECK(!noStage2.ok);
    CHECK_EQ(noStage2.fault.kind, FaultKind::PIS);
    CHECK_EQ(noStage2.fault.gid, 7);

    // Stage-2 exists but is a PLV0 RPLV page; guest PLV3 is exact-mismatch.
    CHECK_EQ(static_cast<int>(engine.mapStage2(7, 0x0040'0000ULL, 0x0050'0000ULL,
                                               makePte(0, true, true))),
             static_cast<int>(MapStatus::Ok));
    engine.memory().fill(0x0050'0000ULL, 0xCD, 1);
    AccessResult rplvDenied = engine.write(va, &value, 1);
    CHECK(!rplvDenied.ok);
    CHECK_EQ(rplvDenied.fault.kind, FaultKind::Ppi);
    CHECK_EQ(memoryByte(engine, 0x0050'0000ULL), 0xCD);

    // Permissive stage-2 PLV3 mapping commits to the HPA frame.
    CHECK_EQ(static_cast<int>(engine.mapStage2(7, 0x0040'0000ULL, 0x0050'0000ULL,
                                               makePte(3, false, true))),
             static_cast<int>(MapStatus::Ok));
    AccessResult allowed = engine.write(va, &value, 1);
    CHECK(allowed.ok);
    CHECK_EQ(memoryByte(engine, 0x0050'0000ULL), 1);
}

// ---------------------------------------------------------------------------
// Huge pages (2MiB/1GiB) translate correctly and frame overlap is blocked.
// ---------------------------------------------------------------------------
TEST_CASE(test_huge_pages_and_frame_overlap) {
    {
        IsolationEngine engine;
        engine.setPlv(0);
        PteAttrs huge2m = makePte(0, false, true, false, false, false, true,
                                  PAGE_SHIFT_2M);
        CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0040'0000ULL, 0x0100'0000ULL,
                                                    huge2m)),
                 static_cast<int>(MapStatus::Ok));

        u64 value = 0x0102'0304'0506'0708ULL;
        CHECK(engine.write(0x0040'1234ULL, &value, sizeof(value)).ok);
        CHECK_EQ(engine.memory().readU64(0x0100'1234ULL), value);

        // Cross-4KiB-boundary access inside the same 2MiB frame.
        u8 source[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(engine.write(0x0040'0FF9ULL, source, 8).ok);
        u8 direct[8] = {};
        CHECK(engine.memory().readBytes(0x0100'0FF9ULL, direct, 8));
        CHECK(std::memcmp(direct, source, 8) == 0);
    }
    {
        IsolationEngine engine;
        engine.setPlv(0);
        PteAttrs huge2m = makePte(0, false, true, false, false, false, true,
                                  PAGE_SHIFT_2M);
        CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0080'0000ULL, 0x0080'0000ULL,
                                                    huge2m)),
                 static_cast<int>(MapStatus::Ok));

        // A 4KiB frame inside the registered 2MiB frame overlaps.
        MapStatus overlap4k =
            engine.mapPrimary(0x0090'0000ULL, 0x0080'1000ULL, makePte(0));
        CHECK_EQ(static_cast<int>(overlap4k), static_cast<int>(MapStatus::FrameOverlap));

        // Re-registering the identical huge frame is also an overlap.
        MapStatus overlapSame =
            engine.mapPrimary(0x00A0'0000ULL, 0x0080'0000ULL, huge2m);
        CHECK_EQ(static_cast<int>(overlapSame),
                 static_cast<int>(MapStatus::FrameOverlap));

        // A 1GiB frame covering the 2MiB frame overlaps.
        PteAttrs huge1g = makePte(0, false, true, false, false, false, true,
                                   PAGE_SHIFT_1G);
        MapStatus overlap1g =
            engine.mapPrimary(0x0000'0000ULL, 0x0000'0000ULL, huge1g);
        CHECK_EQ(static_cast<int>(overlap1g),
                 static_cast<int>(MapStatus::FrameOverlap));

        // Misaligned huge frame rejected at mapping time.
        MapStatus misaligned =
            engine.mapPrimary(0x0040'0000ULL, 0x0040'1000ULL, huge2m);
        CHECK_EQ(static_cast<int>(misaligned),
                 static_cast<int>(MapStatus::BadAlignment));

        // A disjoint 2MiB frame is accepted.
        MapStatus disjoint =
            engine.mapPrimary(0x00C0'0000ULL, 0x00C0'0000ULL, huge2m);
        CHECK_EQ(static_cast<int>(disjoint), static_cast<int>(MapStatus::Ok));
        CHECK_EQ(engine.frames().size(), 2u);
    }
}

// ---------------------------------------------------------------------------
// WriteJournal rollback primitive.
// ---------------------------------------------------------------------------
TEST_CASE(test_journal_rollback) {
    Memory memory(4096);
    memory.fill(0, 0xAA, 16);
    WriteJournal journal(memory);
    u8 replacement[4] = {1, 2, 3, 4};
    CHECK(journal.write(4, replacement, 4));
    CHECK_EQ(memory.readU64(4) & 0xFFFF'FFFFULL, 0x0403'0201ULL);
    journal.rollback();
    u8 restored[16] = {};
    CHECK(memory.readBytes(0, restored, 16));
    for (u8 byte : restored) CHECK_EQ(byte, 0xAA);
}

// ---------------------------------------------------------------------------
// Explicit-context invocation path (super-admin host calling the engine with
// a chosen PLV/GID/ASID snapshot) and physical-range guarding.
// ---------------------------------------------------------------------------
TEST_CASE(test_explicit_context_and_physical_range) {
    IsolationEngine engine(1u << 20);  // 1 MiB RAM
    engine.setPlv(0);
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0010'0000ULL, 0x0000'1000ULL,
                                               makePte(0, false, true))),
             static_cast<int>(MapStatus::Ok));

    CpuContext userContext{3, false, 0, 0};
    u8 buffer[4] = {0};
    AccessResult denied = engine.access(userContext, AccessKind::Load,
                                        0x0010'0000ULL, buffer, 4);
    CHECK(!denied.ok);
    CHECK_EQ(denied.fault.kind, FaultKind::Ppi);

    CpuContext kernelContext{0, false, 0, 0};
    u8 source[4] = {'O', 'K', '!', '\0'};
    AccessResult written = engine.access(kernelContext, AccessKind::Store,
                                         0x0010'0000ULL,
                                         const_cast<u8*>(source), 4);
    CHECK(written.ok);
    AccessResult read = engine.access(kernelContext, AccessKind::Load,
                                      0x0010'0000ULL, buffer, 4);
    CHECK(read.ok);
    CHECK(std::memcmp(buffer, source, 4) == 0);

    // A mapping whose resolved frame lies outside the 1 MiB backing memory
    // is rejected with PhysicalRange during the per-segment bounds check.
    CHECK_EQ(static_cast<int>(engine.mapPrimary(0x0020'0000ULL, 0x0020'0000ULL,
                                               makePte(0, false, true))),
             static_cast<int>(MapStatus::Ok));
    u8 out[1] = {};
    AccessResult rangeFault = engine.read(0x0020'0000ULL, out, 1);
    CHECK(!rangeFault.ok);
    CHECK_EQ(rangeFault.fault.kind, FaultKind::PhysicalRange);

    // A write to the same out-of-RAM mapping must roll back (no journal
    // bytes can be committed outside memory).
    u8 beyond = 0x77;
    AccessResult rangeWrite = engine.write(0x0020'0000ULL, &beyond, 1);
    CHECK(!rangeWrite.ok);
    CHECK_EQ(rangeWrite.fault.kind, FaultKind::PhysicalRange);
}

}  // namespace

int main() {
    std::printf("== la64_isol unit tests (LoongArch64 LVZ isolation engine) ==\n");
    int failedTests = 0;
    for (const TestCase& test : testRegistry()) {
        int failuresBefore = g_failures;
        std::printf("[RUN ] %s\n", test.name);
        try {
            test.fn();
        } catch (const std::exception& ex) {
            ++g_failures;
            std::printf("  [EXCEPTION] %s: %s\n", test.name, ex.what());
        } catch (...) {
            ++g_failures;
            std::printf("  [EXCEPTION] %s: unknown\n", test.name);
        }
        if (g_failures > failuresBefore) {
            ++failedTests;
            std::printf("[FAIL] %s\n", test.name);
        } else {
            std::printf("[ OK ] %s\n", test.name);
        }
    }
    std::printf("\n%d checks, %d failures, %d test case(s) failed\n",
                g_checks, g_failures, failedTests);
    return failedTests == 0 && g_failures == 0 ? 0 : 1;
}
