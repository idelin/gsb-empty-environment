#include "riscv_iommu_audit.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <utility>

namespace riscv_iommu_audit {
namespace {

constexpr std::uint64_t kPpnWidth = 44U;
constexpr std::uint64_t kPpnMask = (std::uint64_t{1} << kPpnWidth) - 1U;
constexpr std::uint64_t kPtePpnMask = kPpnMask << 10U;
constexpr std::uint64_t kLow52Mask = (std::uint64_t{1} << 52U) - 1U;
constexpr std::size_t kMaxPdtEntries = std::size_t{1} << 20U;
constexpr std::size_t kMaxMsiScanEntries = std::size_t{1} << 20U;

struct ClosedRange {
    std::uint64_t begin{0};
    std::uint64_t last{0};
};

struct Pte {
    bool valid{false};
    bool leaf{false};
    bool read{false};
    bool write{false};
    bool execute{false};
    bool user{false};
    bool accessed{false};
    bool dirty{false};
    std::uint64_t ppn{0};
};

struct WalkLeafInternal {
    std::uint64_t input_begin{0};
    std::uint64_t output_begin{0};
    std::uint64_t size{0};
    unsigned level{0};
    Permissions permissions;
};

struct MsiPage {
    std::uint64_t gpa{0};
    std::uint64_t target{0};
    std::uint64_t index{0};
};

[[nodiscard]] bool add_checked(std::uint64_t base, std::uint64_t amount,
                               std::uint64_t &result) noexcept {
    if (amount > std::numeric_limits<std::uint64_t>::max() - base) {
        return false;
    }
    result = base + amount;
    return true;
}

[[nodiscard]] bool make_range(std::uint64_t begin, std::uint64_t size,
                              AddressRange &out) noexcept {
    if (size == 0U) {
        return false;
    }
    if (size - 1U > std::numeric_limits<std::uint64_t>::max() - begin) {
        return false;
    }
    out = AddressRange{begin, size};
    return true;
}

[[nodiscard]] ClosedRange close_range(const AddressRange &range) noexcept {
    return ClosedRange{range.begin, range.begin + range.size - 1U};
}

[[nodiscard]] AddressRange open_range(const ClosedRange &range) noexcept {
    return AddressRange{range.begin, range.last - range.begin + 1U};
}

[[nodiscard]] bool closed_valid(const ClosedRange &range) noexcept {
    return range.begin <= range.last;
}

[[nodiscard]] bool closed_overlap(const ClosedRange &left,
                                  const ClosedRange &right) noexcept {
    if (!closed_valid(left) || !closed_valid(right)) {
        return false;
    }
    return left.begin <= right.last && right.begin <= left.last;
}

[[nodiscard]] ClosedRange closed_intersection(const ClosedRange &left,
                                              const ClosedRange &right) noexcept {
    ClosedRange result{std::max(left.begin, right.begin),
                       std::min(left.last, right.last)};
    if (result.begin > result.last) {
        result = ClosedRange{1U, 0U};
    }
    return result;
}

class RangeSet {
public:
    void add(const ClosedRange &range) {
        if (!closed_valid(range)) {
            return;
        }
        ranges_.push_back(range);
        normalize();
    }

    void add(const AddressRange &range) {
        if (range_is_valid(range)) {
            add(close_range(range));
        }
    }

    [[nodiscard]] bool intersects(const ClosedRange &range) const noexcept {
        for (const ClosedRange &candidate : ranges_) {
            if (closed_overlap(candidate, range)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] std::vector<ClosedRange>
    intersections(const ClosedRange &range) const {
        std::vector<ClosedRange> result;
        for (const ClosedRange &candidate : ranges_) {
            ClosedRange intersection = closed_intersection(candidate, range);
            if (closed_valid(intersection)) {
                result.push_back(intersection);
            }
        }
        return result;
    }

    [[nodiscard]] std::vector<ClosedRange>
    subtract(const ClosedRange &range) const {
        std::vector<ClosedRange> result;
        if (!closed_valid(range)) {
            return result;
        }

        std::uint64_t cursor = range.begin;
        bool finished = false;
        for (const ClosedRange &cut : ranges_) {
            if (cut.last < cursor) {
                continue;
            }
            if (cut.begin > range.last) {
                break;
            }
            if (cut.begin > cursor) {
                result.push_back(ClosedRange{cursor, cut.begin - 1U});
            }
            if (cut.last >= range.last) {
                finished = true;
                break;
            }
            if (cut.last == std::numeric_limits<std::uint64_t>::max()) {
                finished = true;
                break;
            }
            cursor = cut.last + 1U;
        }
        if (!finished && cursor <= range.last) {
            result.push_back(ClosedRange{cursor, range.last});
        }
        return result;
    }

    [[nodiscard]] bool contains(const ClosedRange &range) const noexcept {
        const std::vector<ClosedRange> remainder = subtract(range);
        return remainder.empty();
    }

    [[nodiscard]] const std::vector<ClosedRange> &ranges() const noexcept {
        return ranges_;
    }

private:
    void normalize() {
        std::sort(ranges_.begin(), ranges_.end(),
                  [](const ClosedRange &left, const ClosedRange &right) {
                      return left.begin < right.begin;
                  });
        std::vector<ClosedRange> merged;
        merged.reserve(ranges_.size());
        for (const ClosedRange &range : ranges_) {
            if (merged.empty()) {
                merged.push_back(range);
                continue;
            }
            ClosedRange &tail = merged.back();
            const bool adjacent =
                tail.last == std::numeric_limits<std::uint64_t>::max() ||
                range.begin <= tail.last + 1U;
            if (adjacent) {
                tail.last = std::max(tail.last, range.last);
            } else {
                merged.push_back(range);
            }
        }
        ranges_ = std::move(merged);
    }

    std::vector<ClosedRange> ranges_;
};

void merge_range_set(RangeSet &set, const std::vector<AddressRange> &input,
                     Status &status) {
    for (const AddressRange &range : input) {
        if (!range_is_valid(range)) {
            status.add(ErrorCode::InvalidArgument, range.begin,
                       "invalid or wrapping address range");
            continue;
        }
        set.add(range);
    }
}

std::vector<AddressRange> expose_ranges(const RangeSet &set) {
    std::vector<AddressRange> result;
    result.reserve(set.ranges().size());
    for (const ClosedRange &range : set.ranges()) {
        result.push_back(open_range(range));
    }
    return result;
}

[[nodiscard]] bool read_u64(const MemoryReader &memory,
                            std::uint64_t physical_address,
                            std::uint64_t &value) {
    std::array<std::uint8_t, 8> bytes{};
    if (!memory.read(physical_address, bytes.data(), bytes.size())) {
        return false;
    }
    value = 0;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        value |= static_cast<std::uint64_t>(bytes[index])
                 << static_cast<unsigned>(index * 8U);
    }
    return true;
}

[[nodiscard]] bool read_u64_pair(const MemoryReader &memory,
                                 std::uint64_t physical_address,
                                 std::uint64_t &first,
                                 std::uint64_t &second) {
    std::array<std::uint8_t, 16> bytes{};
    if (!memory.read(physical_address, bytes.data(), bytes.size())) {
        return false;
    }
    first = 0;
    second = 0;
    for (std::size_t index = 0; index < 8U; ++index) {
        first |= static_cast<std::uint64_t>(bytes[index])
                 << static_cast<unsigned>(index * 8U);
        second |= static_cast<std::uint64_t>(bytes[index + 8U])
                  << static_cast<unsigned>(index * 8U);
    }
    return true;
}

[[nodiscard]] std::uint64_t field(std::uint64_t value, unsigned low,
                                  unsigned high) noexcept {
    if (high == 63U) {
        return (value >> low) & (std::numeric_limits<std::uint64_t>::max() >> low);
    }
    const std::uint64_t width_mask =
        (std::uint64_t{1} << (high + 1U - low)) - 1U;
    return (value >> low) & width_mask;
}

[[nodiscard]] bool valid_entry_reserved(std::uint64_t raw) noexcept {
    return (raw & ~(kPtePpnMask | std::uint64_t{1})) == 0U;
}

void validate_atp_reserved(std::uint64_t raw, std::uint64_t address,
                           ErrorCode code, Status &status) {
    constexpr std::uint64_t kAtpReserved =
        ((std::uint64_t{1} << 16U) - 1U) << 44U;
    if ((raw & kAtpReserved) != 0U) {
        status.add(code, address,
                   "first-stage/PDT pointer contains non-zero reserved bits");
    }
}

[[nodiscard]] bool decode_entry(std::uint64_t raw, std::uint64_t &ppn,
                                ErrorCode reserved_code, ErrorCode invalid_code,
                                std::uint64_t address, Status &status) {
    if ((raw & 1U) == 0U) {
        status.add(invalid_code, address, "directory entry V bit is clear");
        return false;
    }
    if (!valid_entry_reserved(raw)) {
        status.add(reserved_code, address,
                   "directory entry has non-zero reserved bits");
        return false;
    }
    ppn = field(raw, 10U, 53U);
    return true;
}

[[nodiscard]] Pte decode_pte(std::uint64_t raw, bool first_stage,
                             std::uint64_t address, Status &status) {
    Pte pte;
    pte.valid = (raw & 1U) != 0U;
    if (!pte.valid) {
        return pte;
    }
    if ((raw & ~(kPtePpnMask | 0x3ffU)) != 0U) {
        status.add(ErrorCode::PteReservedBits, address,
                   "page-table entry has non-zero reserved high bits");
    }
    pte.read = (raw & (1U << 1U)) != 0U;
    pte.write = (raw & (1U << 2U)) != 0U;
    pte.execute = (raw & (1U << 3U)) != 0U;
    pte.user = (raw & (1U << 4U)) != 0U;
    pte.accessed = (raw & (1U << 6U)) != 0U;
    pte.dirty = (raw & (1U << 7U)) != 0U;
    pte.ppn = field(raw, 10U, 53U);
    pte.leaf = pte.read || pte.write || pte.execute;

    if (pte.write && !pte.read) {
        status.add(ErrorCode::PteReservedEncoding, address,
                   "leaf/non-leaf PTE encodes reserved R=0,W=1 combination");
    }
    if (pte.leaf) {
        if (first_stage && !pte.user) {
            status.add(ErrorCode::PteUserPermission, address,
                       "first-stage leaf must set U=1 for I/O translations");
        }
        if (!first_stage && pte.user) {
            status.add(ErrorCode::PteReservedEncoding, address,
                       "G-stage leaf must keep U=0");
        }
    } else {
        if (pte.user) {
            status.add(ErrorCode::PteReservedEncoding, address,
                       "non-leaf PTE must keep U=0");
        }
    }
    return pte;
}

[[nodiscard]] bool leaf_alignment_ok(std::uint64_t ppn, unsigned shift,
                                     std::uint64_t address, Status &status) {
    if (shift <= 12U) {
        return true;
    }
    const unsigned low_bits = shift - 12U;
    const std::uint64_t alignment_mask =
        (std::uint64_t{1} << low_bits) - 1U;
    if ((ppn & alignment_mask) != 0U) {
        status.add(ErrorCode::PteMisalignedSuperpage, address,
                   "superpage PPN is not aligned to its page size");
        return false;
    }
    return true;
}

[[nodiscard]] std::uint64_t sign_extended_root_base(unsigned width,
                                                    unsigned index,
                                                    unsigned root_shift) {
    const std::uint64_t upper_min =
        std::numeric_limits<std::uint64_t>::max() -
        ((std::uint64_t{1} << (width - 1U)) - 1U);
    if ((index & (1U << 8U)) == 0U) {
        return static_cast<std::uint64_t>(index) << root_shift;
    }
    return upper_min + (static_cast<std::uint64_t>(index - 256U) << root_shift);
}

using LeafVisitor = std::function<bool(const WalkLeafInternal &)>;

struct PageWalk {
    const MemoryReader &memory;
    Status &status;
    std::size_t &budget;
    bool first_stage{false};
    unsigned levels{0};
    unsigned top_shift{0};
    unsigned root_entries{0};
    LeafVisitor visitor;
    std::vector<std::uint64_t> path;
    bool stopped{false};

