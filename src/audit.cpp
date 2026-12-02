#include "vmsa/audit.hpp"

#include <algorithm>
#include <vector>

namespace vmsa {
namespace {

constexpr std::uint64_t kEntryIndexMask = 0x1FFULL;
constexpr std::uint64_t kTableAddressAlignment = 0xFFFULL;

constexpr std::uint64_t kStage1AttributeMask =
    (0x7ULL << 2U) | (1ULL << 5U) | (0x3ULL << 6U) | (0x3ULL << 8U) |
    (1ULL << 10U) | (1ULL << 11U) | (1ULL << 51U) |
    (1ULL << 53U) | (1ULL << 54U);

constexpr std::uint64_t kStage2AttributeMask =
    (0xFULL << 2U) | (0x3ULL << 6U) | (0x3ULL << 8U) |
    (1ULL << 10U) | (0x3ULL << 53U);

constexpr std::uint8_t next_level_value(Level level) noexcept {
    return static_cast<std::uint8_t>(static_cast<std::uint8_t>(level) + 1U);
}

constexpr Level next_level(Level level) noexcept {
    return static_cast<Level>(next_level_value(level));
}

constexpr std::uint64_t index_shift(Level level) noexcept {
    return static_cast<std::uint64_t>(level_shift(level));
}

std::uint64_t descriptor_address(const TableView& table, std::size_t index) noexcept {
    return table.physical_base + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t);
}

bool stage1_misaligned(const Stage1Descriptor& descriptor) noexcept {
    if (descriptor.kind != DescriptorKind::Block) {
        return false;
    }
    const std::uint64_t alignment = level_size(descriptor.level) - 1U;
    return (descriptor.output_address & alignment) != 0U;
}

bool stage2_misaligned(const Stage2Descriptor& descriptor) noexcept {
    if (descriptor.kind != DescriptorKind::Block) {
        return false;
    }
    const std::uint64_t alignment = level_size(descriptor.level) - 1U;
    return (descriptor.output_address & alignment) != 0U;
}

struct EffectiveStage1 {
    AccessMatrix access{};
    bool user_accessible{false};
    bool read_only{false};
    bool pxn{false};
    bool uxn{false};
};

EffectiveStage1 effective_stage1(const Stage1Descriptor& descriptor,
                                 const Stage1Restrictions& restrictions) noexcept {
    EffectiveStage1 result{};
    result.read_only = descriptor.read_only || (restrictions.ap_table & 0x2U) != 0U;
    result.user_accessible =
        descriptor.user_access && (restrictions.ap_table & 0x1U) == 0U;
    result.pxn = descriptor.pxn || restrictions.pxn_table;
    result.uxn = descriptor.uxn || restrictions.uxn_table;

    result.access.el1_read = true;
    result.access.el1_write = !result.read_only;
    result.access.el1_execute = !result.pxn;
    result.access.el0_read = result.user_accessible;
    result.access.el0_write = result.user_accessible && !result.read_only;
    result.access.el0_execute = !result.uxn;
    return result;
}

Stage2Permissions effective_stage2(const Stage2Descriptor& descriptor,
                                   const Stage2Restrictions& restrictions) noexcept {
    Stage2Permissions result{};
    const std::uint8_t xn = static_cast<std::uint8_t>(descriptor.xn | restrictions.xn_table);
    result.read = descriptor.s2_read_allowed();
    result.write = descriptor.s2_write_allowed();
    result.el1_execute = (xn & 0x2U) == 0U;
    result.el0_execute = (xn & 0x1U) == 0U;
    return result;
}

AccessMatrix combine_access(const AccessMatrix& stage1,
                            const Stage2Permissions& stage2) noexcept {
    AccessMatrix result{};
    result.el1_read = stage1.el1_read && stage2.read;
    result.el1_write = stage1.el1_write && stage2.write;
    result.el1_execute = stage1.el1_execute && stage2.el1_execute;
    result.el0_read = stage1.el0_read && stage2.read;
    result.el0_write = stage1.el0_write && stage2.write;
    result.el0_execute = stage1.el0_execute && stage2.el0_execute;
    return result;
}

bool has_write_execute(const AccessMatrix& access) noexcept {
    return access.writable() && access.executable();
}

bool ranges_overlap(std::uint64_t first_base,
                    std::uint64_t first_size,
                    std::uint64_t second_base,
                    std::uint64_t second_size) noexcept {
    if (first_size == 0U || second_size == 0U) {
        return false;
    }
    if (first_base < second_base) {
        return first_size > (second_base - first_base);
    }
    return second_size > (first_base - second_base);
}

ViolationCode violation_code(DescriptorError error) noexcept {
    switch (error) {
    case DescriptorError::None:
        return ViolationCode::TableUnavailable;
    case DescriptorError::ReservedType:
        return ViolationCode::ReservedDescriptor;
    case DescriptorError::BlockAtUnsupportedLevel:
    case DescriptorError::TableAtUnsupportedLevel:
        return ViolationCode::IllegalDescriptorLevel;
    case DescriptorError::MisalignedOutputAddress:
        return ViolationCode::MisalignedOutputAddress;
    }
    return ViolationCode::TableUnavailable;
}

void add_report(AuditReport& report,
                ViolationCode code,
                AuditLayer layer,
                Level level,
                std::uint64_t descriptor_addr,
                std::uint64_t input,
                std::uint64_t output,
                std::uint64_t descriptor) noexcept {
    Violation violation{};
    violation.code = code;
    violation.layer = layer;
    violation.level = level;
    violation.descriptor_address = descriptor_addr;
    violation.input_address = input;
    violation.output_address = output;
    violation.descriptor = descriptor;
    report.add(violation);
}

void audit_stage1_group(TableView table,
                        Level level,
                        std::size_t group_start,
                        AuditReport& report) noexcept {
    if (!table.valid() || (level != Level::L2 && level != Level::L3)) {
        return;
    }
    if (group_start + kContiguousEntries > kTableEntries) {
        return;
    }

    const DescriptorKind expected_kind =
        level == Level::L2 ? DescriptorKind::Block : DescriptorKind::Page;
    bool any_contiguous = false;
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const Stage1ParseResult parsed =
            parse_stage1(table.entries[group_start + i], level);
        if (parsed.descriptor.contiguous) {
            any_contiguous = true;
        }
    }
    if (!any_contiguous) {
        return;
    }

