#include "smmuv3/verifier.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace smmuv3 {
namespace {

constexpr u64 kAddress52Mask = (u64{1} << 52U) - 1U;
constexpr u64 kCdL2Entries = 1024U;
constexpr u64 kCdL2TableSize = kCdL2Entries * 64U;

struct StageConfig {
    Granule granule{Granule::Invalid};
    unsigned page_shift{0};
    unsigned index_bits{0};
    unsigned t0sz{0};
    unsigned input_bits{0};
    unsigned start_level{0};
    u64 table_base{0};
    unsigned output_bits{0};
};

struct StreamCtx {
    u32 stream_id{0};
    u32 security_domain{0};
    u64 ste_address{0};
    StreamTableEntryFields ste;
    bool has_s1{false};
    bool has_s2{false};
    bool valid{false};
    StageConfig s2;
};

struct S2PointResult {
    bool ok{false};
    u64 pa{0};
    Permissions permissions{};
    DescriptorRef leaf{};
    std::vector<DescriptorRef> chain;
    ViolationType failure{ViolationType::InternalError};
    std::string message;
};

struct S2Leaf {
    Range ipa;
    Range pa;
    Permissions permissions;
    unsigned level{0};
    u64 descriptor_pa{0};
    std::vector<DescriptorRef> chain;
};

[[nodiscard]] u64 load_le64(const u8* bytes) noexcept {
    u64 value = 0;
    for (unsigned i = 0; i < 8U; ++i) {
        value |= static_cast<u64>(bytes[i]) << (i * 8U);
    }
    return value;
}

[[nodiscard]] u64 table_size_bytes(Granule granule) noexcept {
    const unsigned shift = granule_page_shift(granule);
    return shift == 0U ? 0U : (u64{1} << shift);
}

[[nodiscard]] u64 entries_per_table(Granule granule) noexcept {
    const unsigned shift = granule_page_shift(granule);
    return shift < 3U ? 0U : (u64{1} << (shift - 3U));
}

[[nodiscard]] unsigned index_bits_for(Granule granule) noexcept {
    const unsigned shift = granule_page_shift(granule);
    return shift < 3U ? 0U : (shift - 3U);
}

[[nodiscard]] u64 input_limit(unsigned input_bits) noexcept {
    return input_bits >= 63U ? 0U : (u64{1} << input_bits);
}

[[nodiscard]] unsigned level_shift(const StageConfig& config,
                                   unsigned level) noexcept {
    return config.page_shift + config.index_bits * (3U - level);
}

[[nodiscard]] u64 leaf_size_for(const StageConfig& config,
                                unsigned level) noexcept {
    return u64{1} << level_shift(config, level);
}

[[nodiscard]] u64 output_address_mask(unsigned page_shift) noexcept {
    return kAddress52Mask & ~((u64{1} << page_shift) - 1U);
}

[[nodiscard]] bool valid_t0sz(unsigned t0sz) noexcept {
    return t0sz >= 16U && t0sz <= 32U;
}

[[nodiscard]] std::optional<StageConfig> make_stage_config(
    Granule granule, unsigned t0sz, u64 table_base,
    unsigned output_bits) noexcept {
    StageConfig config;
    config.granule = granule;
    config.page_shift = granule_page_shift(granule);
    if (config.page_shift == 0U || !valid_t0sz(t0sz) || output_bits < 12U ||
        output_bits > 56U) {
        return std::nullopt;
    }
    config.index_bits = index_bits_for(granule);
    config.t0sz = t0sz;
    config.input_bits = 64U - t0sz;
    config.table_base = table_base;
    config.output_bits = output_bits;

    unsigned covered = config.page_shift;
    unsigned used_levels = 0;
    while (covered < config.input_bits && used_levels < 4U) {
        covered += config.index_bits;
        ++used_levels;
    }
    config.start_level = (used_levels >= 4U) ? 0U : (4U - used_levels);
    if (granule == Granule::G64K && config.start_level < 1U) {
        config.start_level = 1U;
    }
    if (config.start_level > 3U) {
        return std::nullopt;
    }
    return config;
}

[[nodiscard]] Permissions stage1_permissions(u64 descriptor) noexcept {
    Permissions permissions;
    if ((descriptor & (u64{1} << 10U)) == 0U) {
        return permissions;
    }
    permissions.read = true;
    permissions.write = (descriptor & (u64{1} << 7U)) == 0U;
    const bool pxn = (descriptor & (u64{1} << 53U)) != 0U;
    const bool uxn = (descriptor & (u64{1} << 54U)) != 0U;
    permissions.execute = !pxn || !uxn;
    return permissions;
}

[[nodiscard]] Permissions stage2_permissions(u64 descriptor) noexcept {
    Permissions permissions;
    permissions.read = (descriptor & (u64{1} << 6U)) != 0U;
    permissions.write = (descriptor & (u64{1} << 7U)) != 0U;
    permissions.execute =
        (descriptor & ((u64{1} << 53U) | (u64{1} << 54U))) == 0U;
    return permissions;
}

[[nodiscard]] bool permissions_cover(const Permissions& available,
                                     const Permissions& required) noexcept {
    return (!required.read || available.read) &&
           (!required.write || available.write) &&
           (!required.execute || available.execute);
}

[[nodiscard]] bool leaf_is_page(unsigned level) noexcept {
    return level == 3U;
}

[[nodiscard]] bool leaf_is_block(unsigned level) noexcept {
    return level >= 1U && level <= 2U;
}

[[nodiscard]] std::string hex_value(u64 value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

class WalkEngine {
public:
    WalkEngine(const SmmuVerifierConfig& config, const MemoryReader& memory,
               Report& report, const StreamCtx& stream)
        : config_(config), memory_(memory), report_(report), stream_(stream) {}

    void set_context_descriptor(u64 address) noexcept { cd_address_ = address; }

    [[nodiscard]] bool verify_context(u32 ssid, bool nested,
                                      const StageConfig* s2);
    void walk_stage2_full(u32 ssid, const StageConfig& s2);
    [[nodiscard]] bool read_guest_bytes(
        u64 address, void* destination, std::size_t size, bool nested,
        u32 ssid, const StageConfig* s2,
        const std::vector<DescriptorRef>& prefix, const char* kind);
    [[nodiscard]] bool prepare_guest_table(
        u64 table_ia, u64 table_size, u64 alignment, bool nested, u32 ssid,
        const std::vector<DescriptorRef>& prefix,
        ViolationType alignment_type, const char* kind);

private:
    const SmmuVerifierConfig& config_;
    const MemoryReader& memory_;
    Report& report_;
    const StreamCtx& stream_;
    u64 cd_address_{0};
    std::size_t walked_entries_{0};
    bool walk_limit_reported_{false};
    std::set<std::pair<u64, bool>> prepared_guest_tables_;
    std::set<u64> prepared_stage2_tables_;
    std::set<std::pair<std::pair<u64, u64>, bool>> checked_contiguous_groups_;

    void add_diagnostic(ViolationType type, Severity severity,
                        std::string message, u32 ssid,
                        const Range& va, const Range& ipa, const Range& pa,
                        const std::vector<DescriptorRef>& descriptors);
    [[nodiscard]] bool consume_entry();
    [[nodiscard]] bool read_physical(u64 address, void* destination,
                                     std::size_t size) const;
    [[nodiscard]] bool read_physical_u64(u64 address, u64& value) const;

    [[nodiscard]] bool prepare_stage2_table(
        u64 table_pa, u64 table_size, u64 alignment, u32 ssid,
        const std::vector<DescriptorRef>& prefix);

    [[nodiscard]] S2PointResult translate_s2_point(
        const StageConfig& s2, u64 ipa, const Permissions& required,
        const std::vector<DescriptorRef>& prefix) const;

    [[nodiscard]] bool read_stage1_entry(
        u64 table_ia, unsigned index, unsigned level, bool nested, u32 ssid,
        const StageConfig* s2, const std::vector<DescriptorRef>& prefix,
        u64& descriptor, DescriptorRef& reference);

    [[nodiscard]] bool read_stage2_entry(
        u64 table_pa, unsigned index, unsigned level, u32 ssid,
        const std::vector<DescriptorRef>& prefix, u64& descriptor,
        DescriptorRef& reference);

    void walk_stage1_table(
        const StageConfig& s1, bool nested, const StageConfig* s2, u32 ssid,
        u64 table_ia, unsigned level, u64 va_base, Range query,
        std::vector<DescriptorRef>& chain);

    void walk_stage2_table(
        const StageConfig& s2, u64 table_pa, unsigned level, u64 ipa_base,
        Range query, bool require_coverage, u32 ssid,
        std::vector<DescriptorRef>& chain,
        const std::function<void(const S2Leaf&)>& callback);

    void emit_mapping(const StageConfig& output_config, bool nested, u32 ssid,
                      const Range& va, const Range& ipa, const Range& pa,
                      const Permissions& permissions, unsigned s1_level,
                      u64 s1_descriptor_pa, u64 s1_descriptor_ipa,
                      const S2Leaf* s2_leaf,
                      const std::vector<DescriptorRef>& chain);

    void check_protected_physical(const Range& pa, u32 ssid,
                                  const std::vector<DescriptorRef>& chain);
    void check_protected_ipa(const Range& ipa, u32 ssid,
                             const std::vector<DescriptorRef>& chain);
    void check_mmio(const Range& pa, u32 ssid,
                    const std::vector<DescriptorRef>& chain);

    void validate_contiguous(const StageConfig& config, u64 descriptor,
                             u64 descriptor_pa, u64 table_base, unsigned index,
                             unsigned level, bool nested, bool stage2, u32 ssid,
                             const StageConfig* s2,
                             const std::vector<DescriptorRef>& chain);
};

void WalkEngine::add_diagnostic(ViolationType type, Severity severity,
                                std::string message, u32 ssid, const Range& va,
                                const Range& ipa, const Range& pa,
                                const std::vector<DescriptorRef>& descriptors) {
    if (report_.diagnostics.size() >= config_.max_diagnostics) {
        return;
    }
    Diagnostic diagnostic;
    diagnostic.type = type;
    diagnostic.severity = severity;
    diagnostic.message = std::move(message);
    diagnostic.stream_id = stream_.stream_id;
    diagnostic.ssid = ssid;
    diagnostic.has_ssid = stream_.has_s1;
    diagnostic.security_domain = stream_.security_domain;
    diagnostic.stream_table_entry_address = stream_.ste_address;
    diagnostic.context_descriptor_address = cd_address_;
    diagnostic.va = va;
    diagnostic.ipa = ipa;
    diagnostic.pa = pa;
    diagnostic.descriptors = descriptors;
    report_.diagnostics.push_back(std::move(diagnostic));
}

bool WalkEngine::consume_entry() {
    if (walked_entries_ >= config_.max_walk_entries) {
        if (!walk_limit_reported_) {
            walk_limit_reported_ = true;
            add_diagnostic(ViolationType::WalkLimitExceeded, Severity::Error,
                           "SMMU page-table walk limit exceeded", 0U, Range{},
                           Range{}, Range{}, {});
        }
        return false;
    }
    ++walked_entries_;
    return true;
}

bool WalkEngine::read_physical(u64 address, void* destination,
                               std::size_t size) const {
    return memory_.read(address, destination, size);
}

bool WalkEngine::read_physical_u64(u64 address, u64& value) const {
    u8 bytes[8];
    if (!memory_.read(address, bytes, sizeof(bytes))) {
        return false;
    }
    value = load_le64(bytes);
    return true;
}

S2PointResult WalkEngine::translate_s2_point(
    const StageConfig& s2, u64 ipa, const Permissions& required,
    const std::vector<DescriptorRef>& prefix) const {
    S2PointResult result;
    result.chain = prefix;

    const u64 ipa_limit = input_limit(s2.input_bits);
    if (ipa_limit != 0U && ipa >= ipa_limit) {
        result.failure = ViolationType::Stage2IpaOutOfRange;
        result.message = "IPA is outside the S2 input-address range";
        return result;
    }

    const u64 output_limit = input_limit(s2.output_bits);
    const u64 table_size = table_size_bytes(s2.granule);
    const u64 entries = entries_per_table(s2.granule);
    u64 table = s2.table_base;

    for (unsigned level = s2.start_level; level <= 3U; ++level) {
        const unsigned shift = level_shift(s2, level);
        const u64 index = (ipa >> shift) & (entries - 1U);
        const u64 descriptor_address = table + (index * 8U);
        if (descriptor_address < table) {
            result.failure = ViolationType::PageTableAddressOverflow;
            result.message = "stage-2 descriptor address overflow";
            return result;
        }

        u64 descriptor = 0;
        if (!read_physical_u64(descriptor_address, descriptor)) {
            result.failure = ViolationType::PageTableReadFault;
            result.message = "cannot read a stage-2 page-table descriptor";
            result.chain.push_back(
                DescriptorRef{descriptor_address, descriptor_address, false,
                              level});
            return result;
        }

        result.chain.push_back(DescriptorRef{descriptor_address,
                                             descriptor_address, false, level});

        if ((descriptor & 0x1U) == 0U) {
            result.failure = ViolationType::Stage2TranslationFault;
            result.message = "stage-2 descriptor is invalid";
            return result;
        }

        if ((descriptor & 0x2U) == 0U) {
            if (level == 3U) {
                result.failure = ViolationType::Stage2TranslationFault;
                result.message = "table descriptor at stage-2 level 3";
                return result;
            }
            if ((descriptor & (u64{0x7F} << 52U)) != 0U) {
                result.failure = ViolationType::PageTableDescriptorReservedBits;
                result.message =
                    "stage-2 table descriptor has reserved bits set";
                return result;
            }
            const u64 raw_next =
                descriptor & output_address_mask(s2.page_shift);
            if ((raw_next & (table_size - 1U)) != 0U) {
                result.failure = ViolationType::PageTableBaseMisaligned;
                result.message = "stage-2 table descriptor is misaligned";
                return result;
            }
            const u64 next = raw_next;
            if (next == 0U ||
                (output_limit != 0U && next >= output_limit)) {
                result.failure = ViolationType::Stage2OutputAddressOutOfRange;
                result.message =
                    "stage-2 table base exceeds the configured PA width";
                return result;
            }
            table = next;
            continue;
        }

        if (!leaf_is_page(level) && !leaf_is_block(level)) {
            result.failure = ViolationType::PageTableBlockInvalid;
            result.message = "block descriptor is not permitted at this level";
            return result;
        }
        if ((descriptor & (u64{1} << 10U)) == 0U) {
            result.failure = ViolationType::PageTableAccessFlagFault;
            result.message = "stage-2 descriptor has AF=0";
            return result;
        }

        const u64 leaf_size = leaf_size_for(s2, level);
        const u64 raw_output =
            descriptor & output_address_mask(s2.page_shift);
        if ((raw_output & (leaf_size - 1U)) != 0U) {
            result.failure = ViolationType::PageTableDescriptorInvalid;
            result.message = "stage-2 block/page output is misaligned";
            return result;
        }
        const u64 leaf_base = ipa & ~(leaf_size - 1U);
        const u64 pa = raw_output + (ipa - leaf_base);
        if (pa < raw_output ||
            (output_limit != 0U && pa >= output_limit)) {
            result.failure = ViolationType::Stage2OutputAddressOutOfRange;
            result.message = "stage-2 output exceeds the configured PA width";
            return result;
        }

        const Permissions permissions = stage2_permissions(descriptor);
        if (!permissions_cover(permissions, required)) {
            result.failure = ViolationType::Stage2PermissionFault;
            result.message = "stage-2 leaf does not grant required access";
            return result;
        }

        result.ok = true;
        result.pa = pa;
        result.permissions = permissions;
        result.leaf = DescriptorRef{descriptor_address, descriptor_address,
                                    false, level};
        return result;
    }

    result.failure = ViolationType::Stage2TranslationFault;
    result.message = "stage-2 walk terminated without a leaf descriptor";
    return result;
}

bool WalkEngine::read_guest_bytes(
    u64 address, void* destination, std::size_t size, bool nested, u32 ssid,
    const StageConfig* s2, const std::vector<DescriptorRef>& prefix,
    const char* kind) {
    u64 physical = address;
    std::vector<DescriptorRef> chain = prefix;

    if (nested) {
        if (s2 == nullptr) {
            add_diagnostic(ViolationType::InternalError, Severity::Critical,
                           "nested access without a stage-2 configuration",
                           ssid, Range{}, Range::make(address, size), Range{},
                           chain);
            return false;
        }
        Permissions required;
        required.read = true;
        const S2PointResult point =
            translate_s2_point(*s2, address, required, prefix);
        if (!point.ok) {
            const ViolationType type =
                point.failure == ViolationType::Stage2PermissionFault
                    ? ViolationType::Stage1TablePermissionFault
                    : ViolationType::Stage1TableStage2Fault;
            add_diagnostic(
                type, Severity::Critical,
                std::string(kind) + ": " + point.message, ssid, Range{},
                Range::make(address, size), Range{}, point.chain);
            return false;
        }
        physical = point.pa;
        chain = point.chain;
    }

    if (!read_physical(physical, destination, size)) {
        add_diagnostic(ViolationType::PageTableReadFault, Severity::Error,
                       std::string("cannot read ") + kind, ssid, Range{},
                       Range::make(address, size), Range::make(physical, size),
                       chain);
        return false;
    }
    return true;
}

bool WalkEngine::prepare_guest_table(
    u64 table_ia, u64 table_size, u64 alignment, bool nested, u32 ssid,
    const std::vector<DescriptorRef>& prefix, ViolationType alignment_type,
    const char* kind) {
    if (alignment != 0U && (table_ia & (alignment - 1U)) != 0U) {
        add_diagnostic(alignment_type, Severity::Critical,
                       std::string(kind) + " base is misaligned", ssid, Range{},
                       Range::make(table_ia, table_size), Range{}, prefix);
    }
    if (Range::make(table_ia, table_size).wraps()) {
        add_diagnostic(ViolationType::AddressWrap, Severity::Critical,
                       std::string(kind) + " range wraps the 64-bit boundary",
                       ssid, Range{}, Range::make(table_ia, table_size), Range{},
                       prefix);
    }

    const std::pair<u64, bool> key{table_ia, nested};
    if (prepared_guest_tables_.find(key) != prepared_guest_tables_.end()) {
        return true;
    }
    prepared_guest_tables_.insert(key);

    if (nested) {
        for (const NamedRange& protected_ipa : config_.protected_ipa_regions) {
            const Range overlap =
                Range::make(table_ia, table_size).intersect(protected_ipa.range);
            if (!overlap.empty()) {
                add_diagnostic(ViolationType::Stage1TableProtected,
                               Severity::Critical,
                               std::string(kind) +
                                   " overlaps protected IPA region '" +
                                   protected_ipa.name + "'",
                               ssid, Range{}, overlap, Range{}, prefix);
            }
        }
    }

    if (!nested) {
        for (const NamedRange& protected_pa :
             config_.protected_physical_regions) {
            const Range overlap =
                Range::make(table_ia, table_size).intersect(protected_pa.range);
            if (!overlap.empty()) {
                add_diagnostic(ViolationType::Stage1TableProtected,
                               Severity::Critical,
                               std::string(kind) +
                                   " overlaps protected physical region '" +
                                   protected_pa.name + "'",
                               ssid, Range{}, Range{}, overlap, prefix);
            }
        }
        return true;
    }

    Permissions required;
    required.read = true;
    const u64 page_size = table_size_bytes(stream_.s2.granule);
    const u64 pages =
        page_size == 0U ? 1U : (table_size + page_size - 1U) / page_size;
    for (u64 page = 0; page < pages; ++page) {
        const u64 ia = table_ia + (page * page_size);
        const S2PointResult point =
            translate_s2_point(stream_.s2, ia, required, prefix);
        if (!point.ok) {
            const ViolationType type =
                point.failure == ViolationType::Stage2PermissionFault
                    ? ViolationType::Stage1TablePermissionFault
                    : ViolationType::Stage1TableStage2Fault;
            add_diagnostic(
                type, Severity::Critical,
                std::string(kind) + ": " + point.message, ssid, Range{},
                Range::make(ia, page_size), Range{}, point.chain);
            return false;
        }
        for (const NamedRange& protected_pa :
             config_.protected_physical_regions) {
            const Range translated = Range::make(point.pa, page_size);
            const Range overlap = translated.intersect(protected_pa.range);
            if (!overlap.empty()) {
                add_diagnostic(ViolationType::Stage1TableProtected,
                               Severity::Critical,
                               std::string(kind) +
                                   " translates into protected physical region '" +
                                   protected_pa.name + "'",
                               ssid, Range{}, Range::make(ia, page_size),
                               overlap, point.chain);
            }
        }
    }
    return true;
}

bool WalkEngine::prepare_stage2_table(
    u64 table_pa, u64 table_size, u64 alignment, u32 ssid,
    const std::vector<DescriptorRef>& prefix) {
    if (alignment != 0U && (table_pa & (alignment - 1U)) != 0U) {
        add_diagnostic(ViolationType::PageTableBaseMisaligned, Severity::Error,
                       "stage-2 table base is misaligned", ssid, Range{},
                       Range{}, Range::make(table_pa, table_size), prefix);
    }
    if (Range::make(table_pa, table_size).wraps()) {
        add_diagnostic(ViolationType::AddressWrap, Severity::Critical,
                       "stage-2 table range wraps the 64-bit boundary", ssid,
                       Range{}, Range{}, Range::make(table_pa, table_size),
                       prefix);
    }
    if (prepared_stage2_tables_.find(table_pa) !=
        prepared_stage2_tables_.end()) {
        return true;
    }
    prepared_stage2_tables_.insert(table_pa);

    for (const NamedRange& protected_pa : config_.protected_physical_regions) {
        const Range overlap =
            Range::make(table_pa, table_size).intersect(protected_pa.range);
        if (!overlap.empty()) {
            add_diagnostic(ViolationType::Stage2TableProtected,
                           Severity::Critical,
                           "stage-2 page table overlaps protected physical "
                           "region '" +
                               protected_pa.name + "'",
                           ssid, Range{}, Range{}, overlap, prefix);
        }
    }
    return true;
}

bool WalkEngine::read_stage1_entry(
    u64 table_ia, unsigned index, unsigned level, bool nested, u32 ssid,
    const StageConfig* s2, const std::vector<DescriptorRef>& prefix,
    u64& descriptor, DescriptorRef& reference) {
    const u64 address = table_ia + (static_cast<u64>(index) * 8U);
    if (address < table_ia) {
        add_diagnostic(ViolationType::PageTableAddressOverflow,
                       Severity::Critical,
                       "stage-1 descriptor address wraps", ssid, Range{},
                       Range::make(address, 8U), Range{}, prefix);
        return false;
    }

    u64 physical = address;
    std::vector<DescriptorRef> chain = prefix;
    if (nested) {
        if (s2 == nullptr) {
            add_diagnostic(ViolationType::InternalError, Severity::Critical,
                           "nested stage-1 walk without stage-2", ssid, Range{},
                           Range::make(address, 8U), Range{}, prefix);
            return false;
        }
        Permissions required;
        required.read = true;
        const S2PointResult point =
            translate_s2_point(*s2, address, required, prefix);
        if (!point.ok) {
            const ViolationType type =
                point.failure == ViolationType::Stage2PermissionFault
                    ? ViolationType::Stage1TablePermissionFault
                    : ViolationType::Stage1TableStage2Fault;
            add_diagnostic(
                type, Severity::Critical,
                "stage-1 page-table read: " + point.message, ssid, Range{},
                Range::make(address, 8U), Range{}, point.chain);
            return false;
        }
        physical = point.pa;
        chain = point.chain;
    }

    if (!read_physical_u64(physical, descriptor)) {
        add_diagnostic(ViolationType::PageTableReadFault, Severity::Error,
                       "cannot read stage-1 page-table descriptor", ssid,
                       Range{}, Range::make(address, 8U),
                       Range::make(physical, 8U), chain);
        return false;
    }

    reference.address = physical;
    reference.ipa = address;
    reference.has_ipa = nested;
    reference.level = level;
    return true;
}

bool WalkEngine::read_stage2_entry(
    u64 table_pa, unsigned index, unsigned level, u32 ssid,
    const std::vector<DescriptorRef>& prefix, u64& descriptor,
    DescriptorRef& reference) {
    const u64 address = table_pa + (static_cast<u64>(index) * 8U);
    if (address < table_pa) {
        add_diagnostic(ViolationType::PageTableAddressOverflow,
                       Severity::Critical,
                       "stage-2 descriptor address wraps", ssid, Range{},
                       Range{}, Range::make(address, 8U), prefix);
        return false;
    }
    if (!read_physical_u64(address, descriptor)) {
        add_diagnostic(ViolationType::PageTableReadFault, Severity::Error,
                       "cannot read stage-2 page-table descriptor", ssid,
                       Range{}, Range{}, Range::make(address, 8U), prefix);
        return false;
    }
    reference.address = address;
    reference.level = level;
    return true;
}

void WalkEngine::validate_contiguous(
    const StageConfig& config, u64 descriptor, u64 descriptor_pa,
    u64 table_base, unsigned index, unsigned level, bool nested, bool stage2,
    u32 ssid, const StageConfig* s2,
    const std::vector<DescriptorRef>& chain) {
    if ((descriptor & (u64{1} << 52U)) == 0U) {
        return;
    }
    if (!leaf_is_page(level)) {
        add_diagnostic(ViolationType::PageTableContiguousInvalid, Severity::Error,
                       "Contiguous hint is only valid on level-3 pages", ssid,
                       Range{}, Range{}, Range::make(descriptor_pa, 8U), chain);
        return;
    }

    const unsigned count =
        (config.granule == Granule::G16K) ? 8U : 16U;
    const u64 entries = entries_per_table(config.granule);
    const u64 group_start = (static_cast<u64>(index) / count) * count;
    const u64 group_end = group_start + count;
    const std::pair<std::pair<u64, u64>, bool> key{
        {table_base, group_start}, stage2};
    if (checked_contiguous_groups_.find(key) !=
        checked_contiguous_groups_.end()) {
        return;
    }
    checked_contiguous_groups_.insert(key);

    if (group_end > entries) {
        add_diagnostic(ViolationType::PageTableContiguousInvalid, Severity::Error,
                       "contiguous group extends past the page table", ssid,
                       Range{}, Range{}, Range::make(descriptor_pa, 8U), chain);
        return;
    }

    const u64 page_size = u64{1} << config.page_shift;
    const u64 group_size = static_cast<u64>(count) * page_size;
    const u64 output_mask = output_address_mask(config.page_shift);
    const u64 group_output = descriptor & output_mask;
    if ((group_output & (group_size - 1U)) != 0U) {
        add_diagnostic(
            ViolationType::PageTableContiguousInvalid, Severity::Error,
            "contiguous group output is not aligned to the group size", ssid,
            Range{}, Range{}, Range::make(group_output, group_size), chain);
        return;
    }

    for (u64 peer = group_start; peer < group_end; ++peer) {
        u64 peer_descriptor = 0;
        DescriptorRef peer_ref;
        bool ok = false;
        if (stage2) {
            ok = read_stage2_entry(table_base, static_cast<unsigned>(peer),
                                   level, ssid, chain, peer_descriptor,
                                   peer_ref);
        } else if (nested) {
            const u64 ia = table_base + (peer * 8U);
            if (s2 != nullptr) {
                Permissions required;
                required.read = true;
                const S2PointResult point =
                    translate_s2_point(*s2, ia, required, chain);
                if (point.ok) {
                    ok = read_physical_u64(point.pa, peer_descriptor);
                    peer_ref.address = point.pa;
                    peer_ref.ipa = ia;
                    peer_ref.has_ipa = true;
                    peer_ref.level = level;
                }
            }
        } else {
            const u64 pa = table_base + (peer * 8U);
            ok = read_physical_u64(pa, peer_descriptor);
            peer_ref.address = pa;
            peer_ref.level = level;
        }

        if (!ok) {
            add_diagnostic(ViolationType::PageTableContiguousInvalid,
                           Severity::Error,
                           "cannot read a contiguous-group peer descriptor",
                           ssid, Range{}, Range{},
                           Range::make(descriptor_pa, 8U), chain);
            return;
        }

        const u64 expected_output =
            group_output + ((peer - group_start) * page_size);
        const u64 peer_output = peer_descriptor & output_mask;
        const u64 attribute_mask = ~output_mask;
        if ((peer_descriptor & 0x3U) != 0x3U ||
            (peer_descriptor & (u64{1} << 52U)) == 0U ||
            peer_output != expected_output ||
            (peer_descriptor & attribute_mask) !=
                (descriptor & attribute_mask)) {
            add_diagnostic(
                ViolationType::PageTableContiguousInvalid, Severity::Error,
                "contiguous-group peer is inconsistent with its leader", ssid,
                Range{}, Range{},
                Range::make(peer_output, page_size), chain);
            return;
        }
    }
}

void WalkEngine::walk_stage1_table(
    const StageConfig& s1, bool nested, const StageConfig* s2, u32 ssid,
    u64 table_ia, unsigned level, u64 va_base, Range query,
    std::vector<DescriptorRef>& chain) {
    const u64 table_size = table_size_bytes(s1.granule);
    if (!prepare_guest_table(table_ia, table_size, table_size, nested, ssid,
                             chain, ViolationType::PageTableBaseMisaligned,
                             "stage-1 page table")) {
        return;
    }

    const u64 entries = entries_per_table(s1.granule);
    const unsigned shift = level_shift(s1, level);
    const u64 entry_span = u64{1} << shift;
    const u64 table_end = va_base + (entries * entry_span);

    const Range effective =
        query.intersect(Range::make(va_base, entries * entry_span));
    if (effective.empty() || effective.base >= table_end) {
        return;
    }

    u64 first = (effective.base - va_base) >> shift;
    const u64 last = ((effective.base + effective.size - 1U) - va_base) >> shift;
    if (first >= entries) {
        return;
    }
    const u64 last_index = (last < entries) ? last : (entries - 1U);
    unsigned output_limit_bits = s1.output_bits;
    if (nested) {
        output_limit_bits = config_.max_ipa_bits;
        if (s2 != nullptr && s2->input_bits < output_limit_bits) {
            output_limit_bits = s2->input_bits;
        }
    }
    const u64 output_limit = input_limit(output_limit_bits);

    for (u64 index = first; index <= last_index; ++index) {
        if (!consume_entry()) {
            return;
        }
        u64 descriptor = 0;
        DescriptorRef reference;
        if (!read_stage1_entry(table_ia, static_cast<unsigned>(index), level,
                               nested, ssid, s2, chain, descriptor,
                               reference)) {
            return;
        }
        if ((descriptor & 0x1U) == 0U) {
            continue;
        }

        const u64 entry_va_base = va_base + (index * entry_span);
        const Range entry_range = Range::make(entry_va_base, entry_span);
        const Range segment = entry_range.intersect(effective);
        if (segment.empty()) {
            continue;
        }

        if ((descriptor & 0x2U) == 0U) {
            if (level == 3U) {
                add_diagnostic(ViolationType::PageTableDescriptorInvalid,
                               Severity::Error,
                               "table descriptor at stage-1 level 3", ssid,
                               segment, Range{}, Range{}, chain);
                continue;
            }
            if ((descriptor & (u64{0x7F} << 52U)) != 0U) {
                add_diagnostic(ViolationType::PageTableDescriptorReservedBits,
                               Severity::Error,
                               "stage-1 table descriptor has reserved bits set",
                               ssid, segment, Range{}, Range{}, chain);
                continue;
            }
            const u64 next = descriptor & output_address_mask(s1.page_shift);
            if (next == 0U || (output_limit != 0U && next >= output_limit)) {
                add_diagnostic(
                    ViolationType::PageTableAddressOverflow, Severity::Error,
                    "stage-1 next-level table base exceeds address width",
                    ssid, segment, Range{}, Range::make(next, table_size),
                    chain);
                continue;
            }
            chain.push_back(reference);
            walk_stage1_table(s1, nested, s2, ssid, next, level + 1U,
                              entry_va_base, segment, chain);
            chain.pop_back();
            continue;
        }

        if (!leaf_is_page(level) && !leaf_is_block(level)) {
            add_diagnostic(ViolationType::PageTableBlockInvalid, Severity::Error,
                           "stage-1 block descriptor is not permitted here",
                           ssid, segment, Range{}, Range{}, chain);
            continue;
        }
        if ((descriptor & (u64{1} << 10U)) == 0U) {
            add_diagnostic(ViolationType::PageTableAccessFlagFault,
                           Severity::Error, "stage-1 descriptor has AF=0", ssid,
                           segment, Range{}, Range{}, chain);
            continue;
        }

        validate_contiguous(s1, descriptor, reference.address, table_ia,
                            static_cast<unsigned>(index), level, nested, false,
                            ssid, s2, chain);

        const u64 leaf_size = entry_span;
        const u64 raw_output =
            descriptor & output_address_mask(s1.page_shift);
        if ((raw_output & (leaf_size - 1U)) != 0U) {
            add_diagnostic(ViolationType::PageTableDescriptorInvalid,
                           Severity::Error,
                           "stage-1 block/page output is misaligned", ssid,
                           segment, Range{}, Range{}, chain);
            continue;
        }

        const u64 offset = segment.base - entry_va_base;
        const u64 output_start = raw_output + offset;
        if (output_start < raw_output ||
            (output_limit != 0U && output_start >= output_limit)) {
            add_diagnostic(ViolationType::PageTableAddressOverflow,
                           Severity::Error,
                           "stage-1 output address exceeds the address width",
                           ssid, segment, Range{},
                           Range::make(output_start, segment.size), chain);
            continue;
        }

        const Permissions s1_permissions = stage1_permissions(descriptor);
        chain.push_back(reference);

        if (nested) {
            const Range full_ipa =
                Range::make(output_start, segment.size);
            const Range ipa_range = full_ipa.clamp(output_limit);
            if (ipa_range.empty()) {
                add_diagnostic(
                    ViolationType::Stage2IpaOutOfRange, Severity::Critical,
                    "stage-1 output IPA is outside the configured IPA width",
                    ssid, segment, full_ipa, Range{}, chain);
                chain.pop_back();
                continue;
            }
            if (ipa_range.size != segment.size) {
                add_diagnostic(
                    ViolationType::Stage2IpaOutOfRange, Severity::Critical,
                    "stage-1 output IPA crosses the configured IPA width",
                    ssid, segment, full_ipa, Range{}, chain);
            }
            if (s2 == nullptr) {
                add_diagnostic(ViolationType::InternalError, Severity::Critical,
                               "nested stage-1 translation without stage-2",
                               ssid, segment, ipa_range, Range{}, chain);
                chain.pop_back();
                continue;
            }

            walk_stage2_table(
                *s2, s2->table_base, s2->start_level, 0U, ipa_range, true,
                ssid, chain,
                [&](const S2Leaf& leaf) {
                    const Permissions combined =
                        s1_permissions & leaf.permissions;
                    const Range va_segment =
                        Range::make(segment.base +
                                        (leaf.ipa.base - output_start),
                                    leaf.ipa.size);
                    emit_mapping(*s2, true, ssid, va_segment, leaf.ipa,
                                 leaf.pa, combined, level, reference.address,
                                 reference.ipa, &leaf, leaf.chain);
                });
        } else {
            Range pa_range = Range::make(output_start, segment.size);
            const u64 pa_limit = input_limit(s1.output_bits);
            if (pa_limit != 0U && pa_range.base >= pa_limit) {
                add_diagnostic(ViolationType::CdIpsOutOfRange,
                               Severity::Critical,
                               "stage-1 output exceeds CD.IPS width", ssid,
                               segment, Range{}, pa_range, chain);
            } else {
                if (pa_limit != 0U &&
                    pa_range.base + pa_range.size > pa_limit) {
                    const Range invalid = Range::make(
                        pa_limit, (pa_range.base + pa_range.size) - pa_limit);
                    add_diagnostic(ViolationType::CdIpsOutOfRange,
                                   Severity::Critical,
                                   "stage-1 output crosses CD.IPS width", ssid,
                                   segment, Range{}, invalid, chain);
                    pa_range = pa_range.clamp(pa_limit);
                }
                if (!pa_range.empty()) {
                    emit_mapping(s1, false, ssid, segment, Range{}, pa_range,
                                 s1_permissions, level, reference.address,
                                 reference.ipa, nullptr, chain);
                }
            }
        }
        chain.pop_back();
    }
}

void WalkEngine::walk_stage2_table(
    const StageConfig& s2, u64 table_pa, unsigned level, u64 ipa_base,
    Range query, bool require_coverage, u32 ssid,
    std::vector<DescriptorRef>& chain,
    const std::function<void(const S2Leaf&)>& callback) {
    const u64 ipa_limit = input_limit(s2.input_bits);
    if (ipa_limit != 0U && !query.empty()) {
        const Range bounded = query.clamp(ipa_limit);
        if (require_coverage && bounded.size != query.size) {
            add_diagnostic(ViolationType::Stage2IpaOutOfRange,
                           Severity::Critical,
                           "stage-2 query crosses the IPA input width", ssid,
                           Range{}, query, Range{}, chain);
        }
        query = bounded;
        if (query.empty()) {
            return;
        }
    }
    const u64 table_size = table_size_bytes(s2.granule);
    if (!prepare_stage2_table(table_pa, table_size, table_size, ssid, chain)) {
        return;
    }

    const u64 entries = entries_per_table(s2.granule);
    const unsigned shift = level_shift(s2, level);
    const u64 entry_span = u64{1} << shift;
    const Range effective =
        query.intersect(Range::make(ipa_base, entries * entry_span));
    if (effective.empty()) {
        return;
    }

    const u64 first = (effective.base - ipa_base) >> shift;
    const u64 last =
        ((effective.base + effective.size - 1U) - ipa_base) >> shift;
    if (first >= entries) {
        return;
    }
    const u64 last_index = (last < entries) ? last : (entries - 1U);
    const u64 output_limit = input_limit(s2.output_bits);

    for (u64 index = first; index <= last_index; ++index) {
        if (!consume_entry()) {
            return;
        }
        u64 descriptor = 0;
        DescriptorRef reference;
        if (!read_stage2_entry(table_pa, static_cast<unsigned>(index), level,
                               ssid, chain, descriptor, reference)) {
            return;
        }

        const u64 entry_ipa_base = ipa_base + (index * entry_span);
        const Range entry_range = Range::make(entry_ipa_base, entry_span);
        const Range segment = entry_range.intersect(effective);
        if (segment.empty()) {
            continue;
        }

        if ((descriptor & 0x1U) == 0U) {
            if (require_coverage) {
                add_diagnostic(ViolationType::Stage2TranslationFault,
                               Severity::Error,
                               "stage-2 has no descriptor for this IPA range",
                               ssid, Range{}, segment, Range{}, chain);
            }
            continue;
        }

        if ((descriptor & 0x2U) == 0U) {
            if (level == 3U) {
                add_diagnostic(ViolationType::Stage2TranslationFault,
                               Severity::Error,
                               "table descriptor at stage-2 level 3", ssid,
                               Range{}, segment, Range{}, chain);
                continue;
            }
            if ((descriptor & (u64{0x7F} << 52U)) != 0U) {
                add_diagnostic(ViolationType::PageTableDescriptorReservedBits,
                               Severity::Error,
                               "stage-2 table descriptor has reserved bits set",
                               ssid, Range{}, segment, Range{}, chain);
                continue;
            }
            const u64 next = descriptor & output_address_mask(s2.page_shift);
            if (next == 0U || (output_limit != 0U && next >= output_limit)) {
                add_diagnostic(
                    ViolationType::Stage2OutputAddressOutOfRange,
                    Severity::Critical,
                    "stage-2 next-level table exceeds the configured PA width",
                    ssid, Range{}, segment, Range::make(next, table_size),
                    chain);
                continue;
            }
            chain.push_back(reference);
            walk_stage2_table(s2, next, level + 1U, entry_ipa_base, segment,
                              require_coverage, ssid, chain, callback);
            chain.pop_back();
            continue;
        }

        if (!leaf_is_page(level) && !leaf_is_block(level)) {
            add_diagnostic(ViolationType::PageTableBlockInvalid, Severity::Error,
                           "stage-2 block descriptor is not permitted here",
                           ssid, Range{}, segment, Range{}, chain);
            continue;
        }
        if ((descriptor & (u64{1} << 10U)) == 0U) {
            add_diagnostic(ViolationType::PageTableAccessFlagFault,
                           Severity::Error, "stage-2 descriptor has AF=0", ssid,
                           Range{}, segment, Range{}, chain);
            continue;
        }

        validate_contiguous(s2, descriptor, reference.address, table_pa,
                            static_cast<unsigned>(index), level, false, true,
                            ssid, nullptr, chain);

        const u64 leaf_size = entry_span;
        const u64 raw_output =
            descriptor & output_address_mask(s2.page_shift);
        if ((raw_output & (leaf_size - 1U)) != 0U) {
            add_diagnostic(ViolationType::PageTableDescriptorInvalid,
                           Severity::Error,
                           "stage-2 block/page output is misaligned", ssid,
                           Range{}, segment, Range{}, chain);
            continue;
        }

        const u64 offset = segment.base - entry_ipa_base;
        const u64 pa_start = raw_output + offset;
        if (pa_start < raw_output ||
            (output_limit != 0U && pa_start >= output_limit)) {
            add_diagnostic(ViolationType::Stage2OutputAddressOutOfRange,
                           Severity::Critical,
                           "stage-2 output address exceeds the PA width", ssid,
                           Range{}, segment, Range::make(pa_start, segment.size),
                           chain);
            continue;
        }

        Range pa_range = Range::make(pa_start, segment.size);
        if (output_limit != 0U &&
            pa_range.base + pa_range.size > output_limit) {
            const Range invalid = Range::make(
                output_limit, (pa_range.base + pa_range.size) - output_limit);
            add_diagnostic(ViolationType::Stage2OutputAddressOutOfRange,
                           Severity::Critical,
                           "stage-2 output range crosses the PA width", ssid,
                           Range{}, segment, invalid, chain);
            pa_range = pa_range.clamp(output_limit);
        }
        if (pa_range.empty()) {
            continue;
        }

        const Permissions permissions = stage2_permissions(descriptor);
        chain.push_back(reference);
        S2Leaf leaf;
        leaf.ipa = segment;
        leaf.pa = pa_range;
        leaf.permissions = permissions;
        leaf.level = level;
        leaf.descriptor_pa = reference.address;
        leaf.chain = chain;
        callback(leaf);
        chain.pop_back();
    }
}

void WalkEngine::walk_stage2_full(u32 ssid, const StageConfig& s2) {
    const u64 limit = input_limit(s2.input_bits);
    const Range query = Range::make(0U, limit);
    std::vector<DescriptorRef> chain;
    chain.push_back(DescriptorRef{s2.table_base, s2.table_base, false,
                                  s2.start_level});
    walk_stage2_table(
        s2, s2.table_base, s2.start_level, 0U, query, false, ssid, chain,
        [&](const S2Leaf& leaf) {
            emit_mapping(s2, false, ssid, Range{}, leaf.ipa, leaf.pa,
                         leaf.permissions, 0U, 0U, 0U, &leaf, leaf.chain);
        });
}

namespace {

[[nodiscard]] bool find_uncovered(const Range& target,
                                  const std::vector<NamedRange>& authorized,
                                  Range& uncovered) {
    if (target.empty() || target.wraps()) {
        return false;
    }
    std::vector<u64> cuts;
    cuts.push_back(target.base);
    cuts.push_back(target.end_exclusive());
    for (const NamedRange& rule : authorized) {
        const Range overlap = target.intersect(rule.range);
        if (overlap.empty()) {
            continue;
        }
        cuts.push_back(overlap.base);
        cuts.push_back(overlap.end_exclusive());
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

    for (std::size_t i = 0; i + 1U < cuts.size(); ++i) {
        if (cuts[i + 1U] <= cuts[i]) {
            continue;
        }
        const Range piece =
            Range::make(cuts[i], cuts[i + 1U] - cuts[i]);
        bool covered = false;
        for (const NamedRange& rule : authorized) {
            if (rule.range.contains(piece)) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            uncovered = piece;
            return true;
        }
    }
    return false;
}

}  // namespace

void WalkEngine::check_protected_physical(
    const Range& pa, u32 ssid, const std::vector<DescriptorRef>& chain) {
    for (const NamedRange& rule : config_.protected_physical_regions) {
        const Range overlap = pa.intersect(rule.range);
        if (!overlap.empty()) {
            add_diagnostic(ViolationType::ProtectedMemoryOverlap,
                           Severity::Critical,
                           "DMA output overlaps protected physical region '" +
                               rule.name + "'",
                           ssid, Range{}, Range{}, overlap, chain);
        }
    }
}

void WalkEngine::check_protected_ipa(
    const Range& ipa, u32 ssid, const std::vector<DescriptorRef>& chain) {
    for (const NamedRange& rule : config_.protected_ipa_regions) {
        const Range overlap = ipa.intersect(rule.range);
        if (!overlap.empty()) {
            add_diagnostic(ViolationType::ProtectedIpaOverlap,
                           Severity::Critical,
                           "translated IPA overlaps protected IPA region '" +
                               rule.name + "'",
                           ssid, Range{}, overlap, Range{}, chain);
        }
    }
}

void WalkEngine::check_mmio(
    const Range& pa, u32 ssid, const std::vector<DescriptorRef>& chain) {
    for (const NamedRange& aperture : config_.mmio_apertures) {
        const Range overlap = pa.intersect(aperture.range);
        if (overlap.empty()) {
            continue;
        }
        Range uncovered;
        if (find_uncovered(overlap, config_.authorized_mmio_regions,
                           uncovered)) {
            add_diagnostic(ViolationType::UnauthorizedMmio, Severity::Error,
                           "DMA output reaches unauthorized MMIO aperture '" +
                               aperture.name + "'",
                           ssid, Range{}, Range{}, uncovered, chain);
        }
    }
}

void WalkEngine::emit_mapping(
    const StageConfig& output_config, bool nested, u32 ssid, const Range& va,
    const Range& ipa, const Range& pa, const Permissions& permissions,
    unsigned s1_level, u64 s1_descriptor_pa, u64 s1_descriptor_ipa,
    const S2Leaf* s2_leaf, const std::vector<DescriptorRef>& chain) {
    if (pa.empty()) {
        return;
    }
    if (pa.wraps()) {
        add_diagnostic(ViolationType::AddressWrap, Severity::Critical,
                       "translated PA range wraps the 64-bit boundary", ssid,
                       va, ipa, pa, chain);
        return;
    }

    const u64 limit = input_limit(output_config.output_bits);
    if (limit != 0U && pa.base >= limit) {
        add_diagnostic(nested
                           ? ViolationType::Stage2OutputAddressOutOfRange
                           : ViolationType::CdIpsOutOfRange,
                       Severity::Critical,
                       "translated PA is outside the configured output width",
                       ssid, va, ipa, pa, chain);
        return;
    }

    Range safe_pa = pa;
    if (limit != 0U && safe_pa.base + safe_pa.size > limit) {
        const Range invalid = Range::make(
            limit, (safe_pa.base + safe_pa.size) - limit);
        add_diagnostic(nested
                           ? ViolationType::Stage2OutputAddressOutOfRange
                           : ViolationType::CdIpsOutOfRange,
                       Severity::Critical,
                       "translated PA range crosses the configured output width",
                       ssid, va, ipa, invalid, chain);
        safe_pa = safe_pa.clamp(limit);
    }
    if (safe_pa.empty()) {
        return;
    }

    if (!permissions.any()) {
        add_diagnostic(ViolationType::Stage2PermissionFault, Severity::Error,
                       "mapping resolves to a leaf with no access permission",
                       ssid, va, ipa, safe_pa, chain);
        return;
    }

    if (config_.forbid_write_execute && permissions.write &&
        permissions.execute) {
        add_diagnostic(ViolationType::PermissionWriteExecute,
                       Severity::Critical,
                       "final mapping is writable and executable (W+X)",
                       ssid, va, ipa, safe_pa, chain);
    }

    check_protected_physical(safe_pa, ssid, chain);
    if (!ipa.empty()) {
        check_protected_ipa(ipa, ssid, chain);
    }
    check_mmio(safe_pa, ssid, chain);

    ReachableRange mapping;
    mapping.stream_id = stream_.stream_id;
    mapping.ssid = ssid;
    mapping.has_ssid = stream_.has_s1;
    mapping.security_domain = stream_.security_domain;
    mapping.va = va;
    mapping.ipa = ipa;
    mapping.pa = safe_pa;
    mapping.permissions = permissions;
    mapping.nested = nested;
    mapping.stage1_level = s1_level;
    mapping.stage1_descriptor_pa = s1_descriptor_pa;
    mapping.stage1_descriptor_ipa = s1_descriptor_ipa;
    if (s2_leaf != nullptr) {
        mapping.stage2_level = s2_leaf->level;
        mapping.stage2_descriptor_pa = s2_leaf->descriptor_pa;
    }
    report_.mappings.push_back(mapping);
}

bool WalkEngine::verify_context(u32 ssid, bool nested,
                                const StageConfig* s2) {
    const u64 cd_address = cd_address_;
    std::vector<DescriptorRef> chain;
    chain.push_back(
        DescriptorRef{stream_.ste_address, 0U, false, 0U});
    chain.push_back(
        DescriptorRef{cd_address, cd_address, nested, 0U});

    DescriptorBytes raw{};
    if (!read_guest_bytes(cd_address, raw.data(), raw.size(), nested,
                          ssid, s2, chain, "context descriptor table")) {
        return false;
    }

    const ContextDescriptorFields cd = decode_context_descriptor(raw);
    if (!cd.valid) {
        add_diagnostic(ViolationType::CdInvalid, Severity::Critical,
                       "context descriptor V=0", ssid, Range{}, Range{},
                       Range{}, chain);
        return false;
    }

    constexpr u64 kCdReserved0 =
        (u64{0x7FFF} << 16U) | (u64{0x7} << 35U) | (u64{1} << 40U);
    constexpr u64 kCdReserved1 = 0xFFF000000000000FULL;
    if ((cd.raw[0] & kCdReserved0) != 0U ||
        (cd.raw[1] & kCdReserved1) != 0U || cd.raw[4] != 0U ||
        cd.raw[5] != 0U || cd.raw[6] != 0U || cd.raw[7] != 0U) {
        add_diagnostic(ViolationType::CdReservedBits, Severity::Critical,
                       "context descriptor has non-zero reserved bits", ssid,
                       Range{}, Range{}, Range{}, chain);
        return false;
    }
    if (!cd.aa64) {
        add_diagnostic(ViolationType::CdInvalid, Severity::Critical,
                       "context descriptor is not VMSAv8-64 (AA64=0)", ssid,
                       Range{}, Range{}, Range{}, chain);
        return false;
    }
    if (cd.epd0) {
        add_diagnostic(ViolationType::CdEpd0Set, Severity::Critical,
                       "context descriptor EPD0 disables stage-1 translation",
                       ssid, Range{}, Range{}, Range{}, chain);
        return false;
    }
    if (cd.tg0 == Granule::Invalid) {
        add_diagnostic(ViolationType::CdTg0Invalid, Severity::Critical,
                       "context descriptor TG0 encoding is reserved", ssid,
                       Range{}, Range{}, Range{}, chain);
        return false;
    }
    if (!valid_t0sz(cd.t0sz)) {
        add_diagnostic(ViolationType::CdT0SzInvalid, Severity::Critical,
                       "context descriptor T0SZ is invalid for TG0", ssid,
                       Range{}, Range{}, Range{}, chain);
        return false;
    }
    if (cd.ips_bits > config_.max_pa_bits) {
        add_diagnostic(ViolationType::CdIpsOutOfRange, Severity::Critical,
                       "context descriptor IPS exceeds the supported PA width",
                       ssid, Range{}, Range{}, Range{}, chain);
        return false;
    }

    const u64 table_size = table_size_bytes(cd.tg0);
    if ((cd.ttb0 & (table_size - 1U)) != 0U) {
        add_diagnostic(ViolationType::CdTtb0Misaligned, Severity::Critical,
                       "context descriptor TTB0 is not granule-aligned", ssid,
                       Range{}, Range{}, Range{}, chain);
        return false;
    }

    const unsigned output_bits =
        nested ? config_.max_ipa_bits : cd.ips_bits;
    const u64 output_limit = input_limit(output_bits);
    if (cd.ttb0 == 0U ||
        (output_limit != 0U && cd.ttb0 >= output_limit)) {
        add_diagnostic(ViolationType::CdTtb0Misaligned, Severity::Critical,
                       "context descriptor TTB0 is outside the address width",
                       ssid, Range{}, Range::make(cd.ttb0, table_size),
                       Range{}, chain);
        return false;
    }

    const std::optional<StageConfig> s1 =
        make_stage_config(cd.tg0, cd.t0sz, cd.ttb0, output_bits);
    if (!s1.has_value()) {
        add_diagnostic(ViolationType::CdT0SzInvalid, Severity::Critical,
                       "TG0/T0SZ combination cannot describe a valid walk",
                       ssid, Range{}, Range{}, Range{}, chain);
        return false;
    }

    const u64 va_limit = input_limit(s1->input_bits);
    chain.push_back(
        DescriptorRef{cd.ttb0, cd.ttb0, nested, s1->start_level});
    walk_stage1_table(*s1, nested, s2, ssid, cd.ttb0, s1->start_level, 0U,
                      Range::make(0U, va_limit), chain);
    chain.pop_back();
    return true;
}

[[nodiscard]] unsigned pa_size_to_bits(unsigned ps) noexcept {
    static constexpr unsigned widths[8] = {32U, 36U, 40U, 42U,
                                           44U, 48U, 52U, 56U};
    return widths[ps & 0x7U];
}

void append_report_diag(Report& report, const SmmuVerifierConfig& config,
                        ViolationType type, Severity severity,
                        std::string message, u32 stream_id, u32 domain,
                        u64 ste_address, u64 cd_address, const Range& va,
                        const Range& ipa, const Range& pa,
                        const std::vector<DescriptorRef>& descriptors) {
    if (report.diagnostics.size() >= config.max_diagnostics) {
        return;
    }
    Diagnostic diagnostic;
    diagnostic.type = type;
    diagnostic.severity = severity;
    diagnostic.message = std::move(message);
    diagnostic.stream_id = stream_id;
    diagnostic.security_domain = domain;
    diagnostic.stream_table_entry_address = ste_address;
    diagnostic.context_descriptor_address = cd_address;
    diagnostic.va = va;
    diagnostic.ipa = ipa;
    diagnostic.pa = pa;
    diagnostic.descriptors = descriptors;
    report.diagnostics.push_back(std::move(diagnostic));
}

void append_ssid_diag(Report& report, const SmmuVerifierConfig& config,
                      ViolationType type, Severity severity,
                      std::string message, u32 stream_id, u32 ssid,
                      u32 domain, u64 ste_address) {
    if (report.diagnostics.size() >= config.max_diagnostics) {
        return;
    }
    Diagnostic diagnostic;
    diagnostic.type = type;
    diagnostic.severity = severity;
    diagnostic.message = std::move(message);
    diagnostic.stream_id = stream_id;
    diagnostic.ssid = ssid;
    diagnostic.has_ssid = true;
    diagnostic.security_domain = domain;
    diagnostic.stream_table_entry_address = ste_address;
    report.diagnostics.push_back(std::move(diagnostic));
}

void validate_configured_ranges(Report& report,
                                const SmmuVerifierConfig& config,
                                u32 stream_id, u32 domain) {
    auto check = [&](const std::vector<NamedRange>& ranges,
                     const char* kind) {
        for (const NamedRange& rule : ranges) {
            if (rule.range.wraps()) {
                append_report_diag(
                    report, config, ViolationType::AddressWrap,
                    Severity::Critical,
                    std::string(kind) + " region '" + rule.name +
                        "' wraps the 64-bit boundary",
                    stream_id, domain, 0U, 0U, Range{}, Range{}, rule.range,
                    {});
            }
        }
    };
    check(config.protected_physical_regions, "protected physical");
    check(config.protected_ipa_regions, "protected IPA");
    check(config.mmio_apertures, "MMIO");
    check(config.authorized_mmio_regions, "authorized MMIO");
}

[[nodiscard]] u32 domain_for(const SmmuVerifierConfig& config,
                             u32 stream_id) noexcept {
    for (const StreamBinding& binding : config.stream_bindings) {
        if (binding.stream_id == stream_id) {
            return binding.security_domain;
        }
    }
    return 0U;
}

}  // namespace

struct Verifier::Impl {
    SmmuVerifierConfig config;
    const MemoryReader* memory{nullptr};

    Impl(SmmuVerifierConfig input, const MemoryReader& reader)
        : config(std::move(input)), memory(&reader) {}

    [[nodiscard]] Report run() const;
    [[nodiscard]] Report verify_stream(u32 stream_id) const;
    [[nodiscard]] Report verify_stream(u32 stream_id, u32 ssid) const;

private:
    [[nodiscard]] std::optional<StreamCtx> load_stream(
        Report& report, const StreamTableGeometry& geometry, u32 stream_id,
        bool explicit_stream, std::set<u64>& l1_seen) const;
    void verify_stream_configuration(Report& report,
                                     const StreamCtx& stream,
                                     std::optional<u32> ssid_filter) const;
    void scan_vmid_conflicts(Report& report,
                             const std::vector<StreamCtx>& streams) const;
};

std::optional<StreamCtx> Verifier::Impl::load_stream(
    Report& report, const StreamTableGeometry& geometry, u32 stream_id,
    bool explicit_stream, std::set<u64>& l1_seen) const {
    if (static_cast<u64>(stream_id) >= geometry.stream_count) {
        append_report_diag(
            report, config, ViolationType::StreamIdOutOfRange,
            Severity::Critical, "StreamID is outside STRTAB_BASE_CFG.LOG2SIZE",
            stream_id, domain_for(config, stream_id), 0U, 0U, Range{}, Range{},
            Range{}, {});
        return std::nullopt;
    }

    u64 ste_address = 0;
    const u64 stream_table_base =
        config.stream_table_base & kAddress52Mask & ~(u64{0x3F});
    if (!geometry.two_level) {
        ste_address = stream_table_base;
        ste_address += static_cast<u64>(stream_id) * 64U;
        if (ste_address < stream_table_base ||
            ste_address > (kAddress52Mask - 63U)) {
            append_report_diag(
                report, config, ViolationType::StreamIdOutOfRange,
                Severity::Critical, "linear STE address wraps the PA range",
                stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                Range{}, Range::make(ste_address, 64U), {});
            return std::nullopt;
        }
    } else {
        const u64 l1_index =
            static_cast<u64>(stream_id) >> geometry.split;
        if (l1_index >= geometry.l1_entries) {
            append_report_diag(
                report, config, ViolationType::StreamIdOutOfRange,
                Severity::Critical, "L1 stream table index is out of range",
                stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                Range{}, Range{}, {});
            return std::nullopt;
        }

        const u64 l1_address =
            stream_table_base + (l1_index * 8U);
        const bool already_seen = l1_seen.find(l1_index) != l1_seen.end();
        l1_seen.insert(l1_index);

        u64 l1std = 0;
        u8 raw_l1[8];
        if (!memory->read(l1_address, raw_l1, sizeof(raw_l1))) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdReadFault,
                    Severity::Critical, "cannot read L1 stream table descriptor",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(l1_address, 8U), {});
            }
            return std::nullopt;
        }
        l1std = load_le64(raw_l1);

