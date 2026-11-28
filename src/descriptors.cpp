#include "smmuv3/verifier.h"

#include <algorithm>
#include <limits>
#include <sstream>

namespace smmuv3 {
namespace {

constexpr u64 kAddress52Mask = (u64{1} << 52U) - 1U;

struct Wide {
    u64 hi{0};
    u64 lo{0};
};

[[nodiscard]] Wide wide_add(u64 base, u64 size) noexcept {
    const u64 lo = base + size;
    return Wide{lo < base ? 1U : 0U, lo};
}

[[nodiscard]] Wide wide_value(u64 value) noexcept {
    return Wide{0U, value};
}

[[nodiscard]] bool wide_less(const Wide& lhs, const Wide& rhs) noexcept {
    return lhs.hi < rhs.hi || (lhs.hi == rhs.hi && lhs.lo < rhs.lo);
}

[[nodiscard]] bool wide_less_equal(const Wide& lhs,
                                   const Wide& rhs) noexcept {
    return !wide_less(rhs, lhs);
}

[[nodiscard]] Wide wide_min(const Wide& lhs, const Wide& rhs) noexcept {
    return wide_less(rhs, lhs) ? rhs : lhs;
}

[[nodiscard]] u64 wide_sub(const Wide& end, u64 begin) noexcept {
    if (end.hi == 0U) {
        return end.lo - begin;
    }
    if (begin == 0U) {
        return std::numeric_limits<u64>::max();
    }
    const u64 to_wrap = (std::numeric_limits<u64>::max() - begin) + 1U;
    return to_wrap + end.lo;
}

[[nodiscard]] u64 extract_bits(u64 value, unsigned high, unsigned low) noexcept {
    const unsigned width = high - low + 1U;
    const u64 mask = (width >= 64U) ? ~u64{0} : ((u64{1} << width) - 1U);
    return (value >> low) & mask;
}

[[nodiscard]] u64 load_le64(const u8* bytes) noexcept {
    u64 value = 0;
    for (unsigned i = 0; i < 8U; ++i) {
        value |= static_cast<u64>(bytes[i]) << (i * 8U);
    }
    return value;
}

[[nodiscard]] Granule granule_from_tg(unsigned tg) noexcept {
    switch (tg & 0x3U) {
        case 0U:
            return Granule::G4K;
        case 1U:
            return Granule::G64K;
        case 2U:
            return Granule::G16K;
        default:
            return Granule::Invalid;
    }
}

[[nodiscard]] unsigned ips_to_bits(unsigned ips) noexcept {
    static constexpr unsigned widths[8] = {32U, 36U, 40U, 42U,
                                           44U, 48U, 52U, 56U};
    return widths[ips & 0x7U];
}

[[nodiscard]] bool power_of_two(u64 value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

}  // namespace

Range Range::make(u64 base, u64 size) noexcept {
    Range range;
    range.base = base;
    range.size = size;
    return range;
}

bool Range::wraps() const noexcept {
    if (size == 0U) {
        return false;
    }
    const Wide end = wide_add(base, size);
    return end.hi != 0U && end.lo != 0U;
}

u64 Range::end_exclusive() const noexcept {
    const Wide end = wide_add(base, size);
    if (end.hi != 0U) {
        return std::numeric_limits<u64>::max();
    }
    return end.lo;
}

bool Range::contains(u64 address) const noexcept {
    if (size == 0U) {
        return false;
    }
    if (address < base) {
        return false;
    }
    const Wide end = wide_add(base, size);
    if (end.hi != 0U) {
        return true;
    }
    return address < end.lo;
}

bool Range::contains(const Range& other) const noexcept {
    if (other.size == 0U) {
        return true;
    }
    if (size == 0U) {
        return false;
    }
    if (other.base < base) {
        return false;
    }
    const Wide end = wide_add(base, size);
    const Wide other_end = wide_add(other.base, other.size);
    return wide_less_equal(other_end, end);
}

bool Range::overlaps(const Range& other) const noexcept {
    if (size == 0U || other.size == 0U) {
        return false;
    }
    const Wide end = wide_add(base, size);
    const Wide other_end = wide_add(other.base, other.size);
    return wide_less(wide_value(base), other_end) &&
           wide_less(wide_value(other.base), end);
}

Range Range::intersect(const Range& other) const noexcept {
    if (size == 0U || other.size == 0U) {
        return Range{};
    }
    const u64 begin = std::max(base, other.base);
    const Wide end =
        wide_min(wide_add(base, size), wide_add(other.base, other.size));
    if (wide_less_equal(end, wide_value(begin))) {
        return Range{};
    }
    return Range::make(begin, wide_sub(end, begin));
}

Range Range::clamp(u64 limit) const noexcept {
    if (limit == 0U) {
        return Range{};
    }
    return intersect(Range::make(0U, limit));
}

bool operator==(const Range& lhs, const Range& rhs) noexcept {
    if (lhs.size == 0U && rhs.size == 0U) {
        return true;
    }
    return lhs.base == rhs.base && lhs.size == rhs.size;
}

unsigned granule_page_shift(Granule granule) noexcept {
    switch (granule) {
        case Granule::G4K:
            return 12U;
        case Granule::G16K:
            return 14U;
        case Granule::G64K:
            return 16U;
        default:
            return 0U;
    }
}

Permissions Permissions::none() noexcept {
    return Permissions{};
}

Permissions Permissions::rw() noexcept {
    Permissions permissions;
    permissions.read = true;
    permissions.write = true;
    return permissions;
}

Permissions Permissions::rwx() noexcept {
    Permissions permissions = Permissions::rw();
    permissions.execute = true;
    return permissions;
}

Permissions Permissions::operator&(const Permissions& other) const noexcept {
    Permissions result;
    result.read = read && other.read;
    result.write = write && other.write;
    result.execute = execute && other.execute;
    return result;
}

bool Report::ok() const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.severity == Severity::Error ||
            diagnostic.severity == Severity::Critical) {
            return false;
        }
    }
    return true;
}