    [[nodiscard]] bool consume() {
        if (budget == 0U) {
            status.add(ErrorCode::PageTableBudgetExceeded, 0,
                       "page-table traversal budget exhausted");
            stopped = true;
            return false;
        }
        --budget;
        return true;
    }

    void walk_table(std::uint64_t table_pa, unsigned level,
                    std::uint64_t input_base) {
        if (stopped) {
            return;
        }
        if (std::find(path.begin(), path.end(), table_pa) != path.end()) {
            status.add(ErrorCode::PageTableCycle, table_pa,
                       "cycle detected in page-table traversal");
            return;
        }
        path.push_back(table_pa);

        const unsigned page_shift = 12U + 9U * (level - 1U);
        const std::uint64_t page_size = std::uint64_t{1} << page_shift;
        const unsigned entries =
            level == levels ? root_entries : 512U;

        for (unsigned index = 0; index < entries && !stopped; ++index) {
            if (!consume()) {
                break;
            }
            const std::uint64_t entry_pa =
                table_pa + static_cast<std::uint64_t>(index) * 8U;
            std::uint64_t raw = 0;
            if (!read_u64(memory, entry_pa, raw)) {
                const ErrorCode code =
                    !first_stage && level == levels
                        ? ErrorCode::GStageRootReadFault
                        : ErrorCode::PageTableReadFault;
                status.add(code, entry_pa,
                           "unable to read page-table entry");
                continue;
            }
            if ((raw & 1U) == 0U) {
                continue;
            }

            Pte pte = decode_pte(raw, first_stage, entry_pa, status);
            if (!pte.valid) {
                continue;
            }

            std::uint64_t child_base = input_base;
            if (level == levels) {
                if (first_stage) {
                    child_base =
                        sign_extended_root_base(top_shift + 9U, index,
                                                top_shift);
                } else {
                    child_base = static_cast<std::uint64_t>(index) << top_shift;
                }
            } else {
                child_base =
                    input_base +
                    (static_cast<std::uint64_t>(index) << page_shift);
            }

            if (pte.leaf) {
                if (!leaf_alignment_ok(pte.ppn, page_shift, entry_pa,
                                       status)) {
                    continue;
                }
                WalkLeafInternal leaf;
                leaf.input_begin = child_base;
                leaf.output_begin = pte.ppn << 12U;
                leaf.size = page_size;
                leaf.level = level;
                leaf.permissions =
                    Permissions{pte.read, pte.write, pte.execute, pte.user};
                if (!visitor(leaf)) {
                    stopped = true;
                }
            } else if (level > 1U) {
                const std::uint64_t child_pa = pte.ppn << 12U;
                walk_table(child_pa, level - 1U, child_base);
            } else {
                status.add(ErrorCode::PteReservedEncoding, entry_pa,
                           "leaf-level PTE is neither a leaf nor a table");
            }
        }
        path.pop_back();
    }
};

[[nodiscard]] Status walk_page_tables(const MemoryReader &memory, bool first_stage,
                                      unsigned levels, unsigned top_shift,
                                      unsigned root_entries,
                                      std::uint64_t root_pa,
                                      std::size_t &entry_budget,
                                      const LeafVisitor &visitor) {
    Status status;
    PageWalk walk{memory, status, entry_budget, first_stage, levels,
                  top_shift, root_entries, visitor, {}, false};
    walk.walk_table(root_pa, levels, 0U);
    return status;
}

[[nodiscard]] bool parse_first_stage(std::uint64_t raw, FirstStageContext &out,
                                     std::uint64_t address, Status &status,
                                     ErrorCode invalid_code,
                                     ErrorCode reserved_code) {
    const std::uint64_t mode_value = field(raw, 60U, 63U);
    out = FirstStageContext{};
    switch (mode_value) {
    case 0U:
        out.mode = FirstStageMode::Bare;
        break;
    case 8U:
        out.mode = FirstStageMode::Sv39;
        break;
    case 9U:
        out.mode = FirstStageMode::Sv48;
        break;
    default:
        status.add(invalid_code, address,
                   "unsupported first-stage page-table mode");
        return false;
    }
    validate_atp_reserved(raw, address, reserved_code, status);
    out.root_ppn = raw & kPpnMask;
    return true;
}

[[nodiscard]] bool parse_pdtp(std::uint64_t raw, ProcessDirectoryPointer &out,
                              std::uint64_t address, Status &status) {
    out = ProcessDirectoryPointer{};
    const std::uint64_t mode_value = field(raw, 60U, 63U);
    if (mode_value >= 1U && mode_value <= 3U) {
        out.mode = static_cast<PdtpMode>(mode_value);
    } else {
        status.add(ErrorCode::PdtpModeUnsupported, address,
                   "PDTV=1 requires a 1LVL, 2LVL, or 3LVL PDT");
        return false;
    }
    validate_atp_reserved(raw, address, ErrorCode::DeviceContextReservedBits,
                          status);
    out.root_ppn = raw & kPpnMask;
    return true;
}

[[nodiscard]] bool parse_ta(std::uint64_t raw, TranslationAttributes &out,
                            std::uint64_t address, Status &status,
                            ErrorCode invalid_code, ErrorCode reserved_code) {
    out = TranslationAttributes{};
    out.valid = (raw & 1U) != 0U;
    out.ens = (raw & (1U << 1U)) != 0U;
    out.sum = (raw & (1U << 2U)) != 0U;
    out.pscid = static_cast<std::uint32_t>(field(raw, 12U, 31U));
    if ((raw & ~(std::uint64_t{0x7} | (std::uint64_t{0xfffff} << 12U))) !=
        0U) {
        status.add(reserved_code, address,
                   "translation attributes contain non-zero reserved bits");
    }
    if (!out.valid) {
        status.add(invalid_code, address,
                   "translation attributes V bit is clear");
        return false;
    }
    return true;
}

[[nodiscard]] std::uint64_t extract_bits(std::uint64_t value,
                                         std::uint64_t mask) noexcept {
    std::uint64_t result = 0;
    unsigned out_bit = 0;
    while (mask != 0U) {
        const std::uint64_t bit = mask & (~mask + 1U);
        if ((value & bit) != 0U) {
            result |= std::uint64_t{1} << out_bit;
        }
        mask &= mask - 1U;
        ++out_bit;
    }
    return result;
}

[[nodiscard]] std::uint64_t deposit_bits(std::uint64_t value,
                                         std::uint64_t mask) noexcept {
    std::uint64_t result = 0;
    unsigned in_bit = 0;
    while (mask != 0U) {
        const std::uint64_t bit = mask & (~mask + 1U);
        if ((value & (std::uint64_t{1} << in_bit)) != 0U) {
            result |= bit;
        }
        mask &= mask - 1U;
        ++in_bit;
    }
    return result;
}

[[nodiscard]] unsigned popcount64(std::uint64_t value) noexcept {
    unsigned count = 0;
    while (value != 0U) {
        value &= value - 1U;
        ++count;
    }
    return count;
}

[[nodiscard]] bool domain_authorizes(const RangeSet &authorized,
                                     const ClosedRange &target) noexcept {
    return authorized.contains(target);
}

[[nodiscard]] bool read_msi_pte(const MemoryReader &memory,
                                const DeviceContext &device,
                                std::uint64_t index, std::uint64_t &first,
                                std::uint64_t &second, Status &status) {
    if (device.msiptp_mode != MsiptpMode::Flat) {
        return false;
    }
    const std::uint64_t base = device.msiptp_ppn << 12U;
    if (index > std::numeric_limits<std::uint64_t>::max() / 16U) {
        status.add(ErrorCode::MsiTableOverflow, base,
                   "MSI page-table index overflows address arithmetic");
        return false;
    }
    const std::uint64_t offset = index * 16U;
    std::uint64_t entry_pa = 0;
    if (!add_checked(base, offset, entry_pa)) {
        status.add(ErrorCode::MsiTableOverflow, base,
                   "MSI PTE physical address overflows");
        return false;
    }
    if (!read_u64_pair(memory, entry_pa, first, second)) {
        status.add(ErrorCode::MsiTableReadFault, entry_pa,
                   "unable to read 128-bit MSI PTE");
        return false;
    }
    return true;
}

[[nodiscard]] bool validate_msi_pte(const MemoryReader &, const DeviceContext &,
                                    const SecurityDomain &domain,
                                    std::uint64_t first, std::uint64_t second,
                                    std::uint64_t pte_address,
                                    bool require_valid, MsiTranslation &out,
                                    Status &status) {
    if ((first & 1U) == 0U) {
        if (require_valid) {
            status.add(ErrorCode::MsiPteInvalid, pte_address,
                       "MSI PTE V bit is clear");
            return false;
        }
        out.matched = false;
        return true;
    }

    const std::uint64_t mode_value = field(first, 1U, 2U);
    if (mode_value == static_cast<std::uint64_t>(MsiPteMode::BasicTranslate)) {
        if ((first & (std::uint64_t{1} << 63U)) != 0U) {
            status.add(ErrorCode::MsiPteReservedBits, pte_address,
                       "basic MSI PTE has C bit set");
        }
        const std::uint64_t allowed = kPtePpnMask | 0x7U;
        if ((first & ~allowed) != 0U) {
            status.add(ErrorCode::MsiPteReservedBits, pte_address,
                       "basic MSI PTE has non-zero reserved bits");
        }
        // The second doubleword is architecturally ignored in basic-translate
        // mode and is available to software.
        const std::uint64_t ppn = field(first, 10U, 53U);
        const std::uint64_t target = ppn << 12U;
        AddressRange target_range;
        if (!make_range(target, kPageSize, target_range)) {
            status.add(ErrorCode::AddressOverflow, target,
                       "MSI target address overflows");
            return false;
        }
        RangeSet authorized;
        for (const AddressRange &range : domain.authorized_imsic_ranges) {
            if (range_is_valid(range)) {
                authorized.add(range);
            }
        }
        if (!domain_authorizes(authorized, close_range(target_range))) {
            status.add(ErrorCode::MsiInterruptFileUnauthorized, target,
                       "MSI target interrupts-file page is outside the "
                       "security domain's authorized IMSIC ranges");
            return false;
        }
        out.matched = true;
        out.mode = MsiPteMode::BasicTranslate;
        out.interrupt_file_address = target;
        out.next_ppn = 0;
        out.next_id = 0;
        return true;
    }

    if (mode_value == static_cast<std::uint64_t>(MsiPteMode::Mrif)) {
        if ((first & (std::uint64_t{1} << 63U)) != 0U) {
            status.add(ErrorCode::MsiPteReservedBits, pte_address,
                       "MRIF MSI PTE has C bit set");
        }
        constexpr std::uint64_t kMrifAddressMask =
            (std::uint64_t{1} << 47U) - 1U;
        if ((field(first, 54U, 62U) != 0U) ||
            (field(first, 3U, 6U) != 0U)) {
            status.add(ErrorCode::MsiPteReservedBits, pte_address,
                       "MRIF MSI PTE first doubleword reserved bits are set");
        }
        const std::uint64_t mrif_address =
            (first & (kMrifAddressMask << 7U)) << 2U;
        const std::uint64_t allowed_second =
            kPtePpnMask | 0x3ffU | (std::uint64_t{1} << 60U);
        if ((second & ~allowed_second) != 0U) {
            status.add(ErrorCode::MsiPteReservedBits, pte_address,
                       "MRIF MSI PTE second doubleword reserved bits are set");
        }
        AddressRange target_range;
        if (!make_range(mrif_address, kPageSize, target_range)) {
            status.add(ErrorCode::AddressOverflow, mrif_address,
                       "MRIF target address overflows");
            return false;
        }
        RangeSet authorized;
        const std::vector<AddressRange> &source =
            domain.authorized_mrif_ranges.empty()
                ? domain.authorized_imsic_ranges
                : domain.authorized_mrif_ranges;
        for (const AddressRange &range : source) {
            if (range_is_valid(range)) {
                authorized.add(range);
            }
        }
        if (!domain_authorizes(authorized, close_range(target_range))) {
            status.add(ErrorCode::MsiInterruptFileUnauthorized, mrif_address,
                       "MRIF target is outside the authorized memory-resident "
                       "interrupt-file ranges");
            return false;
        }
        out.matched = true;
        out.mode = MsiPteMode::Mrif;
        out.interrupt_file_address = mrif_address;
        out.next_ppn = field(second, 10U, 53U);
        out.next_id = static_cast<std::uint16_t>(
            (field(second, 0U, 9U)) |
            (field(second, 60U, 60U) << 10U));
        return true;
    }

    status.add(ErrorCode::MsiPteModeUnsupported, pte_address,
               "MSI PTE mode is neither basic-translate (3) nor MRIF (1)");
    return false;
}

[[nodiscard]] bool msi_gpa_for_index(const DeviceContext &device,
                                     std::uint64_t index,
                                     std::uint64_t &gpa) noexcept {
    const std::uint64_t mask = device.msi_addr_mask;
    const std::uint64_t page =
        (device.msi_addr_pattern & ~mask) | deposit_bits(index, mask);
    gpa = page << 12U;
    return ((gpa >> 12U) & ~mask) ==
           (device.msi_addr_pattern & ~mask);
}

[[nodiscard]] std::vector<ClosedRange>
reachable_gpa_segments(const ClosedRange &gpa_range,
                       const std::vector<MsiPage> &msi_pages) {
    RangeSet msi_set;
    for (const MsiPage &page : msi_pages) {
        AddressRange range;
        if (make_range(page.gpa, kPageSize, range)) {
            msi_set.add(range);
        }
    }
    return msi_set.subtract(gpa_range);
}

struct Engine {
    const MemoryReader &memory;
    const AuditRequest &request;
    AuditReport report;
    RangeSet protected_ranges;
    RangeSet mmio_ranges;
    RangeSet authorized_mmio_ranges;
    RangeSet all_physical_ranges;
    std::map<std::string, SecurityDomain> domains;
    std::map<std::uint16_t, std::pair<std::string, std::uint64_t>> gscids;