        const unsigned span = static_cast<unsigned>(l1std & 0x1FU);
        const bool reserved_span_bit = (l1std & 0x20U) != 0U;
        if (span == 0U || reserved_span_bit || span > 11U ||
            span > geometry.split) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdSpanInvalid,
                    Severity::Critical,
                    "L1STD.Span is zero, reserved, above 11, or wider than "
                    "SPLIT",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(l1_address, 8U), {});
            }
            return std::nullopt;
        }

        const u64 l2ptr = l1std & 0x000FFFFFFFFFFFC0ULL;
        const unsigned l2_shift = span + 6U;
        if (l2_shift >= 52U) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdL2PointerOutOfRange,
                    Severity::Critical, "L1STD.Span produces an impossible L2 "
                                        "table size",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(l1_address, 8U), {});
            }
            return std::nullopt;
        }
        const u64 l2_size = u64{1} << l2_shift;
        const u64 l2_alignment = u64{1} << (span + 5U);
        if ((l2ptr & (l2_alignment - 1U)) != 0U) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdL2PointerMisaligned,
                    Severity::Critical,
                    "L1STD.L2Ptr is not aligned to the Span-sized L2 table",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(l2ptr, l2_size), {});
            }
            return std::nullopt;
        }
        if (l2ptr == 0U || l2ptr > (kAddress52Mask - (l2_size - 1U))) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdL2PointerOutOfRange,
                    Severity::Critical,
                    "L1STD.L2Ptr or its table exceeds the 52-bit PA range",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(l2ptr, l2_size), {});
            }
            return std::nullopt;
        }

        const u64 l2_index = static_cast<u64>(stream_id) &
                             ((u64{1} << geometry.split) - 1U);
        const u64 l2_entries = u64{1} << span;
        if (l2_index >= l2_entries) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdSpanInvalid,
                    Severity::Critical,
                    "L1STD.Span does not cover the requested StreamID",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(l2ptr, l2_size), {});
            }
            return std::nullopt;
        }
        ste_address = l2ptr + (l2_index * 64U);
        if (ste_address < l2ptr || ste_address > (kAddress52Mask - 63U)) {
            if (!already_seen) {
                append_report_diag(
                    report, config, ViolationType::L1StdL2PointerOutOfRange,
                    Severity::Critical, "L2 STE address exceeds the PA range",
                    stream_id, domain_for(config, stream_id), 0U, 0U, Range{},
                    Range{}, Range::make(ste_address, 64U), {});
            }
            return std::nullopt;
        }
    }

    DescriptorBytes raw{};
    if (!memory->read(ste_address, raw.data(), raw.size())) {
        if (explicit_stream) {
            append_report_diag(
                report, config,
                geometry.two_level ? ViolationType::L2StreamTableReadFault
                                   : ViolationType::StreamTableEntryReadFault,
                Severity::Critical,
                "cannot read the 64-byte stream table entry", stream_id,
                domain_for(config, stream_id), ste_address, 0U, Range{},
                Range{}, Range::make(ste_address, 64U), {});
        }
        return std::nullopt;
    }

    StreamCtx stream;
    stream.stream_id = stream_id;
    stream.security_domain = domain_for(config, stream_id);
    stream.ste_address = ste_address;
    stream.ste = decode_ste(raw);
    if (!stream.ste.valid) {
        if (explicit_stream) {
            append_report_diag(report, config,
                               ViolationType::StreamTableEntryInvalid,
                               Severity::Critical, "stream table entry V=0",
                               stream_id, stream.security_domain, ste_address,
                               0U, Range{}, Range{}, Range{}, {});
        }
        return std::nullopt;
    }

    const unsigned cfg = stream.ste.config;
    if (cfg == 4U) {
        append_report_diag(
            report, config, ViolationType::SteConfigBypassForbidden,
            Severity::Critical,
            "STE.Config=0b100 bypasses translation and is forbidden",
            stream_id, stream.security_domain, ste_address, 0U, Range{},
            Range{}, Range{}, {});
        return std::nullopt;
    }
    if (cfg != 5U && cfg != 6U && cfg != 7U) {
        append_report_diag(
            report, config, ViolationType::SteConfigInvalid, Severity::Critical,
            "STE.Config is reserved; only S1, S2, and nested are allowed",
            stream_id, stream.security_domain, ste_address, 0U, Range{},
            Range{}, Range{}, {});
        return std::nullopt;
    }

    stream.has_s1 = (cfg == 5U || cfg == 7U);
    stream.has_s2 = (cfg == 6U || cfg == 7U);
    bool ok = true;

    if (stream.has_s1) {
        if (stream.ste.s1_format > 1U) {
            append_report_diag(
                report, config, ViolationType::SteS1FormatInvalid,
                Severity::Critical, "STE.S1FMT is reserved", stream_id,
                stream.security_domain, ste_address, 0U, Range{}, Range{},
                Range{}, {});
            ok = false;
        }
        if (stream.ste.s1_cd_max >
            static_cast<unsigned>(config.max_ssid_bits)) {
            append_report_diag(
                report, config, ViolationType::SteS1CdMaxOutOfRange,
                Severity::Critical,
                "STE.S1CDMax exceeds the configured SSID width", stream_id,
                stream.security_domain, ste_address, 0U, Range{}, Range{},
                Range{}, {});
            ok = false;
        }
        if ((stream.ste.raw[0] & (u64{0x7F} << 52U)) != 0U) {
            append_report_diag(
                report, config, ViolationType::StreamTableEntryReservedBits,
                Severity::Critical,
                "STE.S1ContextPtr high/reserved bits are non-zero",
                stream_id, stream.security_domain, ste_address, 0U, Range{},
                Range{}, Range{}, {});
            ok = false;
        }

        const u64 cd_alignment =
            stream.ste.s1_format == 0U ? 64U : 8U;
        if ((stream.ste.s1_context_ptr & (cd_alignment - 1U)) != 0U ||
            stream.ste.s1_context_ptr == 0U) {
            append_report_diag(
                report, config,
                ViolationType::SteS1ContextPointerMisaligned,
                Severity::Critical,
                "STE.S1ContextPtr is null or not aligned for S1FMT",
                stream_id, stream.security_domain, ste_address, 0U, Range{},
                Range{}, Range{}, {});
            ok = false;
        }

        if (stream.ste.s1_cd_max <= 30U) {
            const u64 cd_count = u64{1} << stream.ste.s1_cd_max;
            const u64 table_bytes =
                stream.ste.s1_format == 0U
                    ? (cd_count * 64U)
                    : (((cd_count + (kCdL2Entries - 1U)) / kCdL2Entries) *
                       8U);
            if (Range::make(stream.ste.s1_context_ptr, table_bytes).wraps()) {
                append_report_diag(
                    report, config, ViolationType::SteS1CdMaxOutOfRange,
                    Severity::Critical,
                    "CD table wraps the address space",
                    stream_id, stream.security_domain, ste_address, 0U, Range{},
                    Range{}, Range{}, {});
                ok = false;
            }
        }
    }

    if (stream.has_s2) {
        const u64 s2_table_size =
            stream.ste.s2_granule == Granule::Invalid
                ? 0U
                : table_size_bytes(stream.ste.s2_granule);
        if (!stream.ste.s2_aa64) {
            append_report_diag(
                report, config, ViolationType::SteS2ConfigInvalid,
                Severity::Critical,
                "STE stage-2 configuration is not VMSAv8-64 (S2AA64=0)",
                stream_id, stream.security_domain, ste_address, 0U, Range{},
                Range{}, Range{}, {});
            ok = false;
        }
        if (stream.ste.s2_granule == Granule::Invalid) {
            append_report_diag(
                report, config, ViolationType::SteS2GranuleInvalid,
                Severity::Critical, "STE.S2TG is reserved", stream_id,
                stream.security_domain, ste_address, 0U, Range{}, Range{},
                Range{}, {});
            ok = false;
        }
        if (!valid_t0sz(stream.ste.s2_t0sz)) {
            append_report_diag(
                report, config, ViolationType::SteS2T0SzInvalid,
                Severity::Critical, "STE.S2T0SZ is invalid", stream_id,
                stream.security_domain, ste_address, 0U, Range{}, Range{},
                Range{}, {});
            ok = false;
        }

        const unsigned s2_ps_bits = pa_size_to_bits(stream.ste.s2_ps);
        if (s2_ps_bits > config.max_pa_bits) {
            append_report_diag(
                report, config, ViolationType::SteS2AddressWidthInvalid,
                Severity::Critical,
                "STE.S2PS exceeds the configured physical-address width",
                stream_id, stream.security_domain, ste_address, 0U, Range{},
                Range{}, Range{}, {});
            ok = false;
        }

        if (stream.ste.s2_granule != Granule::Invalid) {
            if (stream.ste.s2_ttb == 0U ||
                (stream.ste.s2_ttb & (s2_table_size - 1U)) != 0U) {
                append_report_diag(
                    report, config, ViolationType::SteS2TtbMisaligned,
                    Severity::Critical,
                    "STE.S2TTB is null or not granule-aligned", stream_id,
                    stream.security_domain, ste_address, 0U, Range{},
                    Range::make(stream.ste.s2_ttb, s2_table_size), Range{},
                    {});
                ok = false;
            }
            const u64 pa_limit = input_limit(config.max_pa_bits);
            if ((pa_limit != 0U && stream.ste.s2_ttb >= pa_limit) ||
                Range::make(stream.ste.s2_ttb, s2_table_size).wraps()) {
                append_report_diag(
                    report, config, ViolationType::SteS2AddressWidthInvalid,
                    Severity::Critical,
                    "STE.S2TTB lies outside the configured PA width or wraps",
                    stream_id, stream.security_domain, ste_address, 0U, Range{},
                    Range{}, Range::make(stream.ste.s2_ttb, s2_table_size),
                    {});
                ok = false;
            }
        }

        constexpr u64 kSteWord3Reserved = 0xFFF000000000000FULL;
        if ((stream.ste.raw[3] & kSteWord3Reserved) != 0U) {
            append_report_diag(
                report, config, ViolationType::SteS2ReservedBits,
                Severity::Critical, "STE word 3 has non-zero reserved bits",
                stream_id, stream.security_domain, ste_address, 0U, Range{},
                Range{}, Range{}, {});
            ok = false;
        }

        const std::optional<StageConfig> s2 = make_stage_config(
            stream.ste.s2_granule, stream.ste.s2_t0sz, stream.ste.s2_ttb,
            s2_ps_bits);
        if (!s2.has_value()) {
            append_report_diag(
                report, config, ViolationType::SteS2ConfigInvalid,
                Severity::Critical,
                "STE S2 granules/T0SZ cannot describe a valid walk",
                stream_id, stream.security_domain, ste_address, 0U, Range{},
                Range{}, Range{}, {});
            ok = false;
        } else {
            stream.s2 = *s2;
            for (const NamedRange& protected_pa :
                 config.protected_physical_regions) {
                const Range overlap =
                    Range::make(stream.ste.s2_ttb, s2_table_size).intersect(
                        protected_pa.range);
                if (!overlap.empty()) {
                    append_report_diag(
                        report, config, ViolationType::Stage2TableProtected,
                        Severity::Critical,
                        "STE.S2TTB overlaps protected physical region '" +
                            protected_pa.name + "'",
                        stream_id, stream.security_domain, ste_address, 0U,
                        Range{}, Range{}, overlap, {});
                }
            }
        }
    }

    stream.valid = ok;
    return stream;
}

