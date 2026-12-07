#include "x86seg/x86seg.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace x86seg;

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::printf("FAIL line %d: %s\n", line, expression);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void checkFault(Fault actual, Fault expected, const char* expression,
                int line) {
    if (actual != expected) {
        std::printf("FAIL line %d: %s returned %.*s, expected %.*s\n", line,
                    expression, static_cast<int>(faultName(actual).size()),
                    faultName(actual).data(),
                    static_cast<int>(faultName(expected).size()),
                    faultName(expected).data());
        ++g_failures;
    }
}

#define CHECK_FAULT(actual, expected) \
    checkFault((actual), (expected), #actual, __LINE__)

std::uint64_t makeSegment(std::uint64_t base, std::uint32_t raw_limit,
                          std::uint8_t type, std::uint8_t dpl,
                          bool present = true, bool granularity = false,
                          bool db = false, bool long_mode = false,
                          bool system = true) {
    raw_limit &= 0xFFFFFu;
    return (raw_limit & 0xFFFFu) |
           ((base & 0xFFFFu) << 16u) |
           (((base >> 16u) & 0xFFu) << 32u) |
           (static_cast<std::uint64_t>(type & 0xFu) << 40u) |
           (static_cast<std::uint64_t>(system ? 1u : 0u) << 44u) |
           (static_cast<std::uint64_t>(dpl & 3u) << 45u) |
           (static_cast<std::uint64_t>(present ? 1u : 0u) << 47u) |
           (static_cast<std::uint64_t>((raw_limit >> 16u) & 0xFu) << 48u) |
           (static_cast<std::uint64_t>(long_mode ? 1u : 0u) << 53u) |
           (static_cast<std::uint64_t>(db ? 1u : 0u) << 54u) |
           (static_cast<std::uint64_t>(granularity ? 1u : 0u) << 55u) |
           (((base >> 24u) & 0xFFu) << 56u);
}

std::uint64_t makeCallGate(std::uint16_t target, std::uint32_t offset,
                           std::uint8_t dpl, std::uint8_t parameters = 0,
                           bool present = true, std::uint8_t type = 0xCu) {
    return ((offset & 0xFFFFu) |
            (static_cast<std::uint64_t>(target) << 16u) |
            (static_cast<std::uint64_t>(parameters & 0x1Fu) << 32u) |
            (static_cast<std::uint64_t>(type & 0xFu) << 40u) |
            (static_cast<std::uint64_t>(dpl & 3u) << 45u) |
            (static_cast<std::uint64_t>(present ? 1u : 0u) << 47u) |
            (static_cast<std::uint64_t>((offset >> 16u) & 0xFFFFu)
             << 48u));
}

std::uint64_t makeInterruptGate(std::uint16_t target, std::uint32_t offset,
                                std::uint8_t dpl,
                                std::uint8_t type = 0xEu,
                                bool present = true, std::uint8_t ist = 0) {
    return makeCallGate(target, offset, dpl, ist, present, type);
}

std::vector<std::uint8_t> toBytes(const std::vector<std::uint64_t>& entries) {
    std::vector<std::uint8_t> bytes(entries.size() * 8u, 0);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (unsigned j = 0; j < 8; ++j) {
            bytes[i * 8u + j] =
                static_cast<std::uint8_t>((entries[i] >> (j * 8u)) & 0xFFu);
        }
    }
    return bytes;
}

void put16(std::vector<std::uint8_t>& bytes, std::size_t offset,
           std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

void put32(std::vector<std::uint8_t>& bytes, std::size_t offset,
           std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        bytes[offset + i] =
            static_cast<std::uint8_t>((value >> (i * 8u)) & 0xFFu);
    }
}

template <typename Buffer>
void put64(Buffer& bytes, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        bytes[offset + i] =
            static_cast<std::uint8_t>((value >> (i * 8u)) & 0xFFu);
    }
}

