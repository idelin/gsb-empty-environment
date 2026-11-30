#include "seccomp_verify/seccomp_verify.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using seccomp_verify::Action;
using seccomp_verify::AnalysisOptions;
using seccomp_verify::AnalysisResult;
using seccomp_verify::ArgumentConstraint;
using seccomp_verify::ArgumentPredicate;
using seccomp_verify::FindingKind;
using seccomp_verify::ForbiddenSyscall;
using seccomp_verify::Policy;
using seccomp_verify::SeccompData;
using seccomp_verify::SockFilter;
using seccomp_verify::ValidationErrorCode;

constexpr std::uint16_t kLd = 0x00U;
constexpr std::uint16_t kLdx = 0x01U;
constexpr std::uint16_t kSt = 0x02U;
constexpr std::uint16_t kAlu = 0x04U;
constexpr std::uint16_t kJmp = 0x05U;
constexpr std::uint16_t kRet = 0x06U;
constexpr std::uint16_t kWord = 0x00U;
constexpr std::uint16_t kAbs = 0x20U;
constexpr std::uint16_t kMem = 0x60U;
constexpr std::uint16_t kImm = 0x00U;
constexpr std::uint16_t kAnd = 0x50U;
constexpr std::uint16_t kDiv = 0x30U;
constexpr std::uint16_t kSrcX = 0x08U;
constexpr std::uint16_t kJa = 0x00U;
constexpr std::uint16_t kJeq = 0x10U;
constexpr std::uint16_t kJgt = 0x20U;
constexpr std::uint16_t kJset = 0x40U;
constexpr std::uint16_t kSrcK = 0x00U;
constexpr std::uint16_t kRetA = 0x10U;

constexpr std::uint32_t kAllow = 0x7FFF0000U;
constexpr std::uint32_t kKillThread = 0x00000000U;
constexpr std::uint32_t kKillProcess = 0x80000000U;
constexpr std::uint32_t kErrno = 0x00050000U;
constexpr std::uint32_t kTrace = 0x7FF00000U;
constexpr std::uint32_t kLog = 0x7FFC0000U;

int failures = 0;

void check(bool condition, const char* expression, int line) {
  if (!condition) {
    ++failures;
    std::cerr << "FAIL line " << line << ": " << expression << '\n';
  }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

SockFilter instruction(std::uint16_t code,
                       std::uint8_t jt = 0U,
                       std::uint8_t jf = 0U,
                       std::uint32_t k = 0U) {
  SockFilter filter{};
  filter.code = code;
  filter.jt = jt;
  filter.jf = jf;
  filter.k = k;
  return filter;
}

std::vector<SockFilter> ret(std::uint32_t value = kAllow) {
  return {instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                      value)};
}

bool has_error(const seccomp_verify::ValidationResult& result,
               ValidationErrorCode code) {
  for (const auto& error : result.errors) {
    if (error.code == code) {
      return true;
    }
  }
  return false;
}

bool has_finding_kind(const AnalysisResult& result, FindingKind kind) {
  for (const auto& finding : result.findings) {
    for (FindingKind candidate : finding.kinds) {
      if (candidate == kind) {
        return true;
      }
    }
  }
  return false;
}

