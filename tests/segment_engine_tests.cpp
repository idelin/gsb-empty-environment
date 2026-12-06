#include "segbase/segment_engine.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

namespace {

int failures = 0;

void fail(const char* expression, int line, const std::string& detail) {
    std::cerr << "FAIL line " << line << ": " << expression;
    if (!detail.empty()) {
        std::cerr << " (" << detail << ")";
    }
    std::cerr << '\n';
    ++failures;
}

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        fail(expression, line, {});
    }
}

void checkFault(unisys2200::Status status, unisys2200::FaultCode expected,
                const char* expression, int line) {
    if (status.code != expected) {
        fail(expression, line,
             "got " + std::string(unisys2200::faultName(status.code)) +
                 ", expected " +
                 std::string(unisys2200::faultName(expected)));
    }
}

void checkFault(const unisys2200::AccessResult& result,
                unisys2200::FaultCode expected, const char* expression,
                int line) {
    checkFault(result.status, expected, expression, line);
}

void checkFault(const unisys2200::TransferResult& result,
                unisys2200::FaultCode expected, const char* expression,
                int line) {
    checkFault(result.status, expected, expression, line);
}

#define CHECK(expression) check((expression), #expression, __LINE__)
#define CHECK_FAULT(expression, expected)                                      \
    checkFault((expression), (expected), #expression, __LINE__)

using unisys2200::AccessKey;
using unisys2200::AccessLock;
using unisys2200::AccessType;
using unisys2200::Address;
using unisys2200::BaseRegisterState;
using unisys2200::DescriptorRef;
using unisys2200::FaultCode;
using unisys2200::GateBank;
using unisys2200::GateEntry;
using unisys2200::LibraryDescriptor;
using unisys2200::Permissions;
using unisys2200::SegmentIsolationEngine;

LibraryDescriptor dataDescriptor(AccessLock lock, Permissions gap,
                                 Permissions sap, Address base = 0x10000,
                                 Address lower = 0x1000,
                                 Address upper = 0x1fff,
                                 std::uint8_t shift = 0) {
    LibraryDescriptor descriptor;
    descriptor.accessLock = lock;
    descriptor.gap = gap;
    descriptor.sap = sap;
    descriptor.base = base;
    descriptor.bounds = {lower, upper, shift};
    return descriptor;
}

void testGapAndSapSelection() {
    SegmentIsolationEngine engine(AccessKey{1, 1});

    auto exact = dataDescriptor(AccessLock{1, 1}, Permissions::readWrite(),
                                Permissions::readOnly());
    auto lower = dataDescriptor(AccessLock{2, 1}, Permissions::readOnly(),
                                Permissions::none());
    auto otherDomain =
        dataDescriptor(AccessLock{1, 2}, Permissions::readOnly(),
                       Permissions::none());
    auto higher = dataDescriptor(AccessLock{0, 1}, Permissions::readOnly(),
                                 Permissions::readOnly());

    CHECK(engine.installDescriptor(0, 1, exact).ok());
    CHECK(engine.installDescriptor(0, 2, lower).ok());
    CHECK(engine.installDescriptor(0, 3, otherDomain).ok());
    CHECK(engine.installDescriptor(0, 4, higher).ok());

    CHECK(engine.activateBaseRegister(1, 0, 1).ok());
    const auto exactRead = engine.read(1, 0x1000, 1);
    CHECK(exactRead.status.ok());
    CHECK(exactRead.physicalAddress == 0x11000);

    // The key matches the lock, so SAP is decisive even though GAP would
    // permit a write.
    CHECK_FAULT(engine.write(1, 0x1000, 1), FaultCode::NoPermission);

    CHECK(engine.activateBaseRegister(2, 0, 2).ok());
    CHECK(engine.read(2, 0x1000, 1).status.ok());
    CHECK_FAULT(engine.write(2, 0x1000, 1), FaultCode::NoPermission);

    CHECK_FAULT(engine.activateBaseRegister(3, 0, 3),
                FaultCode::CrossDomainRequiresGate);
    CHECK_FAULT(engine.activateBaseRegister(4, 0, 4),
                FaultCode::UnauthorizedBaseSwitch);
    CHECK(!engine.baseRegister(3).active);
    CHECK(!engine.baseRegister(4).active);

    CHECK_FAULT(engine.setAccessKey(AccessKey{0, 1}),
                FaultCode::PrivilegeEscalation);
    CHECK_FAULT(engine.setAccessKey(AccessKey{2, 2}),
                FaultCode::CrossDomainRequiresGate);
    CHECK(engine.setAccessKey(AccessKey{2, 1}).ok());
    CHECK(engine.accessKey() == (AccessKey{2, 1}));
}

void testBoundsAndGranularity() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto descriptor = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                                     Permissions::all(), 0x20000, 0x1000,
                                     0x2000, 4);
    CHECK(engine.installDescriptor(1, 1, descriptor).ok());
    CHECK(engine.activateBaseRegister(1, 1, 1).ok());

    CHECK(engine.read(1, 0x1000, 1).status.ok());
    CHECK(engine.read(1, 0x2000, 1).status.ok());
    CHECK_FAULT(engine.read(1, 0x1001, 1), FaultCode::GranularityViolation);
    CHECK_FAULT(engine.read(1, 0x2001, 1), FaultCode::BoundsViolation);
    CHECK_FAULT(engine.read(1, 0x1ff0, 0x20), FaultCode::BoundsViolation);
    CHECK_FAULT(engine.read(1, 0x1000, 0), FaultCode::InvalidSize);

    auto misaligned = descriptor;
    misaligned.bounds.lower = 0x1001;
    CHECK_FAULT(engine.installDescriptor(1, 2, misaligned),
                FaultCode::InvalidGranularity);
    CHECK(engine.descriptor({1, 2}) == nullptr);

    auto top = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                              Permissions::all(),
                              std::numeric_limits<Address>::max() - 0x1000,
                              0, 0x2000, 0);
    CHECK(engine.installDescriptor(1, 3, top).ok());
    CHECK(engine.activateBaseRegister(2, 1, 3).ok());
    CHECK_FAULT(engine.read(2, 0x2000, 1), FaultCode::AddressOverflow);
}