Tss makeTss32(std::uint16_t ss0, std::uint32_t esp0,
              std::uint32_t limit = 0x67u) {
    Tss tss;
    tss.bytes.assign(static_cast<std::size_t>(limit) + 1u, 0);
    tss.limit = limit;
    tss.format = TssFormat::Bits32;
    if (tss.bytes.size() >= 0x10u) {
        put32(tss.bytes, 0x04u, esp0);
        put16(tss.bytes, 0x08u, ss0);
    }
    return tss;
}

void setIoBit(Tss& tss, std::uint16_t base, std::uint16_t port,
              bool deny = true) {
    const std::size_t offset = base + (port >> 3u);
    const std::uint8_t mask =
        static_cast<std::uint8_t>(1u << (port & 7u));
    if (deny) {
        tss.bytes[offset] |= mask;
    } else {
        tss.bytes[offset] &= static_cast<std::uint8_t>(~mask);
    }
}

constexpr std::uint16_t sel(std::uint16_t index, bool ldt,
                            std::uint8_t rpl) {
    return static_cast<std::uint16_t>(((index & 0x1FFFu) << 3u) |
                                      (ldt ? 4u : 0u) | (rpl & 3u));
}

struct Fixture {
    SegmentEngine engine;
    MachineState user;
    MachineState kernel;

    Fixture() : engine(CpuMode::Protected32) {
        std::vector<std::uint64_t> gdt(16, 0);
        gdt[1] = makeSegment(0, 0xFFFFFu, 0xAu, 0, true, false, true);
        gdt[2] = makeSegment(0, 0xFFFFFu, 0x2u, 0, true, false, true);
        gdt[3] = makeSegment(0, 0xFFFFFu, 0xAu, 3, true, false, true);
        gdt[4] = makeSegment(0, 0xFFFFFu, 0x2u, 3, true, false, true);
        gdt[5] = makeSegment(0, 0xFFFFFu, 0xEu, 0, true, false, true);
        gdt[6] = makeSegment(0, 0x100u, 0x6u, 3, true, false, true);
        gdt[7] = makeSegment(0, 0x67u, 0x9u, 0, true, false, false, false,
                             false);
        gdt[8] = makeSegment(0, 0xFFFFFu, 0x0u, 3, true, false, true);
        gdt[10] = makeCallGate(sel(1, false, 0), 0x100u, 3, 0, true, 0xCu);
        gdt[11] = makeCallGate(sel(3, false, 0), 0x100u, 0, 0, true, 0xCu);
        gdt[12] = makeCallGate(sel(5, false, 0), 0x100u, 3, 0, true, 0xCu);
        gdt[13] = makeCallGate(sel(1, false, 0), 0x100u, 0, 0, true, 0xCu);
        engine.setGdt(DescriptorTable::fromBytes(toBytes(gdt)));
        engine.setTss(makeTss32(sel(2, false, 0), 0x1000u));
        engine.setTaskRegister(sel(7, false, 0));

        user.cpl = 3;
        user.ss = sel(4, false, 3);
        user.esp = 0x1000u;
        kernel.cpl = 0;
        kernel.ss = sel(2, false, 0);
        kernel.esp = 0x1000u;
    }
};

