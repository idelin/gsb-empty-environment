// arc/secure_shield.hpp - Pure standard-library C++17 verification library
// for the Synopsys DesignWare ARC v2 (ARC EM/HS) MPU and SecureShield
// dual-security-state isolation policy.
//
// The library is intended to be linked into a host-side firmware verification
// process and called in-process. It models:
//   * up to 16 MPU region descriptor pairs MPU_RDB0..15 / MPU_RDP0..15,
//   * the default background permission register MPU_EN,
//   * the SecureShield auxiliary status register AUX_SEC_STAT (AUX 0x09):
//       SSC (secure state flag, bit 0), NSRT (bit 1), NSRU (bit 2),
//       IRM (bit 3), SUE (bit 4), NIC (bit 5),
//   * ARC v2 minimum-region-number priority arbitration,
//   * base natural-alignment and size-encoding validation,
//   * the S=1 secure-region gate for normal state (SSC=0),
//   * the normal->secure gateway transition rule (registered entry addresses
//     only; no mid-segment jumps; no unaligned multi-byte boundary crossing),
//   * the rule that normal state may not rewrite AUX_SEC_STAT directly.
//
// Only the C++17 standard library is used. No third-party dependencies.

#ifndef ARC_SECURE_SHIELD_HPP
#define ARC_SECURE_SHIELD_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace arc::secure_shield {

// ---------------------------------------------------------------------------
// Architectural constants
// ---------------------------------------------------------------------------

inline constexpr std::size_t MAX_REGIONS = 16;
inline constexpr std::uint32_t NO_REGION = 0xFFFFFFFFu;

inline constexpr std::uint64_t MIN_REGION_BYTES = std::uint64_t{1} << 5;    // 32 B
inline constexpr std::uint64_t MAX_REGION_BYTES = std::uint64_t{1} << 32;   // 4 GiB
inline constexpr std::uint64_t ADDRESS_SPACE_BYTES = std::uint64_t{1} << 32;

// Legal RDP size codes: code = log2(size_bytes) - 5, i.e. 0 -> 32 B and
// 27 -> 4 GiB. Codes 28..31 are reserved/illegal on ARC v2.
inline constexpr std::uint32_t MIN_SIZE_CODE = 0;
inline constexpr std::uint32_t MAX_SIZE_CODE = 27;

// AUX register indices used by the model (ARC v2 auxiliary address space).
inline constexpr std::uint32_t AUX_MPU_EN = 0x400;
inline constexpr std::uint32_t AUX_MPU_RDB0 = 0x401;
inline constexpr std::uint32_t AUX_MPU_RDP0 = 0x411;
inline constexpr std::uint32_t AUX_SEC_STAT = 0x09;

// ---------------------------------------------------------------------------
// Raw register bit layout (host decode/encode model of ARC v2 registers)
// ---------------------------------------------------------------------------