void Verifier::Impl::verify_stream_configuration(
    Report& report, const StreamCtx& stream,
    std::optional<u32> ssid_filter) const {
    if (!stream.valid) {
        return;
    }

    if (stream.has_s2 && !stream.has_s1) {
        if (ssid_filter.has_value()) {
            append_ssid_diag(
                report, config, ViolationType::SsidOutOfRange,
                Severity::Critical,
                "SSID/PASID is not valid when stage-1 is disabled",
                stream.stream_id, *ssid_filter, stream.security_domain,
                stream.ste_address);
            return;
        }
        WalkEngine engine(config, *memory, report, stream);
        engine.walk_stage2_full(0U, stream.s2);
        return;
    }
    if (!stream.has_s1) {
        return;
    }

    const bool nested = stream.has_s2 && stream.ste.config == 7U;
    const u64 cd_limit = u64{1} << stream.ste.s1_cd_max;
    if (ssid_filter.has_value() &&
        static_cast<u64>(*ssid_filter) >= cd_limit) {
        append_ssid_diag(
            report, config, ViolationType::SsidOutOfRange, Severity::Critical,
            "SSID/PASID exceeds 2^S1CDMAX", stream.stream_id, *ssid_filter,
            stream.security_domain, stream.ste_address);
        return;
    }
    if (!ssid_filter.has_value() &&
        cd_limit > static_cast<u64>(config.max_walk_entries)) {
        append_report_diag(
            report, config, ViolationType::SteS1CdMaxOutOfRange,
            Severity::Critical,
            "2^S1CDMax exceeds the configured SSID walk limit",
            stream.stream_id, stream.security_domain, stream.ste_address, 0U,
            Range{}, Range{}, Range{}, {});
        return;
    }
    const u64 first_ssid =
        ssid_filter.has_value() ? static_cast<u64>(*ssid_filter) : 0U;
    const u64 last_ssid =
        ssid_filter.has_value()
            ? first_ssid + 1U
            : (config.verify_all_ssids ? cd_limit : 1U);

    WalkEngine engine(config, *memory, report, stream);
    const std::vector<DescriptorRef> ste_chain{
        DescriptorRef{stream.ste_address, 0U, false, 0U}};

    if (stream.ste.s1_format == 0U) {
        const u64 table_size = cd_limit * 64U;
        if (Range::make(stream.ste.s1_context_ptr, table_size).wraps()) {
            append_report_diag(
                report, config, ViolationType::AddressWrap, Severity::Critical,
                "linear CD table wraps the 64-bit address boundary",
                stream.stream_id, stream.security_domain, stream.ste_address,
                0U, Range{}, Range{},
                Range::make(stream.ste.s1_context_ptr, table_size), {});
            return;
        }
        if (!engine.prepare_guest_table(
                stream.ste.s1_context_ptr, table_size, 64U, nested,
                stream.stream_id, ste_chain,
                ViolationType::CdTableBaseMisaligned,
                "stage-1 linear CD table")) {
            return;
        }

        for (u64 ssid = first_ssid; ssid < last_ssid; ++ssid) {
            const u64 cd_address =
                stream.ste.s1_context_ptr + (ssid * 64U);
            if (cd_address < stream.ste.s1_context_ptr) {
                append_report_diag(
                    report, config, ViolationType::AddressWrap,
                    Severity::Critical, "CD address wraps", stream.stream_id,
                    stream.security_domain, stream.ste_address, 0U, Range{},
                    Range{}, Range{}, {});
                break;
            }
            engine.set_context_descriptor(cd_address);
            static_cast<void>(engine.verify_context(
                static_cast<u32>(ssid), nested,
                nested ? &stream.s2 : nullptr));
        }
        return;
    }

    const u64 l1_entries =
        (cd_limit + (kCdL2Entries - 1U)) / kCdL2Entries;
    const u64 l1_size = l1_entries * 8U;
    if (!engine.prepare_guest_table(
            stream.ste.s1_context_ptr, l1_size, 8U, nested, stream.stream_id,
            ste_chain, ViolationType::CdTableBaseMisaligned,
            "stage-1 L1 CD table")) {
        return;
    }

    u64 active_l1 = std::numeric_limits<u64>::max();
    u64 active_l2 = 0U;
    for (u64 ssid = first_ssid; ssid < last_ssid; ++ssid) {
        const u64 l1_index = ssid / kCdL2Entries;
        if (l1_index != active_l1) {
            active_l1 = l1_index;
            active_l2 = 0U;
            const u64 l1_address =
                stream.ste.s1_context_ptr + (l1_index * 8U);
            u8 raw_bytes[8];
            const std::vector<DescriptorRef> l1_chain{
                DescriptorRef{stream.ste_address, 0U, false, 0U}};
            if (!engine.read_guest_bytes(
                    l1_address, raw_bytes, sizeof(raw_bytes), nested,
                    stream.stream_id, nested ? &stream.s2 : nullptr, l1_chain,
                    "L1 CD table descriptor")) {
                continue;
            }
            const u64 l1descriptor = load_le64(raw_bytes);
            const u64 reserved =
                l1descriptor & (0xFFEULL | 0xFFF0000000000000ULL);
            if ((l1descriptor & 0x1U) == 0U || reserved != 0U) {
                append_report_diag(
                    report, config, ViolationType::CdL1DescriptorInvalid,
                    Severity::Critical,
                    "L1 CD descriptor is invalid or has reserved bits set",
                    stream.stream_id, stream.security_domain,
                    stream.ste_address, l1_address, Range{}, Range{},
                    Range::make(l1_address, 8U), {});
                continue;
            }
            const u64 l2ptr =
                l1descriptor & 0x000FFFFFFFFFF000ULL;
            if (l2ptr == 0U || (l2ptr & 0xFFFU) != 0U ||
                l2ptr > (kAddress52Mask - (kCdL2TableSize - 1U))) {
                append_report_diag(
                    report, config, ViolationType::CdL1PointerMisaligned,
                    Severity::Critical,
                    "L1 CD L2Ptr is null, misaligned, or out of range",
                    stream.stream_id, stream.security_domain,
                    stream.ste_address, l1_address, Range{}, Range{},
                    Range::make(l2ptr, kCdL2TableSize), {});
                continue;
            }
            if (!engine.prepare_guest_table(
                    l2ptr, kCdL2TableSize, 4096U, nested, stream.stream_id,
                    ste_chain, ViolationType::CdTableBaseMisaligned,
                    "stage-1 L2 CD table")) {
                continue;
            }
            active_l2 = l2ptr;
        }

        if (active_l2 == 0U) {
            continue;
        }
        const u64 cd_address =
            active_l2 + ((ssid % kCdL2Entries) * 64U);
        engine.set_context_descriptor(cd_address);
        static_cast<void>(engine.verify_context(
            static_cast<u32>(ssid), nested, nested ? &stream.s2 : nullptr));
    }
}

