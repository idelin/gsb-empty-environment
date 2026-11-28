#include "arm64/sve_sme_guard.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using arm64::sve_sme::BitRange;
using arm64::sve_sme::ControlInspection;
using arm64::sve_sme::ControlWords;
using arm64::sve_sme::ContextSwitchAuditor;
using arm64::sve_sme::Diagnostic;
using arm64::sve_sme::Event;
using arm64::sve_sme::EventType;
using arm64::sve_sme::ExecutionLevel;
using arm64::sve_sme::HardwareProfile;
using arm64::sve_sme::RegisterClass;
using arm64::sve_sme::RegisterName;
using arm64::sve_sme::StateMask;
using arm64::sve_sme::ViolationCode;
using arm64::sve_sme::kAllVectorState;
using arm64::sve_sme::kFpSimdState;
using arm64::sve_sme::kSmeZaState;
using arm64::sve_sme::kSveHighState;
using arm64::sve_sme::kSvePredicateState;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expression, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL line " << line << ": " << expression << '\n';
  }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

[[nodiscard]] ControlWords trapped_control() {
  ControlWords control{};
  control.cpacr_el1 = 0U;
  control.cptr_el2 = 0U;
  control.zcr_el1 = 0x3U;
  control.zcr_el2 = 0x3U;
  control.smcr_el1 = 0x3U;
  control.smcr_el2 = 0x3U;
  control.svcr = 0U;
  return control;
}

[[nodiscard]] ControlWords enabled_control() {
  ControlWords control = trapped_control();
  control.cpacr_el1 = (0x3ULL << 20U) | (0x3ULL << 16U) | (0x3ULL << 24U);
  return control;
}

[[nodiscard]] const Diagnostic* find_code(const std::vector<Diagnostic>& list,
                                          ViolationCode code) {
  const auto iterator =
      std::find_if(list.begin(), list.end(), [code](const Diagnostic& item) {
        return item.code == code;
      });
  return iterator == list.end() ? nullptr : &*iterator;
}

[[nodiscard]] const Diagnostic* find_code_and_class(
    const std::vector<Diagnostic>& list, ViolationCode code,
    RegisterClass register_class) {
  const auto iterator =
      std::find_if(list.begin(), list.end(),
                   [code, register_class](const Diagnostic& item) {
                     return item.code == code &&
                            item.register_class == register_class;
                   });
  return iterator == list.end() ? nullptr : &*iterator;
}

[[nodiscard]] bool has_code(const std::vector<Diagnostic>& list,
                            ViolationCode code) {
  return find_code(list, code) != nullptr;
}

void test_register_decoding() {
  const std::uint64_t cpacr_raw =
      (0x3ULL << 20U) | (0x2ULL << 16U) | (0x1ULL << 24U) |
      (1ULL << 27U) | (1ULL << 28U);
  const auto cpacr = arm64::sve_sme::CpacrEl1::decode(cpacr_raw);
  CHECK(cpacr.fp_en.encoded == 3U);
  CHECK(cpacr.fp_en.el0_enabled());
  CHECK(cpacr.fp_en.el1_enabled());
  CHECK(cpacr.z_en.encoded == 2U);
  CHECK(cpacr.z_en.el0_trapped());
  CHECK(cpacr.z_en.el1_enabled());
  CHECK(cpacr.sm_en.encoded == 1U);
  CHECK(cpacr.sm_en.el0_enabled());
  CHECK(cpacr.sm_en.el1_trapped());
  CHECK(cpacr.esm);
  CHECK(cpacr.tta);
  CHECK(cpacr.reserved_bits() == 0U);

  const std::uint64_t cptr_raw =
      (1ULL << 8U) | (1ULL << 10U) | (1ULL << 12U) | (1ULL << 20U) |
      (0x3ULL << 24U);
  const auto cptr = arm64::sve_sme::CptrEl2::decode(cptr_raw);
  CHECK(cptr.tz);
  CHECK(cptr.tfp);
  CHECK(cptr.tsm);
  CHECK(cptr.tta);
  CHECK(cptr.sm_en.encoded == 3U);
  CHECK(cptr.reserved_bits() == 0U);

  const auto zcr = arm64::sve_sme::ZcrEl1::decode(0x7U);
  CHECK(zcr.len == 7U);
  CHECK(zcr.vector_length_bytes() == 128U);
  CHECK(zcr.reserved_bits() == 0U);

  const auto smcr =
      arm64::sve_sme::SmcrEl1::decode(0x2U | (1ULL << 31U) | (1ULL << 30U));
  CHECK(smcr.len == 2U);
  CHECK(smcr.fa64);
  CHECK(smcr.ezt0);
  CHECK(smcr.streaming_vector_length_bytes() == 48U);
  CHECK(smcr.reserved_bits() == 0U);

  const auto svcr = arm64::sve_sme::Svcr::decode(0x3U);
  CHECK(svcr.sm);
  CHECK(svcr.za);
  CHECK(svcr.reserved_bits() == 0U);
}

