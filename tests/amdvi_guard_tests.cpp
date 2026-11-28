#include "amdvi_guard/amdvi_guard.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

using amdvi_guard::AliasRange;
using amdvi_guard::DeviceSpec;
using amdvi_guard::IssueCode;
using amdvi_guard::IvmdRegion;
using amdvi_guard::ProtectedRange;
using amdvi_guard::ProtectedRangeKind;
using amdvi_guard::ValidationConfig;
using amdvi_guard::ValidationReport;

constexpr std::uint64_t kPageSize = 4096U;
constexpr std::uint64_t kDteRootMask = ((1ULL << 40U) - 1ULL) << 12U;
constexpr std::uint64_t kIrTableBaseMask = ((1ULL << 46U) - 1ULL) << 6U;
constexpr std::uint64_t kPteAddressMask = ((1ULL << 40U) - 1ULL) << 12U;
constexpr std::uint64_t kPtePresent = 1ULL << 0U;
constexpr std::uint64_t kPteIr = 1ULL << 61U;
constexpr std::uint64_t kPteIw = 1ULL << 62U;
constexpr std::uint64_t kDteValid = 1ULL << 0U;
constexpr std::uint64_t kDteTv = 1ULL << 1U;
constexpr std::uint64_t kDteIr = 1ULL << 61U;
constexpr std::uint64_t kDteIw = 1ULL << 62U;

int failures = 0;

void expect(bool condition, const std::string& name)
{
    if (condition) {
        return;
    }
    ++failures;
    std::cerr << "FAIL: " << name << '\n';
}

