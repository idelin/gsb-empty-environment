#include "arm64/sve_sme_guard.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace arm64::sve_sme {
namespace {

constexpr std::uint64_t kCpacrFpenShift = 20U;
constexpr std::uint64_t kCpacrZenShift = 16U;
constexpr std::uint64_t kCpacrSmenShift = 24U;
constexpr std::uint64_t kCpacrEsmMask = 1ULL << 27U;
constexpr std::uint64_t kCpacrTtaMask = 1ULL << 28U;
constexpr std::uint64_t kCpacrKnownMask =
    (0x3ULL << kCpacrFpenShift) | (0x3ULL << kCpacrZenShift) |
    (0x3ULL << kCpacrSmenShift) | kCpacrEsmMask | kCpacrTtaMask;

constexpr std::uint64_t kCptrTzMask = 1ULL << 8U;
constexpr std::uint64_t kCptrTfpMask = 1ULL << 10U;
constexpr std::uint64_t kCptrTsmMask = 1ULL << 12U;
constexpr std::uint64_t kCptrTtaMask = 1ULL << 20U;
constexpr std::uint64_t kCptrSmenShift = 24U;
constexpr std::uint64_t kCptrTcpacMask = 1ULL << 31U;
constexpr std::uint64_t kCptrTamMask = 1ULL << 30U;
constexpr std::uint64_t kCptrKnownMask =
    kCptrTzMask | kCptrTfpMask | kCptrTsmMask | kCptrTtaMask |
    (0x3ULL << kCptrSmenShift) | kCptrTcpacMask | kCptrTamMask;

constexpr std::uint64_t kZcrLENMask = 0xFULL;
constexpr std::uint64_t kSmcrFa64Mask = 1ULL << 31U;
constexpr std::uint64_t kSmcrEzt0Mask = 1ULL << 30U;
constexpr std::uint64_t kSmcrKnownMask =
    kZcrLENMask | kSmcrFa64Mask | kSmcrEzt0Mask;
constexpr std::uint64_t kSvcrKnownMask = 0x3ULL;

constexpr std::uint32_t kLowFpBits = 128U;
constexpr std::uint32_t kZt0Bits = 512U;
constexpr std::uint32_t kInvalidFirstBit = 1U;
constexpr std::uint32_t kInvalidLastBit = 0U;

[[nodiscard]] constexpr std::uint32_t vector_bytes_from_len(
    std::uint8_t len) noexcept {
  return (static_cast<std::uint32_t>(len) + 1U) * 16U;
}

[[nodiscard]] BitRange intersection(const BitRange& lhs,
                                    const BitRange& rhs) noexcept {
  if (!lhs.intersects(rhs)) {
    return BitRange{kInvalidFirstBit, kInvalidLastBit};
  }
  return BitRange{std::max(lhs.first_bit, rhs.first_bit),
                  std::min(lhs.last_bit, rhs.last_bit)};
}

[[nodiscard]] BitRange first_set_bit_range(std::uint64_t bits) noexcept {
  BitRange result{kInvalidFirstBit, kInvalidLastBit};
  for (std::uint32_t bit = 0U; bit < 64U; ++bit) {
    const std::uint64_t mask = 1ULL << bit;
    if ((bits & mask) == 0U) {
      continue;
    }
    if (result.empty()) {
      result.first_bit = bit;
    }
    result.last_bit = bit;
  }
  return result;
}

[[nodiscard]] Diagnostic make_diagnostic(ViolationCode code,
                                         RegisterName register_name,
                                         RegisterClass register_class,
                                         BitRange bits,
                                         std::string message) {
  Diagnostic diagnostic{};
  diagnostic.code = code;
  diagnostic.register_name = register_name;
  diagnostic.register_class = register_class;
  diagnostic.bits = bits;
  diagnostic.message = std::move(message);
  return diagnostic;
}

void attach_event_context(
    Diagnostic& diagnostic, std::uint64_t event_index, std::uint32_t cpu_id,
    std::uint64_t task_id, std::uint64_t owner_task_id,
    ExecutionLevel level) noexcept {
  diagnostic.event_index = event_index;
  diagnostic.cpu_id = cpu_id;
  diagnostic.task_id = task_id;
  diagnostic.owner_task_id = owner_task_id;
  diagnostic.level = level;
}

[[nodiscard]] std::string register_label(RegisterName name) {
  switch (name) {
    case RegisterName::CpacrEl1:
      return "CPACR_EL1";
    case RegisterName::CptrEl2:
      return "CPTR_EL2";
    case RegisterName::ZcrEl1:
      return "ZCR_EL1";
    case RegisterName::ZcrEl2:
      return "ZCR_EL2";
    case RegisterName::SmcrEl1:
      return "SMCR_EL1";
    case RegisterName::SmcrEl2:
      return "SMCR_EL2";
    case RegisterName::Svcr:
      return "SVCR";
    case RegisterName::HardwareVectorFile:
      return "hardware vector file";
    case RegisterName::None:
      break;
  }
  return "register";
}

[[nodiscard]] std::string event_label(EventType type) {
  return to_string(type);
}

[[nodiscard]] std::string class_label(RegisterClass value) {
  return to_string(value);
}

[[nodiscard]] Diagnostic reserved_bits_diagnostic(RegisterName name,
                                                  std::uint64_t reserved) {
  std::ostringstream stream;
  stream << register_label(name) << " has non-zero reserved bits "
         << bit_range_to_string(first_set_bit_range(reserved));
  return make_diagnostic(ViolationCode::ReservedBitsNonzero, name,
                         RegisterClass::Control,
                         first_set_bit_range(reserved), stream.str());
}

}  // namespace

bool VectorLengthPolicy::accepts_len(std::uint8_t len) const noexcept {
  if (static_cast<std::uint32_t>(len) >= 16U) {
    return false;
  }
  if ((allowed_len_mask & (1U << static_cast<unsigned int>(len))) == 0U) {
    return false;
  }
  return accepts_bytes(vector_bytes_from_len(len));
}