void test_control_validation() {
  const ControlWords valid = trapped_control();
  const ControlInspection valid_result =
      arm64::sve_sme::inspect_control_registers(valid);
  CHECK(valid_result.ok());

  ControlWords max_vl = valid;
  max_vl.zcr_el1 = 0xFU;
  max_vl.zcr_el2 = 0xFU;
  max_vl.smcr_el1 = 0xFU;
  max_vl.smcr_el2 = 0xFU;
  CHECK(arm64::sve_sme::inspect_control_registers(max_vl).ok());

  ControlWords reserved = valid;
  reserved.cpacr_el1 |= 1ULL << 31U;
  reserved.cptr_el2 |= 1ULL << 31U;
  reserved.zcr_el1 |= 1ULL << 4U;
  reserved.smcr_el1 |= 1ULL << 8U;
  reserved.svcr |= 1ULL << 2U;
  const ControlInspection reserved_result =
      arm64::sve_sme::inspect_control_registers(reserved);
  CHECK(has_code(reserved_result.diagnostics,
                 ViolationCode::ReservedBitsNonzero));
  CHECK(find_code(reserved_result.diagnostics,
                  ViolationCode::ReservedBitsNonzero)
            ->event_index == 0U);

  ControlWords over_limit = valid;
  over_limit.zcr_el2 = 0x1U;
  over_limit.zcr_el1 = 0x3U;
  over_limit.smcr_el2 = 0x1U;
  over_limit.smcr_el1 = 0x3U;
  const ControlInspection over_limit_result =
      arm64::sve_sme::inspect_control_registers(over_limit);
  CHECK(has_code(over_limit_result.diagnostics,
                 ViolationCode::VectorLengthExceedsEl2));
  CHECK(has_code(over_limit_result.diagnostics,
                 ViolationCode::StreamingLengthExceedsEl2));

  HardwareProfile small_hardware{};
  small_hardware.sve.max_bytes = 64U;
  small_hardware.sve.allowed_len_mask = 0x3U;
  const ControlInspection too_long =
      arm64::sve_sme::inspect_control_registers(valid, small_hardware);
  const Diagnostic* bad_vl = find_code(
      too_long.diagnostics, ViolationCode::InvalidVectorLengthEncoding);
  CHECK(bad_vl != nullptr);
  if (bad_vl != nullptr) {
    CHECK(bad_vl->register_name == RegisterName::ZcrEl1);
    CHECK(bad_vl->bits.first_bit == 0U);
    CHECK(bad_vl->bits.last_bit == 3U);
  }

  HardwareProfile no_fa64{};
  no_fa64.supports_fa64 = false;
  ControlWords fa64 = valid;
  fa64.smcr_el1 = 1ULL << 31U;
  const ControlInspection fa64_result =
      arm64::sve_sme::inspect_control_registers(fa64, no_fa64);
  CHECK(has_code(fa64_result.diagnostics, ViolationCode::UnsupportedFeature));
}

void test_legal_lazy_switch() {
  ContextSwitchAuditor auditor{};
  std::vector<Diagnostic> diagnostics;

  diagnostics = auditor.process(
      Event::switch_task(7U, 100U, trapped_control()));
  CHECK(diagnostics.empty());
  diagnostics = auditor.process(
      Event::load_state(7U, 100U, kAllVectorState));
  CHECK(diagnostics.empty());
  diagnostics = auditor.process(
      Event::switch_task(7U, 200U, trapped_control()));
  CHECK(diagnostics.empty());

  const auto pending = auditor.cpu_state(7U);
  CHECK(pending.has_value());
  if (pending.has_value()) {
    CHECK(pending->current_task_id == 200U);
    CHECK(!pending->dirty_regions.empty());
    CHECK(pending->dirty_regions.front().owner_task_id == 100U);
  }

  diagnostics =
      auditor.process(Event::save_state(7U, 200U, kAllVectorState, true));
  CHECK(diagnostics.empty());

  Event release = Event::syscall_exit(7U, 200U);
  release.control = enabled_control();
  release.supplies_control = true;
  diagnostics = auditor.process(release);
  CHECK(diagnostics.empty());

  diagnostics = auditor.process(
      Event::load_state(7U, 200U, kAllVectorState));
  CHECK(diagnostics.empty());
  CHECK(auditor.diagnostics().empty());
}

