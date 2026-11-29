#include "armv8_vmsa_audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace armv8 {
namespace vmsa {
namespace {

constexpr std::uint64_t bit(unsigned index) {
    return std::uint64_t{1} << index;
}

constexpr std::uint64_t kOutputAddressMask48 = 0x0000FFFFFFFFFFFFULL;
constexpr std::uint64_t kDescriptorTypeMask = 0x3ULL;
constexpr std::uint64_t kDescriptorTable = 0x3ULL;
constexpr std::uint64_t kDescriptorLeaf = 0x1ULL;
constexpr std::uint64_t kStage2XnBit0 = bit(53);
constexpr std::uint64_t kStage2XnBit1 = bit(54);
constexpr std::uint64_t kStage1Pxn = bit(53);
constexpr std::uint64_t kStage1Uxn = bit(54);
constexpr std::uint64_t kStage1PxnTable = bit(59);
constexpr std::uint64_t kStage1UxnTable = bit(60);
constexpr std::uint64_t kContiguous = bit(52);
constexpr std::uint64_t kHighReserved48 = bit(50) | bit(49) | bit(48);
constexpr std::uint64_t kLeafReservedUpper = bit(51) | kHighReserved48;
constexpr std::uint64_t kReservedFnxs = bit(11);
constexpr std::uint64_t kStage2Dbm = bit(51);
constexpr std::uint64_t kVttbrBaddrMask = 0x0000FFFFFFFFFFFEULL;

struct Geometry {
    Granule granule = Granule::K4;
    std::uint8_t page_shift = 12;
    std::uint8_t index_bits = 9;
    std::uint8_t min_level = 0;
    std::uint64_t page_size = 4096;
    std::uint64_t table_entries = 512;
    std::uint64_t table_bytes = 4096;
    std::array<std::uint8_t, 4> index_shift{{39, 30, 21, 12}};

    std::uint8_t coverage_bits(std::uint8_t level) const {
        return static_cast<std::uint8_t>(index_shift[level] + index_bits);
    }

    std::uint64_t level_span(std::uint8_t level) const {
        return bit(index_shift[level]);
    }
};

Geometry geometry_for(Granule granule) {
    Geometry geometry;
    geometry.granule = granule;
    switch (granule) {
        case Granule::K4:
            geometry.page_shift = 12;
            geometry.index_bits = 9;
            geometry.min_level = 0;
            geometry.page_size = 4096;
            geometry.table_entries = 512;
            geometry.table_bytes = 4096;
            geometry.index_shift = {{39, 30, 21, 12}};
            break;
        case Granule::K16:
            geometry.page_shift = 14;
            geometry.index_bits = 11;
            geometry.min_level = 0;
            geometry.page_size = 16384;
            geometry.table_entries = 2048;
            geometry.table_bytes = 16384;
            geometry.index_shift = {{47, 36, 25, 14}};
            break;
        case Granule::K64:
            geometry.page_shift = 16;
            geometry.index_bits = 13;
            geometry.min_level = 1;
            geometry.page_size = 65536;
            geometry.table_entries = 8192;
            geometry.table_bytes = 65536;
            geometry.index_shift = {{55, 42, 29, 16}};
            break;
    }
    return geometry;
}

bool is_error(const AuditIssue& issue) noexcept {
    return issue.severity == Severity::Error;
}

bool has_error(const std::vector<AuditIssue>& issues) noexcept {
    return std::any_of(issues.begin(), issues.end(), is_error);
}

void add_issue(std::vector<AuditIssue>* issues,
               IssueCode code,
               std::uint64_t address,
               std::uint64_t detail,
               std::string message) {
    AuditIssue issue;
    issue.severity = Severity::Error;
    issue.code = code;
    issue.address = address;
    issue.detail = detail;
    issue.message = std::move(message);
    issues->push_back(std::move(issue));
}

bool decode_physical_size(std::uint8_t encoded, std::uint8_t* bits_out) noexcept {
    constexpr std::array<std::uint8_t, 6> kSizes{{32, 36, 40, 42, 44, 48}};
    if (encoded >= kSizes.size()) {
        return false;
    }
    *bits_out = kSizes[encoded];
    return true;
}

bool stage2_sl0_to_level(Granule granule, std::uint8_t sl0, std::uint8_t* level_out) noexcept {
    if (sl0 > 2U) {
        return false;
    }
    if (granule == Granule::K4) {
        *level_out = static_cast<std::uint8_t>(2U - sl0);
        return true;
    }
    *level_out = static_cast<std::uint8_t>(3U - sl0);
    return true;
}

bool compute_concat_tables(std::uint8_t input_bits,
                           const Geometry& geometry,
                           std::uint8_t start_level,
                           std::uint8_t* count_out,
                           std::uint32_t* requested_out) noexcept {
    const std::uint8_t coverage = geometry.coverage_bits(start_level);
    if (input_bits <= coverage) {
        *count_out = 1;
        if (requested_out != nullptr) {
            *requested_out = 1;
        }
        return true;
    }

    const std::uint8_t excess = static_cast<std::uint8_t>(input_bits - coverage);
    if (excess > 4U) {
        *count_out = 0;
        if (requested_out != nullptr) {
            *requested_out = std::uint32_t{1} << std::min<unsigned>(excess, 16U);
        }
        return false;
    }

    const std::uint8_t count = static_cast<std::uint8_t>(1U << excess);
    *count_out = count;
    if (requested_out != nullptr) {
        *requested_out = count;
    }
    return count <= 16U;
}

bool stage1_start_level(std::uint8_t input_bits,
                        const Geometry& geometry,
                        std::uint8_t* level_out) noexcept {
    const std::uint8_t address_bits = static_cast<std::uint8_t>(input_bits - geometry.page_shift);
    const std::uint8_t levels =
        static_cast<std::uint8_t>((address_bits + geometry.index_bits - 1U) / geometry.index_bits);
    const std::uint8_t max_levels = geometry.granule == Granule::K64 ? 3U : 4U;
    if (levels == 0U || levels > max_levels || (4U - levels) < geometry.min_level) {
        return false;
    }
    *level_out = static_cast<std::uint8_t>(4U - levels);
    return true;
}

bool read_u64_le(const PhysicalRead& read_physical,
                 std::uint64_t address,
                 std::uint64_t* value_out,
                 std::vector<AuditIssue>* issues) {
    if (!read_physical) {
        add_issue(issues, IssueCode::MemoryReadFailed, address, 0,
                  "physical memory callback is not configured");
        return false;
    }

    std::array<unsigned char, 8> bytes{};
    if (!read_physical(address, bytes.data(), bytes.size())) {
        add_issue(issues, IssueCode::MemoryReadFailed, address, 0,
                  "physical memory callback failed to read a translation table entry");
        return false;
    }

    std::uint64_t value = 0;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8U);
    }
    *value_out = value;
    return true;
}

