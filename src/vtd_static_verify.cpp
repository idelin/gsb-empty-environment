#include "vtd_static_verify.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace vtd {
namespace {

[[nodiscard]] std::uint32_t first_set_bit(std::uint64_t value) noexcept {
    for (std::uint32_t bit = 0; bit < 64U; ++bit) {
        if ((value & (std::uint64_t{1} << bit)) != 0U) {
            return bit;
        }
    }
    return 0U;
}

[[nodiscard]] std::uint64_t address_mask(std::uint8_t mgaw) noexcept {
    if (mgaw >= 64U) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    if (mgaw == 0U) {
        return 0U;
    }
    return (std::uint64_t{1} << mgaw) - 1U;
}

[[nodiscard]] bool address_fits(std::uint64_t value,
                                std::uint8_t mgaw) noexcept {
    return (value & ~address_mask(mgaw)) == 0U;
}

void add_diagnostic(std::vector<Diagnostic>& diagnostics, ErrorCode code,
                    DiagnosticLevel level, std::string structure,
                    std::uint64_t entry_address,
                    std::uint64_t gpa = 0, std::uint64_t hpa = 0,
                    std::uint32_t bit = 0, std::string detail = {}) {
    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.level = level;
    diagnostic.structure = std::move(structure);
    diagnostic.bit = bit;
    diagnostic.entry_address = entry_address;
    diagnostic.gpa = gpa;
    diagnostic.hpa = hpa;
    diagnostic.detail = std::move(detail);
    diagnostics.push_back(std::move(diagnostic));
}

void add_error(std::vector<Diagnostic>& diagnostics, ErrorCode code,
               std::string structure, std::uint64_t entry_address,
               std::uint64_t gpa = 0, std::uint64_t hpa = 0,
               std::uint32_t bit = 0, std::string detail = {}) {
    add_diagnostic(diagnostics, code, DiagnosticLevel::Error,
                   std::move(structure), entry_address, gpa, hpa, bit,
                   std::move(detail));
}

void add_warning(std::vector<Diagnostic>& diagnostics, ErrorCode code,
                 std::string structure, std::uint64_t entry_address,
                 std::uint64_t gpa = 0, std::uint64_t hpa = 0,
                 std::uint32_t bit = 0, std::string detail = {}) {
    add_diagnostic(diagnostics, code, DiagnosticLevel::Warning,
                   std::move(structure), entry_address, gpa, hpa, bit,
                   std::move(detail));
}

void check_reserved(std::vector<Diagnostic>& diagnostics, std::uint64_t value,
                    std::uint64_t reserved_mask, const std::string& structure,
                    std::uint64_t entry_address, std::uint32_t base_bit,
                    bool enabled) {
    if (!enabled) {
        return;
    }
    const std::uint64_t offending = value & reserved_mask;
    if (offending == 0U) {
        return;
    }
    add_error(diagnostics, ErrorCode::ReservedBitSet, structure,
              entry_address, 0U, 0U,
              base_bit + first_set_bit(offending),
              "reserved bit is non-zero");
}

void check_pointer_address(std::vector<Diagnostic>& diagnostics,
                           std::uint64_t pointer, const std::string& structure,
                           std::uint64_t entry_address, std::uint32_t bit,
                           const DecodeConfig& config) {
    if ((pointer & (kPageSize - 1U)) != 0U) {
        add_error(diagnostics, ErrorCode::MisalignedPageTableBase, structure,
                  entry_address, 0U, pointer, bit,
                  "page-table base is not 4KB aligned");
    }
    if (!address_fits(pointer, config.mgaw)) {
        add_error(diagnostics, ErrorCode::AddressExceedsMgaw, structure,
                  entry_address, 0U, pointer, bit,
                  "page-table base exceeds configured MGAW");
    }
}

void check_decode_config(std::vector<Diagnostic>& diagnostics,
                         const DecodeConfig& config) {
    if (config.mgaw < 12U || config.mgaw > 63U) {
        add_error(diagnostics, ErrorCode::InvalidConfig, "DecodeConfig",
                  0U, 0U, 0U, 0U,
                  "MGAW must be between 12 and 63 bits");
    }
}

[[nodiscard]] bool checked_add(std::uint64_t lhs, std::uint64_t rhs,
                               std::uint64_t& result) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

[[nodiscard]] bool checked_end(std::uint64_t base, std::uint64_t size,
                               std::uint64_t& end) noexcept {
    if (size == 0U) {
        return false;
    }
    if (size - 1U > std::numeric_limits<std::uint64_t>::max() - base) {
        return false;
    }
    end = base + size;
    return true;
}

struct ResolvedBinding {
    RootEntry root;
    ContextEntry context;
    PasidDirectoryEntry directory;
    PasidTableEntry pasid_entry;
    std::uint64_t pasid_directory_entry_address = 0;
    std::uint64_t pasid_table_entry_address = 0;
};

}  // namespace

std::string_view error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "none";
        case ErrorCode::TruncatedInput:
            return "truncated_input";
        case ErrorCode::ReservedBitSet:
            return "reserved_bit_set";
        case ErrorCode::MisalignedPageTableBase:
            return "misaligned_page_table_base";
        case ErrorCode::AddressExceedsMgaw:
            return "address_exceeds_mgaw";
        case ErrorCode::InvalidAddressWidth:
            return "invalid_address_width";
        case ErrorCode::UnsupportedPgtt:
            return "unsupported_pgtt";
        case ErrorCode::NotPresent:
            return "not_present";
        case ErrorCode::PasidDirectoryDisabled:
            return "pasid_directory_disabled";
        case ErrorCode::PasidIndexOutOfRange:
            return "pasid_index_out_of_range";
        case ErrorCode::PasidDirectoryNotPresent:
            return "pasid_directory_not_present";
        case ErrorCode::PasidTableNotPresent:
            return "pasid_table_not_present";
        case ErrorCode::PasidEntryNotPresent:
            return "pasid_entry_not_present";
        case ErrorCode::ReadFailure:
            return "read_failure";
        case ErrorCode::PageTableLoop:
            return "page_table_loop";
        case ErrorCode::FlptPageReadRequired:
            return "flpt_page_read_required";
        case ErrorCode::FlptPageWriteRequiredForAd:
            return "flpt_page_write_required_for_ad";
        case ErrorCode::GpaTranslationMissing:
            return "gpa_translation_missing";
        case ErrorCode::SlptPageSizeUnsupported:
            return "slpt_page_size_unsupported";
        case ErrorCode::MappingNotTargetVm:
            return "mapping_not_target_vm";
        case ErrorCode::ForeignVmHpa:
            return "foreign_vm_hpa";
        case ErrorCode::HypervisorSensitiveHpa:
            return "hypervisor_sensitive_hpa";
        case ErrorCode::MmioHpaRejected:
            return "mmio_hpa_rejected";
        case ErrorCode::UnmappedHpa:
            return "unmapped_hpa";
        case ErrorCode::LargePageOverflow:
            return "large_page_overflow";
        case ErrorCode::PassThroughBypass:
            return "pass_through_bypass";
        case ErrorCode::TraversalLimitExceeded:
            return "traversal_limit_exceeded";
        case ErrorCode::DidDomainConflict:
            return "did_domain_conflict";
        case ErrorCode::UnsupportedMode:
            return "unsupported_mode";
        case ErrorCode::InvalidConfig:
            return "invalid_config";
        case ErrorCode::MalformedEntry:
            return "malformed_entry";
        case ErrorCode::NoDmaPermissions:
            return "no_dma_permissions";
    }
    return "unknown";
}

