#include "pe_audit/pe_audit.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kPeOffset = 0x80U;
constexpr std::size_t kOptionalOffset = 0x98U;
constexpr std::size_t kDataDirectoryOffset = 0x108U;
constexpr std::size_t kSectionTableOffset = 0x188U;
constexpr std::size_t kSizeOfHeaders = 0x400U;
constexpr std::size_t kTextRaw = 0x400U;
constexpr std::size_t kRdataRaw = 0x600U;
constexpr std::size_t kDataRaw = 0xA00U;
constexpr std::size_t kRelocRaw = 0xE00U;
constexpr std::size_t kCertificateOffset = 0x1000U;
constexpr std::size_t kCertificateLength = 0x48U;
constexpr std::size_t kFileSize =
    kCertificateOffset + kCertificateLength;
constexpr std::size_t kChecksumOffset = kOptionalOffset + 64U;
constexpr std::size_t kCertificateDirectoryEntry =
    kDataDirectoryOffset + 4U * 8U;
constexpr std::size_t kRelocationDirectoryEntry =
    kDataDirectoryOffset + 5U * 8U;
constexpr std::size_t kDelayLoadDirectoryEntry =
    kDataDirectoryOffset + 13U * 8U;
constexpr std::size_t kDelayDescriptor = kDataRaw;
constexpr std::size_t kDllNameRaw = kRdataRaw + 0x100U;

int g_failures = 0;

void Check(bool condition, const char* expression, const char* test,
           int line) {
    if (!condition) {
        std::cerr << "FAIL " << test << ':' << line << ": " << expression
                  << '\n';
        ++g_failures;
    }
}

#define CHECK(expression) Check((expression), #expression, __func__, __LINE__)

