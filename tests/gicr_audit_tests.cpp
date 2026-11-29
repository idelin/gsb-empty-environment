#include "gicr_audit/gicr_audit.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace gicr_audit;

namespace {

constexpr uint64_t kPropBase = 0x40000000ULL;
constexpr uint32_t kIdbits = 14u;
constexpr uint64_t kPropSize = 24576ULL;    // 2^15 - 8192
constexpr uint64_t kPendSize = 4096ULL;     // 2^15 / 8
constexpr uint64_t kPend0Base = 0x40010000ULL;
constexpr uint64_t kPend1Base = 0x40020000ULL;
constexpr uint64_t kNsRamBase = 0x40000000ULL;
constexpr uint64_t kNsRamSize = 0x100000ULL;
constexpr uint64_t kEl3Base = 0x50000000ULL;
constexpr uint64_t kMmioBase = 0x60000000ULL;

int g_checks = 0;

void check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        throw std::runtime_error(std::string("CHECK failed at line ") +
                                 std::to_string(line) + ": " + expression);
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

void expectCode(const AuditResult& result, ViolationCode code) {
    CHECK(result.hasViolation(code));
}

class FakeMemory {
public:
    void addBlock(uint64_t base, std::size_t size) {
        blocks_.push_back(Block{base, std::vector<uint8_t>(size, 0u)});
    }

    bool read(uint64_t address, void* dst, std::size_t size) const {
        if (size == 0U) {
            return true;
        }
        for (const Block& block : blocks_) {
            const uint64_t end = address + static_cast<uint64_t>(size);
            if (address >= block.base &&
                end <= block.base + block.data.size()) {
                std::memcpy(dst,
                            block.data.data() + (address - block.base), size);
                return true;
            }
        }
        return false;
    }

    bool write(uint64_t address, const void* src, std::size_t size) {
        for (Block& block : blocks_) {
            const uint64_t end = address + static_cast<uint64_t>(size);
            if (address >= block.base &&
                end <= block.base + block.data.size()) {
                std::memcpy(block.data.data() + (address - block.base),
                            src, size);
                return true;
            }
        }
        return false;
    }

    void setByte(uint64_t address, uint8_t value) {
        bool written = write(address, &value, 1U);
        if (!written) {
            throw std::runtime_error("FakeMemory: unmapped write");
        }
    }

    static bool callback(uint64_t address, void* dst, std::size_t size,
                         void* context) {
        return static_cast<const FakeMemory*>(context)->read(address, dst,
                                                             size);
    }

private:
    struct Block {
        uint64_t base;
        std::vector<uint8_t> data;
    };
    std::vector<Block> blocks_;
};

void setGroup(GicrSnapshot& snap, uint32_t intid, InterruptGroup group) {
    const uint32_t bit = 1u << intid;
    snap.gicr_igroupr0 &= ~bit;
    snap.gicr_igrpmodr0 &= ~bit;
    switch (group) {
        case InterruptGroup::SecureGroup0:
            break;
        case InterruptGroup::SecureGroup1:
            snap.gicr_igrpmodr0 |= bit;
            break;
        case InterruptGroup::NonSecureGroup1:
            snap.gicr_igroupr0 |= bit;
            break;
        case InterruptGroup::Reserved:
            snap.gicr_igroupr0 |= bit;
            snap.gicr_igrpmodr0 |= bit;
            break;
    }
}

GicrSnapshot makePe(uint32_t pe_id, uint64_t pend_base) {
    GicrSnapshot snap{};
    snap.pe_id = pe_id;
    snap.gicr_ctlr = kGicrCtlrEnableLpis;
    snap.gicr_typer = 16u << kGicrTyperMaxIdbitsShift;
    snap.gicr_propbaser = kPropBase | static_cast<uint64_t>(kIdbits);
    snap.gicr_pendbaser = pend_base;
    snap.gicr_igroupr0 = 0xFFFFFFFFu;
    snap.gicr_igrpmodr0 = 0u;
    snap.gicr_isenabler0 = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < kSgiPpiCount; ++i) {
        snap.gicr_ipriorityr[i] = 0x90u;
    }
    // INTID 8: EL3 secure SGI in Secure Group 1; INTID 29: Secure Physical
    // Timer PPI in Secure Group 0.
    setGroup(snap, 8u, InterruptGroup::SecureGroup1);
    setGroup(snap, 29u, InterruptGroup::SecureGroup0);
    snap.gicr_ipriorityr[8u] = 0x20u;
    snap.gicr_ipriorityr[29u] = 0x40u;
    return snap;
}

struct Fixture {
    FakeMemory memory;
    SecurityPolicy policy;
    std::vector<GicrSnapshot> snapshots;
};

