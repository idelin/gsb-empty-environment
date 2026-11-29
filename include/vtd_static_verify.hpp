#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vtd {

inline constexpr std::size_t kRootEntryBytes = 16;
inline constexpr std::size_t kContextEntryBytes = 32;
inline constexpr std::size_t kPasidDirectoryEntryBytes = 8;
inline constexpr std::size_t kPasidTableEntryBytes = 64;
inline constexpr std::size_t kPageSize = 4096;
inline constexpr std::uint64_t kPageAddressMask = 0x000FFFFFFFFFF000ULL;

enum class ErrorCode : std::uint32_t {
    None = 0,
    TruncatedInput,
    ReservedBitSet,
    MisalignedPageTableBase,
    AddressExceedsMgaw,
    InvalidAddressWidth,
    UnsupportedPgtt,
    NotPresent,
    PasidDirectoryDisabled,
    PasidIndexOutOfRange,
    PasidDirectoryNotPresent,
    PasidTableNotPresent,
    PasidEntryNotPresent,
    ReadFailure,
    PageTableLoop,
    FlptPageReadRequired,
    FlptPageWriteRequiredForAd,
    GpaTranslationMissing,
    SlptPageSizeUnsupported,
    MappingNotTargetVm,
    ForeignVmHpa,
    HypervisorSensitiveHpa,
    MmioHpaRejected,
    UnmappedHpa,
    LargePageOverflow,
    PassThroughBypass,
    TraversalLimitExceeded,
    DidDomainConflict,
    UnsupportedMode,
    InvalidConfig,
    MalformedEntry,
    NoDmaPermissions,
};

[[nodiscard]] std::string_view error_code_name(ErrorCode code) noexcept;

enum class DiagnosticLevel : std::uint8_t {
    Error,
    Warning,
    Info,
};

struct Diagnostic {
    ErrorCode code = ErrorCode::None;
    DiagnosticLevel level = DiagnosticLevel::Error;
    std::string structure;
    std::uint32_t bit = 0;
    std::uint64_t entry_address = 0;
    std::uint64_t gpa = 0;
    std::uint64_t hpa = 0;
    std::string detail;
};

template <typename T>
struct DecodeResult {
    T value{};
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept {
        for (const Diagnostic& diagnostic : diagnostics) {
            if (diagnostic.level == DiagnosticLevel::Error) {
                return false;
            }
        }
        return true;
    }
};

struct DecodeConfig {
    std::uint8_t mgaw = 52;
    bool validate_reserved_bits = true;
};

[[nodiscard]] std::uint64_t load_le64(const std::uint8_t* data) noexcept;

struct RootEntry {
    bool present = false;
    std::uint64_t context_table_pointer = 0;
};

struct ContextEntry {
    bool present = false;
    bool dte = false;
    std::uint8_t pdts = 0;
    std::uint64_t pasid_directory_pointer = 0;
    std::uint32_t rid_pasid = 0;
};

struct PasidDirectoryEntry {
    bool present = false;
    bool fault_processing_disable = false;
    std::uint64_t pasid_table_pointer = 0;
};

enum class AddressWidth : std::uint8_t {
    Bits48 = 0x2U,
    Bits57 = 0x3U,
};

enum class TranslationMode : std::uint8_t {
    Unknown = 0,
    FirstLevel = 1,
    SecondLevel = 2,
    Nested = 3,
    PassThrough = 4,
};

struct PasidTableEntry {
    bool present = false;
    AddressWidth address_width = AddressWidth::Bits48;
    bool valid_address_width = false;
    TranslationMode mode = TranslationMode::Unknown;
    std::uint16_t did = 0;
    std::uint64_t slpt_pointer = 0;
    bool sre = false;
    bool wpe = false;
    bool nxe = false;
    bool eafe = false;
    std::uint64_t flpt_pointer = 0;
};

[[nodiscard]] DecodeResult<RootEntry> parse_root_entry(
    const std::uint8_t* data, std::size_t size,
    const DecodeConfig& config = DecodeConfig{});
[[nodiscard]] DecodeResult<ContextEntry> parse_context_entry(
    const std::uint8_t* data, std::size_t size,
    const DecodeConfig& config = DecodeConfig{});
[[nodiscard]] DecodeResult<PasidDirectoryEntry> parse_pasid_directory_entry(
    const std::uint8_t* data, std::size_t size,
    const DecodeConfig& config = DecodeConfig{});
[[nodiscard]] DecodeResult<PasidTableEntry> parse_pasid_table_entry(
    const std::uint8_t* data, std::size_t size,
    const DecodeConfig& config = DecodeConfig{});

class MemoryReader {
public:
    virtual ~MemoryReader() = default;
    [[nodiscard]] virtual bool read(std::uint64_t hpa, void* destination,
                                    std::size_t size) const = 0;
};

enum class HpaKind : std::uint8_t {
    Unmapped = 0,
    TargetVm,
    OtherVm,
    Hypervisor,
    Mmio,
};

struct HpaRegion {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    HpaKind kind = HpaKind::Unmapped;
    std::uint64_t vm_id = 0;
};

class HpaOwnershipMap {
public:
    [[nodiscard]] bool add_region(const HpaRegion& region);
    void clear();
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] const std::vector<HpaRegion>& regions() const noexcept;
    [[nodiscard]] HpaKind kind_at(std::uint64_t hpa,
                                  std::uint64_t* vm_id = nullptr) const noexcept;
    [[nodiscard]] const HpaRegion* region_at(std::uint64_t hpa) const noexcept;
    [[nodiscard]] bool range_is_pure(std::uint64_t base, std::uint64_t size,
                                     HpaKind kind,
                                     std::uint64_t vm_id) const noexcept;

private:
    std::vector<HpaRegion> regions_;
};

struct VerificationConfig {
    std::uint64_t root_table_hpa = 0;
    std::uint8_t mgaw = 52;
    std::uint64_t target_vm_id = 0;
    bool ad_updates = false;
    bool allow_pass_through = false;
    bool allow_mmio = false;
    std::uint64_t max_table_nodes = 1U << 20U;
};

struct DmaMapping {
    std::uint64_t virtual_address = 0;
    std::uint64_t gpa = 0;
    std::uint64_t hpa = 0;
    std::uint64_t size = 0;
    bool read = false;
    bool write = false;
    bool first_stage_large_page = false;
    bool second_stage_large_page = false;
};

struct VerificationResult {
    std::vector<Diagnostic> diagnostics;
    std::vector<DmaMapping> mappings;
    bool pass_through = false;
    bool did_resolved = false;
    std::uint16_t did = 0;
    TranslationMode mode = TranslationMode::Unknown;

    [[nodiscard]] bool passed() const noexcept;
};

struct DeviceBinding {
    std::uint16_t bdf = 0;
    std::uint32_t pasid = 0;
    std::uint32_t security_domain = 0;
};

struct DidResolution {
    bool resolved = false;
    std::uint16_t did = 0;
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept;
};

[[nodiscard]] DidResolution resolve_device_did(
    const MemoryReader& memory, const VerificationConfig& config,
    std::uint16_t bdf, std::uint32_t pasid);

[[nodiscard]] VerificationResult verify_device(
    const MemoryReader& memory, const HpaOwnershipMap& ownership,
    const VerificationConfig& config, std::uint16_t bdf, std::uint32_t pasid,
    std::uint32_t security_domain,
    const std::vector<DeviceBinding>& peer_devices = {});

}  // namespace vtd
