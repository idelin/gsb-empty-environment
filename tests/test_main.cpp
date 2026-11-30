#include <cstdlib>
#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "cetverify/cetverify.hpp"
#include "elf_builder.hpp"

namespace {

using cet_test::buildImage;
using cet_test::ImageProfile;

struct TestCase {
    std::string name;
    std::function<void()> body;
};

std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

void fail(const std::string& message) {
    throw std::runtime_error(message);
}

void check(bool condition, const std::string& message) {
    if (!condition) {
        fail(message);
    }
}

bool hasIssue(const cet::VerifyResult& result, cet::IssueCode code) {
    for (const cet::VerifyIssue& issue : result.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

#define TEST(name)                                                    \
    static void name();                                               \
    namespace {                                                       \
    struct Registrar##name {                                          \
        Registrar##name() {                                           \
            registry().push_back(TestCase{#name, name});              \
        }                                                             \
    } registrar_##name;                                               \
    }                                                                 \
    static void name()

TEST(compliant_image_passes) {
    auto built = buildImage(ImageProfile::Compliant);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyOptions options;
    options.indirectTargets.insert(built.main_addr);
    cet::VerifyResult result = cet::verifyCetImage(image, options);
    check(result.ok(), "compliant image must have no issues");
}

TEST(missing_shstk_is_rejected) {
    auto built = buildImage(ImageProfile::MissingShstk);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result, cet::IssueCode::MissingShstk),
          "missing SHSTK flag must be rejected");
    check(!hasIssue(result, cet::IssueCode::MissingIbt),
          "IBT flag is still present");
}

TEST(missing_ibt_is_rejected) {
    auto built = buildImage(ImageProfile::MissingIbt);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result, cet::IssueCode::MissingIbt),
          "missing IBT flag must be rejected");
    check(!hasIssue(result, cet::IssueCode::MissingShstk),
          "SHSTK flag is still present");
}

TEST(truncated_note_is_rejected) {
    auto built = buildImage(ImageProfile::TruncatedNote);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result, cet::IssueCode::TruncatedNote) ||
              hasIssue(result, cet::IssueCode::NoteLengthOverflow) ||
              hasIssue(result, cet::IssueCode::MissingGnuPropertyNote),
          "truncated GNU property note must be rejected");
}

TEST(mid_instruction_endbr_gadget_is_rejected) {
    auto built = buildImage(ImageProfile::MidInstructionEndbr);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyOptions options;
    options.indirectTargets.insert(built.gadget_addr);
    cet::VerifyResult result = cet::verifyCetImage(image, options);
    check(hasIssue(result, cet::IssueCode::EndbrInsideInstruction) ||
              hasIssue(result, cet::IssueCode::TargetNotEndbr64),
          "mid-instruction ENDBR64 gadget must be rejected");
}

TEST(notrack_bypass_is_rejected) {
    auto built = buildImage(ImageProfile::NotrackBypass);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result, cet::IssueCode::IllegalNotrack),
          "bare NOTRACK indirect branch must be rejected");
}

TEST(wxorx_segment_is_rejected) {
    auto built = buildImage(ImageProfile::WxorX);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result,
                   cet::IssueCode::WritableExecutableSegment),
          "W+X PT_LOAD segment must be rejected");
}

TEST(shadow_stack_write_is_rejected) {
    auto built = buildImage(ImageProfile::ShadowStackWrite);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result,
                   cet::IssueCode::IllegalShadowStackWrite),
          "WRSSQ shadow stack write must be rejected");
}

TEST(parser_rejects_non_elf_and_bad_class) {
    auto built = buildImage(ImageProfile::Compliant);
    bool threw = false;
    try {
        (void)cet::parseElf64(std::vector<unsigned char>{1, 2, 3});
    } catch (const cet::ParseError&) {
        threw = true;
    }
    check(threw, "truncated input must throw ParseError");

    auto bad = built.bytes;
    bad[4] = 1;
    threw = false;
    try {
        (void)cet::parseElf64(bad);
    } catch (const cet::ParseError&) {
        threw = true;
    }
    check(threw, "ELFCLASS32 input must throw ParseError");
}

TEST(rstorssp_and_wruss_are_rejected) {
    auto rstor = buildImage(ImageProfile::RstorSsp);
    auto rstor_image = cet::parseElf64(rstor.bytes);
    auto rstor_result = cet::verifyCetImage(rstor_image);
    check(hasIssue(rstor_result,
                   cet::IssueCode::IllegalShadowStackWrite),
          "RSTORSSP must be rejected");

    auto wruss = buildImage(ImageProfile::Wruss);
    auto wruss_image = cet::parseElf64(wruss.bytes);
    auto wruss_result = cet::verifyCetImage(wruss_image);
    check(hasIssue(wruss_result,
                   cet::IssueCode::IllegalShadowStackWrite),
          "WRUSSQ must be rejected");
}

