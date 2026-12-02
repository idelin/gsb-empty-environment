#include "vmsa/audit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << __FILE__ << ':' << __LINE__                           \
                      << ": check failed: " #condition << '\n';                \
            return false;                                                      \
        }                                                                      \
    } while (false)

namespace {

constexpr std::uint64_t bit(bool value, unsigned position) noexcept {
    return value ? (std::uint64_t{1} << position) : 0U;
}

constexpr std::uint64_t table_desc(std::uint64_t next_table,
                                   std::uint64_t extra = 0U) noexcept {
    return (next_table & vmsa::kDescriptorOaMask) |
           vmsa::kDescriptorTypeTableOrPage | extra;
}

constexpr std::uint64_t stage1_table_desc(std::uint64_t next_table,
                                          std::uint8_t ap_table = 0U,
                                          bool uxn_table = false,
                                          bool pxn_table = false) noexcept {
    return table_desc(next_table,
                      (static_cast<std::uint64_t>(ap_table) << 61U) |
                          bit(uxn_table, 60U) |
                          bit(pxn_table, 59U));
}

constexpr std::uint64_t stage2_table_desc(std::uint64_t next_table,
                                          std::uint8_t xn_table = 0U) noexcept {
    return table_desc(next_table,
                      static_cast<std::uint64_t>(xn_table) << 59U);
}

constexpr std::uint64_t stage1_page_desc(std::uint64_t output,
                                         bool read_only,
                                         bool user_access,
                                         bool pxn,
                                         bool uxn,
                                         bool af = true,
                                         bool contiguous = false,
                                         std::uint8_t attr_index = 0U,
                                         std::uint8_t shareability = 3U,
                                         bool not_global = false) noexcept {
    return (output & vmsa::kDescriptorOaMask) |
           vmsa::kDescriptorTypeTableOrPage |
           (static_cast<std::uint64_t>(attr_index) << 2U) |
           bit(user_access, 6U) |
           bit(read_only, 7U) |
           (static_cast<std::uint64_t>(shareability) << 8U) |
           bit(af, 10U) |
           bit(not_global, 11U) |
           bit(contiguous, 52U) |
           bit(pxn, 53U) |
           bit(uxn, 54U);
}

constexpr std::uint64_t stage2_page_desc(std::uint64_t output,
                                         std::uint8_t s2ap,
                                         std::uint8_t xn,
                                         std::uint8_t mem_attr,
                                         bool af = true,
                                         bool contiguous = false) noexcept {
    return (output & vmsa::kDescriptorOaMask) |
           vmsa::kDescriptorTypeTableOrPage |
           (static_cast<std::uint64_t>(mem_attr) << 2U) |
           (static_cast<std::uint64_t>(s2ap) << 6U) |
           (3ULL << 8U) |
           bit(af, 10U) |
           bit(contiguous, 52U) |
           (static_cast<std::uint64_t>(xn) << 53U);
}

constexpr std::uint64_t stage1_block_desc(std::uint64_t output,
                                          bool read_only,
                                          bool user_access,
                                          bool pxn,
                                          bool uxn,
                                          bool contiguous = false) noexcept {
    return (output & vmsa::kDescriptorOaMask) |
           vmsa::kDescriptorTypeBlock |
           bit(user_access, 6U) |
           bit(read_only, 7U) |
           (3ULL << 8U) |
           (1ULL << 10U) |
           bit(contiguous, 52U) |
           bit(pxn, 53U) |
           bit(uxn, 54U);
}

constexpr std::uint64_t stage2_block_desc(std::uint64_t output,
                                          std::uint8_t s2ap,
                                          std::uint8_t xn,
                                          std::uint8_t mem_attr,
                                          bool contiguous = false) noexcept {
    return (output & vmsa::kDescriptorOaMask) |
           vmsa::kDescriptorTypeBlock |
           (static_cast<std::uint64_t>(mem_attr) << 2U) |
           (static_cast<std::uint64_t>(s2ap) << 6U) |
           (3ULL << 8U) |
           (1ULL << 10U) |
           bit(contiguous, 52U) |
           (static_cast<std::uint64_t>(xn) << 53U);
}

struct FourLevelTables {
    static constexpr std::size_t table_count = 4U;
    static constexpr std::size_t word_count =
        table_count * vmsa::kTableEntries;