    const std::uint64_t entry_size = level_size(level);
    const std::uint64_t group_size = entry_size * kContiguousEntries;
    const std::uint64_t group_descriptor_address =
        descriptor_address(table, group_start);

    bool incomplete = false;
    bool misaligned = false;
    bool non_sequential = false;
    bool attribute_mismatch = false;
    bool have_first = false;
    std::size_t first_index = 0U;
    Stage1Descriptor first{};
    std::uint64_t first_signature = 0U;

    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const Stage1ParseResult parsed =
            parse_stage1(table.entries[group_start + i], level);
        if (!parsed.ok() || parsed.descriptor.kind != expected_kind) {
            incomplete = true;
            continue;
        }

        const Stage1Descriptor& descriptor = parsed.descriptor;
        if (!have_first) {
            have_first = true;
            first = descriptor;
            first_index = i;
            first_signature = descriptor.raw & kStage1AttributeMask;
            misaligned = (descriptor.output_address % group_size) != 0U;
            continue;
        }

        const std::uint64_t index_delta =
            static_cast<std::uint64_t>(i - first_index);
        const std::uint64_t expected_address =
            first.output_address + index_delta * entry_size;
        if (descriptor.output_address != expected_address) {
            non_sequential = true;
        }
        if ((descriptor.raw & kStage1AttributeMask) != first_signature) {
            attribute_mismatch = true;
        }
    }

    if (!have_first) {
        incomplete = true;
    }
    if (incomplete) {
        add_report(report,
                   ViolationCode::ContiguousGroupIncomplete,
                   AuditLayer::Stage1,
                   level,
                   group_descriptor_address,
                   0U,
                   have_first ? first.output_address : 0U,
                   have_first ? first.raw : table.entries[group_start]);
    }
    if (misaligned) {
        add_report(report,
                   ViolationCode::ContiguousGroupMisaligned,
                   AuditLayer::Stage1,
                   level,
                   group_descriptor_address,
                   0U,
                   first.output_address,
                   first.raw);
    }
    if (non_sequential) {
        add_report(report,
                   ViolationCode::ContiguousAddressNotSequential,
                   AuditLayer::Stage1,
                   level,
                   group_descriptor_address,
                   0U,
                   first.output_address,
                   first.raw);
    }
    if (attribute_mismatch) {
        add_report(report,
                   ViolationCode::ContiguousAttributeMismatch,
                   AuditLayer::Stage1,
                   level,
                   group_descriptor_address,
                   0U,
                   first.output_address,
                   first.raw);
    }
}

void audit_stage2_group(TableView table,
                        Level level,
                        std::size_t group_start,
                        AuditReport& report) noexcept {
    if (!table.valid() || (level != Level::L2 && level != Level::L3)) {
        return;
    }
    if (group_start + kContiguousEntries > kTableEntries) {
        return;
    }

    const DescriptorKind expected_kind =
        level == Level::L2 ? DescriptorKind::Block : DescriptorKind::Page;
    bool any_contiguous = false;
    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const Stage2ParseResult parsed =
            parse_stage2(table.entries[group_start + i], level);
        if (parsed.descriptor.contiguous) {
            any_contiguous = true;
        }
    }
    if (!any_contiguous) {
        return;
    }

    const std::uint64_t entry_size = level_size(level);
    const std::uint64_t group_size = entry_size * kContiguousEntries;
    const std::uint64_t group_descriptor_address =
        descriptor_address(table, group_start);

    bool incomplete = false;
    bool misaligned = false;
    bool non_sequential = false;
    bool attribute_mismatch = false;
    bool have_first = false;
    std::size_t first_index = 0U;
    Stage2Descriptor first{};
    std::uint64_t first_signature = 0U;

    for (std::size_t i = 0U; i < kContiguousEntries; ++i) {
        const Stage2ParseResult parsed =
            parse_stage2(table.entries[group_start + i], level);
        if (!parsed.ok() || parsed.descriptor.kind != expected_kind) {
            incomplete = true;
            continue;
        }

        const Stage2Descriptor& descriptor = parsed.descriptor;
        if (!have_first) {
            have_first = true;
            first = descriptor;
            first_index = i;
            first_signature = descriptor.raw & kStage2AttributeMask;
            misaligned = (descriptor.output_address % group_size) != 0U;
            continue;
        }

        const std::uint64_t index_delta =
            static_cast<std::uint64_t>(i - first_index);
        const std::uint64_t expected_address =
            first.output_address + index_delta * entry_size;
        if (descriptor.output_address != expected_address) {
            non_sequential = true;
        }
        if ((descriptor.raw & kStage2AttributeMask) != first_signature) {
            attribute_mismatch = true;
        }
    }

    if (!have_first) {
        incomplete = true;
    }
    if (incomplete) {
        add_report(report,
                   ViolationCode::ContiguousGroupIncomplete,
                   AuditLayer::Stage2,
                   level,
                   group_descriptor_address,
                   0U,
                   have_first ? first.output_address : 0U,
                   have_first ? first.raw : table.entries[group_start]);
    }
    if (misaligned) {
        add_report(report,
                   ViolationCode::ContiguousGroupMisaligned,
                   AuditLayer::Stage2,
                   level,
                   group_descriptor_address,
                   0U,
                   first.output_address,
                   first.raw);
    }
    if (non_sequential) {
        add_report(report,
                   ViolationCode::ContiguousAddressNotSequential,
                   AuditLayer::Stage2,
                   level,
                   group_descriptor_address,
                   0U,
                   first.output_address,
                   first.raw);
    }
    if (attribute_mismatch) {
        add_report(report,
                   ViolationCode::ContiguousAttributeMismatch,
                   AuditLayer::Stage2,
                   level,
                   group_descriptor_address,
                   0U,
                   first.output_address,
                   first.raw);
    }
}