std::vector<std::uint8_t> serialize(const std::vector<SockFilter>& filter) {
  std::vector<std::uint8_t> bytes;
  bytes.reserve(filter.size() * 8U);
  for (const SockFilter& instruction_value : filter) {
    bytes.push_back(
        static_cast<std::uint8_t>(instruction_value.code & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(
        (instruction_value.code >> 8U) & 0xFFU));
    bytes.push_back(instruction_value.jt);
    bytes.push_back(instruction_value.jf);
    bytes.push_back(
        static_cast<std::uint8_t>(instruction_value.k & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(
        (instruction_value.k >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(
        (instruction_value.k >> 16U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(
        (instruction_value.k >> 24U) & 0xFFU));
  }
  return bytes;
}

void dump_result(const AnalysisResult& result) {
  std::cerr << "summary: " << result.summary << " safe=" << result.safe
            << " complete=" << result.complete << '\n';
  for (const auto& finding : result.findings) {
    std::cerr << "  finding arch=" << finding.witness.arch
              << " nr=" << finding.witness.nr
              << " arg0=" << finding.witness.args[0]
              << " ret=0x" << std::hex << finding.return_value << std::dec
              << " kinds=" << finding.explanation << '\n';
  }
}

Policy x86_64_policy() {
  Policy policy;
  policy.allowed_architectures = {seccomp_verify::kAuditArchX86_64};
  return policy;
}

void test_validation() {
  const auto valid = ret();
  CHECK(seccomp_verify::validate_filter(valid).ok());

  std::vector<SockFilter> too_many(4097U, valid.front());
  CHECK(has_error(seccomp_verify::validate_filter(too_many),
                  ValidationErrorCode::too_many_instructions));
  seccomp_verify::ValidationOptions raised_limit;
  raised_limit.max_instructions = 10000U;
  CHECK(has_error(seccomp_verify::validate_filter(too_many, raised_limit),
                  ValidationErrorCode::too_many_instructions));

  const std::vector<SockFilter> out_of_bounds = {
      instruction(static_cast<std::uint16_t>(kJmp | kJa), 0U, 0U, 4U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(has_error(seccomp_verify::validate_filter(out_of_bounds),
                  ValidationErrorCode::jump_out_of_bounds));

  const std::vector<SockFilter> divide_by_zero = {
      instruction(static_cast<std::uint16_t>(kAlu | kDiv | kSrcK), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(has_error(seccomp_verify::validate_filter(divide_by_zero),
                  ValidationErrorCode::division_by_zero));

  const std::vector<SockFilter> divide_by_x = {
      instruction(static_cast<std::uint16_t>(kLdx | kWord | kImm), 0U, 0U, 2U),
      instruction(static_cast<std::uint16_t>(kLd | kWord | kImm), 0U, 0U, 4U),
      instruction(static_cast<std::uint16_t>(kAlu | kDiv | kSrcX), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(seccomp_verify::validate_filter(divide_by_x).ok());

  const std::vector<SockFilter> unaligned = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 2U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(has_error(seccomp_verify::validate_filter(unaligned),
                  ValidationErrorCode::unaligned_absolute_offset));

  const std::vector<SockFilter> uninitialized = {
      instruction(static_cast<std::uint16_t>(kLdx | kWord | kMem), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(has_error(seccomp_verify::validate_filter(uninitialized),
                  ValidationErrorCode::uninitialized_scratch));

  const std::vector<SockFilter> ld_mem_not_in_seccomp_subset = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kMem), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(has_error(
      seccomp_verify::validate_filter(ld_mem_not_in_seccomp_subset),
      ValidationErrorCode::invalid_opcode));

  const std::vector<SockFilter> initialized = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kImm), 0U, 0U, 7U),
      instruction(kSt, 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kLdx | kWord | kMem), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(seccomp_verify::validate_filter(initialized).ok());

  const std::vector<SockFilter> bad_return = {
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  0x12340000U)};
  CHECK(has_error(seccomp_verify::validate_filter(bad_return),
                  ValidationErrorCode::invalid_return_action));

  const std::vector<SockFilter> partial_init = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 3U, 0U),
      instruction(static_cast<std::uint16_t>(kLd | kWord | kImm), 0U, 0U, 5U),
      instruction(kSt, 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJa), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kLdx | kWord | kMem), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  CHECK(has_error(seccomp_verify::validate_filter(partial_init),
                  ValidationErrorCode::uninitialized_scratch));
}

void test_raw_parsing() {
  const SockFilter source = instruction(
      static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 1U, 2U, 0x11223344U);
  const std::uint8_t bytes[8] = {
      static_cast<std::uint8_t>(source.code & 0xFFU),
      static_cast<std::uint8_t>((source.code >> 8U) & 0xFFU), source.jt,
      source.jf, static_cast<std::uint8_t>(source.k & 0xFFU),
      static_cast<std::uint8_t>((source.k >> 8U) & 0xFFU),
      static_cast<std::uint8_t>((source.k >> 16U) & 0xFFU),
      static_cast<std::uint8_t>((source.k >> 24U) & 0xFFU)};
  std::vector<SockFilter> parsed;
  CHECK(seccomp_verify::parse_filter_bytes(bytes, sizeof(bytes), parsed));
  CHECK(parsed.size() == 1U);
  CHECK(parsed[0].code == source.code);
  CHECK(parsed[0].jt == source.jt);
  CHECK(parsed[0].jf == source.jf);
  CHECK(parsed[0].k == source.k);
  CHECK(!seccomp_verify::parse_filter_bytes(bytes, 7U, parsed));

  Policy policy;
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  policy.forbidden_syscalls.push_back(forbidden);
  const std::vector<std::uint8_t> raw = serialize(ret());
  const AnalysisResult analysis = seccomp_verify::analyze_filter_bytes(
      raw.data(), raw.size(), policy);
  CHECK(!analysis.safe);
  CHECK(has_finding_kind(analysis, FindingKind::forbidden_syscall));
}

void test_architecture_confusion() {
  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U,
                  1U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result =
      seccomp_verify::analyze_filter(filter, x86_64_policy());
  SeccompData probe{};
  probe.nr = 1;
  probe.arch = seccomp_verify::kAuditArchI386;
  std::uint32_t probe_return = 0U;
  CHECK(seccomp_verify::evaluate_filter(filter, probe, probe_return));
  CHECK(probe_return == kAllow);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result, FindingKind::architecture_confusion));
  bool saw_i386 = false;
  for (const auto& finding : result.findings) {
    if (finding.witness.arch == seccomp_verify::kAuditArchI386) {
      saw_i386 = true;
      CHECK(finding.witness.nr == 1);
    }
  }
  CHECK(saw_i386);
  if (!saw_i386) {
    dump_result(result);
  }
}

void test_x32_bypass() {
  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 4U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U,
                  seccomp_verify::kAuditArchX86_64),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result =
      seccomp_verify::analyze_filter(filter, x86_64_policy());
  CHECK(!result.safe);
  CHECK(has_finding_kind(result, FindingKind::x32_bypass));

  Policy relaxed = x86_64_policy();
  relaxed.reject_x32_syscall_bit = false;
  CHECK(seccomp_verify::analyze_filter(filter, relaxed).safe);
  if (!seccomp_verify::analyze_filter(filter, relaxed).safe) {
    dump_result(seccomp_verify::analyze_filter(filter, relaxed));
  }
}

void test_high_half_truncation() {
  Policy policy = x86_64_policy();
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  forbidden.arguments.push_back(
      ArgumentConstraint{0U, ArgumentPredicate::high32_non_zero, 0U});
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 16U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result,
                         FindingKind::argument_constraint_violation));
  bool saw_high_half = false;
  for (const auto& finding : result.findings) {
    if ((finding.witness.args[0] >> 32U) != 0U) {
      saw_high_half = true;
    }
  }
  CHECK(saw_high_half);
}

void test_high_half_checked_is_safe() {
  Policy policy;
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  forbidden.arguments.push_back(
      ArgumentConstraint{0U, ArgumentPredicate::high32_non_zero, 0U});
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 16U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 3U, 0U),
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 20U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(result.safe);
  CHECK(result.complete);
}

void test_mask_reserved_bits() {
  Policy policy = x86_64_policy();
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  forbidden.arguments.push_back(
      ArgumentConstraint{0U, ArgumentPredicate::any_bits_set, 0x100U});
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 16U),
      instruction(static_cast<std::uint16_t>(kAlu | kAnd | kSrcK), 0U, 0U,
                  0xFFU),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U, 0U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result,
                         FindingKind::argument_constraint_violation));
  bool saw_mask_bit = false;
  for (const auto& finding : result.findings) {
    if ((finding.witness.args[0] & 0x100U) != 0U) {
      saw_mask_bit = true;
    }
  }
  CHECK(saw_mask_bit);
}