bool range_is_empty(const AddressRange& range) noexcept {
    return range.size == 0;
}

bool range_is_sane(const AddressRange& range) noexcept {
    return range.size == 0 ||
           range.base <= (std::numeric_limits<std::uint64_t>::max() - range.size);
}

bool covered_by_union(const AddressRange& target, const std::vector<AddressRange>& ranges) {
    if (range_is_empty(target)) {
        return true;
    }
    if (!range_is_sane(target)) {
        return false;
    }

    const std::uint64_t target_end = target.base + target.size;
    std::uint64_t cursor = target.base;
    while (cursor < target_end) {
        std::uint64_t best = cursor;
        for (const AddressRange& candidate : ranges) {
            if (!range_is_sane(candidate) || range_is_empty(candidate)) {
                continue;
            }
            const std::uint64_t candidate_end = candidate.base + candidate.size;
            if (candidate.base <= cursor && candidate_end > best) {
                best = candidate_end;
            }
        }
        if (best == cursor) {
            return false;
        }
        cursor = std::min(best, target_end);
    }
    return true;
}

bool overlaps_any(const AddressRange& target, const std::vector<AddressRange>& ranges) {
    return std::any_of(ranges.begin(), ranges.end(), [&target](const AddressRange& range) {
        return ranges_intersect(target, range);
    });
}

}  // namespace

bool ranges_intersect(const AddressRange& lhs, const AddressRange& rhs) noexcept {
    if (range_is_empty(lhs) || range_is_empty(rhs)) {
        return false;
    }

    const std::uint64_t lhs_end =
        lhs.base > (std::numeric_limits<std::uint64_t>::max() - lhs.size)
            ? std::numeric_limits<std::uint64_t>::max()
            : lhs.base + lhs.size;
    const std::uint64_t rhs_end =
        rhs.base > (std::numeric_limits<std::uint64_t>::max() - rhs.size)
            ? std::numeric_limits<std::uint64_t>::max()
            : rhs.base + rhs.size;
    return lhs.base < rhs_end && rhs.base < lhs_end;
}

bool range_contains(const AddressRange& outer, const AddressRange& inner) noexcept {
    if (range_is_empty(inner)) {
        return true;
    }
    if (range_is_empty(outer) || inner.size > outer.size || inner.base < outer.base) {
        return false;
    }
    return (inner.base - outer.base) <= (outer.size - inner.size);
}

const char* to_string(IssueCode code) noexcept {
    switch (code) {
        case IssueCode::None:
            return "NONE";
        case IssueCode::InvalidVtcrField:
            return "INVALID_VTCR_FIELD";
        case IssueCode::InvalidVtcrCombination:
            return "INVALID_VTCR_COMBINATION";
        case IssueCode::InvalidVmIdEncoding:
            return "INVALID_VMID_ENCODING";
        case IssueCode::VttbrAlignmentViolation:
            return "VTTBR_ALIGNMENT_VIOLATION";
        case IssueCode::VttbrOutOfRange:
            return "VTTBR_OUT_OF_RANGE";
        case IssueCode::InvalidTcrField:
            return "INVALID_TCR_FIELD";
        case IssueCode::InvalidStage1Combination:
            return "INVALID_STAGE1_COMBINATION";
        case IssueCode::Ttbr1AlignmentViolation:
            return "TTBR1_ALIGNMENT_VIOLATION";
        case IssueCode::Ttbr1OutOfRange:
            return "TTBR1_OUT_OF_RANGE";
        case IssueCode::MemoryReadFailed:
            return "MEMORY_READ_FAILED";
        case IssueCode::InvalidDescriptor:
            return "INVALID_DESCRIPTOR";
        case IssueCode::ReservedBitsSet:
            return "RESERVED_BITS_SET";
        case IssueCode::InvalidDescriptorLevel:
            return "INVALID_DESCRIPTOR_LEVEL";
        case IssueCode::DescriptorAlignmentViolation:
            return "DESCRIPTOR_ALIGNMENT_VIOLATION";
        case IssueCode::OutputAddressOutOfRange:
            return "OUTPUT_ADDRESS_OUT_OF_RANGE";
        case IssueCode::TableAddressOutOfRange:
            return "TABLE_ADDRESS_OUT_OF_RANGE";
        case IssueCode::InvalidS2ap:
            return "INVALID_S2AP";
        case IssueCode::MemoryAttributeMismatch:
            return "MEMORY_ATTRIBUTE_MISMATCH";
        case IssueCode::UnauthorizedMmio:
            return "UNAUTHORIZED_MMIO";
        case IssueCode::ProtectedRegionOverlap:
            return "PROTECTED_REGION_OVERLAP";
        case IssueCode::WalkLimitExceeded:
            return "WALK_LIMIT_EXCEEDED";
        case IssueCode::SharedWritablePage:
            return "SHARED_WRITABLE_PAGE";
        case IssueCode::VmidConflict:
            return "VMID_CONFLICT";
        case IssueCode::CombinedWxViolation:
            return "COMBINED_WX_VIOLATION";
        case IssueCode::KernelCodeEl0Writable:
            return "KERNEL_CODE_EL0_WRITABLE";
        case IssueCode::Ret2UsrRisk:
            return "RET2USR_RISK";
    }
    return "UNKNOWN";
}

bool Stage2Layout::ok() const noexcept {
    return valid && !has_error(issues);
}

bool Stage2Layout::has_issue(IssueCode code) const noexcept {
    return std::any_of(issues.begin(), issues.end(), [code](const AuditIssue& issue) {
        return issue.code == code;
    });
}

