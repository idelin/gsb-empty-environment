#ifndef VTD_SVA_CHECKER_HPP
#define VTD_SVA_CHECKER_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vtd {

using PhysAddr = std::uint64_t;
using Pasid = std::uint32_t;

constexpr Pasid kNoPasid = 0xffffffffu;
constexpr PhysAddr kPageSize = 4096u;

struct Bdf {
    std::uint16_t value{0};

    constexpr Bdf() noexcept = default;
    constexpr Bdf(std::uint8_t bus, std::uint8_t device,
                  std::uint8_t function) noexcept
        : value(static_cast<std::uint16_t>(
              (static_cast<std::uint16_t>(bus) << 8u) |
              (static_cast<std::uint16_t>(device) << 3u) |
              static_cast<std::uint16_t>(function))) {}

    constexpr std::uint8_t bus() const noexcept {
        return static_cast<std::uint8_t>((value >> 8u) & 0xffu);
    }

    constexpr std::uint8_t device() const noexcept {
        return static_cast<std::uint8_t>((value >> 3u) & 0x1fu);
    }

    constexpr std::uint8_t function() const noexcept {
        return static_cast<std::uint8_t>(value & 0x07u);
    }

    constexpr std::uint8_t devfn() const noexcept {
        return static_cast<std::uint8_t>(value & 0xffu);
    }

    friend constexpr bool operator==(Bdf lhs, Bdf rhs) noexcept {
        return lhs.value == rhs.value;
    }

    friend constexpr bool operator!=(Bdf lhs, Bdf rhs) noexcept {
        return !(lhs == rhs);
    }

    friend constexpr bool operator<(Bdf lhs, Bdf rhs) noexcept {
        return lhs.value < rhs.value;
    }
};

struct PhysRange {
    PhysAddr start{0};
    PhysAddr end{0};
};

struct HpaRange {
    PhysAddr start{0};
    PhysAddr end{0};
    bool readable{false};
    bool writable{false};
};

struct MemoryRegion {
    PhysAddr start{0};
    PhysAddr end{0};
    std::uint32_t tenant_id{0};
    bool readable{true};
    bool writable{true};
};

struct DeviceTenant {
    Bdf bdf{};
    std::uint32_t tenant_id{0};
};

struct PasidTenant {
    Bdf bdf{};
    Pasid pasid{0};
    std::uint32_t tenant_id{0};
};

enum class Pgtt : std::uint8_t {
    first_stage_only = 1,
    second_stage_only = 2,
    nested = 3,
    pass_through = 4
};

enum class Severity : std::uint8_t {
    warning = 0,
    error = 1
};

enum class DiagnosticCode : std::uint16_t {
    invalid_configuration = 1,
    memory_read_failure,
    memory_address_out_of_range,
    root_reserved_bits,
    root_pointer_misaligned,
    root_pointer_out_of_range,
    root_non_present_non_zero,
    context_reserved_bits,
    context_translation_type_forbidden,
    context_pre_missing,
    context_pointer_misaligned,
    context_pointer_out_of_range,
    context_non_present_non_zero,
    context_rid_pasid_out_of_range,
    context_rid_pasid_entry_missing,
    pasid_directory_reserved_bits,
    pasid_directory_pointer_misaligned,
    pasid_directory_pointer_out_of_range,
    pasid_directory_non_present_non_zero,
    pasid_table_reserved_bits,
    pasid_table_pointer_misaligned,
    pasid_table_pointer_out_of_range,
    pasid_table_non_present_non_zero,
    pgtt_pass_through_forbidden,
    pgtt_unsupported,
    address_width_invalid,
    pasid_entry_reserved_bits,
    pasid_first_stage_fields_unexpected,
    domain_id_conflict,
    second_level_pointer_out_of_range,
    second_level_entry_reserved_bits,
    second_level_snoop_disallowed,
    second_level_transient_mapping,
    superpage_not_allowed,
    superpage_misaligned,
    superpage_out_of_range,
    write_without_read,
    page_table_cycle,
    host_reserved_overlap,
    tenant_permission_violation,
    traversal_limit_exceeded
};

struct Diagnostic {
    Severity severity{Severity::error};
    DiagnosticCode code{DiagnosticCode::invalid_configuration};
    Bdf bdf{};
    std::optional<Pasid> pasid;
    PhysAddr address{0};
    std::string detail;
};

struct PasidMapping {
    Bdf bdf{};
    Pasid pasid{0};
    std::uint16_t domain_id{0};
    std::uint8_t address_width{0};
    Pgtt pgtt{Pgtt::second_stage_only};
    std::vector<HpaRange> ranges;
};

struct Report {
    std::vector<Diagnostic> diagnostics;
    std::vector<PasidMapping> mappings;

    [[nodiscard]] bool ok() const noexcept;
};

using MemoryReader =
    std::function<bool(PhysAddr address, std::uint8_t* destination,
                       std::size_t size)>;

struct Config {
    PhysAddr root_table_base{0};
    std::uint8_t host_address_width{52};
    std::vector<Bdf> devices;
    std::vector<DeviceTenant> device_tenants;
    std::vector<PasidTenant> pasid_tenants;
    std::vector<MemoryRegion> owned_regions;
    std::vector<PhysRange> reserved_regions;
    std::size_t max_mappings{1u << 20};
    std::size_t max_table_reads{1u << 20};
    bool require_rid_pasid{false};
    bool allow_snoop{false};
    MemoryReader read_memory;
};

class Validator {
public:
    explicit Validator(Config config);

    [[nodiscard]] Report validate() const;
    [[nodiscard]] Report validate_device(Bdf bdf) const;
    [[nodiscard]] Report validate_pasid(Bdf bdf, Pasid pasid) const;

    [[nodiscard]] const Config& config() const noexcept;

private:
    Config config_;
};

[[nodiscard]] std::string to_string(Bdf bdf);
[[nodiscard]] std::string to_string(DiagnosticCode code);
[[nodiscard]] std::string to_string(Pgtt pgtt);

}  // namespace vtd

#endif