    explicit Engine(const MemoryReader &reader, const AuditRequest &audit_request)
        : memory(reader), request(audit_request), report() {}

    void prepare_policy() {
        merge_range_set(protected_ranges,
                        request.policy.hypervisor_protected_ranges,
                        report.status);
        merge_range_set(mmio_ranges, request.policy.mmio_ranges,
                        report.status);
        merge_range_set(authorized_mmio_ranges,
                        request.policy.authorized_mmio_ranges,
                        report.status);
        for (const SecurityDomain &domain : request.security_domains) {
            if (domain.name.empty()) {
                report.status.add(ErrorCode::InvalidArgument, 0,
                                  "security domain name must not be empty");
                continue;
            }
            if (domains.find(domain.name) != domains.end()) {
                report.status.add(ErrorCode::DuplicateSecurityDomain, 0,
                                  "duplicate security domain name: " +
                                      domain.name);
                continue;
            }
            for (const AddressRange &range : domain.authorized_imsic_ranges) {
                if (!range_is_valid(range)) {
                    report.status.add(ErrorCode::InvalidArgument, range.begin,
                                      "invalid authorized IMSIC range");
                }
            }
            for (const AddressRange &range : domain.authorized_mrif_ranges) {
                if (!range_is_valid(range)) {
                    report.status.add(ErrorCode::InvalidArgument, range.begin,
                                      "invalid authorized MRIF range");
                }
            }
            domains.emplace(domain.name, domain);
        }
    }

