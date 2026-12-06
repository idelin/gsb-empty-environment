#include "nios2/tlb_isolation.hpp"

#include <cstdint>
#include <cstdio>

namespace {

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "check failed at line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

nios2::Config config(std::uint16_t entries,
                     std::uint8_t ways,
                     std::uint8_t pid_bits = 8u) {
    nios2::Config result;
    result.entries = entries;
    result.ways = ways;
    result.pid_bits = pid_bits;
    return result;
}

nios2::TlbEntry readable(std::uint32_t vpn,
                         std::uint32_t pfn,
                         std::uint16_t pid,
                         bool global = false) {
    nios2::TlbEntry entry;
    entry.vpn = vpn;
    entry.pfn = pfn;
    entry.pid = pid;
    entry.global = global;
    entry.read = true;
    entry.cacheable = true;
    return entry;
}

void testRegisterEncoding() {
    nios2::TlbEntry entry;
    entry.pfn = 0x12345u;
    entry.global = true;
    entry.execute = true;
    entry.write = true;
    entry.read = true;
    entry.cacheable = true;
    entry.ig = 0x5Au;

    const std::uint32_t encoded = nios2::TlbIsolationEngine::encodeTlbAcc(entry);
    CHECK((encoded & 0xFFFFFu) == 0x12345u);
    CHECK((encoded & (1u << 20)) != 0u);
    CHECK((encoded & (1u << 21)) != 0u);
    CHECK((encoded & (1u << 22)) != 0u);
    CHECK((encoded & (1u << 23)) != 0u);
    CHECK((encoded & (1u << 24)) != 0u);
    CHECK(((encoded >> 25) & 0x7Fu) == 0x5Au);

    const nios2::TlbEntry decoded = nios2::TlbIsolationEngine::decodeTlbAcc(encoded);
    CHECK(decoded.pfn == entry.pfn);
    CHECK(decoded.global == entry.global);
    CHECK(decoded.execute == entry.execute);
    CHECK(decoded.write == entry.write);
    CHECK(decoded.read == entry.read);
    CHECK(decoded.cacheable == entry.cacheable);
    CHECK(decoded.ig == entry.ig);

    const std::uint32_t pteaddr =
        (0x155u << 22) | ((0xABCDEu & 0xFFFFFu) << 2);
    CHECK(nios2::TlbIsolationEngine::vpnFromPteAddr(pteaddr) == 0xABCDEu);
    CHECK(nios2::TlbIsolationEngine::wayFromValue(
               static_cast<std::uint32_t>(0xBu << 20)) == 0xBu);
}

void testPidIsolationAndGlobalPages() {
    nios2::TlbIsolationEngine engine(config(8u, 4u));
    const std::uint32_t vpn = 0x20u;

    CHECK(engine.map(0u, readable(vpn, 0x100u, 1u)));
    CHECK(engine.map(1u, readable(vpn, 0x200u, 2u)));

    CHECK(engine.setPid(1u));
    nios2::Translation result = engine.translate((vpn << 12) | 0x345u);
    CHECK(result.valid);
    CHECK(result.physical_address == 0x100345u);

    CHECK(engine.setPid(2u));
    result = engine.translate((vpn << 12) | 0x345u);
    CHECK(result.valid);
    CHECK(result.physical_address == 0x200345u);

    CHECK(engine.setPid(3u));
    CHECK(!engine.translate(vpn << 12).valid);
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::TlbMiss);

    CHECK(engine.map(2u, readable(0x21u, 0x300u, 0u, true)));
    result = engine.translate(0x21000u);
    CHECK(result.valid);
    CHECK(result.physical_address == 0x300000u);
    CHECK(engine.setPid(0xFEu));
    result = engine.translate(0x21000u);
    CHECK(result.valid);
    CHECK(result.physical_address == 0x300000u);
}