    std::uint64_t physical_base;
    std::array<std::uint64_t, word_count> words{};

    explicit FourLevelTables(std::uint64_t base) noexcept
        : physical_base(base) {}

    std::uint64_t* table(std::size_t index) noexcept {
        return words.data() + index * vmsa::kTableEntries;
    }

    std::uint64_t table_base(std::size_t index) const noexcept {
        return physical_base +
               static_cast<std::uint64_t>(index) * vmsa::kPageSize;
    }

    vmsa::TableView view(std::size_t index) const noexcept {
        vmsa::TableView result{};
        result.entries = words.data() + index * vmsa::kTableEntries;
        result.count = vmsa::kTableEntries;
        result.physical_base = table_base(index);
        return result;
    }
};

struct Fixture {
    FourLevelTables stage1;
    FourLevelTables stage2;
    vmsa::DescriptorArena stage1_arena;
    vmsa::DescriptorArena stage2_arena;
    vmsa::Auditor auditor;

    Fixture()
        : stage1(0x80000000ULL),
          stage2(0xC0000000ULL),
          stage1_arena(stage1.words.data(), stage1.words.size(), stage1.physical_base),
          stage2_arena(stage2.words.data(), stage2.words.size(), stage2.physical_base),
          auditor(vmsa::AddressSpace{stage1.view(0U), stage1_arena.resolver()},
                  vmsa::AddressSpace{stage2.view(0U), stage2_arena.resolver()}) {}

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
};

void install_stage1_compliant_path(FourLevelTables& tables,
                                   std::uint64_t leaf) noexcept {
    tables.table(0U)[0U] = stage1_table_desc(tables.table_base(1U));
    tables.table(1U)[0U] = stage1_table_desc(tables.table_base(2U));
    tables.table(2U)[0U] = stage1_table_desc(tables.table_base(3U));
    tables.table(3U)[0U] = leaf;
}

void install_stage2_page_path(FourLevelTables& tables,
                              std::size_t l3_index,
                              std::uint64_t leaf) noexcept {
    tables.table(0U)[0U] = stage2_table_desc(tables.table_base(1U));
    tables.table(1U)[0U] = stage2_table_desc(tables.table_base(2U));
    tables.table(2U)[0U] = stage2_table_desc(tables.table_base(3U));
    tables.table(3U)[l3_index] = leaf;
}

std::size_t count_code(const vmsa::AuditReport& report,
                       vmsa::ViolationCode code) noexcept {
    std::size_t count = 0U;
    for (std::size_t i = 0U; i < report.size(); ++i) {
        if (report[i].code == code) {
            ++count;
        }
    }
    return count;
}

bool test_descriptor_parsing() {
    using namespace vmsa;

    const Stage1ParseResult l0_block =
        parse_stage1(0x40000000ULL | kDescriptorTypeBlock, Level::L0);
    CHECK(!l0_block.ok());
    CHECK(l0_block.error == DescriptorError::BlockAtUnsupportedLevel);

    const Stage1ParseResult l3_table =
        parse_stage1(0x80000000ULL | kDescriptorTypeTableOrPage, Level::L3);
    CHECK(l3_table.ok());
    CHECK(l3_table.descriptor.kind == DescriptorKind::Page);

    const Stage1ParseResult bad_table =
        parse_stage1(0x80000000ULL | kDescriptorTypeTableOrPage, Level::L0);
    CHECK(bad_table.ok());
    CHECK(bad_table.descriptor.kind == DescriptorKind::Table);

    const Stage1ParseResult reserved =
        parse_stage1(kDescriptorTypeReserved, Level::L3);
    CHECK(!reserved.ok());
    CHECK(reserved.error == DescriptorError::ReservedType);

    const Stage1ParseResult invalid = parse_stage1(0U, Level::L0);
    CHECK(invalid.ok());
    CHECK(invalid.descriptor.kind == DescriptorKind::Invalid);

    const Stage1ParseResult l1_block =
        parse_stage1(0x40000000ULL | kDescriptorTypeBlock, Level::L1);
    CHECK(l1_block.ok());
    CHECK(l1_block.descriptor.kind == DescriptorKind::Block);
    CHECK(l1_block.descriptor.output_address == 0x40000000ULL);

    const Stage1ParseResult l2_block =
        parse_stage1(0x80200000ULL | kDescriptorTypeBlock, Level::L2);
    CHECK(l2_block.ok());
    CHECK(l2_block.descriptor.kind == DescriptorKind::Block);

    const std::uint64_t leaf =
        stage1_page_desc(0x90001000ULL, true, true, true, false, true, true, 5U, 2U, true);
    const Stage1ParseResult page = parse_stage1(leaf, Level::L3);
    CHECK(page.ok());
    CHECK(page.descriptor.kind == DescriptorKind::Page);
    CHECK(page.descriptor.output_address == 0x90001000ULL);
    CHECK(page.descriptor.read_only);
    CHECK(page.descriptor.user_access);
    CHECK(page.descriptor.pxn);
    CHECK(!page.descriptor.uxn);
    CHECK(page.descriptor.af);
    CHECK(page.descriptor.contiguous);
    CHECK(page.descriptor.not_global);
    CHECK(page.descriptor.attr_index == 5U);
    CHECK(page.descriptor.shareability == 2U);

    const Stage1ParseResult table = parse_stage1(
        stage1_table_desc(0x80001000ULL, 2U, true, true), Level::L0);
    CHECK(table.ok());
    CHECK(table.descriptor.kind == DescriptorKind::Table);
    CHECK(table.descriptor.ap_table == 2U);
    CHECK(table.descriptor.uxn_table);
    CHECK(table.descriptor.pxn_table);
    CHECK(table.descriptor.xn_table == 3U);

    const std::uint64_t s2_leaf =
        stage2_page_desc(0x90002000ULL, 3U, 2U, 0xAU, true, true);
    const Stage2ParseResult s2_page = parse_stage2(s2_leaf, Level::L3);
    CHECK(s2_page.ok());
    CHECK(s2_page.descriptor.kind == DescriptorKind::Page);
    CHECK(s2_page.descriptor.output_address == 0x90002000ULL);
    CHECK(s2_page.descriptor.s2ap == 3U);
    CHECK(s2_page.descriptor.mem_attr == 0xAU);
    CHECK(s2_page.descriptor.s2_read_allowed());
    CHECK(s2_page.descriptor.s2_write_allowed());
    CHECK(!s2_page.descriptor.el1_execute_allowed());
    CHECK(s2_page.descriptor.el0_execute_allowed());
    CHECK(s2_page.descriptor.af);
    CHECK(s2_page.descriptor.contiguous);

    const Stage2ParseResult s2_table =
        parse_stage2(stage2_table_desc(0xC0001000ULL, 3U), Level::L2);
    CHECK(s2_table.ok());
    CHECK(s2_table.descriptor.kind == DescriptorKind::Table);
    CHECK(s2_table.descriptor.xn_table == 3U);
    return true;
}

bool test_compliant_nested_translation() {
    using namespace vmsa;

    Fixture fixture;
    install_stage1_compliant_path(
        fixture.stage1,
        stage1_page_desc(0x0ULL, false, true, true, true));
    install_stage2_page_path(
        fixture.stage2,
        0U,
        stage2_page_desc(0x90000000ULL, 3U, 3U, 0U));

    const NestedWalkResult walk = fixture.auditor.walk(0x0ULL);
    CHECK(walk.valid());
    CHECK(walk.stage1.valid());
    CHECK(walk.stage2.valid());
    CHECK(walk.stage1.intermediate_physical_address == 0x0ULL);
    CHECK(walk.stage2.physical_address == 0x90000000ULL);
    CHECK(walk.stage1.user_accessible);
    CHECK(walk.stage1.pxn);
    CHECK(walk.access.el0_read);
    CHECK(walk.access.el0_write);
    CHECK(!walk.access.el0_execute);
    CHECK(!walk.access.el1_execute);
    CHECK(fixture.auditor.audit_address(0x0ULL).clean());
    CHECK(fixture.auditor.audit_tables().clean());
    return true;
}

bool test_hierarchical_restrictions_and_intersection() {
    using namespace vmsa;

    Fixture fixture;
    fixture.stage1.table(0U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(1U));
    fixture.stage1.table(1U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(2U));
    fixture.stage1.table(2U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(3U),
                          0x3U,
                          false,
                          false);
    fixture.stage1.table(3U)[1U] =
        stage1_page_desc(0x2000ULL, false, true, false, false);

    fixture.stage2.table(0U)[0U] =
        stage2_table_desc(fixture.stage2.table_base(1U));
    fixture.stage2.table(1U)[0U] =
        stage2_table_desc(fixture.stage2.table_base(2U));
    fixture.stage2.table(2U)[0U] =
        stage2_table_desc(fixture.stage2.table_base(3U),
                          0x2U);
    fixture.stage2.table(3U)[2U] =
        stage2_page_desc(0x90002000ULL, 1U, 0U, 0U);

    const NestedWalkResult walk = fixture.auditor.walk(0x1000ULL);
    CHECK(walk.valid());
    CHECK(walk.stage1.read_only);
    CHECK(!walk.stage1.access.el1_write);
    CHECK(!walk.stage1.user_accessible);
    CHECK(!walk.stage1.access.el0_read);
    CHECK(walk.stage1.access.el1_execute);
    CHECK(!walk.stage2.access.el1_execute);
    CHECK(walk.stage2.access.el0_execute);
    CHECK(walk.access.el0_read == false);
    CHECK(walk.access.el0_write == false);
    CHECK(walk.access.el1_write == false);
    CHECK(walk.access.el1_execute == false);
    CHECK(fixture.auditor.audit_address(0x1000ULL).clean());
    return true;
}

bool test_stage2_permission_intersection() {
    using namespace vmsa;

    Fixture fixture;
    install_stage1_compliant_path(
        fixture.stage1,
        stage1_page_desc(0x0ULL, false, true, true, true));
    install_stage2_page_path(
        fixture.stage2,
        0U,
        stage2_page_desc(0x90000000ULL, 1U, 3U, 0U));

    const NestedWalkResult walk = fixture.auditor.walk(0x0ULL);
    CHECK(walk.valid());
    CHECK(walk.stage1.access.el0_read);
    CHECK(walk.stage1.access.el0_write);
    CHECK(walk.stage2.access.read);
    CHECK(!walk.stage2.access.write);
    CHECK(walk.access.el0_read);
    CHECK(!walk.access.el0_write);
    CHECK(fixture.auditor.audit_address(0x0ULL).clean());
    return true;
}

bool test_ret2usr_detection() {
    using namespace vmsa;

    Fixture fixture;
    install_stage1_compliant_path(
        fixture.stage1,
        stage1_page_desc(0x0ULL, true, true, false, true));
    install_stage2_page_path(
        fixture.stage2,
        0U,
        stage2_page_desc(0x90000000ULL, 1U, 3U, 0U));

    const AuditReport address_report = fixture.auditor.audit_address(0x0ULL);
    CHECK(address_report.contains(ViolationCode::Ret2Usr));
    CHECK(!address_report.contains(ViolationCode::WriteExecute));
    CHECK(fixture.auditor.audit_stage1_tables().contains(ViolationCode::Ret2Usr));
    return true;
}

bool test_write_execute_detection() {
    using namespace vmsa;

    Fixture fixture;
    install_stage1_compliant_path(
        fixture.stage1,
        stage1_page_desc(0x0ULL, false, true, true, false));
    install_stage2_page_path(
        fixture.stage2,
        0U,
        stage2_page_desc(0x90000000ULL, 3U, 0U, 0U));

    const AuditReport report = fixture.auditor.audit_address(0x0ULL);
    CHECK(report.contains(ViolationCode::WriteExecute));
    CHECK(!report.contains(ViolationCode::Ret2Usr));
    CHECK(fixture.auditor.audit().contains(ViolationCode::WriteExecute));
    return true;
}

bool test_contiguous_l3_contract() {
    using namespace vmsa;

    Fixture compliant;
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const std::uint64_t output =
            0x90000000ULL + static_cast<std::uint64_t>(i) * kPageSize;
        compliant.stage1.table(3U)[i] =
            stage1_page_desc(output, true, false, true, true, true, true);
    }
    compliant.stage1.table(0U)[0U] =
        stage1_table_desc(compliant.stage1.table_base(1U));
    compliant.stage1.table(1U)[0U] =
        stage1_table_desc(compliant.stage1.table_base(2U));
    compliant.stage1.table(2U)[0U] =
        stage1_table_desc(compliant.stage1.table_base(3U));
    CHECK(compliant.auditor.audit_stage1_tables().clean());
    return true;
}