bool VectorLengthPolicy::accepts_bytes(std::uint32_t bytes) const noexcept {
  if (bytes < min_bytes || bytes > max_bytes || (bytes % 16U) != 0U) {
    return false;
  }
  if (power_of_two_only &&
      (bytes == 0U || (bytes & (bytes - 1U)) != 0U)) {
    return false;
  }
  return true;
}

CpacrEl1 CpacrEl1::decode(std::uint64_t value) noexcept {
  CpacrEl1 decoded{};
  decoded.raw = value;
  decoded.fp_en.encoded = static_cast<std::uint8_t>(
      (value >> kCpacrFpenShift) & 0x3ULL);
  decoded.z_en.encoded = static_cast<std::uint8_t>(
      (value >> kCpacrZenShift) & 0x3ULL);
  decoded.sm_en.encoded = static_cast<std::uint8_t>(
      (value >> kCpacrSmenShift) & 0x3ULL);
  decoded.esm = (value & kCpacrEsmMask) != 0U;
  decoded.tta = (value & kCpacrTtaMask) != 0U;
  return decoded;
}

std::uint64_t CpacrEl1::reserved_bits() const noexcept {
  return raw & ~kCpacrKnownMask;
}

CptrEl2 CptrEl2::decode(std::uint64_t value) noexcept {
  CptrEl2 decoded{};
  decoded.raw = value;
  decoded.tz = (value & kCptrTzMask) != 0U;
  decoded.tfp = (value & kCptrTfpMask) != 0U;
  decoded.tsm = (value & kCptrTsmMask) != 0U;
  decoded.tta = (value & kCptrTtaMask) != 0U;
  decoded.sm_en.encoded = static_cast<std::uint8_t>(
      (value >> kCptrSmenShift) & 0x3ULL);
  return decoded;
}

std::uint64_t CptrEl2::reserved_bits() const noexcept {
  return raw & ~kCptrKnownMask;
}

ZcrEl1 ZcrEl1::decode(std::uint64_t value) noexcept {
  ZcrEl1 decoded{};
  decoded.raw = value;
  decoded.len = static_cast<std::uint8_t>(value & kZcrLENMask);
  return decoded;
}

std::uint32_t ZcrEl1::vector_length_bytes() const noexcept {
  return vector_bytes_from_len(len);
}

std::uint64_t ZcrEl1::reserved_bits() const noexcept {
  return raw & ~kZcrLENMask;
}

ZcrEl2 ZcrEl2::decode(std::uint64_t value) noexcept {
  ZcrEl2 decoded{};
  decoded.raw = value;
  decoded.len = static_cast<std::uint8_t>(value & kZcrLENMask);
  return decoded;
}

std::uint32_t ZcrEl2::vector_length_bytes() const noexcept {
  return vector_bytes_from_len(len);
}

std::uint64_t ZcrEl2::reserved_bits() const noexcept {
  return raw & ~kZcrLENMask;
}

SmcrEl1 SmcrEl1::decode(std::uint64_t value) noexcept {
  SmcrEl1 decoded{};
  decoded.raw = value;
  decoded.len = static_cast<std::uint8_t>(value & kZcrLENMask);
  decoded.fa64 = (value & kSmcrFa64Mask) != 0U;
  decoded.ezt0 = (value & kSmcrEzt0Mask) != 0U;
  return decoded;
}

std::uint32_t SmcrEl1::streaming_vector_length_bytes() const noexcept {
  return vector_bytes_from_len(len);
}

std::uint64_t SmcrEl1::reserved_bits() const noexcept {
  return raw & ~kSmcrKnownMask;
}

SmcrEl2 SmcrEl2::decode(std::uint64_t value) noexcept {
  SmcrEl2 decoded{};
  decoded.raw = value;
  decoded.len = static_cast<std::uint8_t>(value & kZcrLENMask);
  decoded.fa64 = (value & kSmcrFa64Mask) != 0U;
  decoded.ezt0 = (value & kSmcrEzt0Mask) != 0U;
  return decoded;
}

std::uint32_t SmcrEl2::streaming_vector_length_bytes() const noexcept {
  return vector_bytes_from_len(len);
}

std::uint64_t SmcrEl2::reserved_bits() const noexcept {
  return raw & ~kSmcrKnownMask;
}

Svcr Svcr::decode(std::uint64_t value) noexcept {
  Svcr decoded{};
  decoded.raw = value;
  decoded.sm = (value & 0x1ULL) != 0U;
  decoded.za = (value & 0x2ULL) != 0U;
  return decoded;
}

std::uint64_t Svcr::reserved_bits() const noexcept {
  return raw & ~kSvcrKnownMask;
}