void Put16(std::vector<std::uint8_t>& data, std::size_t offset,
           std::uint16_t value) {
    data[offset] = static_cast<std::uint8_t>(value);
    data[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
}

void Put32(std::vector<std::uint8_t>& data, std::size_t offset,
           std::uint32_t value) {
    data[offset] = static_cast<std::uint8_t>(value);
    data[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
    data[offset + 2U] = static_cast<std::uint8_t>(value >> 16U);
    data[offset + 3U] = static_cast<std::uint8_t>(value >> 24U);
}

void Put64(std::vector<std::uint8_t>& data, std::size_t offset,
           std::uint64_t value) {
    for (std::size_t index = 0; index < 8U; ++index) {
        data[offset + index] =
            static_cast<std::uint8_t>(value >> (index * 8U));
    }
}

void PutBytes(std::vector<std::uint8_t>& data, std::size_t offset,
              const char* text) {
    const std::size_t length = std::strlen(text);
    for (std::size_t index = 0; index < length; ++index) {
        data[offset + index] = static_cast<std::uint8_t>(text[index]);
    }
    data[offset + length] = 0U;
}

void WriteSection(std::vector<std::uint8_t>& data, std::size_t index,
                  const char* name, std::uint32_t virtual_address,
                  std::uint32_t virtual_size, std::uint32_t raw_offset,
                  std::uint32_t raw_size, std::uint32_t characteristics) {
    const std::size_t header =
        kSectionTableOffset + index * 40U;
    for (std::size_t byte = 0; byte < 8U && name[byte] != '\0'; ++byte) {
        data[header + byte] = static_cast<std::uint8_t>(name[byte]);
    }
    Put32(data, header + 8U, virtual_size);
    Put32(data, header + 12U, virtual_address);
    Put32(data, header + 16U, raw_size);
    Put32(data, header + 20U, raw_offset);
    Put32(data, header + 36U, characteristics);
}

std::vector<std::uint8_t> MakeValidPe32Plus() {
    std::vector<std::uint8_t> data(kFileSize, 0U);

    Put16(data, 0U, 0x5A4DU);
    Put32(data, 0x3CU, static_cast<std::uint32_t>(kPeOffset));
    Put32(data, kPeOffset, 0x00004550U);

    Put16(data, kPeOffset + 4U, 0x8664U);
    Put16(data, kPeOffset + 6U, 4U);
    Put16(data, kPeOffset + 20U, 0x00F0U);
    Put16(data, kPeOffset + 22U, 0x0022U);

    Put16(data, kOptionalOffset, 0x020BU);
    Put32(data, kOptionalOffset + 16U, 0x1000U);
    Put64(data, kOptionalOffset + 24U, 0x0000000140000000ULL);
    Put32(data, kOptionalOffset + 32U, 0x1000U);
    Put32(data, kOptionalOffset + 36U, 0x200U);
    Put32(data, kOptionalOffset + 56U, 0x5000U);
    Put32(data, kOptionalOffset + 60U, static_cast<std::uint32_t>(kSizeOfHeaders));
    Put32(data, kChecksumOffset, 0x12345678U);
    Put16(data, kOptionalOffset + 68U, 3U);
    Put32(data, kOptionalOffset + 108U, 16U);

    Put32(data, kCertificateDirectoryEntry,
          static_cast<std::uint32_t>(kCertificateOffset));
    Put32(data, kCertificateDirectoryEntry + 4U,
          static_cast<std::uint32_t>(kCertificateLength));
    Put32(data, kRelocationDirectoryEntry, 0x4000U);
    Put32(data, kRelocationDirectoryEntry + 4U, 0x10U);
    Put32(data, kDelayLoadDirectoryEntry, 0x3000U);
    Put32(data, kDelayLoadDirectoryEntry + 4U, 0x40U);

    WriteSection(data, 0U, ".text", 0x1000U, 0x200U, 0x400U, 0x200U,
                 0x60000020U);
    WriteSection(data, 1U, ".rdata", 0x2000U, 0x400U, 0x600U, 0x400U,
                 0x40000040U);
    WriteSection(data, 2U, ".data", 0x3000U, 0x400U, 0xA00U, 0x400U,
                 0xC0000040U);
    WriteSection(data, 3U, ".reloc", 0x4000U, 0x200U, 0xE00U, 0x200U,
                 0x42000040U);

    for (std::size_t index = 0; index < 0x200U; ++index) {
        data[kTextRaw + index] = 0x90U;
    }

    Put32(data, kRelocRaw, 0x3000U);
    Put32(data, kRelocRaw + 4U, 0x10U);
    Put16(data, kRelocRaw + 8U, 0xA040U);
    Put16(data, kRelocRaw + 10U, 0x3050U);
    Put16(data, kRelocRaw + 12U, 0x0000U);
    Put16(data, kRelocRaw + 14U, 0x0000U);

    Put32(data, kDelayDescriptor, 1U);
    Put32(data, kDelayDescriptor + 4U, 0x2100U);
    Put32(data, kDelayDescriptor + 8U, 0x3060U);
    Put32(data, kDelayDescriptor + 12U, 0x3080U);
    Put32(data, kDelayDescriptor + 16U, 0x30C0U);
    PutBytes(data, kDllNameRaw, "legit.dll");

    Put32(data, kCertificateOffset, static_cast<std::uint32_t>(kCertificateLength));
    Put16(data, kCertificateOffset + 4U, 0x0200U);
    Put16(data, kCertificateOffset + 6U, 0x0002U);
    for (std::size_t index = 8U; index < kCertificateLength; ++index) {
        data[kCertificateOffset + index] = 0xA5U;
    }

    return data;
}

std::string ManualAuthenticodeHex(const std::vector<std::uint8_t>& data) {
    pe_audit::Sha256 hash;
    hash.Update(data.data(), kChecksumOffset);
    hash.Update(data.data() + kChecksumOffset + 4U,
                kCertificateDirectoryEntry - (kChecksumOffset + 4U));
    hash.Update(data.data() + kCertificateDirectoryEntry + 8U,
                kCertificateOffset - (kCertificateDirectoryEntry + 8U));
    return pe_audit::ToHex(hash.Final());
}

void DumpDiagnostics(const pe_audit::AuditResult& result) {
    for (const pe_audit::Diagnostic& diagnostic : result.diagnostics) {
        std::cerr << "  diagnostic code="
                  << static_cast<int>(diagnostic.code)
                  << " offset=" << diagnostic.file_offset << " message="
                  << diagnostic.message << '\n';
    }
}

void ExpectCode(const std::vector<std::uint8_t>& data,
                pe_audit::Code expected) {
    const pe_audit::AuditResult result = pe_audit::Audit(data);
    if (!result.has(expected)) {
        DumpDiagnostics(result);
        CHECK(result.has(expected));
    }
    CHECK(!result.ok());
}

void TestSha256KnownVectors() {
    CHECK(pe_audit::ToHex(pe_audit::Sha256::Hash(nullptr, 0U)) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::array<std::uint8_t, 3> abc = {'a', 'b', 'c'};
    CHECK(pe_audit::ToHex(
              pe_audit::Sha256::Hash(abc.data(), abc.size())) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

void TestValidSignedPe32Plus() {
    const std::vector<std::uint8_t> data = MakeValidPe32Plus();
    const pe_audit::AuditResult result = pe_audit::Audit(data);
    if (!result.ok()) {
        DumpDiagnostics(result);
    }
    CHECK(result.ok());
    CHECK(result.sections.size() == 4U);
    CHECK(result.sections[0].name == ".text");
    CHECK(result.sections[3].name == ".reloc");
    CHECK(result.certificates.size() == 1U);
    CHECK(result.certificates[0].file_offset == kCertificateOffset);
    CHECK(result.certificates[0].length == kCertificateLength);
    CHECK(result.relocations.block_count == 1U);
    CHECK(result.relocations.entry_count == 4U);
    CHECK(result.relocations.applied_entry_count == 2U);
    CHECK(result.delay_loads.size() == 1U);
    if (!result.delay_loads.empty()) {
        CHECK(result.delay_loads[0].dll_name == "legit.dll");
        CHECK(result.delay_loads[0].iat_rva == 0x3080U);
    }
    CHECK(result.authenticode_sha256.has_value());
    if (result.authenticode_sha256.has_value()) {
        CHECK(result.authenticode_sha256->hex == ManualAuthenticodeHex(data));
        CHECK(pe_audit::VerifyAuthenticodeSha256(
            result, result.authenticode_sha256->bytes));
        auto wrong = result.authenticode_sha256->bytes;
        wrong[0] ^= 0xFFU;
        CHECK(!pe_audit::VerifyAuthenticodeSha256(result, wrong));
    }
}

void TestAuthenticodeDigestExclusions() {
    const std::vector<std::uint8_t> valid = MakeValidPe32Plus();
    const pe_audit::AuditResult baseline = pe_audit::Audit(valid);
    CHECK(baseline.ok());
    CHECK(baseline.authenticode_sha256.has_value());

    std::vector<std::uint8_t> checksum_changed = valid;
    Put32(checksum_changed, kChecksumOffset, 0xDEADBEEFU);
    const pe_audit::AuditResult checksum_result =
        pe_audit::Audit(checksum_changed);
    CHECK(checksum_result.ok());
    CHECK(checksum_result.authenticode_sha256.has_value());
    if (baseline.authenticode_sha256.has_value() &&
        checksum_result.authenticode_sha256.has_value()) {
        CHECK(baseline.authenticode_sha256->hex ==
              checksum_result.authenticode_sha256->hex);
    }

    std::vector<std::uint8_t> certificate_changed = valid;
    certificate_changed[kCertificateOffset + 0x10U] ^= 0x5AU;
    const pe_audit::AuditResult certificate_result =
        pe_audit::Audit(certificate_changed);
    CHECK(certificate_result.ok());
    CHECK(certificate_result.authenticode_sha256.has_value());
    if (baseline.authenticode_sha256.has_value() &&
        certificate_result.authenticode_sha256.has_value()) {
        CHECK(baseline.authenticode_sha256->hex ==
              certificate_result.authenticode_sha256->hex);
    }

    std::vector<std::uint8_t> code_changed = valid;
    code_changed[kTextRaw] ^= 0x01U;
    const pe_audit::AuditResult code_result = pe_audit::Audit(code_changed);
    CHECK(code_result.ok());
    CHECK(code_result.authenticode_sha256.has_value());
    if (baseline.authenticode_sha256.has_value() &&
        code_result.authenticode_sha256.has_value()) {
        CHECK(baseline.authenticode_sha256->hex !=
              code_result.authenticode_sha256->hex);
        CHECK(!pe_audit::VerifyAuthenticodeSha256(
            code_result, baseline.authenticode_sha256->bytes));
    }
}

void TestCertificateSectionOverlap() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kCertificateDirectoryEntry, 0x0E80U);
    ExpectCode(data, pe_audit::Code::certificate_offset_before_sections);
}

void TestCertificateTailSmuggling() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    const std::array<std::uint8_t, 8> payload = {
        0x4DU, 0x41U, 0x4CU, 0x49U, 0x43U, 0x49U, 0x4FU, 0x55U};
    data.insert(data.end(), payload.begin(), payload.end());
    ExpectCode(data, pe_audit::Code::certificate_overlay);
}

void TestCertificateChainValidation() {
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put32(data, kCertificateDirectoryEntry, 0x1004U);
        Put32(data, kCertificateDirectoryEntry + 4U, 0x40U);
        ExpectCode(data, pe_audit::Code::certificate_offset_unaligned);
    }
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put32(data, kCertificateOffset, 4U);
        ExpectCode(data, pe_audit::Code::certificate_length_invalid);
    }
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put16(data, kCertificateOffset + 4U, 0x0100U);
        ExpectCode(data, pe_audit::Code::certificate_revision_unsupported);
    }
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put16(data, kCertificateOffset + 6U, 0x0001U);
        ExpectCode(data, pe_audit::Code::certificate_type_unsupported);
    }
}