    void check_gscid(const DeviceAuditResult &device) {
        if (!device.context_valid || !device.context.gstage_enabled()) {
            return;
        }
        const std::uint64_t signature =
            (device.context.iohgatp_ppn << 4U) |
            static_cast<std::uint64_t>(device.context.iohgatp_mode);
        const auto found = gscids.find(device.context.gscid);
        if (found == gscids.end()) {
            gscids.emplace(device.context.gscid,
                           std::make_pair(device.security_domain, signature));
            return;
        }
        if (found->second.first != device.security_domain) {
            report.status.add(
                ErrorCode::GscidConflict, device.device_id,
                "GSCID is shared by devices in different security domains");
        } else if (found->second.second != signature) {
            report.status.add(
                ErrorCode::GscidConflict, device.device_id,
                "devices sharing a GSCID use different second-stage tables");
        }
    }

    void record_physical(DeviceAuditResult &device,
                         const ClosedRange &physical,
                         const ClosedRange &input, bool msi,
                         std::uint64_t msi_index) {
        if (!closed_valid(physical)) {
            return;
        }

        if (protected_ranges.intersects(physical)) {
            report.status.add(ErrorCode::ProtectedRangeViolation,
                              physical.begin,
                              "mapped physical range overlaps a hypervisor "
                              "protected range");
        }
        const std::vector<ClosedRange> mmio_parts =
            mmio_ranges.intersections(physical);
        for (const ClosedRange &mmio_part : mmio_parts) {
            const std::vector<ClosedRange> unauthorized =
                authorized_mmio_ranges.subtract(mmio_part);
            if (!unauthorized.empty()) {
                report.status.add(ErrorCode::UnauthorizedMmio,
                                  unauthorized.front().begin,
                                  "mapped MMIO range is not fully authorized");
            }
        }

        device.reachable_physical_ranges.push_back(open_range(physical));
        device.mappings.push_back(PhysicalMapping{
            device.device_id, device.security_domain, input.begin,
            physical.begin, physical.last - physical.begin + 1U, msi,
            msi_index});
        all_physical_ranges.add(physical);
    }

    void map_non_msi_guest(const ClosedRange &guest,
                           const ClosedRange &input,
                           const std::vector<WalkLeafInternal> &g_leaves,
                           DeviceAuditResult &device) {
        if (!closed_valid(guest)) {
            return;
        }
        if (g_leaves.empty()) {
            record_physical(device, guest, input, false, 0);
            return;
        }
        for (const WalkLeafInternal &leaf : g_leaves) {
            AddressRange leaf_range;
            if (!make_range(leaf.input_begin, leaf.size, leaf_range)) {
                continue;
            }
            const ClosedRange intersection =
                closed_intersection(guest, close_range(leaf_range));
            if (!closed_valid(intersection)) {
                continue;
            }
            std::uint64_t physical_begin = 0;
            if (!add_checked(leaf.output_begin,
                             intersection.begin - leaf.input_begin,
                             physical_begin)) {
                report.status.add(ErrorCode::AddressOverflow,
                                  leaf.output_begin,
                                  "G-stage output address overflows");
                continue;
            }
            ClosedRange physical{physical_begin,
                                 physical_begin +
                                     (intersection.last - intersection.begin)};
            if (physical.last < physical.begin) {
                report.status.add(ErrorCode::AddressOverflow,
                                  physical_begin,
                                  "physical mapping wraps around 64-bit space");
                continue;
            }
            ClosedRange translated_input = input;
            if (intersection.begin > guest.begin) {
                const std::uint64_t delta =
                    intersection.begin - guest.begin;
                translated_input.begin += delta;
            }
            translated_input.last =
                translated_input.begin +
                (intersection.last - intersection.begin);
            record_physical(device, physical, translated_input, false, 0);
        }
    }

    void map_guest_range(const ClosedRange &guest, const ClosedRange &input,
                         const std::vector<WalkLeafInternal> &g_leaves,
                         const std::vector<MsiPage> &msi_pages,
                         DeviceAuditResult &device) {
        const std::vector<ClosedRange> segments =
            reachable_gpa_segments(guest, msi_pages);
        for (const ClosedRange &segment : segments) {
            map_non_msi_guest(segment, input, g_leaves, device);
        }
    }

    void add_msi_targets(const std::vector<MsiPage> &msi_pages,
                         const std::vector<ClosedRange> &reachable_guest,
                         bool all_guest_reachable,
                         DeviceAuditResult &device) {
        for (const MsiPage &page : msi_pages) {
            AddressRange page_range;
            if (!make_range(page.gpa, kPageSize, page_range)) {
                continue;
            }
            bool reachable = all_guest_reachable;
            if (!reachable) {
                for (const ClosedRange &guest : reachable_guest) {
                    if (closed_overlap(close_range(page_range), guest)) {
                        reachable = true;
                        break;
                    }
                }
            }
            if (!reachable) {
                continue;
            }
            AddressRange target_range;
            if (!make_range(page.target, kPageSize, target_range)) {
                report.status.add(ErrorCode::AddressOverflow, page.target,
                                  "MSI physical target range overflows");
                continue;
            }
            if (protected_ranges.intersects(close_range(target_range))) {
                report.status.add(ErrorCode::MsiTargetProtected, page.target,
                                  "MSI target overlaps a hypervisor protected "
                                  "range");
            }
            record_physical(device, close_range(target_range),
                            close_range(page_range), true, page.index);
        }
    }

