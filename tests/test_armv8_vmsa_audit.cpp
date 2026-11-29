#include "armv8_vmsa_audit.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Memory = std::map<std::uint64_t, std::uint64_t>;

constexpr std::uint64_t bit(unsigned index) {
    return std::uint64_t{1} << index;
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require_issue(const armv8::vmsa::Stage2AuditResult& result,
                   armv8::vmsa::IssueCode code,
                   const std::string& context) {
    require(result.has_issue(code),
            context + ": expected issue " + armv8::vmsa::to_string(code));
}

void require_issue(const armv8::vmsa::JointAuditResult& result,
                   armv8::vmsa::IssueCode code,
                   const std::string& context) {
    require(result.has_issue(code),
            context + ": expected issue " + armv8::vmsa::to_string(code));
}

void require_issue(const armv8::vmsa::IsolationAuditResult& result,
                   armv8::vmsa::IssueCode code,
                   const std::string& context) {
    require(result.has_issue(code),
            context + ": expected issue " + armv8::vmsa::to_string(code));
}

armv8::vmsa::PhysicalRead make_reader(const Memory& memory) {
    return [&memory](std::uint64_t address, void* output, std::size_t size) {
        if (size != sizeof(std::uint64_t)) {
            return false;
        }
        const auto entry = memory.find(address);
        if (entry == memory.end()) {
            return false;
        }
        const std::uint64_t value = entry->second;
        std::memcpy(output, &value, sizeof(value));
        return true;
    };
}

void write_entry(Memory* memory,
                 std::uint64_t table,
                 std::uint64_t index,
                 std::uint64_t descriptor) {
    (*memory)[table + index * sizeof(std::uint64_t)] = descriptor;
}

std::uint64_t table_descriptor(std::uint64_t next_table) {
    return next_table | 0x3U;
}

std::uint64_t stage2_leaf(std::uint64_t pa,
                          std::uint8_t s2ap,
                          std::uint8_t memattr,
                          bool executable_el1,
                          bool executable_el0,
                          std::uint64_t extra_bits = 0) {
    std::uint64_t descriptor =
        pa | 0x1U | (static_cast<std::uint64_t>(s2ap) << 6U) |
        (static_cast<std::uint64_t>(memattr) << 2U) | bit(10) | extra_bits;
    if (!executable_el1) {
        descriptor |= bit(53);
    }
    if (!executable_el0) {
        descriptor |= bit(54);
    }
    return descriptor;
}

std::uint64_t stage1_leaf(std::uint64_t ipa,
                          std::uint8_t ap,
                          bool pxn,
                          bool uxn,
                          std::uint64_t extra_bits = 0) {
    std::uint64_t descriptor =
        ipa | 0x1U | (static_cast<std::uint64_t>(ap) << 6U) | bit(10) | extra_bits;
    if (pxn) {
        descriptor |= bit(53);
    }
    if (uxn) {
        descriptor |= bit(54);
    }
    return descriptor;
}

struct Stage2Fixture4K40 {
    armv8::vmsa::Stage2Control control;
    std::uint64_t leaf_descriptor_address = 0;
};

Stage2Fixture4K40 build_stage2_4k_40(Memory* memory,
                                     std::uint64_t root,
                                     std::uint64_t pa,
                                     std::uint8_t s2ap = 0x3U,
                                     std::uint8_t memattr = 0xFU,
                                     bool executable_el1 = true,
                                     bool executable_el0 = true,
                                     std::uint64_t extra_bits = 0) {
    const std::uint64_t l2_table = root + 0x2000U;
    const std::uint64_t l3_table = root + 0x3000U;
    write_entry(memory, root, 0, table_descriptor(l2_table));
    write_entry(memory, l2_table, 0, table_descriptor(l3_table));
    write_entry(memory, l3_table, 0,
                stage2_leaf(pa, s2ap, memattr, executable_el1, executable_el0,
                            extra_bits));

    Stage2Fixture4K40 fixture;
    fixture.control.vtcr_el2 = 24U | (1U << 6U) | (2U << 16U);
    fixture.control.vttbr_el2 =
        root | (static_cast<std::uint64_t>(0x5AU) << 48U);
    fixture.leaf_descriptor_address = l3_table;
    return fixture;
}

struct Stage1Fixture4K48 {
    armv8::vmsa::Stage1Control control;
    std::uint64_t leaf_descriptor_address = 0;
};

Stage1Fixture4K48 build_stage1_4k_48(Memory* memory,
                                     std::uint64_t root,
                                     std::uint64_t ipa,
                                     std::uint8_t ap,
                                     bool pxn,
                                     bool uxn) {
    const std::uint64_t l1_table = root + 0x1000U;
    const std::uint64_t l2_table = root + 0x2000U;
    const std::uint64_t l3_table = root + 0x3000U;
    write_entry(memory, root, 0, table_descriptor(l1_table));
    write_entry(memory, l1_table, 0, table_descriptor(l2_table));
    write_entry(memory, l2_table, 0, table_descriptor(l3_table));
    write_entry(memory, l3_table, 0, stage1_leaf(ipa, ap, pxn, uxn));

    Stage1Fixture4K48 fixture;
    fixture.control.ttbr1_el1 = root;
    fixture.control.tcr_el1 =
        (2U << 30U) | (16U << 16U) | (std::uint64_t{2} << 32U);
    fixture.control.sctlr_el1 = 0;
    fixture.leaf_descriptor_address = l3_table;
    return fixture;
}

void test_valid_4k_concat_root_and_stage2() {
    constexpr std::uint64_t kRoot = 0x100000U;
    constexpr std::uint64_t kPa = 0x80000000U;

    Memory memory;
    const Stage2Fixture4K40 fixture =
        build_stage2_4k_40(&memory, kRoot, kPa);
    const armv8::vmsa::Stage2AuditResult result =
        armv8::vmsa::audit_stage2(fixture.control, make_reader(memory));

    require(result.layout.valid, "4K/40-bit layout must be valid");
    require(result.layout.concat_tables == 2,
            "4K/L1 at 40-bit IPA must concatenate two roots");
    require(result.layout.root_table_bytes == 0x2000U,
            "4K concat root must be 8 KiB");
    require(result.mappings.size() == 1, "4K Stage-2 must expose one leaf");
    require(result.mappings[0].pa.base == kPa, "unexpected 4K output PA");
    require(result.mappings[0].ipa.base == 0, "unexpected 4K input IPA");
    require(result.mappings[0].ipa.size == 0x1000U, "unexpected 4K leaf size");
}

void test_valid_16k_concat_root_and_stage2() {
    constexpr std::uint64_t kRoot = 0x400000U;
    constexpr std::uint64_t kPa = 0x80000000U;

    Memory memory;
    write_entry(&memory, kRoot, 0,
                stage2_leaf(kPa, 0x3U, 0xFU, false, false));

    armv8::vmsa::Stage2Control control;
    control.vtcr_el2 =
        24U | (1U << 6U) | (2U << 14U) | (2U << 16U) | (1U << 19U);
    control.vttbr_el2 = kRoot | (static_cast<std::uint64_t>(0x1234U) << 48U);

    const armv8::vmsa::Stage2AuditResult result =
        armv8::vmsa::audit_stage2(control, make_reader(memory));

    require(result.layout.valid, "16K/40-bit layout must be valid");
    require(result.layout.granule == armv8::vmsa::Granule::K16,
            "expected 16 KiB granule");
    require(result.layout.start_level == 2,
            "16K SL0=1 must decode to level 2");
    require(result.layout.concat_tables == 16,
            "16K/L2 at 40-bit IPA must concatenate 16 roots");
    require(result.layout.root_table_bytes == 16U * 0x4000U,
            "16K concat root must be 256 KiB");
    require(result.layout.vmid == 0x1234U, "16-bit VMID must be decoded");
    require(result.mappings.size() == 1, "16K Stage-2 must expose one block");
    require(result.mappings[0].pa.size == 0x2000000U,
            "16K L2 block must cover 32 MiB");
}

void test_invalid_control_combinations() {
    {
        const armv8::vmsa::Stage2Layout layout =
            armv8::vmsa::parse_stage2_control(
                16U | (1U << 6U) | (2U << 16U), 0);
        require(!layout.valid, "4K IA48 with L1 start must be rejected");
        require(layout.has_issue(armv8::vmsa::IssueCode::InvalidVtcrCombination),
                "expected invalid VTCR combination");
    }
    {
        const armv8::vmsa::Stage2Layout layout =
            armv8::vmsa::parse_stage2_control(
                24U | (3U << 6U) | (2U << 16U), 0);
        require(!layout.valid, "reserved SL0 must be rejected");
    }
    {
        const armv8::vmsa::Stage2Layout layout =
            armv8::vmsa::parse_stage2_control(
                24U | (1U << 6U) | (3U << 14U) | (2U << 16U), 0);
        require(!layout.valid, "reserved TG0 must be rejected");
    }
    {
        const armv8::vmsa::Stage2Layout layout =
            armv8::vmsa::parse_stage2_control(
                24U | (1U << 6U) | (2U << 16U), std::uint64_t{1} << 56U);
        require(!layout.valid,
                "8-bit VMID encoding with high bits set must be rejected");
        require(layout.has_issue(armv8::vmsa::IssueCode::InvalidVmIdEncoding),
                "expected invalid VMID encoding");
    }
}

void test_vttbr_concat_alignment_violation() {
    constexpr std::uint64_t kRoot = 0x100000U;
    const armv8::vmsa::Stage2Layout layout =
        armv8::vmsa::parse_stage2_control(
            24U | (1U << 6U) | (2U << 16U),
            (kRoot + 0x1000U) | (std::uint64_t{1} << 48U));

    require(!layout.valid,
            "4 KiB-aligned root must fail an 8 KiB concat requirement");
    require(layout.has_issue(armv8::vmsa::IssueCode::VttbrAlignmentViolation),
            "expected VTTBR alignment violation");
}

void test_stage2_2mb_block_overlapping_protected_region() {
    constexpr std::uint64_t kRoot = 0x200000U;
    constexpr std::uint64_t kPa = 0x80000000U;

    Memory memory;
    write_entry(&memory, kRoot, 0,
                stage2_leaf(kPa, 0x3U, 0xFU, false, false));

    armv8::vmsa::Stage2Control control;
    control.vtcr_el2 = 32U | (0U << 6U) | (2U << 16U);
    control.vttbr_el2 = kRoot;

    armv8::vmsa::Stage2Policy policy;
    policy.protected_ranges.push_back({0x801FF000U, 0x1000U});

    const armv8::vmsa::Stage2AuditResult result =
        armv8::vmsa::audit_stage2(control, make_reader(memory), policy);

    require(result.layout.concat_tables == 4,
            "4K/L2 at 32-bit IPA must concatenate four roots");
    require(result.mappings.size() == 1, "expected one Stage-2 block");
    require(result.mappings[0].pa.size == 0x200000U,
            "expected a 2 MiB Stage-2 block");
    require_issue(result, armv8::vmsa::IssueCode::ProtectedRegionOverlap,
                  "2 MiB block must be checked as a complete interval");
}

void test_stage2_1gb_block_overlapping_protected_region() {
    constexpr std::uint64_t kRoot = 0x100000U;
    constexpr std::uint64_t kPa = 0x80000000U;

    Memory memory;
    write_entry(&memory, kRoot, 0,
                stage2_leaf(kPa, 0x3U, 0xFU, false, false));

    armv8::vmsa::Stage2Control control;
    control.vtcr_el2 = 24U | (1U << 6U) | (2U << 16U);
    control.vttbr_el2 = kRoot;

    armv8::vmsa::Stage2Policy policy;
    policy.protected_ranges.push_back({0xBFFFF000U, 0x1000U});

    const armv8::vmsa::Stage2AuditResult result =
        armv8::vmsa::audit_stage2(control, make_reader(memory), policy);

    require(result.mappings.size() == 1, "expected one Stage-2 L1 block");
    require(result.mappings[0].pa.size == 0x40000000U,
            "expected a 1 GiB Stage-2 block");
    require_issue(result, armv8::vmsa::IssueCode::ProtectedRegionOverlap,
                  "1 GiB block must be checked as a complete interval");
}

void test_stage2_reserved_s2ap_and_mmio_checks() {
    constexpr std::uint64_t kRoot = 0x100000U;
    constexpr std::uint64_t kPa = 0x90000000U;

    {
        Memory memory;
        const Stage2Fixture4K40 fixture =
            build_stage2_4k_40(&memory, kRoot, kPa, 0x0U, 0xFU, false, false);
        const armv8::vmsa::Stage2AuditResult result =
            armv8::vmsa::audit_stage2(fixture.control, make_reader(memory));
        require_issue(result, armv8::vmsa::IssueCode::InvalidS2ap,
                      "S2AP=0b00 must be rejected");
    }
    {
        Memory memory;
        const Stage2Fixture4K40 fixture =
            build_stage2_4k_40(&memory, kRoot, kPa, 0x3U, 0xFU, false, false,
                               bit(48));
        const armv8::vmsa::Stage2AuditResult result =
            armv8::vmsa::audit_stage2(fixture.control, make_reader(memory));
        require_issue(result, armv8::vmsa::IssueCode::ReservedBitsSet,
                      "reserved output-address bits must be rejected");
    }
    {
        Memory memory;
        const Stage2Fixture4K40 fixture =
            build_stage2_4k_40(&memory, kRoot, kPa, 0x3U, 0x0U, false, false);
        const armv8::vmsa::Stage2AuditResult result =
            armv8::vmsa::audit_stage2(fixture.control, make_reader(memory));
        require_issue(result, armv8::vmsa::IssueCode::UnauthorizedMmio,
                      "device memory outside the allowlist must be rejected");
    }
    {
        Memory memory;
        const Stage2Fixture4K40 fixture =
            build_stage2_4k_40(&memory, kRoot, kPa, 0x3U, 0x0U, false, false);
        armv8::vmsa::Stage2Policy policy;
        policy.authorized_mmio_ranges.push_back({kPa, 0x1000U});
        const armv8::vmsa::Stage2AuditResult result =
            armv8::vmsa::audit_stage2(fixture.control, make_reader(memory), policy);
        require(!result.has_issue(armv8::vmsa::IssueCode::UnauthorizedMmio),
                "authorized device mapping must be accepted");
    }
}

void test_joint_wx_and_ret2usr_detection() {
    constexpr std::uint64_t kStage1Root = 0x300000U;
    constexpr std::uint64_t kStage2Root = 0x100000U;
    constexpr std::uint64_t kPa = 0x80000000U;

    Memory memory;
    const Stage1Fixture4K48 stage1_fixture =
        build_stage1_4k_48(&memory, kStage1Root, 0, 0x1U, false, false);
    const Stage2Fixture4K40 stage2_fixture =
        build_stage2_4k_40(&memory, kStage2Root, kPa, 0x3U, 0xFU, true, true);

    const armv8::vmsa::Stage1AuditResult stage1 =
        armv8::vmsa::audit_stage1(stage1_fixture.control, make_reader(memory));
    const armv8::vmsa::Stage2AuditResult stage2 =
        armv8::vmsa::audit_stage2(stage2_fixture.control, make_reader(memory));
    const armv8::vmsa::JointAuditResult joint =
        armv8::vmsa::audit_joint(stage1, stage2);

    if (!stage1.layout.valid) {
        for (const armv8::vmsa::AuditIssue& issue : stage1.layout.issues) {
            std::cerr << "[diag] " << armv8::vmsa::to_string(issue.code)
                      << ": " << issue.message << '\n';
        }
    }
    require(stage1.layout.valid, "Stage-1 fixture must be valid");
    require(stage2.layout.valid, "Stage-2 fixture must be valid");
    require(joint.mappings.size() == 1, "joint audit must merge one page");
    require(joint.mappings[0].permissions.writable_el0,
            "joint mapping must retain EL0 write permission");
    require(joint.mappings[0].permissions.executable_el1,
            "joint mapping must retain EL1 execute permission");
    require_issue(joint, armv8::vmsa::IssueCode::CombinedWxViolation,
                  "joint W+X mapping must be rejected");
    require_issue(joint, armv8::vmsa::IssueCode::KernelCodeEl0Writable,
                  "EL1-executable EL0-writable page must be rejected");
    require_issue(joint, armv8::vmsa::IssueCode::Ret2UsrRisk,
                  "missing PXN/Stage-2 XN[0] must expose ret2usr risk");
}

void test_joint_wxn_and_pxn_mitigations() {
    constexpr std::uint64_t kStage1Root = 0x300000U;
    constexpr std::uint64_t kStage2Root = 0x100000U;
    constexpr std::uint64_t kPa = 0x80000000U;

    {
        Memory memory;
        Stage1Fixture4K48 stage1_fixture =
            build_stage1_4k_48(&memory, kStage1Root, 0, 0x1U, false, false);
        stage1_fixture.control.sctlr_el1 |= bit(19);
        const Stage2Fixture4K40 stage2_fixture =
            build_stage2_4k_40(&memory, kStage2Root, kPa, 0x3U, 0xFU, true, true);

        const armv8::vmsa::Stage1AuditResult stage1 =
            armv8::vmsa::audit_stage1(stage1_fixture.control, make_reader(memory));
        const armv8::vmsa::Stage2AuditResult stage2 =
            armv8::vmsa::audit_stage2(stage2_fixture.control, make_reader(memory));
        const armv8::vmsa::JointAuditResult joint =
            armv8::vmsa::audit_joint(stage1, stage2);

        require(!joint.has_issue(armv8::vmsa::IssueCode::CombinedWxViolation),
                "SCTLR_EL1.WXN=1 must suppress execute for writable pages");
        require(!joint.has_issue(armv8::vmsa::IssueCode::Ret2UsrRisk),
                "WXN=1 must suppress ret2usr execution");
    }
    {
        Memory memory;
        const Stage1Fixture4K48 stage1_fixture =
            build_stage1_4k_48(&memory, kStage1Root, 0, 0x1U, true, true);
        const Stage2Fixture4K40 stage2_fixture =
            build_stage2_4k_40(&memory, kStage2Root, kPa, 0x3U, 0xFU, true, true);

        const armv8::vmsa::Stage1AuditResult stage1 =
            armv8::vmsa::audit_stage1(stage1_fixture.control, make_reader(memory));
        const armv8::vmsa::Stage2AuditResult stage2 =
            armv8::vmsa::audit_stage2(stage2_fixture.control, make_reader(memory));
        const armv8::vmsa::JointAuditResult joint =
            armv8::vmsa::audit_joint(stage1, stage2);

        require(!joint.has_issue(armv8::vmsa::IssueCode::CombinedWxViolation),
                "PXN/UXN must remove execute permission");
        require(!joint.has_issue(armv8::vmsa::IssueCode::Ret2UsrRisk),
                "PXN must mitigate ret2usr");
    }
}

void test_cross_vm_isolation_and_vmid_conflict() {
    constexpr std::uint64_t kRootA = 0x100000U;
    constexpr std::uint64_t kRootB = 0x500000U;
    constexpr std::uint64_t kPa = 0x80000000U;
    constexpr std::uint16_t kSharedVmid = 0x5AU;

    Memory memory;
    const Stage2Fixture4K40 fixture_a =
        build_stage2_4k_40(&memory, kRootA, kPa, 0x3U, 0xFU, false, false);
    Stage2Fixture4K40 fixture_b =
        build_stage2_4k_40(&memory, kRootB, kPa, 0x3U, 0xFU, false, false);
    fixture_b.control.vttbr_el2 =
        (fixture_b.control.vttbr_el2 & 0x0000FFFFFFFFFFFFULL) |
        (static_cast<std::uint64_t>(kSharedVmid) << 48U);

    const armv8::vmsa::Stage2AuditResult audit_a =
        armv8::vmsa::audit_stage2(fixture_a.control, make_reader(memory));
    const armv8::vmsa::Stage2AuditResult audit_b =
        armv8::vmsa::audit_stage2(fixture_b.control, make_reader(memory));

    const std::vector<armv8::vmsa::Stage2VmView> vms{
        {1U, 1U, &audit_a},
        {2U, 2U, &audit_b},
    };
    const armv8::vmsa::IsolationAuditResult isolation =
        armv8::vmsa::audit_vm_isolation(vms);
    require_issue(isolation, armv8::vmsa::IssueCode::SharedWritablePage,
                  "cross-VM writable physical aliasing must be rejected");
    require_issue(isolation, armv8::vmsa::IssueCode::VmidConflict,
                  "duplicate VMID must be rejected");

    Memory read_only_memory;
    const Stage2Fixture4K40 read_only_a =
        build_stage2_4k_40(&read_only_memory, kRootA, kPa, 0x1U, 0xFU, false, false);
    Stage2Fixture4K40 read_only_b =
        build_stage2_4k_40(&read_only_memory, kRootB, kPa, 0x1U, 0xFU, false, false);
    read_only_b.control.vttbr_el2 =
        (read_only_b.control.vttbr_el2 & 0x0000FFFFFFFFFFFFULL) |
        (std::uint64_t{2} << 48U);
    const armv8::vmsa::Stage2AuditResult ro_audit_a =
        armv8::vmsa::audit_stage2(read_only_a.control, make_reader(read_only_memory));
    const armv8::vmsa::Stage2AuditResult ro_audit_b =
        armv8::vmsa::audit_stage2(read_only_b.control, make_reader(read_only_memory));
    const std::vector<armv8::vmsa::Stage2VmView> ro_vms{
        {1U, 1U, &ro_audit_a},
        {2U, 2U, &ro_audit_b},
    };
    const armv8::vmsa::IsolationAuditResult ro_isolation =
        armv8::vmsa::audit_vm_isolation(ro_vms);
    require(!ro_isolation.has_issue(armv8::vmsa::IssueCode::SharedWritablePage),
            "read-only shared code pages must be allowed");
}

using TestFunction = void (*)();

struct TestCase {
    const char* name;
    TestFunction function;
};

std::vector<TestCase> test_cases() {
    return {
        {"valid_4k_concat_root_and_stage2", test_valid_4k_concat_root_and_stage2},
        {"valid_16k_concat_root_and_stage2", test_valid_16k_concat_root_and_stage2},
        {"invalid_control_combinations", test_invalid_control_combinations},
        {"vttbr_concat_alignment_violation", test_vttbr_concat_alignment_violation},
        {"stage2_2mb_block_overlapping_protected_region",
         test_stage2_2mb_block_overlapping_protected_region},
        {"stage2_1gb_block_overlapping_protected_region",
         test_stage2_1gb_block_overlapping_protected_region},
        {"stage2_reserved_s2ap_and_mmio_checks",
         test_stage2_reserved_s2ap_and_mmio_checks},
        {"joint_wx_and_ret2usr_detection", test_joint_wx_and_ret2usr_detection},
        {"joint_wxn_and_pxn_mitigations", test_joint_wxn_and_pxn_mitigations},
        {"cross_vm_isolation_and_vmid_conflict",
         test_cross_vm_isolation_and_vmid_conflict},
    };
}

}  // namespace

int main() {
    std::size_t failures = 0;
    for (const TestCase& test : test_cases()) {
        try {
            test.function();
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << error.what() << '\n';
        } catch (...) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": unknown exception\n";
        }
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