void testInstructionBaseRules() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto code = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                               Permissions::all(), 0x30000, 0, 0xfff, 0);
    auto data = dataDescriptor(AccessLock{2, 1}, Permissions::all(),
                               Permissions::readOnly(), 0x40000, 0, 0xfff,
                               0);
    CHECK(engine.installDescriptor(2, 1, code).ok());
    CHECK(engine.installDescriptor(2, 2, data).ok());
    CHECK(engine.activateBaseRegister(0, 2, 1).ok());

    CHECK(engine.fetch(0x100).status.ok());
    CHECK(engine.fetch(0x100).physicalAddress == 0x30100);
    CHECK_FAULT(engine.read(0, 0x100, 1),
                FaultCode::InstructionBaseDataAccess);
    CHECK_FAULT(engine.write(0, 0x100, 1),
                FaultCode::InstructionBaseDataAccess);

    CHECK(engine.activateBaseRegister(1, 2, 1).ok());
    CHECK_FAULT(engine.translate(AccessType::Execute, 1, 0x100, 1),
                FaultCode::FetchRequiresB0);

    const BaseRegisterState oldB0 = engine.baseRegister(0);
    CHECK_FAULT(engine.activateBaseRegister(0, 2, 2), FaultCode::NoPermission);
    CHECK(engine.baseRegister(0) == oldB0);
}