ControlInspection inspect_control_registers(const ControlWords& registers,
                                            const HardwareProfile& profile) {
  ControlInspection inspection{};
  DecodedControlRegisters& decoded = inspection.decoded;
  decoded.cpacr_el1 = CpacrEl1::decode(registers.cpacr_el1);
  decoded.cptr_el2 = CptrEl2::decode(registers.cptr_el2);
  decoded.zcr_el1 = ZcrEl1::decode(registers.zcr_el1);
  decoded.zcr_el2 = ZcrEl2::decode(registers.zcr_el2);
  decoded.smcr_el1 = SmcrEl1::decode(registers.smcr_el1);
  decoded.smcr_el2 = SmcrEl2::decode(registers.smcr_el2);
  decoded.svcr = Svcr::decode(registers.svcr);
  decoded.zcr_el1_vl_bytes = decoded.zcr_el1.vector_length_bytes();
  decoded.zcr_el2_vl_bytes = decoded.zcr_el2.vector_length_bytes();
  decoded.smcr_el1_svl_bytes =
      decoded.smcr_el1.streaming_vector_length_bytes();
  decoded.smcr_el2_svl_bytes =
      decoded.smcr_el2.streaming_vector_length_bytes();

  auto add = [&inspection](Diagnostic diagnostic) {
    inspection.diagnostics.push_back(std::move(diagnostic));
  };

  const std::uint64_t cpacr_reserved = decoded.cpacr_el1.reserved_bits();
  if (cpacr_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::CpacrEl1, cpacr_reserved));
  }
  const std::uint64_t cptr_reserved = decoded.cptr_el2.reserved_bits();
  if (cptr_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::CptrEl2, cptr_reserved));
  }
  const std::uint64_t zcr1_reserved = decoded.zcr_el1.reserved_bits();
  if (zcr1_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::ZcrEl1, zcr1_reserved));
  }
  const std::uint64_t zcr2_reserved = decoded.zcr_el2.reserved_bits();
  if (zcr2_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::ZcrEl2, zcr2_reserved));
  }
  const std::uint64_t smcr1_reserved = decoded.smcr_el1.reserved_bits();
  if (smcr1_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::SmcrEl1, smcr1_reserved));
  }
  const std::uint64_t smcr2_reserved = decoded.smcr_el2.reserved_bits();
  if (smcr2_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::SmcrEl2, smcr2_reserved));
  }
  const std::uint64_t svcr_reserved = decoded.svcr.reserved_bits();
  if (svcr_reserved != 0U) {
    add(reserved_bits_diagnostic(RegisterName::Svcr, svcr_reserved));
  }

  if (!profile.supports_sve) {
    if (decoded.cpacr_el1.z_en.encoded != 0U ||
        decoded.zcr_el1.raw != 0U || decoded.zcr_el2.raw != 0U) {
      add(make_diagnostic(
          ViolationCode::UnsupportedFeature, RegisterName::CpacrEl1,
          RegisterClass::Control, BitRange{kCpacrZenShift,
                                           kCpacrZenShift + 1U},
          "SVE controls are non-zero but the hardware profile lacks SVE"));
    }
  } else {
    if (!profile.sve.accepts_len(decoded.zcr_el1.len)) {
      std::ostringstream stream;
      stream << "ZCR_EL1.LEN=" << static_cast<unsigned int>(decoded.zcr_el1.len)
             << " encodes an unsupported SVE vector length "
             << decoded.zcr_el1_vl_bytes << " bytes";
      add(make_diagnostic(ViolationCode::InvalidVectorLengthEncoding,
                          RegisterName::ZcrEl1, RegisterClass::Control,
                          BitRange{0U, 3U}, stream.str()));
    }
    if (!profile.sve.accepts_len(decoded.zcr_el2.len)) {
      std::ostringstream stream;
      stream << "ZCR_EL2.LEN=" << static_cast<unsigned int>(decoded.zcr_el2.len)
             << " encodes an unsupported SVE vector length "
             << decoded.zcr_el2_vl_bytes << " bytes";
      add(make_diagnostic(ViolationCode::InvalidVectorLengthEncoding,
                          RegisterName::ZcrEl2, RegisterClass::Control,
                          BitRange{0U, 3U}, stream.str()));
    }
    if (profile.sve.accepts_len(decoded.zcr_el1.len) &&
        profile.sve.accepts_len(decoded.zcr_el2.len) &&
        decoded.zcr_el1_vl_bytes > decoded.zcr_el2_vl_bytes) {
      std::ostringstream stream;
      stream << "ZCR_EL1.LEN requests VL=" << decoded.zcr_el1_vl_bytes
             << " bytes, exceeding ZCR_EL2.LEN limit of "
             << decoded.zcr_el2_vl_bytes << " bytes";
      add(make_diagnostic(ViolationCode::VectorLengthExceedsEl2,
                          RegisterName::ZcrEl1, RegisterClass::Control,
                          BitRange{0U, 3U}, stream.str()));
    }
  }

  if (!profile.supports_sme) {
    if (decoded.cpacr_el1.sm_en.encoded != 0U ||
        decoded.cptr_el2.sm_en.encoded != 0U ||
        decoded.smcr_el1.raw != 0U || decoded.smcr_el2.raw != 0U ||
        decoded.svcr.raw != 0U) {
      add(make_diagnostic(
          ViolationCode::UnsupportedFeature, RegisterName::SmcrEl1,
          RegisterClass::Control, BitRange{0U, 3U},
          "SME controls are non-zero but the hardware profile lacks SME"));
    }
  } else {
    if (!profile.sme.accepts_len(decoded.smcr_el1.len)) {
      std::ostringstream stream;
      stream << "SMCR_EL1.LEN=" << static_cast<unsigned int>(decoded.smcr_el1.len)
             << " encodes an unsupported streaming vector length "
             << decoded.smcr_el1_svl_bytes << " bytes";
      add(make_diagnostic(ViolationCode::InvalidVectorLengthEncoding,
                          RegisterName::SmcrEl1, RegisterClass::Control,
                          BitRange{0U, 3U}, stream.str()));
    }
    if (!profile.sme.accepts_len(decoded.smcr_el2.len)) {
      std::ostringstream stream;
      stream << "SMCR_EL2.LEN=" << static_cast<unsigned int>(decoded.smcr_el2.len)
             << " encodes an unsupported streaming vector length "
             << decoded.smcr_el2_svl_bytes << " bytes";
      add(make_diagnostic(ViolationCode::InvalidVectorLengthEncoding,
                          RegisterName::SmcrEl2, RegisterClass::Control,
                          BitRange{0U, 3U}, stream.str()));
    }
    if (profile.sme.accepts_len(decoded.smcr_el1.len) &&
        profile.sme.accepts_len(decoded.smcr_el2.len) &&
        decoded.smcr_el1_svl_bytes > decoded.smcr_el2_svl_bytes) {
      std::ostringstream stream;
      stream << "SMCR_EL1.LEN requests SVL=" << decoded.smcr_el1_svl_bytes
             << " bytes, exceeding SMCR_EL2.LEN limit of "
             << decoded.smcr_el2_svl_bytes << " bytes";
      add(make_diagnostic(ViolationCode::StreamingLengthExceedsEl2,
                          RegisterName::SmcrEl1, RegisterClass::Control,
                          BitRange{0U, 3U}, stream.str()));
    }
    if (decoded.smcr_el1.fa64 && !profile.supports_fa64) {
      add(make_diagnostic(
          ViolationCode::UnsupportedFeature, RegisterName::SmcrEl1,
          RegisterClass::Control, BitRange{31U, 31U},
          "SMCR_EL1.FA64 is set but FEAT_SME_FA64 is not supported"));
    }
    if (decoded.smcr_el2.fa64 && !profile.supports_fa64) {
      add(make_diagnostic(
          ViolationCode::UnsupportedFeature, RegisterName::SmcrEl2,
          RegisterClass::Control, BitRange{31U, 31U},
          "SMCR_EL2.FA64 is set but FEAT_SME_FA64 is not supported"));
    }
    if (decoded.smcr_el1.ezt0 && !profile.supports_ezt0) {
      add(make_diagnostic(
          ViolationCode::UnsupportedFeature, RegisterName::SmcrEl1,
          RegisterClass::Control, BitRange{30U, 30U},
          "SMCR_EL1.EZT0 is set but FEAT_SME2 is not supported"));
    }
    if (decoded.smcr_el2.ezt0 && !profile.supports_ezt0) {
      add(make_diagnostic(
          ViolationCode::UnsupportedFeature, RegisterName::SmcrEl2,
          RegisterClass::Control, BitRange{30U, 30U},
          "SMCR_EL2.EZT0 is set but FEAT_SME2 is not supported"));
    }
  }

  return inspection;
}