void Verifier::Impl::scan_vmid_conflicts(
    Report& report, const std::vector<StreamCtx>& streams) const {
    std::map<u32, std::vector<const StreamCtx*>> uses;
    for (const StreamCtx& stream : streams) {
        if (stream.ste.valid && stream.has_s2) {
            uses[stream.ste.s2_vmid].push_back(&stream);
        }
    }

    for (const auto& entry : uses) {
        std::set<u32> domains;
        for (const StreamCtx* stream : entry.second) {
            domains.insert(stream->security_domain);
        }
        if (domains.size() <= 1U) {
            continue;
        }
        for (const StreamCtx* stream : entry.second) {
            std::ostringstream message;
            message << "S2VMID " << hex_value(entry.first)
                    << " is reused by different security domains ("
                    << domains.size() << " domains), enabling TLB aliasing";
            append_report_diag(
                report, config, ViolationType::VmidCrossDomainConflict,
                Severity::Critical, message.str(), stream->stream_id,
                stream->security_domain, stream->ste_address, 0U, Range{},
                Range{}, Range{}, {});
        }
    }
}

Report Verifier::Impl::run() const {
    Report report;
    validate_configured_ranges(report, config, 0U, 0U);
    std::string error;
    const std::optional<StreamTableGeometry> geometry =
        decode_stream_table_config(config.stream_table_base,
                                   config.stream_table_base_cfg, &error);
    if (!geometry.has_value()) {
        const bool alignment_error =
            error.find("aligned") != std::string::npos ||
            (config.stream_table_base & 0x3FU) != 0U;
        append_report_diag(
            report, config,
            alignment_error ? ViolationType::StreamTableBaseMisaligned
                            : ViolationType::StreamTableConfigInvalid,
            Severity::Critical, error, 0U, 0U, 0U, 0U, Range{}, Range{},
            Range{}, {});
        return report;
    }

    std::vector<u32> stream_ids;
    std::set<u32> dedupe;
    if (!config.streams_to_check.empty()) {
        for (u32 stream_id : config.streams_to_check) {
            if (dedupe.insert(stream_id).second) {
                stream_ids.push_back(stream_id);
            }
        }
    } else if (config.enumerate_all_streams) {
        const u64 limit = std::min<u64>(
            geometry->stream_count,
            static_cast<u64>(config.stream_scan_limit));
        for (u64 index = 0; index < limit; ++index) {
            stream_ids.push_back(static_cast<u32>(index));
        }
    }

    std::set<u64> l1_seen;
    std::vector<StreamCtx> streams;
    const bool explicit_streams = !config.streams_to_check.empty();
    for (u32 stream_id : stream_ids) {
        std::optional<StreamCtx> stream =
            load_stream(report, *geometry, stream_id, explicit_streams,
                        l1_seen);
        if (!stream.has_value()) {
            continue;
        }
        verify_stream_configuration(report, *stream, std::nullopt);
        streams.push_back(std::move(*stream));
    }
    scan_vmid_conflicts(report, streams);
    return report;
}