std::uint64_t load_le64(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0U;
    for (std::uint32_t index = 0U; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(data[index])
                 << (index * 8U);
    }
    return value;
}

DecodeResult<RootEntry> parse_root_entry(const std::uint8_t* data,
                                         std::size_t size,
                                         const DecodeConfig& config) {
    DecodeResult<RootEntry> result;
    check_decode_config(result.diagnostics, config);
    if (data == nullptr || size < kRootEntryBytes) {
        add_error(result.diagnostics, ErrorCode::TruncatedInput, "RootEntry",
                  0U, 0U, 0U, 0U,
                  "root entry requires 16 little-endian bytes");
        return result;
    }

    const std::uint64_t word0 = load_le64(data);
    const std::uint64_t word1 = load_le64(data + 8U);
    result.value.present = (word0 & 1U) != 0U;
    result.value.context_table_pointer =
        word0 & ~(static_cast<std::uint64_t>(kPageSize) - 1U);

    check_reserved(result.diagnostics, word0, 0x0000000000000FFEULL,
                   "RootEntry", 0U, 0U, config.validate_reserved_bits);
    check_reserved(result.diagnostics, word1,
                   std::numeric_limits<std::uint64_t>::max(), "RootEntry",
                   0U, 64U, config.validate_reserved_bits);

    if (result.value.present) {
        check_pointer_address(result.diagnostics, result.value.context_table_pointer,
                              "RootEntry", 0U, 12U, config);
    }
    return result;
}

DecodeResult<ContextEntry> parse_context_entry(const std::uint8_t* data,
                                                std::size_t size,
                                                const DecodeConfig& config) {
    DecodeResult<ContextEntry> result;
    check_decode_config(result.diagnostics, config);
    if (data == nullptr || size < kContextEntryBytes) {
        add_error(result.diagnostics, ErrorCode::TruncatedInput,
                  "ContextEntry", 0U, 0U, 0U, 0U,
                  "context entry requires 32 little-endian bytes");
        return result;
    }

    const std::uint64_t word0 = load_le64(data);
    const std::uint64_t word1 = load_le64(data + 8U);
    const std::uint64_t word2 = load_le64(data + 16U);
    const std::uint64_t word3 = load_le64(data + 24U);
    result.value.present = (word0 & 1U) != 0U;
    result.value.dte = (word0 & (std::uint64_t{1} << 2U)) != 0U;
    result.value.pdts =
        static_cast<std::uint8_t>((word0 >> 9U) & 0x7U);
    result.value.pasid_directory_pointer =
        word0 & ~(static_cast<std::uint64_t>(kPageSize) - 1U);
    result.value.rid_pasid =
        static_cast<std::uint32_t>(word1 & 0x00000000000FFFFFULL);

    check_reserved(result.diagnostics, word0, 0x00000000000001FAULL,
                   "ContextEntry", 0U, 0U, config.validate_reserved_bits);
    check_reserved(result.diagnostics, word1, 0xFFFFFFFFFFF00000ULL,
                   "ContextEntry", 0U, 64U, config.validate_reserved_bits);
    check_reserved(result.diagnostics, word2,
                   std::numeric_limits<std::uint64_t>::max(), "ContextEntry",
                   0U, 128U, config.validate_reserved_bits);
    check_reserved(result.diagnostics, word3,
                   std::numeric_limits<std::uint64_t>::max(), "ContextEntry",
                   0U, 192U, config.validate_reserved_bits);

    if (result.value.present && result.value.dte) {
        check_pointer_address(result.diagnostics,
                              result.value.pasid_directory_pointer,
                              "ContextEntry", 0U, 12U, config);
    }
    return result;
}

DecodeResult<PasidDirectoryEntry> parse_pasid_directory_entry(
    const std::uint8_t* data, std::size_t size, const DecodeConfig& config) {
    DecodeResult<PasidDirectoryEntry> result;
    check_decode_config(result.diagnostics, config);
    if (data == nullptr || size < kPasidDirectoryEntryBytes) {
        add_error(result.diagnostics, ErrorCode::TruncatedInput,
                  "PasidDirectoryEntry", 0U, 0U, 0U, 0U,
                  "PASID directory entry requires 8 little-endian bytes");
        return result;
    }

    const std::uint64_t word0 = load_le64(data);
    result.value.present = (word0 & 1U) != 0U;
    result.value.fault_processing_disable =
        (word0 & (std::uint64_t{1} << 1U)) != 0U;
    result.value.pasid_table_pointer =
        word0 & ~(static_cast<std::uint64_t>(kPageSize) - 1U);

    check_reserved(result.diagnostics, word0, 0x0000000000000FFCULL,
                   "PasidDirectoryEntry", 0U, 0U,
                   config.validate_reserved_bits);
    if (result.value.present) {
        check_pointer_address(result.diagnostics,
                              result.value.pasid_table_pointer,
                              "PasidDirectoryEntry", 0U, 12U, config);
    }
    return result;
}

DecodeResult<PasidTableEntry> parse_pasid_table_entry(
    const std::uint8_t* data, std::size_t size, const DecodeConfig& config) {
    DecodeResult<PasidTableEntry> result;
    check_decode_config(result.diagnostics, config);
    if (data == nullptr || size < kPasidTableEntryBytes) {
        add_error(result.diagnostics, ErrorCode::TruncatedInput,
                  "PasidTableEntry", 0U, 0U, 0U, 0U,
                  "PASID table entry requires 64 little-endian bytes");
        return result;
    }

    std::array<std::uint64_t, 8U> words{};
    for (std::size_t index = 0U; index < words.size(); ++index) {
        words[index] = load_le64(data + index * 8U);
    }

    const std::uint64_t word0 = words[0];
    result.value.present = (word0 & 1U) != 0U;
    const std::uint8_t aw_bits =
        static_cast<std::uint8_t>((word0 >> 2U) & 0x7U);
    if (aw_bits == static_cast<std::uint8_t>(AddressWidth::Bits48)) {
        result.value.address_width = AddressWidth::Bits48;
        result.value.valid_address_width = true;
    } else if (aw_bits == static_cast<std::uint8_t>(AddressWidth::Bits57)) {
        result.value.address_width = AddressWidth::Bits57;
        result.value.valid_address_width = true;
    } else {
        add_error(result.diagnostics, ErrorCode::InvalidAddressWidth,
                  "PasidTableEntry", 0U, 0U, 0U, 2U,
                  "AW must be 010b (48-bit/4-level) or 011b (57-bit/5-level)");
    }

    const std::uint8_t pgtt_bits =
        static_cast<std::uint8_t>((word0 >> 6U) & 0x7U);
    switch (pgtt_bits) {
        case 1U:
            result.value.mode = TranslationMode::FirstLevel;
            break;
        case 2U:
            result.value.mode = TranslationMode::SecondLevel;
            break;
        case 3U:
            result.value.mode = TranslationMode::Nested;
            break;
        case 4U:
            result.value.mode = TranslationMode::PassThrough;
            break;
        default:
            add_error(result.diagnostics, ErrorCode::UnsupportedPgtt,
                      "PasidTableEntry", 0U, 0U, 0U, 6U,
                      "PGTT must be 001b, 010b, 011b, or 100b");
            break;
    }

    result.value.slpt_pointer =
        word0 & ~(static_cast<std::uint64_t>(kPageSize) - 1U);
    result.value.did = static_cast<std::uint16_t>(words[1] & 0xFFFFU);
    result.value.sre = (words[2] & (std::uint64_t{1} << 0U)) != 0U;
    result.value.wpe = (words[2] & (std::uint64_t{1} << 4U)) != 0U;
    result.value.nxe = (words[2] & (std::uint64_t{1} << 5U)) != 0U;
    result.value.eafe = (words[2] & (std::uint64_t{1} << 6U)) != 0U;
    result.value.flpt_pointer =
        words[2] & ~(static_cast<std::uint64_t>(kPageSize) - 1U);

    check_reserved(result.diagnostics, word0, 0x0000000000000E22ULL,
                   "PasidTableEntry", 0U, 0U,
                   config.validate_reserved_bits);
    check_reserved(result.diagnostics, words[1], 0xFFFFFFFFFFFF0000ULL,
                   "PasidTableEntry", 0U, 64U,
                   config.validate_reserved_bits);
    check_reserved(result.diagnostics, words[2], 0x0000000000000F8EULL,
                   "PasidTableEntry", 0U, 128U,
                   config.validate_reserved_bits);
    for (std::size_t index = 3U; index < words.size(); ++index) {
        check_reserved(result.diagnostics, words[index],
                       std::numeric_limits<std::uint64_t>::max(),
                       "PasidTableEntry", 0U,
                       static_cast<std::uint32_t>(index * 64U),
                       config.validate_reserved_bits);
    }

    if (!result.value.present) {
        return result;
    }
    if (result.value.mode == TranslationMode::SecondLevel ||
        result.value.mode == TranslationMode::Nested ||
        result.value.mode == TranslationMode::FirstLevel) {
        check_pointer_address(result.diagnostics, result.value.slpt_pointer,
                              "PasidTableEntry", 0U, 12U, config);
    }
    if (result.value.mode == TranslationMode::Nested) {
        check_pointer_address(result.diagnostics, result.value.flpt_pointer,
                              "PasidTableEntry", 0U, 140U, config);
    }
    return result;
}