void audit_stage1_table(TableView table,
                        Level level,
                        const AddressSpace& space,
                        const AuditPolicy& policy,
                        Stage1Restrictions inherited,
                        AuditReport& report) noexcept {
    if (!table.valid()) {
        add_report(report,
                   ViolationCode::TableUnavailable,
                   AuditLayer::Stage1,
                   level,
                   table.physical_base,
                   0U,
                   0U,
                   0U);
        return;
    }

    if (level == Level::L2 || level == Level::L3) {
        for (std::size_t group = 0U; group < kTableEntries;
             group += kContiguousEntries) {
            audit_stage1_group(table, level, group, report);
        }
    }

    for (std::size_t i = 0U; i < kTableEntries; ++i) {
        const std::uint64_t raw = table.entries[i];
        const std::uint64_t address = descriptor_address(table, i);
        const Stage1ParseResult parsed = parse_stage1(raw, level);
        if (!parsed.ok()) {
            add_report(report,
                       violation_code(parsed.error),
                       AuditLayer::Stage1,
                       level,
                       address,
                       0U,
                       parsed.descriptor.output_address,
                       raw);
            continue;
        }

        const Stage1Descriptor& descriptor = parsed.descriptor;
        if (descriptor.kind == DescriptorKind::Invalid) {
            continue;
        }
        if (descriptor.kind == DescriptorKind::Table) {
            if (descriptor.contiguous) {
                add_report(report,
                           ViolationCode::ContiguousUnsupportedLevel,
                           AuditLayer::Stage1,
                           level,
                           address,
                           0U,
                           descriptor.output_address,
                           raw);
            }

            Stage1Restrictions restrictions = inherited;
            restrictions.ap_table = static_cast<std::uint8_t>(
                restrictions.ap_table | descriptor.ap_table);
            restrictions.uxn_table = restrictions.uxn_table || descriptor.uxn_table;
            restrictions.pxn_table = restrictions.pxn_table || descriptor.pxn_table;

            TableView next{};
            if (!space.resolver.resolve(descriptor.output_address, next) ||
                !next.valid()) {
                add_report(report,
                           ViolationCode::TableUnavailable,
                           AuditLayer::Stage1,
                           level,
                           address,
                           0U,
                           descriptor.output_address,
                           raw);
                continue;
            }
            audit_stage1_table(next,
                               next_level(level),
                               space,
                               policy,
                               restrictions,
                               report);
            continue;
        }

        if (descriptor.kind != DescriptorKind::Block &&
            descriptor.kind != DescriptorKind::Page) {
            continue;
        }
        if (descriptor.contiguous && level != Level::L2 && level != Level::L3) {
            add_report(report,
                       ViolationCode::ContiguousUnsupportedLevel,
                       AuditLayer::Stage1,
                       level,
                       address,
                       0U,
                       descriptor.output_address,
                       raw);
        }

        const EffectiveStage1 effective = effective_stage1(descriptor, inherited);
        if (policy.enforce_ret2usr && effective.user_accessible && !effective.pxn) {
            add_report(report,
                       ViolationCode::Ret2Usr,
                       AuditLayer::Stage1,
                       level,
                       address,
                       0U,
                       descriptor.output_address,
                       raw);
        }
        if (policy.enforce_wx && has_write_execute(effective.access)) {
            add_report(report,
                       ViolationCode::WriteExecute,
                       AuditLayer::Stage1,
                       level,
                       address,
                       0U,
                       descriptor.output_address,
                       raw);
        }
    }
}

void audit_stage2_table(TableView table,
                        Level level,
                        const AddressSpace& space,
                        const AuditPolicy& policy,
                        Stage2Restrictions inherited,
                        AuditReport& report) noexcept {
    if (!table.valid()) {
        add_report(report,
                   ViolationCode::TableUnavailable,
                   AuditLayer::Stage2,
                   level,
                   table.physical_base,
                   0U,
                   0U,
                   0U);
        return;
    }

    if (level == Level::L2 || level == Level::L3) {
        for (std::size_t group = 0U; group < kTableEntries;
             group += kContiguousEntries) {
            audit_stage2_group(table, level, group, report);
        }
    }

    for (std::size_t i = 0U; i < kTableEntries; ++i) {
        const std::uint64_t raw = table.entries[i];
        const std::uint64_t address = descriptor_address(table, i);
        const Stage2ParseResult parsed = parse_stage2(raw, level);
        if (!parsed.ok()) {
            add_report(report,
                       violation_code(parsed.error),
                       AuditLayer::Stage2,
                       level,
                       address,
                       0U,
                       parsed.descriptor.output_address,
                       raw);
            continue;
        }

        const Stage2Descriptor& descriptor = parsed.descriptor;
        if (descriptor.kind == DescriptorKind::Invalid) {
            continue;
        }
        if (descriptor.kind == DescriptorKind::Table) {
            if (descriptor.contiguous) {
                add_report(report,
                           ViolationCode::ContiguousUnsupportedLevel,
                           AuditLayer::Stage2,
                           level,
                           address,
                           0U,
                           descriptor.output_address,
                           raw);
            }

            Stage2Restrictions restrictions = inherited;
            restrictions.xn_table = static_cast<std::uint8_t>(
                restrictions.xn_table | descriptor.xn_table);

            TableView next{};
            if (!space.resolver.resolve(descriptor.output_address, next) ||
                !next.valid()) {
                add_report(report,
                           ViolationCode::TableUnavailable,
                           AuditLayer::Stage2,
                           level,
                           address,
                           0U,
                           descriptor.output_address,
                           raw);
                continue;
            }
            audit_stage2_table(next,
                               next_level(level),
                               space,
                               policy,
                               restrictions,
                               report);
            continue;
        }

        if (descriptor.kind != DescriptorKind::Block &&
            descriptor.kind != DescriptorKind::Page) {
            continue;
        }
        if (descriptor.contiguous && level != Level::L2 && level != Level::L3) {
            add_report(report,
                       ViolationCode::ContiguousUnsupportedLevel,
                       AuditLayer::Stage2,
                       level,
                       address,
                       0U,
                       descriptor.output_address,
                       raw);
        }

        const std::uint64_t leaf_size = level_size(level);
        for (std::size_t range_index = 0U;
             range_index < policy.protected_range_count;
             ++range_index) {
            if (policy.protected_ranges == nullptr) {
                break;
            }
            const ProtectedRange& range = policy.protected_ranges[range_index];
            if (ranges_overlap(descriptor.output_address,
                               leaf_size,
                               range.base,
                               range.size)) {
                add_report(report,
                           ViolationCode::ProtectedMemoryExposure,
                           AuditLayer::Stage2,
                           level,
                           address,
                           0U,
                           descriptor.output_address,
                           raw);
            }
        }
    }
}