namespace reg {

// MPU_RDBn: bit 0 is the region enable (E); the remaining bits carry the
// attempted base address. A programmable base is 32-byte aligned (low five
// address bits are zero); the validator additionally enforces natural
// alignment to the encoded region size.
inline constexpr std::uint32_t RDB_ENABLE = 1u << 0;
inline constexpr std::uint32_t RDB_BASE_MASK = 0xFFFFFFFEu; // address bits [31:1]
inline constexpr std::uint32_t RDB_32B_ALIGN_MASK = 0x1Fu;

// MPU_RDPn: low 5 bits hold the power-of-two size code; bits 5..10 hold the
// six kernel/user permission bits in KR, KW, KE, UR, UW, UE order; bit 11 is
// the secure attribute S.
inline constexpr std::uint32_t RDP_SIZE_CODE_MASK = 0x1Fu;
inline constexpr std::uint32_t RDP_KR = 1u << 5;
inline constexpr std::uint32_t RDP_KW = 1u << 6;
inline constexpr std::uint32_t RDP_KE = 1u << 7;
inline constexpr std::uint32_t RDP_UR = 1u << 8;
inline constexpr std::uint32_t RDP_UW = 1u << 9;
inline constexpr std::uint32_t RDP_UE = 1u << 10;
inline constexpr std::uint32_t RDP_SECURE = 1u << 11; // S
inline constexpr std::uint32_t RDP_PERM_MASK =
    RDP_KR | RDP_KW | RDP_KE | RDP_UR | RDP_UW | RDP_UE;

// MPU_EN: bit 0 is the MPU master enable (EN). The background region carries
// the same six permission attributes packed compactly at bits 1..6 in
// KR, KW, KE, UR, UW, UE order.
inline constexpr std::uint32_t MPU_EN_ENABLE = 1u << 0;
inline constexpr std::uint32_t MPU_EN_KR = 1u << 1;
inline constexpr std::uint32_t MPU_EN_KW = 1u << 2;
inline constexpr std::uint32_t MPU_EN_KE = 1u << 3;
inline constexpr std::uint32_t MPU_EN_UR = 1u << 4;
inline constexpr std::uint32_t MPU_EN_UW = 1u << 5;
inline constexpr std::uint32_t MPU_EN_UE = 1u << 6;
inline constexpr std::uint32_t MPU_EN_PERM_MASK =
    MPU_EN_KR | MPU_EN_KW | MPU_EN_KE | MPU_EN_UR | MPU_EN_UW | MPU_EN_UE;

// AUX_SEC_STAT (ARC v2, AUX 0x09) bit layout, matching the ARC SecureShield
// architecture definitions.
inline constexpr std::uint32_t SEC_STAT_SSC = 1u << 0;  // secure state flag (1 = Secure)
inline constexpr std::uint32_t SEC_STAT_NSRT = 1u << 1; // normal-state return trap
inline constexpr std::uint32_t SEC_STAT_NSRU = 1u << 2; // normal-state return control
inline constexpr std::uint32_t SEC_STAT_IRM = 1u << 3;  // interrupt mode bit
inline constexpr std::uint32_t SEC_STAT_SUE = 1u << 4;  // secure user enable
inline constexpr std::uint32_t SEC_STAT_NIC = 1u << 5;  // normal interrupt control
inline constexpr std::uint32_t SEC_STAT_DEFINED_MASK =
    SEC_STAT_SSC | SEC_STAT_NSRT | SEC_STAT_NSRU | SEC_STAT_IRM |
    SEC_STAT_SUE | SEC_STAT_NIC;

} // namespace reg

// ---------------------------------------------------------------------------
// Enumerations and textual helpers
// ---------------------------------------------------------------------------

enum class AccessKind { Read, Write, Execute };
enum class Privilege { Kernel, User };
enum class SecurityState : std::uint8_t { Normal = 0, Secure = 1 };

const char* toString(AccessKind kind) noexcept;
const char* toString(Privilege privilege) noexcept;
const char* toString(SecurityState state) noexcept;

// ---------------------------------------------------------------------------
// Permission set (KR/KW/KE/UR/UW/UE)
// ---------------------------------------------------------------------------

struct PermissionBits {
    bool kr = false; // kernel read
    bool kw = false; // kernel write
    bool ke = false; // kernel execute
    bool ur = false; // user read
    bool uw = false; // user write
    bool ue = false; // user execute

    constexpr bool allows(Privilege privilege, AccessKind kind) const noexcept {
        if (privilege == Privilege::Kernel) {
            switch (kind) {
            case AccessKind::Read:    return kr;
            case AccessKind::Write:   return kw;
            case AccessKind::Execute: return ke;
            }
        } else {
            switch (kind) {
            case AccessKind::Read:    return ur;
            case AccessKind::Write:   return uw;
            case AccessKind::Execute: return ue;
            }
        }
        return false;
    }

    static constexpr PermissionBits none() noexcept { return {}; }
    static constexpr PermissionBits kernelAll() noexcept {
        return PermissionBits{true, true, true, false, false, false};
    }
    static constexpr PermissionBits userAll() noexcept {
        return PermissionBits{false, false, false, true, true, true};
    }
    static constexpr PermissionBits all() noexcept {
        return PermissionBits{true, true, true, true, true, true};
    }

    bool operator==(const PermissionBits& other) const noexcept {
        return kr == other.kr && kw == other.kw && ke == other.ke &&
               ur == other.ur && uw == other.uw && ue == other.ue;
    }
    bool operator!=(const PermissionBits& other) const noexcept {
        return !(*this == other);
    }

