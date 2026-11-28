#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace arm64::sve_sme {

constexpr std::uint32_t kMinVectorLengthBytes = 16U;
constexpr std::uint32_t kMaxArchitecturalVectorLengthBytes = 256U;

enum class ExecutionLevel : std::uint8_t {
  El0,
  El1,
};

enum class RegisterName : std::uint8_t {
  None,
  CpacrEl1,
  CptrEl2,
  ZcrEl1,
  ZcrEl2,
  SmcrEl1,
  SmcrEl2,
  Svcr,
  HardwareVectorFile,
};

enum class RegisterClass : std::uint8_t {
  Control,
  FpSimd,
  SveZLow,
  SveZHigh,
  SvePredicate,
  SmeZa,
  SmeZt0,
  StreamingMode,
};

enum class ViolationCode : std::uint8_t {
  ReservedBitsNonzero,
  UnsupportedFeature,
  InvalidVectorLengthEncoding,
  VectorLengthExceedsEl2,
  StreamingLengthExceedsEl2,
  CrossTenantRegisterExposure,
  PartialSveHighExposure,
  ZcrRegrowWithoutClear,
  StreamingTransitionResidue,
  ExecveResidualState,
};

enum class EventType : std::uint8_t {
  SwitchTask,
  Execve,
  SyscallEntry,
  SyscallExit,
  SmStart,
  SmStop,
  SaveState,
  ZeroState,
  LoadState,
};

enum class TrapMode : std::uint8_t {
  TrapEl0AndEl1 = 0U,
  TrapEl1Only = 1U,
  TrapEl0Only = 2U,
  AllowEl0AndEl1 = 3U,
};

using StateMask = std::uint32_t;

constexpr StateMask kFpSimdState = 1U << 0U;
constexpr StateMask kSveHighState = 1U << 1U;
constexpr StateMask kSvePredicateState = 1U << 2U;
constexpr StateMask kSmeZaState = 1U << 3U;
constexpr StateMask kSmeZt0State = 1U << 4U;
constexpr StateMask kAllVectorState =
    kFpSimdState | kSveHighState | kSvePredicateState | kSmeZaState |
    kSmeZt0State;

struct BitRange {
  std::uint32_t first_bit{0U};
  std::uint32_t last_bit{0U};

  [[nodiscard]] constexpr bool empty() const noexcept {
    return first_bit > last_bit;
  }

  [[nodiscard]] constexpr std::uint32_t size_bits() const noexcept {
    return empty() ? 0U : (last_bit - first_bit) + 1U;
  }

  [[nodiscard]] constexpr bool intersects(const BitRange& other) const
      noexcept {
    return !empty() && !other.empty() && first_bit <= other.last_bit &&
           other.first_bit <= last_bit;
  }
};

struct TrapPolicy {
  std::uint8_t encoded{0U};

  [[nodiscard]] constexpr bool el0_enabled() const noexcept {
    return (encoded & 1U) != 0U;
  }

  [[nodiscard]] constexpr bool el1_enabled() const noexcept {
    return (encoded & 2U) != 0U;
  }

  [[nodiscard]] constexpr bool el0_trapped() const noexcept {
    return !el0_enabled();
  }

  [[nodiscard]] constexpr bool el1_trapped() const noexcept {
    return !el1_enabled();
  }

  [[nodiscard]] constexpr bool trapped_at(ExecutionLevel level) const
      noexcept {
    return level == ExecutionLevel::El0 ? el0_trapped() : el1_trapped();
  }

  [[nodiscard]] constexpr TrapMode mode() const noexcept {
    return static_cast<TrapMode>(encoded);
  }
};

struct CpacrEl1 {
  std::uint64_t raw{0U};
  TrapPolicy fp_en{};
  TrapPolicy z_en{};
  TrapPolicy sm_en{};
  bool esm{false};
  bool tta{false};