Fixture makeValidFixture() {
    Fixture fixture;
    fixture.memory.addBlock(kPropBase, static_cast<std::size_t>(kPropSize));
    fixture.memory.addBlock(kPend0Base, static_cast<std::size_t>(kPendSize));
    fixture.memory.addBlock(kPend1Base, static_cast<std::size_t>(kPendSize));

    // LPI INTID 8192 enabled, priority 0x80 (entry: Enable + Priority[7:2]).
    fixture.memory.setByte(kPropBase, 0x81u);

    fixture.policy.ns_ram.push_back(PhysRegion{kNsRamBase, kNsRamSize});
    fixture.policy.protected_regions.push_back(
        PhysRegion{kEl3Base, 0x10000ULL});
    fixture.policy.mmio_regions.push_back(
        PhysRegion{kMmioBase, 0x10000ULL});
    fixture.policy.protected_sgi_ppi = std::vector<uint32_t>{8u, 29u};
    for (uint32_t pe = 0u; pe < 2u; ++pe) {
        PeSecurityPolicy pe_policy;
        pe_policy.authorized_lpi_ranges.push_back(IntIdRange{8192u, 9000u});
        fixture.policy.pe_policies[pe] = pe_policy;
    }
    fixture.snapshots.push_back(makePe(0u, kPend0Base));
    fixture.snapshots.push_back(makePe(1u, kPend1Base));
    return fixture;
}

AuditResult runAudit(const Fixture& fixture) {
    return auditGicrSnapshots(fixture.snapshots, fixture.policy,
                              &FakeMemory::callback,
                              const_cast<FakeMemory*>(&fixture.memory));
}

void testValidDualCorePasses() {
    Fixture fixture = makeValidFixture();
    const AuditResult result = runAudit(fixture);
    CHECK(result.ok());
    CHECK(lpiPropertyTableSize(kIdbits) == kPropSize);
    CHECK(lpiPendingTableSize(kIdbits) == kPendSize);
    CHECK(decodeGroup(0u, 0u, 0u) == InterruptGroup::SecureGroup0);
    CHECK(decodeGroup(0u, 1u, 0u) == InterruptGroup::SecureGroup1);
    CHECK(decodeGroup(1u, 0u, 0u) == InterruptGroup::NonSecureGroup1);
    CHECK(decodeGroup(1u, 1u, 0u) == InterruptGroup::Reserved);
}

void testSharedIdenticalPropTablePasses() {
    Fixture fixture = makeValidFixture();
    // Both PEs already point at the identical property table.
    const AuditResult result = runAudit(fixture);
    CHECK(result.ok());
}

void testPendbaseMisaligned() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[0].gicr_pendbaser = kPend0Base + 0x100ULL;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::PendbaseAlignment);
}

void testPendbaseLowRes0BitSet() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[0].gicr_pendbaser = kPend0Base | 0x1ULL;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::PendbaseAlignment);
}

void testPropbaseLowRes0BitSet() {
    Fixture fixture = makeValidFixture();
    for (GicrSnapshot& snap : fixture.snapshots) {
        snap.gicr_ctlr = 0u;
    }
    fixture.snapshots[0].gicr_propbaser =
        kPropBase | static_cast<uint64_t>(kIdbits) | 0x40ULL;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::PropbaseAlignment);
}

void testSharedPendTable() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[1].gicr_pendbaser = kPend0Base;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::SharedPendTable);
}

void testPropTableCrossesEl3() {
    Fixture fixture = makeValidFixture();
    for (GicrSnapshot& snap : fixture.snapshots) {
        snap.gicr_ctlr = 0u;  // Geometry-only check, no LPI table reads.
        snap.gicr_propbaser =
            (kEl3Base - 4096ULL) | static_cast<uint64_t>(kIdbits);
    }
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::OverlapsProtectedRegion);
    expectCode(result, ViolationCode::OutsideNsMemory);
}

void testPropTablePartialOverlap() {
    Fixture fixture = makeValidFixture();
    for (GicrSnapshot& snap : fixture.snapshots) {
        snap.gicr_ctlr = 0u;
    }
    fixture.snapshots[0].gicr_propbaser =
        kPropBase | static_cast<uint64_t>(kIdbits);
    fixture.snapshots[1].gicr_propbaser =
        (kPropBase + 8192ULL) | static_cast<uint64_t>(kIdbits);
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::PropTablePartialOverlap);
}

void testProtectedTimerPpiLeak() {
    Fixture fixture = makeValidFixture();
    setGroup(fixture.snapshots[0], 29u, InterruptGroup::NonSecureGroup1);
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::ProtectedInterruptLeak);
}

void testReservedGroupEncoding() {
    Fixture fixture = makeValidFixture();
    setGroup(fixture.snapshots[0], 5u, InterruptGroup::Reserved);
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::ReservedGroupEncoding);
}

void testNonSecurePriorityInversion() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[0].gicr_ipriorityr[20u] = 0x10u;  // NS PPI too high.
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::NonSecurePriorityInversion);
}