Event Event::switch_task(std::uint32_t cpu_id, std::uint64_t task_id,
                         const ControlWords& control,
                         ExecutionLevel level) noexcept {
  Event event{};
  event.type = EventType::SwitchTask;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  event.level = level;
  event.control = control;
  event.supplies_control = true;
  return event;
}

Event Event::execve(std::uint32_t cpu_id, std::uint64_t task_id) noexcept {
  Event event{};
  event.type = EventType::Execve;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  return event;
}

Event Event::syscall_entry(std::uint32_t cpu_id,
                           std::uint64_t task_id) noexcept {
  Event event{};
  event.type = EventType::SyscallEntry;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  return event;
}

Event Event::syscall_exit(std::uint32_t cpu_id,
                          std::uint64_t task_id) noexcept {
  Event event{};
  event.type = EventType::SyscallExit;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  return event;
}

Event Event::sm_start(std::uint32_t cpu_id, std::uint64_t task_id) noexcept {
  Event event{};
  event.type = EventType::SmStart;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  return event;
}

Event Event::sm_stop(std::uint32_t cpu_id, std::uint64_t task_id) noexcept {
  Event event{};
  event.type = EventType::SmStop;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  return event;
}

Event Event::save_state(std::uint32_t cpu_id, std::uint64_t task_id,
                        StateMask state_mask,
                        bool clear_after_save) noexcept {
  Event event{};
  event.type = EventType::SaveState;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  event.state_mask = state_mask;
  event.clear_after_save = clear_after_save;
  return event;
}

Event Event::zero_state(std::uint32_t cpu_id, std::uint64_t task_id,
                        StateMask state_mask) noexcept {
  Event event{};
  event.type = EventType::ZeroState;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  event.state_mask = state_mask;
  return event;
}

Event Event::load_state(std::uint32_t cpu_id, std::uint64_t task_id,
                        StateMask state_mask) noexcept {
  Event event{};
  event.type = EventType::LoadState;
  event.cpu_id = cpu_id;
  event.task_id = task_id;
  event.state_mask = state_mask;
  return event;
}

std::string to_string(RegisterClass value) {
  switch (value) {
    case RegisterClass::Control:
      return "control-register";
    case RegisterClass::FpSimd:
      return "FP/SIMD V0-V31 low 128 bits";
    case RegisterClass::SveZLow:
      return "SVE Z0-Z31 low 128 bits";
    case RegisterClass::SveZHigh:
      return "SVE Z0-Z31 high bits";
    case RegisterClass::SvePredicate:
      return "SVE P0-P15/FFR";
    case RegisterClass::SmeZa:
      return "SME ZA matrix";
    case RegisterClass::SmeZt0:
      return "SME ZT0";
    case RegisterClass::StreamingMode:
      return "streaming mode state";
  }
  return "unknown register class";
}

std::string to_string(RegisterName value) {
  switch (value) {
    case RegisterName::None:
      return "none";
    case RegisterName::CpacrEl1:
      return "CPACR_EL1";
    case RegisterName::CptrEl2:
      return "CPTR_EL2";
    case RegisterName::ZcrEl1:
      return "ZCR_EL1";
    case RegisterName::ZcrEl2:
      return "ZCR_EL2";
    case RegisterName::SmcrEl1:
      return "SMCR_EL1";
    case RegisterName::SmcrEl2:
      return "SMCR_EL2";
    case RegisterName::Svcr:
      return "SVCR";
    case RegisterName::HardwareVectorFile:
      return "hardware-vector-file";
  }
  return "unknown";
}

