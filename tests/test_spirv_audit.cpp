// Unit tests for the spirv_audit admission library.
//
// A tiny self-contained assertion framework is used so the suite builds with
// nothing but the C++17 standard library. Every malformed class called out in
// the task has a dedicated scenario; spec-conformant modules must be accepted
// with zero issues (guarding against false positives).

#include "spirv_audit/spirv_audit.hpp"
#include "spv_scenarios.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void printReport(const spirv_audit::Report& report) {
    std::cerr << "  report accepted=" << (report.accepted ? "true" : "false")
              << " issues=" << report.issues.size() << "\n";
    for (const auto& issue : report.issues) {
        std::cerr << "    - " << spirv_audit::issue_code_name(issue.code)
                  << " @word " << issue.word_offset << " insn "
                  << issue.instruction_index
                  << (issue.opcode.empty() ? "" : (" " + issue.opcode))
                  << ": " << issue.detail << "\n";
    }
}

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(cond)) {                                                                       \
            ++g_failures;                                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__                              \
                      << " CHECK(" #cond ")\n";                                              \
        }                                                                                    \
    } while (0)

#define CHECK_ACCEPT(report)                                                                 \
    do {                                                                                     \
        const spirv_audit::Report& check_report_ = (report);                                 \
        ++g_checks;                                                                          \
        if (!check_report_.accepted) {                                                       \
            ++g_failures;                                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__                              \
                      << " expected accepted report\n";                                      \
            printReport(check_report_);                                                      \
        }                                                                                    \
    } while (0)

#define CHECK_REJECT(report)                                                                 \
    do {                                                                                     \
        const spirv_audit::Report& check_report_ = (report);                                 \
        ++g_checks;                                                                          \
        if (check_report_.accepted) {                                                        \
            ++g_failures;                                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__                              \
                      << " expected rejected report\n";                                      \
            printReport(check_report_);                                                      \
        }                                                                                    \
    } while (0)

#define CHECK_HAS(report, code)                                                              \
    do {                                                                                     \
        const spirv_audit::Report& check_report_ = (report);                                 \
        ++g_checks;                                                                          \
        if (!check_report_.has(spirv_audit::IssueCode::code)) {                              \
            ++g_failures;                                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__                              \
                      << " expected IssueCode::" #code "\n";                                \
            printReport(check_report_);                                                      \
        }                                                                                    \
    } while (0)

#define CHECK_COUNT(report, code, expected)                                                  \
    do {                                                                                     \
        const spirv_audit::Report& check_report_ = (report);                                 \
        std::size_t check_count_ = check_report_.count(spirv_audit::IssueCode::code);        \
        ++g_checks;                                                                          \
        if (check_count_ != static_cast<std::size_t>(expected)) {                            \
            ++g_failures;                                                                    \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__                              \
                      << " expected " #code " count " << (expected) << " got "                \
                      << check_count_ << "\n";                                               \
            printReport(check_report_);                                                      \
        }                                                                                    \
    } while (0)

using spvtest::SpvBuilder;

spirv_audit::Report auditBuilder(const SpvBuilder& builder,
                                 const spirv_audit::AuditOptions& options = {}) {
    return spirv_audit::audit_words(builder.words().data(),
                                    builder.words().size(), options);
}

spirv_audit::Report auditBytes(const std::vector<std::uint8_t>& bytes,
                               const spirv_audit::AuditOptions& options = {}) {
    return spirv_audit::audit_bytes(bytes.data(), bytes.size(), options);
}