    void scan_msi(const DeviceContext &device, const SecurityDomain &domain,
                  std::vector<MsiPage> &pages) {
        if (!device.msi_enabled()) {
            return;
        }
        if ((device.msi_addr_mask & ~kLow52Mask) != 0U ||
            (device.msi_addr_pattern & ~kLow52Mask) != 0U) {
            report.status.add(ErrorCode::MsiAddressMaskUnsupported, 0,
                              "MSI address mask/pattern exceeds 52 bits");
            return;
        }
        const unsigned address_bits = popcount64(device.msi_addr_mask);
        if (address_bits >= 63U) {
            report.status.add(ErrorCode::MsiAddressMaskUnsupported, 0,
                              "MSI address mask encodes too many index bits");
            return;
        }
        const std::uint64_t count = std::uint64_t{1} << address_bits;
        const std::uint64_t limit = std::min<std::uint64_t>(
            request.policy.max_msi_table_entries,
            static_cast<std::uint64_t>(kMaxMsiScanEntries));
        const std::uint64_t capped = std::min<std::uint64_t>(
            count, limit);
        if (capped != count) {
            report.status.add(
                ErrorCode::MsiTableOverflow, 0,
                "MSI table scan exceeds the configured entry budget");
        }

        for (std::uint64_t index = 0; index < capped; ++index) {
            std::uint64_t gpa = 0;
            if (!msi_gpa_for_index(device, index, gpa)) {
                continue;
            }
            std::uint64_t first = 0;
            std::uint64_t second = 0;
            if (!read_msi_pte(memory, device, index, first, second,
                              report.status)) {
                continue;
            }
            MsiTranslation translation;
            if (!validate_msi_pte(memory, device, domain, first, second,
                                  (device.msiptp_ppn << 12U) + index * 16U,
                                  false, translation, report.status)) {
                continue;
            }
            if (translation.matched) {
                pages.push_back(
                    MsiPage{gpa, translation.interrupt_file_address, index});
            }
        }
    }

    void audit_one(const DeviceSpec &spec, DeviceAuditResult &result) {
        const std::size_t diagnostic_start =
            report.status.diagnostics.size();
        result.device_id = spec.device_id;
        result.security_domain = spec.security_domain;

        const auto domain_it = domains.find(spec.security_domain);
        if (domain_it == domains.end()) {
            report.status.add(ErrorCode::SecurityDomainNotFound, 0,
                              "security domain not found: " +
                                  spec.security_domain);
        }

        Status walk_status =
            walk_device_context(memory, spec.ddtp, spec.device_id,
                                result.context);
        for (const Diagnostic &diagnostic : walk_status.diagnostics) {
            report.status.diagnostics.push_back(diagnostic);
        }
        result.context_valid = walk_status.ok();
        check_gscid(result);
        if (!result.context_valid || domain_it == domains.end()) {
            return;
        }
        const SecurityDomain &domain = domain_it->second;

        std::size_t budget = request.policy.max_page_table_entries;
        std::vector<WalkLeafInternal> g_leaves;
        if (result.context.gstage_enabled()) {
            Status g_status = walk_g_stage(
                memory, result.context.iohgatp_mode,
                result.context.iohgatp_ppn,
                [&g_leaves](const WalkLeaf &leaf) {
                    g_leaves.push_back(WalkLeafInternal{
                        leaf.input_begin, leaf.output_begin, leaf.size,
                        leaf.level, leaf.permissions});
                    return true;
                },
                budget);
            for (const Diagnostic &diagnostic : g_status.diagnostics) {
                report.status.diagnostics.push_back(diagnostic);
            }
        }

        std::vector<MsiPage> msi_pages;
        scan_msi(result.context, domain, msi_pages);

        std::vector<FirstStageContext> first_stages;
        if (result.context.tc.pdtv) {
            Status pdt_status =
                walk_process_directory(memory, result.context,
                                       result.processes);
            for (const Diagnostic &diagnostic : pdt_status.diagnostics) {
                report.status.diagnostics.push_back(diagnostic);
            }
            for (const ProcessContext &process : result.processes) {
                first_stages.push_back(process.fsc);
            }
        } else {
            first_stages.push_back(result.context.fsc);
        }

        bool any_first_stage = false;
        bool any_bare_first_stage = false;
        std::vector<ClosedRange> reachable_guest;
        std::vector<std::pair<ClosedRange, ClosedRange>> first_leaves;
        for (const FirstStageContext &first : first_stages) {
            if (first.mode == FirstStageMode::Bare) {
                any_bare_first_stage = true;
                continue;
            }
            any_first_stage = true;
            const unsigned levels =
                first.mode == FirstStageMode::Sv39 ? 3U : 4U;
            const unsigned top_shift =
                first.mode == FirstStageMode::Sv39 ? 30U : 39U;
            Status fs_status = walk_first_stage(
                memory, first,
                [&first_leaves, &reachable_guest](const WalkLeaf &leaf) {
                    AddressRange input;
                    AddressRange output;
                    if (!make_range(leaf.input_begin, leaf.size, input) ||
                        !make_range(leaf.output_begin, leaf.size, output)) {
                        return true;
                    }
                    first_leaves.emplace_back(close_range(input),
                                              close_range(output));
                    reachable_guest.push_back(close_range(output));
                    return true;
                },
                budget);
            for (const Diagnostic &diagnostic : fs_status.diagnostics) {
                report.status.diagnostics.push_back(diagnostic);
            }
            (void)levels;
            (void)top_shift;
        }

        const bool fsc_all_guest_reachable =
            any_bare_first_stage || !any_first_stage;
        if (fsc_all_guest_reachable && result.context.gstage_enabled()) {
            for (const WalkLeafInternal &leaf : g_leaves) {
                AddressRange gpa;
                if (!make_range(leaf.input_begin, leaf.size, gpa)) {
                    continue;
                }
                reachable_guest.push_back(close_range(gpa));
            }
        }

        if (any_first_stage) {
            for (const auto &pair : first_leaves) {
                const ClosedRange &input = pair.first;
                const ClosedRange &guest = pair.second;
                map_guest_range(guest, input, g_leaves, msi_pages, result);
            }
        }
        if (fsc_all_guest_reachable && result.context.gstage_enabled()) {
            for (const WalkLeafInternal &leaf : g_leaves) {
                AddressRange gpa;
                if (!make_range(leaf.input_begin, leaf.size, gpa)) {
                    continue;
                }
                const ClosedRange guest = close_range(gpa);
                map_guest_range(guest, guest, g_leaves, msi_pages, result);
            }
        }

        add_msi_targets(msi_pages, reachable_guest, fsc_all_guest_reachable,
                        result);
        RangeSet device_ranges;
        for (const AddressRange &range : result.reachable_physical_ranges) {
            if (range_is_valid(range)) {
                device_ranges.add(range);
            }
        }
        result.reachable_physical_ranges = expose_ranges(device_ranges);
        result.mapping_complete =
            report.status.diagnostics.size() == diagnostic_start;
    }