std::string to_string(ViolationCode value) {
  switch (value) {
    case ViolationCode::ReservedBitsNonzero:
      return "reserved-bits-nonzero";
    case ViolationCode::UnsupportedFeature:
      return "unsupported-feature";
    case ViolationCode::InvalidVectorLengthEncoding:
      return "invalid-vector-length-encoding";
    case ViolationCode::VectorLengthExceedsEl2:
      return "zcr-el1-exceeds-el2";
    case ViolationCode::StreamingLengthExceedsEl2:
      return "smcr-el1-exceeds-el2";
    case ViolationCode::CrossTenantRegisterExposure:
      return "cross-tenant-register-exposure";
    case ViolationCode::PartialSveHighExposure:
      return "partial-sve-high-exposure";
    case ViolationCode::ZcrRegrowWithoutClear:
      return "zcr-regrow-without-clear";
    case ViolationCode::StreamingTransitionResidue:
      return "streaming-transition-residue";
    case ViolationCode::ExecveResidualState:
      return "execve-residual-state";
  }
  return "unknown";
}

std::string to_string(EventType value) {
  switch (value) {
    case EventType::SwitchTask:
      return "SWITCH_TASK";
    case EventType::Execve:
      return "EXECVE";
    case EventType::SyscallEntry:
      return "SYSCALL_ENTRY";
    case EventType::SyscallExit:
      return "SYSCALL_EXIT";
    case EventType::SmStart:
      return "SMSTART";
    case EventType::SmStop:
      return "SMSTOP";
    case EventType::SaveState:
      return "SAVE_STATE";
    case EventType::ZeroState:
      return "ZERO_STATE";
    case EventType::LoadState:
      return "LOAD_STATE";
  }
  return "unknown-event";
}

std::string bit_range_to_string(const BitRange& range) {
  if (range.empty()) {
    return "[]";
  }
  std::ostringstream stream;
  stream << '[' << range.first_bit << ".." << range.last_bit << ']';
  return stream.str();
}

struct ContextSwitchAuditor::Impl {
  struct DirtyRegion {
    RegisterClass register_class{RegisterClass::Control};
    std::uint64_t owner_task_id{0U};
    BitRange bits{};
    std::uint32_t vector_length_bytes{0U};
  };

  struct TaskContext {
    StateMask saved_mask{0U};
  };

  struct CpuState {
    std::uint32_t cpu_id{0U};
    std::uint64_t current_task_id{0U};
    ControlWords control{};
    bool has_control{false};
    std::vector<DirtyRegion> dirty_regions;
  };

  struct EventContext {
    std::uint64_t event_index{0U};
    std::uint32_t cpu_id{0U};
    std::uint64_t task_id{0U};
    ExecutionLevel level{ExecutionLevel::El0};
  };

  explicit Impl(HardwareProfile hardware_profile)
      : hardware(hardware_profile) {}

  HardwareProfile hardware;
  std::vector<CpuState> cpus;
  std::unordered_map<std::uint64_t, TaskContext> task_contexts;
  std::vector<Diagnostic> all_diagnostics;
  std::uint64_t event_count{0U};

  [[nodiscard]] CpuState& cpu_for(std::uint32_t cpu_id) {
    for (CpuState& cpu : cpus) {
      if (cpu.cpu_id == cpu_id) {
        return cpu;
      }
    }
    CpuState created{};
    created.cpu_id = cpu_id;
    cpus.push_back(created);
    return cpus.back();
  }

  [[nodiscard]] const CpuState* find_cpu(std::uint32_t cpu_id) const {
    for (const CpuState& cpu : cpus) {
      if (cpu.cpu_id == cpu_id) {
        return &cpu;
      }
    }
    return nullptr;
  }

  [[nodiscard]] std::uint32_t effective_vl_bytes(
      const CpuState& cpu) const {
    return ZcrEl1::decode(cpu.control.zcr_el1).vector_length_bytes();
  }

  [[nodiscard]] std::uint32_t effective_svl_bytes(
      const CpuState& cpu) const {
    return SmcrEl1::decode(cpu.control.smcr_el1)
        .streaming_vector_length_bytes();
  }

  [[nodiscard]] static StateMask class_mask(RegisterClass value) noexcept {
    switch (value) {
      case RegisterClass::FpSimd:
      case RegisterClass::SveZLow:
        return kFpSimdState;
      case RegisterClass::SveZHigh:
        return kSveHighState;
      case RegisterClass::SvePredicate:
        return kSvePredicateState;
      case RegisterClass::SmeZa:
        return kSmeZaState;
      case RegisterClass::SmeZt0:
        return kSmeZt0State;
      case RegisterClass::Control:
      case RegisterClass::StreamingMode:
        return 0U;
    }
    return 0U;
  }

  [[nodiscard]] BitRange class_active_range(const CpuState& cpu,
                                            RegisterClass value) const {
    switch (value) {
      case RegisterClass::FpSimd:
      case RegisterClass::SveZLow:
        return BitRange{0U, kLowFpBits - 1U};
      case RegisterClass::SveZHigh: {
        const std::uint32_t vl_bits = effective_vl_bytes(cpu) * 8U;
        if (vl_bits <= kLowFpBits) {
          return BitRange{kInvalidFirstBit, kInvalidLastBit};
        }
        return BitRange{kLowFpBits, vl_bits - 1U};
      }
      case RegisterClass::SvePredicate: {
        const std::uint32_t predicate_bits = effective_vl_bytes(cpu);
        if (predicate_bits == 0U) {
          return BitRange{kInvalidFirstBit, kInvalidLastBit};
        }
        return BitRange{0U, predicate_bits - 1U};
      }
      case RegisterClass::SmeZa: {
        const std::uint64_t svl_bits =
            static_cast<std::uint64_t>(effective_svl_bytes(cpu)) * 8U;
        const std::uint64_t za_bits = svl_bits * svl_bits;
        if (za_bits == 0U) {
          return BitRange{kInvalidFirstBit, kInvalidLastBit};
        }
        return BitRange{0U, static_cast<std::uint32_t>(za_bits - 1U)};
      }
      case RegisterClass::SmeZt0:
        return BitRange{0U, kZt0Bits - 1U};
      case RegisterClass::Control:
      case RegisterClass::StreamingMode:
        return BitRange{kInvalidFirstBit, kInvalidLastBit};
    }
    return BitRange{kInvalidFirstBit, kInvalidLastBit};
  }

