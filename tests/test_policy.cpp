#include "test_common.h"

using namespace ag_test;
using namespace audit_guard;

namespace {

// 合法基线规则集：合规 AUDIT_ARCH、有效位图、DIR/FILTERKEY 切片、
// 无冲突 EXIT/EXCLUDE 规则，且覆盖全部强制目标与特权路径。
std::vector<uint8_t> legal_baseline_blob() {
  std::vector<uint8_t> blob;

  auto add = [&blob](std::vector<uint8_t> record) {
    blob = concat(std::move(blob), record);
  };

  // x86_64 高危系统调用强制 ALWAYS
  add(RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_EXECVE)
          .syscall(X64_INIT_MODULE)
          .syscall(X64_PTRACE)
          .syscall(X64_BPF)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "priv-x64", true)
          .build());

  // aarch64 高危系统调用强制 ALWAYS
  add(RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(ARM64_EXECVE)
          .syscall(ARM64_BPF)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_AARCH64)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "priv-arm64", true)
          .build());

  // 特权路径监控
  add(RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .string_field(AUDIT_DIR, AUDIT_EQUAL, "/etc/audit", true)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "audit-dir", true)
          .build());
  add(RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .string_field(AUDIT_WATCH, AUDIT_EQUAL, "/sbin/modprobe", true)
          .build());

  // 带范围约束的 NEVER：仅豁免非 root 用户的普通 read，不触碰强制目标
  add(RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_NEVER)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .numeric_field(AUDIT_UID, AUDIT_GREATER_THAN_OR_EQUAL, 1000U)
          .build());

  // 合法 EXCLUDE：屏蔽的事件类型不在强制保留清单
  add(RuleBuilder(AUDIT_FILTER_EXCLUDE, AUDIT_NEVER)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_EQUAL, AUDIT_USER_START)
          .build());

  return blob;
}

} // namespace

TEST_CASE("legal_baseline_rule_set_passes_everything") {
  std::vector<uint8_t> blob = legal_baseline_blob();
  Baseline baseline = sample_baseline();
  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  for (const Violation& v : result.violations) {
    std::fprintf(stderr, "unexpected violation: %s\n",
                 to_string(v.code));
  }
  AG_CHECK(result.ok());
  AG_CHECK_EQ(result.rules.size(), 6u);
}

TEST_CASE("leading_never_shadows_execve_always") {
  Baseline baseline;
  baseline.mandatory_syscalls = {
      {AUDIT_ARCH_X86_64, X64_EXECVE}};

  std::vector<uint8_t> blob;
  blob = concat(
      blob,
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_NEVER)
          .syscall(X64_EXECVE)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .build());
  blob = concat(
      blob,
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_EXECVE)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "execve", true)
          .build());

  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  AG_CHECK(has_code(result, ViolationCode::NEVER_RULE_SHADOWS_ALWAYS));
}

TEST_CASE("scoped_never_does_not_shadow_other_uids") {
  Baseline baseline;
  baseline.mandatory_syscalls = {
      {AUDIT_ARCH_X86_64, X64_EXECVE}};

  std::vector<uint8_t> blob;
  blob = concat(
      blob,
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_NEVER)
          .syscall(X64_EXECVE)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .numeric_field(AUDIT_UID, AUDIT_EQUAL, 1000U)
          .build());
  blob = concat(
      blob,
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_EXECVE)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .build());

  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  AG_CHECK(!has_code(result, ViolationCode::NEVER_RULE_SHADOWS_ALWAYS));
  AG_CHECK(result.ok());
}

TEST_CASE("exclude_dropping_mandatory_execve_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXCLUDE, AUDIT_NEVER)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_EQUAL, AUDIT_EXECVE)
          .build();
  Baseline baseline = sample_baseline();
  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  AG_CHECK(has_code(result, ViolationCode::MANDATORY_EVENT_EXCLUDED));
}

TEST_CASE("exclude_bitmask_dropping_mandatory_event_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXCLUDE, AUDIT_NEVER)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_BIT_MASK, AUDIT_SYSCALL)
          .build();
  Baseline baseline = sample_baseline();
  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  AG_CHECK(has_code(result, ViolationCode::MANDATORY_EVENT_EXCLUDED));
}

TEST_CASE("uncovered_mandatory_syscall_is_reported") {
  // 只覆盖 aarch64 execve，基线中的 x86_64 目标全部成为盲区
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(ARM64_EXECVE)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_AARCH64)
          .build();
  Baseline baseline = sample_baseline();
  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  AG_CHECK(has_code(result, ViolationCode::BASELINE_SYSCALL_UNCOVERED));
}

TEST_CASE("root_exemption_never_rule_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_NEVER)
          .syscall(X64_BPF)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .numeric_field(AUDIT_UID, AUDIT_EQUAL, 0U)
          .build();
  Baseline baseline = sample_baseline();
  ValidationResult result =
      validate_rule_blob(blob.data(), blob.size(), baseline);
  AG_CHECK(has_code(result, ViolationCode::ROOT_EXEMPTION_FORBIDDEN));
}

TEST_CASE("missing_mandatory_path_is_reported") {
  Baseline baseline = sample_baseline();
  ValidationResult result = validate_rule_blob(nullptr, 0, baseline);
  AG_CHECK(has_code(result, ViolationCode::BASELINE_SYSCALL_UNCOVERED));
}