void TestMultipleCertificateChainEntries() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    const std::size_t second = kFileSize;
    data.resize(second + kCertificateLength, 0U);
    Put32(data, kCertificateDirectoryEntry + 4U,
          static_cast<std::uint32_t>(kCertificateLength * 2U));
    Put32(data, second, static_cast<std::uint32_t>(kCertificateLength));
    Put16(data, second + 4U, 0x0200U);
    Put16(data, second + 6U, 0x0002U);
    for (std::size_t index = 8U; index < kCertificateLength; ++index) {
        data[second + index] = 0x5AU;
    }

    const pe_audit::AuditResult result = pe_audit::Audit(data);
    if (!result.ok()) {
        DumpDiagnostics(result);
    }
    CHECK(result.ok());
    CHECK(result.certificates.size() == 2U);
    CHECK(result.certificates[1].file_offset == second);
}

void TestZeroLengthRelocationBlock() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kRelocRaw + 4U, 0U);
    ExpectCode(data, pe_audit::Code::relocation_block_size_invalid);
}

void TestRelocationBlockBeyondDirectory() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kRelocRaw + 4U, 0x20U);
    ExpectCode(data, pe_audit::Code::relocation_block_out_of_bounds);
}

void TestRelocationBlockAlignment() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kRelocRaw + 4U, 0x0AU);
    ExpectCode(data, pe_audit::Code::relocation_block_alignment_invalid);
}