  void clear_range(CpuState& cpu, RegisterClass register_class,
                   const BitRange& range) {
    if (range.empty()) {
      return;
    }
    std::vector<DirtyRegion> retained;
    retained.reserve(cpu.dirty_regions.size() + 1U);
    for (const DirtyRegion& region : cpu.dirty_regions) {
      if (region.register_class != register_class ||
          !region.bits.intersects(range)) {
        retained.push_back(region);
        continue;
      }
      if (region.bits.first_bit < range.first_bit) {
        DirtyRegion left = region;
        left.bits.last_bit = range.first_bit - 1U;
        retained.push_back(left);
      }
      if (region.bits.last_bit > range.last_bit) {
        DirtyRegion right = region;
        right.bits.first_bit = range.last_bit + 1U;
        retained.push_back(right);
      }
    }
    cpu.dirty_regions = std::move(retained);
  }

  void add_dirty(CpuState& cpu, RegisterClass register_class,
                 std::uint64_t owner_task_id, BitRange range,
                 std::uint32_t vector_length_bytes) {
    if (range.empty() || owner_task_id == 0U) {
      return;
    }
    clear_range(cpu, register_class, range);
    DirtyRegion region{};
    region.register_class = register_class;
    region.owner_task_id = owner_task_id;
    region.bits = range;
    region.vector_length_bytes = vector_length_bytes;
    cpu.dirty_regions.push_back(region);
  }

  [[nodiscard]] bool trapped_for(const ControlWords& control,
                                 RegisterClass register_class,
                                 ExecutionLevel level) const {
    const CpacrEl1 cpacr = CpacrEl1::decode(control.cpacr_el1);
    const CptrEl2 cptr = CptrEl2::decode(control.cptr_el2);
    const Svcr svcr = Svcr::decode(control.svcr);

    switch (register_class) {
      case RegisterClass::FpSimd:
      case RegisterClass::SveZLow:
        return cptr.tfp || cpacr.fp_en.trapped_at(level);
      case RegisterClass::SveZHigh:
      case RegisterClass::SvePredicate:
        if (svcr.sm) {
          return cptr.tsm || cpacr.sm_en.trapped_at(level);
        }
        return cptr.tz || cpacr.z_en.trapped_at(level);
      case RegisterClass::SmeZa:
      case RegisterClass::SmeZt0:
        return cptr.tsm || cpacr.sm_en.trapped_at(level);
      case RegisterClass::Control:
      case RegisterClass::StreamingMode:
        return true;
    }
    return true;
  }

  [[nodiscard]] bool is_partial_high_exposure(
      std::uint64_t owner_task_id) const {
    const auto iterator = task_contexts.find(owner_task_id);
    if (iterator == task_contexts.end()) {
      return false;
    }
    return (iterator->second.saved_mask & kFpSimdState) != 0U &&
           (iterator->second.saved_mask & kSveHighState) == 0U;
  }

  void emit(std::vector<Diagnostic>& local, Diagnostic diagnostic) {
    all_diagnostics.push_back(diagnostic);
    local.push_back(std::move(diagnostic));
  }

  void emit_region_violation(std::vector<Diagnostic>& local,
                             const EventContext& context,
                             const DirtyRegion& region,
                             ViolationCode code, RegisterName register_name,
                             const BitRange& reported_bits,
                             const std::string& detail) {
    Diagnostic diagnostic =
        make_diagnostic(code, register_name, region.register_class,
                        reported_bits, detail);
    attach_event_context(diagnostic, context.event_index, context.cpu_id,
                         context.task_id, region.owner_task_id,
                         context.level);
    emit(local, std::move(diagnostic));
  }

  void audit_exposure(std::vector<Diagnostic>& local,
                      const EventContext& context, const CpuState& cpu,
                      StateMask suppress_mask = 0U) {
    if (cpu.current_task_id == 0U || !cpu.has_control) {
      return;
    }
    for (const DirtyRegion& region : cpu.dirty_regions) {
      if (region.owner_task_id == 0U ||
          region.owner_task_id == cpu.current_task_id) {
        continue;
      }
      if ((class_mask(region.register_class) & suppress_mask) != 0U) {
        continue;
      }
      const BitRange active =
          class_active_range(cpu, region.register_class);
      const BitRange exposed = intersection(region.bits, active);
      if (exposed.empty() ||
          trapped_for(cpu.control, region.register_class, context.level)) {
        continue;
      }

      const ViolationCode code =
          region.register_class == RegisterClass::SveZHigh &&
                  is_partial_high_exposure(region.owner_task_id)
              ? ViolationCode::PartialSveHighExposure
              : ViolationCode::CrossTenantRegisterExposure;

      std::ostringstream stream;
      stream << "task " << context.task_id << " at "
             << (context.level == ExecutionLevel::El0 ? "EL0" : "EL1")
             << " can observe " << class_label(region.register_class)
             << " owned by task " << region.owner_task_id << " in "
             << bit_range_to_string(exposed);
      emit_region_violation(local, context, region, code,
                            RegisterName::HardwareVectorFile, exposed,
                            stream.str());
    }
  }