TEST(note_length_wraparound_is_rejected) {
    auto built = buildImage(ImageProfile::NoteLengthWrap);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result, cet::IssueCode::NoteLengthOverflow),
          "note descriptor length wraparound must be rejected");
}

TEST(note_misalignment_is_rejected) {
    auto built = buildImage(ImageProfile::NoteMisaligned);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyResult result = cet::verifyCetImage(image);
    check(hasIssue(result, cet::IssueCode::NoteMisaligned),
          "misaligned GNU property entry must be rejected");
}

TEST(caller_supplied_target_requires_endbr64) {
    auto built = buildImage(ImageProfile::BadTarget);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyOptions options;
    options.indirectTargets.insert(built.main_addr);
    cet::VerifyResult result = cet::verifyCetImage(image, options);
    check(hasIssue(result, cet::IssueCode::TargetNotEndbr64) ||
              hasIssue(result, cet::IssueCode::EndbrInsideInstruction),
          "caller target without ENDBR64 must be rejected");
}

TEST(target_outside_executable_segment_is_rejected) {
    auto built = buildImage(ImageProfile::Compliant);
    cet::Elf64Image image = cet::parseElf64(built.bytes);
    cet::VerifyOptions options;
    options.indirectTargets.insert(0xdead0000ULL);
    cet::VerifyResult result = cet::verifyCetImage(image, options);
    check(hasIssue(result,
                   cet::IssueCode::TargetNotInExecutableSegment),
          "non-executable target must be rejected");
}

TEST(decoder_measures_common_instruction_shapes) {
    const std::vector<std::uint8_t> push_rbp = {0x55};
    cet::DecodedInsn insn;
    check(cet::decodeInstruction(push_rbp.data(), push_rbp.size(), insn) ==
              cet::DecodeStatus::Ok,
          "push rbp decodes");
    check(insn.length == 1, "push rbp length");

    const std::vector<std::uint8_t> sub_rsp = {0x48, 0x83, 0xEC, 0x10};
    check(cet::decodeInstruction(sub_rsp.data(), sub_rsp.size(), insn) ==
              cet::DecodeStatus::Ok,
          "REX.W sub rsp decodes");
    check(insn.length == 4, "REX.W sub rsp length");

    const std::vector<std::uint8_t> endbr64 = {0xF3, 0x0F, 0x1E, 0xFA};
    check(cet::decodeInstruction(endbr64.data(), endbr64.size(), insn) ==
              cet::DecodeStatus::Ok,
          "ENDBR64 decodes");
    check(insn.endbr64, "ENDBR64 flag set");
    check(insn.length == 4, "ENDBR64 length");

    const std::vector<std::uint8_t> notrack = {0x3E, 0xFF, 0xD0};
    check(cet::decodeInstruction(notrack.data(), notrack.size(), insn) ==
              cet::DecodeStatus::Ok,
          "NOTRACK call decodes");
    check(insn.notrack_indirect, "NOTRACK flag set");

    const std::vector<std::uint8_t> wrssq = {
        0xF3, 0x48, 0x0F, 0x38, 0xF6, 0x00};
    check(cet::decodeInstruction(wrssq.data(), wrssq.size(), insn) ==
              cet::DecodeStatus::Ok,
          "WRSSQ decodes");
    check(insn.wrss, "WRSS flag set");

    const std::vector<std::uint8_t> wrussq = {
        0x66, 0xF3, 0x48, 0x0F, 0x38, 0xF5, 0x00};
    check(cet::decodeInstruction(wrussq.data(), wrussq.size(), insn) ==
              cet::DecodeStatus::Ok,
          "WRUSSQ decodes");
    check(insn.wruss, "WRUSS flag set");

    const std::vector<std::uint8_t> rstorssp = {
        0xF3, 0x0F, 0x01, 0x2C, 0x24};
    check(cet::decodeInstruction(rstorssp.data(), rstorssp.size(),
                                 insn) == cet::DecodeStatus::Ok,
          "RSTORSSP decodes");
    check(insn.rstor_ssp, "RSTORSSP flag set");

    const std::vector<std::uint8_t> truncated = {0x48, 0x89};
    check(cet::decodeInstruction(truncated.data(), truncated.size(),
                                 insn) == cet::DecodeStatus::Truncated,
          "truncated ModRM instruction reported");
}

}  // namespace

int main() {
    std::size_t failed = 0;
    for (const TestCase& test : registry()) {
        try {
            test.body();
            std::cout << "[ PASS ] " << test.name << '\n';
        } catch (const std::exception& ex) {
            ++failed;
            std::cout << "[ FAIL ] " << test.name << ": " << ex.what()
                      << '\n';
        }
    }
    std::cout << registry().size() - failed << '/' << registry().size()
              << " tests passed\n";
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