void testPermissionArbitration() {
    nios2::TlbIsolationEngine engine(config(8u, 2u));

    nios2::TlbEntry entry;
    entry.vpn = 0x30u;
    entry.pfn = 0x400u;
    entry.pid = 0u;
    entry.read = true;
    entry.write = false;
    entry.execute = false;
    CHECK(engine.map(0u, entry));

    nios2::Translation result = engine.translate(0x30000u, nios2::AccessType::Read);
    CHECK(result.valid);
    CHECK(result.physical_address == 0x400000u);

    result = engine.translate(0x30000u, nios2::AccessType::Write);
    CHECK(!result.valid);
    CHECK(result.cause == nios2::ExceptionCause::TlbPermission);
    CHECK(result.fault_address == 0x30000u);
    CHECK(engine.exceptionState().nios_cause == 15);
    CHECK(engine.exceptionState().data_access);
    CHECK(engine.exceptionState().permission_violation);
    CHECK((engine.readTlbMisc() & (1u << 0)) != 0u);
    CHECK((engine.readTlbMisc() & (1u << 1)) != 0u);

    engine.clearException();
    result = engine.translate(0x30000u, nios2::AccessType::Execute);
    CHECK(!result.valid);
    CHECK(engine.exceptionState().nios_cause == 13);
    CHECK(!engine.exceptionState().data_access);

    entry.execute = true;
    CHECK(engine.map(0u, entry));
    engine.clearException();
    result = engine.translate(0x30000u, nios2::AccessType::Execute);
    CHECK(result.valid);
    CHECK(engine.exceptionPending() == false);

    result = engine.translate(0x30005u, nios2::AccessType::Write);
    CHECK(!result.valid);
    CHECK(engine.exceptionState().address == 0x30005u);
}

void testUnprivilegedControlWritesAreAtomic() {
    nios2::TlbIsolationEngine engine(config(8u, 2u));
    CHECK(engine.setPid(3u));
    CHECK(engine.writePteAddr((0x55u << 2) | (0x12u << 22)));
    CHECK(engine.writeTlbAcc(0x00012345u));

    const std::uint32_t pteaddr_before = engine.readPteAddr();
    const std::uint32_t tlbacc_before = engine.readTlbAcc();
    nios2::TlbEntry mapped;
    mapped.vpn = 0x44u;
    mapped.pfn = 0x77u;
    mapped.pid = 3u;
    mapped.read = true;
    CHECK(engine.map(0u, mapped));

    engine.setSupervisor(false);
    CHECK(!engine.writePteAddr(0u));
    CHECK(!engine.writeTlbAcc(0u));
    CHECK(!engine.writeTlbMisc(0u));
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::SupervisorOnlyInstruction);
    CHECK(engine.exceptionState().nios_cause == 10);
    CHECK(engine.readPteAddr() == pteaddr_before);
    CHECK(engine.readTlbAcc() == tlbacc_before);
    CHECK(engine.readTlbMisc() == (3u << 4));

    nios2::TlbEntry found;
    CHECK(engine.findEntry(0u, 0x44u, found));
    CHECK(found.pfn == 0x77u);
}

void testCrossWayAliasKeepsState() {
    nios2::TlbIsolationEngine engine(config(2u, 2u));
    const std::uint32_t vpn = 0x51u;

    CHECK(engine.map(0u, readable(vpn, 0x111u, 4u)));
    const nios2::Snapshot before = engine.snapshot();

    CHECK(!engine.map(1u, readable(vpn, 0x222u, 4u)));
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::AliasConflict);
    const nios2::Snapshot after_failed_map = engine.snapshot();
    CHECK(after_failed_map.occupied[0u] == before.occupied[0u]);
    CHECK(after_failed_map.occupied[1u] == before.occupied[1u]);

    nios2::TlbEntry first;
    CHECK(!engine.findEntry(1u, vpn, first));
    CHECK(engine.findEntry(0u, vpn, first));
    CHECK(first.pfn == 0x111u);

    CHECK(after_failed_map.entries[0u].pfn == before.entries[0u].pfn);
    CHECK(after_failed_map.entries[1u].pfn == 0u);

    CHECK(engine.map(1u, readable(vpn, 0x222u, 5u)));
    CHECK(engine.findEntry(1u, vpn, first));
    CHECK(first.pfn == 0x222u);
}

