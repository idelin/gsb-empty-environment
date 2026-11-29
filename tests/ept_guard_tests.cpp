#include "ept_guard.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string_view>
#include <vector>

namespace {

using namespace vmx::ept;

constexpr std::uint64_t kPageSize = 4096;
constexpr std::uint64_t kPhysicalMask = 0x000FFFFFFFFFF000ULL;

class TestMemory {
public:
    std::array<std::uint64_t, 512>& table(std::uint64_t hpa) {
        return tables_[hpa & ~(kPageSize - 1U)];
    }

    void set_entry(std::uint64_t entry_hpa, std::uint64_t value) {
        table(entry_hpa)[(entry_hpa >> 3U) & 0x1FFU] = value;
    }

    bool read(std::uint64_t hpa, std::uint64_t& value) const {
        const auto found = tables_.find(hpa & ~(kPageSize - 1U));
        if (found == tables_.end()) {
            return false;
        }
        value = found->second[(hpa >> 3U) & 0x1FFU];
        return true;
    }

    PhysicalReader reader() {
        return [this](std::uint64_t hpa, std::uint64_t& value) {
            return read(hpa, value);
        };
    }

private:
    std::map<std::uint64_t, std::array<std::uint64_t, 512>> tables_;
};

std::uint64_t make_entry(std::uint64_t hpa, bool read_access, bool write_access,
                         bool execute_access, MemoryType memory_type = MemoryType::uc,
                         bool large_page = false, bool user_execute = false,
                         bool ignore_pat = false) {
    std::uint64_t value = hpa & kPhysicalMask;
    value |= (read_access ? bit(0U) : 0U);
    value |= (write_access ? bit(1U) : 0U);
    value |= (execute_access ? bit(2U) : 0U);
    value |= static_cast<std::uint64_t>(memory_type) << 3U;
    value |= (ignore_pat ? bit(6U) : 0U);
    value |= (large_page ? bit(7U) : 0U);
    value |= (user_execute ? bit(10U) : 0U);
    return value;
}

std::uint64_t make_table_link(std::uint64_t hpa, bool user_execute = false) {
    return make_entry(hpa, true, true, true, MemoryType::uc, false, user_execute);
}

std::uint64_t make_eptp(std::uint64_t root_hpa, bool five_level = false,
                        MemoryType memory_type = MemoryType::wb,
                        bool ad_enabled = false, bool sss = false) {
    const std::uint64_t walk = five_level ? 4U : 3U;
    std::uint64_t value = (root_hpa & kPhysicalMask) |
                          static_cast<std::uint64_t>(memory_type);
    value |= walk << 3U;
    value |= (ad_enabled ? bit(6U) : 0U);
    value |= (sss ? bit(7U) : 0U);
    return value;
}

void map_4k_4level(TestMemory& memory, std::uint64_t root_hpa,
                   std::uint64_t gpa, std::uint64_t hpa, std::uint64_t leaf,
                   std::uint64_t pml4_link = make_table_link(0x101000),
                   std::uint64_t pdpt_link = make_table_link(0x102000),
                   std::uint64_t pd_link = make_table_link(0x103000)) {
    memory.table(root_hpa)[(gpa >> 39U) & 0x1FFU] = pml4_link;
    memory.table(0x101000)[(gpa >> 30U) & 0x1FFU] = pdpt_link;
    memory.table(0x102000)[(gpa >> 21U) & 0x1FFU] = pd_link;
    memory.table(0x103000)[(gpa >> 12U) & 0x1FFU] = hpa | (leaf & 0xFFFU);
}

void map_4k_5level(TestMemory& memory, std::uint64_t root_hpa,
                   std::uint64_t gpa, std::uint64_t hpa, std::uint64_t leaf,
                   bool user_execute = false) {
    memory.table(root_hpa)[(gpa >> 48U) & 0x1FFU] =
        make_table_link(0x111000, user_execute);
    memory.table(0x111000)[(gpa >> 39U) & 0x1FFU] =
        make_table_link(0x112000, user_execute);
    memory.table(0x112000)[(gpa >> 30U) & 0x1FFU] =
        make_table_link(0x113000, user_execute);
    memory.table(0x113000)[(gpa >> 21U) & 0x1FFU] =
        make_table_link(0x114000, user_execute);
    memory.table(0x114000)[(gpa >> 12U) & 0x1FFU] =
        hpa | (leaf & 0xFFFU);
}

void map_2m(TestMemory& memory, std::uint64_t root_hpa, std::uint64_t gpa,
            std::uint64_t hpa, std::uint64_t entry_flags) {
    memory.table(root_hpa)[(gpa >> 39U) & 0x1FFU] = make_table_link(0x121000);
    memory.table(0x121000)[(gpa >> 30U) & 0x1FFU] = make_table_link(0x122000);
    memory.table(0x122000)[(gpa >> 21U) & 0x1FFU] = hpa | entry_flags;
}

void map_1g(TestMemory& memory, std::uint64_t root_hpa, std::uint64_t gpa,
            std::uint64_t hpa, std::uint64_t entry_flags) {
    memory.table(root_hpa)[(gpa >> 39U) & 0x1FFU] = make_table_link(0x131000);
    memory.table(0x131000)[(gpa >> 30U) & 0x1FFU] = hpa | entry_flags;
}

class TestRunner {
public:
    void check(bool condition, std::string_view name) {
        if (!condition) {
            std::cerr << "FAIL: " << name << '\n';
            ++failures_;
        }
    }