void test_masked_range() {
  Policy policy = x86_64_policy();
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  forbidden.arguments.push_back(
      ArgumentConstraint{0U, ArgumentPredicate::any_bits_set, 0x100U});
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 16U),
      instruction(static_cast<std::uint16_t>(kAlu | kAnd | kSrcK), 0U, 0U,
                  0xFFU),
      instruction(static_cast<std::uint16_t>(kJmp | kJgt | kSrcK), 0U, 1U,
                  4U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result,
                         FindingKind::argument_constraint_violation));
}

void test_x32_checked_is_safe() {
  Policy policy = x86_64_policy();
  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 4U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 3U,
                  seccomp_verify::kAuditArchX86_64),
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJset | kSrcK), 2U, 0U,
                  seccomp_verify::kX32SyscallBit),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(result.safe);
  CHECK(result.complete);
}

void test_default_allow_bypass() {
  Policy policy;
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 60U;
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 1U, 0U,
                  59U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result, FindingKind::forbidden_syscall));
  CHECK(has_finding_kind(result, FindingKind::default_allow));
  bool saw_nr = false;
  for (const auto& finding : result.findings) {
    if (finding.witness.nr == 60) {
      saw_nr = true;
    }
  }
  CHECK(saw_nr);
}

void test_stack_composition() {
  CHECK(seccomp_verify::compose_actions(kAllow, kKillThread) == kKillThread);
  CHECK(seccomp_verify::compose_actions(kTrace, kErrno) == kErrno);
  CHECK(seccomp_verify::compose_actions(kLog, kAllow) == kLog);
  CHECK(seccomp_verify::compose_actions(kKillProcess | 7U,
                                        kKillProcess | 9U) ==
        (kKillProcess | 7U));
  CHECK(seccomp_verify::compose_actions(0x12340000U, kKillThread) ==
        0x12340000U);
  CHECK(seccomp_verify::decode_action(kErrno) == Action::errno_action);

  Policy policy;
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<std::vector<SockFilter>> permissive = {ret()};
  const AnalysisResult weak =
      seccomp_verify::analyze_stack(permissive, policy);
  CHECK(!weak.safe);
  CHECK(has_finding_kind(weak, FindingKind::forbidden_syscall));

  const std::vector<SockFilter> blocks_one = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U,
                  1U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow)};
  const std::vector<std::vector<SockFilter>> stack = {ret(), blocks_one};
  const AnalysisResult composed =
      seccomp_verify::analyze_stack(stack, policy);
  CHECK(composed.safe);

  SeccompData data{};
  data.nr = 1;
  data.arch = seccomp_verify::kAuditArchX86_64;
  std::uint32_t value = 0U;
  CHECK(seccomp_verify::evaluate_stack(stack, data, value));
  CHECK(value == kKillThread);
}

