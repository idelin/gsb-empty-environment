#ifndef ARMV8M_SAU_H
#define ARMV8M_SAU_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace armv8m {

inline constexpr std::uint32_t kSauCtrlEnable = 1u << 0;
inline constexpr std::uint32_t kSauCtrlAllNs = 1u << 1;
inline constexpr std::uint32_t kSauCtrlReservedMask = ~std::uint32_t{0x3u};
inline constexpr std::uint32_t kSauTypeReservedMask = ~std::uint32_t{0xFFu};
inline constexpr std::uint32_t kSauRbarReservedMask = 0x1Fu;
inline constexpr std::uint32_t kSauRlarReservedMask = 0x1Cu;
inline constexpr std::uint32_t kSauRlarNsc = 1u << 1;
inline constexpr std::uint32_t kSauRlarEnable = 1u << 0;
inline constexpr std::uint32_t kSauAddressMask = 0xFFFFFFE0u;
inline constexpr std::uint32_t kSauSlotSize = 32u;

// SecurityState is ordered from least to most restrictive.  Exempt is a
// special IDAU-only state and is not merged by ordinary rank comparison.
enum class SecurityState : std::uint8_t {
  NS = 0,
  NSC = 1,
  S = 2,
  Exempt = 3,
};

enum class IdauState : std::uint8_t {
  NS = 0,
  NSC = 1,
  S = 2,
  Exempt = 3,
};

enum class Privilege : std::uint8_t {
  Unprivileged,
  Privileged,
};

enum class BufferAccess : std::uint8_t {
  Read,
  Write,
  ReadWrite,
};

enum class TtVariant : std::uint8_t {
  TT,
  TTT,
  TTA,
  TTAT,
};

enum class DiagnosticSeverity : std::uint8_t {
  Warning,
  Error,
};

enum class DiagnosticCode : std::uint8_t {
  SauCtrlReservedBits,
  SauTypeReservedBits,
  SauRbarReservedBits,
  SauRlarReservedBits,
  SauRegionIndexOutOfRange,
  DuplicateSauRegionIndex,
  SauRegionLimitBeforeBase,
  OverlappingSauRegions,
  InvalidRegisterImage,
  InvalidIdauRegion,
  IdauRegionsOverlap,
  InvalidMpuRegion,
  InvalidInstructionImage,
  NscEntryUnaligned,
  NscEntryNotNsc,
  NscEntryOutsideImage,
  NscEntryMissingSg,
  NscSlotMixesNsAndNsc,
  NscRegionWritable,
};

struct Diagnostic {
  DiagnosticSeverity severity{DiagnosticSeverity::Error};
  DiagnosticCode code{DiagnosticCode::InvalidRegisterImage};
  std::uint32_t region_index{0};
  std::uint32_t address{0};
  std::string message;
};

struct RawSauRegion {
  std::uint32_t index{0};
  std::uint32_t rbar{0};
  std::uint32_t rlar{0};
};

struct SauRegion {
  std::uint8_t index{0};
  std::uint32_t base{0};
  std::uint32_t limit{0};
  bool nsc{false};

  bool contains(std::uint32_t address) const noexcept {
    return base <= address && address <= limit;
  }
};

struct SauConfig {
  bool enabled{false};
  bool all_ns{false};
  std::uint8_t sregion{0};
  std::vector<SauRegion> regions;
};

struct SauParseResult {
  bool accepted{false};
  SauConfig config;
  std::vector<Diagnostic> diagnostics;

  explicit operator bool() const noexcept { return accepted; }
  bool has_overlap() const noexcept;
  bool has_errors() const noexcept;
};

std::uint32_t load_le32(const std::uint8_t* bytes) noexcept;
void store_le32(std::uint8_t* bytes, std::uint32_t value) noexcept;

std::uint32_t sau_ctrl_word(bool enable, bool all_ns) noexcept;
std::uint32_t sau_type_word(std::uint8_t sregion) noexcept;
std::uint32_t sau_rbar_word(std::uint32_t base) noexcept;
std::uint32_t sau_rlar_word(std::uint32_t limit, bool nsc, bool enable) noexcept;

// Decode register words already read from the core.  Every supplied slot is
// checked for reserved bits and index validity.  Only a slot whose RLAR.ENABLE
// is set becomes an active region.
SauParseResult parse_sau_registers(std::uint32_t ctrl, std::uint32_t type,
                                   const std::vector<RawSauRegion>& registers);

// Decode the little-endian representation:
//   ctrl[4], type[4], then region_slots * {rbar[4], rlar[4]}.
SauParseResult parse_sau_registers_le(const std::uint8_t* ctrl,
                                      const std::uint8_t* type,
                                      const std::uint8_t* regions,
                                      std::size_t region_slots);

// Variant that reads exactly SAU_TYPE.SREGION register pairs.
SauParseResult parse_sau_registers_le(const std::uint8_t* ctrl,
                                      const std::uint8_t* type,
                                      const std::uint8_t* regions);