bool has_issue(const ValidationReport& report, IssueCode code)
{
    for (const auto& issue : report.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

void dump_report(const ValidationReport& report)
{
    std::cerr << "  devices: " << report.devices.size() << '\n';
    for (const auto& device : report.devices) {
        std::cerr << "    device=0x" << std::hex << device.device_id
                  << std::dec << " dte_valid=" << device.dte_valid
                  << " pages_valid=" << device.page_tables_valid
                  << " irte_valid=" << device.interrupts_valid
                  << " mappings=" << device.mappings.size() << '\n';
        for (const auto& mapping : device.mappings) {
            std::cerr << "      iova=0x" << std::hex << mapping.iova_begin
                      << " len=0x" << mapping.length() << " spa=0x"
                      << mapping.spa_begin << std::dec << '\n';
        }
    }
    std::cerr << "  issues:\n";
    for (const auto& issue : report.issues) {
        std::cerr << "    " << amdvi_guard::to_string(issue.code)
                  << " device=0x" << std::hex << issue.device_id << std::dec
                  << " address=0x" << std::hex << issue.address << std::dec
                  << " " << issue.detail << '\n';
    }
}

void expect_issue(const ValidationReport& report, IssueCode code,
                  const std::string& name)
{
    expect(has_issue(report, code), name);
    if (!has_issue(report, code)) {
        dump_report(report);
    }
}

class FakeMemory {
public:
    bool read(std::uint64_t physical_address, void* destination,
              std::size_t length) const
    {
        auto* output = static_cast<std::uint8_t*>(destination);
        for (std::size_t index = 0U; index < length; ++index) {
            const std::uint64_t address = physical_address + index;
            const std::uint64_t page = address & ~(kPageSize - 1ULL);
            const auto found = pages_.find(page);
            if (found == pages_.end()) {
                return false;
            }
            const std::size_t offset =
                static_cast<std::size_t>(address & (kPageSize - 1ULL));
            output[index] = found->second[offset];
        }
        return true;
    }

    void write(std::uint64_t physical_address, const void* source,
               std::size_t length)
    {
        const auto* input = static_cast<const std::uint8_t*>(source);
        for (std::size_t index = 0U; index < length; ++index) {
            const std::uint64_t address = physical_address + index;
            const std::uint64_t page = address & ~(kPageSize - 1ULL);
            auto& storage = pages_[page];
            const std::size_t offset =
                static_cast<std::size_t>(address & (kPageSize - 1ULL));
            storage[offset] = input[index];
        }
    }

    void write64(std::uint64_t physical_address, std::uint64_t value)
    {
        std::array<std::uint8_t, 8U> bytes{};
        for (unsigned int index = 0U; index < 8U; ++index) {
            bytes[index] = static_cast<std::uint8_t>(
                (value >> static_cast<unsigned int>(index * 8U)) & 0xFFU);
        }
        write(physical_address, bytes.data(), bytes.size());
    }

    std::uint64_t read64(std::uint64_t physical_address) const
    {
        std::array<std::uint8_t, 8U> bytes{};
        if (!read(physical_address, bytes.data(), bytes.size())) {
            return 0U;
        }
        std::uint64_t value = 0U;
        for (unsigned int index = 0U; index < 8U; ++index) {
            value |= static_cast<std::uint64_t>(bytes[index])
                     << static_cast<unsigned int>(index * 8U);
        }
        return value;
    }

    std::uint64_t allocate_page()
    {
        const std::uint64_t page = next_page_;
        next_page_ += kPageSize;
        pages_[page] = {};
        return page;
    }

private:
    std::map<std::uint64_t, std::array<std::uint8_t, kPageSize>> pages_;
    std::uint64_t next_page_{0x100000U};
};

void write_pte(FakeMemory& memory, std::uint64_t table, std::size_t index,
               std::uint64_t value)
{
    memory.write64(table + static_cast<std::uint64_t>(index) * 8U, value);
}

std::size_t table_index(std::uint8_t level, std::uint64_t address)
{
    const unsigned int shift =
        12U + 9U * (static_cast<unsigned int>(level) - 1U);
    return static_cast<std::size_t>((address >> shift) & 0x1FFU);
}

std::uint64_t table_pte(std::uint64_t child, std::uint8_t next_level,
                        bool readable, bool writable)
{
    return child | kPtePresent |
           (static_cast<std::uint64_t>(next_level) << 9U) |
           (readable ? kPteIr : 0U) | (writable ? kPteIw : 0U);
}

class PageTree {
public:
    PageTree(FakeMemory& memory, std::uint8_t mode)
        : memory_(memory), mode_(mode)
    {
        levels_.reserve(mode_);
        for (std::uint8_t level = 0U; level < mode_; ++level) {
            levels_.push_back(memory_.allocate_page());
        }
    }

    std::uint64_t root() const { return levels_.front(); }

    void map4k(std::uint64_t iova, std::uint64_t spa, bool readable = true,
               bool writable = true)
    {
        for (std::uint8_t level = mode_;; --level) {
            const std::uint64_t table = levels_[mode_ - level];
            const std::size_t index = table_index(level, iova);
            if (level == 1U) {
                const std::uint64_t leaf =
                    (spa & kPteAddressMask) | kPtePresent |
                    (readable ? kPteIr : 0U) | (writable ? kPteIw : 0U);
                write_pte(memory_, table, index, leaf);
                break;
            }
            const std::uint64_t child = levels_[mode_ - (level - 1U)];
            write_pte(memory_, table, index,
                      table_pte(child, static_cast<std::uint8_t>(level - 1U),
                                readable, writable));
        }
    }

    void map_huge_at_root(std::uint64_t iova, std::uint64_t spa,
                          unsigned int page_size_bits, bool readable = true,
                          bool writable = true)
    {
        const std::uint64_t page_mask = (1ULL << page_size_bits) - 1ULL;
        const std::uint64_t size_marker =
            (spa | page_mask) & ~(1ULL << (page_size_bits - 1U));
        const std::uint64_t encoded =
            ((size_marker & kPteAddressMask)) |
            kPtePresent | (7ULL << 9U) | (readable ? kPteIr : 0U) |
            (writable ? kPteIw : 0U);
        write_pte(memory_, root(), table_index(mode_, iova), encoded);
    }

private:
    FakeMemory& memory_;
    std::uint8_t mode_;
    std::vector<std::uint64_t> levels_;
};

void write_dte(FakeMemory& memory, std::uint64_t table_base,
               std::uint16_t device_id, std::uint8_t mode,
               std::uint64_t page_table_root, std::uint16_t domain_id,
               std::uint64_t interrupt_table, std::uint8_t inttablen,
               bool remap_enabled = true, bool readable = true,
               bool writable = true)
{
    const std::uint64_t address =
        table_base + static_cast<std::uint64_t>(device_id) * 32U;
    std::uint64_t word0 = (page_table_root & kDteRootMask) |
                          (static_cast<std::uint64_t>(mode) << 9U) |
                          kDteValid | kDteTv;
    if (readable) {
        word0 |= kDteIr;
    }
    if (writable) {
        word0 |= kDteIw;
    }
    std::uint64_t word2 = interrupt_table & kIrTableBaseMask;
    word2 |= static_cast<std::uint64_t>(inttablen & 0xFU) << 1U;
    word2 |= 2ULL << 60U;
    if (remap_enabled) {
        word2 |= 1ULL;
    }

    memory.write64(address, word0);
    memory.write64(address + 8U, domain_id);
    memory.write64(address + 16U, word2);
    memory.write64(address + 24U, 0U);
}

void write_irte(FakeMemory& memory, std::uint64_t table_base,
                std::size_t index, std::uint8_t vector, std::uint32_t apic_id,
                std::uint8_t delivery_mode = 0U, bool enabled = true,
                bool logical = false, std::uint64_t extra_high = 0U)
{
    const std::uint64_t low =
        (enabled ? 1ULL : 0ULL) |
        (static_cast<std::uint64_t>(delivery_mode & 0x7U) << 2U) |
        (static_cast<std::uint64_t>(apic_id & 0xFFFFFFU) << 8U) |
        (logical ? (1ULL << 6U) : 0ULL);
    const std::uint64_t high =
        static_cast<std::uint64_t>(vector) |
        (static_cast<std::uint64_t>((apic_id >> 24U) & 0xFFU) << 56U) |
        extra_high;
    const std::uint64_t address =
        table_base + static_cast<std::uint64_t>(index) * 16U;
    memory.write64(address, low);
    memory.write64(address + 8U, high);
}

ValidationConfig make_config(std::uint16_t device_id)
{
    ValidationConfig config;
    config.device_table_base = 0x10000U;
    config.host_physical_address_width = 52U;
    config.guest_physical_address_width = 52U;
    config.allowed_apic_ids = {1U};

    DeviceSpec device;
    device.device_id = device_id;
    device.tenant_id = 1U;
    device.target_apic_ids = {1U};
    config.devices.push_back(device);
    return config;
}

void populate_valid_interrupts(FakeMemory& memory, std::uint64_t table_base,
                               std::size_t count)
{
    for (std::size_t index = 0U; index < count; ++index) {
        write_irte(memory, table_base, index, 0x20U, 1U);
    }
}

void test_legal_multilevel_identity_ivmd()
{
    FakeMemory memory;
    PageTree tree(memory, 4U);
    tree.map4k(0x12000U, 0x12000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x10U, 4U, tree.root(), 7U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    ValidationConfig config = make_config(0x10U);
    config.ivmd_regions.push_back(
        IvmdRegion{0x10U, 0x10U, 0x12000U, kPageSize, true, true});

    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(report.ok(), "legal multilevel page table and identity IVMD");
    if (!report.ok()) {
        dump_report(report);
    }
    expect(report.devices.size() == 1U, "legal report contains one device");
    if (!report.devices.empty()) {
        const auto& device = report.devices.front();
        expect(device.dte_valid, "legal DTE accepted");
        expect(device.page_tables_valid, "legal page table accepted");
        expect(device.interrupts_valid, "legal IRTE table accepted");
        expect(device.mappings.size() == 1U, "legal mapping is merged");
        if (!device.mappings.empty()) {
            expect(device.mappings.front().iova_begin == 0x12000U,
                   "legal mapping IOVA base");
            expect(device.mappings.front().spa_begin == 0x12000U,
                   "legal mapping SPA base");
        }
    }
}

void test_legal_2m_huge_page()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map_huge_at_root(0x200000U, 0x40000000U, 21U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x11U, 2U, tree.root(), 8U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    const ValidationConfig config = make_config(0x11U);
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(report.ok(), "legal 2MB Next Level=7 huge page");
    if (!report.ok()) {
        dump_report(report);
    }
    expect(!report.devices.empty() &&
               report.devices.front().mappings.size() == 1U,
           "huge page produces one merged mapping");
    if (!report.devices.empty() && !report.devices.front().mappings.empty()) {
        const auto& mapping = report.devices.front().mappings.front();
        expect(mapping.iova_begin == 0x200000U, "huge page IOVA alignment");
        expect(mapping.length() == 0x200000U, "huge page decoded size");
    }
}

void test_mode0_passthrough_rejected()
{
    FakeMemory memory;
    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x12U, 0U, 0U, 9U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    const ValidationConfig config = make_config(0x12U);
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "Mode=0 passthrough is rejected");
    expect_issue(report, IssueCode::DtePassthroughMode,
                 "Mode=0 reports passthrough bypass");
}

void test_nonstandard_huge_page_covers_protected_range()
{
    FakeMemory memory;
    PageTree tree(memory, 3U);
    tree.map_huge_at_root(0x40000000U, 0x40000000U, 30U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x13U, 3U, tree.root(), 10U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    ValidationConfig config = make_config(0x13U);
    config.protected_ranges.push_back(ProtectedRange{
        "hypervisor", 0x50000000U, 0x100000U,
        ProtectedRangeKind::HypervisorProtected});
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "1GB huge page crossing a protected range fails");
    expect_issue(report, IssueCode::ProtectedRangeOverlap,
                 "huge page overlap is reported");
}

void test_alias_cross_tenant_conflict()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x80000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x20U, 2U, tree.root(), 20U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    ValidationConfig config = make_config(0x20U);
    DeviceSpec aliased;
    aliased.device_id = 0x100U;
    aliased.tenant_id = 2U;
    config.devices.push_back(aliased);
    config.alias_ranges.push_back(
        AliasRange{0x100U, 0x10FU, 0x20U});

    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "cross-tenant alias conflict fails");
    expect_issue(report, IssueCode::AliasSharedDteCrossTenant,
                 "alias shared-DTE conflict is reported");
}