    AuditReport run() {
        prepare_policy();
        report.devices.reserve(request.devices.size());
        for (const DeviceSpec &spec : request.devices) {
            DeviceAuditResult result;
            audit_one(spec, result);
            report.devices.push_back(std::move(result));
        }
        report.reachable_physical_ranges = expose_ranges(all_physical_ranges);
        return report;
    }
};

} // namespace

void Status::add(ErrorCode code, std::uint64_t address, std::string message) {
    diagnostics.push_back(
        Diagnostic{code, address, std::move(message)});
}

bool range_is_valid(const AddressRange &range) noexcept {
    if (range.size == 0U) {
        return false;
    }
    return range.size - 1U <=
           std::numeric_limits<std::uint64_t>::max() - range.begin;
}

bool ranges_overlap(const AddressRange &left,
                    const AddressRange &right) noexcept {
    if (!range_is_valid(left) || !range_is_valid(right)) {
        return false;
    }
    return closed_overlap(close_range(left), close_range(right));
}

FlatMemory::FlatMemory(std::uint64_t size) : bytes_(size) {}

void FlatMemory::resize(std::uint64_t size) {
    bytes_.resize(static_cast<std::size_t>(size));
}

void FlatMemory::fill(std::uint8_t value) {
    std::fill(bytes_.begin(), bytes_.end(), value);
}

void FlatMemory::write(std::uint64_t physical_address, const void *source,
                       std::size_t size) {
    if (physical_address > bytes_.size() ||
        size > bytes_.size() - static_cast<std::size_t>(physical_address)) {
        return;
    }
    if (size == 0U) {
        return;
    }
    std::memcpy(bytes_.data() + static_cast<std::size_t>(physical_address),
                source, size);
}

void FlatMemory::write_u64(std::uint64_t physical_address,
                           std::uint64_t value) {
    std::array<std::uint8_t, 8> bytes{};
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<std::uint8_t>(
            value >> static_cast<unsigned>(index * 8U));
    }
    write(physical_address, bytes.data(), bytes.size());
}

bool FlatMemory::read(std::uint64_t physical_address, void *destination,
                      std::size_t size) const {
    if (physical_address > bytes_.size() ||
        size > bytes_.size() - static_cast<std::size_t>(physical_address)) {
        return false;
    }
    if (size == 0U) {
        return true;
    }
    std::memcpy(destination,
                bytes_.data() + static_cast<std::size_t>(physical_address),
                size);
    return true;
}

std::uint64_t FlatMemory::size() const noexcept {
    return static_cast<std::uint64_t>(bytes_.size());
}

std::uint8_t *FlatMemory::data() noexcept { return bytes_.data(); }

const std::uint8_t *FlatMemory::data() const noexcept { return bytes_.data(); }

Status parse_ddtp(std::uint64_t raw, Ddtp &out) {
    Status status;
    out = Ddtp{};
    out.raw = raw;
    const std::uint64_t mode_value = field(raw, 0U, 3U);
    if (mode_value <= 4U) {
        out.mode = static_cast<DdtpMode>(mode_value);
    } else {
        status.add(ErrorCode::InvalidDdtpMode, raw,
                   "ddtp.iommu_mode is reserved or custom");
        return status;
    }
    if ((raw & (1U << 4U)) != 0U) {
        status.add(ErrorCode::DdtpBusy, raw,
                   "ddtp.busy is set; configuration is not stable");
    }
    if ((raw & ~(kPtePpnMask | 0x1fU)) != 0U) {
        status.add(ErrorCode::DdtpReservedBits, raw,
                   "ddtp has non-zero reserved bits");
    }
    out.root_ppn = field(raw, 10U, 53U);
    if (out.mode == DdtpMode::Off) {
        status.add(ErrorCode::InvalidDdtpMode, raw,
                   "IOMMU Off mode does not permit DMA");
    } else if (out.mode == DdtpMode::Bare) {
        status.add(ErrorCode::DdtpBare, raw,
                   "ddtp Bare mode is an unsafe full passthrough");
    }
    return status;
}

Status parse_device_context(const std::uint64_t raw[8], DeviceContext &out) {
    Status status;
    out = DeviceContext{};
    std::copy(raw, raw + 8, out.raw);

    const std::uint64_t tc = raw[0];
    out.tc.valid = (tc & 1U) != 0U;
    out.tc.en_ats = (tc & (1U << 1U)) != 0U;
    out.tc.en_pri = (tc & (1U << 2U)) != 0U;
    out.tc.t2gpa = (tc & (1U << 3U)) != 0U;
    out.tc.dtf = (tc & (1U << 4U)) != 0U;
    out.tc.pdtv = (tc & (1U << 5U)) != 0U;
    out.tc.prpr = (tc & (1U << 6U)) != 0U;
    out.tc.dpe = (tc & (1U << 9U)) != 0U;
    out.tc.sbe = (tc & (1U << 10U)) != 0U;
    out.tc.sxl = (tc & (1U << 11U)) != 0U;
    if (!out.tc.valid) {
        status.add(ErrorCode::DeviceContextInvalid, 0,
                   "device context V bit is clear");
    }

    out.iohgatp_raw = raw[1];
    const std::uint64_t g_mode = field(raw[1], 60U, 63U);
    if (g_mode == 0U) {
        out.iohgatp_mode = GStageMode::Bare;
    } else if (g_mode == 8U) {
        out.iohgatp_mode = GStageMode::Sv39x4;
    } else if (g_mode == 9U) {
        out.iohgatp_mode = GStageMode::Sv48x4;
    } else {
        status.add(ErrorCode::IohgatpModeUnsupported, 8U,
                   "unsupported iohgatp second-stage mode");
    }
    out.gscid = static_cast<std::uint16_t>(field(raw[1], 44U, 59U));
    out.iohgatp_ppn = raw[1] & kPpnMask;

    (void)parse_ta(raw[2], out.ta, 16U, status,
                   ErrorCode::DeviceContextInvalid,
                   ErrorCode::DeviceContextReservedBits);

    if (out.tc.pdtv) {
        (void)parse_pdtp(raw[3], out.pdtp, 24U, status);
        out.fsc = FirstStageContext{};
    } else {
        (void)parse_first_stage(raw[3], out.fsc, 24U, status,
                                ErrorCode::FirstStageModeUnsupported,
                                ErrorCode::DeviceContextReservedBits);
        out.pdtp = ProcessDirectoryPointer{};
    }

    const std::uint64_t msi_mode = field(raw[4], 60U, 63U);
    if (msi_mode == 0U) {
        out.msiptp_mode = MsiptpMode::Off;
    } else if (msi_mode == 1U) {
        out.msiptp_mode = MsiptpMode::Flat;
    } else {
        status.add(ErrorCode::MsiptpModeUnsupported, 32U,
                   "unsupported msiptp mode");
    }
    out.msiptp_ppn = raw[4] & kPpnMask;
    validate_atp_reserved(raw[4], 32U, ErrorCode::DeviceContextReservedBits,
                          status);
    out.msi_addr_mask = raw[5];
    out.msi_addr_pattern = raw[6];
    if ((raw[5] & ~kLow52Mask) != 0U || (raw[6] & ~kLow52Mask) != 0U) {
        status.add(ErrorCode::MsiAddressFieldReserved, 40U,
                   "MSI address mask/pattern has non-zero reserved bits");
    }
    if (raw[7] != 0U) {
        status.add(ErrorCode::DeviceContextReservedBits, 56U,
                   "extended device context reserved doubleword is non-zero");
    }

    const bool no_first_stage =
        !out.tc.pdtv && out.fsc.mode == FirstStageMode::Bare;
    if (out.iohgatp_mode == GStageMode::Bare && no_first_stage) {
        status.add(ErrorCode::BarePassthroughRejected, 8U,
                   "iohgatp.MODE=Bare and fsc.MODE=Bare is full passthrough");
    }
    if (out.iohgatp_mode == GStageMode::Bare &&
        out.msiptp_mode != MsiptpMode::Off) {
        status.add(ErrorCode::MsiWithoutGStage, 8U,
                   "MSI page tables require a non-Bare G-stage");
    }
    return status;
}

Status parse_process_context(const std::uint64_t raw[8],
                             std::uint32_t process_id,
                             const DeviceContext &device,
                             ProcessContext &out) {
    Status status;
    out = ProcessContext{};
    std::copy(raw, raw + 8, out.raw);
    out.process_id = process_id;
    if (process_id > 0xfffffU) {
        status.add(ErrorCode::ProcessContextInvalid, process_id,
                   "process ID exceeds the 20-bit architectural limit");
    }
    (void)parse_ta(raw[0], out.ta, 0U, status,
                   ErrorCode::ProcessContextInvalid,
                   ErrorCode::ProcessContextReservedBits);
    (void)parse_first_stage(raw[1], out.fsc, 8U, status,
                            ErrorCode::ProcessContextInvalid,
                            ErrorCode::ProcessContextReservedBits);
    for (std::size_t index = 2U; index < 8U; ++index) {
        if (raw[index] != 0U) {
            status.add(ErrorCode::ProcessContextReservedBits,
                       static_cast<std::uint64_t>(index * 8U),
                       "process context reserved field is non-zero");
        }
    }
    if (device.iohgatp_mode == GStageMode::Bare &&
        out.fsc.mode == FirstStageMode::Bare) {
        status.add(ErrorCode::BarePassthroughRejected, 8U,
                   "process context has no first stage and G-stage is Bare");
    }
    return status;
}

Status walk_device_context(const MemoryReader &memory, std::uint64_t ddtp_raw,
                           std::uint32_t device_id, DeviceContext &out) {
    Status status;
    Ddtp ddtp;
    Status ddtp_status = parse_ddtp(ddtp_raw, ddtp);
    for (const Diagnostic &diagnostic : ddtp_status.diagnostics) {
        status.diagnostics.push_back(diagnostic);
    }
    if (!ddtp_status.ok()) {
        return status;
    }

    unsigned levels = 0;
    unsigned max_device_id = 0;
    switch (ddtp.mode) {
    case DdtpMode::OneLevel:
        levels = 1U;
        max_device_id = (1U << 6U) - 1U;
        break;
    case DdtpMode::TwoLevel:
        levels = 2U;
        max_device_id = (1U << 15U) - 1U;
        break;
    case DdtpMode::ThreeLevel:
        levels = 3U;
        max_device_id = (1U << 24U) - 1U;
        break;
    default:
        status.add(ErrorCode::InvalidDdtpMode, ddtp_raw,
                   "DDT mode cannot locate a device context");
        return status;
    }
    if (device_id > max_device_id) {
        status.add(ErrorCode::DeviceIdOutOfRange, device_id,
                   "device ID does not fit the selected DDT mode");
        return status;
    }

    std::uint64_t table_pa = ddtp.root_ppn << 12U;
    std::vector<std::uint64_t> visited_tables;
    unsigned level = levels;
    while (level >= 1U) {
        if (std::find(visited_tables.begin(), visited_tables.end(),
                      table_pa) != visited_tables.end()) {
            status.add(ErrorCode::PageTableCycle, table_pa,
                       "cycle detected in device-directory traversal");
            return status;
        }
        visited_tables.push_back(table_pa);
        const bool root = level == levels;
        unsigned width = 9U;
        unsigned shift = 0U;
        if (root) {
            shift = levels == 1U ? 0U : 6U + 9U * (levels - 2U);
            width = levels == 1U ? 6U : 9U;
        } else {
            shift = level == 1U ? 0U : 6U + 9U * (level - 2U);
            width = level == 1U ? 6U : 9U;
        }
        const unsigned index = (device_id >> shift) & ((1U << width) - 1U);
        if (level == 1U) {
            const std::uint64_t dc_pa =
                table_pa + static_cast<std::uint64_t>(index) * 64U;
            std::array<std::uint64_t, 8> context{};
            for (std::size_t word = 0; word < context.size(); ++word) {
                if (!read_u64(memory,
                              dc_pa + static_cast<std::uint64_t>(word) * 8U,
                              context[word])) {
                    status.add(ErrorCode::DeviceContextReadFault,
                               dc_pa + static_cast<std::uint64_t>(word) * 8U,
                               "unable to read device context");
                    return status;
                }
            }
            Status dc_status = parse_device_context(context.data(), out);
            for (const Diagnostic &diagnostic : dc_status.diagnostics) {
                status.diagnostics.push_back(diagnostic);
            }
            return status;
        }
        const std::uint64_t entry_pa =
            table_pa + static_cast<std::uint64_t>(index) * 8U;
        std::uint64_t raw = 0;
        if (!read_u64(memory, entry_pa, raw)) {
            status.add(ErrorCode::DdteReadFault, entry_pa,
                       "unable to read device-directory entry");
            return status;
        }
        std::uint64_t ppn = 0;
        if (!decode_entry(raw, ppn, ErrorCode::DdteReservedBits,
                          ErrorCode::DdteInvalid, entry_pa, status)) {
            return status;
        }
        table_pa = ppn << 12U;
        --level;
    }
    status.add(ErrorCode::DdteInvalid, table_pa,
               "device directory terminated without a context");
    return status;
}

Status walk_process_directory(const MemoryReader &memory,
                              const DeviceContext &device,
                              std::vector<ProcessContext> &out) {
    Status status;
    out.clear();
    if (!device.tc.pdtv) {
        return status;
    }
    const unsigned levels =
        static_cast<unsigned>(device.pdtp.mode);
    if (levels < 1U || levels > 3U) {
        status.add(ErrorCode::PdtpModeUnsupported, 24U,
                   "invalid PDT mode");
        return status;
    }

    std::size_t visited = 0;
    std::vector<std::uint64_t> path;
    std::function<void(std::uint64_t, unsigned, std::uint32_t)> walk;
    walk = [&](std::uint64_t table_pa, unsigned level,
               std::uint32_t process_prefix) {
        if (visited >= kMaxPdtEntries) {
            status.add(ErrorCode::PageTableBudgetExceeded, table_pa,
                       "PDT traversal budget exhausted");
            return;
        }
        if (std::find(path.begin(), path.end(), table_pa) != path.end()) {
            status.add(ErrorCode::PageTableCycle, table_pa,
                       "cycle detected in PDT traversal");
            return;
        }
        path.push_back(table_pa);

        const bool root = level == levels;
        unsigned width = 9U;
        unsigned shift = 0U;
        if (root) {
            shift = levels == 1U ? 0U : 6U + 9U * (levels - 2U);
            width = levels == 1U ? 6U : (levels == 3U ? 5U : 9U);
        } else {
            shift = level == 1U ? 0U : 6U + 9U * (level - 2U);
            width = level == 1U ? 6U : 9U;
        }
        const unsigned entries = 1U << width;
        for (unsigned index = 0; index < entries; ++index) {
            ++visited;
            if (level == 1U) {
                const std::uint64_t pc_pa =
                    table_pa + static_cast<std::uint64_t>(index) * 64U;
                std::uint64_t ta_word = 0;
                if (!read_u64(memory, pc_pa, ta_word)) {
                    status.add(ErrorCode::ProcessContextReadFault, pc_pa,
                               "unable to read process-context TA");
                    continue;
                }
                if ((ta_word & 1U) == 0U) {
                    continue;
                }
                std::array<std::uint64_t, 8> context{};
                context[0] = ta_word;
                bool read_ok = true;
                for (std::size_t word = 1U; word < context.size(); ++word) {
                    if (!read_u64(memory,
                                  pc_pa +
                                      static_cast<std::uint64_t>(word) * 8U,
                                  context[word])) {
                        status.add(
                            ErrorCode::ProcessContextReadFault,
                            pc_pa + static_cast<std::uint64_t>(word) * 8U,
                            "unable to read process context");
                        read_ok = false;
                        break;
                    }
                }
                if (!read_ok) {
                    continue;
                }
                const std::uint32_t process_id =
                    process_prefix | index;
                ProcessContext process;
                Status pc_status = parse_process_context(
                    context.data(), process_id, device, process);
                for (const Diagnostic &diagnostic : pc_status.diagnostics) {
                    status.diagnostics.push_back(diagnostic);
                }
                if (pc_status.ok()) {
                    out.push_back(process);
                }
                continue;
            }
            const std::uint64_t entry_pa =
                table_pa + static_cast<std::uint64_t>(index) * 8U;
            std::uint64_t raw = 0;
            if (!read_u64(memory, entry_pa, raw)) {
                status.add(ErrorCode::PdtReadFault, entry_pa,
                           "unable to read process-directory entry");
                continue;
            }
            if ((raw & 1U) == 0U) {
                continue;
            }
            std::uint64_t ppn = 0;
            if (!decode_entry(raw, ppn, ErrorCode::PdteReservedBits,
                              ErrorCode::PdteInvalid, entry_pa, status)) {
                continue;
            }
            const std::uint32_t process_id =
                process_prefix |
                (static_cast<std::uint32_t>(index) << shift);
            walk(ppn << 12U, level - 1U, process_id);
        }
        path.pop_back();
    };

    walk(device.pdtp.root_ppn << 12U, levels, 0U);
    if (out.empty()) {
        status.add(ErrorCode::PdtNoValidProcess, 24U,
                   "PDT contains no valid process context");
    }
    return status;
}

Status walk_first_stage(const MemoryReader &memory,
                        FirstStageContext context,
                        const std::function<bool(const WalkLeaf &)> &visitor,
                        std::size_t &entry_budget) {
    if (context.mode == FirstStageMode::Bare) {
        return Status{};
    }
    if (context.mode != FirstStageMode::Sv39 &&
        context.mode != FirstStageMode::Sv48) {
        Status status;
        status.add(ErrorCode::FirstStageModeUnsupported, 0,
                   "first-stage context uses an unsupported mode");
        return status;
    }
    const unsigned levels =
        context.mode == FirstStageMode::Sv39 ? 3U : 4U;
    const unsigned top_shift =
        context.mode == FirstStageMode::Sv39 ? 30U : 39U;
    const LeafVisitor internal_visitor =
        [&visitor](const WalkLeafInternal &leaf) {
            return visitor(WalkLeaf{leaf.input_begin, leaf.output_begin,
                                    leaf.size, leaf.level,
                                    leaf.permissions});
        };
    return walk_page_tables(memory, true, levels, top_shift, 512U,
                            context.root_ppn << 12U, entry_budget,
                            internal_visitor);
}

Status walk_g_stage(const MemoryReader &memory, GStageMode mode,
                    std::uint64_t root_ppn,
                    const std::function<bool(const WalkLeaf &)> &visitor,
                    std::size_t &entry_budget) {
    if (mode == GStageMode::Bare) {
        return Status{};
    }
    Status status;
    if (mode != GStageMode::Sv39x4 && mode != GStageMode::Sv48x4) {
        status.add(ErrorCode::IohgatpModeUnsupported, root_ppn << 12U,
                   "unsupported G-stage mode");
        return status;
    }
    if ((root_ppn & 3U) != 0U) {
        status.add(ErrorCode::GStageRootMisaligned, root_ppn << 12U,
                   "G-stage root must be aligned to 16 KiB (PPN[1:0]=0)");
        return status;
    }
    const unsigned levels = mode == GStageMode::Sv39x4 ? 3U : 4U;
    const unsigned top_shift = mode == GStageMode::Sv39x4 ? 30U : 39U;
    const LeafVisitor internal_visitor =
        [&visitor](const WalkLeafInternal &leaf) {
            return visitor(WalkLeaf{leaf.input_begin, leaf.output_begin,
                                    leaf.size, leaf.level,
                                    leaf.permissions});
        };
    Status walk_status =
        walk_page_tables(memory, false, levels, top_shift, 2048U,
                         root_ppn << 12U, entry_budget, internal_visitor);
    for (const Diagnostic &diagnostic : walk_status.diagnostics) {
        status.diagnostics.push_back(diagnostic);
    }
    return status;
}

Status match_msi_address(const DeviceContext &device, std::uint64_t gpa,
                         MsiMatch &out) {
    Status status;
    out = MsiMatch{};
    if (!device.msi_enabled()) {
        return status;
    }
    if ((device.msi_addr_mask & ~kLow52Mask) != 0U ||
        (device.msi_addr_pattern & ~kLow52Mask) != 0U) {
        status.add(ErrorCode::MsiAddressMaskUnsupported, 0,
                   "MSI address mask/pattern exceeds 52 bits");
        return status;
    }
    const std::uint64_t page = gpa >> 12U;
    if ((page & ~device.msi_addr_mask) !=
        (device.msi_addr_pattern & ~device.msi_addr_mask)) {
        return status;
    }
    if (popcount64(device.msi_addr_mask) >= 63U) {
        status.add(ErrorCode::MsiAddressMaskUnsupported, 0,
                   "MSI address mask encodes too many index bits");
        return status;
    }
    out.matched = true;
    out.index = extract_bits(page, device.msi_addr_mask);
    return status;
}

Status translate_msi(const MemoryReader &memory, const DeviceContext &device,
                     const SecurityDomain &domain, std::uint64_t gpa,
                     MsiTranslation &out) {
    Status status;
    out = MsiTranslation{};
    MsiMatch match;
    Status match_status = match_msi_address(device, gpa, match);
    for (const Diagnostic &diagnostic : match_status.diagnostics) {
        status.diagnostics.push_back(diagnostic);
    }
    if (!match_status.ok() || !match.matched) {
        return status;
    }
    std::uint64_t first = 0;
    std::uint64_t second = 0;
    if (!read_msi_pte(memory, device, match.index, first, second, status)) {
        return status;
    }
    out.index = match.index;
    (void)validate_msi_pte(memory, device, domain, first, second,
                           (device.msiptp_ppn << 12U) + match.index * 16U,
                           true, out, status);
    return status;
}

AuditReport audit(const MemoryReader &memory, const AuditRequest &request) {
    Engine engine(memory, request);
    return engine.run();
}

const char *error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None:
        return "None";
    case ErrorCode::InvalidArgument:
        return "InvalidArgument";
    case ErrorCode::InvalidDdtpMode:
        return "InvalidDdtpMode";
    case ErrorCode::DdtpBare:
        return "DdtpBare";
    case ErrorCode::DdtpBusy:
        return "DdtpBusy";
    case ErrorCode::DdtpReservedBits:
        return "DdtpReservedBits";
    case ErrorCode::DeviceIdOutOfRange:
        return "DeviceIdOutOfRange";
    case ErrorCode::DdteReadFault:
        return "DdteReadFault";
    case ErrorCode::DdteInvalid:
        return "DdteInvalid";
    case ErrorCode::DdteReservedBits:
        return "DdteReservedBits";
    case ErrorCode::DeviceContextReadFault:
        return "DeviceContextReadFault";
    case ErrorCode::DeviceContextInvalid:
        return "DeviceContextInvalid";
    case ErrorCode::DeviceContextReservedBits:
        return "DeviceContextReservedBits";
    case ErrorCode::FirstStageModeUnsupported:
        return "FirstStageModeUnsupported";
    case ErrorCode::IohgatpModeUnsupported:
        return "IohgatpModeUnsupported";
    case ErrorCode::MsiptpModeUnsupported:
        return "MsiptpModeUnsupported";
    case ErrorCode::MsiAddressFieldReserved:
        return "MsiAddressFieldReserved";
    case ErrorCode::BarePassthroughRejected:
        return "BarePassthroughRejected";
    case ErrorCode::MsiWithoutGStage:
        return "MsiWithoutGStage";
    case ErrorCode::PdtpModeUnsupported:
        return "PdtpModeUnsupported";
    case ErrorCode::PdtReadFault:
        return "PdtReadFault";
    case ErrorCode::PdteInvalid:
        return "PdteInvalid";
    case ErrorCode::PdteReservedBits:
        return "PdteReservedBits";
    case ErrorCode::ProcessContextReadFault:
        return "ProcessContextReadFault";
    case ErrorCode::ProcessContextInvalid:
        return "ProcessContextInvalid";
    case ErrorCode::ProcessContextReservedBits:
        return "ProcessContextReservedBits";
    case ErrorCode::PdtNoValidProcess:
        return "PdtNoValidProcess";
    case ErrorCode::GStageRootMisaligned:
        return "GStageRootMisaligned";
    case ErrorCode::GStageRootReadFault:
        return "GStageRootReadFault";
    case ErrorCode::PageTableReadFault:
        return "PageTableReadFault";
    case ErrorCode::PageTableCycle:
        return "PageTableCycle";
    case ErrorCode::PageTableBudgetExceeded:
        return "PageTableBudgetExceeded";
    case ErrorCode::PteReservedBits:
        return "PteReservedBits";
    case ErrorCode::PteReservedEncoding:
        return "PteReservedEncoding";
    case ErrorCode::PteMisalignedSuperpage:
        return "PteMisalignedSuperpage";
    case ErrorCode::PteUserPermission:
        return "PteUserPermission";
    case ErrorCode::AddressOverflow:
        return "AddressOverflow";
    case ErrorCode::ProtectedRangeViolation:
        return "ProtectedRangeViolation";
    case ErrorCode::UnauthorizedMmio:
        return "UnauthorizedMmio";
    case ErrorCode::MsiAddressMaskUnsupported:
        return "MsiAddressMaskUnsupported";
    case ErrorCode::MsiTableOverflow:
        return "MsiTableOverflow";
    case ErrorCode::MsiTableReadFault:
        return "MsiTableReadFault";
    case ErrorCode::MsiPteInvalid:
        return "MsiPteInvalid";
    case ErrorCode::MsiPteReservedBits:
        return "MsiPteReservedBits";
    case ErrorCode::MsiPteModeUnsupported:
        return "MsiPteModeUnsupported";
    case ErrorCode::MsiInterruptFileUnauthorized:
        return "MsiInterruptFileUnauthorized";
    case ErrorCode::MsiTargetProtected:
        return "MsiTargetProtected";
    case ErrorCode::GscidConflict:
        return "GscidConflict";
    case ErrorCode::DuplicateSecurityDomain:
        return "DuplicateSecurityDomain";
    case ErrorCode::SecurityDomainNotFound:
        return "SecurityDomainNotFound";
    }
    return "Unknown";
}

} // namespace riscv_iommu_audit
