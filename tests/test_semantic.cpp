#include "test_common.h"

using namespace ag_test;
using namespace audit_guard;

TEST_CASE("exit_syscall_rule_without_arch_is_bypass") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_EXECVE)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "no-arch", true)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::MISSING_ARCH_FILTER_BYPASS));
}

TEST_CASE("watch_rule_without_syscall_does_not_require_arch") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .string_field(AUDIT_WATCH, AUDIT_EQUAL, "/etc/passwd", true)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(!has_code(result, ViolationCode::MISSING_ARCH_FILTER_BYPASS));
}

TEST_CASE("invalid_operator_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, 99U, AUDIT_ARCH_X86_64)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::INVALID_OPERATOR));
}

TEST_CASE("string_field_rejects_non_equality_operators") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_FILTERKEY, AUDIT_GREATER_THAN, "k", true)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::STRING_OPERATOR_MISMATCH));
}

TEST_CASE("exclude_table_rejects_exit_only_watch_field") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXCLUDE, AUDIT_NEVER)
          .string_field(AUDIT_WATCH, AUDIT_EQUAL, "/etc/shadow", true)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER));
}

TEST_CASE("exclude_table_rejects_syscall_bitmap") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXCLUDE, AUDIT_NEVER)
          .syscall(X64_EXECVE)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_EQUAL, AUDIT_EXECVE)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER));
}

TEST_CASE("duplicate_and_conflicting_fields_are_rejected") {
  std::vector<uint8_t> duplicate =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .build();
  ValidationResult dup_result = validate_rule_blob(
      duplicate.data(), duplicate.size(), Baseline{});
  AG_CHECK(has_code(dup_result, ViolationCode::FIELD_DUPLICATE));
  AG_CHECK(has_code(dup_result, ViolationCode::FIELD_CONFLICT));

  std::vector<uint8_t> conflict =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_UID, AUDIT_EQUAL, 1000U)
          .numeric_field(AUDIT_UID, AUDIT_NOT_EQUAL, 0U)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .build();
  ValidationResult conflict_result = validate_rule_blob(
      conflict.data(), conflict.size(), Baseline{});
  AG_CHECK(has_code(conflict_result, ViolationCode::FIELD_CONFLICT));
  AG_CHECK(!has_code(conflict_result, ViolationCode::FIELD_DUPLICATE));
}

TEST_CASE("unknown_field_id_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .numeric_field(4242U, AUDIT_EQUAL, 1U)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::INVALID_FIELD));
}

TEST_CASE("msgtype_outside_user_exclude_tables_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_TASK, AUDIT_ALWAYS)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_EQUAL, AUDIT_SYSCALL)
          .build();
  ValidationResult result = validate_rule_blob(
      blob.data(), blob.size(), Baseline{});
  AG_CHECK(has_code(result, ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER));
}