void testControlRegisterTlbWriteAndRead() {
    nios2::TlbIsolationEngine engine(config(4u, 2u));
    const std::uint32_t vpn = 0x61u;
    const std::uint16_t pid = 6u;

    CHECK(engine.setPid(pid));
    CHECK(engine.writePteAddr(vpn << 2));

    const std::uint32_t write_misc = (0u << 20) |
                                     (1u << 18) |
                                     (static_cast<std::uint32_t>(pid) << 4);
    CHECK(engine.writeTlbMisc(write_misc));
    CHECK(engine.readTlbMisc() == write_misc);

    nios2::TlbEntry to_write;
    to_write.pfn = 0x2A0u;
    to_write.read = true;
    to_write.write = true;
    to_write.execute = true;
    to_write.cacheable = true;
    to_write.ig = 0x15u;
    const std::uint32_t tlbacc_value =
        nios2::TlbIsolationEngine::encodeTlbAcc(to_write);
    CHECK(engine.writeTlbAcc(tlbacc_value));

    nios2::TlbEntry installed;
    CHECK(engine.findEntry(0u, vpn, installed));
    CHECK(installed.pfn == 0x2A0u);
    CHECK(installed.read);
    CHECK(installed.write);
    CHECK(installed.execute);
    CHECK(installed.cacheable);
    CHECK(installed.ig == 0x15u);
    CHECK(nios2::TlbIsolationEngine::wayFromValue(engine.readTlbMisc()) == 1u);
    CHECK((engine.readTlbMisc() & (1u << 18)) != 0u);

    CHECK(engine.writePteAddr((0x99u << 2) | (0x3u << 22)));
    CHECK(engine.writeTlbMisc((0u << 20) | (1u << 19) | (0xEu << 4)));
    CHECK(nios2::TlbIsolationEngine::vpnFromPteAddr(engine.readPteAddr()) == vpn);
    CHECK((engine.readPteAddr() & (0x3FFu << 22)) == (0x3u << 22));
    CHECK((engine.readTlbMisc() & (1u << 19)) == 0u);
    CHECK(engine.pid() == pid);
    CHECK((engine.readTlbAcc() & 0xFFFFFu) == 0x2A0u);
    CHECK(engine.readTlbAcc() == tlbacc_value);
}

void testCrossPagePermissionAbortsAccess() {
    nios2::TlbIsolationEngine engine(config(8u, 4u));
    const std::uint32_t first_vpn = 0x70u;
    const std::uint32_t second_vpn = 0x71u;

    CHECK(engine.map(0u, readable(first_vpn, 0x700u, 0u)));
    nios2::TlbEntry denied = readable(second_vpn, 0x701u, 0u);
    denied.read = false;
    CHECK(engine.map(1u, denied));
    const nios2::Snapshot before = engine.snapshot();

    const std::uint32_t address = (first_vpn << 12) | 0xFFEu;
    nios2::Translation result =
        engine.translateRange(address, 4u, nios2::AccessType::Read);
    CHECK(!result.valid);
    CHECK(result.crossed_page);
    CHECK(result.cause == nios2::ExceptionCause::TlbPermission);
    CHECK(result.physical_address == 0u);
    CHECK(result.fault_way == 1u);
    CHECK(engine.exceptionState().address == (second_vpn << 12));
    CHECK(engine.exceptionState().request_address == address);
    CHECK(engine.exceptionState().cross_page);

    for (std::uint16_t index = 0u; index < 8u; ++index) {
        CHECK(engine.snapshot().occupied[index] == before.occupied[index]);
        CHECK(engine.snapshot().entries[index].pfn == before.entries[index].pfn);
    }

    denied.read = true;
    CHECK(engine.map(1u, denied));
    engine.clearException();
    result = engine.translateRange(address, 4u, nios2::AccessType::Read);
    CHECK(result.valid);
    CHECK(result.crossed_page);
    CHECK(result.physical_address == ((0x700u << 12) | 0xFFEu));

    nios2::Config strict = engine.config();
    strict.require_contiguous_cross_page = true;
    CHECK(engine.configure(strict));
    CHECK(engine.map(0u, readable(first_vpn, 0x700u, 0u)));
    CHECK(engine.map(1u, readable(second_vpn, 0x900u, 0u)));
    result = engine.translateRange(address, 4u, nios2::AccessType::Read);
    CHECK(!result.valid);
    CHECK(result.cause == nios2::ExceptionCause::CrossPageViolation);
}

