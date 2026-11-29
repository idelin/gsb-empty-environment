#ifndef SECCOMP_VERIFIER_HPP
#define SECCOMP_VERIFIER_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace seccomp_verifier {

constexpr std::size_t kMaxFilterInstructions = 4096U;
constexpr std::size_t kSeccompDataSize = 64U;
constexpr std::size_t kMemorySlots = 16U;

constexpr std::uint32_t kAuditArchX86_64 = 0xC000003EU;
constexpr std::uint32_t kAuditArchI386 = 0x40000003U;
constexpr std::uint32_t kX32SyscallBit = 0x40000000U;

constexpr std::uint32_t kRetKillProcess = 0x80000000U;
constexpr std::uint32_t kRetKillThread = 0x00000000U;
constexpr std::uint32_t kRetTrap = 0x00030000U;
constexpr std::uint32_t kRetErrno = 0x00050000U;
constexpr std::uint32_t kRetUserNotif = 0x7FC00000U;
constexpr std::uint32_t kRetTrace = 0x7FF00000U;
constexpr std::uint32_t kRetLog = 0x7FFC0000U;
constexpr std::uint32_t kRetAllow = 0x7FFF0000U;
constexpr std::uint32_t kRetActionMask = 0xFFFF0000U;

struct SockFilter {
    std::uint16_t code = 0U;
    std::uint8_t jt = 0U;
    std::uint8_t jf = 0U;
    std::uint32_t k = 0U;
};

using FilterProgram = std::vector<SockFilter>;

struct SeccompData {
    std::uint32_t nr = 0U;
    std::uint32_t arch = 0U;
    std::uint64_t instruction_pointer = 0U;
    std::array<std::uint64_t, 6U> args{};
};

struct FilterDecodeResult {
    FilterProgram instructions;
    std::vector<std::string> errors;

    bool ok() const noexcept { return errors.empty(); }
};

FilterDecodeResult decode_filter(const std::uint8_t* bytes, std::size_t size);
FilterDecodeResult decode_filter(const std::vector<std::uint8_t>& bytes);
std::vector<std::uint8_t> encode_filter(const FilterProgram& program);

enum class DiagnosticCode {
    EmptyFilter,
    TooManyInstructions,
    TruncatedEncoding,
    IllegalInstruction,
    IndirectLoad,
    InvalidField,
    UnalignedLoad,
    OutOfBoundsLoad,
    InvalidMemorySlot,
    DivisionByZero,
    InvalidShift,
    InvalidBranchTarget,
    FallsOffEnd,
    ReadUninitializedA,
    ReadUninitializedX,
    ReadUninitializedMemory,
    InvalidReturnAction,
    AnalysisIncomplete
};

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::IllegalInstruction;
    std::size_t pc = 0U;
    std::string message;
};

enum class BypassType {
    ArchitectureMismatch,
    X32Abi,
    ArgumentTruncation,
    DangerousSyscallAllowed,
    UnprotectedTrace,
    UnprotectedUserNotification
};

struct Counterexample {
    std::uint32_t arch = 0U;
    std::uint32_t nr = 0U;
    std::uint64_t instruction_pointer = 0U;
    std::array<std::uint64_t, 6U> args{};
    std::uint32_t result = 0U;
};

struct Bypass {
    BypassType type = BypassType::ArchitectureMismatch;
    std::size_t pc = 0U;
    std::string syscall_name;
    std::string detail;
    Counterexample input;
};

struct DangerousSyscall {
    std::string name;
    std::uint32_t x86_64_nr = 0U;
    std::uint32_t i386_nr = 0U;
};

std::vector<DangerousSyscall> default_dangerous_syscalls();

struct VerificationOptions {
    bool check_architecture = true;
    bool check_x32_abi = true;
    bool check_argument_truncation = true;
    bool check_dangerous_syscalls = true;
    bool check_trace_notify = true;
    bool reject_unknown_return_actions = true;
    std::size_t max_symbolic_paths = 200000U;
    std::vector<DangerousSyscall> dangerous_syscalls = default_dangerous_syscalls();
};

struct VerificationResult {
    std::vector<Diagnostic> diagnostics;
    std::vector<Bypass> bypasses;
    bool structurally_valid = true;
    bool analysis_complete = true;

    bool ok() const noexcept {
        return structurally_valid && analysis_complete && diagnostics.empty() &&
               bypasses.empty();
    }
};

VerificationResult verify(const FilterProgram& program,
                          const VerificationOptions& options = {});
VerificationResult verify(const std::uint8_t* bytes, std::size_t size,
                          const VerificationOptions& options = {});
VerificationResult verify(const std::vector<std::uint8_t>& bytes,
                          const VerificationOptions& options = {});

SeccompData make_seccomp_data(std::uint32_t nr, std::uint32_t arch,
                              const std::array<std::uint64_t, 6U>& args,
                              std::uint64_t instruction_pointer = 0U);
std::array<std::uint32_t, 16U> seccomp_data_words(const SeccompData& data);

std::uint32_t execute_filter(const FilterProgram& program,
                             const SeccompData& data, bool* ok = nullptr);
std::uint32_t execute_stack(
    const std::vector<FilterProgram>& filters, const SeccompData& data,
    bool* ok = nullptr);

std::uint32_t merge_return_values(const std::vector<std::uint32_t>& results);
std::uint32_t action_from_return(std::uint32_t return_value);
bool is_known_action(std::uint32_t return_value);
int action_priority(std::uint32_t return_value);

const char* action_name(std::uint32_t return_value);
const char* bypass_type_name(BypassType type);
const char* diagnostic_code_name(DiagnosticCode code);

}  // namespace seccomp_verifier

#endif