void test_forged_nmi_irte()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x80000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x14U, 2U, tree.root(), 11U, irt, 1U);
    write_irte(memory, irt, 0U, 0x20U, 1U);
    write_irte(memory, irt, 1U, 0x21U, 1U, 4U);

    const ValidationConfig config = make_config(0x14U);
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "forged NMI IRTE fails");
    expect_issue(report, IssueCode::IrtePrivilegedDeliveryMode,
                 "privileged IRTE delivery is reported");
}

void test_ivmd_64bit_wrap()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x80000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x15U, 2U, tree.root(), 12U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    ValidationConfig config = make_config(0x15U);
    config.ivmd_regions.push_back(IvmdRegion{
        0x15U, 0x15U, 0xFFFFFFFFFFFFF000ULL, 0x2000U, true, true});
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "wrapping IVMD fails");
    expect_issue(report, IssueCode::IvmdOverflow,
                 "IVMD 64-bit wrap is reported");
}

void test_irte_whitelist_and_reserved_bits()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x80000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x16U, 2U, tree.root(), 13U, irt, 1U);
    write_irte(memory, irt, 0U, 0x20U, 1U);
    write_irte(memory, irt, 1U, 0x21U, 2U, 0U, true, false,
               1ULL << 40U);

    ValidationConfig config = make_config(0x16U);
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "bad IRTE whitelist/reserved bits fail");
    expect_issue(report, IssueCode::IrteReservedBitsSet,
                 "IRTE reserved bits are reported");
    expect_issue(report, IssueCode::IrteApicIdNotAllowed,
                 "IRTE APIC whitelist is enforced");
}