void testSelectorAndDescriptorDecoding() {
    Selector selector(static_cast<std::uint16_t>((0x1ABCu << 3u) | 0x7u));
    CHECK(selector.index() == 0x1ABCu);
    CHECK(selector.tableIndicator());
    CHECK(selector.isLdt());
    CHECK(selector.rpl() == 3u);
    CHECK(!selector.isNull());

    const Selector null_selector(0);
    CHECK(null_selector.isNull());

    const std::uint64_t raw = makeSegment(0x12345678u, 0xABCDEu, 0xBu, 2u,
                                          true, true, true, false);
    std::uint8_t raw_bytes[8] = {};
    put64(raw_bytes, 0, raw);
    const Descriptor descriptor =
        decodeDescriptor(raw_bytes, 8, CpuMode::Protected32);
    CHECK(descriptor.raw_size == 8u);
    CHECK(descriptor.base == 0x12345678ULL);
    CHECK(descriptor.raw_limit == 0xABCDEu);
    CHECK(descriptor.limit == 0xABCDEFFFu);
    CHECK(descriptor.type == 0xBu);
    CHECK(descriptor.dpl == 2u);
    CHECK(descriptor.system);
    CHECK(descriptor.present);
    CHECK(descriptor.granularity);
    CHECK(descriptor.db);
    CHECK(!descriptor.long_mode);
    CHECK(descriptor.isCode());
    CHECK(!descriptor.isConformingCode());
    CHECK(descriptor.isReadableCode());
    CHECK(descriptor.kind() == DescriptorKind::Code);

    const std::uint64_t gate_low =
        makeCallGate(sel(3, false, 3), 0x12345678u, 3u, 5u, true, 0xCu);
    const std::uint64_t gate_high = 0x9ABCDEF0u;
    std::uint8_t gate_bytes[16] = {};
    put64(gate_bytes, 0, gate_low);
    put64(gate_bytes, 8, gate_high);
    const Descriptor gate =
        decodeDescriptor(gate_bytes, 16, CpuMode::Long64);
    CHECK(gate.isCallGate());
    CHECK(gate.gate_selector == sel(3, false, 3));
    CHECK(gate.gate_offset == 0x9ABCDEF012345678ULL);
    CHECK(gate.parameter_count == 5u);
    CHECK(gate.dpl == 3u);
    CHECK(gate.present);
}

void testSixteenByteSystemDescriptor() {
    std::uint8_t raw[16] = {};
    const std::uint64_t low =
        makeSegment(0x89ABCDEFu, 0x67u, 0x9u, 0u, true, false, false,
                    false, false);
    const std::uint64_t high = 0x12345678u;
    for (unsigned i = 0; i < 8; ++i) {
        raw[i] = static_cast<std::uint8_t>((low >> (i * 8u)) & 0xFFu);
        raw[8u + i] = static_cast<std::uint8_t>((high >> (i * 8u)) & 0xFFu);
    }
    const Descriptor descriptor =
        decodeDescriptor(raw, 16, CpuMode::Long64);
    CHECK(descriptor.raw_size == 16u);
    CHECK(descriptor.base == 0x1234567889ABCDEFULL);
    CHECK(descriptor.isTss());
    CHECK(!descriptor.system);
    CHECK(descriptor.present);
}

void testDescriptorTableLimitsAndNullSelectors() {
    Fixture fixture;
    const DescriptorResult null_result =
        fixture.engine.fetchGdt(Selector(0));
    CHECK_FAULT(null_result.fault, Fault::NullSelector);

    const DescriptorResult out_of_table =
        fixture.engine.fetchGdt(Selector(sel(20, false, 0)));
    CHECK_FAULT(out_of_table.fault, Fault::TableLimitExceeded);

    const SegmentLoad ds_null =
        fixture.engine.loadDataSegment(fixture.user, Selector(0));
    CHECK(ds_null.ok);
    CHECK(ds_null.null_selector);

    const SegmentLoad ss_null =
        fixture.engine.loadStackSegment(fixture.user, Selector(0));
    CHECK_FAULT(ss_null.fault, Fault::NullSelector);

    const SegmentLoad cs_null =
        fixture.engine.loadCodeSegment(fixture.user, Selector(0));
    CHECK_FAULT(cs_null.fault, Fault::NullSelector);
}

void testLdtSelectorAndLongModeLimit() {
    Fixture fixture;
    std::vector<std::uint64_t> ldt(8, 0);
    ldt[1] = makeSegment(0, 0xFFFFFu, 0x2u, 3, true, false, true);
    fixture.engine.setLdt(DescriptorTable::fromBytes(toBytes(ldt)));

    const SegmentLoad ldt_data = fixture.engine.loadDataSegment(
        fixture.user, Selector(sel(1, true, 3)));
    CHECK(ldt_data.ok);
    CHECK(ldt_data.descriptor.isData());

    const SegmentLoad gdt_lookalike =
        fixture.engine.loadDataSegment(fixture.user, Selector(sel(1, false, 3)));
    CHECK_FAULT(gdt_lookalike.fault, Fault::NotDataSegment);

    std::vector<std::uint8_t> gdt64(4u * 8u, 0);
    put64(gdt64, 8,
          makeSegment(0, 0u, 0xAu, 0, true, false, false, true));
    SegmentEngine engine64(CpuMode::Long64);
    engine64.setGdt(DescriptorTable::fromBytes(gdt64));
    const Descriptor code64 = engine64.decode(gdt64.data() + 8, 8);
    CHECK(engine64.offsetInSegment(code64, 0xFFFFFFFFFFFFFFFFULL, 1u));
    CHECK(SegmentEngine::isCanonical(0xFFFF800000000000ULL));
    CHECK(!SegmentEngine::isCanonical(0x0000800000000000ULL));
}

