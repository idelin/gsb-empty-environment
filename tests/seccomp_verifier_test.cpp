#include "seccomp_verifier.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using seccomp_verifier::Bypass;
using seccomp_verifier::BypassType;
using seccomp_verifier::DiagnosticCode;
using seccomp_verifier::FilterProgram;
using seccomp_verifier::SockFilter;
using seccomp_verifier::VerificationOptions;
using seccomp_verifier::VerificationResult;

constexpr std::uint16_t kLdAbs = 0x20U;
constexpr std::uint16_t kJeqK = 0x15U;
constexpr std::uint16_t kJsetK = 0x45U;
constexpr std::uint16_t kRetK = 0x06U;
constexpr std::uint16_t kRetA = 0x16U;
constexpr std::uint16_t kLdImm = 0x00U;
constexpr std::uint16_t kAluDivK = 0x34U;
constexpr std::uint16_t kAluModK = 0x94U;
constexpr std::uint16_t kAluLshK = 0x64U;
constexpr std::uint16_t kAluRshK = 0x74U;
constexpr std::uint16_t kSt = 0x02U;
constexpr std::uint16_t kLdMem = 0x60U;

int g_failures = 0;

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            std::cerr << __FILE__ << ":" << __LINE__                        \
                      << ": check failed: " #condition << "\n";             \
            ++g_failures;                                                   \
        }                                                                   \
    } while (false)

const Bypass* find_bypass(const VerificationResult& result,
                          BypassType type) {
    for (const Bypass& bypass : result.bypasses) {
        if (bypass.type == type) {
            return &bypass;
        }
    }
    return nullptr;
}