    void expect_error(const ValidationReport& report, ErrorCode code,
                      std::string_view name) {
        check(report.contains(code), name);
    }

    int failures() const noexcept { return failures_; }

private:
    int failures_ = 0;
};

void test_eptp_decoding(TestRunner& runner) {
    HardwareProfile hardware;
    Eptp parsed;
    ValidationReport report;
    const std::uint64_t raw = make_eptp(0x12345000, false, MemoryType::wb, true, true);
    runner.check(Eptp::decode(raw, hardware, parsed, &report), "valid EPTP accepted");
    runner.check(parsed.memory_type == MemoryType::wb, "EPTP WB parsed");
    runner.check(parsed.page_walk_length == PageWalkLength::four_level,
                 "EPTP 4-level walk parsed");
    runner.check(parsed.ad_enabled, "EPTP AD parsed");
    runner.check(parsed.sss, "EPTP SSS parsed");
    runner.check(parsed.root_hpa == 0x12345000, "EPTP root HPA parsed");

    std::array<std::uint8_t, 8> bytes{};
    write_le64(bytes.data(), raw);
    Eptp from_bytes;
    runner.check(Eptp::decode_le(bytes.data(), hardware, from_bytes),
                 "little-endian EPTP accepted");
    runner.check(from_bytes.root_hpa == 0x12345000, "little-endian root parsed");

    report.clear();
    runner.check(!Eptp::decode(make_eptp(0x1000, false, MemoryType::wc), hardware,
                               parsed, &report),
                 "EPTP WC rejected");
    runner.expect_error(report, ErrorCode::eptp_memory_type, "EPTP memory type code");

    report.clear();
    std::uint64_t bad_walk = make_eptp(0x1000);
    bad_walk &= ~(low_bits(3U) << 3U);
    bad_walk |= std::uint64_t{2} << 3U;
    runner.check(!Eptp::decode(bad_walk, hardware, parsed, &report),
                 "EPTP 3-level walk rejected");
    runner.expect_error(report, ErrorCode::eptp_page_walk_length,
                        "EPTP walk length code");

    report.clear();
    runner.check(!Eptp::decode(make_eptp(0x1000) | bit(8U), hardware, parsed, &report),
                 "EPTP bits 11:8 rejected");
    runner.expect_error(report, ErrorCode::eptp_reserved_bits,
                        "EPTP low reserved code");

    report.clear();
    runner.check(!Eptp::decode(make_eptp(0x1000) | bit(52U), hardware, parsed, &report),
                 "EPTP above MAXPHYADDR rejected");
    runner.expect_error(report, ErrorCode::eptp_reserved_bits,
                        "EPTP high reserved code");

    report.clear();
    runner.check(Eptp::decode(make_eptp(0x2000, true), hardware, parsed, &report),
                 "valid 5-level EPTP accepted");
    runner.check(parsed.five_level(), "5-level EPTP flag");
}

void test_legal_four_level_walk(TestRunner& runner) {
    HardwareProfile hardware;
    hardware.execute_only_supported = true;
    EptValidator validator(hardware);
    TestMemory memory;
    const std::uint64_t root = 0x100000;
    map_4k_4level(memory, root, 0x1000, 0x200000,
                  make_entry(0x200000, true, true, false));
    map_4k_4level(memory, root, 0x2000, 0x201000,
                  make_entry(0x201000, true, false, true));

    const EptWalkResult result = validator.validate(make_eptp(root), memory.reader(), 1);
    runner.check(result.report.ok(), "legal 4-level walk");
    runner.check(result.mappings.size() == 2U, "4-level mapping count");
    runner.check(result.stats.leaf_mappings == 2U, "4-level leaf stats");
    if (result.mappings.size() == 2U) {
        runner.check(result.mappings[0].permissions.write, "4-level write composed");
        runner.check(!result.mappings[1].permissions.write, "4-level no write");
        runner.check(result.mappings[1].permissions.execute, "4-level execute composed");
    }
}

void test_legal_five_level_mbec(TestRunner& runner) {
    HardwareProfile hardware;
    hardware.execute_only_supported = true;
    hardware.mbec_enabled = true;
    EptValidator validator(hardware);
    TestMemory memory;
    const std::uint64_t root = 0x110000;
    const std::uint64_t gpa = (std::uint64_t{1} << 48U) | 0x123000;
    map_4k_5level(memory, root, gpa, 0x220000,
                  make_entry(0x220000, false, false, true, MemoryType::wb, false, true),
                  true);
    const std::uint64_t user_x_gpa = (std::uint64_t{1} << 48U) | 0x124000;
    map_4k_5level(memory, root, user_x_gpa, 0x221000,
                  make_entry(0x221000, false, false, false, MemoryType::wb, false, true),
                  true);

    const EptWalkResult result =
        validator.validate(make_eptp(root, true), memory.reader(), 5);
    runner.check(result.report.ok(), "legal 5-level MBEC execute-only walk");
    runner.check(result.mappings.size() == 2U, "5-level mapping count");
    if (!result.mappings.empty()) {
        const Mapping& mapping = result.mappings.front();
        runner.check(mapping.gpa == gpa, "5-level GPA");
        runner.check(mapping.hpa == 0x220000, "5-level HPA");
        runner.check(mapping.size == kPageSize, "5-level leaf size");
        runner.check(mapping.permissions.execute, "5-level execute composed");
        runner.check(mapping.permissions.user_execute, "MBEC user execute composed");
        runner.check(!mapping.permissions.write, "execute-only has no write");
    }
    if (result.mappings.size() == 2U) {
        runner.check(result.mappings[1].permissions.user_execute,
                     "MBEC user-only execute composed");
        runner.check(!result.mappings[1].permissions.execute,
                     "MBEC user-only has no supervisor execute");
    }
}

void test_misconfiguration_rejection(TestRunner& runner) {
    HardwareProfile hardware;
    EptValidator validator(hardware);

    {
        TestMemory memory;
        const std::uint64_t root = 0x100000;
        map_4k_4level(memory, root, 0x1000, 0x200000,
                      make_entry(0x200000, false, true, false));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.expect_error(result.report, ErrorCode::entry_write_only,
                            "write-only entry rejected");
        runner.check(result.mappings.empty(), "write-only entry not mapped");
    }

    for (const MemoryType memory_type : {MemoryType::reserved_2,
                                         MemoryType::reserved_3,
                                         MemoryType::reserved_7}) {
        TestMemory memory;
        const std::uint64_t root = 0x100000;
        map_4k_4level(memory, root, 0x1000, 0x200000,
                      make_entry(0x200000, true, false, false, memory_type));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.expect_error(result.report, ErrorCode::entry_invalid_emt,
                            "reserved EMT rejected");
    }

    {
        TestMemory memory;
        const std::uint64_t root = 0x100000;
        map_4k_4level(memory, root, 0x1000, 0x200000,
                      make_entry(0x200000, false, false, true));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.expect_error(result.report, ErrorCode::entry_execute_only_unsupported,
                            "unsupported execute-only rejected");
    }

    {
        HardwareProfile supported;
        supported.execute_only_supported = true;
        EptValidator supported_validator(supported);
        TestMemory memory;
        const std::uint64_t root = 0x100000;
        map_4k_4level(memory, root, 0x1000, 0x200000,
                      make_entry(0x200000, true, true, true));
        const EptWalkResult result =
            supported_validator.validate(make_eptp(root), memory.reader());
        runner.expect_error(result.report, ErrorCode::leaf_wx_violation,
                            "RWX leaf rejected by W XOR X");
    }
}

void test_entry_decoding(TestRunner& runner) {
    HardwareProfile hardware;
    const std::uint64_t raw =
        make_entry(0x12345000, true, false, true, MemoryType::wt, false, true, true) |
        bit(8U) | bit(9U) | bit(63U);
    const EptEntry entry = EptEntry::decode(raw, hardware);
    runner.check(entry.read && !entry.write && entry.execute,
                 "entry access bits decoded");
    runner.check(entry.memory_type == MemoryType::wt, "entry EMT decoded");
    runner.check(entry.ignore_pat, "entry IPAT decoded");
    runner.check(entry.accessed, "entry accessed decoded");
    runner.check(entry.dirty, "entry dirty decoded");
    runner.check(entry.execute_user, "entry user execute decoded");
    runner.check(entry.suppress_ve, "entry suppress #VE decoded");
    runner.check(entry.physical_address == 0x12345000,
                 "entry physical address decoded");

    std::array<std::uint8_t, 8> bytes{};
    write_le64(bytes.data(), raw);
    const EptEntry from_bytes = EptEntry::decode_le(bytes.data(), hardware);
    runner.check(from_bytes.raw == raw, "little-endian entry decoded");
}

void test_large_pages(TestRunner& runner) {
    HardwareProfile hardware;
    EptValidator validator(hardware);

    {
        TestMemory memory;
        const std::uint64_t root = 0x120000;
        map_2m(memory, root, 0x200000, 0x201000,
               bit(0U) | bit(7U));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.expect_error(result.report, ErrorCode::entry_large_page_misaligned,
                            "unaligned 2MB page rejected");
    }

    {
        TestMemory memory;
        const std::uint64_t root = 0x130000;
        map_1g(memory, root, 0x40000000, 0x40001000,
               bit(0U) | bit(7U));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.expect_error(result.report, ErrorCode::entry_large_page_misaligned,
                            "unaligned 1GB page rejected");
    }

    {
        TestMemory memory;
        const std::uint64_t root = 0x120000;
        map_2m(memory, root, 0x200000, 0x200000,
               bit(0U) | bit(7U));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.check(result.report.ok(), "aligned 2MB page accepted");
        runner.check(result.mappings.size() == 1U, "2MB mapping emitted");
        if (!result.mappings.empty()) {
            runner.check(result.mappings.front().size == 2U * 1024U * 1024U,
                         "2MB mapping size");
        }
    }

    {
        TestMemory memory;
        const std::uint64_t root = 0x130000;
        map_1g(memory, root, 0x40000000, 0x40000000,
               bit(0U) | bit(7U));
        const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
        runner.check(result.report.ok(), "aligned 1GB page accepted");
    }
}

void test_parent_permission_restore(TestRunner& runner) {
    HardwareProfile hardware;
    EptValidator validator(hardware);
    TestMemory memory;
    const std::uint64_t root = 0x100000;
    const std::uint64_t gpa = 0x1000;
    memory.table(root)[(gpa >> 39U) & 0x1FFU] = make_table_link(0x101000);
    memory.table(0x101000)[(gpa >> 30U) & 0x1FFU] =
        make_entry(0x102000, true, false, false);
    memory.table(0x102000)[(gpa >> 21U) & 0x1FFU] =
        make_entry(0x103000, true, true, true);
    memory.table(0x103000)[(gpa >> 12U) & 0x1FFU] =
        make_entry(0x200000, true, true, false);

    const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
    runner.expect_error(result.report, ErrorCode::entry_child_restores_write,
                        "child write restoration rejected");
    runner.expect_error(result.report, ErrorCode::entry_child_restores_execute,
                        "child execute restoration rejected");
}

void test_page_table_cycle(TestRunner& runner) {
    HardwareProfile hardware;
    EptValidator validator(hardware);
    TestMemory memory;
    const std::uint64_t root = 0x100000;
    memory.table(root)[0] = make_table_link(root);
    const EptWalkResult result = validator.validate(make_eptp(root), memory.reader());
    runner.expect_error(result.report, ErrorCode::page_table_cycle,
                        "page-table cycle rejected");
}

void test_shared_readonly(TestRunner& runner) {
    HardwareProfile hardware;
    MultiVmValidator validator(hardware);
    HpaOwnership ownership;
    runner.check(ownership.add_private_ram(1U, 0x600000, kPageSize),
                 "shared source private page added");
    runner.check(ownership.add_shared_readonly(2U, 0x600000, kPageSize),
                 "shared readonly region added");

    TestMemory owner;
    const std::uint64_t owner_root = 0x100000;
    map_4k_4level(owner, owner_root, 0x1000, 0x600000,
                  make_entry(0x600000, true, true, false));
    VmEpt vm_owner;
    vm_owner.vm_id = 1;
    vm_owner.eptp = make_eptp(owner_root);
    vm_owner.read = owner.reader();
    const MultiVmResult owner_result =
        validator.validate(std::vector<VmEpt>{vm_owner}, ownership);
    runner.check(owner_result.report.ok(),
                 "private owner overlaps shared grant without false positive");

    TestMemory readable;
    const std::uint64_t readable_root = 0x100000;
    map_4k_4level(readable, readable_root, 0x1000, 0x600000,
                  make_entry(0x600000, true, false, false));
    VmEpt vm_read;
    vm_read.vm_id = 2;
    vm_read.eptp = make_eptp(readable_root);
    vm_read.read = readable.reader();
    const MultiVmResult read_result =
        validator.validate(std::vector<VmEpt>{vm_read}, ownership);
    runner.check(read_result.report.ok(), "authorized shared readonly accepted");

    TestMemory writable;
    const std::uint64_t writable_root = 0x100000;
    map_4k_4level(writable, writable_root, 0x1000, 0x600000,
                  make_entry(0x600000, true, true, false));
    VmEpt vm_write;
    vm_write.vm_id = 2;
    vm_write.eptp = make_eptp(writable_root);
    vm_write.read = writable.reader();
    const MultiVmResult write_result =
        validator.validate(std::vector<VmEpt>{vm_write}, ownership);
    runner.expect_error(write_result.report, ErrorCode::shared_readonly_write,
                        "shared readonly write rejected");
}

void test_cross_vm_ownership(TestRunner& runner) {
    HardwareProfile hardware;
    MultiVmValidator validator(hardware);

    {
        HpaOwnership ownership;
        runner.check(ownership.add_mmio(kNoVm, 0x300000, kPageSize),
                     "global MMIO region added");
        TestMemory first;
        TestMemory second;
        map_4k_4level(first, 0x100000, 0x1000, 0x300000,
                      make_entry(0x300000, true, true, false));
        map_4k_4level(second, 0x100000, 0x1000, 0x300000,
                      make_entry(0x300000, true, true, false));
        VmEpt vm_one;
        vm_one.vm_id = 1;
        vm_one.eptp = make_eptp(0x100000);
        vm_one.read = first.reader();
        VmEpt vm_two;
        vm_two.vm_id = 2;
        vm_two.eptp = make_eptp(0x100000);
        vm_two.read = second.reader();
        const MultiVmResult result =
            validator.validate(std::vector<VmEpt>{vm_one, vm_two}, ownership);
        runner.expect_error(result.report, ErrorCode::cross_vm_write_alias,
                            "dual-VM writable HPA alias rejected");
    }

    {
        HpaOwnership ownership;
        runner.check(ownership.add_hypervisor_sensitive(0x400000, kPageSize),
                     "hypervisor region added");
        runner.check(ownership.add_vmcs(2U, 0x500000, kPageSize),
                     "VMCS region added");
        TestMemory memory;
        map_4k_4level(memory, 0x100000, 0x1000, 0x400000,
                      make_entry(0x400000, true, false, false));
        map_4k_4level(memory, 0x100000, 0x2000, 0x500000,
                      make_entry(0x500000, true, false, false));
        VmEpt vm;
        vm.vm_id = 1;
        vm.eptp = make_eptp(0x100000);
        vm.read = memory.reader();
        const MultiVmResult result =
            validator.validate(std::vector<VmEpt>{vm}, ownership);
        runner.expect_error(result.report, ErrorCode::hypervisor_sensitive_mapping,
                            "hypervisor page mapping rejected");
        runner.expect_error(result.report, ErrorCode::vmcs_sensitive_mapping,
                            "VMCS page mapping rejected");
    }
}

void test_large_page_cross_vm_overrun(TestRunner& runner) {
    HardwareProfile hardware;
    MultiVmValidator validator(hardware);
    HpaOwnership ownership;
    runner.check(ownership.add_private_ram(1U, 0x200000, kPageSize),
                 "VM1 private page added");
    runner.check(ownership.add_private_ram(2U, 0x201000, kPageSize),
                 "VM2 private page added");

    TestMemory memory;
    const std::uint64_t root = 0x120000;
    map_2m(memory, root, 0x200000, 0x200000, bit(0U) | bit(7U));
    VmEpt vm;
    vm.vm_id = 1;
    vm.eptp = make_eptp(root);
    vm.read = memory.reader();
    const MultiVmResult result =
        validator.validate(std::vector<VmEpt>{vm}, ownership);
    runner.expect_error(result.report, ErrorCode::large_page_hpa_overrun,
                        "2MB page ownership-boundary overrun rejected");
    runner.expect_error(result.report, ErrorCode::cross_vm_read_alias,
                        "large-page adjacent VM alias detected");
}

}  // namespace

int main() {
    TestRunner runner;
    test_eptp_decoding(runner);
    test_legal_four_level_walk(runner);
    test_legal_five_level_mbec(runner);
    test_misconfiguration_rejection(runner);
    test_entry_decoding(runner);
    test_large_pages(runner);
    test_parent_permission_restore(runner);
    test_page_table_cycle(runner);
    test_shared_readonly(runner);
    test_cross_vm_ownership(runner);
    test_large_page_cross_vm_overrun(runner);

    if (runner.failures() != 0) {
        std::cerr << runner.failures() << " test(s) failed\n";
        return 1;
    }
    std::cout << "all EPT guard tests passed\n";
    return 0;
}