void testDataAndStackLoads() {
    Fixture fixture;
    const SegmentLoad user_data = fixture.engine.loadDataSegment(
        fixture.user, Selector(sel(4, false, 3)));
    CHECK(user_data.ok);
    CHECK(user_data.descriptor.isData());

    const SegmentLoad forged_rpl = fixture.engine.loadDataSegment(
        fixture.user, Selector(sel(2, false, 0)));
    CHECK_FAULT(forged_rpl.fault, Fault::PrivilegeViolation);

    const SegmentLoad user_data_rpl0 = fixture.engine.loadDataSegment(
        fixture.user, Selector(sel(4, false, 0)));
    CHECK(user_data_rpl0.ok);

    const SegmentLoad wrong_stack_dpl = fixture.engine.loadStackSegment(
        fixture.user, Selector(sel(2, false, 0)));
    CHECK_FAULT(wrong_stack_dpl.fault, Fault::PrivilegeViolation);

    const SegmentLoad read_only_write = fixture.engine.loadDataSegment(
        fixture.user, Selector(sel(8, false, 3)), 0, 1, AccessType::Write);
    CHECK_FAULT(read_only_write.fault, Fault::NotWritableData);
}

void testConformingAndDirectTransfers() {
    Fixture fixture;

    const Transfer conforming =
        fixture.engine.farJump(fixture.user, Selector(sel(5, false, 3)), 0);
    CHECK(conforming.ok);
    CHECK(conforming.new_cpl == 3u);
    CHECK(!conforming.stack_switch);

    const Transfer nonconforming =
        fixture.engine.farJump(fixture.user, Selector(sel(1, false, 0)), 0);
    CHECK_FAULT(nonconforming.fault, Fault::PrivilegeViolation);

    const Transfer nonconforming_rpl0 =
        fixture.engine.farJump(fixture.user, Selector(sel(1, false, 0)), 0);
    CHECK_FAULT(nonconforming_rpl0.fault, Fault::PrivilegeViolation);

    const Transfer kernel_jump =
        fixture.engine.farJump(fixture.kernel, Selector(sel(1, false, 0)), 0);
    CHECK(kernel_jump.ok);
    CHECK(kernel_jump.new_cpl == 0u);

    const Transfer gate_jump =
        fixture.engine.farJump(fixture.user, Selector(sel(10, false, 0)));
    CHECK_FAULT(gate_jump.fault, Fault::GateNotAllowedForJump);
}

void testExpandDownSegmentsAndTruncation() {
    Fixture fixture;
    const Selector expand(sel(6, false, 3));

    const SegmentLoad below_limit = fixture.engine.loadDataSegment(
        fixture.user, expand, 0x100u, 1u);
    CHECK_FAULT(below_limit.fault, Fault::SegmentLimitExceeded);

    const SegmentLoad valid =
        fixture.engine.loadDataSegment(fixture.user, expand, 0x101u, 1u);
    CHECK(valid.ok);

    const SegmentLoad wraps_end = fixture.engine.loadDataSegment(
        fixture.user, expand, 0xFFFFFFFFULL, 2u);
    CHECK_FAULT(wraps_end.fault, Fault::SegmentLimitExceeded);

    const Descriptor descriptor =
        fixture.engine.decode(makeSegment(0xFFFFF000u, 0xFFFFFu, 0x2u, 3u,
                                          true, false, true));
    const std::uint64_t linear =
        fixture.engine.linearize(descriptor, 0x2000u);
    CHECK(linear == 0x00001000u);
}