    // Encode/decode using the MPU_RDPn hardware bit positions (bits 5..10).
    std::uint32_t toRdpBits() const noexcept;
    static PermissionBits fromRdpBits(std::uint32_t rdp) noexcept;

    // Encode/decode using the compact MPU_EN background packing (bits 1..6).
    std::uint32_t toMpuEnBits() const noexcept;
    static PermissionBits fromMpuEnBits(std::uint32_t mpu_en) noexcept;
};

// Human-readable permission summary for host logging/test output.
std::ostream& operator<<(std::ostream& out, const PermissionBits& bits);

// ---------------------------------------------------------------------------
// Decoded MPU region and SecureShield status
// ---------------------------------------------------------------------------

struct Region {
    std::uint32_t index = 0;              // region number 0..15 (priority = index)
    std::uint32_t base = 0;               // byte base address in the 32-bit space
    std::uint64_t size_bytes = 0;         // power of two in [32 B, 4 GiB]
    bool enabled = false;                 // E bit of MPU_RDBn
    bool secure = false;                  // S bit of MPU_RDPn
    PermissionBits perm;                   // KR/KW/KE/UR/UW/UE

    std::uint64_t end() const noexcept { return static_cast<std::uint64_t>(base) + size_bytes; }
    bool contains(std::uint64_t address) const noexcept {
        return address >= base && address < end();
    }
    // Returns the RDP size code (log2(size)-5) when size is a legal power of
    // two in [32 B, 4 GiB], otherwise nullopt.
    std::optional<std::uint32_t> sizeCode() const noexcept;
};

struct SecureStat {
    bool ssc = false;  // Secure state flag: 1 = Secure, 0 = Normal
    bool nsrt = false; // Normal-state return trap control
    bool nsru = false; // Normal-state return control
    bool irm = false;  // Interrupt mode bit
    bool sue = false;  // Secure user enable
    bool nic = false;  // Normal interrupt control

    static SecureStat fromRaw(std::uint32_t raw) noexcept;
    std::uint32_t toRaw() const noexcept;
    SecurityState state() const noexcept {
        return ssc ? SecurityState::Secure : SecurityState::Normal;
    }
};

// Raw register image as observed by the host verifier (one snapshot of the
// 16 region pairs plus MPU_EN and AUX_SEC_STAT).
struct RegisterImage {
    std::array<std::uint32_t, MAX_REGIONS> rdb{};
    std::array<std::uint32_t, MAX_REGIONS> rdp{};
    std::uint32_t mpu_en = 0;
    std::uint32_t aux_sec_stat = 0;
    // Number of valid region pairs present, 0..16 (defaults to all 16).
    std::uint32_t region_count = static_cast<std::uint32_t>(MAX_REGIONS);
};

// ---------------------------------------------------------------------------
// Configuration validation
// ---------------------------------------------------------------------------

enum class ConfigError {
    None,
    RegionCountOutOfRange,       // more than 16 region pairs
    SizeNotPowerOfTwo,           // size is not a power of two
    SizeBelowMinimum,            // size < 32 B
    SizeAboveMaximum,            // size > 4 GiB
    SizeCodeReserved,            // RDP size code > 27
    BaseNot32ByteAligned,        // RDB base is not 32-byte aligned
    BaseNotNaturallyAligned,     // base is not aligned to the region size
    AddressRangeOverflow,        // base + size exceeds the 4 GiB address space
};

const char* toString(ConfigError error) noexcept;

struct ConfigIssue {
    std::int32_t region = -1; // 0..15 for a region issue, -1 for a global issue
    ConfigError code = ConfigError::None;
    std::string message;
};

struct MpuConfiguration {
    std::array<Region, MAX_REGIONS> regions{};
    std::uint32_t region_count = 0;
    PermissionBits background; // MPU_EN background permissions
    bool mpu_enabled = true;    // MPU_EN.EN
    SecureStat sec_stat;        // AUX_SEC_STAT snapshot
};

struct ConfigReport {
    MpuConfiguration config;
    std::vector<ConfigIssue> issues;

    // True when no validation issue was found anywhere in the image.
    bool ok() const noexcept { return issues.empty(); }
    // True when an enabled (active) region is invalid and must fail closed.
    bool hasActiveConfigurationError() const noexcept;
};