void TestRelocationOverwritesHeaders() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kRelocRaw, 0U);
    Put16(data, kRelocRaw + 8U, 0x3010U);
    ExpectCode(data, pe_audit::Code::relocation_target_in_headers);
}

void TestRelocationPatchWidthOutOfBounds() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put16(data, kRelocRaw + 8U, 0xA3FCU);
    ExpectCode(data, pe_audit::Code::relocation_target_out_of_bounds);
}

void TestDelayLoadPathTraversal() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    PutBytes(data, kDllNameRaw, "..\\evil.dll");
    ExpectCode(data, pe_audit::Code::delay_load_path_traversal);
}

void TestDelayLoadAbsolutePath() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    PutBytes(data, kDllNameRaw, "C:\\Windows\\evil.dll");
    ExpectCode(data, pe_audit::Code::delay_load_path_traversal);
}

void TestDelayLoadExecutableIat() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kDelayDescriptor + 12U, 0x1100U);
    ExpectCode(data, pe_audit::Code::delay_load_iat_executable);
}

void TestDelayLoadReadOnlyIat() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kDelayDescriptor + 12U, 0x2100U);
    ExpectCode(data, pe_audit::Code::delay_load_iat_not_writable);
}

void TestDelayLoadFieldOutsideSection() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kDelayDescriptor + 4U, 0x9000U);
    ExpectCode(data, pe_audit::Code::delay_load_field_out_of_bounds);
}

void TestDelayLoadNonRvaMode() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kDelayDescriptor, 0U);
    ExpectCode(data, pe_audit::Code::delay_load_non_rva_mode);
}

void TestSectionRawOverlap() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kSectionTableOffset + 2U * 40U + 20U, 0x500U);
    ExpectCode(data, pe_audit::Code::section_raw_ranges_overlap);
}