void testCallGates() {
    Fixture fixture;

    const Transfer successful =
        fixture.engine.callGate(fixture.user, Selector(sel(10, false, 3)));
    CHECK(successful.ok);
    CHECK(successful.via_gate);
    CHECK(successful.stack_switch);
    CHECK(successful.new_cpl == 0u);
    CHECK(successful.new_ss == sel(2, false, 0));
    CHECK(successful.new_sp == 0x1000u);

    const Transfer gate_dpl_failure =
        fixture.engine.callGate(fixture.user, Selector(sel(13, false, 0)));
    CHECK_FAULT(gate_dpl_failure.fault, Fault::GatePrivilegeViolation);

    const Transfer target_lower_privilege =
        fixture.engine.callGate(fixture.kernel, Selector(sel(11, false, 0)));
    CHECK_FAULT(target_lower_privilege.fault,
                 Fault::TargetPrivilegeViolation);

    const Transfer conforming_target =
        fixture.engine.callGate(fixture.user, Selector(sel(12, false, 3)));
    CHECK(conforming_target.ok);
    CHECK(conforming_target.new_cpl == 3u);
    CHECK(!conforming_target.stack_switch);
}

void testCallGateTssAndParameterBounds() {
    Fixture fixture;

    fixture.engine.setTss(makeTss32(0, 0x1000u));
    const Transfer missing_ss =
        fixture.engine.callGate(fixture.user, Selector(sel(10, false, 3)));
    CHECK_FAULT(missing_ss.fault, Fault::TssStackSelectorMissing);

    fixture.engine.setTss(makeTss32(sel(2, false, 0), 0x1000u, 0x07u));
    const Transfer short_tss =
        fixture.engine.callGate(fixture.user, Selector(sel(10, false, 3)));
    CHECK_FAULT(short_tss.fault, Fault::TssTooSmall);

    fixture.engine.setTss(makeTss32(sel(2, false, 0), 0x10u));
    std::vector<std::uint64_t> gdt(16, 0);
    gdt[1] = makeSegment(0, 0xFFFFFu, 0xAu, 0, true, false, true);
    gdt[2] = makeSegment(0, 0xFFFFFu, 0x2u, 0, true, false, true);
    gdt[3] = makeSegment(0, 0xFFFFFu, 0xAu, 3, true, false, true);
    gdt[4] = makeSegment(0, 0xFFFFFu, 0x2u, 3, true, false, true);
    gdt[5] = makeSegment(0, 0xFFFFFu, 0xEu, 0, true, false, true);
    gdt[7] = makeSegment(0, 0x67u, 0x9u, 0, true, false, false, false,
                         false);
    gdt[10] = makeCallGate(sel(1, false, 0), 0x100u, 3, 1, true, 0xCu);
    fixture.engine.setGdt(DescriptorTable::fromBytes(toBytes(gdt)));
    fixture.engine.setTaskRegister(sel(7, false, 0));

    const Transfer too_many_bytes =
        fixture.engine.callGate(fixture.user, Selector(sel(10, false, 3)));
    CHECK_FAULT(too_many_bytes.fault, Fault::ParameterCopyOutOfBounds);

    fixture.engine.setTss(makeTss32(sel(2, false, 0), 0x1000u));
    const Transfer with_parameter =
        fixture.engine.callGate(fixture.user, Selector(sel(10, false, 3)));
    CHECK(with_parameter.ok);
    CHECK(with_parameter.parameter_bytes == 4u);
    CHECK(with_parameter.new_sp == 0x1000u);
}