// Encode a legal region size as an RDP size code (log2(size)-5).
std::optional<std::uint32_t> encodeSizeCode(std::uint64_t size_bytes) noexcept;
// Decode an RDP size code; returns nullopt for reserved codes 28..31.
std::optional<std::uint64_t> decodeSizeCode(std::uint32_t size_code) noexcept;

// Decode one RDB/RDP pair into a Region (alignment/legality is checked by
// validateRegion / parseRegisterImage, not by the decoder).
Region decodeRegionRegisters(std::uint32_t rdb, std::uint32_t rdp) noexcept;

// Validate a decoded/structured region. Returns ConfigError::None when the
// size encoding is legal and the base satisfies both 32-byte and natural
// alignment and the region stays inside the 32-bit address space.
ConfigError validateRegion(const Region& region) noexcept;

// Parse a raw register snapshot, decode every region and collect all
// validation issues (every region is checked, not only the winning one).
ConfigReport parseRegisterImage(const RegisterImage& image);

// Build a report from structured region descriptions (at most 16).
ConfigReport buildConfiguration(const std::vector<Region>& regions,
                                const PermissionBits& background,
                                bool mpu_enabled,
                                const SecureStat& sec_stat = {});

// ---------------------------------------------------------------------------
// Access requests and decisions
// ---------------------------------------------------------------------------

struct AccessRequest {
    std::uint64_t address = 0; // start byte address (32-bit space)
    std::uint32_t width = 1;    // access width in bytes: 1, 2, 4 or 8
    AccessKind kind = AccessKind::Read;
    Privilege privilege = Privilege::Kernel;
    SecurityState state = SecurityState::Normal;
};

enum class DenyReason {
    None = 0,
    InvalidConfiguration,          // an enabled region fails validation
    AddressRangeError,              // request span leaves the 32-bit space / bad width
    PermissionDenied,               // winning region lacks KR/KW/KE/UR/UW/UE
    BackgroundPermissionDenied,     // no region hit; MPU_EN background rejects
    SecureRegionInNormalState,      // S=1 region touched while SSC=0
    SecureRegisterWriteDenied,      // normal state tried to write AUX_SEC_STAT
    SecureMidSegmentJump,           // normal jump into S region without gateway
    GatewayNotRegistered,           // reserved for callers expecting gateway lookup
    GatewayAlignment,               // gateway target is not instruction aligned
    InstructionAlignment,           // jump target is not 2-byte aligned
    UnalignedBoundaryCrossing,      // unaligned multi-byte access crosses a secure edge
    ReturnTrap,                     // NSRT traps the secure->normal return
    StateTransitionDenied,          // requested state transition is not valid
};

const char* toString(DenyReason reason) noexcept;

struct Decision {
    bool allowed = false;
    DenyReason reason = DenyReason::None;
    std::uint32_t winner_region = NO_REGION; // min-number winning region, or NO_REGION (background)
    std::vector<std::uint32_t> covering_regions;   // enabled regions covering the start address
    std::vector<std::uint32_t> secure_regions;     // covering regions with S=1
    bool cross_domain_transition = false;          // authorized Normal->Secure gateway call
    std::uint32_t gateway_address = 0;
    std::uint32_t gateway_secure_entry = 0;        // secure handler reached after the gateway
    std::string detail;

    static Decision allow(std::string detail = {});
    static Decision deny(DenyReason reason, std::string detail = {});
};

// A explicitly registered secure entry gateway. A normal-state control transfer
// to `address` is the only sanctioned way to raise SSC. `secure_entry` is the
// secure-world handler reached after the gateway sequence (defaults to the
// gateway address itself, e.g. a gateway placed at a secure segment base).
struct Gateway {
    std::uint32_t address = 0;
    std::uint32_t secure_entry = 0;
    std::string name;
};

// ---------------------------------------------------------------------------
// Stateless ARC v2 policy engine (pure adjudication)
// ---------------------------------------------------------------------------

class MpuPolicy {
public:
    explicit MpuPolicy(ConfigReport report);
    explicit MpuPolicy(MpuConfiguration config);

    const ConfigReport& report() const noexcept { return report_; }
    const MpuConfiguration& config() const noexcept { return report_.config; }
    bool configurationUsable() const noexcept { return active_config_valid_; }