void audit_stage1_group_at(TableView table,
                           Level level,
                           std::size_t leaf_index,
                           AuditReport& report) noexcept {
    if (!table.valid() || (level != Level::L2 && level != Level::L3)) {
        return;
    }
    const std::size_t group_start =
        (leaf_index / kContiguousEntries) * kContiguousEntries;
    audit_stage1_group(table, level, group_start, report);
}

void audit_stage2_group_at(TableView table,
                           Level level,
                           std::size_t leaf_index,
                           AuditReport& report) noexcept {
    if (!table.valid() || (level != Level::L2 && level != Level::L3)) {
        return;
    }
    const std::size_t group_start =
        (leaf_index / kContiguousEntries) * kContiguousEntries;
    audit_stage2_group(table, level, group_start, report);
}

struct Stage1Leaf {
    std::uint64_t va_base{0U};
    std::uint64_t ipa_base{0U};
    std::uint64_t size{0U};
    std::uint64_t descriptor_address{0U};
    Level level{Level::L3};
    AccessMatrix access{};
};

struct Stage2Leaf {
    std::uint64_t ipa_base{0U};
    std::uint64_t pa_base{0U};
    std::uint64_t size{0U};
    std::uint64_t descriptor_address{0U};
    Level level{Level::L3};
    Stage2Permissions access{};
};

void collect_stage1_leaves(TableView table,
                           Level level,
                           const AddressSpace& space,
                           Stage1Restrictions inherited,
                           std::uint64_t va_prefix,
                           std::vector<Stage1Leaf>& leaves) {
    if (!table.valid()) {
        return;
    }
    const std::uint64_t shift = index_shift(level);
    for (std::size_t i = 0U; i < kTableEntries; ++i) {
        const std::uint64_t raw = table.entries[i];
        const Stage1ParseResult parsed = parse_stage1(raw, level);
        if (!parsed.ok()) {
            continue;
        }
        const Stage1Descriptor& descriptor = parsed.descriptor;
        if (descriptor.kind == DescriptorKind::Invalid) {
            continue;
        }
        const std::uint64_t entry_prefix =
            va_prefix | (static_cast<std::uint64_t>(i) << shift);
        if (descriptor.kind == DescriptorKind::Table) {
            Stage1Restrictions restrictions = inherited;
            restrictions.ap_table = static_cast<std::uint8_t>(
                restrictions.ap_table | descriptor.ap_table);
            restrictions.uxn_table = restrictions.uxn_table || descriptor.uxn_table;
            restrictions.pxn_table = restrictions.pxn_table || descriptor.pxn_table;

            TableView next{};
            if (!space.resolver.resolve(descriptor.output_address, next) ||
                !next.valid()) {
                continue;
            }
            collect_stage1_leaves(next,
                                  next_level(level),
                                  space,
                                  restrictions,
                                  entry_prefix,
                                  leaves);
            continue;
        }
        if (descriptor.kind != DescriptorKind::Block &&
            descriptor.kind != DescriptorKind::Page) {
            continue;
        }

        Stage1Leaf leaf{};
        leaf.va_base = entry_prefix;
        leaf.ipa_base = descriptor.output_address;
        leaf.size = level_size(level);
        leaf.descriptor_address = descriptor_address(table, i);
        leaf.level = level;
        leaf.access = effective_stage1(descriptor, inherited).access;
        leaves.push_back(leaf);
    }
}