void test_strict_whitelist() {
  Policy policy = x86_64_policy();
  ForbiddenSyscall forbidden;
  forbidden.nr = 59U;
  policy.forbidden_syscalls.push_back(forbidden);

  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 4U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 3U,
                  seccomp_verify::kAuditArchX86_64),
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U,
                  1U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  const AnalysisResult result = seccomp_verify::analyze_filter(
      filter, policy, AnalysisOptions{});
  CHECK(result.safe);
  CHECK(result.complete);
  CHECK(result.findings.empty());
  if (!result.safe) {
    dump_result(result);
  }
}

void test_ret_a_invalid_action() {
  Policy policy;
  policy.reject_x32_syscall_bit = false;
  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kImm), 0U, 0U,
                  0x12340000U),
      instruction(static_cast<std::uint16_t>(kRet | kRetA), 0U, 0U, 0U)};
  const AnalysisResult result = seccomp_verify::analyze_filter(filter, policy);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result, FindingKind::invalid_return_action));
}

void test_path_limit_is_not_reported_safe() {
  const std::vector<SockFilter> filter = {
      instruction(static_cast<std::uint16_t>(kLd | kWord | kAbs), 0U, 0U, 0U),
      instruction(static_cast<std::uint16_t>(kJmp | kJeq | kSrcK), 0U, 1U,
                  1U),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U, kAllow),
      instruction(static_cast<std::uint16_t>(kRet | kSrcK), 0U, 0U,
                  kKillThread)};
  Policy policy = x86_64_policy();
  policy.reject_x32_syscall_bit = false;
  AnalysisOptions options;
  options.max_paths = 1U;
  const AnalysisResult result =
      seccomp_verify::analyze_filter(filter, policy, options);
  CHECK(!result.safe);
  CHECK(!result.complete);
  CHECK(result.path_limit_reached);
}