void testExceptionLatchAndPartitionChecks() {
    nios2::TlbIsolationEngine engine(config(8u, 2u));
    CHECK(!engine.translate(0x40000u).valid);
    CHECK(engine.exceptionPending());
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::TlbMiss);

    CHECK(engine.probe(0x40000u).valid == false);
    CHECK(engine.exceptionState().occurrences == 1u);

    CHECK(engine.map(0u, readable(0x80000u, 0x800u, 0u)));
    engine.setSupervisor(false);
    engine.clearException();
    nios2::Translation result = engine.translate(0x80000000u);
    CHECK(!result.valid);
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::SupervisorOnlyDataAddress);
    CHECK(engine.exceptionState().nios_cause == 11);
    CHECK(engine.exceptionState().bad_address);

    engine.clearException();
    result = engine.translate(0x80000000u, nios2::AccessType::Execute);
    CHECK(!result.valid);
    CHECK(engine.exceptionCause() ==
          nios2::ExceptionCause::SupervisorOnlyInstructionAddress);
    CHECK(engine.exceptionState().nios_cause == 9);
}

void testSnapshotRestoreAndConfigurationValidation() {
    nios2::Config invalid = config(8u, 3u);
    nios2::TlbIsolationEngine engine(invalid);
    CHECK(!engine.configured());
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::ConfigurationError);
    const nios2::Snapshot invalid_snapshot = engine.snapshot();

    nios2::TlbIsolationEngine valid(config(8u, 2u));
    CHECK(valid.map(0u, readable(0x90u, 0x900u, 0u)));
    const nios2::Snapshot snapshot = valid.snapshot();

    CHECK(valid.map(1u, readable(0xA0u, 0xA00u, 0u)));
    CHECK(valid.configure(config(4u, 2u)));
    CHECK(valid.restore(snapshot));

    nios2::TlbEntry entry;
    CHECK(valid.findEntry(0u, 0x90u, entry));
    CHECK(entry.pfn == 0x900u);
    nios2::TlbEntry absent;
    CHECK(!valid.findEntry(1u, 0xA0u, absent));
    CHECK(valid.restore(invalid_snapshot));
    CHECK(!valid.configured());
}

void testPidWidthAndRangeFailures() {
    nios2::TlbIsolationEngine engine(config(8u, 2u));
    CHECK(engine.setPid(0x7Fu));
    CHECK(!engine.setPid(0x100u));
    CHECK(engine.pid() == 0x7Fu);
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::InvalidControlState);

    engine.clearException();
    CHECK(!engine.writeTlbMisc((1u << 18) | (0x100u << 4)));
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::InvalidControlState);
    CHECK(engine.pid() == 0x7Fu);

    engine.clearException();
    CHECK(engine.mapPage(0u, 0x55u, 0x555u, 0x7Fu, false, true, false, false, true));
    nios2::Translation result = engine.translate(0x55000u);
    CHECK(result.valid);
    CHECK(result.pfn == 0x555u);

    engine.clearException();
    CHECK(!engine.mapPage(1u, 0x56u, 0x556u, 0x100u));
    CHECK(engine.exceptionCause() == nios2::ExceptionCause::InvalidControlState);
}

}

int main() {
    testRegisterEncoding();
    testPidIsolationAndGlobalPages();
    testPermissionArbitration();
    testUnprivilegedControlWritesAreAtomic();
    testCrossWayAliasKeepsState();
    testControlRegisterTlbWriteAndRead();
    testCrossPagePermissionAbortsAccess();
    testExceptionLatchAndPartitionChecks();
    testSnapshotRestoreAndConfigurationValidation();
    testPidWidthAndRangeFailures();

    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("all TLB isolation checks passed\n");
    return 0;
}