void testIdtDecoding() {
    std::vector<std::uint64_t> idt(3, 0);
    idt[0] = makeInterruptGate(sel(1, false, 0), 0x1234u, 0, 0xEu, true, 0);
    idt[1] = makeInterruptGate(sel(1, false, 0), 0x5678u, 3, 0xFu, true, 3);
    const auto table = DescriptorTable::fromBytes(toBytes(idt));

    SegmentEngine engine(CpuMode::Protected32);
    engine.setIdt(table);
    const DescriptorResult gate1 = engine.fetchIdt(1);
    CHECK(gate1.ok);
    CHECK(gate1.descriptor.isTrapGate());
    CHECK(gate1.descriptor.gate_offset == 0x5678u);
    CHECK(gate1.descriptor.gate_selector == sel(1, false, 0));
    CHECK(gate1.descriptor.dpl == 3u);
    CHECK(gate1.descriptor.ist == 3u);

    const DescriptorResult out_of_range = engine.fetchIdt(3);
    CHECK_FAULT(out_of_range.fault, Fault::TableLimitExceeded);

    std::vector<std::uint8_t> idt64(2u * 16u, 0);
    const std::uint64_t low = makeInterruptGate(
        sel(1, false, 0), 0x89ABCDEFu, 0, 0xEu, true, 0);
    const std::uint64_t high = 0x12345678u;
    put64(idt64, 0, low);
    put64(idt64, 8, high);
    DescriptorTable table64(idt64, static_cast<std::uint32_t>(idt64.size() - 1u),
                            16u);
    SegmentEngine engine64(CpuMode::Long64);
    engine64.setIdt(table64);
    const DescriptorResult gate64 = engine64.fetchIdt(0);
    CHECK(gate64.ok);
    CHECK(gate64.descriptor.raw_size == 16u);
    CHECK(gate64.descriptor.gate_offset == 0x1234567889ABCDEFULL);
    CHECK(gate64.descriptor.isInterruptGate());
}

void testLongModeCanonicalChecks() {
    std::vector<std::uint8_t> gdt(16u * 8u, 0);
    put64(gdt, 1u * 8u,
          makeSegment(0, 0xFFFFFu, 0xAu, 0, true, false, false, true));
    const std::uint64_t gate_low =
        makeCallGate(sel(1, false, 0), 0x00000000u, 0, 0, true, 0xCu);
    const std::uint64_t gate_high = 0x00008000u;
    put64(gdt, 10u * 8u, gate_low);
    put64(gdt, 11u * 8u, gate_high);

    SegmentEngine engine(CpuMode::Long64);
    engine.setGdt(DescriptorTable::fromBytes(gdt));

    MachineState state;
    state.cpl = 0;

    const Transfer bad_gate =
        engine.callGate(state, Selector(sel(10, false, 0)));
    CHECK_FAULT(bad_gate.fault, Fault::NonCanonicalAddress);

    const Transfer bad_jump = engine.farJump(
        state, Selector(sel(1, false, 0)), 0x0000800000000000ULL);
    CHECK_FAULT(bad_jump.fault, Fault::NonCanonicalAddress);

    const Transfer canonical = engine.farJump(
        state, Selector(sel(1, false, 0)), 0xFFFF800000000000ULL);
    CHECK(canonical.ok);
    CHECK(canonical.target_offset == 0xFFFF800000000000ULL);
    CHECK(SegmentEngine::isCanonical(0x00007FFFFFFFFFFFULL));
    CHECK(SegmentEngine::isCanonical(0xFFFF800000000000ULL));
    CHECK(!SegmentEngine::isCanonical(0x0000800000000000ULL));
}

