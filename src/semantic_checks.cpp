#include "audit_guard_internal.h"

#include <set>
#include <tuple>

namespace audit_guard {

namespace {

bool is_legal_operator(uint32_t op) noexcept {
  switch (op) {
  case AUDIT_EQUAL:
  case AUDIT_NOT_EQUAL:
  case AUDIT_GREATER_THAN:
  case AUDIT_LESS_THAN:
  case AUDIT_GREATER_THAN_OR_EQUAL:
  case AUDIT_LESS_THAN_OR_EQUAL:
  case AUDIT_BIT_MASK:
  case AUDIT_BIT_TEST:
    return true;
  default:
    return false;
  }
}

bool is_path_field_id(uint32_t field) noexcept {
  return field == AUDIT_WATCH || field == AUDIT_DIR || field == AUDIT_EXE;
}

using FieldKey = std::tuple<uint32_t, uint32_t, uint32_t>;

} // namespace

void run_semantic_checks(const std::vector<Rule>& rules,
                         std::vector<Violation>& violations) {
  for (std::size_t r = 0; r < rules.size(); ++r) {
    const Rule& rule = rules[r];
    auto add = [&](ViolationCode code, const std::string& detail) {
      violations.push_back(Violation{code, r, detail});
    };

    std::set<uint32_t> seen_fields;
    std::set<FieldKey> seen_keys;

    for (std::size_t i = 0; i < rule.fields.size(); ++i) {
      const FieldCondition& cond = rule.fields[i];

      if (!is_legal_operator(cond.op)) {
        add(ViolationCode::INVALID_OPERATOR,
            "slot " + std::to_string(i) + " operator=" +
                std::to_string(cond.op) + " is not a legal compare mask");
      }

      if (cond.is_string && cond.op != AUDIT_EQUAL &&
          cond.op != AUDIT_NOT_EQUAL) {
        add(ViolationCode::STRING_OPERATOR_MISMATCH,
            "slot " + std::to_string(i) +
                " string field only supports EQUAL/NOT_EQUAL");
      }

      // 字段与过滤表的兼容性
      if (rule.flags == AUDIT_FILTER_EXCLUDE) {
        if (cond.field != AUDIT_MSGTYPE) {
          add(ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER,
              "EXCLUDE table only accepts AUDIT_MSGTYPE, field=" +
                  std::to_string(cond.field) + " at slot " +
                  std::to_string(i));
        }
      } else if (cond.field == AUDIT_MSGTYPE) {
        if (rule.flags != AUDIT_FILTER_USER &&
            rule.flags != AUDIT_FILTER_EXCLUDE) {
          add(ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER,
              "AUDIT_MSGTYPE is only valid in USER/EXCLUDE tables, slot " +
                  std::to_string(i));
        }
      }

      if (is_path_field_id(cond.field) &&
          rule.flags != AUDIT_FILTER_EXIT) {
        add(ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER,
            "field=" + std::to_string(cond.field) +
                " is restricted to the EXIT table, slot " +
                std::to_string(i));
      }

      FieldKey key{cond.field, cond.op, cond.value};
      if (!seen_keys.insert(key).second) {
        add(ViolationCode::FIELD_DUPLICATE,
            "identical (field,op,value) repeated at slot " +
                std::to_string(i));
      }
      if (!seen_fields.insert(cond.field).second) {
        add(ViolationCode::FIELD_CONFLICT,
            "mutually exclusive field=" + std::to_string(cond.field) +
                " repeated at slot " + std::to_string(i));
      }
    }

    // EXCLUDE 表不得携带系统调用位图
    if (rule.flags == AUDIT_FILTER_EXCLUDE && rule.has_syscall()) {
      add(ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER,
          "EXCLUDE table rules must not select syscalls via mask[]");
    }

    // 防御性：位图只可能落在 mask[64] 的 2048 位内
    for (uint32_t word = 0; word < AUDIT_SYSCALL_CLASSES; ++word) {
      if ((word + 1U) * 32U > AUDIT_BITMAP_BITS && rule.mask[word] != 0U) {
        add(ViolationCode::BITMAP_OUT_OF_RANGE,
            "mask word " + std::to_string(word) +
                " exceeds the 2048 syscall bitmap");
      }
    }

    // EXIT 表命中具体系统调用时强制 AUDIT_ARCH，阻断 32 位 ABI 号混淆
    if (rule.flags == AUDIT_FILTER_EXIT && rule.has_syscall() &&
        !rule.has_field(AUDIT_ARCH)) {
      add(ViolationCode::MISSING_ARCH_FILTER_BYPASS,
          "EXIT rule selecting syscalls lacks AUDIT_ARCH; 32-bit compat "
          "ABI numbers can shadow the mandatory audit");
    }
  }
}

} // namespace audit_guard