Stage2Layout parse_stage2_control(const Stage2Control& control) {
    Stage2Layout layout;
    layout.tg0 = static_cast<std::uint8_t>((control.vtcr_el2 >> 14U) & 0x3U);
    layout.sl0 = static_cast<std::uint8_t>((control.vtcr_el2 >> 6U) & 0x3U);
    layout.t0sz = static_cast<std::uint8_t>(control.vtcr_el2 & 0x3FU);
    const std::uint8_t ps_encoded =
        static_cast<std::uint8_t>((control.vtcr_el2 >> 16U) & 0x7U);
    const bool sixteen_bit_vmid = ((control.vtcr_el2 >> 19U) & 0x1U) != 0U;
    layout.vmid_bits = sixteen_bit_vmid ? 16U : 8U;
    layout.cnp = (control.vttbr_el2 & 0x1U) != 0U;

    switch (layout.tg0) {
        case 0U:
            layout.granule = Granule::K4;
            break;
        case 1U:
            layout.granule = Granule::K64;
            break;
        case 2U:
            layout.granule = Granule::K16;
            break;
        default:
            add_issue(&layout.issues, IssueCode::InvalidVtcrField, control.vtcr_el2,
                      layout.tg0, "VTCR_EL2.TG0 uses the reserved 0b11 encoding");
            break;
    }

    if (sixteen_bit_vmid) {
        layout.vmid = static_cast<std::uint16_t>((control.vttbr_el2 >> 48U) & 0xFFFFU);
    } else {
        layout.vmid = static_cast<std::uint16_t>((control.vttbr_el2 >> 48U) & 0xFFU);
        const std::uint64_t vmid_high = (control.vttbr_el2 >> 56U) & 0xFFU;
        if (vmid_high != 0U) {
            add_issue(&layout.issues, IssueCode::InvalidVmIdEncoding, control.vttbr_el2,
                      vmid_high, "VTTBR_EL2[63:56] must be zero when VTCR_EL2.VS selects an 8-bit VMID");
        }
    }

    if (layout.tg0 == 3U) {
        layout.valid = false;
        return layout;
    }

    const Geometry geometry = geometry_for(layout.granule);
    layout.page_size = geometry.page_size;
    layout.table_index_bits = geometry.index_bits;

    if (!decode_physical_size(ps_encoded, &layout.physical_bits)) {
        add_issue(&layout.issues, IssueCode::InvalidVtcrField, control.vtcr_el2,
                  ps_encoded, "VTCR_EL2.PS uses a reserved physical address size encoding");
        layout.valid = false;
        return layout;
    }
    layout.max_physical_address = bit(layout.physical_bits);

    if (layout.t0sz < 16U || layout.t0sz > 39U) {
        add_issue(&layout.issues, IssueCode::InvalidVtcrCombination, control.vtcr_el2,
                  layout.t0sz,
                  "VTCR_EL2.T0SZ must describe a 25- to 48-bit stage 2 input address");
        layout.valid = false;
        return layout;
    }
    layout.input_bits = static_cast<std::uint8_t>(64U - layout.t0sz);

    if (!stage2_sl0_to_level(layout.granule, layout.sl0, &layout.start_level)) {
        add_issue(&layout.issues, IssueCode::InvalidVtcrCombination, control.vtcr_el2,
                  layout.sl0, "VTCR_EL2.SL0 uses an encoding that is not defined for this granule");
        layout.valid = false;
        return layout;
    }

    std::uint32_t requested_tables = 0;
    if (!compute_concat_tables(layout.input_bits, geometry, layout.start_level,
                               &layout.concat_tables, &requested_tables)) {
        add_issue(&layout.issues, IssueCode::InvalidVtcrCombination, control.vtcr_el2,
                  requested_tables,
                  "the selected (TG0, SL0, T0SZ) combination requires more than 16 concatenated root tables");
        layout.valid = false;
        return layout;
    }

    layout.table_base = control.vttbr_el2 & kVttbrBaddrMask;
    layout.root_table_bytes =
        static_cast<std::uint64_t>(layout.concat_tables) * layout.page_size;

    if ((layout.table_base & (layout.root_table_bytes - 1U)) != 0U) {
        add_issue(&layout.issues, IssueCode::VttbrAlignmentViolation,
                  layout.table_base, layout.root_table_bytes,
                  "VTTBR_EL2.BADDR must be naturally aligned to concat_tables * page_size");
    }

    if (layout.table_base >= layout.max_physical_address ||
        layout.root_table_bytes > (layout.max_physical_address - layout.table_base)) {
        add_issue(&layout.issues, IssueCode::VttbrOutOfRange, layout.table_base,
                  layout.root_table_bytes,
                  "the concatenated Stage-2 root table span exceeds the VTCR_EL2.PS limit");
    }

    layout.valid = !has_error(layout.issues);
    return layout;
}

Stage2Layout parse_stage2_control(std::uint64_t vtcr_el2, std::uint64_t vttbr_el2) {
    Stage2Control control;
    control.vtcr_el2 = vtcr_el2;
    control.vttbr_el2 = vttbr_el2;
    return parse_stage2_control(control);
}

bool Stage2AuditResult::ok() const noexcept {
    return layout.ok() && !has_error(issues);
}

bool Stage2AuditResult::has_issue(IssueCode code) const noexcept {
    if (layout.has_issue(code)) {
        return true;
    }
    return std::any_of(issues.begin(), issues.end(), [code](const AuditIssue& issue) {
        return issue.code == code;
    });
}

namespace {

class Stage2Walker {
public:
    Stage2Walker(const Stage2Layout& layout,
                 const PhysicalRead& read_physical,
                 const Stage2Policy& policy,
                 const WalkLimits& limits,
                 Stage2AuditResult* result)
        : layout_(layout),
          geometry_(geometry_for(layout.granule)),
          read_physical_(read_physical),
          policy_(policy),
          limits_(limits),
          result_(result),
          output_address_mask_(kOutputAddressMask48 & ~(geometry_.page_size - 1U)) {}