bool Report::has(ViolationType type) const noexcept {
    return count(type) != 0U;
}

std::size_t Report::count(ViolationType type) const noexcept {
    std::size_t result = 0;
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.type == type) {
            ++result;
        }
    }
    return result;
}

const Diagnostic* Report::first(ViolationType type) const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.type == type) {
            return &diagnostic;
        }
    }
    return nullptr;
}

const char* to_string(ViolationType type) noexcept {
    switch (type) {
        case ViolationType::StreamTableBaseMisaligned:
            return "StreamTableBaseMisaligned";
        case ViolationType::StreamTableConfigInvalid:
            return "StreamTableConfigInvalid";
        case ViolationType::StreamTableSizeOverflow:
            return "StreamTableSizeOverflow";
        case ViolationType::StreamTableEntryReadFault:
            return "StreamTableEntryReadFault";
        case ViolationType::StreamIdOutOfRange:
            return "StreamIdOutOfRange";
        case ViolationType::StreamTableEntryInvalid:
            return "StreamTableEntryInvalid";
        case ViolationType::StreamTableEntryReservedBits:
            return "StreamTableEntryReservedBits";
        case ViolationType::SteConfigBypassForbidden:
            return "SteConfigBypassForbidden";
        case ViolationType::SteConfigInvalid:
            return "SteConfigInvalid";
        case ViolationType::SteS1FormatInvalid:
            return "SteS1FormatInvalid";
        case ViolationType::SteS1ContextPointerMisaligned:
            return "SteS1ContextPointerMisaligned";
        case ViolationType::SteS1CdMaxOutOfRange:
            return "SteS1CdMaxOutOfRange";
        case ViolationType::SteS2ConfigInvalid:
            return "SteS2ConfigInvalid";
        case ViolationType::SteS2GranuleInvalid:
            return "SteS2GranuleInvalid";
        case ViolationType::SteS2T0SzInvalid:
            return "SteS2T0SzInvalid";
        case ViolationType::SteS2TtbMisaligned:
            return "SteS2TtbMisaligned";
        case ViolationType::SteS2AddressWidthInvalid:
            return "SteS2AddressWidthInvalid";
        case ViolationType::SteS2ReservedBits:
            return "SteS2ReservedBits";
        case ViolationType::L1StdReadFault:
            return "L1StdReadFault";
        case ViolationType::L1StdSpanInvalid:
            return "L1StdSpanInvalid";
        case ViolationType::L1StdL2PointerMisaligned:
            return "L1StdL2PointerMisaligned";
        case ViolationType::L1StdL2PointerOutOfRange:
            return "L1StdL2PointerOutOfRange";
        case ViolationType::L2StreamTableReadFault:
            return "L2StreamTableReadFault";
        case ViolationType::VmidCrossDomainConflict:
            return "VmidCrossDomainConflict";
        case ViolationType::CdTableBaseMisaligned:
            return "CdTableBaseMisaligned";
        case ViolationType::SsidOutOfRange:
            return "SsidOutOfRange";
        case ViolationType::CdTableReadFault:
            return "CdTableReadFault";
        case ViolationType::CdL1DescriptorReadFault:
            return "CdL1DescriptorReadFault";
        case ViolationType::CdL1DescriptorInvalid:
            return "CdL1DescriptorInvalid";
        case ViolationType::CdL1PointerMisaligned:
            return "CdL1PointerMisaligned";
        case ViolationType::CdInvalid:
            return "CdInvalid";
        case ViolationType::CdReservedBits:
            return "CdReservedBits";
        case ViolationType::CdEpd0Set:
            return "CdEpd0Set";
        case ViolationType::CdT0SzInvalid:
            return "CdT0SzInvalid";
        case ViolationType::CdTg0Invalid:
            return "CdTg0Invalid";
        case ViolationType::CdTtb0Misaligned:
            return "CdTtb0Misaligned";
        case ViolationType::CdIpsInvalid:
            return "CdIpsInvalid";
        case ViolationType::CdIpsOutOfRange:
            return "CdIpsOutOfRange";
        case ViolationType::PageTableReadFault:
            return "PageTableReadFault";
        case ViolationType::PageTableBaseMisaligned:
            return "PageTableBaseMisaligned";
        case ViolationType::PageTableDescriptorReservedBits:
            return "PageTableDescriptorReservedBits";
        case ViolationType::PageTableDescriptorInvalid:
            return "PageTableDescriptorInvalid";
        case ViolationType::PageTableAccessFlagFault:
            return "PageTableAccessFlagFault";
        case ViolationType::PageTableBlockInvalid:
            return "PageTableBlockInvalid";
        case ViolationType::PageTableContiguousInvalid:
            return "PageTableContiguousInvalid";
        case ViolationType::PageTableAddressOverflow:
            return "PageTableAddressOverflow";
        case ViolationType::Stage1TableStage2Fault:
            return "Stage1TableStage2Fault";
        case ViolationType::Stage1TablePermissionFault:
            return "Stage1TablePermissionFault";
        case ViolationType::Stage1TableProtected:
            return "Stage1TableProtected";
        case ViolationType::Stage2IpaOutOfRange:
            return "Stage2IpaOutOfRange";
        case ViolationType::Stage2TranslationFault:
            return "Stage2TranslationFault";
        case ViolationType::Stage2PermissionFault:
            return "Stage2PermissionFault";
        case ViolationType::Stage2OutputAddressOutOfRange:
            return "Stage2OutputAddressOutOfRange";
        case ViolationType::Stage2TableProtected:
            return "Stage2TableProtected";
        case ViolationType::PermissionWriteExecute:
            return "PermissionWriteExecute";
        case ViolationType::ProtectedMemoryOverlap:
            return "ProtectedMemoryOverlap";
        case ViolationType::ProtectedIpaOverlap:
            return "ProtectedIpaOverlap";
        case ViolationType::UnauthorizedMmio:
            return "UnauthorizedMmio";
        case ViolationType::AddressWrap:
            return "AddressWrap";
        case ViolationType::WalkLimitExceeded:
            return "WalkLimitExceeded";
        case ViolationType::InternalError:
            return "InternalError";
        default:
            return "Unknown";
    }
}