void testIoPermissionBitmap() {
    constexpr std::uint16_t base = 0x68u;
    Tss tss;
    tss.format = TssFormat::Bits32;
    tss.limit = 0x206Fu;
    tss.bytes.assign(0x2070u, 0);
    put16(tss.bytes, 0x64u, base);

    IoDecision decision = SegmentEngine::checkIoBitmap(tss, 0x10u, 1u);
    CHECK(decision.allowed);
    CHECK(decision.checked_bitmap);
    CHECK(decision.ports_checked == 1u);

    setIoBit(tss, base, 0x10u);
    decision = SegmentEngine::checkIoBitmap(tss, 0x10u, 1u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoPermissionDenied);
    setIoBit(tss, base, 0x10u, false);

    decision = SegmentEngine::checkIoBitmap(tss, 0xFFFFu, 4u);
    CHECK(decision.allowed);
    setIoBit(tss, base, 0x0002u);
    decision = SegmentEngine::checkIoBitmap(tss, 0xFFFFu, 4u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoPermissionDenied);
    setIoBit(tss, base, 0x0002u, false);

    setIoBit(tss, base, 0x0008u);
    decision = SegmentEngine::checkIoBitmap(tss, 0x0007u, 2u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoPermissionDenied);
    setIoBit(tss, base, 0x0008u, false);

    Tss tiny;
    tiny.format = TssFormat::Bits32;
    tiny.limit = 0x65u;
    tiny.bytes.assign(0x66u, 0);
    put16(tiny.bytes, 0x64u, 0x64u);
    decision = SegmentEngine::checkIoBitmap(tiny, 15u, 4u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoBitmapMissing);

    Tss no_map;
    no_map.format = TssFormat::Bits32;
    no_map.limit = 0x63u;
    no_map.bytes.assign(0x70u, 0);
    put16(no_map.bytes, 0x64u, 0x64u);
    decision = SegmentEngine::checkIoBitmap(no_map, 0, 1u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoBitmapMissing);

    decision = SegmentEngine::checkIoBitmap(tss, 0, 3u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::InvalidWidth);

    Tss tss16;
    tss16.format = TssFormat::Bits16;
    tss16.limit = 0xFFu;
    tss16.bytes.assign(0x100u, 0);
    decision = SegmentEngine::checkIoBitmap(tss16, 0, 1u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoBitmapMissing);
}

void testIoPrivilegeBypass() {
    Fixture fixture;
    MachineState state;
    state.cpl = 0;
    state.iopl = 0;

    const IoDecision no_bitmap_needed = fixture.engine.checkIoAccess(
        state, 0xFFFFu, 4u);
    CHECK(no_bitmap_needed.allowed);
    CHECK(!no_bitmap_needed.checked_bitmap);

    state.cpl = 3;
    state.iopl = 3;
    const IoDecision iopl_bypass =
        fixture.engine.checkIoAccess(state, 0xFFFFu, 4u);
    CHECK(iopl_bypass.allowed);
    CHECK(!iopl_bypass.checked_bitmap);

    const IoDecision invalid_width =
        fixture.engine.checkIoAccess(state, 0xFFFFu, 3u);
    CHECK(!invalid_width.allowed);
    CHECK_FAULT(invalid_width.fault, Fault::InvalidWidth);

    state.iopl = 0;
    const IoDecision missing =
        fixture.engine.checkIoAccess(state, 0xFFFFu, 4u);
    CHECK(!missing.allowed);
    CHECK_FAULT(missing.fault, Fault::IoBitmapMissing);
}

void testIoBitmapBaseIsTssLimitBoundary() {
    Tss tss;
    tss.format = TssFormat::Bits32;
    tss.limit = 0x64u;
    tss.bytes.assign(0x66u, 0);
    put16(tss.bytes, 0x64u, 0x64u);
    const IoDecision decision =
        SegmentEngine::checkIoBitmap(tss, 0, 1u);
    CHECK(!decision.allowed);
    CHECK_FAULT(decision.fault, Fault::IoBitmapMissing);
}

}  // namespace

int main() {
    testSelectorAndDescriptorDecoding();
    testSixteenByteSystemDescriptor();
    testDescriptorTableLimitsAndNullSelectors();
    testLdtSelectorAndLongModeLimit();
    testDataAndStackLoads();
    testConformingAndDirectTransfers();
    testExpandDownSegmentsAndTruncation();
    testCallGates();
    testCallGateTssAndParameterBounds();
    testIdtDecoding();
    testLongModeCanonicalChecks();
    testIoPermissionBitmap();
    testIoPrivilegeBypass();
    testIoBitmapBaseIsTssLimitBoundary();

    if (g_failures == 0) {
        std::printf("x86seg tests passed\n");
        return 0;
    }
    std::printf("x86seg tests failed: %d\n", g_failures);
    return 1;
}
