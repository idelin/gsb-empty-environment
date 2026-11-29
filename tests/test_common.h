#ifndef AUDIT_GUARD_TEST_COMMON_H
#define AUDIT_GUARD_TEST_COMMON_H

#include "audit_guard/audit_guard.h"
#include "rule_builder.h"
#include "test_framework.h"

#include <algorithm>
#include <stdexcept>

namespace ag_test {

// x86_64 系统调用号
constexpr uint32_t X64_READ = 0;
constexpr uint32_t X64_EXECVE = 59;
constexpr uint32_t X64_PTRACE = 101;
constexpr uint32_t X64_INIT_MODULE = 175;
constexpr uint32_t X64_BPF = 321;

// aarch64 系统调用号
constexpr uint32_t ARM64_EXECVE = 221;
constexpr uint32_t ARM64_BPF = 280;

inline bool has_code(const audit_guard::ValidationResult& result,
                     audit_guard::ViolationCode code) {
  return std::any_of(result.violations.begin(), result.violations.end(),
                     [code](const audit_guard::Violation& v) {
                       return v.code == code;
                     });
}

inline std::size_t count_code(const audit_guard::ValidationResult& result,
                              audit_guard::ViolationCode code) {
  return static_cast<std::size_t>(
      std::count_if(result.violations.begin(), result.violations.end(),
                    [code](const audit_guard::Violation& v) {
                      return v.code == code;
                    }));
}

inline audit_guard::Baseline sample_baseline() {
  audit_guard::Baseline baseline;
  baseline.mandatory_syscalls = {
      {audit_guard::AUDIT_ARCH_X86_64, X64_EXECVE},
      {audit_guard::AUDIT_ARCH_X86_64, X64_INIT_MODULE},
      {audit_guard::AUDIT_ARCH_X86_64, X64_PTRACE},
      {audit_guard::AUDIT_ARCH_X86_64, X64_BPF},
      {audit_guard::AUDIT_ARCH_AARCH64, ARM64_EXECVE},
      {audit_guard::AUDIT_ARCH_AARCH64, ARM64_BPF},
  };
  baseline.mandatory_event_types = {
      audit_guard::AUDIT_SYSCALL, audit_guard::AUDIT_EXECVE,
      audit_guard::AUDIT_USER_AUTH};
  baseline.mandatory_paths = {"/etc/audit", "/sbin/modprobe"};
  baseline.forbid_root_exemption = true;
  return baseline;
}

} // namespace ag_test

#endif // AUDIT_GUARD_TEST_COMMON_H