void collect_stage2_leaves(TableView table,
                           Level level,
                           const AddressSpace& space,
                           Stage2Restrictions inherited,
                           std::uint64_t ipa_prefix,
                           std::vector<Stage2Leaf>& leaves) {
    if (!table.valid()) {
        return;
    }
    const std::uint64_t shift = index_shift(level);
    for (std::size_t i = 0U; i < kTableEntries; ++i) {
        const std::uint64_t raw = table.entries[i];
        const Stage2ParseResult parsed = parse_stage2(raw, level);
        if (!parsed.ok()) {
            continue;
        }
        const Stage2Descriptor& descriptor = parsed.descriptor;
        if (descriptor.kind == DescriptorKind::Invalid) {
            continue;
        }
        const std::uint64_t entry_prefix =
            ipa_prefix | (static_cast<std::uint64_t>(i) << shift);
        if (descriptor.kind == DescriptorKind::Table) {
            Stage2Restrictions restrictions = inherited;
            restrictions.xn_table = static_cast<std::uint8_t>(
                restrictions.xn_table | descriptor.xn_table);

            TableView next{};
            if (!space.resolver.resolve(descriptor.output_address, next) ||
                !next.valid()) {
                continue;
            }
            collect_stage2_leaves(next,
                                  next_level(level),
                                  space,
                                  restrictions,
                                  entry_prefix,
                                  leaves);
            continue;
        }
        if (descriptor.kind != DescriptorKind::Block &&
            descriptor.kind != DescriptorKind::Page) {
            continue;
        }

        Stage2Leaf leaf{};
        leaf.ipa_base = entry_prefix;
        leaf.pa_base = descriptor.output_address;
        leaf.size = level_size(level);
        leaf.descriptor_address = descriptor_address(table, i);
        leaf.level = level;
        leaf.access = effective_stage2(descriptor, inherited);
        leaves.push_back(leaf);
    }
}

void audit_nested_pairs(const AddressSpace& stage1_space,
                        const AddressSpace& stage2_space,
                        const AuditPolicy& policy,
                        AuditReport& report) {
    if (!policy.enforce_wx) {
        return;
    }

    std::vector<Stage1Leaf> stage1_leaves;
    std::vector<Stage2Leaf> stage2_leaves;
    collect_stage1_leaves(stage1_space.root,
                          Level::L0,
                          stage1_space,
                          Stage1Restrictions{},
                          0U,
                          stage1_leaves);
    collect_stage2_leaves(stage2_space.root,
                          Level::L0,
                          stage2_space,
                          Stage2Restrictions{},
                          0U,
                          stage2_leaves);

    std::sort(stage2_leaves.begin(),
              stage2_leaves.end(),
              [](const Stage2Leaf& left, const Stage2Leaf& right) noexcept {
                  return left.ipa_base < right.ipa_base;
              });

    for (const Stage1Leaf& stage1 : stage1_leaves) {
        const std::uint64_t stage1_end = stage1.ipa_base + stage1.size;
        auto iterator = std::lower_bound(
            stage2_leaves.begin(),
            stage2_leaves.end(),
            stage1.ipa_base,
            [](const Stage2Leaf& leaf, std::uint64_t ipa) noexcept {
                return leaf.ipa_base + leaf.size <= ipa;
            });

        while (iterator != stage2_leaves.end() &&
               iterator->ipa_base < stage1_end) {
            const Stage2Leaf& stage2 = *iterator;
            const std::uint64_t stage2_end = stage2.ipa_base + stage2.size;
            if (stage2_end > stage1.ipa_base) {
                const std::uint64_t overlap_start =
                    std::max(stage1.ipa_base, stage2.ipa_base);
                const std::uint64_t overlap_end =
                    std::min(stage1_end, stage2_end);
                if (overlap_start < overlap_end) {
                    const AccessMatrix combined =
                        combine_access(stage1.access, stage2.access);
                    if (has_write_execute(combined)) {
                        const std::uint64_t ipa_delta =
                            overlap_start - stage1.ipa_base;
                        const std::uint64_t pa_delta =
                            overlap_start - stage2.ipa_base;
                        add_report(report,
                                   ViolationCode::WriteExecute,
                                   AuditLayer::Nested,
                                   stage1.level,
                                   stage1.descriptor_address,
                                   stage1.va_base + ipa_delta,
                                   stage2.pa_base + pa_delta,
                                   0U);
                    }
                }
            }
            ++iterator;
        }
    }
}

} // namespace

Stage1ParseResult parse_stage1(std::uint64_t raw, Level level) noexcept {
    Stage1ParseResult result{};
    Stage1Descriptor& descriptor = result.descriptor;
    descriptor.raw = raw;
    descriptor.level = level;
    descriptor.output_address = raw & kDescriptorOaMask;
    descriptor.attr_index = static_cast<std::uint8_t>((raw >> 2U) & 0x7U);
    descriptor.read_only = (raw & (1ULL << 7U)) != 0U;
    descriptor.user_access = (raw & (1ULL << 6U)) != 0U;
    descriptor.shareability = static_cast<std::uint8_t>((raw >> 8U) & 0x3U);
    descriptor.af = (raw & (1ULL << 10U)) != 0U;
    descriptor.not_global = (raw & (1ULL << 11U)) != 0U;
    descriptor.contiguous = (raw & kContiguousBit) != 0U;
    descriptor.pxn = (raw & kPxnBit) != 0U;
    descriptor.uxn = (raw & kUxnBit) != 0U;
    descriptor.ap_table = static_cast<std::uint8_t>((raw >> 61U) & 0x3U);
    descriptor.xn_table = static_cast<std::uint8_t>((raw >> 59U) & 0x3U);
    descriptor.uxn_table = (raw & kUxnTableBit) != 0U;
    descriptor.pxn_table = (raw & kPxnTableBit) != 0U;
    descriptor.ns_table = (raw & (1ULL << 63U)) != 0U;

    const std::uint64_t type = raw & kDescriptorTypeMask;
    if (type == kDescriptorTypeInvalid) {
        descriptor.kind = DescriptorKind::Invalid;
        return result;
    }
    if (type == kDescriptorTypeReserved) {
        descriptor.kind = DescriptorKind::Reserved;
        result.error = DescriptorError::ReservedType;
        return result;
    }
    if (type == kDescriptorTypeBlock) {
        descriptor.kind = DescriptorKind::Block;
        if (level != Level::L1 && level != Level::L2) {
            result.error = DescriptorError::BlockAtUnsupportedLevel;
            return result;
        }
        if (stage1_misaligned(descriptor)) {
            result.error = DescriptorError::MisalignedOutputAddress;
        }
        return result;
    }

    if (level == Level::L3) {
        descriptor.kind = DescriptorKind::Page;
    } else {
        descriptor.kind = DescriptorKind::Table;
    }
    return result;
}