bool test_contiguous_l3_mismatch() {
    using namespace vmsa;

    Fixture fixture;
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const std::uint64_t output =
            0x90000000ULL + static_cast<std::uint64_t>(i) * kPageSize;
        const bool uxn = i != 7U;
        fixture.stage1.table(3U)[i] =
            stage1_page_desc(output, true, false, true, uxn, true, true);
    }
    fixture.stage1.table(0U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(1U));
    fixture.stage1.table(1U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(2U));
    fixture.stage1.table(2U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(3U));

    const AuditReport report = fixture.auditor.audit_stage1_tables();
    CHECK(report.contains(ViolationCode::ContiguousAttributeMismatch));
    CHECK(!report.contains(ViolationCode::ContiguousGroupIncomplete));
    return true;
}

bool test_contiguous_incomplete_group() {
    using namespace vmsa;

    Fixture fixture;
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        if (i == 15U) {
            continue;
        }
        const std::uint64_t output =
            0x90000000ULL + static_cast<std::uint64_t>(i) * kPageSize;
        fixture.stage1.table(3U)[i] =
            stage1_page_desc(output, true, false, true, true, true, true);
    }
    fixture.stage1.table(0U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(1U));
    fixture.stage1.table(1U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(2U));
    fixture.stage1.table(2U)[0U] =
        stage1_table_desc(fixture.stage1.table_base(3U));

    const AuditReport report = fixture.auditor.audit_stage1_tables();
    CHECK(report.contains(ViolationCode::ContiguousGroupIncomplete));
    return true;
}