  [[nodiscard]] static CpacrEl1 decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct CptrEl2 {
  std::uint64_t raw{0U};
  bool tfp{false};
  bool tz{false};
  bool tsm{false};
  bool tta{false};
  TrapPolicy sm_en{};

  [[nodiscard]] static CptrEl2 decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct ZcrEl1 {
  std::uint64_t raw{0U};
  std::uint8_t len{0U};

  [[nodiscard]] static ZcrEl1 decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint32_t vector_length_bytes() const noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct ZcrEl2 {
  std::uint64_t raw{0U};
  std::uint8_t len{0U};

  [[nodiscard]] static ZcrEl2 decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint32_t vector_length_bytes() const noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct SmcrEl1 {
  std::uint64_t raw{0U};
  std::uint8_t len{0U};
  bool fa64{false};
  bool ezt0{false};

  [[nodiscard]] static SmcrEl1 decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint32_t streaming_vector_length_bytes() const noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct SmcrEl2 {
  std::uint64_t raw{0U};
  std::uint8_t len{0U};
  bool fa64{false};
  bool ezt0{false};

  [[nodiscard]] static SmcrEl2 decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint32_t streaming_vector_length_bytes() const noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct Svcr {
  std::uint64_t raw{0U};
  bool sm{false};
  bool za{false};

  [[nodiscard]] static Svcr decode(std::uint64_t value) noexcept;
  [[nodiscard]] std::uint64_t reserved_bits() const noexcept;
};

struct ControlWords {
  std::uint64_t cpacr_el1{0U};
  std::uint64_t cptr_el2{0U};
  std::uint64_t zcr_el1{0U};
  std::uint64_t zcr_el2{0U};
  std::uint64_t smcr_el1{0U};
  std::uint64_t smcr_el2{0U};
  std::uint64_t svcr{0U};
};

struct VectorLengthPolicy {
  std::uint32_t min_bytes{kMinVectorLengthBytes};
  std::uint32_t max_bytes{kMaxArchitecturalVectorLengthBytes};
  // LEN=0,1,3,7,15 select 16,32,64,128,256-byte power-of-two VLs.
  std::uint32_t allowed_len_mask{0x808BU};
  bool power_of_two_only{true};

  [[nodiscard]] bool accepts_len(std::uint8_t len) const noexcept;
  [[nodiscard]] bool accepts_bytes(std::uint32_t bytes) const noexcept;
};

struct HardwareProfile {
  VectorLengthPolicy sve{};
  VectorLengthPolicy sme{};
  bool supports_sve{true};
  bool supports_sme{true};
  bool supports_fa64{true};
  bool supports_ezt0{true};
};

struct Diagnostic {
  ViolationCode code{ViolationCode::ReservedBitsNonzero};
  RegisterName register_name{RegisterName::None};
  RegisterClass register_class{RegisterClass::Control};
  std::uint64_t event_index{0U};
  std::uint32_t cpu_id{0U};
  std::uint64_t task_id{0U};
  std::uint64_t owner_task_id{0U};
  ExecutionLevel level{ExecutionLevel::El0};
  BitRange bits{};
  std::string message;
};

struct DecodedControlRegisters {
  CpacrEl1 cpacr_el1{};
  CptrEl2 cptr_el2{};
  ZcrEl1 zcr_el1{};
  ZcrEl2 zcr_el2{};
  SmcrEl1 smcr_el1{};
  SmcrEl2 smcr_el2{};
  Svcr svcr{};
  std::uint32_t zcr_el1_vl_bytes{0U};
  std::uint32_t zcr_el2_vl_bytes{0U};
  std::uint32_t smcr_el1_svl_bytes{0U};
  std::uint32_t smcr_el2_svl_bytes{0U};
};

struct ControlInspection {
  DecodedControlRegisters decoded{};
  std::vector<Diagnostic> diagnostics;

  [[nodiscard]] bool ok() const noexcept { return diagnostics.empty(); }
};

[[nodiscard]] ControlInspection inspect_control_registers(
    const ControlWords& registers,
    const HardwareProfile& profile = HardwareProfile{});

struct Event {
  EventType type{EventType::SwitchTask};
  std::uint32_t cpu_id{0U};
  std::uint64_t task_id{0U};
  ExecutionLevel level{ExecutionLevel::El0};
  ControlWords control{};
  bool supplies_control{false};
  StateMask state_mask{0U};
  bool clear_after_save{false};
  bool has_clear_range{false};
  BitRange clear_range{};

  [[nodiscard]] static Event switch_task(
      std::uint32_t cpu_id, std::uint64_t task_id, const ControlWords& control,
      ExecutionLevel level = ExecutionLevel::El0) noexcept;
  [[nodiscard]] static Event execve(std::uint32_t cpu_id,
                                    std::uint64_t task_id) noexcept;
  [[nodiscard]] static Event syscall_entry(std::uint32_t cpu_id,
                                           std::uint64_t task_id) noexcept;
  [[nodiscard]] static Event syscall_exit(std::uint32_t cpu_id,
                                          std::uint64_t task_id) noexcept;
  [[nodiscard]] static Event sm_start(std::uint32_t cpu_id,
                                      std::uint64_t task_id) noexcept;
  [[nodiscard]] static Event sm_stop(std::uint32_t cpu_id,
                                     std::uint64_t task_id) noexcept;
  [[nodiscard]] static Event save_state(std::uint32_t cpu_id,
                                        std::uint64_t task_id,
                                        StateMask state_mask,
                                        bool clear_after_save = false) noexcept;
  [[nodiscard]] static Event zero_state(std::uint32_t cpu_id,
                                        std::uint64_t task_id,
                                        StateMask state_mask) noexcept;
  [[nodiscard]] static Event load_state(std::uint32_t cpu_id,
                                        std::uint64_t task_id,
                                        StateMask state_mask) noexcept;
};

struct DirtyRegionView {
  RegisterClass register_class{RegisterClass::Control};
  std::uint64_t owner_task_id{0U};
  BitRange bits{};
  std::uint32_t vector_length_bytes{0U};
};

struct CpuSnapshot {
  std::uint32_t cpu_id{0U};
  std::uint64_t current_task_id{0U};
  ControlWords control{};
  bool has_control{false};
  std::uint32_t zcr_el1_vl_bytes{0U};
  std::uint32_t smcr_el1_svl_bytes{0U};
  std::vector<DirtyRegionView> dirty_regions;
};

class ContextSwitchAuditor {
 public:
  explicit ContextSwitchAuditor(
      HardwareProfile profile = HardwareProfile{});
  ~ContextSwitchAuditor();

  ContextSwitchAuditor(const ContextSwitchAuditor&) = delete;
  ContextSwitchAuditor& operator=(const ContextSwitchAuditor&) = delete;
  ContextSwitchAuditor(ContextSwitchAuditor&&) noexcept;
  ContextSwitchAuditor& operator=(ContextSwitchAuditor&&) noexcept;

  [[nodiscard]] std::vector<Diagnostic> process(const Event& event);
  [[nodiscard]] std::vector<Diagnostic> process(
      const std::vector<Event>& events);

  [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept;
  [[nodiscard]] std::size_t events_processed() const noexcept;
  [[nodiscard]] std::optional<CpuSnapshot> cpu_state(
      std::uint32_t cpu_id) const;
  [[nodiscard]] const HardwareProfile& profile() const noexcept;

  void reset();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string to_string(RegisterClass value);
[[nodiscard]] std::string to_string(RegisterName value);
[[nodiscard]] std::string to_string(ViolationCode value);
[[nodiscard]] std::string to_string(EventType value);
[[nodiscard]] std::string bit_range_to_string(const BitRange& range);

}  // namespace arm64::sve_sme