    void registerGateway(Gateway gateway);
    void clearGateways() noexcept;
    const std::vector<Gateway>& gateways() const noexcept { return gateways_; }
    const Gateway* findGateway(std::uint32_t address) const noexcept;

    // Enabled region indices (ascending = priority order) containing address.
    std::vector<std::uint32_t> coveringRegions(std::uint64_t address) const;
    // Enabled S=1 region indices containing address.
    std::vector<std::uint32_t> secureRegionsAt(std::uint64_t address) const;

    // Span-aware data access adjudication (read/write). Implements minimum
    // region number priority, background fallback, the normal-state secure
    // gate and unaligned secure-boundary crossing detection.
    Decision checkAccess(const AccessRequest& request) const;

    // Control-transfer (jump/call) adjudication for the given current state.
    // In Normal state a transfer into an S=1 region is only accepted when the
    // target is a registered gateway; otherwise it is a mid-segment jump.
    Decision checkControlTransfer(std::uint32_t target,
                                  Privilege privilege,
                                  SecurityState state) const;

    // Convenience: normal-state -> secure-state cross-domain call check.
    Decision checkSecureGatewayCall(std::uint32_t target, Privilege privilege) const;

    struct OverlapFinding {
        std::uint32_t region_a = 0;
        std::uint32_t region_b = 0;
        bool secure_involved = false;
        std::string description;
    };
    // Static isolation audit: reports overlapping enabled regions, in
    // particular overlaps that involve a secure region (priority shadows).
    std::vector<OverlapFinding> auditOverlaps() const;

private:
    Decision adjudicateSingle(std::uint64_t address,
                              AccessKind kind,
                              Privilege privilege,
                              SecurityState state) const;
    bool activeConfigurationValid() const;

    ConfigReport report_;
    std::vector<Gateway> gateways_;
    bool active_config_valid_ = true;
    std::string config_error_;
};

// Host-facing stateful monitor: owns the current AUX_SEC_STAT/SSC and the
// gateway table, mutates state only when a policy decision allows it and
// keeps an event log of every decision (useful for firmware trace review).
class SecureShieldMonitor {
public:
    explicit SecureShieldMonitor(ConfigReport report);
    SecureShieldMonitor(MpuPolicy policy, SecurityState initial);

    MpuPolicy& engine() noexcept { return engine_; }
    const MpuPolicy& engine() const noexcept { return engine_; }

    SecureStat secureStat() const noexcept { return stat_; }
    SecurityState state() const noexcept { return stat_.state(); }
    std::uint32_t secStatRaw() const noexcept { return stat_.toRaw(); }

    void registerGateway(Gateway gateway) { engine_.registerGateway(std::move(gateway)); }

    // Stateful operations: the current SSC is taken from the monitor state.
    Decision access(std::uint32_t address, std::uint32_t width,
                   AccessKind kind, Privilege privilege);
    Decision jump(std::uint32_t target, Privilege privilege);

    // Normal -> Secure cross-domain call through a registered gateway. On
    // success SSC is raised (SSC=1) and the decision carries the secure
    // entry address.
    Decision callGateway(std::uint32_t address, Privilege privilege);

    // Modeled AUX_SEC_STAT write path: Normal state (SSC=0) is never allowed
    // to rewrite the secure-status auxiliary register; Secure state may update
    // it. Clearing SSC with NSRT set is intercepted as a return trap.
    Decision writeSecStat(std::uint32_t raw, Privilege privilege);

    // Explicit secure -> normal return honoring the NSRT trap control.
    Decision returnToNormal(Privilege privilege);

    const std::vector<Decision>& eventLog() const noexcept { return log_; }
    void clearLog() noexcept { log_.clear(); }

private:
    Decision record(Decision decision);

    MpuPolicy engine_;
    SecureStat stat_;
    std::vector<Decision> log_;
};

// One-call host integration helpers: parse a register snapshot and adjudicate
// a single data access / control transfer without owning policy objects.
Decision verifyAccess(const RegisterImage& image, const AccessRequest& request);
Decision verifyControlTransfer(const RegisterImage& image,
                               std::uint32_t target,
                               Privilege privilege,
                               SecurityState state,
                               const std::vector<Gateway>& gateways = {});

} // namespace arc::secure_shield

#endif // ARC_SECURE_SHIELD_HPP