    void run() {
        if (!layout_.ok()) {
            return;
        }
        if (!read_physical_) {
            add_issue(&result_->issues, IssueCode::MemoryReadFailed, layout_.table_base, 0,
                      "physical memory callback is not configured");
            return;
        }

        const std::uint64_t root_coverage =
            bit(geometry_.coverage_bits(layout_.start_level));
        const std::uint64_t input_limit = bit(layout_.input_bits);
        for (std::uint64_t table_index = 0;
             table_index < layout_.concat_tables && !stopped_;
             ++table_index) {
            const std::uint64_t ipa_base = table_index * root_coverage;
            if (ipa_base >= input_limit) {
                break;
            }
            const std::uint64_t table_pa =
                layout_.table_base + table_index * geometry_.page_size;
            walk_table(layout_.start_level, table_pa, ipa_base);
        }
    }

private:
    void walk_table(std::uint8_t level,
                    std::uint64_t table_pa,
                    std::uint64_t ipa_base) {
        if (stopped_) {
            return;
        }
        if (tables_visited_ >= limits_.max_tables) {
            add_issue(&result_->issues, IssueCode::WalkLimitExceeded, table_pa,
                      limits_.max_tables, "Stage-2 walk exceeded max_tables");
            stopped_ = true;
            return;
        }
        ++tables_visited_;

        const std::uint64_t span = geometry_.level_span(level);
        const std::uint64_t input_limit = bit(layout_.input_bits);
        for (std::uint64_t index = 0; index < geometry_.table_entries; ++index) {
            if (stopped_) {
                return;
            }
            const std::uint64_t ipa = ipa_base + index * span;
            if (ipa >= input_limit) {
                break;
            }
            const std::uint64_t descriptor_address =
                table_pa + index * sizeof(std::uint64_t);
            std::uint64_t descriptor = 0;
            if (!read_u64_le(read_physical_, descriptor_address, &descriptor,
                             &result_->issues)) {
                continue;
            }
            if (descriptor == 0U) {
                continue;
            }

            const std::uint64_t type = descriptor & kDescriptorTypeMask;
            if (type == kDescriptorTable) {
                if (level == 3U) {
                    add_issue(&result_->issues, IssueCode::InvalidDescriptorLevel,
                              descriptor_address, ipa,
                              "a Stage-2 level 3 descriptor cannot reference another table");
                    continue;
                }
                const std::uint64_t next_table = descriptor & output_address_mask_;
                const std::uint64_t table_low_reserved =
                    (geometry_.page_size - 1U) & ~std::uint64_t{0x3U};
                if ((descriptor & table_low_reserved) != 0U ||
                    (descriptor & kLeafReservedUpper) != 0U) {
                    add_issue(&result_->issues, IssueCode::ReservedBitsSet,
                              descriptor_address, descriptor,
                              "Stage-2 table descriptor sets reserved bits");
                }
                if (next_table >= layout_.max_physical_address ||
                    geometry_.page_size >
                        (layout_.max_physical_address - next_table)) {
                    add_issue(&result_->issues, IssueCode::TableAddressOutOfRange,
                              descriptor_address, next_table,
                              "Stage-2 next-level table address exceeds VTCR_EL2.PS");
                    continue;
                }
                walk_table(static_cast<std::uint8_t>(level + 1U), next_table, ipa);
                continue;
            }

            if (type != kDescriptorLeaf) {
                add_issue(&result_->issues, IssueCode::InvalidDescriptor,
                          descriptor_address, descriptor,
                          "Stage-2 descriptor has a reserved descriptor type");
                continue;
            }

            if (level == 0U) {
                add_issue(&result_->issues, IssueCode::InvalidDescriptorLevel,
                          descriptor_address, ipa,
                          "block descriptors are not valid at Stage-2 level 0");
                continue;
            }
            emit_leaf(level, ipa, descriptor_address, descriptor);
        }
    }

    void emit_leaf(std::uint8_t level,
                   std::uint64_t ipa,
                   std::uint64_t descriptor_address,
                   std::uint64_t descriptor) {
        if (mappings_recorded_ >= limits_.max_mappings) {
            add_issue(&result_->issues, IssueCode::WalkLimitExceeded, descriptor_address,
                      limits_.max_mappings, "Stage-2 walk exceeded max_mappings");
            stopped_ = true;
            return;
        }

        const std::uint64_t span = geometry_.level_span(level);
        const std::uint64_t block_low_bits = (span - 1U) & ~(geometry_.page_size - 1U);
        const std::uint64_t input_limit = bit(layout_.input_bits);
        const std::uint64_t accessible_span = std::min(span, input_limit - ipa);

        if ((!policy_.allow_xs && (descriptor & kReservedFnxs) != 0U) ||
            (!policy_.allow_dbm && (descriptor & kStage2Dbm) != 0U) ||
            (descriptor & kHighReserved48) != 0U ||
            (descriptor & block_low_bits) != 0U) {
            add_issue(&result_->issues, IssueCode::ReservedBitsSet, descriptor_address,
                      descriptor, "Stage-2 block/page descriptor sets reserved bits");
        }

        const std::uint64_t output_address =
            descriptor & kOutputAddressMask48 & ~(span - 1U);
        if (output_address >= layout_.max_physical_address ||
            span > (layout_.max_physical_address - output_address)) {
            add_issue(&result_->issues, IssueCode::OutputAddressOutOfRange,
                      descriptor_address, output_address,
                      "Stage-2 leaf output address range exceeds VTCR_EL2.PS");
        }

        const std::uint8_t s2ap =
            static_cast<std::uint8_t>((descriptor >> 6U) & 0x3U);
        const std::uint8_t memattr =
            static_cast<std::uint8_t>((descriptor >> 2U) & 0xFU);
        const bool readable = (s2ap & 0x1U) != 0U;
        const bool writable = (s2ap & 0x2U) != 0U;
        const bool xn_el1 = (descriptor & kStage2XnBit0) != 0U;
        const bool xn_el0 = (descriptor & kStage2XnBit1) != 0U;
        const bool device = memattr <= 0x3U;
        const bool contiguous = (descriptor & kContiguous) != 0U;

        if (s2ap == 0U) {
            add_issue(&result_->issues, IssueCode::InvalidS2ap, descriptor_address, ipa,
                      "Stage-2 S2AP=0b00 is an invalid no-access leaf encoding");
        }

        if (contiguous && (output_address & ((span * 16U) - 1U)) != 0U) {
            add_issue(&result_->issues, IssueCode::DescriptorAlignmentViolation,
                      descriptor_address, output_address,
                      "a contiguous Stage-2 leaf must be aligned to 16 consecutive blocks/pages");
        }

        const AddressRange pa_range{output_address, accessible_span};
        if (overlaps_any(pa_range, policy_.protected_ranges)) {
            add_issue(&result_->issues, IssueCode::ProtectedRegionOverlap,
                      descriptor_address, output_address,
                      "Stage-2 mapping overlaps a hypervisor/EL3 protected physical range");
        }

        if (device) {
            if (!covered_by_union(pa_range, policy_.authorized_mmio_ranges)) {
                add_issue(&result_->issues, IssueCode::UnauthorizedMmio,
                          descriptor_address, output_address,
                          "device-memory Stage-2 leaf is not covered by the authorized MMIO allowlist");
            }
        } else {
            if (overlaps_any(pa_range, policy_.authorized_mmio_ranges)) {
                add_issue(&result_->issues, IssueCode::MemoryAttributeMismatch,
                          descriptor_address, output_address,
                          "normal-memory Stage-2 leaf overlaps an MMIO-only physical range");
            }
            if (policy_.enforce_normal_ram_containment &&
                !covered_by_union(pa_range, policy_.normal_ram_ranges)) {
                add_issue(&result_->issues, IssueCode::MemoryAttributeMismatch,
                          descriptor_address, output_address,
                          "normal-memory Stage-2 leaf is outside the authorized RAM ranges");
            }
        }

        Stage2Mapping mapping;
        mapping.ipa = AddressRange{ipa, accessible_span};
        mapping.pa = pa_range;
        mapping.descriptor_address = descriptor_address;
        mapping.descriptor = descriptor;
        mapping.level = level;
        mapping.s2ap = s2ap;
        mapping.memattr = memattr;
        mapping.device = device;
        mapping.contiguous = contiguous;
        mapping.readable = readable;
        mapping.writable = writable;
        mapping.executable_el0 = readable && !xn_el0;
        mapping.executable_el1 = readable && !xn_el1;
        result_->mappings.push_back(mapping);
        ++mappings_recorded_;
    }

