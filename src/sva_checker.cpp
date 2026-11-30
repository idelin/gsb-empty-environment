#include "vtd/sva_checker.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace vtd {
namespace {

constexpr std::uint64_t kPresent = 1ull << 0u;
constexpr std::uint64_t kRead = 1ull << 0u;
constexpr std::uint64_t kWrite = 1ull << 1u;
constexpr std::uint64_t kPageSizeMask = kPageSize - 1ull;
constexpr std::uint64_t kSuperPage = 1ull << 7u;
constexpr std::uint64_t kSnoop = 1ull << 11u;
constexpr std::uint64_t kTransientMapping = 1ull << 62u;
constexpr std::uint64_t kRootReservedLow = 0x0ffeull;
constexpr std::uint64_t kContextReservedLow = 0x01e0ull;
constexpr std::uint64_t kContextPre = 1ull << 4u;
constexpr std::uint64_t kContextRidPasidMask = 0x000fffffull;
constexpr std::uint64_t kDirectoryReservedLow = 0x0ffcull;
constexpr std::uint64_t kPasidEntryReservedLow = 0x0e20ull;
constexpr std::uint64_t kPasidEntryDwdMask = 0x0000ffffull;
constexpr std::uint64_t kPdeShift = 6u;
constexpr std::uint64_t kPteIndexMask = 0x003full;

constexpr std::uint8_t kAw48 = 2u;
constexpr std::uint8_t kAw57 = 3u;

std::uint64_t load_le64(const std::uint8_t* bytes) {
    return static_cast<std::uint64_t>(bytes[0]) |
           (static_cast<std::uint64_t>(bytes[1]) << 8u) |
           (static_cast<std::uint64_t>(bytes[2]) << 16u) |
           (static_cast<std::uint64_t>(bytes[3]) << 24u) |
           (static_cast<std::uint64_t>(bytes[4]) << 32u) |
           (static_cast<std::uint64_t>(bytes[5]) << 40u) |
           (static_cast<std::uint64_t>(bytes[6]) << 48u) |
           (static_cast<std::uint64_t>(bytes[7]) << 56u);
}

std::string hex_value(std::uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

std::string decimal_value(std::uint64_t value) {
    std::ostringstream stream;
    stream << value;
    return stream.str();
}

bool range_is_valid(PhysAddr start, PhysAddr end) {
    return start < end;
}

struct RootEntry {
    std::uint64_t lower{0};
    std::uint64_t upper{0};
};

struct ContextEntry {
    std::uint64_t qword[4]{0, 0, 0, 0};
};

struct PasidEntry {
    std::uint64_t qword[8]{0, 0, 0, 0, 0, 0, 0, 0};
};

struct Leaf {
    PhysAddr start{0};
    PhysAddr end{0};
    bool readable{false};
    bool writable{false};
};

struct DidUse {
    Bdf bdf{};
    Pasid pasid{0};
    std::uint16_t did{0};
    std::uint32_t tenant_id{0};
};

struct PendingMapping {
    Bdf bdf{};
    Pasid pasid{0};
    std::uint16_t did{0};
    std::uint8_t address_width{0};
    Pgtt pgtt{Pgtt::second_stage_only};
    std::vector<Leaf> leaves;
};

class Analyzer {
public:
    Analyzer(const Config& config, std::optional<Pasid> pasid_filter)
        : config_(config), pasid_filter_(pasid_filter) {
        for (const auto& device : config_.device_tenants) {
            tenant_ids_.emplace(device.bdf.value, device.tenant_id);
        }
        for (const auto& pasid : config_.pasid_tenants) {
            const std::uint64_t key =
                (static_cast<std::uint64_t>(pasid.bdf.value) << 20u) |
                static_cast<std::uint64_t>(pasid.pasid);
            pasid_tenant_ids_.emplace(key, pasid.tenant_id);
        }
        build_region_cache();
    }

    Report run(const std::vector<Bdf>& devices) {
        if (!validate_configuration()) {
            finalize();
            return std::move(report_);
        }

        if (devices.empty()) {
            for (std::uint32_t bus = 0; bus < 256u; ++bus) {
                for (std::uint32_t devfn = 0; devfn < 256u; ++devfn) {
                    const auto bdf = Bdf(
                        static_cast<std::uint8_t>(bus),
                        static_cast<std::uint8_t>(devfn >> 3u),
                        static_cast<std::uint8_t>(devfn & 0x07u));
                    analyze_device(bdf);
                }
            }
        } else {
            std::vector<Bdf> requested = devices;
            std::sort(requested.begin(), requested.end());
            requested.erase(std::unique(requested.begin(), requested.end()),
                            requested.end());
            for (const auto bdf : requested) {
                analyze_device(bdf);
            }
        }

        finalize();
        return std::move(report_);
    }

private:
    const Config& config_;
    std::optional<Pasid> pasid_filter_;
    Report report_;
    std::vector<PendingMapping> mappings_;
    std::vector<DidUse> did_uses_;
    std::unordered_map<std::uint16_t, std::uint32_t> tenant_ids_;
    std::unordered_map<std::uint64_t, std::uint32_t> pasid_tenant_ids_;
    std::unordered_map<std::uint32_t,
                       std::vector<std::pair<PhysAddr, PhysAddr>>>
        readable_regions_;
    std::unordered_map<std::uint32_t,
                       std::vector<std::pair<PhysAddr, PhysAddr>>>
        writable_regions_;
    std::unordered_set<PhysAddr> active_tables_;
    std::size_t table_reads_{0};
    std::size_t leaf_count_{0};
    bool read_limit_reported_{false};
    bool mapping_limit_reported_{false};
    bool config_ok_{true};

    [[nodiscard]] PhysAddr address_mask() const noexcept {
        if (config_.host_address_width >= 64u) {
            return std::numeric_limits<PhysAddr>::max();
        }
        return (1ull << config_.host_address_width) - 1ull;
    }

    [[nodiscard]] PhysAddr pointer_mask() const noexcept {
        return address_mask() & ~kPageSizeMask;
    }

    [[nodiscard]] bool range_fits(PhysAddr address,
                                  std::uint64_t size) const noexcept {
        if (size == 0u || address > address_mask()) {
            return false;
        }
        return size - 1u <= address_mask() - address;
    }

    [[nodiscard]] std::uint32_t tenant_for(Bdf bdf) const noexcept {
        const auto iterator = tenant_ids_.find(bdf.value);
        if (iterator != tenant_ids_.end()) {
            return iterator->second;
        }
        return 0u;
    }

    [[nodiscard]] std::uint32_t tenant_for(Bdf bdf,
                                           Pasid pasid) const noexcept {
        const std::uint64_t key =
            (static_cast<std::uint64_t>(bdf.value) << 20u) |
            static_cast<std::uint64_t>(pasid);
        const auto iterator = pasid_tenant_ids_.find(key);
        if (iterator != pasid_tenant_ids_.end()) {
            return iterator->second;
        }
        return tenant_for(bdf);
    }

    static void normalize_regions(
        std::vector<std::pair<PhysAddr, PhysAddr>>& regions) {
        std::sort(regions.begin(), regions.end());
        std::vector<std::pair<PhysAddr, PhysAddr>> merged;
        merged.reserve(regions.size());
        for (const auto& region : regions) {
            if (!merged.empty() && region.first <= merged.back().second) {
                merged.back().second =
                    std::max(merged.back().second, region.second);
            } else {
                merged.push_back(region);
            }
        }
        regions.swap(merged);
    }

    void build_region_cache() {
        for (const auto& region : config_.owned_regions) {
            if (!range_is_valid(region.start, region.end)) {
                continue;
            }
            if (region.readable) {
                readable_regions_[region.tenant_id].emplace_back(region.start,
                                                                region.end);
            }
            if (region.writable) {
                writable_regions_[region.tenant_id].emplace_back(region.start,
                                                                region.end);
            }
        }
        for (auto& regions : readable_regions_) {
            normalize_regions(regions.second);
        }
        for (auto& regions : writable_regions_) {
            normalize_regions(regions.second);
        }
    }

    void add_diagnostic(DiagnosticCode code, Bdf bdf,
                        std::optional<Pasid> pasid, PhysAddr address,
                        std::string detail,
                        Severity severity = Severity::error) {
        report_.diagnostics.push_back(
            Diagnostic{severity, code, bdf, pasid, address, std::move(detail)});
    }

    void add_config_error(const std::string& detail) {
        add_diagnostic(DiagnosticCode::invalid_configuration, Bdf{}, std::nullopt,
                       0, detail);
        config_ok_ = false;
    }

    bool validate_configuration() {
        if (config_.host_address_width < 12u ||
            config_.host_address_width > 64u) {
            add_config_error("host_address_width must be in [12, 64]");
        }
        if (!config_.read_memory) {
            add_config_error("read_memory callback is not set");
        }
        if ((config_.root_table_base & kPageSizeMask) != 0u) {
            add_config_error("root_table_base is not 4 KiB aligned");
        }
        if (!range_fits(config_.root_table_base, kPageSize)) {
            add_config_error("root_table_base is outside the HAW range");
        }
        for (const auto& region : config_.owned_regions) {
            if (!range_is_valid(region.start, region.end)) {
                add_config_error("owned_regions contains an empty range");
            } else if (!range_fits(region.start, region.end - region.start)) {
                add_config_error("owned_regions contains a range outside HAW");
            }
        }
        for (const auto& region : config_.reserved_regions) {
            if (!range_is_valid(region.start, region.end)) {
                add_config_error("reserved_regions contains an empty range");
            } else if (!range_fits(region.start, region.end - region.start)) {
                add_config_error(
                    "reserved_regions contains a range outside HAW");
            }
        }
        for (const auto& pasid : config_.pasid_tenants) {
            if (pasid.pasid >= (1u << 20u)) {
                add_config_error("pasid_tenants contains a PASID wider than 20 bits");
            }
        }
        return config_ok_;
    }

    bool read_bytes(PhysAddr address, std::uint8_t* destination,
                    std::size_t size, Bdf bdf,
                    std::optional<Pasid> pasid) {
        if (!config_.read_memory) {
            return false;
        }
        if (!range_fits(address, static_cast<std::uint64_t>(size))) {
            add_diagnostic(DiagnosticCode::memory_address_out_of_range, bdf,
                           pasid, address,
                           "memory read address is outside the HAW range");
            return false;
        }
        if (table_reads_ >= config_.max_table_reads) {
            if (!read_limit_reported_) {
                add_diagnostic(DiagnosticCode::traversal_limit_exceeded, bdf,
                               pasid, address, "maximum table read count reached");
                read_limit_reported_ = true;
            }
            return false;
        }
        ++table_reads_;
        if (!config_.read_memory(address, destination, size)) {
            add_diagnostic(DiagnosticCode::memory_read_failure, bdf, pasid,
                           address,
                           "read_memory failed for " + decimal_value(size) +
                               " bytes");
            return false;
        }
        return true;
    }

    bool read_root_entry(Bdf bdf, RootEntry& entry) {
        std::array<std::uint8_t, 16> bytes{};
        const PhysAddr address =
            config_.root_table_base +
            static_cast<PhysAddr>(bdf.bus()) * 16ull;
        if (!read_bytes(address, bytes.data(), bytes.size(), bdf, std::nullopt)) {
            return false;
        }
        entry.lower = load_le64(bytes.data());
        entry.upper = load_le64(bytes.data() + 8u);
        return true;
    }

    bool pointer_value(std::uint64_t value, std::uint64_t pointer_mask_value,
                       Bdf bdf, std::optional<Pasid> pasid,
                       DiagnosticCode reserved_code,
                       DiagnosticCode range_code, PhysAddr& pointer) {
        const auto high_bits = value & ~address_mask();
        if (high_bits != 0u) {
            add_diagnostic(range_code, bdf, pasid, value,
                           "address bits above HAW are set: " +
                               hex_value(high_bits));
            return false;
        }
        pointer = value & pointer_mask_value;
        if ((pointer & kPageSizeMask) != 0u) {
            add_diagnostic(reserved_code, bdf, pasid, pointer,
                           "pointer is not 4 KiB aligned");
            return false;
        }
        if (!range_fits(pointer, kPageSize)) {
            add_diagnostic(range_code, bdf, pasid, pointer,
                           "pointer is outside the HAW range");
            return false;
        }
        return true;
    }

    void analyze_device(Bdf bdf) {
        RootEntry root{};
        if (!read_root_entry(bdf, root)) {
            return;
        }

        if ((root.lower & kRootReservedLow) != 0u) {
            add_diagnostic(DiagnosticCode::root_pointer_misaligned, bdf,
                           std::nullopt, root.lower,
                           "lower root pointer has non-zero reserved low bits");
        }
        if ((root.upper & kRootReservedLow) != 0u) {
            add_diagnostic(DiagnosticCode::root_pointer_misaligned, bdf,
                           std::nullopt, root.upper,
                           "upper root pointer has non-zero reserved low bits");
        }

        const bool lower_present = (root.lower & kPresent) != 0u;
        const bool upper_present = (root.upper & kPresent) != 0u;
        if (!lower_present && (root.lower & ~kPresent) != 0u) {
            add_diagnostic(DiagnosticCode::root_non_present_non_zero, bdf,
                           std::nullopt, root.lower,
                           "non-present lower root entry has non-zero fields");
        }
        if (!upper_present && (root.upper & ~kPresent) != 0u) {
            add_diagnostic(DiagnosticCode::root_non_present_non_zero, bdf,
                           std::nullopt, root.upper,
                           "non-present upper root entry has non-zero fields");
        }

        bool lower_ok = !lower_present;
        bool upper_ok = !upper_present;
        PhysAddr lower_context = 0;
        PhysAddr upper_context = 0;
        if (lower_present) {
            lower_ok =
                (root.lower & kRootReservedLow) == 0u &&
                pointer_value(root.lower, pointer_mask(), bdf, std::nullopt,
                              DiagnosticCode::root_reserved_bits,
                              DiagnosticCode::root_pointer_out_of_range,
                              lower_context);
        }
        if (upper_present) {
            upper_ok =
                (root.upper & kRootReservedLow) == 0u &&
                pointer_value(root.upper, pointer_mask(), bdf, std::nullopt,
                              DiagnosticCode::root_reserved_bits,
                              DiagnosticCode::root_pointer_out_of_range,
                              upper_context);
        }

        const bool use_upper = bdf.devfn() >= 0x80u;
        if ((use_upper && !upper_ok) || (!use_upper && !lower_ok)) {
            return;
        }
        const PhysAddr context_table =
            use_upper ? upper_context : lower_context;

        const std::uint64_t context_index =
            static_cast<std::uint64_t>(bdf.devfn() & 0x7fu);
        const PhysAddr context_address =
            context_table + context_index * 32ull;
        std::array<std::uint8_t, 32> bytes{};
        if (!read_bytes(context_address, bytes.data(), bytes.size(), bdf,
                        std::nullopt)) {
            return;
        }

        ContextEntry context{};
        for (std::size_t i = 0; i < 4u; ++i) {
            context.qword[i] = load_le64(bytes.data() + i * 8u);
        }
        analyze_context(bdf, context_address, context);
    }

    void analyze_context(Bdf bdf, PhysAddr context_address,
                         const ContextEntry& context) {
        const auto& val0 = context.qword[0];
        const auto& val1 = context.qword[1];
        const bool present = (val0 & kPresent) != 0u;

        if (!present) {
            if (val0 != 0u || val1 != 0u || context.qword[2] != 0u ||
                context.qword[3] != 0u) {
                add_diagnostic(
                    DiagnosticCode::context_non_present_non_zero, bdf,
                    std::nullopt, context_address,
                    "non-present scalable context entry has non-zero fields");
            }
            return;
        }

        if ((val0 & kContextReservedLow) != 0u) {
            add_diagnostic(DiagnosticCode::context_reserved_bits, bdf,
                           std::nullopt, context_address,
                           "context reserved bits 8:5 are non-zero");
        }
        if ((val0 & ~address_mask()) != 0u) {
            add_diagnostic(DiagnosticCode::context_pointer_out_of_range, bdf,
                           std::nullopt, val0,
                           "context address bits above HAW are set");
        }
        if (context.qword[2] != 0u || context.qword[3] != 0u) {
            add_diagnostic(DiagnosticCode::context_reserved_bits, bdf,
                           std::nullopt, context_address,
                           "scalable context DTE reserved qwords are non-zero");
        }
        if ((val1 & ~kContextRidPasidMask) != 0u) {
            add_diagnostic(DiagnosticCode::context_reserved_bits, bdf,
                           std::nullopt, context_address,
                           "context RID_PASID reserved bits are non-zero");
        }

        const auto translation_type =
            static_cast<std::uint8_t>((val0 >> 2u) & 0x03u);
        if (translation_type != 0u) {
            add_diagnostic(
                DiagnosticCode::context_translation_type_forbidden, bdf,
                std::nullopt, context_address,
                "context translation type is not scalable second-level "
                "translation");
            return;
        }
        if ((val0 & kContextPre) == 0u) {
            add_diagnostic(DiagnosticCode::context_pre_missing, bdf,
                           std::nullopt, context_address,
                           "present scalable context entry has PRE=0");
            return;
        }

        const auto pdts = static_cast<std::uint8_t>((val0 >> 9u) & 0x07u);
        const std::uint64_t directory_entries = 1ull << (7u + pdts);
        const auto rid_pasid =
            static_cast<Pasid>(val1 & kContextRidPasidMask);

        PhysAddr directory = 0;
        if (!pointer_value(val0, pointer_mask(), bdf, std::nullopt,
                           DiagnosticCode::context_pointer_misaligned,
                           DiagnosticCode::context_pointer_out_of_range,
                           directory)) {
            return;
        }
        if (!range_fits(directory, directory_entries * 8ull)) {
            add_diagnostic(
                DiagnosticCode::context_pointer_out_of_range, bdf,
                std::nullopt, directory,
                "PASID directory described by PDTS exceeds the HAW range");
            return;
        }
        if ((rid_pasid >> kPdeShift) >= directory_entries) {
            add_diagnostic(DiagnosticCode::context_rid_pasid_out_of_range, bdf,
                           rid_pasid, directory,
                           "RID_PASID directory index is outside PDTS");
        }
        const bool context_reserved_error =
            (val0 & kContextReservedLow) != 0u ||
            (val0 & ~address_mask()) != 0u || context.qword[2] != 0u ||
            context.qword[3] != 0u || (val1 & ~kContextRidPasidMask) != 0u;
        if (context_reserved_error) {
            return;
        }
        if (config_.require_rid_pasid &&
            (!pasid_filter_.has_value() || *pasid_filter_ == rid_pasid) &&
            !is_pasid_entry_present(bdf, directory, directory_entries,
                                    rid_pasid)) {
            add_diagnostic(
                DiagnosticCode::context_rid_pasid_entry_missing, bdf,
                rid_pasid, directory,
                "RID_PASID does not reference a present PASID table entry");
        }

        const std::uint64_t first_directory_index =
            pasid_filter_.has_value()
                ? static_cast<std::uint64_t>(*pasid_filter_) >> kPdeShift
                : 0u;
        const std::uint64_t last_directory_index =
            pasid_filter_.has_value()
                ? first_directory_index
                : directory_entries - 1u;
        if (first_directory_index >= directory_entries) {
            return;
        }

        for (std::uint64_t directory_index = first_directory_index;
             directory_index <= last_directory_index; ++directory_index) {
            const PhysAddr pde_address = directory + directory_index * 8ull;
            std::array<std::uint8_t, 8> pde_bytes{};
            if (!read_bytes(pde_address, pde_bytes.data(), pde_bytes.size(), bdf,
                            std::nullopt)) {
                if (pasid_filter_.has_value()) {
                    return;
                }
                continue;
            }
            const std::uint64_t pde = load_le64(pde_bytes.data());
            if ((pde & kPresent) == 0u) {
                if (pde != 0u) {
                    add_diagnostic(
                        DiagnosticCode::pasid_directory_non_present_non_zero,
                        bdf, std::nullopt, pde_address,
                        "non-present PASID directory entry is non-zero");
                }
                continue;
            }

            if ((pde & kDirectoryReservedLow) != 0u) {
                add_diagnostic(
                    DiagnosticCode::pasid_directory_reserved_bits, bdf,
                    std::nullopt, pde_address,
                    "PASID directory entry reserved bits 11:2 are non-zero");
                continue;
            }
            if ((pde & ~address_mask()) != 0u) {
                add_diagnostic(
                    DiagnosticCode::pasid_directory_pointer_out_of_range, bdf,
                    std::nullopt, pde,
                    "PASID table pointer has bits above HAW set");
                continue;
            }

            PhysAddr table = 0;
            if (!pointer_value(
                    pde, pointer_mask(), bdf, std::nullopt,
                    DiagnosticCode::pasid_directory_pointer_misaligned,
                    DiagnosticCode::pasid_directory_pointer_out_of_range,
                    table)) {
                continue;
            }
            analyze_pasid_table(bdf, directory_index, table);
        }
    }

    void analyze_pasid_table(Bdf bdf, std::uint64_t directory_index,
                             PhysAddr table_address) {
        std::array<std::uint8_t, 4096> bytes{};
        if (!read_bytes(table_address, bytes.data(), bytes.size(), bdf,
                        std::nullopt)) {
            return;
        }

        std::uint64_t first_index = 0u;
        std::uint64_t last_index = 63u;
        if (pasid_filter_.has_value()) {
            if ((*pasid_filter_ >> kPdeShift) != directory_index) {
                return;
            }
            first_index = static_cast<std::uint64_t>(*pasid_filter_) &
                          kPteIndexMask;
            last_index = first_index;
        }

        for (std::uint64_t index = first_index; index <= last_index; ++index) {
            PasidEntry entry{};
            const auto offset = static_cast<std::size_t>(index) * 64u;
            for (std::size_t word = 0; word < 8u; ++word) {
                entry.qword[word] =
                    load_le64(bytes.data() + offset + word * 8u);
            }
            analyze_pasid_entry(
                bdf, static_cast<Pasid>((directory_index << kPdeShift) | index),
                table_address + index * 64ull, entry);
        }
    }

    void analyze_pasid_entry(Bdf bdf, Pasid pasid, PhysAddr entry_address,
                             const PasidEntry& entry) {
        const auto& val0 = entry.qword[0];
        const bool present = (val0 & kPresent) != 0u;
        if (!present) {
            bool non_zero = false;
            for (const auto value : entry.qword) {
                non_zero = non_zero || value != 0u;
            }
            if (non_zero) {
                add_diagnostic(
                    DiagnosticCode::pasid_table_non_present_non_zero, bdf,
                    pasid, entry_address,
                    "non-present PASID table entry has non-zero fields");
            }
            return;
        }

        const auto aw = static_cast<std::uint8_t>((val0 >> 2u) & 0x07u);
        const auto pgtt_value = static_cast<std::uint8_t>((val0 >> 6u) & 0x07u);
        const auto did = static_cast<std::uint16_t>(entry.qword[1] &
                                                    kPasidEntryDwdMask);
        did_uses_.push_back(
            DidUse{bdf, pasid, did, tenant_for(bdf, pasid)});

        if (aw != kAw48 && aw != kAw57) {
            add_diagnostic(DiagnosticCode::address_width_invalid, bdf, pasid,
                           entry_address,
                           "AW must be 2 (48-bit/4-level) or 3 "
                           "(57-bit/5-level)");
        }
        if ((val0 & kPasidEntryReservedLow) != 0u) {
            add_diagnostic(
                DiagnosticCode::pasid_entry_reserved_bits, bdf, pasid,
                entry_address,
                "PASID entry reserved bits 5 and 11:9 are non-zero");
        }
        if ((entry.qword[1] & ~kPasidEntryDwdMask) != 0u) {
            add_diagnostic(
                DiagnosticCode::pasid_entry_reserved_bits, bdf, pasid,
                entry_address,
                "PASID entry snoop/memory-type reserved bits are non-zero");
        }
        if ((val0 & ~address_mask()) != 0u) {
            add_diagnostic(DiagnosticCode::pasid_entry_reserved_bits, bdf,
                           pasid, val0,
                           "PASID entry SLPTPTR has bits above HAW set");
        }
        if (pgtt_value == 1u) {
            add_diagnostic(
                DiagnosticCode::pgtt_unsupported, bdf, pasid, entry_address,
                "PGTT=001 first-stage-only does not provide a host "
                "second-stage mapping");
        } else if (pgtt_value == 4u) {
            add_diagnostic(
                DiagnosticCode::pgtt_pass_through_forbidden, bdf, pasid,
                entry_address,
                "PGTT=100 pass-through bypasses second-stage translation");
        } else if (pgtt_value != 2u && pgtt_value != 3u) {
            add_diagnostic(DiagnosticCode::pgtt_unsupported, bdf, pasid,
                           entry_address,
                           "PGTT value is reserved by VT-d");
        }

        bool first_stage_unexpected = false;
        if (pgtt_value == 2u) {
            for (std::size_t word = 2; word < 8u; ++word) {
                first_stage_unexpected =
                    first_stage_unexpected || entry.qword[word] != 0u;
            }
            if (first_stage_unexpected) {
                add_diagnostic(
                    DiagnosticCode::pasid_first_stage_fields_unexpected, bdf,
                    pasid, entry_address,
                    "PGTT=010 second-stage-only entry has first-stage fields");
            }
        } else {
            for (std::size_t word = 3; word < 8u; ++word) {
                if (entry.qword[word] != 0u) {
                    first_stage_unexpected = true;
                    add_diagnostic(
                        DiagnosticCode::pasid_entry_reserved_bits, bdf, pasid,
                        entry_address,
                        "PASID entry qword 3..7 reserved bits are non-zero");
                    break;
                }
            }
        }

        const bool pasid_reserved_error =
            (val0 & kPasidEntryReservedLow) != 0u ||
            (entry.qword[1] & ~kPasidEntryDwdMask) != 0u ||
            (val0 & ~address_mask()) != 0u ||
            first_stage_unexpected;
        if (pasid_reserved_error) {
            return;
        }
        if (pgtt_value != 2u && pgtt_value != 3u) {
            return;
        }
        if (aw != kAw48 && aw != kAw57) {
            return;
        }

        PhysAddr slpt = 0;
        if (!pointer_value(val0, pointer_mask(), bdf, pasid,
                           DiagnosticCode::pasid_table_pointer_misaligned,
                           DiagnosticCode::second_level_pointer_out_of_range,
                           slpt)) {
            return;
        }

        PendingMapping mapping{};
        mapping.bdf = bdf;
        mapping.pasid = pasid;
        mapping.did = did;
        mapping.address_width = aw == kAw48 ? 48u : 57u;
        mapping.pgtt = pgtt_value == 2u ? Pgtt::second_stage_only : Pgtt::nested;
        mappings_.push_back(mapping);
        const std::size_t mapping_index = mappings_.size() - 1u;

        const int top_level = aw == kAw48 ? 4 : 5;
        active_tables_.clear();
        walk_slpt(bdf, pasid, slpt, top_level, true, true,
                  mappings_[mapping_index]);
    }

    bool is_pasid_entry_present(Bdf bdf, PhysAddr directory,
                                std::uint64_t directory_entries,
                                Pasid pasid) {
        const std::uint64_t directory_index =
            static_cast<std::uint64_t>(pasid) >> kPdeShift;
        if (directory_index >= directory_entries) {
            return false;
        }
        std::array<std::uint8_t, 8> pde_bytes{};
        if (!read_bytes(directory + directory_index * 8ull, pde_bytes.data(),
                        pde_bytes.size(), bdf, pasid)) {
            return false;
        }
        const std::uint64_t pde = load_le64(pde_bytes.data());
        if ((pde & kPresent) == 0u) {
            return false;
        }
        const PhysAddr table = pde & pointer_mask();
        std::array<std::uint8_t, 64> pte_bytes{};
        const std::uint64_t table_index =
            static_cast<std::uint64_t>(pasid) & kPteIndexMask;
        if (!read_bytes(table + table_index * 64ull, pte_bytes.data(),
                        pte_bytes.size(), bdf, pasid)) {
            return false;
        }
        return (load_le64(pte_bytes.data()) & kPresent) != 0u;
    }

    void walk_slpt(Bdf bdf, Pasid pasid, PhysAddr table_address, int level,
                   bool path_readable, bool path_writable,
                   PendingMapping& mapping) {
        if (level < 1) {
            return;
        }
        if (active_tables_.find(table_address) != active_tables_.end()) {
            add_diagnostic(DiagnosticCode::page_table_cycle, bdf, pasid,
                           table_address,
                           "second-stage page-table pointer closes a cycle");
            return;
        }
        active_tables_.insert(table_address);

        std::array<std::uint8_t, 4096> bytes{};
        if (!read_bytes(table_address, bytes.data(), bytes.size(), bdf,
                        pasid)) {
            active_tables_.erase(table_address);
            return;
        }
        std::array<std::uint64_t, 512> table{};
        for (std::size_t i = 0; i < table.size(); ++i) {
            table[i] = load_le64(bytes.data() + i * 8u);
        }

        for (std::size_t index = 0; index < table.size(); ++index) {
            const std::uint64_t entry = table[index];
            const bool entry_readable = (entry & kRead) != 0u;
            const bool entry_writable = (entry & kWrite) != 0u;
            if (entry_writable && !entry_readable) {
                add_diagnostic(
                    DiagnosticCode::write_without_read, bdf, pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "second-stage entry has W=1 and R=0");
                continue;
            }
            if (!entry_readable) {
                continue;
            }
            if ((entry & kSnoop) != 0u && !config_.allow_snoop) {
                add_diagnostic(
                    DiagnosticCode::second_level_snoop_disallowed, bdf, pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "second-stage Snoop bit is set while snoop is disallowed");
                continue;
            }
            if ((entry & kTransientMapping) != 0u) {
                add_diagnostic(
                    DiagnosticCode::second_level_transient_mapping, bdf, pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "second-stage TM bit 62 is reserved and must be zero");
                continue;
            }
            if ((entry & ~address_mask()) != 0u) {
                add_diagnostic(
                    DiagnosticCode::second_level_entry_reserved_bits, bdf,
                    pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "second-stage entry has address bits above HAW set");
                continue;
            }

            const bool superpage = (entry & kSuperPage) != 0u;
            if (superpage && level > 3) {
                add_diagnostic(
                    DiagnosticCode::superpage_not_allowed, bdf, pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "PS=1 is not valid above the 1 GiB page-table level");
                continue;
            }
            if (superpage && level == 1) {
                add_diagnostic(
                    DiagnosticCode::superpage_not_allowed, bdf, pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "PS=1 is not valid in a level-1 page table");
                continue;
            }
            const bool leaf = level == 1 || superpage;

            const bool readable = path_readable && entry_readable;
            const bool writable = path_writable && entry_writable;
            if (!readable) {
                continue;
            }

            if (leaf) {
                const int shift = 12 + (level - 1) * 9;
                const std::uint64_t page_bytes = 1ull << shift;
                const PhysAddr hpa = entry & pointer_mask();
                const PhysAddr entry_address =
                    table_address + static_cast<PhysAddr>(index) * 8ull;
                if ((hpa & (page_bytes - 1ull)) != 0u) {
                    add_diagnostic(
                        DiagnosticCode::superpage_misaligned, bdf, pasid,
                        entry_address,
                        "superpage HPA is not aligned to its page size");
                    continue;
                }
                if (!range_fits(hpa, page_bytes)) {
                    add_diagnostic(
                        DiagnosticCode::superpage_out_of_range, bdf, pasid,
                        entry_address,
                        "superpage extends beyond the HAW range");
                    continue;
                }
                if (leaf_count_ >= config_.max_mappings) {
                    if (!mapping_limit_reported_) {
                        add_diagnostic(
                            DiagnosticCode::traversal_limit_exceeded, bdf,
                            pasid, entry_address,
                            "maximum reachable mapping count reached");
                        mapping_limit_reported_ = true;
                    }
                    continue;
                }
                ++leaf_count_;
                const PhysAddr end = hpa + page_bytes;
                mapping.leaves.push_back(Leaf{hpa, end, readable, writable});
                check_policy(mapping, hpa, end, readable, writable);
                continue;
            }

            const PhysAddr next = entry & pointer_mask();
            if ((next & kPageSizeMask) != 0u) {
                add_diagnostic(
                    DiagnosticCode::second_level_entry_reserved_bits, bdf,
                    pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "second-stage table pointer is not 4 KiB aligned");
                continue;
            }
            if (!range_fits(next, kPageSize)) {
                add_diagnostic(
                    DiagnosticCode::second_level_pointer_out_of_range, bdf,
                    pasid,
                    table_address + static_cast<PhysAddr>(index) * 8ull,
                    "second-stage table pointer is outside the HAW range");
                continue;
            }
            walk_slpt(bdf, pasid, next, level - 1, readable, writable, mapping);
        }

        active_tables_.erase(table_address);
    }

    [[nodiscard]] bool covered_by_tenant(
        PhysAddr start, PhysAddr end, std::uint32_t tenant_id,
        bool writable_required) const {
        const auto& by_tenant =
            writable_required ? writable_regions_ : readable_regions_;
        const auto tenant = by_tenant.find(tenant_id);
        if (tenant == by_tenant.end() || tenant->second.empty()) {
            return false;
        }
        const auto& intervals = tenant->second;
        auto iterator = std::lower_bound(
            intervals.begin(), intervals.end(), start,
            [](const std::pair<PhysAddr, PhysAddr>& interval,
               PhysAddr value) { return interval.first < value; });
        if (iterator != intervals.begin()) {
            const auto previous = std::prev(iterator);
            if (previous->second > start) {
                iterator = previous;
            }
        }
        PhysAddr cursor = start;
        for (; iterator != intervals.end(); ++iterator) {
            const auto& interval = *iterator;
            if (interval.first > cursor) {
                return false;
            }
            if (interval.second > cursor) {
                cursor = interval.second;
            }
            if (cursor >= end) {
                return true;
            }
        }
        return cursor >= end;
    }

    void check_policy(const PendingMapping& mapping, PhysAddr start,
                      PhysAddr end, bool readable, bool writable) {
        for (const auto& reserved : config_.reserved_regions) {
            const PhysAddr overlap_start = std::max(start, reserved.start);
            const PhysAddr overlap_end = std::min(end, reserved.end);
            if (overlap_start < overlap_end) {
                add_diagnostic(
                    DiagnosticCode::host_reserved_overlap, mapping.bdf,
                    mapping.pasid, overlap_start,
                    "mapping overlaps a host-reserved physical range");
            }
        }

        if (config_.owned_regions.empty()) {
            return;
        }
        const std::uint32_t tenant_id =
            tenant_for(mapping.bdf, mapping.pasid);
        std::optional<std::uint32_t> foreign_tenant;
        for (const auto& region : config_.owned_regions) {
            if (region.tenant_id == tenant_id) {
                continue;
            }
            if (std::max(start, region.start) < std::min(end, region.end)) {
                foreign_tenant = region.tenant_id;
                break;
            }
        }
        if (foreign_tenant.has_value()) {
            add_diagnostic(
                DiagnosticCode::tenant_permission_violation, mapping.bdf,
                mapping.pasid, start,
                "mapping overlaps memory owned by tenant " +
                    decimal_value(*foreign_tenant));
            return;
        }
        if (!covered_by_tenant(start, end, tenant_id, false) ||
            (writable &&
             !covered_by_tenant(start, end, tenant_id, true))) {
            add_diagnostic(
                DiagnosticCode::tenant_permission_violation, mapping.bdf,
                mapping.pasid, start,
                "mapping is not fully covered by tenant " +
                    decimal_value(tenant_id) +
                    " owned memory with the required R/W permissions");
        }
        (void)readable;
    }

    static std::vector<HpaRange> merge_leaves(const std::vector<Leaf>& leaves) {
        struct Event {
            PhysAddr address{0};
            std::int32_t read_delta{0};
            std::int32_t write_delta{0};
        };
        std::vector<Event> events;
        events.reserve(leaves.size() * 2u);
        for (const auto& leaf : leaves) {
            events.push_back(Event{leaf.start, leaf.readable ? 1 : 0,
                                   leaf.writable ? 1 : 0});
            events.push_back(Event{leaf.end, leaf.readable ? -1 : 0,
                                   leaf.writable ? -1 : 0});
        }
        std::sort(events.begin(), events.end(),
                  [](const Event& lhs, const Event& rhs) {
                      return lhs.address < rhs.address;
                  });

        std::vector<HpaRange> merged;
        std::int32_t read_count = 0;
        std::int32_t write_count = 0;
        std::size_t index = 0;
        PhysAddr previous = events.empty() ? 0u : events.front().address;
        while (index < events.size()) {
            const PhysAddr current = events[index].address;
            if (current > previous && (read_count > 0 || write_count > 0)) {
                const bool readable = read_count > 0;
                const bool writable = write_count > 0;
                if (!merged.empty() && merged.back().end == previous &&
                    merged.back().readable == readable &&
                    merged.back().writable == writable) {
                    merged.back().end = current;
                } else {
                    merged.push_back(
                        HpaRange{previous, current, readable, writable});
                }
            }
            while (index < events.size() && events[index].address == current) {
                read_count += events[index].read_delta;
                write_count += events[index].write_delta;
                ++index;
            }
            previous = current;
        }
        return merged;
    }

    void finalize() {
        std::map<std::uint16_t, std::map<std::uint32_t, std::vector<DidUse>>>
            did_tenants;
        for (const auto& use : did_uses_) {
            did_tenants[use.did][use.tenant_id].push_back(use);
        }
        for (const auto& by_tenant : did_tenants) {
            if (by_tenant.second.size() <= 1u) {
                continue;
            }
            std::string tenants;
            for (const auto& tenant : by_tenant.second) {
                if (!tenants.empty()) {
                    tenants += ",";
                }
                tenants += decimal_value(tenant.first);
            }
            for (const auto& tenant : by_tenant.second) {
                for (const auto& use : tenant.second) {
                    add_diagnostic(
                        DiagnosticCode::domain_id_conflict, use.bdf, use.pasid,
                        0,
                        "DID " + hex_value(use.did) +
                            " is aliased across tenants {" + tenants + "}");
                }
            }
        }

        std::sort(mappings_.begin(), mappings_.end(),
                  [](const PendingMapping& lhs, const PendingMapping& rhs) {
                      return std::tie(lhs.bdf.value, lhs.pasid) <
                             std::tie(rhs.bdf.value, rhs.pasid);
                  });
        report_.mappings.reserve(mappings_.size());
        for (auto& mapping : mappings_) {
            report_.mappings.push_back(
                PasidMapping{mapping.bdf, mapping.pasid, mapping.did,
                             mapping.address_width, mapping.pgtt,
                             merge_leaves(mapping.leaves)});
        }

        auto diagnostic_key = [](const Diagnostic& diagnostic) {
            return std::make_tuple(
                diagnostic.bdf.value, diagnostic.pasid.value_or(kNoPasid),
                static_cast<std::uint16_t>(diagnostic.code), diagnostic.address,
                diagnostic.detail);
        };
        std::sort(report_.diagnostics.begin(), report_.diagnostics.end(),
                  [&](const Diagnostic& lhs, const Diagnostic& rhs) {
                      return diagnostic_key(lhs) < diagnostic_key(rhs);
                  });
        report_.diagnostics.erase(
            std::unique(report_.diagnostics.begin(), report_.diagnostics.end(),
                        [&](const Diagnostic& lhs, const Diagnostic& rhs) {
                            return diagnostic_key(lhs) == diagnostic_key(rhs);
                        }),
            report_.diagnostics.end());
    }
};

}  // namespace

bool Report::ok() const noexcept {
    for (const auto& diagnostic : diagnostics) {
        if (diagnostic.severity == Severity::error) {
            return false;
        }
    }
    return true;
}

Validator::Validator(Config config) : config_(std::move(config)) {}

Report Validator::validate() const {
    Analyzer analyzer(config_, std::nullopt);
    return analyzer.run(config_.devices);
}

Report Validator::validate_device(Bdf bdf) const {
    Analyzer analyzer(config_, std::nullopt);
    return analyzer.run(std::vector<Bdf>{bdf});
}

Report Validator::validate_pasid(Bdf bdf, Pasid pasid) const {
    if (pasid >= (1u << 20u)) {
        Report report;
        report.diagnostics.push_back(
            Diagnostic{Severity::error, DiagnosticCode::invalid_configuration,
                       bdf, pasid, 0, "PASID is wider than 20 bits"});
        return report;
    }
    Analyzer analyzer(config_, pasid);
    return analyzer.run(std::vector<Bdf>{bdf});
}

const Config& Validator::config() const noexcept {
    return config_;
}

std::string to_string(Bdf bdf) {
    std::ostringstream stream;
    stream << std::hex << static_cast<unsigned>(bdf.bus()) << ":"
           << static_cast<unsigned>(bdf.device()) << "."
           << static_cast<unsigned>(bdf.function());
    return stream.str();
}

std::string to_string(DiagnosticCode code) {
    switch (code) {
        case DiagnosticCode::invalid_configuration:
            return "invalid_configuration";
        case DiagnosticCode::memory_read_failure:
            return "memory_read_failure";
        case DiagnosticCode::memory_address_out_of_range:
            return "memory_address_out_of_range";
        case DiagnosticCode::root_reserved_bits:
            return "root_reserved_bits";
        case DiagnosticCode::root_pointer_misaligned:
            return "root_pointer_misaligned";
        case DiagnosticCode::root_pointer_out_of_range:
            return "root_pointer_out_of_range";
        case DiagnosticCode::root_non_present_non_zero:
            return "root_non_present_non_zero";
        case DiagnosticCode::context_reserved_bits:
            return "context_reserved_bits";
        case DiagnosticCode::context_translation_type_forbidden:
            return "context_translation_type_forbidden";
        case DiagnosticCode::context_pre_missing:
            return "context_pre_missing";
        case DiagnosticCode::context_pointer_misaligned:
            return "context_pointer_misaligned";
        case DiagnosticCode::context_pointer_out_of_range:
            return "context_pointer_out_of_range";
        case DiagnosticCode::context_non_present_non_zero:
            return "context_non_present_non_zero";
        case DiagnosticCode::context_rid_pasid_out_of_range:
            return "context_rid_pasid_out_of_range";
        case DiagnosticCode::context_rid_pasid_entry_missing:
            return "context_rid_pasid_entry_missing";
        case DiagnosticCode::pasid_directory_reserved_bits:
            return "pasid_directory_reserved_bits";
        case DiagnosticCode::pasid_directory_pointer_misaligned:
            return "pasid_directory_pointer_misaligned";
        case DiagnosticCode::pasid_directory_pointer_out_of_range:
            return "pasid_directory_pointer_out_of_range";
        case DiagnosticCode::pasid_directory_non_present_non_zero:
            return "pasid_directory_non_present_non_zero";
        case DiagnosticCode::pasid_table_reserved_bits:
            return "pasid_table_reserved_bits";
        case DiagnosticCode::pasid_table_pointer_misaligned:
            return "pasid_table_pointer_misaligned";
        case DiagnosticCode::pasid_table_pointer_out_of_range:
            return "pasid_table_pointer_out_of_range";
        case DiagnosticCode::pasid_table_non_present_non_zero:
            return "pasid_table_non_present_non_zero";
        case DiagnosticCode::pgtt_pass_through_forbidden:
            return "pgtt_pass_through_forbidden";
        case DiagnosticCode::pgtt_unsupported:
            return "pgtt_unsupported";
        case DiagnosticCode::address_width_invalid:
            return "address_width_invalid";
        case DiagnosticCode::pasid_entry_reserved_bits:
            return "pasid_entry_reserved_bits";
        case DiagnosticCode::pasid_first_stage_fields_unexpected:
            return "pasid_first_stage_fields_unexpected";
        case DiagnosticCode::domain_id_conflict:
            return "domain_id_conflict";
        case DiagnosticCode::second_level_pointer_out_of_range:
            return "second_level_pointer_out_of_range";
        case DiagnosticCode::second_level_entry_reserved_bits:
            return "second_level_entry_reserved_bits";
        case DiagnosticCode::second_level_snoop_disallowed:
            return "second_level_snoop_disallowed";
        case DiagnosticCode::second_level_transient_mapping:
            return "second_level_transient_mapping";
        case DiagnosticCode::superpage_not_allowed:
            return "superpage_not_allowed";
        case DiagnosticCode::superpage_misaligned:
            return "superpage_misaligned";
        case DiagnosticCode::superpage_out_of_range:
            return "superpage_out_of_range";
        case DiagnosticCode::write_without_read:
            return "write_without_read";
        case DiagnosticCode::page_table_cycle:
            return "page_table_cycle";
        case DiagnosticCode::host_reserved_overlap:
            return "host_reserved_overlap";
        case DiagnosticCode::tenant_permission_violation:
            return "tenant_permission_violation";
        case DiagnosticCode::traversal_limit_exceeded:
            return "traversal_limit_exceeded";
    }
    return "unknown";
}

std::string to_string(Pgtt pgtt) {
    switch (pgtt) {
        case Pgtt::first_stage_only:
            return "first_stage_only";
        case Pgtt::second_stage_only:
            return "second_stage_only";
        case Pgtt::nested:
            return "nested";
        case Pgtt::pass_through:
            return "pass_through";
    }
    return "unknown";
}

}  // namespace vtd