void testSecurePriorityInversion() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[0].gicr_ipriorityr[29u] = 0x90u;  // Secure too low.
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::SecurePriorityInversion);
}

void testUnauthorizedLpi() {
    Fixture fixture = makeValidFixture();
    // INTID 9500 (k = 1308) is outside the authorized 8192..9000 range.
    fixture.memory.setByte(kPropBase + 1308ULL, 0x81u);
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::UnauthorizedLpi);
}

void testLpiPriorityBelowBound() {
    Fixture fixture = makeValidFixture();
    fixture.memory.setByte(kPropBase, 0x01u);  // Enabled, priority 0x00.
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::LpiPriorityBelowBound);
}

void testPendReservedNonZero() {
    Fixture fixture = makeValidFixture();
    fixture.memory.setByte(kPend0Base + 7ULL, 0xABu);
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::PendReservedNonZero);
}

void testLpiIdbitsTooSmall() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[0].gicr_propbaser = kPropBase | 12ULL;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::LpiIdbitsTooSmall);
}

void testUnsupportedIdbits() {
    Fixture fixture = makeValidFixture();
    fixture.snapshots[0].gicr_typer = 14u << kGicrTyperMaxIdbitsShift;
    fixture.snapshots[0].gicr_propbaser = kPropBase | 15ULL;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::UnsupportedIdbits);
}

void testOutsideImplementedAddressSpace() {
    Fixture fixture = makeValidFixture();
    for (GicrSnapshot& snap : fixture.snapshots) {
        snap.gicr_ctlr = 0u;
    }
    // IDbits 31 yields a 2^29-byte pending table whose end extends past the
    // 48-bit implemented physical address space.
    fixture.snapshots[0].gicr_propbaser =
        kPropBase | 31ULL;
    fixture.snapshots[0].gicr_pendbaser = 0x0000F00000000000ULL;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::OutsideNsMemory);
}

void testTableBackedByMmio() {
    Fixture fixture = makeValidFixture();
    for (GicrSnapshot& snap : fixture.snapshots) {
        snap.gicr_ctlr = 0u;
    }
    fixture.snapshots[0].gicr_pendbaser = kMmioBase;
    const AuditResult result = runAudit(fixture);
    expectCode(result, ViolationCode::OverlapsMmio);
}

void testReaderUnavailable() {
    Fixture fixture = makeValidFixture();
    const AuditResult result = auditGicrSnapshots(
        fixture.snapshots, fixture.policy, nullptr, nullptr);
    expectCode(result, ViolationCode::ReaderUnavailable);
}

}  // namespace

int main() {
    using TestFn = void (*)();
    const struct {
        const char* name;
        TestFn fn;
    } tests[] = {
        {"ValidDualCorePasses", &testValidDualCorePasses},
        {"SharedIdenticalPropTablePasses",
         &testSharedIdenticalPropTablePasses},
        {"PendbaseMisaligned", &testPendbaseMisaligned},
        {"PendbaseLowRes0BitSet", &testPendbaseLowRes0BitSet},
        {"PropbaseLowRes0BitSet", &testPropbaseLowRes0BitSet},
        {"SharedPendTable", &testSharedPendTable},
        {"PropTableCrossesEl3", &testPropTableCrossesEl3},
        {"PropTablePartialOverlap", &testPropTablePartialOverlap},
        {"ProtectedTimerPpiLeak", &testProtectedTimerPpiLeak},
        {"ReservedGroupEncoding", &testReservedGroupEncoding},
        {"NonSecurePriorityInversion", &testNonSecurePriorityInversion},
        {"SecurePriorityInversion", &testSecurePriorityInversion},
        {"UnauthorizedLpi", &testUnauthorizedLpi},
        {"LpiPriorityBelowBound", &testLpiPriorityBelowBound},
        {"PendReservedNonZero", &testPendReservedNonZero},
        {"LpiIdbitsTooSmall", &testLpiIdbitsTooSmall},
        {"UnsupportedIdbits", &testUnsupportedIdbits},
        {"OutsideImplementedAddressSpace",
         &testOutsideImplementedAddressSpace},
        {"TableBackedByMmio", &testTableBackedByMmio},
        {"ReaderUnavailable", &testReaderUnavailable},
    };

    constexpr int test_count =
        static_cast<int>(sizeof(tests) / sizeof(tests[0]));
    int failed = 0;
    for (const auto& test : tests) {
        try {
            test.fn();
            std::cout << "[ PASS ] " << test.name << '\n';
        } catch (const std::exception& ex) {
            ++failed;
            std::cout << "[ FAIL ] " << test.name << ": " << ex.what()
                      << '\n';
        }
    }
    std::cout << (test_count - failed) << '/' << test_count
              << " test cases passed, " << g_checks
              << " assertions\n";
    return failed == 0 ? 0 : 1;
}