    const Stage2Layout& layout_;
    Geometry geometry_;
    const PhysicalRead& read_physical_;
    const Stage2Policy& policy_;
    const WalkLimits& limits_;
    Stage2AuditResult* result_;
    std::uint64_t output_address_mask_;
    std::uint64_t tables_visited_ = 0;
    std::uint64_t mappings_recorded_ = 0;
    bool stopped_ = false;
};

}  // namespace

Stage2AuditResult audit_stage2(const Stage2Control& control,
                               const PhysicalRead& read_physical,
                               const Stage2Policy& policy,
                               const WalkLimits& limits) {
    Stage2AuditResult result;
    result.layout = parse_stage2_control(control);
    Stage2Walker walker(result.layout, read_physical, policy, limits, &result);
    walker.run();
    return result;
}

bool Stage1Layout::ok() const noexcept {
    return valid && !has_error(issues);
}

bool Stage1Layout::has_issue(IssueCode code) const noexcept {
    return std::any_of(issues.begin(), issues.end(), [code](const AuditIssue& issue) {
        return issue.code == code;
    });
}

Stage1Layout parse_stage1_control(const Stage1Control& control) {
    Stage1Layout layout;
    layout.tg1 = static_cast<std::uint8_t>((control.tcr_el1 >> 30U) & 0x3U);
    layout.t1sz = static_cast<std::uint8_t>((control.tcr_el1 >> 16U) & 0x3FU);
    layout.wxn = (control.sctlr_el1 & bit(19)) != 0U;

    switch (layout.tg1) {
        case 1U:
            layout.granule = Granule::K16;
            break;
        case 2U:
            layout.granule = Granule::K4;
            break;
        case 3U:
            layout.granule = Granule::K64;
            break;
        default:
            add_issue(&layout.issues, IssueCode::InvalidTcrField, control.tcr_el1,
                      layout.tg1, "TCR_EL1.TG1 uses the reserved 0b00 encoding");
            layout.valid = false;
            return layout;
    }

    const Geometry geometry = geometry_for(layout.granule);
    layout.page_size = geometry.page_size;
    layout.table_index_bits = geometry.index_bits;

    const std::uint8_t ips_encoded =
        static_cast<std::uint8_t>((control.tcr_el1 >> 32U) & 0x7U);
    if (!decode_physical_size(ips_encoded, &layout.physical_bits)) {
        add_issue(&layout.issues, IssueCode::InvalidTcrField, control.tcr_el1,
                  ips_encoded, "TCR_EL1.IPS uses a reserved output address size encoding");
        layout.valid = false;
        return layout;
    }
    layout.max_physical_address = bit(layout.physical_bits);

    if (layout.t1sz < 16U || layout.t1sz > 39U) {
        add_issue(&layout.issues, IssueCode::InvalidStage1Combination, control.tcr_el1,
                  layout.t1sz,
                  "TCR_EL1.T1SZ must describe a 25- to 48-bit TTBR1 virtual address");
        layout.valid = false;
        return layout;
    }
    layout.input_bits = static_cast<std::uint8_t>(64U - layout.t1sz);

    if (!stage1_start_level(layout.input_bits, geometry, &layout.start_level)) {
        add_issue(&layout.issues, IssueCode::InvalidStage1Combination, control.tcr_el1,
                  layout.t1sz, "T1SZ and TG1 do not select a legal Stage-1 start level");
        layout.valid = false;
        return layout;
    }

    std::uint32_t requested_tables = 0;
    if (!compute_concat_tables(layout.input_bits, geometry, layout.start_level,
                               &layout.concat_tables, &requested_tables)) {
        add_issue(&layout.issues, IssueCode::InvalidStage1Combination, control.tcr_el1,
                  requested_tables,
                  "the selected (TG1, T1SZ) combination requires more than 16 concatenated root tables");
        layout.valid = false;
        return layout;
    }

    layout.table_base = control.ttbr1_el1 & kVttbrBaddrMask;
    layout.root_table_bytes =
        static_cast<std::uint64_t>(layout.concat_tables) * layout.page_size;
    if ((layout.table_base & (layout.root_table_bytes - 1U)) != 0U) {
        add_issue(&layout.issues, IssueCode::Ttbr1AlignmentViolation,
                  layout.table_base, layout.root_table_bytes,
                  "TTBR1_EL1.BADDR is not naturally aligned to its root table span");
    }
    if (layout.table_base >= layout.max_physical_address ||
        layout.root_table_bytes > (layout.max_physical_address - layout.table_base)) {
        add_issue(&layout.issues, IssueCode::Ttbr1OutOfRange, layout.table_base,
                  layout.root_table_bytes,
                  "the TTBR1_EL1 root table span exceeds the TCR_EL1.IPS limit");
    }

    layout.valid = !has_error(layout.issues);
    return layout;
}