  void apply_control(std::vector<Diagnostic>& local,
                     const EventContext& context, CpuState& cpu,
                     const ControlWords& new_control) {
    const ControlInspection inspection =
        inspect_control_registers(new_control, hardware);
    for (Diagnostic diagnostic : inspection.diagnostics) {
      attach_event_context(diagnostic, context.event_index, context.cpu_id,
                           context.task_id, 0U, context.level);
      emit(local, std::move(diagnostic));
    }

    if (cpu.has_control) {
      const std::uint32_t old_vl =
          ZcrEl1::decode(cpu.control.zcr_el1).vector_length_bytes();
      const std::uint32_t new_vl =
          ZcrEl1::decode(new_control.zcr_el1).vector_length_bytes();
      if (new_vl > old_vl && new_vl > 0U) {
        const std::uint64_t new_bits =
            static_cast<std::uint64_t>(new_vl) * 8U;
        const std::uint64_t old_bits =
            static_cast<std::uint64_t>(old_vl) * 8U;
        const std::uint32_t first =
            old_bits < kLowFpBits ? kLowFpBits
                                  : static_cast<std::uint32_t>(old_bits);
        const std::uint32_t last =
            static_cast<std::uint32_t>(new_bits - 1U);
        const BitRange newly_exposed{first, last};
        for (const DirtyRegion& region : cpu.dirty_regions) {
          if (region.register_class != RegisterClass::SveZHigh) {
            continue;
          }
          const BitRange overlap = intersection(region.bits, newly_exposed);
          if (overlap.empty()) {
            continue;
          }
          std::ostringstream stream;
          stream << "ZCR_EL1.LEN increased from " << old_vl << " to "
                 << new_vl << " bytes while stale task "
                 << region.owner_task_id << " data remains in "
                 << bit_range_to_string(overlap);
          emit_region_violation(
              local, context, region,
              ViolationCode::ZcrRegrowWithoutClear, RegisterName::ZcrEl1,
              overlap, stream.str());
        }
      }
    }

    cpu.control = new_control;
    cpu.has_control = true;
  }

  [[nodiscard]] BitRange selected_range(const CpuState& cpu,
                                        RegisterClass register_class,
                                        const Event& event) const {
    const BitRange active = class_active_range(cpu, register_class);
    if (!event.has_clear_range) {
      return active;
    }
    return event.clear_range;
  }

  void handle_switch(std::vector<Diagnostic>& local,
                     const EventContext& context, CpuState& cpu,
                     const Event& event) {
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    }
    cpu.current_task_id = event.task_id;
    audit_exposure(local, context, cpu);
  }

  void handle_save(std::vector<Diagnostic>& local,
                   const EventContext& context, CpuState& cpu,
                   const Event& event) {
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    }

    for (RegisterClass register_class :
         {RegisterClass::FpSimd, RegisterClass::SveZHigh,
          RegisterClass::SvePredicate, RegisterClass::SmeZa,
          RegisterClass::SmeZt0}) {
      if ((class_mask(register_class) & event.state_mask) == 0U) {
        continue;
      }
      const BitRange range = selected_range(cpu, register_class, event);
      bool saved_any = false;
      for (const DirtyRegion& region : cpu.dirty_regions) {
        if (region.register_class != register_class ||
            !region.bits.intersects(range)) {
          continue;
        }
        task_contexts[region.owner_task_id].saved_mask |=
            class_mask(register_class);
        saved_any = true;
      }
      if (!saved_any && event.task_id != 0U) {
        task_contexts[event.task_id].saved_mask |=
            class_mask(register_class);
      }
      if (event.clear_after_save) {
        clear_range(cpu, register_class, range);
      }
    }

    audit_exposure(local, context, cpu);
  }

  void handle_zero(std::vector<Diagnostic>& local,
                   const EventContext& context, CpuState& cpu,
                   const Event& event) {
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    }
    for (RegisterClass register_class :
         {RegisterClass::FpSimd, RegisterClass::SveZHigh,
          RegisterClass::SvePredicate, RegisterClass::SmeZa,
          RegisterClass::SmeZt0}) {
      if ((class_mask(register_class) & event.state_mask) == 0U) {
        continue;
      }
      clear_range(cpu, register_class, selected_range(cpu, register_class,
                                                      event));
    }
    audit_exposure(local, context, cpu);
  }

  void handle_load(std::vector<Diagnostic>& local,
                   const EventContext& context, CpuState& cpu,
                   const Event& event) {
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    }
    cpu.current_task_id = event.task_id;
    const std::uint32_t vl_bytes = effective_vl_bytes(cpu);
    const std::uint32_t svl_bytes = effective_svl_bytes(cpu);

    for (RegisterClass register_class :
         {RegisterClass::FpSimd, RegisterClass::SveZHigh,
          RegisterClass::SvePredicate, RegisterClass::SmeZa,
          RegisterClass::SmeZt0}) {
      if ((class_mask(register_class) & event.state_mask) == 0U) {
        continue;
      }
      const BitRange range = selected_range(cpu, register_class, event);
      if (range.empty()) {
        continue;
      }
      clear_range(cpu, register_class, range);
      const std::uint32_t region_vl =
          register_class == RegisterClass::SmeZa ||
                  register_class == RegisterClass::SmeZt0
              ? svl_bytes
              : vl_bytes;
      add_dirty(cpu, register_class, event.task_id, range, region_vl);
    }
    audit_exposure(local, context, cpu);
  }

  void handle_execve(std::vector<Diagnostic>& local,
                     const EventContext& context, CpuState& cpu,
                     const Event& event) {
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    }
    if (cpu.current_task_id == 0U) {
      cpu.current_task_id = event.task_id;
    }
    for (const DirtyRegion& region : cpu.dirty_regions) {
      std::ostringstream stream;
      stream << "EXECVE on CPU " << cpu.cpu_id << " retained "
             << class_label(region.register_class) << " from task "
             << region.owner_task_id << " in "
             << bit_range_to_string(region.bits)
             << "; a new image must not inherit this state";
      emit_region_violation(local, context, region,
                            ViolationCode::ExecveResidualState,
                            RegisterName::HardwareVectorFile, region.bits,
                            stream.str());
    }
  }

  void handle_sm_transition(std::vector<Diagnostic>& local,
                            const EventContext& context, CpuState& cpu,
                            const Event& event, bool entering_streaming) {
    const bool old_sm = cpu.has_control && Svcr::decode(cpu.control.svcr).sm;
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    } else {
      ControlWords updated = cpu.control;
      if (entering_streaming) {
        updated.svcr |= 0x1ULL;
      } else {
        updated.svcr &= ~0x1ULL;
      }
      apply_control(local, context, cpu, updated);
    }

    const bool new_sm = Svcr::decode(cpu.control.svcr).sm;
    if (old_sm == new_sm) {
      audit_exposure(local, context, cpu);
      return;
    }

    StateMask suppressed = 0U;
    for (const DirtyRegion& region : cpu.dirty_regions) {
      if (region.register_class != RegisterClass::SveZHigh &&
          region.register_class != RegisterClass::SvePredicate) {
        continue;
      }
      if (region.owner_task_id == 0U ||
          region.owner_task_id == cpu.current_task_id) {
        continue;
      }
      const BitRange exposed = intersection(
          region.bits, class_active_range(cpu, region.register_class));
      if (exposed.empty()) {
        continue;
      }
      std::ostringstream stream;
      stream << event_label(event.type) << " changed SVCR.SM from "
             << (old_sm ? 1 : 0) << " to " << (new_sm ? 1 : 0)
             << " while " << class_label(region.register_class)
             << " from task " << region.owner_task_id
             << " was not cleared in " << bit_range_to_string(exposed);
      emit_region_violation(
          local, context, region,
          ViolationCode::StreamingTransitionResidue, RegisterName::Svcr,
          exposed, stream.str());
      suppressed |= class_mask(region.register_class);
    }
    audit_exposure(local, context, cpu, suppressed);
  }

  void handle_syscall(std::vector<Diagnostic>& local,
                      const EventContext& context, CpuState& cpu,
                      const Event& event) {
    if (event.supplies_control) {
      apply_control(local, context, cpu, event.control);
    }
    if (cpu.current_task_id == 0U) {
      cpu.current_task_id = event.task_id;
    }
    audit_exposure(local, context, cpu);
  }

  [[nodiscard]] std::vector<Diagnostic> process_event(const Event& event) {
    ++event_count;
    std::vector<Diagnostic> local;
    CpuState& cpu = cpu_for(event.cpu_id);
    EventContext context{};
    context.event_index = event_count;
    context.cpu_id = event.cpu_id;
    context.task_id = event.task_id;
    context.level = event.level;

    switch (event.type) {
      case EventType::SwitchTask:
        handle_switch(local, context, cpu, event);
        break;
      case EventType::Execve:
        handle_execve(local, context, cpu, event);
        break;
      case EventType::SyscallEntry:
      case EventType::SyscallExit:
        handle_syscall(local, context, cpu, event);
        break;
      case EventType::SmStart:
        handle_sm_transition(local, context, cpu, event, true);
        break;
      case EventType::SmStop:
        handle_sm_transition(local, context, cpu, event, false);
        break;
      case EventType::SaveState:
        handle_save(local, context, cpu, event);
        break;
      case EventType::ZeroState:
        handle_zero(local, context, cpu, event);
        break;
      case EventType::LoadState:
        handle_load(local, context, cpu, event);
        break;
    }
    return local;
  }
};