bool HpaOwnershipMap::add_region(const HpaRegion& region) {
    std::uint64_t end = 0U;
    if (region.size == 0U || !checked_end(region.base, region.size, end) ||
        region.kind == HpaKind::Unmapped) {
        return false;
    }
    for (const HpaRegion& existing : regions_) {
        std::uint64_t existing_end = 0U;
        if (!checked_end(existing.base, existing.size, existing_end)) {
            return false;
        }
        if (region.base < existing_end && existing.base < end) {
            return false;
        }
    }
    regions_.push_back(region);
    std::sort(regions_.begin(), regions_.end(),
              [](const HpaRegion& lhs, const HpaRegion& rhs) {
                  return lhs.base < rhs.base;
              });
    return true;
}

void HpaOwnershipMap::clear() { regions_.clear(); }

std::size_t HpaOwnershipMap::size() const noexcept { return regions_.size(); }

const std::vector<HpaRegion>& HpaOwnershipMap::regions() const noexcept {
    return regions_;
}

HpaKind HpaOwnershipMap::kind_at(std::uint64_t hpa,
                                  std::uint64_t* vm_id) const noexcept {
    const HpaRegion* region = region_at(hpa);
    if (region == nullptr) {
        if (vm_id != nullptr) {
            *vm_id = 0U;
        }
        return HpaKind::Unmapped;
    }
    if (vm_id != nullptr) {
        *vm_id = region->vm_id;
    }
    return region->kind;
}

const HpaRegion* HpaOwnershipMap::region_at(std::uint64_t hpa) const noexcept {
    for (const HpaRegion& region : regions_) {
        if (hpa < region.base) {
            return nullptr;
        }
        std::uint64_t end = 0U;
        if (!checked_end(region.base, region.size, end)) {
            return nullptr;
        }
        if (hpa < end) {
            return &region;
        }
    }
    return nullptr;
}

bool HpaOwnershipMap::range_is_pure(std::uint64_t base, std::uint64_t size,
                                    HpaKind kind,
                                    std::uint64_t vm_id) const noexcept {
    std::uint64_t end = 0U;
    if (!checked_end(base, size, end)) {
        return false;
    }
    std::uint64_t cursor = base;
    for (const HpaRegion& region : regions_) {
        std::uint64_t region_end = 0U;
        if (!checked_end(region.base, region.size, region_end)) {
            return false;
        }
        if (region_end <= cursor) {
            continue;
        }
        if (region.base > cursor) {
            return false;
        }
        if (region.kind != kind ||
            (kind == HpaKind::TargetVm && region.vm_id != vm_id)) {
            return false;
        }
        cursor = std::min(region_end, end);
        if (cursor >= end) {
            return true;
        }
    }
    return cursor >= end;
}

bool VerificationResult::passed() const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.level == DiagnosticLevel::Error) {
            return false;
        }
    }
    return true;
}

bool DidResolution::ok() const noexcept {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.level == DiagnosticLevel::Error) {
            return false;
        }
    }
    return resolved;
}