void TestSectionVirtualOverlap() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kSectionTableOffset + 2U * 40U + 12U, 0x1100U);
    ExpectCode(data, pe_audit::Code::section_virtual_ranges_overlap);
}

void TestSectionRawWrap() {
    std::vector<std::uint8_t> data = MakeValidPe32Plus();
    Put32(data, kSectionTableOffset + 2U * 40U + 16U, 0x100U);
    Put32(data, kSectionTableOffset + 2U * 40U + 20U, 0xFFFFFFF0U);
    ExpectCode(data, pe_audit::Code::section_raw_range_overflow);
}

void TestMalformedHeaders() {
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put32(data, 0x3CU, 0x82U);
        ExpectCode(data, pe_audit::Code::invalid_pe_offset);
    }
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put32(data, kPeOffset, 0x00004551U);
        ExpectCode(data, pe_audit::Code::invalid_pe_signature);
    }
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put32(data, kOptionalOffset + 108U, 17U);
        ExpectCode(data, pe_audit::Code::too_many_data_directories);
    }
    {
        std::vector<std::uint8_t> data = MakeValidPe32Plus();
        Put16(data, 0U, 0x4D5AU);
        ExpectCode(data, pe_audit::Code::invalid_dos_magic);
    }
}

void TestTruncatedInputs() {
    const std::vector<std::uint8_t> valid = MakeValidPe32Plus();
    for (std::size_t length = 0; length < valid.size(); ++length) {
        std::vector<std::uint8_t> truncated(valid.begin(),
                                            valid.begin() +
                                                static_cast<std::ptrdiff_t>(length));
        CHECK(!pe_audit::Audit(truncated).ok());
    }
}

void TestRandomSingleByteMutations() {
    const std::vector<std::uint8_t> valid = MakeValidPe32Plus();
    std::uint32_t state = 0x13579BDFU;
    for (std::size_t iteration = 0; iteration < 2000U; ++iteration) {
        state = state * 1664525U + 1013904223U;
        const std::size_t offset =
            static_cast<std::size_t>(state) % valid.size();
        std::vector<std::uint8_t> mutated = valid;
        mutated[offset] ^= static_cast<std::uint8_t>(state >> 24U);
        (void)pe_audit::Audit(mutated);
    }
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"sha256_known_vectors", &TestSha256KnownVectors},
        {"valid_signed_pe32plus", &TestValidSignedPe32Plus},
        {"authenticode_digest_exclusions", &TestAuthenticodeDigestExclusions},
        {"certificate_section_overlap", &TestCertificateSectionOverlap},
        {"certificate_tail_smuggling", &TestCertificateTailSmuggling},
        {"certificate_chain_validation", &TestCertificateChainValidation},
        {"multiple_certificate_chain_entries",
         &TestMultipleCertificateChainEntries},
        {"zero_length_relocation_block", &TestZeroLengthRelocationBlock},
        {"relocation_block_beyond_directory",
         &TestRelocationBlockBeyondDirectory},
        {"relocation_block_alignment", &TestRelocationBlockAlignment},
        {"relocation_overwrites_headers", &TestRelocationOverwritesHeaders},
        {"relocation_patch_width", &TestRelocationPatchWidthOutOfBounds},
        {"delay_load_path_traversal", &TestDelayLoadPathTraversal},
        {"delay_load_absolute_path", &TestDelayLoadAbsolutePath},
        {"delay_load_executable_iat", &TestDelayLoadExecutableIat},
        {"delay_load_read_only_iat", &TestDelayLoadReadOnlyIat},
        {"delay_load_field_outside_section",
         &TestDelayLoadFieldOutsideSection},
        {"delay_load_non_rva_mode", &TestDelayLoadNonRvaMode},
        {"section_raw_overlap", &TestSectionRawOverlap},
        {"section_virtual_overlap", &TestSectionVirtualOverlap},
        {"section_raw_wrap", &TestSectionRawWrap},
        {"malformed_headers", &TestMalformedHeaders},
        {"truncated_inputs", &TestTruncatedInputs},
        {"random_single_byte_mutations", &TestRandomSingleByteMutations},
    };

    for (const TestCase& test : tests) {
        const int before = g_failures;
        test.function();
        if (g_failures == before) {
            std::cout << "PASS " << test.name << '\n';
        } else {
            std::cout << "FAIL " << test.name << '\n';
        }
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All checks passed\n";
    return 0;
}