bool test_contiguous_l2_contract() {
    using namespace vmsa;

    Fixture compliant;
    compliant.stage1.table(0U)[0U] =
        stage1_table_desc(compliant.stage1.table_base(1U));
    compliant.stage1.table(1U)[0U] =
        stage1_table_desc(compliant.stage1.table_base(2U));
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const std::uint64_t output =
            0x80000000ULL + static_cast<std::uint64_t>(i) * (2ULL * 1024ULL * 1024ULL);
        compliant.stage1.table(2U)[i] =
            stage1_block_desc(output, true, false, true, true, true);
    }
    CHECK(compliant.auditor.audit_stage1_tables().clean());

    Fixture broken;
    broken.stage1.table(0U)[0U] =
        stage1_table_desc(broken.stage1.table_base(1U));
    broken.stage1.table(1U)[0U] =
        stage1_table_desc(broken.stage1.table_base(2U));
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const std::uint64_t output =
            0x80000000ULL + static_cast<std::uint64_t>(i) * (2ULL * 1024ULL * 1024ULL);
        const bool read_only = i != 9U;
        broken.stage1.table(2U)[i] =
            stage1_block_desc(output, read_only, false, true, true, true);
    }
    const AuditReport report = broken.auditor.audit_stage1_tables();
    CHECK(report.contains(ViolationCode::ContiguousAttributeMismatch));
    return true;
}