const char* to_string(Severity severity) noexcept {
    switch (severity) {
        case Severity::Info:
            return "info";
        case Severity::Warning:
            return "warning";
        case Severity::Error:
            return "error";
        case Severity::Critical:
            return "critical";
        default:
            return "unknown";
    }
}

std::optional<StreamTableGeometry> decode_stream_table_config(
    u64 stream_table_base, u64 stream_table_base_cfg, std::string* error) {
    auto fail = [error](const std::string& message)
        -> std::optional<StreamTableGeometry> {
        if (error != nullptr) {
            *error = message;
        }
        return std::nullopt;
    };

    const u64 base_address = stream_table_base & kAddress52Mask;
    constexpr u64 kStrtabBaseAllowed = kAddress52Mask | (u64{1} << 62U);
    if ((stream_table_base & ~kStrtabBaseAllowed) != 0U) {
        return fail("STRTAB_BASE has non-zero reserved bits");
    }
    if ((base_address & 0x3FU) != 0U) {
        return fail("STRTAB_BASE bits [5:0] must be zero");
    }

    constexpr u64 kStrtabBaseCfgAllowed =
        0x3FU | (u64{0x1F} << 6U) | (u64{0x3} << 16U);
    if ((stream_table_base_cfg & ~kStrtabBaseCfgAllowed) != 0U) {
        return fail("STRTAB_BASE_CFG has non-zero reserved bits");
    }

    const unsigned format =
        static_cast<unsigned>(extract_bits(stream_table_base_cfg, 17U, 16U));
    const unsigned log2_size =
        static_cast<unsigned>(extract_bits(stream_table_base_cfg, 5U, 0U));
    const unsigned split =
        static_cast<unsigned>(extract_bits(stream_table_base_cfg, 10U, 6U));

    if (format > 1U) {
        return fail("STRTAB_BASE_CFG.FMT is reserved");
    }
    if (log2_size > 40U) {
        return fail("LOG2SIZE is outside the supported 40-bit stream range");
    }

    StreamTableGeometry geometry;
    geometry.two_level = format == 1U;
    geometry.log2_size = log2_size;
    geometry.split = split;
    geometry.stream_count = u64{1} << log2_size;

    if (geometry.two_level) {
        if (split > log2_size || split > 30U) {
            return fail("SPLIT is out of range for LOG2SIZE");
        }
        const unsigned l1_index_bits = log2_size - split;
        geometry.l1_entries = u64{1} << l1_index_bits;
        const unsigned l1_bytes_shift = l1_index_bits + 3U;
        geometry.l1_table_size =
            (l1_bytes_shift >= 63U) ? 0U : (u64{1} << l1_bytes_shift);
        geometry.required_alignment =
            std::max<u64>(64U, geometry.l1_table_size);
        const unsigned l2_shift = split + 6U;
        if (l2_shift >= 63U) {
            return fail("SPLIT produces an unsupported L2 table size");
        }
        geometry.l2_table_size = u64{1} << l2_shift;
    } else {
        geometry.l1_entries = geometry.stream_count;
        const unsigned table_shift = log2_size + 6U;
        if (table_shift >= 63U) {
            return fail("LOG2SIZE produces an unsupported linear table size");
        }
        geometry.l1_table_size = u64{1} << table_shift;
        geometry.required_alignment = geometry.l1_table_size;
        geometry.l2_table_size = 0U;
    }

    if (geometry.required_alignment == 0U ||
        !power_of_two(geometry.required_alignment) ||
        geometry.required_alignment > (u64{1} << 52U)) {
        return fail("stream table alignment exceeds 52-bit PA space");
    }
    if ((base_address & (geometry.required_alignment - 1U)) != 0U) {
        std::ostringstream stream;
        stream << "STRTAB_BASE is not aligned to 0x" << std::hex
               << geometry.required_alignment;
        return fail(stream.str());
    }

    if (error != nullptr) {
        error->clear();
    }
    return geometry;
}