// ---------------------------------------------------------------------------
// Header / magic / version / bound policy
// ---------------------------------------------------------------------------
void test_input_and_header() {
    {
        spirv_audit::Report report = spirv_audit::audit_words(nullptr, 0);
        CHECK_REJECT(report);
        CHECK_HAS(report, InputEmpty);
    }
    {
        std::vector<std::uint32_t> too_short = {0x07230203u, 0x00010600u};
        spirv_audit::Report report =
            spirv_audit::audit_words(too_short.data(), too_short.size());
        CHECK_HAS(report, StreamTooShortForHeader);
    }
    {
        std::vector<std::uint8_t> empty;
        CHECK_HAS(auditBytes(empty), InputEmpty);
    }
    {
        SpvBuilder builder;
        spvtest::buildBadMagic(builder);
        CHECK_HAS(auditBuilder(builder), BadMagic);
    }
    {
        SpvBuilder builder(0x00020000u); // SPIR-V major 2, outside policy
        spvtest::buildBadVersion(builder);
        CHECK_HAS(auditBuilder(builder), UnsupportedVersion);
    }
    {
        SpvBuilder builder(0xFFFFFFFFu);
        spvtest::buildBadVersion(builder);
        CHECK_HAS(auditBuilder(builder), UnsupportedVersion);
    }
    {
        SpvBuilder builder;
        spvtest::buildBadSchema(builder);
        CHECK_HAS(auditBuilder(builder), BadSchema);
    }
    {
        SpvBuilder builder;
        builder.setBound(0);
        CHECK_HAS(auditBuilder(builder), BoundInvalid);
    }
    {
        SpvBuilder builder;
        spvtest::buildBoundTooLarge(builder);
        CHECK_HAS(auditBuilder(builder), BoundTooLarge);
    }
    {
        SpvBuilder builder(0x00010300u); // SPIR-V 1.3
        spvtest::buildMinimalValid(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_ACCEPT(report);
        CHECK(spirv_audit::version_to_string(0x00010300u) == "1.3");
    }
    {
        // Byte alignment: trailing partial word is rejected.
        SpvBuilder builder;
        spvtest::buildMinimalValid(builder);
        std::vector<std::uint8_t> bytes = builder.bytesLittleEndian();
        bytes.push_back(0x00);
        spirv_audit::Report report = auditBytes(bytes);
        CHECK_REJECT(report);
        CHECK_HAS(report, InputLengthNotWordAligned);
    }
    {
        // Big-endian serialized module must be detected and normalized.
        SpvBuilder builder;
        spvtest::buildMinimalValid(builder);
        std::vector<std::uint8_t> big_endian = builder.bytesBigEndian();
        spirv_audit::Report report = auditBytes(big_endian);
        CHECK_ACCEPT(report);
        CHECK(report.byte_swapped);
    }
    {
        // Header-only module with a legal bound is admissible.
        SpvBuilder builder;
        builder.setBound(1);
        CHECK_ACCEPT(auditBuilder(builder));
    }
}

// ---------------------------------------------------------------------------
// Instruction framing
// ---------------------------------------------------------------------------
void test_instruction_framing() {
    {
        SpvBuilder builder;
        spvtest::buildWordCountZero(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, WordCountZero);
        CHECK_REJECT(report);
    }
    {
        SpvBuilder builder;
        spvtest::buildTruncatedInstruction(builder);
        CHECK_HAS(auditBuilder(builder), InstructionTruncated);
    }
    {
        // wc claims 4 words for OpConstant but the stream holds only the
        // header plus one operand word.
        SpvBuilder builder;
        builder.setBound(8);
        builder.mutableWords().push_back((4u << 16) | spvtest::kOpConstant);
        builder.mutableWords().push_back(1u);
        CHECK_HAS(auditBuilder(builder), InstructionTruncated);
    }
    {
        // Absurd wordCount must be caught as truncation, never overflow.
        SpvBuilder builder;
        builder.setBound(8);
        builder.mutableWords().push_back((0xFFFFu << 16) | 17);
        CHECK_HAS(auditBuilder(builder), InstructionTruncated);
    }
}

// ---------------------------------------------------------------------------
// Result/operand ID legality and section ordering
// ---------------------------------------------------------------------------
void test_ids_and_sections() {
    {
        SpvBuilder builder;
        spvtest::buildResultIdOutOfBound(builder);
        CHECK_HAS(auditBuilder(builder), ResultIdOutOfBound);
    }
    {
        SpvBuilder builder;
        spvtest::buildDuplicateResultId(builder);
        CHECK_HAS(auditBuilder(builder), DuplicateResultId);
    }
    {
        SpvBuilder builder;
        spvtest::buildOperandIdOutOfBound(builder);
        CHECK_HAS(auditBuilder(builder), OperandIdOutOfBound);
    }
    {
        SpvBuilder builder;
        spvtest::buildUndefinedReference(builder);
        CHECK_HAS(auditBuilder(builder), UndefinedIdReference);
    }
    {
        SpvBuilder builder;
        spvtest::buildSectionOrderViolation(builder);
        CHECK_HAS(auditBuilder(builder), SectionOrderViolation);
    }
    {
        SpvBuilder builder;
        builder.setBound(10);
        builder.emit(spvtest::kOpBranch, {0});
        CHECK_HAS(auditBuilder(builder), IdZero);
    }
    {
        SpvBuilder builder;
        builder.setBound(10);
        builder.emit(spvtest::kOpTypeVoid, {0});
        CHECK_HAS(auditBuilder(builder), IdZero);
    }
    {
        // Well-formed ID usage across a forward label reference is accepted
        // by the post-parse resolution pass.
        SpvBuilder builder;
        spvtest::buildLoopValid(builder);
        CHECK_ACCEPT(auditBuilder(builder));
    }
}

// ---------------------------------------------------------------------------
// Recursive type graph cycles
// ---------------------------------------------------------------------------
void test_type_cycles() {
    {
        SpvBuilder builder;
        spvtest::buildCycleSelf(builder);
        CHECK_HAS(auditBuilder(builder), RecursiveTypeCycle);
    }
    {
        SpvBuilder builder;
        spvtest::buildCycleStructPointer(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, RecursiveTypeCycle);
        const spirv_audit::Issue* issue = report.find(
            spirv_audit::IssueCode::RecursiveTypeCycle);
        CHECK(issue != nullptr && issue->detail.find("%1") != std::string::npos);
    }
    {
        SpvBuilder builder;
        spvtest::buildCycleThreeNode(builder);
        CHECK_HAS(auditBuilder(builder), RecursiveTypeCycle);
    }
    {
        // Large cyclic graph: the iterative detector must terminate quickly
        // and must not use recursion over the untrusted graph.
        SpvBuilder builder;
        const std::uint32_t nodes = 1500;
        builder.setBound(nodes + 10);
        for (std::uint32_t i = 1; i <= nodes; ++i) {
            builder.emit(spvtest::kOpTypeStruct, {i, i + 1});
        }
        builder.emit(spvtest::kOpTypeStruct, {nodes + 1, 1});
        CHECK_HAS(auditBuilder(builder), RecursiveTypeCycle);
    }
}

// ---------------------------------------------------------------------------
// Merge target / placement validation
// ---------------------------------------------------------------------------
void test_merge_targets() {
    {
        SpvBuilder builder;
        spvtest::buildSelectionMergeNonLabel(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, MergeTargetNotLabel);
        CHECK_COUNT(report, MergeTargetNotLabel, 1);
    }
    {
        SpvBuilder builder;
        spvtest::buildSelectionMergeUndefinedTarget(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, MergeTargetNotLabel);
        CHECK_HAS(report, UndefinedIdReference);
    }
    {
        SpvBuilder builder;
        spvtest::buildMergePlacementViolation(builder);
        CHECK_HAS(auditBuilder(builder), MergePlacementInvalid);
    }
    {
        SpvBuilder builder;
        spvtest::buildLoopValid(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_ACCEPT(report);
        CHECK(!report.has(spirv_audit::IssueCode::LoopContinueInvalid));
        CHECK(!report.has(spirv_audit::IssueCode::LoopContinueNotClosing));
    }
    {
        SpvBuilder builder;
        spvtest::buildLoopBadContinue(builder);
        CHECK_HAS(auditBuilder(builder), LoopContinueInvalid);
    }
    {
        SpvBuilder builder;
        spvtest::buildCrossFunctionMerge(builder);
        CHECK_HAS(auditBuilder(builder), MergeTargetWrongFunction);
    }
    {
        // Selection merge naming its own header block is invalid.
        SpvBuilder builder;
        spvtest::CommonIds p = spvtest::emitCommonPreamble(builder);
        builder.defineResult(spvtest::kOpFunction, p.void_ty, {0, p.fn_ty});
        std::uint32_t entry = builder.label();
        std::uint32_t then_b = builder.allocId();
        std::uint32_t else_b = builder.allocId();
        builder.emit(spvtest::kOpSelectionMerge, {entry, 0});
        builder.emit(spvtest::kOpBranchConditional, {p.ctrue, then_b, else_b});
        builder.emit(spvtest::kOpLabel, {then_b});
        builder.emit(spvtest::kOpReturn);
        builder.emit(spvtest::kOpLabel, {else_b});
        builder.emit(spvtest::kOpReturn);
        builder.emit(spvtest::kOpFunctionEnd);
        builder.finishBound();
        CHECK_HAS(auditBuilder(builder), MergeTargetSelf);
    }
}

// ---------------------------------------------------------------------------
// CFG reachability and back edges
// ---------------------------------------------------------------------------
void test_control_flow() {
    {
        SpvBuilder builder;
        spvtest::buildIllegalBackEdge(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, IllegalBackEdge);
        CHECK_COUNT(report, IllegalBackEdge, 1);
    }
    {
        SpvBuilder builder;
        spvtest::buildUnreachableBlock(builder);
        CHECK_HAS(auditBuilder(builder), UnreachableBlock);
    }
    {
        SpvBuilder builder;
        spvtest::buildUnreachableBackEdge(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, UnreachableBackEdge);
        CHECK_HAS(report, UnreachableBlock);
    }
    {
        // The canonical structured loop must not be flagged as a back edge.
        SpvBuilder builder;
        spvtest::buildCanonicalValid(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_ACCEPT(report);
        CHECK(!report.has(spirv_audit::IssueCode::IllegalBackEdge));
        CHECK(!report.has(spirv_audit::IssueCode::UnreachableBlock));
    }
}

// ---------------------------------------------------------------------------
// OpAccessChain bounds
// ---------------------------------------------------------------------------
void test_access_chains() {
    {
        SpvBuilder builder;
        spvtest::buildAccessChainValid(builder);
        CHECK_ACCEPT(auditBuilder(builder));
    }
    {
        SpvBuilder builder;
        spvtest::buildCanonicalValid(builder);
        CHECK_ACCEPT(auditBuilder(builder));
    }
    {
        SpvBuilder builder;
        spvtest::buildAccessChainOob(builder);
        spirv_audit::Report report = auditBuilder(builder);
        CHECK_HAS(report, AccessChainIndexOutOfBounds);
        CHECK_COUNT(report, AccessChainIndexOutOfBounds, 3);
        const spirv_audit::Issue* issue =
            report.find(spirv_audit::IssueCode::AccessChainIndexOutOfBounds);
        CHECK(issue != nullptr && issue->detail.find("5") != std::string::npos);
    }
    {
        SpvBuilder builder;
        spvtest::buildStructDynamicIndex(builder);
        CHECK_HAS(auditBuilder(builder), StructIndexNotConstant);
    }
}

// ---------------------------------------------------------------------------
// End-to-end file admission
// ---------------------------------------------------------------------------
void test_audit_file() {
    const std::string path = "spirv_audit_unit_fixture.spv";
    {
        SpvBuilder builder;
        spvtest::buildCanonicalValid(builder);
        std::vector<std::uint8_t> bytes = builder.bytesLittleEndian();
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        CHECK(out.is_open());
        out.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
    spirv_audit::Report report = spirv_audit::audit_file(path);
    CHECK_ACCEPT(report);
    std::remove(path.c_str());

    spirv_audit::Report missing =
        spirv_audit::audit_file("definitely-not-a-spirv-file-12345.spv");
    CHECK_REJECT(missing);
    CHECK_HAS(missing, InternalError);
}

// ---------------------------------------------------------------------------
// Robustness: malformed/random inputs must never crash the checker.
// ---------------------------------------------------------------------------
std::uint32_t xorshift32(std::uint32_t& state) {
    std::uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return state;
}

void test_fuzz_robustness() {
    {
        std::vector<std::uint8_t> zeros(4096, 0);
        spirv_audit::Report report = auditBytes(zeros);
        CHECK_REJECT(report);
    }
    {
        std::vector<std::uint8_t> ones(4096, 0xFF);
        spirv_audit::Report report = auditBytes(ones);
        CHECK_REJECT(report);
    }
    for (std::uint32_t seed = 1; seed <= 128; ++seed) {
        std::uint32_t state = seed * 2654435761u;
        std::size_t size = xorshift32(state) % 600;
        std::vector<std::uint8_t> bytes(size);
        for (std::size_t i = 0; i < size; ++i) {
            bytes[i] = static_cast<std::uint8_t>(xorshift32(state) & 0xFFu);
        }
        bool threw = false;
        try {
            spirv_audit::Report report = auditBytes(bytes);
            (void)report;
            std::vector<std::uint32_t> words((size + 3) / 4, 0);
            for (std::size_t i = 0; i < size; ++i) {
                words[i / 4] |= static_cast<std::uint32_t>(bytes[i])
                                << (8 * (i % 4));
            }
            spirv_audit::Report word_report =
                spirv_audit::audit_words(words.data(), words.size());
            (void)word_report;
        } catch (const std::exception& error) {
            threw = true;
            std::cerr << "fuzz seed " << seed << " threw: " << error.what() << "\n";
        } catch (...) {
            threw = true;
        }
        CHECK(!threw);
    }
}

struct TestCase {
    const char* name;
    void (*fn)();
};

} // namespace

int main() {
    const TestCase cases[] = {
        {"input_and_header", test_input_and_header},
        {"instruction_framing", test_instruction_framing},
        {"ids_and_sections", test_ids_and_sections},
        {"type_cycles", test_type_cycles},
        {"merge_targets", test_merge_targets},
        {"control_flow", test_control_flow},
        {"access_chains", test_access_chains},
        {"audit_file", test_audit_file},
        {"fuzz_robustness", test_fuzz_robustness},
    };

    for (const TestCase& test : cases) {
        std::cout << "[ RUN      ] " << test.name << "\n";
        test.fn();
        std::cout << "[   DONE   ] " << test.name
                  << " (total checks=" << g_checks << ", failures=" << g_failures
                  << ")\n";
    }

    std::cout << "\nspirv_audit tests: " << g_checks << " checks, "
              << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
