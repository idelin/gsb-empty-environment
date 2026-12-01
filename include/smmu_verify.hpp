#ifndef SMMU_VERIFY_HPP
#define SMMU_VERIFY_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace smmu {

inline constexpr std::size_t kDescriptorBytes = 64U;

enum class ErrorCode : std::uint8_t {
    SteReservedBits,
    SteInvalidConfig,
    SteInvalidS1Format,
    SteContextPtrMisaligned,
    SteContextPtrNull,
    SteS2TtbMisaligned,
    SteS2TtbNull,
    SteS2Aa64Required,
    SteInvalidS2Granule,
    SteInvalidS2StartLevel,
    SteInvalidS2PhysicalSize,
    SteInvalidS2T0Sz,
    SteBypassForTenant,
    SteEatsReserved,
    SteEatsWithoutSecureAts,
    SteNestedRequiresS2Ptw,
    SteNotValid,
    CdNotValid,
    CdAa64Required,
    CdInvalidGranule,
    CdInvalidT0Sz,
    CdInvalidT1Sz,
    CdTtb0Misaligned,
    CdTtb1Misaligned,
    CdTtb0Null,
    CdTtb1Null,
    CdNoActiveRoot,
    NestedRequiresSteConfig,
    NestedRequiresActiveCd,
    TenantVmidCollision,
    TenantS2TtbCollision,
    TenantAsidAlias,
    DuplicateStreamId,
    BindingMissingCd,
    InvalidationMissingCfgSte,
    InvalidationMissingTlbi,
    InvalidationMissingSync,
    InvalidationSyncOrder,
};

const char* to_string(ErrorCode code) noexcept;

struct Diagnostic {
    ErrorCode code;
    std::string field;
    std::string message;
};

struct CheckResult {
    std::vector<Diagnostic> diagnostics;

    [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }
    [[nodiscard]] explicit operator bool() const noexcept { return ok(); }
    [[nodiscard]] bool contains(ErrorCode code) const noexcept;
    [[nodiscard]] std::string summary() const;

    void add(ErrorCode code, std::string field, std::string message);
    void merge(const CheckResult& other);
};

enum class SteConfig : std::uint8_t {
    Abort = 0,
    Bypass = 4,
    Stage1 = 5,
    Stage2 = 6,
    Nested = 7,
};

struct Ste {
    std::array<std::uint64_t, 8> words{};
    bool valid{false};
    SteConfig config{SteConfig::Abort};
    std::uint8_t s1_format{0};
    std::uint64_t s1_context_ptr{0};
    std::uint8_t s1_cd_max{0};
    std::uint8_t eats{0};
    std::uint16_t s2_vmid{0};
    std::uint8_t s2_t0sz{0};
    std::uint8_t s2_sl0{0};
    std::uint8_t s2_tg{0};
    std::uint8_t s2_ps{0};
    bool s2_aa64{false};
    std::uint64_t s2_ttb{0};
    bool s2_ptw{false};

    [[nodiscard]] bool stage1_enabled() const noexcept {
        return valid && (config == SteConfig::Stage1 || config == SteConfig::Nested);
    }
    [[nodiscard]] bool stage2_enabled() const noexcept {
        return valid && (config == SteConfig::Stage2 || config == SteConfig::Nested);
    }
};

struct Cd {
    std::array<std::uint64_t, 8> words{};
    bool valid{false};
    std::uint8_t t0sz{0};
    std::uint8_t t1sz{0};
    std::uint8_t tg0{0};
    std::uint8_t tg1{0};
    bool epd0{false};
    bool epd1{false};
    bool aa64{false};
    std::uint16_t asid{0};
    std::uint64_t ttb0{0};
    std::uint64_t ttb1{0};
};

Ste parse_ste(const std::array<std::uint8_t, kDescriptorBytes>& raw) noexcept;
Cd parse_cd(const std::array<std::uint8_t, kDescriptorBytes>& raw) noexcept;
[[nodiscard]] std::optional<Ste> parse_ste(const std::uint8_t* data,
                                           std::size_t size) noexcept;
[[nodiscard]] std::optional<Cd> parse_cd(const std::uint8_t* data,
                                         std::size_t size) noexcept;

struct StePolicy {
    // Tenant passthrough devices must never be put into SMMU bypass mode.
    bool tenant_passthrough_device{true};
    // Enabling EATS lets the device use ATS; it requires a secure ATS policy.
    bool secure_ats_isolation{false};
};

[[nodiscard]] CheckResult validate_ste(const Ste& ste, const StePolicy& policy = {});
[[nodiscard]] CheckResult validate_cd(const Cd& cd);
[[nodiscard]] CheckResult verify_nested_translation(const Ste& ste, const Cd& cd,
                                                    const StePolicy& policy = {});

struct StreamBinding {
    std::uint32_t stream_id{0};
    std::uint64_t tenant_id{0};
    Ste ste{};
    std::optional<Cd> cd{};
};

[[nodiscard]] CheckResult audit_stream_bindings(const std::vector<StreamBinding>& bindings,
                                                const StePolicy& policy = {});

enum class CommandType : std::uint8_t {
    Other = 0,
    CfgInvalidateSte,
    TlbiS12VmAll,
    Sync,
};

struct Command {
    CommandType type{CommandType::Other};
    std::uint32_t stream_id{0};
};

// Checks the post-update invalidation sequence for one modified/deactivated
// STE/CD: CMD_CFGI_STE(sid), CMD_TLBI_S12_VMALL, then CMD_SYNC.
[[nodiscard]] CheckResult audit_invalidation_sequence(const std::vector<Command>& queue,
                                                      std::uint32_t stream_id);

}  // namespace smmu

#endif