Stage2ParseResult parse_stage2(std::uint64_t raw, Level level) noexcept {
    Stage2ParseResult result{};
    Stage2Descriptor& descriptor = result.descriptor;
    descriptor.raw = raw;
    descriptor.level = level;
    descriptor.output_address = raw & kDescriptorOaMask;
    descriptor.mem_attr = static_cast<std::uint8_t>((raw >> 2U) & 0xFU);
    descriptor.s2ap = static_cast<std::uint8_t>((raw >> 6U) & 0x3U);
    descriptor.shareability = static_cast<std::uint8_t>((raw >> 8U) & 0x3U);
    descriptor.af = (raw & (1ULL << 10U)) != 0U;
    descriptor.contiguous = (raw & kContiguousBit) != 0U;
    descriptor.xn = static_cast<std::uint8_t>((raw >> 53U) & 0x3U);
    descriptor.xn_table = static_cast<std::uint8_t>((raw >> 59U) & 0x3U);

    const std::uint64_t type = raw & kDescriptorTypeMask;
    if (type == kDescriptorTypeInvalid) {
        descriptor.kind = DescriptorKind::Invalid;
        return result;
    }
    if (type == kDescriptorTypeReserved) {
        descriptor.kind = DescriptorKind::Reserved;
        result.error = DescriptorError::ReservedType;
        return result;
    }
    if (type == kDescriptorTypeBlock) {
        descriptor.kind = DescriptorKind::Block;
        if (level != Level::L1 && level != Level::L2) {
            result.error = DescriptorError::BlockAtUnsupportedLevel;
            return result;
        }
        if (stage2_misaligned(descriptor)) {
            result.error = DescriptorError::MisalignedOutputAddress;
        }
        return result;
    }

    if (level == Level::L3) {
        descriptor.kind = DescriptorKind::Page;
    } else {
        descriptor.kind = DescriptorKind::Table;
    }
    return result;
}

DescriptorArena::DescriptorArena(const std::uint64_t* words,
                                 std::size_t word_count,
                                 std::uint64_t physical_base) noexcept
    : words_(words), word_count_(word_count), physical_base_(physical_base) {}

bool DescriptorArena::resolve(std::uint64_t table_base,
                              TableView& out) const noexcept {
    out = TableView{};
    if (words_ == nullptr || (physical_base_ & kTableAddressAlignment) != 0U) {
        return false;
    }
    if (table_base < physical_base_) {
        return false;
    }
    const std::uint64_t offset = table_base - physical_base_;
    if ((offset & kTableAddressAlignment) != 0U) {
        return false;
    }
    const std::uint64_t table_index = offset / kPageSize;
    if (table_index > (static_cast<std::uint64_t>(word_count_) / kTableEntries)) {
        return false;
    }
    const std::size_t first_word =
        static_cast<std::size_t>(table_index) * kTableEntries;
    if (first_word > word_count_ || (word_count_ - first_word) < kTableEntries) {
        return false;
    }

    out.entries = words_ + first_word;
    out.count = kTableEntries;
    out.physical_base = table_base;
    return true;
}

bool DescriptorArena::lookup(void* context,
                             std::uint64_t table_base,
                             TableView& out) noexcept {
    if (context == nullptr) {
        return false;
    }
    const DescriptorArena* arena = static_cast<const DescriptorArena*>(context);
    return arena->resolve(table_base, out);
}

TableResolver DescriptorArena::resolver() const noexcept {
    TableResolver resolver{};
    resolver.context = const_cast<DescriptorArena*>(this);
    resolver.lookup = &DescriptorArena::lookup;
    return resolver;
}

Auditor::Auditor(AddressSpace stage1,
                 AddressSpace stage2,
                 AuditPolicy policy) noexcept
    : stage1_(stage1), stage2_(stage2), policy_(policy) {}

Stage1WalkResult Auditor::walk_stage1(std::uint64_t virtual_address) const noexcept {
    Stage1WalkResult result{};
    result.virtual_address = virtual_address;
    result.leaf_level = Level::L0;

    TableView table = stage1_.root;
    Level level = Level::L0;
    Stage1Restrictions restrictions{};
    while (true) {
        if (!table.valid()) {
            result.status = WalkStatus::TableUnavailable;
            return result;
        }

        const std::uint64_t index_value =
            (virtual_address >> index_shift(level)) & kEntryIndexMask;
        const std::size_t index = static_cast<std::size_t>(index_value);
        const std::uint64_t raw = table.entries[index];
        const std::uint64_t address = descriptor_address(table, index);
        const Stage1ParseResult parsed = parse_stage1(raw, level);
        result.descriptor = raw;
        result.descriptor_address = address;
        result.leaf = parsed.descriptor;
        result.leaf_table = table;
        result.leaf_index = index;
        result.restrictions = restrictions;
        if (!parsed.ok()) {
            result.status = WalkStatus::MalformedDescriptor;
            result.descriptor_error = parsed.error;
            return result;
        }

        const Stage1Descriptor& descriptor = parsed.descriptor;
        if (descriptor.kind == DescriptorKind::Invalid) {
            result.status = WalkStatus::Unmapped;
            return result;
        }
        if (descriptor.kind == DescriptorKind::Table) {
            restrictions.ap_table = static_cast<std::uint8_t>(
                restrictions.ap_table | descriptor.ap_table);
            restrictions.uxn_table = restrictions.uxn_table || descriptor.uxn_table;
            restrictions.pxn_table = restrictions.pxn_table || descriptor.pxn_table;

            TableView next{};
            if (!stage1_.resolver.resolve(descriptor.output_address, next) ||
                !next.valid()) {
                result.status = WalkStatus::TableUnavailable;
                return result;
            }
            table = next;
            level = next_level(level);
            continue;
        }

        const std::uint64_t size = level_size(level);
        const std::uint64_t offset = virtual_address & (size - 1U);
        result.mapping_base = virtual_address & ~(size - 1U);
        result.mapping_size = size;
        result.intermediate_physical_address = descriptor.output_address | offset;
        result.leaf_level = level;
        result.restrictions = restrictions;

        const EffectiveStage1 effective = effective_stage1(descriptor, restrictions);
        result.access = effective.access;
        result.user_accessible = effective.user_accessible;
        result.read_only = effective.read_only;
        result.pxn = effective.pxn;
        result.uxn = effective.uxn;
        result.status = WalkStatus::Ok;
        return result;
    }
}