void test_untrapped_switch_leak() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(
      Event::switch_task(3U, 11U, trapped_control()));
  (void)auditor.process(Event::load_state(3U, 11U, kAllVectorState));

  const std::vector<Diagnostic> diagnostics = auditor.process(
      Event::switch_task(3U, 22U, enabled_control()));
  const Diagnostic* high = find_code_and_class(
      diagnostics, ViolationCode::CrossTenantRegisterExposure,
      RegisterClass::SveZHigh);
  CHECK(high != nullptr);
  if (high != nullptr) {
    CHECK(high->event_index == 3U);
    CHECK(high->cpu_id == 3U);
    CHECK(high->task_id == 22U);
    CHECK(high->owner_task_id == 11U);
    CHECK(high->bits.first_bit == 128U);
    CHECK(high->bits.last_bit == 511U);
  }
  CHECK(find_code_and_class(diagnostics,
                            ViolationCode::CrossTenantRegisterExposure,
                            RegisterClass::SmeZa) != nullptr);
}

void test_partial_low_128_only() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(
      Event::switch_task(4U, 31U, trapped_control()));
  (void)auditor.process(Event::load_state(4U, 31U, kAllVectorState));
  (void)auditor.process(
      Event::switch_task(4U, 32U, trapped_control()));
  (void)auditor.process(
      Event::save_state(4U, 32U, kFpSimdState, true));

  Event release = Event::syscall_exit(4U, 32U);
  release.control = enabled_control();
  release.supplies_control = true;
  const std::vector<Diagnostic> diagnostics = auditor.process(release);

  const Diagnostic* high = find_code_and_class(
      diagnostics, ViolationCode::PartialSveHighExposure,
      RegisterClass::SveZHigh);
  CHECK(high != nullptr);
  if (high != nullptr) {
    CHECK(high->event_index == 5U);
    CHECK(high->cpu_id == 4U);
    CHECK(high->task_id == 32U);
    CHECK(high->owner_task_id == 31U);
    CHECK(high->bits.first_bit == 128U);
    CHECK(high->bits.last_bit == 511U);
  }
}

void test_zcr_shrink_regrow() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(
      Event::switch_task(5U, 41U, trapped_control()));
  (void)auditor.process(
      Event::load_state(5U, 41U, kSveHighState));

  ControlWords narrowed = trapped_control();
  narrowed.zcr_el1 = 0x1U;
  Event shrink = Event::syscall_entry(5U, 41U);
  shrink.control = narrowed;
  shrink.supplies_control = true;
  CHECK(auditor.process(shrink).empty());

  Event grow = Event::syscall_exit(5U, 41U);
  grow.control = trapped_control();
  grow.supplies_control = true;
  const std::vector<Diagnostic> diagnostics = auditor.process(grow);
  const Diagnostic* violation = find_code(
      diagnostics, ViolationCode::ZcrRegrowWithoutClear);
  CHECK(violation != nullptr);
  if (violation != nullptr) {
    CHECK(violation->event_index == 4U);
    CHECK(violation->cpu_id == 5U);
    CHECK(violation->owner_task_id == 41U);
    CHECK(violation->bits.first_bit == 256U);
    CHECK(violation->bits.last_bit == 511U);
  }
}

void test_zcr_shrink_with_explicit_clear() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(
      Event::switch_task(6U, 51U, trapped_control()));
  (void)auditor.process(
      Event::load_state(6U, 51U, kSveHighState));

  ControlWords narrowed = trapped_control();
  narrowed.zcr_el1 = 0x1U;
  Event shrink = Event::syscall_entry(6U, 51U);
  shrink.control = narrowed;
  shrink.supplies_control = true;
  CHECK(auditor.process(shrink).empty());

  Event clear = Event::zero_state(6U, 51U, kSveHighState);
  clear.has_clear_range = true;
  clear.clear_range = BitRange{256U, 511U};
  CHECK(auditor.process(clear).empty());

  Event grow = Event::syscall_exit(6U, 51U);
  grow.control = trapped_control();
  grow.supplies_control = true;
  CHECK(auditor.process(grow).empty());
  CHECK(auditor.diagnostics().empty());
}

void test_execve_residual_za() {
  ContextSwitchAuditor auditor{};
  ControlWords za_control = trapped_control();
  za_control.svcr = 0x2U;
  (void)auditor.process(
      Event::switch_task(8U, 61U, za_control));
  (void)auditor.process(
      Event::load_state(8U, 61U, kSmeZaState));

  const std::vector<Diagnostic> diagnostics =
      auditor.process(Event::execve(8U, 61U));
  const Diagnostic* violation =
      find_code(diagnostics, ViolationCode::ExecveResidualState);
  CHECK(violation != nullptr);
  if (violation != nullptr) {
    CHECK(violation->event_index == 3U);
    CHECK(violation->cpu_id == 8U);
    CHECK(violation->task_id == 61U);
    CHECK(violation->owner_task_id == 61U);
    CHECK(violation->register_class == RegisterClass::SmeZa);
    CHECK(violation->bits.first_bit == 0U);
    CHECK(violation->bits.last_bit == 262143U);
  }
}