void testDirectTransfersAndReturn() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto caller = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                                 Permissions::all(), 0x10000, 0, 0xfff, 0);
    auto callee = dataDescriptor(AccessLock{3, 1},
                                 Permissions::executeOnly(),
                                 Permissions::none(), 0x20000, 0, 0xfff, 0);
    auto higher = dataDescriptor(AccessLock{1, 1},
                                 Permissions::executeOnly(),
                                 Permissions::none(), 0x30000, 0, 0xfff, 0);
    auto otherDomain = dataDescriptor(AccessLock{3, 2},
                                      Permissions::executeOnly(),
                                      Permissions::none(), 0x40000, 0,
                                      0xfff, 0);

    CHECK(engine.installDescriptor(0, 1, caller).ok());
    CHECK(engine.installDescriptor(1, 1, callee).ok());
    CHECK(engine.installDescriptor(1, 2, higher).ok());
    CHECK(engine.installDescriptor(1, 3, otherDomain).ok());
    CHECK(engine.activateBaseRegister(0, 0, 1).ok());

    const auto callResult = engine.call(DescriptorRef{1, 1}, 0x100, 0x200);
    CHECK(callResult.status.ok());
    CHECK(callResult.nextOffset == 0x100);
    CHECK(callResult.accessKey == (AccessKey{2, 1}));
    CHECK(callResult.rcsToken != 0);
    CHECK(engine.rcsDepth() == 1);
    CHECK(engine.baseRegister(0).descriptor == (DescriptorRef{1, 1}));

    const auto returned = engine.returnFromRcs(callResult.rcsToken);
    CHECK(returned.status.ok());
    CHECK(returned.nextOffset == 0x200);
    CHECK(returned.accessKey == (AccessKey{2, 1}));
    CHECK(engine.rcsDepth() == 0);
    CHECK(engine.baseRegister(0).descriptor == (DescriptorRef{0, 1}));
    CHECK_FAULT(engine.returnFromRcs(callResult.rcsToken),
                FaultCode::RcsEmpty);

    const BaseRegisterState b0 = engine.baseRegister(0);
    CHECK_FAULT(engine.goTo(DescriptorRef{1, 2}, 0x100),
                FaultCode::PrivilegeEscalation);
    CHECK_FAULT(engine.goTo(DescriptorRef{1, 3}, 0x100),
                FaultCode::CrossDomainRequiresGate);
    CHECK(engine.baseRegister(0) == b0);
    CHECK(engine.rcsDepth() == 0);

    CHECK_FAULT(engine.call(DescriptorRef{1, 1}, 0x100, 0x1200),
                FaultCode::InvalidReturnAddress);
    CHECK(engine.baseRegister(0) == b0);
    CHECK(engine.rcsDepth() == 0);
}

LibraryDescriptor makeGateBank(AccessLock lock, Address gateSize,
                               std::vector<GateEntry> entries,
                               Permissions gap = Permissions::executeOnly(),
                               Permissions sap = Permissions::none(),
                               Address base = 0x20000, Address lower = 0,
                               Address upper = 0xfff,
                               std::uint8_t shift = 0) {
    LibraryDescriptor descriptor;
    descriptor.accessLock = lock;
    descriptor.gap = gap;
    descriptor.sap = sap;
    descriptor.base = base;
    descriptor.bounds = {lower, upper, shift};
    descriptor.gateBank = GateBank{gateSize, std::move(entries)};
    return descriptor;
}