Stage2WalkResult Auditor::walk_stage2(
    std::uint64_t intermediate_physical_address) const noexcept {
    Stage2WalkResult result{};
    result.intermediate_physical_address = intermediate_physical_address;
    result.leaf_level = Level::L0;

    TableView table = stage2_.root;
    Level level = Level::L0;
    Stage2Restrictions restrictions{};
    while (true) {
        if (!table.valid()) {
            result.status = WalkStatus::TableUnavailable;
            return result;
        }

        const std::uint64_t index_value =
            (intermediate_physical_address >> index_shift(level)) & kEntryIndexMask;
        const std::size_t index = static_cast<std::size_t>(index_value);
        const std::uint64_t raw = table.entries[index];
        const std::uint64_t address = descriptor_address(table, index);
        const Stage2ParseResult parsed = parse_stage2(raw, level);
        result.descriptor = raw;
        result.descriptor_address = address;
        result.leaf = parsed.descriptor;
        result.leaf_table = table;
        result.leaf_index = index;
        result.restrictions = restrictions;
        if (!parsed.ok()) {
            result.status = WalkStatus::MalformedDescriptor;
            result.descriptor_error = parsed.error;
            return result;
        }

        const Stage2Descriptor& descriptor = parsed.descriptor;
        if (descriptor.kind == DescriptorKind::Invalid) {
            result.status = WalkStatus::Unmapped;
            return result;
        }
        if (descriptor.kind == DescriptorKind::Table) {
            restrictions.xn_table = static_cast<std::uint8_t>(
                restrictions.xn_table | descriptor.xn_table);

            TableView next{};
            if (!stage2_.resolver.resolve(descriptor.output_address, next) ||
                !next.valid()) {
                result.status = WalkStatus::TableUnavailable;
                return result;
            }
            table = next;
            level = next_level(level);
            continue;
        }

        const std::uint64_t size = level_size(level);
        const std::uint64_t offset = intermediate_physical_address & (size - 1U);
        result.mapping_base = intermediate_physical_address & ~(size - 1U);
        result.mapping_size = size;
        result.physical_address = descriptor.output_address | offset;
        result.leaf_level = level;
        result.restrictions = restrictions;
        result.access = effective_stage2(descriptor, restrictions);
        result.status = WalkStatus::Ok;
        return result;
    }
}

NestedWalkResult Auditor::walk(std::uint64_t virtual_address) const noexcept {
    NestedWalkResult result{};
    result.stage1 = walk_stage1(virtual_address);
    if (!result.stage1.valid()) {
        result.status = result.stage1.status;
        return result;
    }

    result.stage2 = walk_stage2(result.stage1.intermediate_physical_address);
    if (!result.stage2.valid()) {
        result.status = result.stage2.status;
        return result;
    }

    result.access = combine_access(result.stage1.access, result.stage2.access);
    result.status = WalkStatus::Ok;
    return result;
}