namespace {

[[nodiscard]] bool valid_verification_config(
    const VerificationConfig& config, std::vector<Diagnostic>& diagnostics) {
    bool valid = true;
    if (config.mgaw < 12U || config.mgaw > 63U) {
        add_error(diagnostics, ErrorCode::InvalidConfig, "VerificationConfig",
                  0U, 0U, 0U, 0U,
                  "MGAW must be between 12 and 63 bits");
        valid = false;
    }
    if ((config.root_table_hpa & (kPageSize - 1U)) != 0U) {
        add_error(diagnostics, ErrorCode::MisalignedPageTableBase,
                  "VerificationConfig", 0U, 0U, config.root_table_hpa, 0U,
                  "root table base is not 4KB aligned");
        valid = false;
    }
    if (!address_fits(config.root_table_hpa, config.mgaw)) {
        add_error(diagnostics, ErrorCode::AddressExceedsMgaw,
                  "VerificationConfig", 0U, 0U, config.root_table_hpa, 0U,
                  "root table base exceeds configured MGAW");
        valid = false;
    }
    if (config.max_table_nodes == 0U) {
        add_error(diagnostics, ErrorCode::InvalidConfig, "VerificationConfig",
                  0U, 0U, 0U, 0U,
                  "max_table_nodes must be non-zero");
        valid = false;
    }
    return valid;
}

[[nodiscard]] DecodeConfig decode_config_for(
    const VerificationConfig& config) {
    DecodeConfig decode_config;
    decode_config.mgaw = config.mgaw;
    decode_config.validate_reserved_bits = true;
    return decode_config;
}

[[nodiscard]] bool read_memory(const MemoryReader& memory,
                               std::uint64_t address, void* destination,
                               std::size_t size,
                               std::vector<Diagnostic>& diagnostics,
                               const std::string& structure) {
    if (!memory.read(address, destination, size)) {
        add_error(diagnostics, ErrorCode::ReadFailure, structure, address,
                  0U, address, 0U, "host memory read failed");
        return false;
    }
    return true;
}

void append_decoder_diagnostics(std::vector<Diagnostic>& destination,
                                const std::vector<Diagnostic>& source,
                                std::uint64_t entry_address) {
    for (const Diagnostic& original : source) {
        Diagnostic diagnostic = original;
        if (diagnostic.entry_address == 0U) {
            diagnostic.entry_address = entry_address;
        }
        destination.push_back(std::move(diagnostic));
    }
}

[[nodiscard]] bool resolve_binding_internal(
    const MemoryReader& memory, const VerificationConfig& config,
    std::uint16_t bdf, std::uint32_t pasid, ResolvedBinding& binding,
    std::vector<Diagnostic>& diagnostics) {
    const DecodeConfig decode = decode_config_for(config);
    std::uint64_t root_entry_address = 0U;
    if (!checked_add(
            config.root_table_hpa,
            static_cast<std::uint64_t>(
                static_cast<std::uint8_t>(bdf >> 8U)) *
                kRootEntryBytes,
            root_entry_address)) {
        add_error(diagnostics, ErrorCode::AddressExceedsMgaw, "RootEntry",
                  config.root_table_hpa, 0U, 0U, 0U,
                  "root entry address overflows");
        return false;
    }

    std::array<std::uint8_t, kRootEntryBytes> root_bytes{};
    if (!read_memory(memory, root_entry_address, root_bytes.data(),
                     root_bytes.size(), diagnostics, "RootEntry")) {
        return false;
    }
    DecodeResult<RootEntry> root =
        parse_root_entry(root_bytes.data(), root_bytes.size(), decode);
    append_decoder_diagnostics(diagnostics, root.diagnostics,
                               root_entry_address);
    if (!root.ok()) {
        return false;
    }
    if (!root.value.present) {
        add_error(diagnostics, ErrorCode::NotPresent, "RootEntry",
                  root_entry_address, 0U, 0U, 0U,
                  "scalable-mode root entry is not present");
        return false;
    }
    binding.root = root.value;

    const std::uint64_t devfn =
        static_cast<std::uint64_t>(bdf & 0x00FFU);
    std::uint64_t context_entry_address = 0U;
    if (!checked_add(root.value.context_table_pointer,
                     devfn * kContextEntryBytes, context_entry_address)) {
        add_error(diagnostics, ErrorCode::AddressExceedsMgaw, "ContextEntry",
                  root_entry_address, 0U, 0U, 0U,
                  "context entry address overflows");
        return false;
    }
    std::array<std::uint8_t, kContextEntryBytes> context_bytes{};
    if (!read_memory(memory, context_entry_address, context_bytes.data(),
                     context_bytes.size(), diagnostics, "ContextEntry")) {
        return false;
    }
    DecodeResult<ContextEntry> context =
        parse_context_entry(context_bytes.data(), context_bytes.size(), decode);
    append_decoder_diagnostics(diagnostics, context.diagnostics,
                               context_entry_address);
    if (!context.ok()) {
        return false;
    }
    if (!context.value.present) {
        add_error(diagnostics, ErrorCode::NotPresent, "ContextEntry",
                  context_entry_address, 0U, 0U, 0U,
                  "scalable-mode context entry is not present");
        return false;
    }
    if (!context.value.dte) {
        add_error(diagnostics, ErrorCode::PasidDirectoryDisabled,
                  "ContextEntry", context_entry_address, 0U, 0U, 2U,
                  "DTE is clear; no PASID directory is available");
        return false;
    }
    binding.context = context.value;

    const std::uint32_t pasid_limit_bits =
        static_cast<std::uint32_t>(context.value.pdts) + 7U;
    const std::uint32_t max_pasid =
        pasid_limit_bits >= 32U
            ? std::numeric_limits<std::uint32_t>::max()
            : ((std::uint32_t{1} << pasid_limit_bits) - 1U);
    if (pasid > max_pasid) {
        add_error(diagnostics, ErrorCode::PasidIndexOutOfRange,
                  "ContextEntry", context_entry_address, 0U, 0U, 9U,
                  "PASID exceeds 2^(PDTS+7)-1");
        return false;
    }

    const std::uint64_t directory_index =
        static_cast<std::uint64_t>(pasid >> 6U);
    std::uint64_t directory_entry_address = 0U;
    if (!checked_add(context.value.pasid_directory_pointer,
                     directory_index * kPasidDirectoryEntryBytes,
                     directory_entry_address)) {
        add_error(diagnostics, ErrorCode::AddressExceedsMgaw,
                  "PasidDirectoryEntry", context_entry_address, 0U, 0U, 12U,
                  "PASID directory entry address overflows");
        return false;
    }
    std::array<std::uint8_t, kPasidDirectoryEntryBytes> directory_bytes{};
    if (!read_memory(memory, directory_entry_address, directory_bytes.data(),
                     directory_bytes.size(), diagnostics,
                     "PasidDirectoryEntry")) {
        return false;
    }
    DecodeResult<PasidDirectoryEntry> directory =
        parse_pasid_directory_entry(directory_bytes.data(),
                                    directory_bytes.size(), decode);
    append_decoder_diagnostics(diagnostics, directory.diagnostics,
                               directory_entry_address);
    if (!directory.ok()) {
        return false;
    }
    if (!directory.value.present) {
        add_error(diagnostics, ErrorCode::PasidDirectoryNotPresent,
                  "PasidDirectoryEntry", directory_entry_address, 0U, 0U, 0U,
                  "PASID directory entry is not present");
        return false;
    }
    binding.directory = directory.value;
    binding.pasid_directory_entry_address = directory_entry_address;

    const std::uint64_t table_index =
        static_cast<std::uint64_t>(pasid & 0x3FU);
    std::uint64_t pasid_entry_address = 0U;
    if (!checked_add(directory.value.pasid_table_pointer,
                     table_index * kPasidTableEntryBytes,
                     pasid_entry_address)) {
        add_error(diagnostics, ErrorCode::AddressExceedsMgaw,
                  "PasidTableEntry", directory_entry_address, 0U, 0U, 12U,
                  "PASID table entry address overflows");
        return false;
    }
    std::array<std::uint8_t, kPasidTableEntryBytes> pasid_bytes{};
    if (!read_memory(memory, pasid_entry_address, pasid_bytes.data(),
                     pasid_bytes.size(), diagnostics, "PasidTableEntry")) {
        return false;
    }
    DecodeResult<PasidTableEntry> pasid_entry =
        parse_pasid_table_entry(pasid_bytes.data(), pasid_bytes.size(),
                                decode);
    append_decoder_diagnostics(diagnostics, pasid_entry.diagnostics,
                               pasid_entry_address);
    if (!pasid_entry.ok()) {
        return false;
    }
    if (!pasid_entry.value.present) {
        add_error(diagnostics, ErrorCode::PasidEntryNotPresent,
                  "PasidTableEntry", pasid_entry_address, 0U, 0U, 0U,
                  "PASID table entry is not present");
        return false;
    }
    binding.pasid_entry = pasid_entry.value;
    binding.pasid_table_entry_address = pasid_entry_address;
    return true;
}

[[nodiscard]] unsigned levels_for_width(AddressWidth width) noexcept {
    return width == AddressWidth::Bits57 ? 5U : 4U;
}

[[nodiscard]] std::uint64_t page_size_for_level(unsigned level) noexcept {
    const unsigned shift = 12U + 9U * level;
    return std::uint64_t{1} << shift;
}

[[nodiscard]] std::string hpa_kind_name(HpaKind kind) {
    switch (kind) {
        case HpaKind::Unmapped:
            return "unmapped";
        case HpaKind::TargetVm:
            return "target-vm";
        case HpaKind::OtherVm:
            return "other-vm";
        case HpaKind::Hypervisor:
            return "hypervisor";
        case HpaKind::Mmio:
            return "mmio";
    }
    return "unknown";
}

struct RangeAudit {
    bool acceptable = true;
    ErrorCode code = ErrorCode::None;
    HpaKind kind = HpaKind::Unmapped;
    std::uint64_t vm_id = 0U;
    std::uint64_t bad_hpa = 0U;
};

[[nodiscard]] RangeAudit audit_hpa_range(const HpaOwnershipMap& ownership,
                                         std::uint64_t base,
                                         std::uint64_t size,
                                         const VerificationConfig& config,
                                         bool allow_mmio) {
    RangeAudit audit;
    std::uint64_t end = 0U;
    if (!checked_end(base, size, end)) {
        audit.acceptable = false;
        audit.code = ErrorCode::MalformedEntry;
        audit.bad_hpa = base;
        return audit;
    }

    std::uint64_t cursor = base;
    for (const HpaRegion& region : ownership.regions()) {
        std::uint64_t region_end = 0U;
        if (!checked_end(region.base, region.size, region_end)) {
            audit.acceptable = false;
            audit.code = ErrorCode::MalformedEntry;
            audit.bad_hpa = region.base;
            return audit;
        }
        if (region_end <= cursor) {
            continue;
        }
        if (region.base > cursor) {
            audit.acceptable = false;
            audit.code = ErrorCode::UnmappedHpa;
            audit.kind = HpaKind::Unmapped;
            audit.bad_hpa = cursor;
            return audit;
        }

        const bool target =
            region.kind == HpaKind::TargetVm &&
            region.vm_id == config.target_vm_id;
        const bool mmio_allowed = allow_mmio && region.kind == HpaKind::Mmio;
        if (!target && !mmio_allowed) {
            audit.acceptable = false;
            audit.kind = region.kind;
            audit.vm_id = region.vm_id;
            audit.bad_hpa = std::max(cursor, region.base);
            switch (region.kind) {
                case HpaKind::OtherVm:
                    audit.code = ErrorCode::ForeignVmHpa;
                    break;
                case HpaKind::Hypervisor:
                    audit.code = ErrorCode::HypervisorSensitiveHpa;
                    break;
                case HpaKind::Mmio:
                    audit.code = ErrorCode::MmioHpaRejected;
                    break;
                case HpaKind::TargetVm:
                    audit.code = ErrorCode::ForeignVmHpa;
                    break;
                case HpaKind::Unmapped:
                    audit.code = ErrorCode::UnmappedHpa;
                    break;
            }
            return audit;
        }
        cursor = std::min(region_end, end);
        if (cursor >= end) {
            return audit;
        }
    }
    if (cursor < end) {
        audit.acceptable = false;
        audit.code = ErrorCode::UnmappedHpa;
        audit.kind = HpaKind::Unmapped;
        audit.bad_hpa = cursor;
    }
    return audit;
}

struct WalkState {
    const MemoryReader& memory;
    const HpaOwnershipMap& ownership;
    const VerificationConfig& config;
    VerificationResult& result;
    unsigned slpt_top_level = 0U;
    std::uint64_t table_nodes = 0U;
    bool node_limit_reported = false;
};

[[nodiscard]] bool consume_table_node(WalkState& state) {
    if (state.table_nodes >= state.config.max_table_nodes) {
        if (!state.node_limit_reported) {
            add_error(state.result.diagnostics,
                      ErrorCode::TraversalLimitExceeded,
                      "PageTableWalk", 0U, 0U, 0U, 0U,
                      "max_table_nodes reached; verification aborted");
            state.node_limit_reported = true;
        }
        return false;
    }
    ++state.table_nodes;
    return true;
}

[[nodiscard]] bool read_page_table(
    WalkState& state, std::uint64_t hpa,
    std::array<std::uint8_t, kPageSize>& bytes, const std::string& structure,
    std::uint64_t gpa) {
    if ((hpa & (kPageSize - 1U)) != 0U) {
        add_error(state.result.diagnostics,
                  ErrorCode::MisalignedPageTableBase, structure, 0U, gpa, hpa,
                  12U, "page-table physical base is not 4KB aligned");
        return false;
    }
    if (!address_fits(hpa, state.config.mgaw)) {
        add_error(state.result.diagnostics, ErrorCode::AddressExceedsMgaw,
                  structure, 0U, gpa, hpa, 0U,
                  "page-table physical base exceeds configured MGAW");
        return false;
    }
    if (!read_memory(state.memory, hpa, bytes.data(), bytes.size(),
                     state.result.diagnostics, structure)) {
        return false;
    }
    return true;
}

struct ParsedSlpte {
    bool present = false;
    bool read = false;
    bool write = false;
    bool large_page = false;
    std::uint64_t address = 0U;
};

[[nodiscard]] bool parse_second_stage_entry(
    WalkState& state, std::uint64_t raw, std::uint64_t entry_address,
    unsigned level, ParsedSlpte& parsed) {
    parsed.read = (raw & 1U) != 0U;
    parsed.write = (raw & 2U) != 0U;
    parsed.present = parsed.read || parsed.write;
    if (!parsed.present) {
        return false;
    }

    const std::uint64_t high_reserved = raw & 0xFFF0000000000000ULL;
    if (high_reserved != 0U) {
        add_error(state.result.diagnostics, ErrorCode::ReservedBitSet,
                  "SLPTE", entry_address, 0U, 0U,
                  52U + first_set_bit(high_reserved),
                  "reserved high address bit is non-zero");
        return false;
    }

    parsed.address = raw & kPageAddressMask;
    if (!address_fits(parsed.address, state.config.mgaw)) {
        add_error(state.result.diagnostics, ErrorCode::AddressExceedsMgaw,
                  "SLPTE", entry_address, 0U, parsed.address, 0U,
                  "SLPT leaf address exceeds configured MGAW");
        return false;
    }

    const bool ps = (raw & (std::uint64_t{1} << 7U)) != 0U;
    parsed.large_page = ps && level != 0U;
    if (parsed.large_page) {
        const unsigned shift = 12U + 9U * level;
        if (shift > 30U) {
            add_error(state.result.diagnostics,
                      ErrorCode::SlptPageSizeUnsupported, "SLPTE",
                      entry_address, 0U, parsed.address, 7U,
                      "SLPT large page is larger than the supported 1GB page");
            return false;
        }
        const std::uint64_t page_size = std::uint64_t{1} << shift;
        if ((parsed.address & (page_size - 1U)) != 0U) {
            add_error(state.result.diagnostics,
                      ErrorCode::MisalignedPageTableBase, "SLPTE",
                      entry_address, 0U, parsed.address, 12U,
                      "large-page base is not aligned to its page size");
            return false;
        }
    }
    return true;
}

struct ParsedFlpte {
    bool present = false;
    bool read = false;
    bool write = false;
    bool large_page = false;
    std::uint64_t address = 0U;
};

[[nodiscard]] bool parse_first_stage_entry(
    WalkState& state, std::uint64_t raw, std::uint64_t entry_address,
    unsigned level, ParsedFlpte& parsed) {
    parsed.read = (raw & 1U) != 0U;
    parsed.write = (raw & 2U) != 0U;
    const bool execute = (raw & 4U) != 0U;
    parsed.present = parsed.read || parsed.write || execute;
    if (!parsed.present) {
        return false;
    }

    const std::uint64_t high_reserved = raw & 0xFFF0000000000000ULL;
    if (high_reserved != 0U) {
        add_error(state.result.diagnostics, ErrorCode::ReservedBitSet,
                  "FLPTE", entry_address, 0U, 0U,
                  52U + first_set_bit(high_reserved),
                  "reserved high address bit is non-zero");
        return false;
    }

    parsed.address = raw & kPageAddressMask;
    if (!address_fits(parsed.address, state.config.mgaw)) {
        add_error(state.result.diagnostics, ErrorCode::AddressExceedsMgaw,
                  "FLPTE", entry_address, 0U, parsed.address, 0U,
                  "first-stage address exceeds configured MGAW");
        return false;
    }

    const bool ps = (raw & (std::uint64_t{1} << 7U)) != 0U;
    parsed.large_page = ps && level != 0U;
    if (parsed.large_page) {
        const unsigned shift = 12U + 9U * level;
        if (shift > 30U) {
            add_error(state.result.diagnostics,
                      ErrorCode::SlptPageSizeUnsupported, "FLPTE",
                      entry_address, 0U, parsed.address, 7U,
                      "first-stage large page is larger than 1GB");
            return false;
        }
        const std::uint64_t page_size = std::uint64_t{1} << shift;
        if ((parsed.address & (page_size - 1U)) != 0U) {
            add_error(state.result.diagnostics,
                      ErrorCode::MisalignedPageTableBase, "FLPTE",
                      entry_address, 0U, parsed.address, 12U,
                      "first-stage large-page base is not page aligned");
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool path_contains(const std::vector<std::uint64_t>& path,
                                 std::uint64_t address) noexcept {
    return std::find(path.begin(), path.end(), address) != path.end();
}

struct SlptSegment {
    std::uint64_t gpa = 0U;
    std::uint64_t hpa = 0U;
    std::uint64_t size = 0U;
    bool read = false;
    bool write = false;
    bool large_page = false;
};

void translate_slpt_range(WalkState& state, std::uint64_t table_hpa,
                          unsigned level, std::uint64_t coverage_base,
                          std::uint64_t request_base, std::uint64_t request_end,
                          std::vector<std::uint64_t>& path,
                          std::vector<SlptSegment>& segments) {
    if (!consume_table_node(state)) {
        return;
    }
    std::array<std::uint8_t, kPageSize> table_bytes{};
    if (!read_page_table(state, table_hpa, table_bytes, "SLPT", coverage_base)) {
        return;
    }

    const std::uint64_t page_size = page_size_for_level(level);
    const unsigned shift = 12U + 9U * level;
    if (coverage_base >= request_end) {
        return;
    }
    const std::uint64_t relative_start =
        request_base > coverage_base ? request_base - coverage_base : 0U;
    const std::uint64_t relative_end = request_end - coverage_base;
    const std::uint64_t first_index = relative_start >> shift;
    const std::uint64_t last_index = (relative_end - 1U) >> shift;

    for (std::uint64_t index = first_index;
         index <= last_index && index < 512U; ++index) {
        const std::uint64_t entry_address = table_hpa + index * 8U;
        const std::uint64_t raw =
            load_le64(table_bytes.data() + index * 8U);
        if (raw == 0U) {
            continue;
        }
        ParsedSlpte entry;
        if (!parse_second_stage_entry(state, raw, entry_address, level, entry)) {
            continue;
        }

        const std::uint64_t region_base = coverage_base + index * page_size;
        if (entry.large_page || level == 0U) {
            const std::uint64_t leaf_size =
                entry.large_page ? page_size : static_cast<std::uint64_t>(kPageSize);
            std::uint64_t leaf_gpa_end = 0U;
            if (!checked_end(region_base, leaf_size, leaf_gpa_end)) {
                add_error(state.result.diagnostics, ErrorCode::MalformedEntry,
                          "SLPTE", entry_address, region_base, entry.address,
                          12U, "SLPT leaf range overflows");
                continue;
            }
            const std::uint64_t start = std::max(region_base, request_base);
            const std::uint64_t end = std::min(leaf_gpa_end, request_end);
            if (start >= end) {
                continue;
            }
            SlptSegment segment;
            segment.gpa = start;
            segment.hpa = entry.address + (start - region_base);
            segment.size = end - start;
            segment.read = entry.read;
            segment.write = entry.write;
            segment.large_page = entry.large_page;
            segments.push_back(segment);
            continue;
        }

        if (path_contains(path, entry.address)) {
            add_error(state.result.diagnostics, ErrorCode::PageTableLoop,
                      "SLPT", entry_address, region_base, entry.address, 0U,
                      "SLPT page-table loop detected");
            continue;
        }
        path.push_back(entry.address);
        translate_slpt_range(state, entry.address, level - 1U, region_base,
                             request_base, request_end, path, segments);
        path.pop_back();
    }
}

[[nodiscard]] bool ensure_request_coverage(
    WalkState& state, std::uint64_t request_base, std::uint64_t request_size,
    std::vector<SlptSegment>& segments, std::uint64_t gpa,
    const std::string& structure) {
    std::uint64_t request_end = 0U;
    if (!checked_end(request_base, request_size, request_end)) {
        add_error(state.result.diagnostics, ErrorCode::MalformedEntry,
                  structure, 0U, gpa, 0U, 12U,
                  "translation request range overflows");
        return false;
    }
    std::sort(segments.begin(), segments.end(),
              [](const SlptSegment& lhs, const SlptSegment& rhs) {
                  return lhs.gpa < rhs.gpa;
              });
    std::uint64_t cursor = request_base;
    for (const SlptSegment& segment : segments) {
        std::uint64_t segment_end = 0U;
        if (!checked_end(segment.gpa, segment.size, segment_end)) {
            add_error(state.result.diagnostics, ErrorCode::MalformedEntry,
                      structure, 0U, gpa, 0U, 12U,
                      "translation segment range overflows");
            return false;
        }
        if (segment_end <= cursor) {
            continue;
        }
        if (segment.gpa > cursor) {
            add_error(state.result.diagnostics,
                      ErrorCode::GpaTranslationMissing, structure, 0U,
                      cursor, 0U, 0U,
                      "GPA range is not fully covered by an SLPT mapping");
            return false;
        }
        cursor = std::max(cursor, segment_end);
        if (cursor >= request_end) {
            return true;
        }
    }
    add_error(state.result.diagnostics, ErrorCode::GpaTranslationMissing,
              structure, 0U, cursor, 0U, 0U,
              "GPA range is not fully covered by an SLPT mapping");
    return false;
}

[[nodiscard]] bool resolve_slpt_table_page(
    WalkState& state, std::uint64_t gpa, std::uint64_t& hpa,
    std::uint64_t table_root_hpa, const std::string& structure,
    bool require_write) {
    if ((gpa & (kPageSize - 1U)) != 0U) {
        add_error(state.result.diagnostics,
                  ErrorCode::MisalignedPageTableBase, structure, 0U, gpa, 0U,
                  12U, "guest page-table base is not 4KB aligned");
        return false;
    }
    if (!address_fits(gpa, state.config.mgaw)) {
        add_error(state.result.diagnostics, ErrorCode::AddressExceedsMgaw,
                  structure, 0U, gpa, 0U, 0U,
                  "guest page-table base exceeds configured MGAW");
        return false;
    }
    std::uint64_t gpa_end = 0U;
    if (!checked_end(gpa, kPageSize, gpa_end)) {
        add_error(state.result.diagnostics, ErrorCode::MalformedEntry,
                  structure, 0U, gpa, 0U, 12U,
                  "guest page-table page range overflows");
        return false;
    }

    std::vector<SlptSegment> segments;
    std::vector<std::uint64_t> path;
    path.push_back(table_root_hpa);
    translate_slpt_range(state, table_root_hpa, state.slpt_top_level, 0U, gpa,
                         gpa_end, path, segments);
    if (!ensure_request_coverage(state, gpa, kPageSize, segments, gpa,
                                 structure)) {
        return false;
    }

    const std::uint64_t expected_hpa = segments.front().hpa;
    for (const SlptSegment& segment : segments) {
        std::uint64_t expected_segment_hpa = 0U;
        if (!checked_add(expected_hpa, segment.gpa - gpa,
                         expected_segment_hpa)) {
            add_error(state.result.diagnostics, ErrorCode::MalformedEntry,
                      structure, 0U, gpa, segment.hpa, 0U,
                      "page-table HPA range overflows");
            return false;
        }
        if (segment.hpa != expected_segment_hpa) {
            add_error(state.result.diagnostics, ErrorCode::MalformedEntry,
                      structure, 0U, gpa, segment.hpa, 0U,
                      "page-table page is not physically contiguous");
            return false;
        }
        if (!segment.read) {
            add_error(state.result.diagnostics,
                      ErrorCode::FlptPageReadRequired, structure, 0U, gpa,
                      segment.hpa, 0U,
                      "first-stage page-table page lacks SLPT read permission");
            return false;
        }
        if (require_write && !segment.write) {
            add_error(state.result.diagnostics,
                      ErrorCode::FlptPageWriteRequiredForAd, structure, 0U,
                      gpa, segment.hpa, 1U,
                      "A/D updates require SLPT write permission on first-stage page-table pages");
            return false;
        }
    }

    const RangeAudit audit =
        audit_hpa_range(state.ownership, expected_hpa, kPageSize, state.config,
                        false);
    if (!audit.acceptable) {
        add_error(state.result.diagnostics, audit.code, structure, 0U, gpa,
                  audit.bad_hpa, 0U,
                  "first-stage page-table page is not owned by the target VM");
        return false;
    }
    hpa = expected_hpa;
    return true;
}

void report_mapping_audit(WalkState& state, const RangeAudit& audit,
                          std::uint64_t gpa, std::uint64_t hpa,
                          std::uint64_t size, bool large_page,
                          const std::string& structure) {
    if (audit.acceptable) {
        return;
    }
    std::string detail = "HPA range is not exclusively owned by the target VM";
    if (!audit.acceptable) {
        detail += ": kind=" + hpa_kind_name(audit.kind);
        if (audit.kind == HpaKind::TargetVm ||
            audit.kind == HpaKind::OtherVm) {
            detail += ", vm_id=" + std::to_string(audit.vm_id);
        }
        detail += ", size=" + std::to_string(size);
    }
    add_error(state.result.diagnostics, audit.code, structure, 0U, gpa,
              audit.bad_hpa, 0U, std::move(detail));
    if (large_page) {
        add_error(state.result.diagnostics, ErrorCode::LargePageOverflow,
                  structure, 0U, gpa, hpa, 7U,
                  "large page crosses an HPA ownership boundary");
    }
}

void record_mapping(WalkState& state, const DmaMapping& mapping) {
    state.result.mappings.push_back(mapping);
    if (!mapping.read && !mapping.write) {
        add_warning(state.result.diagnostics, ErrorCode::NoDmaPermissions,
                    "DmaMapping", 0U, mapping.gpa, mapping.hpa, 0U,
                    "page is reachable but has no DMA read/write permission");
    }
}

void walk_slpt_all(WalkState& state, std::uint64_t table_hpa, unsigned level,
                   std::uint64_t coverage_base,
                   std::vector<std::uint64_t>& path, bool record_dma) {
    if (!consume_table_node(state)) {
        return;
    }
    std::array<std::uint8_t, kPageSize> table_bytes{};
    if (!read_page_table(state, table_hpa, table_bytes, "SLPT", coverage_base)) {
        return;
    }
    const std::uint64_t page_size = page_size_for_level(level);

    for (std::uint64_t index = 0U; index < 512U; ++index) {
        const std::uint64_t entry_address = table_hpa + index * 8U;
        const std::uint64_t raw =
            load_le64(table_bytes.data() + index * 8U);
        if (raw == 0U) {
            continue;
        }
        ParsedSlpte entry;
        if (!parse_second_stage_entry(state, raw, entry_address, level, entry)) {
            continue;
        }
        const std::uint64_t region_base = coverage_base + index * page_size;
        if (entry.large_page || level == 0U) {
            const std::uint64_t leaf_size =
                entry.large_page ? page_size : static_cast<std::uint64_t>(kPageSize);
            const RangeAudit audit =
                audit_hpa_range(state.ownership, entry.address, leaf_size,
                                state.config, state.config.allow_mmio);
            report_mapping_audit(state, audit, region_base, entry.address,
                                 leaf_size, entry.large_page, "SLPT");
            if (record_dma) {
                DmaMapping mapping;
                mapping.virtual_address = region_base;
                mapping.gpa = region_base;
                mapping.hpa = entry.address;
                mapping.size = leaf_size;
                mapping.read = entry.read;
                mapping.write = entry.write;
                mapping.second_stage_large_page = entry.large_page;
                record_mapping(state, mapping);
            }
            continue;
        }

        if (path_contains(path, entry.address)) {
            add_error(state.result.diagnostics, ErrorCode::PageTableLoop,
                      "SLPT", entry_address, region_base, entry.address, 0U,
                      "SLPT page-table loop detected");
            continue;
        }
        path.push_back(entry.address);
        walk_slpt_all(state, entry.address, level - 1U, region_base, path,
                      record_dma);
        path.pop_back();
    }
}

void walk_flpt_all(WalkState& state, std::uint64_t table_gpa, unsigned level,
                   std::uint64_t coverage_va_base, std::uint64_t table_root_hpa,
                   std::vector<std::uint64_t>& path) {
    std::uint64_t table_hpa = 0U;
    if (!resolve_slpt_table_page(state, table_gpa, table_hpa, table_root_hpa,
                                 "FLPT", state.config.ad_updates)) {
        return;
    }
    if (path_contains(path, table_hpa)) {
        add_error(state.result.diagnostics, ErrorCode::PageTableLoop,
                  "FLPT", 0U, table_gpa, table_hpa, 0U,
                  "FLPT page-table loop detected through HPA aliasing");
        return;
    }
    if (!consume_table_node(state)) {
        return;
    }
    path.push_back(table_hpa);

    std::array<std::uint8_t, kPageSize> table_bytes{};
    if (!read_page_table(state, table_hpa, table_bytes, "FLPT", table_gpa)) {
        path.pop_back();
        return;
    }
    const std::uint64_t page_size = page_size_for_level(level);

    for (std::uint64_t index = 0U; index < 512U; ++index) {
        const std::uint64_t entry_address = table_hpa + index * 8U;
        const std::uint64_t raw =
            load_le64(table_bytes.data() + index * 8U);
        if (raw == 0U) {
            continue;
        }
        ParsedFlpte entry;
        if (!parse_first_stage_entry(state, raw, entry_address, level, entry)) {
            continue;
        }
        const std::uint64_t region_va_base =
            coverage_va_base + index * page_size;
        if (entry.large_page || level == 0U) {
            const std::uint64_t leaf_size =
                entry.large_page ? page_size : static_cast<std::uint64_t>(kPageSize);
            const std::uint64_t offset = region_va_base & (leaf_size - 1U);
            const std::uint64_t gpa = entry.address + offset;
            std::uint64_t gpa_end = 0U;
            if (!checked_end(gpa, leaf_size, gpa_end) ||
                !address_fits(gpa_end - 1U, state.config.mgaw)) {
                add_error(state.result.diagnostics,
                          ErrorCode::AddressExceedsMgaw, "FLPTE",
                          entry_address, gpa, entry.address, 12U,
                          "first-stage leaf GPA range exceeds configured MGAW");
                continue;
            }

            std::vector<SlptSegment> segments;
            std::vector<std::uint64_t> slpt_path;
            slpt_path.push_back(table_root_hpa);
            translate_slpt_range(state, table_root_hpa, state.slpt_top_level,
                                 0U, gpa,
                                 gpa_end, slpt_path, segments);
            if (!ensure_request_coverage(state, gpa, leaf_size, segments, gpa,
                                         "FLPTE")) {
                continue;
            }
            for (const SlptSegment& segment : segments) {
                const RangeAudit audit =
                    audit_hpa_range(state.ownership, segment.hpa, segment.size,
                                    state.config, state.config.allow_mmio);
                report_mapping_audit(state, audit, segment.gpa, segment.hpa,
                                     segment.size,
                                     entry.large_page || segment.large_page,
                                     "NestedMapping");

                DmaMapping mapping;
                mapping.virtual_address =
                    region_va_base + (segment.gpa - gpa);
                mapping.gpa = segment.gpa;
                mapping.hpa = segment.hpa;
                mapping.size = segment.size;
                mapping.read = entry.read && segment.read;
                mapping.write = entry.write && segment.write;
                mapping.first_stage_large_page = entry.large_page;
                mapping.second_stage_large_page = segment.large_page;
                record_mapping(state, mapping);
            }
            continue;
        }

        walk_flpt_all(state, entry.address, level - 1U, region_va_base,
                      table_root_hpa, path);
    }
    path.pop_back();
}

[[nodiscard]] unsigned slpt_levels_for_entry(
    const PasidTableEntry& entry) noexcept {
    return levels_for_width(entry.address_width);
}

[[nodiscard]] unsigned slpt_top_level(
    const PasidTableEntry& entry) noexcept {
    return slpt_levels_for_entry(entry) - 1U;
}

void check_did_conflicts(WalkState& state, const ResolvedBinding& binding,
                         std::uint16_t bdf, std::uint32_t pasid,
                         std::uint32_t security_domain,
                         const std::vector<DeviceBinding>& peers) {
    for (const DeviceBinding& peer : peers) {
        if (peer.bdf == bdf && peer.pasid == pasid) {
            continue;
        }
        ResolvedBinding peer_binding;
        std::vector<Diagnostic> peer_diagnostics;
        if (!resolve_binding_internal(state.memory, state.config, peer.bdf,
                                      peer.pasid, peer_binding,
                                      peer_diagnostics)) {
            continue;
        }
        if (peer.security_domain != security_domain &&
            peer_binding.pasid_entry.did == binding.pasid_entry.did) {
            add_error(
                state.result.diagnostics, ErrorCode::DidDomainConflict,
                "PasidTableEntry", peer_binding.pasid_table_entry_address,
                0U, 0U, 64U,
                "security domains " + std::to_string(security_domain) +
                    " and " + std::to_string(peer.security_domain) +
                    " reuse DID " +
                    std::to_string(binding.pasid_entry.did) + " (BDF " +
                    std::to_string(bdf) + " and " + std::to_string(peer.bdf) +
                    ")");
        }
    }
}

}  // namespace

DidResolution resolve_device_did(const MemoryReader& memory,
                                 const VerificationConfig& config,
                                 std::uint16_t bdf, std::uint32_t pasid) {
    DidResolution result;
    if (!valid_verification_config(config, result.diagnostics)) {
        return result;
    }
    ResolvedBinding binding;
    if (!resolve_binding_internal(memory, config, bdf, pasid, binding,
                                  result.diagnostics)) {
        return result;
    }
    result.resolved = true;
    result.did = binding.pasid_entry.did;
    return result;
}

VerificationResult verify_device(
    const MemoryReader& memory, const HpaOwnershipMap& ownership,
    const VerificationConfig& config, std::uint16_t bdf, std::uint32_t pasid,
    std::uint32_t security_domain,
    const std::vector<DeviceBinding>& peer_devices) {
    VerificationResult result;
    if (!valid_verification_config(config, result.diagnostics)) {
        return result;
    }

    ResolvedBinding binding;
    if (!resolve_binding_internal(memory, config, bdf, pasid, binding,
                                  result.diagnostics)) {
        return result;
    }
    result.did_resolved = true;
    result.did = binding.pasid_entry.did;
    result.mode = binding.pasid_entry.mode;

    WalkState state{memory, ownership, config, result,
                    slpt_top_level(binding.pasid_entry), 0U, false};
    check_did_conflicts(state, binding, bdf, pasid, security_domain,
                        peer_devices);

    if (!binding.pasid_entry.valid_address_width) {
        add_error(result.diagnostics, ErrorCode::InvalidAddressWidth,
                  "PasidTableEntry", binding.pasid_table_entry_address, 0U, 0U,
                  2U, "invalid AW prevents table traversal");
        return result;
    }

    if (binding.pasid_entry.mode == TranslationMode::PassThrough) {
        result.pass_through = true;
        if (!config.allow_pass_through) {
            add_error(result.diagnostics, ErrorCode::PassThroughBypass,
                      "PasidTableEntry", binding.pasid_table_entry_address, 0U,
                      0U, 6U,
                      "PGTT=100b bypasses translation and cannot prove DMA isolation");
        } else {
            add_warning(result.diagnostics, ErrorCode::PassThroughBypass,
                        "PasidTableEntry", binding.pasid_table_entry_address,
                        0U, 0U, 6U,
                        "PGTT=100b pass-through explicitly permitted by policy");
        }
        return result;
    }
    if (binding.pasid_entry.mode == TranslationMode::FirstLevel) {
        add_error(result.diagnostics, ErrorCode::UnsupportedMode,
                  "PasidTableEntry", binding.pasid_table_entry_address, 0U, 0U,
                  6U,
                  "first-level-only mode is outside this isolation verifier");
        return result;
    }
    if (binding.pasid_entry.mode != TranslationMode::SecondLevel &&
        binding.pasid_entry.mode != TranslationMode::Nested) {
        add_error(result.diagnostics, ErrorCode::UnsupportedPgtt,
                  "PasidTableEntry", binding.pasid_table_entry_address, 0U, 0U,
                  6U, "verifier supports PGTT=010b and PGTT=011b");
        return result;
    }

    std::vector<std::uint64_t> slpt_path;
    slpt_path.push_back(binding.pasid_entry.slpt_pointer);
    walk_slpt_all(state, binding.pasid_entry.slpt_pointer,
                  slpt_top_level(binding.pasid_entry), 0U, slpt_path,
                  binding.pasid_entry.mode == TranslationMode::SecondLevel);

    if (binding.pasid_entry.mode == TranslationMode::Nested) {
        std::vector<std::uint64_t> flpt_path;
        walk_flpt_all(state, binding.pasid_entry.flpt_pointer,
                      slpt_top_level(binding.pasid_entry), 0U,
                      binding.pasid_entry.slpt_pointer, flpt_path);
    }
    return result;
}

}  // namespace vtd