void test_execve_after_za_zero() {
  ContextSwitchAuditor auditor{};
  ControlWords za_control = trapped_control();
  za_control.svcr = 0x2U;
  (void)auditor.process(
      Event::switch_task(9U, 71U, za_control));
  (void)auditor.process(
      Event::load_state(9U, 71U, kSmeZaState));
  (void)auditor.process(
      Event::zero_state(9U, 71U, kSmeZaState));
  CHECK(auditor.process(Event::execve(9U, 71U)).empty());
  CHECK(auditor.diagnostics().empty());
}

void test_streaming_transition_residue() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(
      Event::switch_task(10U, 81U, trapped_control()));
  (void)auditor.process(
      Event::load_state(10U, 81U,
                        kSveHighState | kSvePredicateState));
  (void)auditor.process(
      Event::switch_task(10U, 82U, trapped_control()));

  Event start = Event::sm_start(10U, 82U);
  start.control = enabled_control();
  start.control.svcr = 0x1U;
  start.supplies_control = true;
  const std::vector<Diagnostic> diagnostics = auditor.process(start);

  const Diagnostic* high = find_code_and_class(
      diagnostics, ViolationCode::StreamingTransitionResidue,
      RegisterClass::SveZHigh);
  CHECK(high != nullptr);
  if (high != nullptr) {
    CHECK(high->event_index == 4U);
    CHECK(high->cpu_id == 10U);
    CHECK(high->task_id == 82U);
    CHECK(high->owner_task_id == 81U);
    CHECK(high->bits.first_bit == 128U);
    CHECK(high->bits.last_bit == 511U);
  }
  CHECK(find_code_and_class(diagnostics,
                            ViolationCode::StreamingTransitionResidue,
                            RegisterClass::SvePredicate) != nullptr);
}

void test_streaming_stop_residue() {
  ContextSwitchAuditor auditor{};
  ControlWords streaming = trapped_control();
  streaming.svcr = 0x1U;
  (void)auditor.process(
      Event::switch_task(11U, 85U, streaming));
  (void)auditor.process(
      Event::load_state(11U, 85U,
                        kSveHighState | kSvePredicateState));
  (void)auditor.process(
      Event::switch_task(11U, 86U, streaming));

  Event stop = Event::sm_stop(11U, 86U);
  stop.control = enabled_control();
  stop.control.svcr = 0U;
  stop.supplies_control = true;
  const std::vector<Diagnostic> diagnostics = auditor.process(stop);
  CHECK(has_code(diagnostics,
                 ViolationCode::StreamingTransitionResidue));
  CHECK(find_code_and_class(diagnostics,
                            ViolationCode::StreamingTransitionResidue,
                            RegisterClass::SvePredicate) != nullptr);
}

void test_cptr_trap_overrides_cpacr_enable() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(
      Event::switch_task(13U, 95U, trapped_control()));
  (void)auditor.process(
      Event::load_state(13U, 95U, kSveHighState));

  ControlWords hypervisor_trap = enabled_control();
  hypervisor_trap.cptr_el2 = 1ULL << 8U;
  CHECK(auditor
            .process(Event::switch_task(13U, 96U, hypervisor_trap,
                                        ExecutionLevel::El1))
            .empty());
}

void test_el2_execution_level_and_cpu_isolation() {
  ContextSwitchAuditor auditor{};
  (void)auditor.process(Event::switch_task(
      12U, 91U, trapped_control(), ExecutionLevel::El1));
  (void)auditor.process(Event::load_state(12U, 91U, kFpSimdState));
  (void)auditor.process(Event::switch_task(
      12U, 92U, enabled_control(), ExecutionLevel::El1));
  CHECK(has_code(auditor.diagnostics(),
                 ViolationCode::CrossTenantRegisterExposure));
  CHECK(!auditor.cpu_state(99U).has_value());
  CHECK(auditor.events_processed() == 3U);
}

}  // namespace

int main() {
  test_register_decoding();
  test_control_validation();
  test_legal_lazy_switch();
  test_untrapped_switch_leak();
  test_partial_low_128_only();
  test_zcr_shrink_regrow();
  test_zcr_shrink_with_explicit_clear();
  test_execve_residual_za();
  test_execve_after_za_zero();
  test_streaming_transition_residue();
  test_streaming_stop_residue();
  test_cptr_trap_overrides_cpacr_enable();
  test_el2_execution_level_and_cpu_isolation();

  if (g_failures != 0) {
    std::cerr << g_failures << " of " << g_checks << " checks failed\n";
    return 1;
  }
  std::cout << "all " << g_checks << " checks passed\n";
  return 0;
}