AuditReport Auditor::audit_address(std::uint64_t virtual_address) const {
    AuditReport report{};
    const Stage1WalkResult stage1 = walk_stage1(virtual_address);
    if (stage1.status == WalkStatus::MalformedDescriptor) {
        add_report(report,
                   violation_code(stage1.descriptor_error),
                   AuditLayer::Stage1,
                   stage1.leaf_level,
                   stage1.descriptor_address,
                   virtual_address,
                   0U,
                   stage1.descriptor);
        return report;
    }
    if (stage1.status == WalkStatus::TableUnavailable) {
        add_report(report,
                   ViolationCode::TableUnavailable,
                   AuditLayer::Stage1,
                   stage1.leaf_level,
                   stage1.descriptor_address,
                   virtual_address,
                   0U,
                   stage1.descriptor);
        return report;
    }
    if (stage1.status != WalkStatus::Ok) {
        return report;
    }

    if (stage1.leaf.contiguous &&
        stage1.leaf_level != Level::L2 &&
        stage1.leaf_level != Level::L3) {
        add_report(report,
                   ViolationCode::ContiguousUnsupportedLevel,
                   AuditLayer::Stage1,
                   stage1.leaf_level,
                   stage1.descriptor_address,
                   virtual_address,
                   stage1.intermediate_physical_address,
                   stage1.descriptor);
    } else {
        audit_stage1_group_at(stage1.leaf_table,
                              stage1.leaf_level,
                              stage1.leaf_index,
                              report);
    }

    if (policy_.enforce_ret2usr && stage1.user_accessible && !stage1.pxn) {
        add_report(report,
                   ViolationCode::Ret2Usr,
                   AuditLayer::Stage1,
                   stage1.leaf_level,
                   stage1.descriptor_address,
                   virtual_address,
                   stage1.intermediate_physical_address,
                   stage1.descriptor);
    }
    if (policy_.enforce_wx && has_write_execute(stage1.access)) {
        add_report(report,
                   ViolationCode::WriteExecute,
                   AuditLayer::Stage1,
                   stage1.leaf_level,
                   stage1.descriptor_address,
                   virtual_address,
                   stage1.intermediate_physical_address,
                   stage1.descriptor);
    }

    const Stage2WalkResult stage2 =
        walk_stage2(stage1.intermediate_physical_address);
    if (stage2.status == WalkStatus::MalformedDescriptor) {
        add_report(report,
                   violation_code(stage2.descriptor_error),
                   AuditLayer::Stage2,
                   stage2.leaf_level,
                   stage2.descriptor_address,
                   stage1.intermediate_physical_address,
                   0U,
                   stage2.descriptor);
        return report;
    }
    if (stage2.status == WalkStatus::TableUnavailable) {
        add_report(report,
                   ViolationCode::TableUnavailable,
                   AuditLayer::Stage2,
                   stage2.leaf_level,
                   stage2.descriptor_address,
                   stage1.intermediate_physical_address,
                   0U,
                   stage2.descriptor);
        return report;
    }
    if (stage2.status != WalkStatus::Ok) {
        return report;
    }

    if (stage2.leaf.contiguous &&
        stage2.leaf_level != Level::L2 &&
        stage2.leaf_level != Level::L3) {
        add_report(report,
                   ViolationCode::ContiguousUnsupportedLevel,
                   AuditLayer::Stage2,
                   stage2.leaf_level,
                   stage2.descriptor_address,
                   stage1.intermediate_physical_address,
                   stage2.physical_address,
                   stage2.descriptor);
    } else {
        audit_stage2_group_at(stage2.leaf_table,
                              stage2.leaf_level,
                              stage2.leaf_index,
                              report);
    }

    for (std::size_t i = 0U; i < policy_.protected_range_count; ++i) {
        if (policy_.protected_ranges == nullptr) {
            break;
        }
        const ProtectedRange& range = policy_.protected_ranges[i];
        if (ranges_overlap(stage2.mapping_base,
                           stage2.mapping_size,
                           range.base,
                           range.size)) {
            add_report(report,
                       ViolationCode::ProtectedMemoryExposure,
                       AuditLayer::Stage2,
                       stage2.leaf_level,
                       stage2.descriptor_address,
                       stage1.intermediate_physical_address,
                       stage2.physical_address,
                       stage2.descriptor);
            break;
        }
    }

    const AccessMatrix combined = combine_access(stage1.access, stage2.access);
    if (policy_.enforce_wx && has_write_execute(combined)) {
        add_report(report,
                   ViolationCode::WriteExecute,
                   AuditLayer::Nested,
                   stage1.leaf_level,
                   stage1.descriptor_address,
                   virtual_address,
                   stage2.physical_address,
                   stage1.descriptor);
    }
    return report;
}

AuditReport Auditor::audit_stage1_tables() const {
    AuditReport report{};
    audit_stage1_table(stage1_.root,
                       Level::L0,
                       stage1_,
                       policy_,
                       Stage1Restrictions{},
                       report);
    return report;
}

AuditReport Auditor::audit_stage2_tables() const {
    AuditReport report{};
    audit_stage2_table(stage2_.root,
                       Level::L0,
                       stage2_,
                       policy_,
                       Stage2Restrictions{},
                       report);
    return report;
}

AuditReport Auditor::audit_tables() const {
    AuditReport report = audit_stage1_tables();
    report.append(audit_stage2_tables());
    return report;
}

AuditReport Auditor::audit() const {
    AuditReport report = audit_tables();
    audit_nested_pairs(stage1_, stage2_, policy_, report);
    return report;
}

const char* to_string(DescriptorError error) noexcept {
    switch (error) {
    case DescriptorError::None:
        return "none";
    case DescriptorError::ReservedType:
        return "reserved descriptor type";
    case DescriptorError::BlockAtUnsupportedLevel:
        return "block descriptor at unsupported level";
    case DescriptorError::TableAtUnsupportedLevel:
        return "table descriptor at unsupported level";
    case DescriptorError::MisalignedOutputAddress:
        return "misaligned block output address";
    }
    return "unknown descriptor error";
}

const char* to_string(WalkStatus status) noexcept {
    switch (status) {
    case WalkStatus::Ok:
        return "ok";
    case WalkStatus::Unmapped:
        return "unmapped";
    case WalkStatus::MalformedDescriptor:
        return "malformed descriptor";
    case WalkStatus::TableUnavailable:
        return "table unavailable";
    }
    return "unknown walk status";
}

const char* to_string(ViolationCode code) noexcept {
    switch (code) {
    case ViolationCode::ReservedDescriptor:
        return "reserved descriptor";
    case ViolationCode::IllegalDescriptorLevel:
        return "illegal descriptor level";
    case ViolationCode::MisalignedOutputAddress:
        return "misaligned output address";
    case ViolationCode::TableUnavailable:
        return "table unavailable";
    case ViolationCode::ContiguousUnsupportedLevel:
        return "contiguous unsupported at this level";
    case ViolationCode::ContiguousGroupIncomplete:
        return "contiguous group incomplete";
    case ViolationCode::ContiguousGroupMisaligned:
        return "contiguous group misaligned";
    case ViolationCode::ContiguousAddressNotSequential:
        return "contiguous physical address not sequential";
    case ViolationCode::ContiguousAttributeMismatch:
        return "contiguous attribute mismatch";
    case ViolationCode::Ret2Usr:
        return "ret2usr: user-accessible page lacks PXN";
    case ViolationCode::WriteExecute:
        return "writable and executable mapping";
    case ViolationCode::ProtectedMemoryExposure:
        return "protected host memory exposed to guest";
    }
    return "unknown violation";
}

const char* to_string(AuditLayer layer) noexcept {
    switch (layer) {
    case AuditLayer::Stage1:
        return "stage-1";
    case AuditLayer::Stage2:
        return "stage-2";
    case AuditLayer::Nested:
        return "nested";
    }
    return "unknown layer";
}

} // namespace vmsa