void test_argument_predicates() {
  Policy policy;
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  forbidden.arguments.push_back(
      ArgumentConstraint{2U, ArgumentPredicate::any_bits_set, 0x4U});
  policy.forbidden_syscalls.push_back(forbidden);
  const AnalysisResult result = seccomp_verify::analyze_filter(ret(), policy);
  CHECK(!result.safe);
  CHECK(has_finding_kind(result,
                         FindingKind::argument_constraint_violation));
}

void test_argument_predicate_variants() {
  Policy policy;
  policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall forbidden;
  forbidden.nr = 1U;
  forbidden.arguments.push_back(
      ArgumentConstraint{0U, ArgumentPredicate::equal,
                         0x1122334455667788ULL});
  forbidden.arguments.push_back(
      ArgumentConstraint{1U, ArgumentPredicate::non_zero, 0U});
  forbidden.arguments.push_back(
      ArgumentConstraint{2U, ArgumentPredicate::bits_clear, 0x10U});
  forbidden.arguments.push_back(
      ArgumentConstraint{3U, ArgumentPredicate::all_bits_set, 0x3U});
  policy.forbidden_syscalls.push_back(forbidden);
  const AnalysisResult result = seccomp_verify::analyze_filter(ret(), policy);
  CHECK(!result.safe);
  bool saw_exact = false;
  for (const auto& finding : result.findings) {
    if (finding.witness.args[0] == 0x1122334455667788ULL) {
      saw_exact = true;
      CHECK(finding.witness.args[1] != 0U);
      CHECK((finding.witness.args[2] & 0x10U) == 0U);
      CHECK((finding.witness.args[3] & 0x3U) == 0x3U);
    }
  }
  CHECK(saw_exact);

  Policy not_equal_policy;
  not_equal_policy.reject_x32_syscall_bit = false;
  ForbiddenSyscall not_equal;
  not_equal.nr = 1U;
  not_equal.arguments.push_back(
      ArgumentConstraint{0U, ArgumentPredicate::not_equal, 0U});
  not_equal_policy.forbidden_syscalls.push_back(not_equal);
  const AnalysisResult not_equal_result =
      seccomp_verify::analyze_filter(ret(), not_equal_policy);
  CHECK(!not_equal_result.safe);
  bool saw_nonzero = false;
  for (const auto& finding : not_equal_result.findings) {
    if (finding.witness.args[0] != 0U) {
      saw_nonzero = true;
    }
  }
  CHECK(saw_nonzero);
}

}  // namespace

int main() {
  test_validation();
  test_raw_parsing();
  test_architecture_confusion();
  test_x32_bypass();
  test_high_half_truncation();
  test_high_half_checked_is_safe();
  test_mask_reserved_bits();
  test_masked_range();
  test_x32_checked_is_safe();
  test_default_allow_bypass();
  test_stack_composition();
  test_strict_whitelist();
  test_ret_a_invalid_action();
  test_path_limit_is_not_reported_safe();
  test_argument_predicates();
  test_argument_predicate_variants();

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all tests passed\n";
  return 0;
}