struct IdauRegion {
  std::uint32_t base{0};
  std::uint32_t limit{0};
  IdauState state{IdauState::NS};
  std::uint8_t region{0};

  bool contains(std::uint32_t address) const noexcept {
    return base <= address && address <= limit;
  }
};

struct IdauConfig {
  std::vector<IdauRegion> regions;
  IdauState default_state{IdauState::NS};
  std::uint8_t default_region{0};
  bool default_region_valid{false};
};

struct MpuPermissions {
  bool read{true};
  bool write{false};
  bool execute{false};
};

struct MpuRegion {
  std::uint32_t base{0};
  std::uint32_t limit{0};
  bool secure{true};
  std::uint8_t number{0};
  MpuPermissions privileged{};
  MpuPermissions unprivileged{};

  bool contains(std::uint32_t address) const noexcept {
    return base <= address && address <= limit;
  }
};

struct MpuConfig {
  bool enabled{false};
  bool background_region_enabled{false};
  std::vector<MpuRegion> regions;
};

struct Attribution {
  SecurityState state{SecurityState::NS};
  std::uint8_t sau_region{0};
  bool sau_region_valid{false};
  std::uint8_t idau_region{0};
  bool idau_region_valid{false};
};

struct TtResult {
  // Names follow the TT_RESP fields used by arm_cmse.h.
  bool S{false};       // secure memory (S or NSC)
  bool NSRW{false};    // Non-secure read/write allowed
  bool NSR{false};     // Non-secure read allowed
  bool SRW{false};     // Secure read/write allowed
  bool SR{false};      // Secure read allowed
  std::uint8_t SREGION{0};
  bool IRVALID{false}; // IDAU region number valid
  bool SRVALID{false}; // SAU region number valid

  // Additional TT_RESP fields useful to firmware auditing tools.
  std::uint8_t IREGION{0};
  std::uint8_t MPUREGION{0};
  bool MPURVALID{false};
  bool read_ok{false};
  bool readwrite_ok{false};
  bool nonsecure_read_ok{false};
  bool nonsecure_readwrite_ok{false};
  bool secure{false};
  bool idau_region_valid{false};
  bool sau_region_valid{false};
  std::uint8_t sau_region{0};
  std::uint8_t idau_region{0};
  SecurityState attribution{SecurityState::NS};

  std::uint32_t encode() const noexcept;
};

enum class BufferCheckError : std::uint8_t {
  None,
  Overflow,
  NotNonSecure,
  ExemptRegion,
  ReadDenied,
  WriteDenied,
};

struct BufferCheckResult {
  bool ok{false};
  BufferCheckError error{BufferCheckError::None};
  std::uint32_t end_exclusive{0};
  std::uint32_t failing_address{0};
  SecurityState failing_state{SecurityState::NS};
};

struct InstructionImage {
  std::uint32_t base{0};
  std::vector<std::uint8_t> bytes;

  bool contains(std::uint32_t address, std::size_t length = 1) const noexcept;
  const std::uint8_t* at(std::uint32_t address, std::size_t length = 1) const noexcept;
};

struct NscAuditResult {
  bool ok{true};
  std::vector<Diagnostic> findings;
};

inline bool is_secure_state(SecurityState state) noexcept {
  return state == SecurityState::S || state == SecurityState::NSC;
}

inline bool is_non_secure_state(SecurityState state) noexcept {
  return state == SecurityState::NS;
}

class SecurityModel {
 public:
  SecurityModel() = default;
  SecurityModel(SauConfig sau, IdauConfig idau = {},
                MpuConfig mpu = {});

  const SauConfig& sau() const noexcept { return sau_; }
  const IdauConfig& idau() const noexcept { return idau_; }
  const MpuConfig& mpu() const noexcept { return mpu_; }

  Attribution attribute(std::uint32_t address) const noexcept;
  SecurityState security_at(std::uint32_t address) const noexcept;

  BufferCheckResult check_non_secure_buffer(
      std::uint32_t base, std::uint32_t size,
      Privilege privilege = Privilege::Unprivileged,
      BufferAccess access = BufferAccess::ReadWrite) const noexcept;

  TtResult test_target(std::uint32_t address,
                       TtVariant variant = TtVariant::TT,
                       bool execute_in_secure_state = true) const noexcept;

  // Audits every effective NSC interval for writable-MPU overlap and for a
  // 32-byte slot that also contains NS bytes.  Each supplied public entry is
  // checked for 4-byte alignment, NSC attribution, and an SG first halfword.
  NscAuditResult audit_nsc(
      const InstructionImage& image,
      const std::vector<std::uint32_t>& public_entry_points) const;

 private:
  SauConfig sau_;
  IdauConfig idau_;
  MpuConfig mpu_;
};

bool is_sg_halfword(std::uint16_t instruction) noexcept;
bool is_sg_at(const InstructionImage& image, std::uint32_t address) noexcept;

}  // namespace armv8m

#endif  // ARMV8M_SAU_H