void testGateCallAndKeyReplacement() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto caller = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                                 Permissions::all(), 0x10000, 0, 0xfff, 0);
    auto target = dataDescriptor(AccessLock{0, 2}, Permissions::none(),
                                 Permissions::executeOnly(), 0x30000, 0,
                                 0xfff, 0);
    CHECK(engine.installDescriptor(0, 1, caller).ok());
    CHECK(engine.installDescriptor(2, 1, target).ok());
    CHECK(engine.activateBaseRegister(0, 0, 1).ok());

    GateEntry gate;
    gate.offset = 0x20;
    gate.target = DescriptorRef{2, 1};
    gate.targetOffset = 0x100;
    gate.replacementKey = AccessKey{0, 2};
    auto gateBank = makeGateBank(AccessLock{3, 1}, 16, {gate});
    CHECK(engine.installDescriptor(1, 1, gateBank).ok());

    const auto call = engine.call(DescriptorRef{1, 1}, 0x20, 0x200);
    CHECK(call.status.ok());
    CHECK(call.nextOffset == 0x100);
    CHECK(call.accessKey == (AccessKey{0, 2}));
    CHECK(call.rcsToken != 0);
    CHECK(engine.rcsDepth() == 1);
    CHECK(engine.baseRegister(0).descriptor == (DescriptorRef{2, 1}));
    CHECK(engine.fetch(0x100).status.ok());

    const BaseRegisterState forgedState = engine.baseRegister(0);
    CHECK_FAULT(engine.returnFromRcs(call.rcsToken + 1),
                FaultCode::ForgedReturnFrame);
    CHECK(engine.rcsDepth() == 1);
    CHECK(engine.baseRegister(0) == forgedState);

    const auto returned = engine.returnFromRcs(call.rcsToken);
    CHECK(returned.status.ok());
    CHECK(returned.nextOffset == 0x200);
    CHECK(returned.accessKey == (AccessKey{2, 1}));
    CHECK(engine.rcsDepth() == 0);
    CHECK(engine.baseRegister(0).descriptor == (DescriptorRef{0, 1}));

    GateEntry misaligned = gate;
    misaligned.offset = 0x21;
    auto badBank = makeGateBank(AccessLock{3, 1}, 16, {misaligned});
    CHECK_FAULT(engine.installDescriptor(1, 2, badBank),
                FaultCode::InvalidGateBank);
    CHECK(engine.descriptor({1, 2}) == nullptr);

    GateEntry wrongKey = gate;
    wrongKey.replacementKey = AccessKey{1, 2};
    auto wrongKeyBank = makeGateBank(AccessLock{3, 1}, 16, {wrongKey});
    CHECK(engine.installDescriptor(1, 3, wrongKeyBank).ok());

    GateEntry badTarget = gate;
    badTarget.targetOffset = 0x1200;
    auto badTargetBank = makeGateBank(AccessLock{3, 1}, 16, {badTarget});
    CHECK(engine.installDescriptor(1, 4, badTargetBank).ok());

    const auto before = engine.baseRegisters();
    CHECK_FAULT(engine.call(DescriptorRef{1, 1}, 0x21, 0x200),
                FaultCode::InvalidGateOffset);
    CHECK_FAULT(engine.call(DescriptorRef{1, 3}, 0x20, 0x200),
                FaultCode::InvalidReplacementKey);
    CHECK_FAULT(engine.call(DescriptorRef{1, 4}, 0x20, 0x200),
                FaultCode::BoundsViolation);
    CHECK(engine.baseRegisters() == before);
    CHECK(engine.rcsDepth() == 0);

    auto gateAtUpper = makeGateBank(AccessLock{3, 1}, 16,
                                    {GateEntry{0xff0,
                                               DescriptorRef{2, 1}, 0x100,
                                               AccessKey{0, 2}}});
    CHECK(engine.installDescriptor(1, 5, gateAtUpper).ok());
    CHECK_FAULT(engine.call(DescriptorRef{1, 5}, 0x1000, 0x200),
                FaultCode::BoundsViolation);
}

