#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace seccomp_verify {

constexpr std::size_t kMaxInstructions = 4096;
constexpr std::size_t kScratchWords = 16;
constexpr std::size_t kSeccompDataSize = 64;
constexpr std::uint32_t kX32SyscallBit = 0x40000000U;

constexpr std::uint32_t kAuditArchX86_64 = 0xC000003EU;
constexpr std::uint32_t kAuditArchI386 = 0x40000003U;
constexpr std::uint32_t kAuditArchAarch64 = 0xC00000B7U;
constexpr std::uint32_t kAuditArchArm = 0x40000028U;
constexpr std::uint32_t kAuditArchRiscv64 = 0xC00000F3U;

struct SockFilter {
  std::uint16_t code;
  std::uint8_t jt;
  std::uint8_t jf;
  std::uint32_t k;
};

struct SeccompData {
  std::int32_t nr;
  std::uint32_t arch;
  std::uint64_t instruction_pointer;
  std::array<std::uint64_t, 6> args;
};

static_assert(sizeof(SockFilter) == 8, "sock_filter wire layout must be 8 bytes");
static_assert(offsetof(SockFilter, code) == 0, "sock_filter.code offset");
static_assert(offsetof(SockFilter, jt) == 2, "sock_filter.jt offset");
static_assert(offsetof(SockFilter, jf) == 3, "sock_filter.jf offset");
static_assert(offsetof(SockFilter, k) == 4, "sock_filter.k offset");
static_assert(sizeof(SeccompData) == 64,
              "seccomp_data layout must match the Linux 64-byte ABI");
static_assert(offsetof(SeccompData, nr) == 0, "seccomp_data.nr offset");
static_assert(offsetof(SeccompData, arch) == 4, "seccomp_data.arch offset");
static_assert(offsetof(SeccompData, instruction_pointer) == 8,
              "seccomp_data.instruction_pointer offset");
static_assert(offsetof(SeccompData, args) == 16, "seccomp_data.args offset");

enum class ValidationErrorCode {
  none,
  input_size,
  too_many_instructions,
  invalid_opcode,
  jump_out_of_bounds,
  backward_jump,
  division_by_zero,
  invalid_scratch_index,
  uninitialized_scratch,
  invalid_absolute_offset,
  unaligned_absolute_offset,
  invalid_return_action,
  missing_return,
};

struct ValidationError {
  ValidationErrorCode code = ValidationErrorCode::none;
  std::size_t pc = 0;
  std::string message;
};

struct ValidationResult {
  std::vector<ValidationError> errors;

  [[nodiscard]] bool ok() const noexcept { return errors.empty(); }
};

struct ValidationOptions {
  std::size_t max_instructions = kMaxInstructions;
};

[[nodiscard]] bool parse_filter_bytes(const std::uint8_t* bytes,
                                      std::size_t size,
                                      std::vector<SockFilter>& out,
                                      ValidationError* error = nullptr);

[[nodiscard]] ValidationResult validate_filter(
    const std::vector<SockFilter>& filter,
    const ValidationOptions& options = ValidationOptions{});

[[nodiscard]] ValidationResult validate_filter_bytes(
    const std::uint8_t* bytes,
    std::size_t size,
    const ValidationOptions& options = ValidationOptions{});

enum class Action {
  kill_process,
  kill_thread,
  trap,
  errno_action,
  user_notif,
  trace,
  log,
  allow,
  unknown,
};

[[nodiscard]] Action decode_action(std::uint32_t return_value) noexcept;
[[nodiscard]] bool is_valid_return_value(std::uint32_t return_value) noexcept;
[[nodiscard]] bool is_allow(std::uint32_t return_value) noexcept;
[[nodiscard]] const char* action_name(Action action) noexcept;
[[nodiscard]] std::uint32_t compose_actions(std::uint32_t current,
                                            std::uint32_t candidate) noexcept;

enum class ArgumentPredicate {
  equal,
  not_equal,
  any_bits_set,
  all_bits_set,
  bits_clear,
  non_zero,
  high32_non_zero,
};

struct ArgumentConstraint {
  std::uint8_t index = 0;
  ArgumentPredicate predicate = ArgumentPredicate::any_bits_set;
  std::uint64_t value = 0;
};

struct ForbiddenSyscall {
  std::uint32_t nr = 0;
  std::vector<ArgumentConstraint> arguments;
};

struct Policy {
  std::vector<std::uint32_t> allowed_architectures;
  std::vector<ForbiddenSyscall> forbidden_syscalls;
  bool reject_x32_syscall_bit = true;
};

struct Witness {
  std::uint32_t arch = 0;
  std::int32_t nr = 0;
  std::uint64_t instruction_pointer = 0;
  std::array<std::uint64_t, 6> args{};
};

enum class FindingKind {
  architecture_confusion,
  x32_bypass,
  forbidden_syscall,
  argument_constraint_violation,
  default_allow,
  invalid_return_action,
  analysis_incomplete,
};

struct Finding {
  std::vector<FindingKind> kinds;
  Witness witness;
  std::uint32_t return_value = 0;
  std::size_t return_pc = 0;
  std::size_t filter_index = 0;
  std::vector<std::size_t> path;
  std::string explanation;
};

struct AnalysisOptions {
  std::size_t max_paths = 262144;
  std::size_t max_findings = 128;
};

struct AnalysisResult {
  ValidationResult validation;
  bool safe = true;
  bool complete = true;
  bool path_limit_reached = false;
  std::vector<Finding> findings;
  std::string summary;
};

[[nodiscard]] AnalysisResult analyze_filter(
    const std::vector<SockFilter>& filter,
    const Policy& policy,
    const AnalysisOptions& options = AnalysisOptions{});

[[nodiscard]] AnalysisResult analyze_filter_bytes(
    const std::uint8_t* bytes,
    std::size_t size,
    const Policy& policy,
    const AnalysisOptions& options = AnalysisOptions{});

[[nodiscard]] AnalysisResult analyze_stack(
    const std::vector<std::vector<SockFilter>>& filters,
    const Policy& policy,
    const AnalysisOptions& options = AnalysisOptions{});

[[nodiscard]] bool evaluate_filter(const std::vector<SockFilter>& filter,
                                   const SeccompData& data,
                                   std::uint32_t& return_value,
                                   std::size_t* steps = nullptr);

[[nodiscard]] bool evaluate_stack(const std::vector<std::vector<SockFilter>>& filters,
                                  const SeccompData& data,
                                  std::uint32_t& return_value) noexcept;

}  // namespace seccomp_verify