void test_shared_irte_table_disjoint_targets()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x12000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x30U, 2U, tree.root(), 30U, irt, 1U);
    write_dte(memory, 0x10000U, 0x31U, 2U, tree.root(), 30U, irt, 1U);
    write_irte(memory, irt, 0U, 0x20U, 1U);
    write_irte(memory, irt, 1U, 0x21U, 2U);

    ValidationConfig config = make_config(0x30U);
    config.allowed_apic_ids = {1U, 2U};
    DeviceSpec second;
    second.device_id = 0x31U;
    second.tenant_id = 1U;
    second.target_apic_ids = {2U};
    config.devices.push_back(second);

    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "shared IRTE table with disjoint targets fails");
    expect_issue(report, IssueCode::SharedIrteTableDisjointTargets,
                 "shared IRTE target-queue exclusivity is reported");
}

void test_ivmd_non_identity_mapping()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x90000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x17U, 2U, tree.root(), 14U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    ValidationConfig config = make_config(0x17U);
    config.ivmd_regions.push_back(
        IvmdRegion{0x17U, 0x17U, 0x12000U, kPageSize, true, true});
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "non-identity IVMD fails");
    expect_issue(report, IssueCode::IvmdIdentityMappingMissing,
                 "IVMD non-identity mapping is reported");
}

void test_dte_reserved_bits()
{
    FakeMemory memory;
    PageTree tree(memory, 2U);
    tree.map4k(0x12000U, 0x12000U);

    const std::uint64_t irt = 0x20000U;
    write_dte(memory, 0x10000U, 0x18U, 2U, tree.root(), 15U, irt, 1U);
    populate_valid_interrupts(memory, irt, 2U);

    const std::uint64_t dte_address =
        0x10000U + static_cast<std::uint64_t>(0x18U) * 32U;
    memory.write64(dte_address, memory.read64(dte_address) | (1ULL << 2U));

    const ValidationConfig config = make_config(0x18U);
    const ValidationReport report = amdvi_guard::validate(
        config, [&memory](std::uint64_t address, void* destination,
                          std::size_t length) {
            return memory.read(address, destination, length);
        });

    expect(!report.ok(), "reserved DTE bit fails");
    expect_issue(report, IssueCode::DteReservedBitsSet,
                 "DTE reserved bit is reported");
}

}

int main()
{
    test_legal_multilevel_identity_ivmd();
    test_legal_2m_huge_page();
    test_mode0_passthrough_rejected();
    test_nonstandard_huge_page_covers_protected_range();
    test_alias_cross_tenant_conflict();
    test_forged_nmi_irte();
    test_ivmd_64bit_wrap();
    test_irte_whitelist_and_reserved_bits();
    test_shared_irte_table_disjoint_targets();
    test_ivmd_non_identity_mapping();
    test_dte_reserved_bits();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all AMD-Vi guard tests passed\n";
    return 0;
}