bool has_diagnostic(const VerificationResult& result, DiagnosticCode code) {
    for (const auto& diagnostic : result.diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

FilterProgram strict_filter() {
    return {
        {kLdAbs, 0U, 0U, 4U},
        {kJeqK, 0U, 14U, seccomp_verifier::kAuditArchX86_64},
        {kLdAbs, 0U, 0U, 0U},
        {kJsetK, 12U, 0U, seccomp_verifier::kX32SyscallBit},
        {kJeqK, 11U, 0U, 101U},
        {kJeqK, 10U, 0U, 321U},
        {kJeqK, 9U, 0U, 425U},
        {kJeqK, 8U, 0U, 304U},
        {kJeqK, 7U, 0U, 322U},
        {kJeqK, 1U, 7U, 1U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
        {kLdAbs, 0U, 0U, 32U},
        {kJeqK, 0U, 3U, 0x11223344U},
        {kLdAbs, 0U, 0U, 36U},
        {kJeqK, 0U, 1U, 0x55667788U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
    };
}

void test_strict_filter_passes() {
    const VerificationResult result = seccomp_verifier::verify(strict_filter());
    CHECK(result.ok());
    CHECK(result.diagnostics.empty());
    CHECK(result.bypasses.empty());
}

void test_i386_and_x32_bypasses() {
    const FilterProgram filter = {
        {kLdAbs, 0U, 0U, 0U},
        {kJeqK, 1U, 0U, 101U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    VerificationOptions options;
    options.dangerous_syscalls = {{"ptrace", 101U, 26U}};
    options.check_argument_truncation = false;
    const VerificationResult result =
        seccomp_verifier::verify(filter, options);

    const Bypass* arch =
        find_bypass(result, BypassType::ArchitectureMismatch);
    CHECK(arch != nullptr);
    if (arch != nullptr) {
        CHECK(arch->input.arch == seccomp_verifier::kAuditArchI386);
        CHECK(arch->input.nr == 26U);
        CHECK(seccomp_verifier::action_from_return(arch->input.result) ==
              seccomp_verifier::kRetAllow);
    }

    const Bypass* x32 = find_bypass(result, BypassType::X32Abi);
    CHECK(x32 != nullptr);
    if (x32 != nullptr) {
        CHECK(x32->input.arch == seccomp_verifier::kAuditArchX86_64);
        CHECK(x32->input.nr ==
              (101U | seccomp_verifier::kX32SyscallBit));
        CHECK(seccomp_verifier::action_from_return(x32->input.result) ==
              seccomp_verifier::kRetAllow);
    }
}

void test_argument_truncation_bypass() {
    const FilterProgram filter = {
        {kLdAbs, 0U, 0U, 0U},
        {kJeqK, 1U, 0U, 0U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
        {kLdAbs, 0U, 0U, 32U},
        {kJeqK, 1U, 0U, 0U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
    };
    VerificationOptions options;
    options.dangerous_syscalls.clear();
    options.check_trace_notify = false;
    const VerificationResult result =
        seccomp_verifier::verify(filter, options);

    const Bypass* truncation =
        find_bypass(result, BypassType::ArgumentTruncation);
    CHECK(truncation != nullptr);
    if (truncation != nullptr) {
        CHECK((truncation->input.args[2] >> 32U) == 0xFFFFFFFFU);
        CHECK((truncation->input.args[2] & 0xFFFFFFFFU) == 0U);
        CHECK(seccomp_verifier::action_from_return(
                  truncation->input.result) ==
              seccomp_verifier::kRetAllow);
    }
}

void test_dangerous_and_trace_findings() {
    const FilterProgram allow_all = {
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
    };
    const VerificationResult dangerous_result =
        seccomp_verifier::verify(allow_all);
    CHECK(!dangerous_result.ok());
    CHECK(find_bypass(dangerous_result,
                      BypassType::DangerousSyscallAllowed) != nullptr);

    const FilterProgram trace = {
        {kRetK, 0U, 0U, seccomp_verifier::kRetTrace | 9U},
    };
    const VerificationResult trace_result =
        seccomp_verifier::verify(trace);
    const Bypass* trace_bypass =
        find_bypass(trace_result, BypassType::UnprotectedTrace);
    CHECK(trace_bypass != nullptr);
    if (trace_bypass != nullptr) {
        CHECK(seccomp_verifier::action_from_return(
                  trace_bypass->input.result) ==
              seccomp_verifier::kRetTrace);
    }

    const FilterProgram notify = {
        {kRetK, 0U, 0U, seccomp_verifier::kRetUserNotif | 2U},
    };
    const VerificationResult notify_result =
        seccomp_verifier::verify(notify);
    const Bypass* notify_bypass = find_bypass(
        notify_result, BypassType::UnprotectedUserNotification);
    CHECK(notify_bypass != nullptr);
    if (notify_bypass != nullptr) {
        CHECK(seccomp_verifier::action_from_return(
                  notify_bypass->input.result) ==
              seccomp_verifier::kRetUserNotif);
    }
}

void test_static_rejections() {
    VerificationOptions options;
    options.dangerous_syscalls.clear();
    options.check_trace_notify = false;

    const FilterProgram uninitialized = {{kRetA, 0U, 0U, 0U}};
    const VerificationResult uninit_result =
        seccomp_verifier::verify(uninitialized, options);
    CHECK(!uninit_result.ok());
    CHECK(has_diagnostic(uninit_result,
                         DiagnosticCode::ReadUninitializedA));

    const FilterProgram uninitialized_memory = {
        {kLdMem, 0U, 0U, 0U},
        {kRetA, 0U, 0U, 0U},
    };
    const VerificationResult memory_result =
        seccomp_verifier::verify(uninitialized_memory, options);
    CHECK(!memory_result.ok());
    CHECK(has_diagnostic(memory_result,
                         DiagnosticCode::ReadUninitializedMemory));

    const FilterProgram out_of_bounds = {
        {kJeqK, 10U, 0U, 1U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult jump_result =
        seccomp_verifier::verify(out_of_bounds, options);
    CHECK(!jump_result.ok());
    CHECK(has_diagnostic(jump_result,
                         DiagnosticCode::InvalidBranchTarget));

    const FilterProgram illegal_memory = {
        {kLdImm, 0U, 0U, 1U},
        {kSt, 0U, 0U, 16U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult memory_slot_result =
        seccomp_verifier::verify(illegal_memory, options);
    CHECK(!memory_slot_result.ok());
    CHECK(has_diagnostic(memory_slot_result,
                         DiagnosticCode::InvalidMemorySlot));

    const FilterProgram div_zero = {
        {kLdImm, 0U, 0U, 1U},
        {kAluDivK, 0U, 0U, 0U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult div_result =
        seccomp_verifier::verify(div_zero, options);
    CHECK(!div_result.ok());
    CHECK(has_diagnostic(div_result, DiagnosticCode::DivisionByZero));

    const FilterProgram mod_zero = {
        {kLdImm, 0U, 0U, 1U},
        {kAluModK, 0U, 0U, 0U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult mod_result =
        seccomp_verifier::verify(mod_zero, options);
    CHECK(!mod_result.ok());
    CHECK(has_diagnostic(mod_result, DiagnosticCode::DivisionByZero));

    const FilterProgram shift_out_of_range = {
        {kLdImm, 0U, 0U, 1U},
        {kAluLshK, 0U, 0U, 32U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult shift_result =
        seccomp_verifier::verify(shift_out_of_range, options);
    CHECK(!shift_result.ok());
    CHECK(has_diagnostic(shift_result, DiagnosticCode::InvalidShift));

    const FilterProgram rshift_out_of_range = {
        {kLdImm, 0U, 0U, 1U},
        {kAluRshK, 0U, 0U, 63U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult rshift_result =
        seccomp_verifier::verify(rshift_out_of_range, options);
    CHECK(!rshift_result.ok());
    CHECK(has_diagnostic(rshift_result, DiagnosticCode::InvalidShift));

    const FilterProgram join_x_uninitialized = {
        {kLdImm, 0U, 0U, 1U},
        {kJeqK, 1U, 0U, 1U},
        {0x01U, 0U, 0U, 5U},
        {0x1DU, 0U, 1U, 0U},
        {kRetK, 0U, 0U, seccomp_verifier::kRetAllow},
        {kRetK, 0U, 0U, seccomp_verifier::kRetKillProcess},
    };
    const VerificationResult join_result =
        seccomp_verifier::verify(join_x_uninitialized, options);
    CHECK(!join_result.ok());
    CHECK(has_diagnostic(join_result,
                         DiagnosticCode::ReadUninitializedX));
}

void test_multiple_filter_priority() {
    using namespace seccomp_verifier;
    CHECK(action_from_return(merge_return_values(
              {kRetTrace | 1U, kRetErrno | 2U, kRetAllow})) ==
          kRetErrno);
    CHECK(action_from_return(merge_return_values(
              {kRetUserNotif | 3U, kRetTrace | 4U})) == kRetUserNotif);
    CHECK(action_from_return(merge_return_values(
              {kRetAllow, kRetLog})) == kRetLog);
    CHECK(action_from_return(merge_return_values(
              {kRetKillThread, kRetKillProcess})) == kRetKillProcess);
    CHECK(action_from_return(merge_return_values(
              {kRetTrap, kRetErrno})) == kRetTrap);

    const std::vector<FilterProgram> filters = {
        {{kRetK, 0U, 0U, kRetAllow}},
        {{kRetK, 0U, 0U, kRetTrace}},
        {{kRetK, 0U, 0U, kRetErrno | 7U}},
        {{kRetK, 0U, 0U, kRetKillThread}},
    };
    const SeccompData data = make_seccomp_data(0U, kAuditArchX86_64, {});
    bool ok = false;
    const std::uint32_t merged = execute_stack(filters, data, &ok);
    CHECK(ok);
    CHECK(merged == kRetKillThread);
}

void test_little_endian_decode() {
    using namespace seccomp_verifier;
    const FilterProgram program = {
        {kRetK, 0U, 0U, kRetAllow},
    };
    const std::vector<std::uint8_t> bytes = encode_filter(program);
    CHECK(bytes.size() == 8U);
    CHECK(bytes[0] == 0x06U);
    CHECK(bytes[1] == 0x00U);
    CHECK(bytes[4] == 0x00U);
    CHECK(bytes[5] == 0x00U);
    CHECK(bytes[6] == 0xFFU);
    CHECK(bytes[7] == 0x7FU);
    const FilterDecodeResult decoded = decode_filter(bytes);
    CHECK(decoded.ok());
    CHECK(decoded.instructions.size() == 1U);
    if (!decoded.instructions.empty()) {
        CHECK(decoded.instructions[0].code == program[0].code);
        CHECK(decoded.instructions[0].k == program[0].k);
    }
    VerificationOptions options;
    options.dangerous_syscalls.clear();
    options.check_trace_notify = false;
    CHECK(verify(bytes, options).ok());
}

void test_interpreter_alu_and_data_words() {
    using namespace seccomp_verifier;
    const FilterProgram return_a = {
        {kLdAbs, 0U, 0U, 0U},
        {0x04U, 0U, 0U, 5U},
        {kRetA, 0U, 0U, 0U},
    };
    bool ok = false;
    const SeccompData data =
        make_seccomp_data(37U, kAuditArchX86_64, {});
    CHECK(execute_filter(return_a, data, &ok) == 42U);
    CHECK(ok);
    const auto words = seccomp_data_words(data);
    CHECK(words[0] == 37U);
    CHECK(words[1] == kAuditArchX86_64);

    const SeccompData arg_data = make_seccomp_data(
        1U, kAuditArchI386,
        {0x1122334455667788ULL, 0U, 0U, 0U, 0U, 0U}, 0x99AABBCCDDEEFF00ULL);
    const auto arg_words = seccomp_data_words(arg_data);
    CHECK(arg_words[4] == 0x55667788U);
    CHECK(arg_words[5] == 0x11223344U);
    CHECK(arg_words[2] == 0xDDEEFF00U);
    CHECK(arg_words[3] == 0x99AABBCCU);
}

}  // namespace

int main() {
    test_strict_filter_passes();
    test_i386_and_x32_bypasses();
    test_argument_truncation_bypass();
    test_dangerous_and_trace_findings();
    test_static_rejections();
    test_multiple_filter_priority();
    test_little_endian_decode();
    test_interpreter_alu_and_data_words();
    if (g_failures != 0) {
        std::cerr << g_failures << " test checks failed\n";
        return 1;
    }
    std::cout << "all seccomp verifier tests passed\n";
    return 0;
}