bool test_stage2_protected_ranges() {
    using namespace vmsa;

    Fixture fixture;
    fixture.stage2.table(0U)[0U] =
        stage2_table_desc(fixture.stage2.table_base(1U));
    fixture.stage2.table(1U)[0U] =
        stage2_table_desc(fixture.stage2.table_base(2U));
    fixture.stage2.table(2U)[0U] =
        stage2_table_desc(fixture.stage2.table_base(3U));
    fixture.stage2.table(2U)[1U] =
        stage2_block_desc(0x60000000ULL, 3U, 3U, 0U);
    fixture.stage2.table(3U)[0U] =
        stage2_page_desc(0x40000000ULL, 3U, 3U, 0U);
    fixture.stage2.table(3U)[1U] =
        stage2_page_desc(0x50000000ULL, 3U, 3U, 0U);

    const ProtectedRange ranges[] = {
        ProtectedRange{0x40000000ULL, kPageSize, ProtectedKind::Mmio},
        ProtectedRange{0x50000000ULL, kPageSize, ProtectedKind::HostReserved},
        ProtectedRange{0x60080000ULL, kPageSize, ProtectedKind::Mmio},
    };
    AuditPolicy policy{};
    policy.protected_ranges = ranges;
    policy.protected_range_count = sizeof(ranges) / sizeof(ranges[0]);

    Auditor auditor(AddressSpace{fixture.stage1.view(0U),
                                 fixture.stage1_arena.resolver()},
                    AddressSpace{fixture.stage2.view(0U),
                                 fixture.stage2_arena.resolver()},
                    policy);
    const AuditReport report = auditor.audit_stage2_tables();
    CHECK(report.contains(ViolationCode::ProtectedMemoryExposure));
    CHECK(count_code(report, ViolationCode::ProtectedMemoryExposure) >= 3U);
    return true;
}