Stage1Layout parse_stage1_control(std::uint64_t ttbr1_el1,
                                  std::uint64_t tcr_el1,
                                  std::uint64_t sctlr_el1) {
    Stage1Control control;
    control.ttbr1_el1 = ttbr1_el1;
    control.tcr_el1 = tcr_el1;
    control.sctlr_el1 = sctlr_el1;
    return parse_stage1_control(control);
}

bool Stage1AuditResult::ok() const noexcept {
    return layout.ok() && !has_error(issues);
}

bool Stage1AuditResult::has_issue(IssueCode code) const noexcept {
    if (layout.has_issue(code)) {
        return true;
    }
    return std::any_of(issues.begin(), issues.end(), [code](const AuditIssue& issue) {
        return issue.code == code;
    });
}

namespace {

class Stage1Walker {
public:
    Stage1Walker(const Stage1Layout& layout,
                 const PhysicalRead& read_physical,
                 const WalkLimits& limits,
                 Stage1AuditResult* result)
        : layout_(layout),
          geometry_(geometry_for(layout.granule)),
          read_physical_(read_physical),
          limits_(limits),
          result_(result),
          output_address_mask_(kOutputAddressMask48 & ~(geometry_.page_size - 1U)) {}

    void run() {
        if (!layout_.ok()) {
            return;
        }
        if (!read_physical_) {
            add_issue(&result_->issues, IssueCode::MemoryReadFailed, layout_.table_base, 0,
                      "physical memory callback is not configured");
            return;
        }

        const std::uint64_t input_limit = bit(layout_.input_bits);
        region_base_ = ~(input_limit - 1U);
        const std::uint64_t root_coverage =
            bit(geometry_.coverage_bits(layout_.start_level));
        for (std::uint64_t table_index = 0;
             table_index < layout_.concat_tables && !stopped_;
             ++table_index) {
            const std::uint64_t va_low_base = table_index * root_coverage;
            if (va_low_base >= input_limit) {
                break;
            }
            const std::uint64_t table_pa =
                layout_.table_base + table_index * geometry_.page_size;
            walk_table(layout_.start_level, table_pa, va_low_base, false, false);
        }
    }

private:
    void walk_table(std::uint8_t level,
                    std::uint64_t table_pa,
                    std::uint64_t va_low_base,
                    bool pxn_table,
                    bool uxn_table) {
        if (stopped_) {
            return;
        }
        if (tables_visited_ >= limits_.max_tables) {
            add_issue(&result_->issues, IssueCode::WalkLimitExceeded, table_pa,
                      limits_.max_tables, "Stage-1 walk exceeded max_tables");
            stopped_ = true;
            return;
        }
        ++tables_visited_;

        const std::uint64_t span = geometry_.level_span(level);
        const std::uint64_t input_limit = bit(layout_.input_bits);
        for (std::uint64_t index = 0; index < geometry_.table_entries; ++index) {
            if (stopped_) {
                return;
            }
            const std::uint64_t va_low = va_low_base + index * span;
            if (va_low >= input_limit) {
                break;
            }
            const std::uint64_t descriptor_address =
                table_pa + index * sizeof(std::uint64_t);
            std::uint64_t descriptor = 0;
            if (!read_u64_le(read_physical_, descriptor_address, &descriptor,
                             &result_->issues)) {
                continue;
            }
            if (descriptor == 0U) {
                continue;
            }

            const std::uint64_t type = descriptor & kDescriptorTypeMask;
            if (type == kDescriptorTable) {
                if (level == 3U) {
                    add_issue(&result_->issues, IssueCode::InvalidDescriptorLevel,
                              descriptor_address, va_low,
                              "a Stage-1 level 3 descriptor cannot reference another table");
                    continue;
                }
                const std::uint64_t next_table = descriptor & output_address_mask_;
                const std::uint64_t table_low_reserved =
                    (geometry_.page_size - 1U) & ~std::uint64_t{0x3U};
                if ((descriptor & table_low_reserved) != 0U ||
                    (descriptor & kHighReserved48) != 0U) {
                    add_issue(&result_->issues, IssueCode::ReservedBitsSet,
                              descriptor_address, descriptor,
                              "Stage-1 table descriptor sets reserved bits");
                }
                if (next_table >= layout_.max_physical_address ||
                    geometry_.page_size >
                        (layout_.max_physical_address - next_table)) {
                    add_issue(&result_->issues, IssueCode::TableAddressOutOfRange,
                              descriptor_address, next_table,
                              "Stage-1 next-level table address exceeds TCR_EL1.IPS");
                    continue;
                }
                const bool next_pxn = pxn_table || ((descriptor & kStage1PxnTable) != 0U);
                const bool next_uxn = uxn_table || ((descriptor & kStage1UxnTable) != 0U);
                walk_table(static_cast<std::uint8_t>(level + 1U), next_table, va_low,
                           next_pxn, next_uxn);
                continue;
            }

            if (type != kDescriptorLeaf) {
                add_issue(&result_->issues, IssueCode::InvalidDescriptor,
                          descriptor_address, descriptor,
                          "Stage-1 descriptor has a reserved descriptor type");
                continue;
            }

            if (level == 0U) {
                add_issue(&result_->issues, IssueCode::InvalidDescriptorLevel,
                          descriptor_address, va_low,
                          "block descriptors are not valid at Stage-1 level 0");
                continue;
            }
            emit_leaf(level, va_low, descriptor_address, descriptor,
                      pxn_table, uxn_table);
        }
    }

