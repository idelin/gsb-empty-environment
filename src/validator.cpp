#include "audit_guard_internal.h"

namespace audit_guard {

ValidationResult validate_rule_blob(const uint8_t* data, std::size_t size,
                                    const Baseline& baseline) {
  ValidationResult result = parse_rules(data, size);

  bool fatal_framing = false;
  for (const Violation& violation : result.violations) {
    if (violation.code == ViolationCode::TRUNCATED_RECORD ||
        violation.code == ViolationCode::BUFFER_TOO_SHORT ||
        violation.code == ViolationCode::TRAILING_BYTES) {
      fatal_framing = true;
      break;
    }
  }

  run_semantic_checks(result.rules, result.violations);
  if (!fatal_framing) {
    run_policy_analysis(result.rules, baseline, result.violations);
  }

  return result;
}

} // namespace audit_guard