ContextSwitchAuditor::ContextSwitchAuditor(HardwareProfile profile)
    : impl_(std::make_unique<Impl>(profile)) {}

ContextSwitchAuditor::~ContextSwitchAuditor() = default;

ContextSwitchAuditor::ContextSwitchAuditor(ContextSwitchAuditor&&) noexcept =
    default;

ContextSwitchAuditor& ContextSwitchAuditor::operator=(
    ContextSwitchAuditor&&) noexcept = default;

std::vector<Diagnostic> ContextSwitchAuditor::process(const Event& event) {
  return impl_->process_event(event);
}

std::vector<Diagnostic> ContextSwitchAuditor::process(
    const std::vector<Event>& events) {
  std::vector<Diagnostic> combined;
  for (const Event& event : events) {
    std::vector<Diagnostic> diagnostics = impl_->process_event(event);
    combined.insert(combined.end(),
                    std::make_move_iterator(diagnostics.begin()),
                    std::make_move_iterator(diagnostics.end()));
  }
  return combined;
}

const std::vector<Diagnostic>& ContextSwitchAuditor::diagnostics()
    const noexcept {
  return impl_->all_diagnostics;
}

std::size_t ContextSwitchAuditor::events_processed() const noexcept {
  return static_cast<std::size_t>(impl_->event_count);
}

std::optional<CpuSnapshot> ContextSwitchAuditor::cpu_state(
    std::uint32_t cpu_id) const {
  const Impl::CpuState* cpu = impl_->find_cpu(cpu_id);
  if (cpu == nullptr) {
    return std::nullopt;
  }
  CpuSnapshot snapshot{};
  snapshot.cpu_id = cpu->cpu_id;
  snapshot.current_task_id = cpu->current_task_id;
  snapshot.control = cpu->control;
  snapshot.has_control = cpu->has_control;
  snapshot.zcr_el1_vl_bytes = impl_->effective_vl_bytes(*cpu);
  snapshot.smcr_el1_svl_bytes = impl_->effective_svl_bytes(*cpu);
  snapshot.dirty_regions.reserve(cpu->dirty_regions.size());
  for (const Impl::DirtyRegion& region : cpu->dirty_regions) {
    DirtyRegionView view{};
    view.register_class = region.register_class;
    view.owner_task_id = region.owner_task_id;
    view.bits = region.bits;
    view.vector_length_bytes = region.vector_length_bytes;
    snapshot.dirty_regions.push_back(view);
  }
  return snapshot;
}

const HardwareProfile& ContextSwitchAuditor::profile() const noexcept {
  return impl_->hardware;
}

void ContextSwitchAuditor::reset() {
  impl_->cpus.clear();
  impl_->task_contexts.clear();
  impl_->all_diagnostics.clear();
  impl_->event_count = 0U;
}

}  // namespace arm64::sve_sme