    void emit_leaf(std::uint8_t level,
                   std::uint64_t va_low,
                   std::uint64_t descriptor_address,
                   std::uint64_t descriptor,
                   bool pxn_table,
                   bool uxn_table) {
        if (mappings_recorded_ >= limits_.max_mappings) {
            add_issue(&result_->issues, IssueCode::WalkLimitExceeded, descriptor_address,
                      limits_.max_mappings, "Stage-1 walk exceeded max_mappings");
            stopped_ = true;
            return;
        }

        const std::uint64_t span = geometry_.level_span(level);
        const std::uint64_t block_low_bits = (span - 1U) & ~(geometry_.page_size - 1U);
        const std::uint64_t input_limit = bit(layout_.input_bits);
        const std::uint64_t accessible_span = std::min(span, input_limit - va_low);
        if ((descriptor & kHighReserved48) != 0U ||
            (descriptor & block_low_bits) != 0U) {
            add_issue(&result_->issues, IssueCode::ReservedBitsSet, descriptor_address,
                      descriptor, "Stage-1 block/page descriptor sets reserved bits");
        }

        const std::uint64_t output_address =
            descriptor & kOutputAddressMask48 & ~(span - 1U);
        if (output_address >= layout_.max_physical_address ||
            span > (layout_.max_physical_address - output_address)) {
            add_issue(&result_->issues, IssueCode::OutputAddressOutOfRange,
                      descriptor_address, output_address,
                      "Stage-1 leaf output address range exceeds TCR_EL1.IPS");
        }

        const std::uint8_t ap = static_cast<std::uint8_t>((descriptor >> 6U) & 0x3U);
        const bool ap_el0 = (ap & 0x1U) != 0U;
        const bool ap_read_only = (ap & 0x2U) != 0U;
        const bool pxn = pxn_table || ((descriptor & kStage1Pxn) != 0U);
        const bool uxn = uxn_table || ((descriptor & kStage1Uxn) != 0U);
        const bool contiguous = (descriptor & kContiguous) != 0U;

        if (contiguous && (output_address & ((span * 16U) - 1U)) != 0U) {
            add_issue(&result_->issues, IssueCode::DescriptorAlignmentViolation,
                      descriptor_address, output_address,
                      "a contiguous Stage-1 leaf must be aligned to 16 consecutive blocks/pages");
        }

        Stage1Mapping mapping;
        mapping.va = AddressRange{region_base_ | va_low, accessible_span};
        mapping.ipa = AddressRange{output_address, accessible_span};
        mapping.descriptor_address = descriptor_address;
        mapping.descriptor = descriptor;
        mapping.level = level;
        mapping.ap = ap;
        mapping.contiguous = contiguous;
        mapping.pxn = pxn;
        mapping.uxn = uxn;
        mapping.readable_el1 = true;
        mapping.writable_el1 = !ap_read_only;
        mapping.readable_el0 = ap_el0;
        mapping.writable_el0 = ap_el0 && !ap_read_only;
        mapping.executable_el1 =
            !pxn && !(layout_.wxn && mapping.writable_el1);
        mapping.executable_el0 =
            !uxn && !(layout_.wxn && mapping.writable_el0);
        result_->mappings.push_back(mapping);
        ++mappings_recorded_;
    }

    const Stage1Layout& layout_;
    Geometry geometry_;
    const PhysicalRead& read_physical_;
    const WalkLimits& limits_;
    Stage1AuditResult* result_;
    std::uint64_t output_address_mask_;
    std::uint64_t tables_visited_ = 0;
    std::uint64_t mappings_recorded_ = 0;
    std::uint64_t region_base_ = 0;
    bool stopped_ = false;
};

}  // namespace

Stage1AuditResult audit_stage1(const Stage1Control& control,
                               const PhysicalRead& read_physical,
                               const WalkLimits& limits) {
    Stage1AuditResult result;
    result.layout = parse_stage1_control(control);
    Stage1Walker walker(result.layout, read_physical, limits, &result);
    walker.run();
    return result;
}

bool JointAuditResult::ok() const noexcept {
    return !has_error(issues);
}

bool JointAuditResult::has_issue(IssueCode code) const noexcept {
    return std::any_of(issues.begin(), issues.end(), [code](const AuditIssue& issue) {
        return issue.code == code;
    });
}