bool test_illegal_descriptor_fails_closed() {
    using namespace vmsa;

    Fixture fixture;
    fixture.stage1.table(0U)[0U] = 0x40000000ULL | kDescriptorTypeBlock;
    const AuditReport report = fixture.auditor.audit_stage1_tables();
    CHECK(report.contains(ViolationCode::IllegalDescriptorLevel));
    return true;
}

} // namespace

namespace {

using TestFunction = bool (*)();

struct TestCase {
    const char* name;
    TestFunction function;
};

} // namespace

int main() {
    const TestCase tests[] = {
        {"descriptor_parsing", test_descriptor_parsing},
        {"compliant_nested_translation", test_compliant_nested_translation},
        {"hierarchical_restrictions", test_hierarchical_restrictions_and_intersection},
        {"stage2_permission_intersection", test_stage2_permission_intersection},
        {"ret2usr_detection", test_ret2usr_detection},
        {"write_execute_detection", test_write_execute_detection},
        {"contiguous_l3_contract", test_contiguous_l3_contract},
        {"contiguous_l3_mismatch", test_contiguous_l3_mismatch},
        {"contiguous_incomplete_group", test_contiguous_incomplete_group},
        {"contiguous_l2_contract", test_contiguous_l2_contract},
        {"stage2_protected_ranges", test_stage2_protected_ranges},
        {"illegal_descriptor_fails_closed", test_illegal_descriptor_fails_closed},
    };

    std::size_t failures = 0U;
    for (const TestCase& test : tests) {
        const bool passed = test.function();
        if (passed) {
            std::cout << "[PASS] " << test.name << '\n';
        } else {
            std::cout << "[FAIL] " << test.name << '\n';
            ++failures;
        }
    }

    if (failures != 0U) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    return 0;
}