Report Verifier::Impl::verify_stream(u32 stream_id) const {
    Report report;
    validate_configured_ranges(report, config, stream_id,
                               domain_for(config, stream_id));
    std::string error;
    const std::optional<StreamTableGeometry> geometry =
        decode_stream_table_config(config.stream_table_base,
                                   config.stream_table_base_cfg, &error);
    if (!geometry.has_value()) {
        const bool alignment_error =
            error.find("aligned") != std::string::npos ||
            (config.stream_table_base & 0x3FU) != 0U;
        append_report_diag(
            report, config,
            alignment_error ? ViolationType::StreamTableBaseMisaligned
                            : ViolationType::StreamTableConfigInvalid,
            Severity::Critical, error, stream_id, domain_for(config, stream_id),
            0U, 0U, Range{}, Range{}, Range{}, {});
        return report;
    }

    std::set<u64> l1_seen;
    std::optional<StreamCtx> stream =
        load_stream(report, *geometry, stream_id, true, l1_seen);
    if (stream.has_value()) {
        verify_stream_configuration(report, *stream, std::nullopt);
    }
    return report;
}

Report Verifier::Impl::verify_stream(u32 stream_id, u32 ssid) const {
    Report report;
    validate_configured_ranges(report, config, stream_id,
                               domain_for(config, stream_id));
    std::string error;
    const std::optional<StreamTableGeometry> geometry =
        decode_stream_table_config(config.stream_table_base,
                                   config.stream_table_base_cfg, &error);
    if (!geometry.has_value()) {
        const bool alignment_error =
            error.find("aligned") != std::string::npos ||
            (config.stream_table_base & 0x3FU) != 0U;
        append_report_diag(
            report, config,
            alignment_error ? ViolationType::StreamTableBaseMisaligned
                            : ViolationType::StreamTableConfigInvalid,
            Severity::Critical, error, stream_id, domain_for(config, stream_id),
            0U, 0U, Range{}, Range{}, Range{}, {});
        return report;
    }

    std::set<u64> l1_seen;
    std::optional<StreamCtx> stream =
        load_stream(report, *geometry, stream_id, true, l1_seen);
    if (stream.has_value()) {
        verify_stream_configuration(report, *stream, ssid);
    }
    return report;
}

Verifier::Verifier(SmmuVerifierConfig config, const MemoryReader& memory)
    : impl_(std::make_unique<Impl>(std::move(config), memory)) {}

Verifier::~Verifier() = default;

Verifier::Verifier(Verifier&&) noexcept = default;

Verifier& Verifier::operator=(Verifier&&) noexcept = default;

Report Verifier::run() const {
    return impl_->run();
}

Report Verifier::verify_stream(u32 stream_id) const {
    return impl_->verify_stream(stream_id);
}

Report Verifier::verify_stream(u32 stream_id, u32 ssid) const {
    return impl_->verify_stream(stream_id, ssid);
}

}  // namespace smmuv3