JointAuditResult audit_joint(const Stage1AuditResult& stage1,
                             const Stage2AuditResult& stage2) {
    JointAuditResult result;
    result.issues = stage1.layout.issues;
    result.issues.insert(result.issues.end(), stage1.issues.begin(), stage1.issues.end());
    result.issues.insert(result.issues.end(), stage2.layout.issues.begin(),
                         stage2.layout.issues.end());
    result.issues.insert(result.issues.end(), stage2.issues.begin(), stage2.issues.end());

    std::vector<const Stage1Mapping*> stage1_mappings;
    stage1_mappings.reserve(stage1.mappings.size());
    for (const Stage1Mapping& mapping : stage1.mappings) {
        stage1_mappings.push_back(&mapping);
    }
    std::vector<const Stage2Mapping*> stage2_mappings;
    stage2_mappings.reserve(stage2.mappings.size());
    for (const Stage2Mapping& mapping : stage2.mappings) {
        stage2_mappings.push_back(&mapping);
    }

    const auto by_ipa = [](const auto* lhs, const auto* rhs) {
        return lhs->ipa.base < rhs->ipa.base;
    };
    std::sort(stage1_mappings.begin(), stage1_mappings.end(), by_ipa);
    std::sort(stage2_mappings.begin(), stage2_mappings.end(), by_ipa);

    std::size_t stage2_cursor = 0;
    for (const Stage1Mapping* stage1_mapping : stage1_mappings) {
        const std::uint64_t stage1_end = stage1_mapping->ipa.base + stage1_mapping->ipa.size;
        while (stage2_cursor < stage2_mappings.size()) {
            const Stage2Mapping* candidate = stage2_mappings[stage2_cursor];
            if ((candidate->ipa.base + candidate->ipa.size) > stage1_mapping->ipa.base) {
                break;
            }
            ++stage2_cursor;
        }

        for (std::size_t index = stage2_cursor; index < stage2_mappings.size(); ++index) {
            const Stage2Mapping* stage2_mapping = stage2_mappings[index];
            if (stage2_mapping->ipa.base >= stage1_end) {
                break;
            }
            if (!ranges_intersect(stage1_mapping->ipa, stage2_mapping->ipa)) {
                continue;
            }

            const std::uint64_t overlap_begin =
                std::max(stage1_mapping->ipa.base, stage2_mapping->ipa.base);
            const std::uint64_t stage2_end =
                stage2_mapping->ipa.base + stage2_mapping->ipa.size;
            const std::uint64_t overlap_end = std::min(stage1_end, stage2_end);
            if (overlap_end <= overlap_begin) {
                continue;
            }

            const std::uint64_t size = overlap_end - overlap_begin;
            EffectiveMapping effective;
            effective.va = AddressRange{
                stage1_mapping->va.base + (overlap_begin - stage1_mapping->ipa.base), size};
            effective.ipa = AddressRange{overlap_begin, size};
            effective.pa = AddressRange{
                stage2_mapping->pa.base + (overlap_begin - stage2_mapping->ipa.base), size};
            effective.stage1_descriptor_address = stage1_mapping->descriptor_address;
            effective.stage2_descriptor_address = stage2_mapping->descriptor_address;
            effective.stage1_descriptor = stage1_mapping->descriptor;
            effective.stage2_descriptor = stage2_mapping->descriptor;
            effective.stage1_level = stage1_mapping->level;
            effective.stage2_level = stage2_mapping->level;
            effective.stage1_ap = stage1_mapping->ap;
            effective.stage2_s2ap = stage2_mapping->s2ap;
            effective.stage2_memattr = stage2_mapping->memattr;
            effective.stage1_pxn = stage1_mapping->pxn;
            effective.stage1_uxn = stage1_mapping->uxn;
            effective.stage2_xn_el0 = (stage2_mapping->descriptor & kStage2XnBit1) != 0U;
            effective.stage2_xn_el1 = (stage2_mapping->descriptor & kStage2XnBit0) != 0U;

            JointPermissions& permissions = effective.permissions;
            permissions.readable_el1 =
                stage1_mapping->readable_el1 && stage2_mapping->readable;
            permissions.readable_el0 =
                stage1_mapping->readable_el0 && stage2_mapping->readable;
            permissions.writable_el1 =
                stage1_mapping->writable_el1 && stage2_mapping->writable;
            permissions.writable_el0 =
                stage1_mapping->writable_el0 && stage2_mapping->writable;
            permissions.executable_el1 =
                stage1_mapping->executable_el1 && stage2_mapping->executable_el1;
            permissions.executable_el0 =
                stage1_mapping->executable_el0 && stage2_mapping->executable_el0;

            const bool any_write =
                permissions.writable_el0 || permissions.writable_el1;
            const bool any_execute =
                permissions.executable_el0 || permissions.executable_el1;
            if (any_write && any_execute) {
                add_issue(&result.issues, IssueCode::CombinedWxViolation,
                          effective.va.base, effective.pa.base,
                          "effective Stage-1 x Stage-2 permissions are writable and executable");
            }
            if (permissions.executable_el1 && permissions.writable_el0) {
                add_issue(&result.issues, IssueCode::KernelCodeEl0Writable,
                          effective.va.base, effective.pa.base,
                          "an EL1-executable mapping is also writable at EL0");
                add_issue(&result.issues, IssueCode::Ret2UsrRisk,
                          effective.va.base, effective.pa.base,
                          "EL0-writable memory remains executable at EL1; PXN or Stage-2 XN[0] is required");
            }

            result.mappings.push_back(effective);
        }
    }

    return result;
}

bool IsolationAuditResult::ok() const noexcept {
    return !has_error(issues);
}

bool IsolationAuditResult::has_issue(IssueCode code) const noexcept {
    return std::any_of(issues.begin(), issues.end(), [code](const AuditIssue& issue) {
        return issue.code == code;
    });
}

IsolationAuditResult audit_vm_isolation(const std::vector<Stage2VmView>& vms) {
    IsolationAuditResult result;

    for (std::size_t lhs_index = 0; lhs_index < vms.size(); ++lhs_index) {
        if (vms[lhs_index].stage2 == nullptr) {
            continue;
        }
        for (std::size_t rhs_index = lhs_index + 1U; rhs_index < vms.size(); ++rhs_index) {
            if (vms[rhs_index].stage2 == nullptr ||
                vms[lhs_index].vm_id == vms[rhs_index].vm_id) {
                continue;
            }

            const Stage2Layout& lhs_layout = vms[lhs_index].stage2->layout;
            const Stage2Layout& rhs_layout = vms[rhs_index].stage2->layout;
            if (!lhs_layout.valid || !rhs_layout.valid) {
                continue;
            }
            if (lhs_layout.vmid == rhs_layout.vmid) {
                add_issue(&result.issues, IssueCode::VmidConflict,
                          lhs_layout.table_base, rhs_layout.table_base,
                          "two distinct VMs reuse one Stage-2 VMID");
            }

            for (const Stage2Mapping& lhs_mapping : vms[lhs_index].stage2->mappings) {
                const bool lhs_accessible =
                    lhs_mapping.readable || lhs_mapping.writable;
                if (!lhs_accessible) {
                    continue;
                }
                for (const Stage2Mapping& rhs_mapping : vms[rhs_index].stage2->mappings) {
                    const bool rhs_accessible =
                        rhs_mapping.readable || rhs_mapping.writable;
                    if (!rhs_accessible ||
                        !ranges_intersect(lhs_mapping.pa, rhs_mapping.pa)) {
                        continue;
                    }
                    if (lhs_mapping.writable || rhs_mapping.writable) {
                        add_issue(&result.issues, IssueCode::SharedWritablePage,
                                  std::max(lhs_mapping.pa.base, rhs_mapping.pa.base),
                                  lhs_mapping.pa.base,
                                  "distinct VMs share a writable physical page");
                    }
                }
            }
        }
    }

    return result;
}

}  // namespace vmsa
}  // namespace armv8