void testRcsStateTampering() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto caller = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                                 Permissions::all(), 0x10000, 0, 0xfff, 0);
    auto target = dataDescriptor(AccessLock{0, 2}, Permissions::none(),
                                 Permissions::executeOnly(), 0x30000, 0,
                                 0xfff, 0);
    auto alternate = dataDescriptor(AccessLock{0, 2}, Permissions::none(),
                                    Permissions::executeOnly(), 0x40000, 0,
                                    0xfff, 0);
    CHECK(engine.installDescriptor(0, 1, caller).ok());
    CHECK(engine.installDescriptor(2, 1, target).ok());
    CHECK(engine.installDescriptor(2, 2, alternate).ok());
    CHECK(engine.activateBaseRegister(0, 0, 1).ok());

    GateEntry gate;
    gate.offset = 0x20;
    gate.target = DescriptorRef{2, 1};
    gate.targetOffset = 0x100;
    gate.replacementKey = AccessKey{0, 2};
    auto gateBank = makeGateBank(AccessLock{3, 1}, 16, {gate});
    CHECK(engine.installDescriptor(1, 1, gateBank).ok());

    const auto call = engine.call(DescriptorRef{1, 1}, 0x20, 0x200);
    CHECK(call.status.ok());
    CHECK(engine.activateBaseRegister(0, 2, 2).ok());

    const auto tamperedBases = engine.baseRegisters();
    CHECK_FAULT(engine.returnFromRcs(call.rcsToken),
                FaultCode::ForgedReturnFrame);
    CHECK(engine.rcsDepth() == 1);
    CHECK(engine.baseRegisters() == tamperedBases);
}

void testGateGotoDoesNotPushRcs() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto target = dataDescriptor(AccessLock{0, 2}, Permissions::none(),
                                 Permissions::executeOnly(), 0x30000, 0,
                                 0xfff, 0);
    CHECK(engine.installDescriptor(2, 1, target).ok());

    GateEntry gate;
    gate.offset = 0x20;
    gate.target = DescriptorRef{2, 1};
    gate.targetOffset = 0x100;
    gate.replacementKey = AccessKey{0, 2};
    auto gateBank = makeGateBank(AccessLock{3, 1}, 16, {gate});
    CHECK(engine.installDescriptor(1, 1, gateBank).ok());

    const auto jump = engine.goTo(DescriptorRef{1, 1}, 0x20);
    CHECK(jump.status.ok());
    CHECK(jump.rcsToken == 0);
    CHECK(jump.accessKey == (AccessKey{0, 2}));
    CHECK(jump.nextOffset == 0x100);
    CHECK(engine.rcsDepth() == 0);
    CHECK(engine.baseRegister(0).descriptor == (DescriptorRef{2, 1}));
}

void testRemovalAndGateBankDataRejection() {
    SegmentIsolationEngine engine(AccessKey{2, 1});
    auto data = dataDescriptor(AccessLock{2, 1}, Permissions::none(),
                               Permissions::all(), 0x10000, 0, 0xfff, 0);
    CHECK(engine.installDescriptor(0, 1, data).ok());
    CHECK(engine.activateBaseRegister(1, 0, 1).ok());
    CHECK_FAULT(engine.removeDescriptor({0, 1}), FaultCode::DescriptorInUse);
    CHECK(engine.descriptor({0, 1}) != nullptr);

    GateEntry gate;
    gate.offset = 0x20;
    gate.target = DescriptorRef{0, 1};
    gate.targetOffset = 0x100;
    gate.replacementKey = AccessKey{2, 1};
    auto gateBank = makeGateBank(AccessLock{2, 1}, 16, {gate},
                                 Permissions::none(), Permissions::all());
    CHECK(engine.installDescriptor(1, 1, gateBank).ok());
    CHECK_FAULT(engine.activateBaseRegister(2, 1, 1),
                FaultCode::GateBankDataAccess);
    CHECK_FAULT(engine.fetch(0x100), FaultCode::RegisterNotActive);
}

} // namespace

int main() {
    testGapAndSapSelection();
    testBoundsAndGranularity();
    testInstructionBaseRules();
    testDirectTransfersAndReturn();
    testGateCallAndKeyReplacement();
    testRcsStateTampering();
    testGateGotoDoesNotPushRcs();
    testRemovalAndGateBankDataRejection();

    if (failures == 0) {
        std::cout << "all segment engine tests passed\n";
        return 0;
    }
    std::cerr << failures << " test(s) failed\n";
    return 1;
}
