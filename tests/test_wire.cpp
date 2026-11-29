#include "test_common.h"

using namespace ag_test;
using namespace audit_guard;

namespace {

std::vector<uint8_t> valid_exit_rule() {
  return RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
      .syscall(X64_EXECVE)
      .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
      .string_field(AUDIT_DIR, AUDIT_EQUAL, "/etc/audit", true)
      .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "execve-watch", true)
      .build();
}

} // namespace

TEST_CASE("valid_single_exit_rule_passes_wire_checks") {
  std::vector<uint8_t> blob = valid_exit_rule();
  ValidationResult result =
      parse_rules(blob.data(), blob.size());
  AG_CHECK(result.ok());
  AG_CHECK_EQ(result.rules.size(), 1u);
  AG_CHECK_EQ(result.rules[0].fields.size(), 3u);
  AG_CHECK(result.rules[0].has_syscall());
  AG_CHECK(result.rules[0].has_field(AUDIT_ARCH));
  AG_CHECK_EQ(result.rules[0].syscall_numbers().size(), 1u);
  AG_CHECK_EQ(result.rules[0].syscall_numbers()[0], X64_EXECVE);
}

TEST_CASE("record_size_is_exactly_1040_plus_buflen") {
  std::vector<uint8_t> blob = valid_exit_rule();
  // DIR "/etc/audit\0" 11 字节 + FILTERKEY "execve-watch\0" 13 字节
  AG_CHECK_EQ(blob.size(), AUDIT_RULE_HEADER_SIZE + 11u + 13u);
  ValidationResult parsed = parse_rules(blob.data(), blob.size());
  AG_CHECK_EQ(parsed.rules.size(), 1u);
}

TEST_CASE("truncated_header_is_rejected") {
  std::vector<uint8_t> blob = valid_exit_rule();
  blob.resize(500);
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(!result.ok());
  AG_CHECK(has_code(result, ViolationCode::TRUNCATED_RECORD));
}

TEST_CASE("declared_buflen_beyond_buffer_is_rejected") {
  std::vector<uint8_t> blob = valid_exit_rule();
  blob.resize(blob.size() - 4); // 实际缓冲短于 1040 + buflen
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::BUFFER_TOO_SHORT));
}

TEST_CASE("hidden_trailing_bytes_are_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, "k", true)
          .append_hidden_bytes({0xAA, 0xBB, 0xCC})
          .build();
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::HIDDEN_TRAILING_BYTES));
}

TEST_CASE("string_slice_overrun_is_rejected") {
  // 仅放入 3 字节切片，却声明长度 10，制造累加消费越界
  RuleBuilder builder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS);
  builder.syscall(X64_READ)
      .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
      .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL,
                    std::vector<uint8_t>{'a', 'b', 'c'});
  std::vector<uint8_t> blob = builder.build();
  // ARCH 占用槽位 0，字符串字段位于槽位 1：篡改 values[1] 为 10
  blob[524 + 4] = 10U;
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::STRING_OVERRUN));
}

TEST_CASE("embedded_nul_is_rejected") {
  std::vector<uint8_t> slice = {'a', 'b', '\0', 'c', 0};
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL, slice)
          .build();
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::EMBEDDED_NUL));
}

TEST_CASE("zero_length_string_field_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_FILTERKEY, AUDIT_EQUAL,
                        std::vector<uint8_t>{})
          .build();
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::ZERO_LENGTH_STRING));
}

TEST_CASE("relative_path_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_DIR, AUDIT_EQUAL, "etc/audit", true)
          .build();
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::PATH_NOT_ABSOLUTE));
}

TEST_CASE("path_traversal_is_rejected") {
  std::vector<uint8_t> blob =
      RuleBuilder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS)
          .syscall(X64_READ)
          .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64)
          .string_field(AUDIT_DIR, AUDIT_EQUAL,
                        "/etc/../var/lib/audit", true)
          .build();
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::PATH_TRAVERSAL));
}

TEST_CASE("unused_slots_must_be_zero") {
  RuleBuilder builder(AUDIT_FILTER_EXIT, AUDIT_ALWAYS);
  builder.syscall(X64_READ)
      .numeric_field(AUDIT_ARCH, AUDIT_EQUAL, AUDIT_ARCH_X86_64);
  std::vector<uint8_t> blob = builder.build();
  // 在未使用槽位 7 写入残留数据
  blob[268 + 7 * 4] = AUDIT_UID;
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::NONZERO_UNUSED_SLOT));
}

TEST_CASE("field_count_above_64_is_rejected") {
  std::vector<uint8_t> blob = valid_exit_rule();
  blob[8] = 65U;
  blob[9] = 0U;
  blob[10] = 0U;
  blob[11] = 0U;
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::INVALID_FIELD_COUNT));
}

TEST_CASE("invalid_filter_and_action_are_rejected") {
  std::vector<uint8_t> bad_filter =
      RuleBuilder(99U, AUDIT_ALWAYS)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_EQUAL, AUDIT_SYSCALL)
          .build();
  ValidationResult filter_result =
      parse_rules(bad_filter.data(), bad_filter.size());
  AG_CHECK(has_code(filter_result, ViolationCode::INVALID_FILTER));

  std::vector<uint8_t> bad_action =
      RuleBuilder(AUDIT_FILTER_USER, 7U)
          .numeric_field(AUDIT_MSGTYPE, AUDIT_EQUAL, AUDIT_SYSCALL)
          .build();
  ValidationResult action_result =
      parse_rules(bad_action.data(), bad_action.size());
  AG_CHECK(has_code(action_result, ViolationCode::INVALID_ACTION));
}

TEST_CASE("trailing_bytes_after_records_are_rejected") {
  std::vector<uint8_t> blob = concat(valid_exit_rule(), {1U, 2U, 3U});
  ValidationResult result = parse_rules(blob.data(), blob.size());
  AG_CHECK(has_code(result, ViolationCode::TRAILING_BYTES));
}