StreamTableEntryFields decode_ste(const DescriptorBytes& raw) {
    StreamTableEntryFields fields;
    for (unsigned i = 0; i < 8U; ++i) {
        fields.raw[i] = load_le64(raw.data() + (i * 8U));
    }

    const u64 word0 = fields.raw[0];
    const u64 word2 = fields.raw[2];
    const u64 word3 = fields.raw[3];

    fields.valid = (word0 & 0x1U) != 0U;
    fields.config = static_cast<unsigned>(extract_bits(word0, 3U, 1U));
    fields.s1_format = static_cast<unsigned>(extract_bits(word0, 5U, 4U));
    fields.s1_cd_max = static_cast<unsigned>(extract_bits(word0, 63U, 59U));
    fields.s1_context_ptr = word0 & (kAddress52Mask & ~u64{0x3FU});

    fields.s2_vmid = static_cast<u32>(word2 & 0xFFFFU);
    fields.s2_t0sz = static_cast<unsigned>(extract_bits(word2, 37U, 32U));
    fields.s2_granule = granule_from_tg(
        static_cast<unsigned>(extract_bits(word2, 47U, 46U)));
    fields.s2_ps = static_cast<unsigned>(extract_bits(word2, 50U, 48U));
    fields.s2_aa64 = extract_bits(word2, 51U, 51U) != 0U;
    fields.s2_ttb = word3 & (kAddress52Mask & ~u64{0xFU});

    fields.decode_ok = true;
    fields.error.clear();
    return fields;
}

ContextDescriptorFields decode_context_descriptor(
    const DescriptorBytes& raw) {
    ContextDescriptorFields fields;
    for (unsigned i = 0; i < 8U; ++i) {
        fields.raw[i] = load_le64(raw.data() + (i * 8U));
    }

    const u64 word0 = fields.raw[0];
    fields.valid = extract_bits(word0, 31U, 31U) != 0U;
    fields.epd0 = extract_bits(word0, 14U, 14U) != 0U;
    fields.epd1 = extract_bits(word0, 15U, 15U) != 0U;
    fields.t0sz = static_cast<unsigned>(extract_bits(word0, 5U, 0U));
    fields.tg0 = granule_from_tg(
        static_cast<unsigned>(extract_bits(word0, 7U, 6U)));
    fields.asid = static_cast<u16>(extract_bits(word0, 63U, 48U));
    fields.ips = static_cast<unsigned>(extract_bits(word0, 34U, 32U));
    fields.ips_bits = ips_to_bits(fields.ips);
    fields.aa64 = extract_bits(word0, 41U, 41U) != 0U;
    fields.ttb0 = fields.raw[1] & (kAddress52Mask & ~u64{0xFU});

    fields.decode_ok = true;
    fields.error.clear();
    return fields;
}

}  // namespace smmuv3
