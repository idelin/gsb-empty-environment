#include "macho_audit/audit.hpp"

#include "detail/sha256.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using macho_audit::AuditReport;
using macho_audit::IssueCode;
namespace detail = macho_audit::detail;

constexpr std::uint32_t kCpuTypeX86_64 = 0x01000007U;
constexpr std::uint32_t kCpuSubtypeX86_64 = 3U;
constexpr std::uint32_t kCpuTypeArm64 = 0x0100000CU;
constexpr std::uint32_t kCpuSubtypeArm64 = 0U;

constexpr std::uint32_t kCsHard = 0x00000100U;
constexpr std::uint32_t kCsKill = 0x00000200U;
constexpr std::uint32_t kCsAdhoc = 0x00000002U;

constexpr std::size_t kTextSize = 4096U;
constexpr std::size_t kHashOffset = 352U;
constexpr std::size_t kCodeDirectoryLength = 384U;
constexpr std::size_t kIdentifierOffset = 88U;
constexpr std::uint32_t kSpecialSlots = 7U;
constexpr std::uint32_t kPageSizeExponent = 12U;

int g_failures = 0;

void expect(bool condition, const char* expression, const char* test,
            int line) {
    if (!condition) {
        std::cerr << "FAIL " << test << ":" << line << ": " << expression
                  << '\n';
        ++g_failures;
    }
}

#define EXPECT(condition) \
    expect((condition), #condition, __func__, __LINE__)

void put_be32(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
    bytes[offset + 1] =
        static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 2] =
        static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 3] = static_cast<std::uint8_t>(value & 0xffU);
}

void put_be64(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint64_t value) {
    for (std::size_t index = 0; index < 8U; ++index) {
        const std::size_t shift = (7U - index) * 8U;
        bytes[offset + index] =
            static_cast<std::uint8_t>((value >> shift) & 0xffU);
    }
}

void put_le32(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xffU);
    bytes[offset + 1] =
        static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 2] =
        static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 3] =
        static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

void put_le64(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint64_t value) {
    for (std::size_t index = 0; index < 8U; ++index) {
        const std::size_t shift = index * 8U;
        bytes[offset + index] =
            static_cast<std::uint8_t>((value >> shift) & 0xffU);
    }
}

void put_name(std::vector<std::uint8_t>& bytes, std::size_t offset,
              const char* name) {
    const std::size_t length = std::strlen(name);
    for (std::size_t index = 0; index < length && index < 16U; ++index) {
        bytes[offset + index] =
            static_cast<std::uint8_t>(static_cast<unsigned char>(name[index]));
    }
}

std::size_t align_up(std::size_t value, std::size_t alignment) {
    const std::size_t remainder = value % alignment;
    return remainder == 0U ? value : value + alignment - remainder;
}

std::vector<std::uint8_t> blob(std::uint32_t magic,
                               const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> result(8U + payload.size(), 0U);
    put_be32(result, 0U, magic);
    put_be32(result, 4U, static_cast<std::uint32_t>(result.size()));
    if (!payload.empty()) {
        std::copy(payload.begin(), payload.end(), result.begin() + 8);
    }
    return result;
}

struct Layout {
    std::vector<std::uint8_t> bytes;
    std::uint32_t cpu_type{0};
    std::uint32_t cpu_subtype{0};
    std::size_t super_offset{0};
    std::size_t super_size{0};
    std::size_t code_directory_offset{0};
    std::size_t requirements_offset{0};
    std::size_t entitlements_offset{0};
    std::size_t entitlements_payload_offset{0};
    std::size_t der_entitlements_offset{0};
};

struct SliceOptions {
    std::uint32_t cpu_type{kCpuTypeX86_64};
    std::uint32_t cpu_subtype{kCpuSubtypeX86_64};
    std::uint32_t flags{kCsHard | kCsKill};
    std::string entitlements;
    bool include_der{false};
    std::vector<std::uint8_t> der_payload;
};

Layout make_slice(const SliceOptions& options) {
    const std::string default_entitlements =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<plist version=\"1.0\"><dict>"
        "<key>com.apple.security.app-sandbox</key><true/>"
        "</dict></plist>";
    const std::string& xml =
        options.entitlements.empty() ? default_entitlements
                                     : options.entitlements;

    std::vector<std::uint8_t> requirements(12U, 0U);
    put_be32(requirements, 0U, 0xFADE0C01U);
    put_be32(requirements, 4U, 12U);

    std::vector<std::uint8_t> entitlement_blob =
        blob(0xFADE7171U,
             std::vector<std::uint8_t>(xml.begin(), xml.end()));
    std::vector<std::uint8_t> der_blob =
        options.include_der
            ? blob(0xFADE7172U, options.der_payload)
            : std::vector<std::uint8_t>{};

    const std::uint32_t blob_count =
        options.include_der ? 4U : 3U;
    const std::size_t super_header =
        12U + static_cast<std::size_t>(blob_count) * 8U;
    const std::size_t requirements_offset = super_header;
    const std::size_t code_directory_offset =
        requirements_offset + requirements.size();
    const std::size_t entitlements_offset =
        code_directory_offset + kCodeDirectoryLength;
    const std::size_t der_entitlements_offset =
        entitlements_offset + entitlement_blob.size();
    const std::size_t super_size =
        der_entitlements_offset +
        (options.include_der ? der_blob.size() : 0U);

    std::vector<std::uint8_t> text(kTextSize, 0U);
    put_le32(text, 0U, 0xFEEDFACFU);
    put_le32(text, 4U, options.cpu_type);
    put_le32(text, 8U, options.cpu_subtype);
    put_le32(text, 12U, 2U);
    put_le32(text, 16U, 3U);
    put_le32(text, 20U, 160U);

    constexpr std::size_t text_command = 32U;
    put_le32(text, text_command, 0x19U);
    put_le32(text, text_command + 4U, 72U);
    put_name(text, text_command + 8U, "__TEXT");
    put_le64(text, text_command + 24U, 0x100000000ULL);
    put_le64(text, text_command + 32U, static_cast<std::uint64_t>(kTextSize));
    put_le64(text, text_command + 40U, 0U);
    put_le64(text, text_command + 48U,
             static_cast<std::uint64_t>(kTextSize));
    put_le32(text, text_command + 56U, 5U);
    put_le32(text, text_command + 60U, 5U);

    constexpr std::size_t linkedit_command = text_command + 72U;
    put_le32(text, linkedit_command, 0x19U);
    put_le32(text, linkedit_command + 4U, 72U);
    put_name(text, linkedit_command + 8U, "__LINKEDIT");
    put_le64(text, linkedit_command + 24U,
             0x100000000ULL + static_cast<std::uint64_t>(kTextSize));
    put_le64(text, linkedit_command + 32U,
             static_cast<std::uint64_t>(super_size));
    put_le64(text, linkedit_command + 40U,
             static_cast<std::uint64_t>(kTextSize));
    put_le64(text, linkedit_command + 48U,
             static_cast<std::uint64_t>(super_size));
    put_le32(text, linkedit_command + 56U, 1U);
    put_le32(text, linkedit_command + 60U, 1U);

    constexpr std::size_t signature_command = linkedit_command + 72U;
    put_le32(text, signature_command, 0x1DU);
    put_le32(text, signature_command + 4U, 16U);
    put_le32(text, signature_command + 8U,
             static_cast<std::uint32_t>(kTextSize));
    put_le32(text, signature_command + 12U,
             static_cast<std::uint32_t>(super_size));

    const detail::Digest text_digest =
        detail::sha256(text.data(), text.size());
    const detail::Digest requirements_digest =
        detail::sha256(requirements.data(), requirements.size());
    const detail::Digest entitlements_digest =
        detail::sha256(entitlement_blob.data(), entitlement_blob.size());
    detail::Digest der_digest{};
    if (options.include_der) {
        der_digest = detail::sha256(der_blob.data(), der_blob.size());
    }

    std::vector<std::uint8_t> code_directory(kCodeDirectoryLength, 0U);
    put_be32(code_directory, 0U, 0xFADE0C02U);
    put_be32(code_directory, 4U,
             static_cast<std::uint32_t>(kCodeDirectoryLength));
    put_be32(code_directory, 8U, 0x20400U);
    put_be32(code_directory, 12U, options.flags);
    put_be32(code_directory, 16U, static_cast<std::uint32_t>(kHashOffset));
    put_be32(code_directory, 20U,
             static_cast<std::uint32_t>(kIdentifierOffset));
    put_be32(code_directory, 24U, kSpecialSlots);
    put_be32(code_directory, 28U, 1U);
    put_be32(code_directory, 32U, static_cast<std::uint32_t>(kTextSize));
    code_directory[36U] = 32U;
    code_directory[37U] = 2U;
    code_directory[38U] = 0U;
    code_directory[39U] = kPageSizeExponent;
    put_be64(code_directory, 56U, static_cast<std::uint64_t>(kTextSize));

    constexpr char identifier[] = "com.example.macho-audit";
    std::copy(identifier, identifier + sizeof(identifier),
              code_directory.begin() +
                  static_cast<std::ptrdiff_t>(kIdentifierOffset));

    const std::size_t requirements_slot =
        kHashOffset - 2U * 32U;
    const std::size_t entitlements_slot =
        kHashOffset - 5U * 32U;
    const std::size_t der_slot = kHashOffset - 7U * 32U;
    std::copy(requirements_digest.begin(), requirements_digest.end(),
              code_directory.begin() +
                  static_cast<std::ptrdiff_t>(requirements_slot));
    std::copy(entitlements_digest.begin(), entitlements_digest.end(),
              code_directory.begin() +
                  static_cast<std::ptrdiff_t>(entitlements_slot));
    if (options.include_der) {
        std::copy(der_digest.begin(), der_digest.end(),
                  code_directory.begin() +
                      static_cast<std::ptrdiff_t>(der_slot));
    }
    std::copy(text_digest.begin(), text_digest.end(),
              code_directory.begin() +
                  static_cast<std::ptrdiff_t>(kHashOffset));

    std::vector<std::uint8_t> superblob(super_size, 0U);
    put_be32(superblob, 0U, 0xFADE0CC0U);
    put_be32(superblob, 4U, static_cast<std::uint32_t>(super_size));
    put_be32(superblob, 8U, blob_count);
    put_be32(superblob, 12U, 0U);
    put_be32(superblob, 16U,
             static_cast<std::uint32_t>(code_directory_offset));
    put_be32(superblob, 20U, 2U);
    put_be32(superblob, 24U,
             static_cast<std::uint32_t>(requirements_offset));
    put_be32(superblob, 28U, 5U);
    put_be32(superblob, 32U,
             static_cast<std::uint32_t>(entitlements_offset));
    if (options.include_der) {
        put_be32(superblob, 36U, 7U);
        put_be32(superblob, 40U,
                 static_cast<std::uint32_t>(der_entitlements_offset));
    }
    std::copy(code_directory.begin(), code_directory.end(),
              superblob.begin() +
                  static_cast<std::ptrdiff_t>(code_directory_offset));
    std::copy(requirements.begin(), requirements.end(),
              superblob.begin() +
                  static_cast<std::ptrdiff_t>(requirements_offset));
    std::copy(entitlement_blob.begin(), entitlement_blob.end(),
              superblob.begin() +
                  static_cast<std::ptrdiff_t>(entitlements_offset));
    if (options.include_der) {
        std::copy(der_blob.begin(), der_blob.end(),
                  superblob.begin() +
                      static_cast<std::ptrdiff_t>(der_entitlements_offset));
    }

    Layout result;
    result.bytes.assign(kTextSize + super_size, 0U);
    std::copy(text.begin(), text.end(), result.bytes.begin());
    std::copy(superblob.begin(), superblob.end(),
              result.bytes.begin() +
                  static_cast<std::ptrdiff_t>(kTextSize));
    result.cpu_type = options.cpu_type;
    result.cpu_subtype = options.cpu_subtype;
    result.super_offset = kTextSize;
    result.super_size = super_size;
    result.code_directory_offset =
        kTextSize + code_directory_offset;
    result.requirements_offset = kTextSize + requirements_offset;
    result.entitlements_offset = kTextSize + entitlements_offset;
    result.entitlements_payload_offset =
        result.entitlements_offset + 8U;
    result.der_entitlements_offset =
        kTextSize + der_entitlements_offset;
    return result;
}

struct FatLayout {
    std::vector<std::uint8_t> bytes;
    bool fat64{false};
    std::size_t first_offset{0};
    std::size_t second_offset{0};
    std::size_t first_size_field{0};
};

FatLayout make_fat(const Layout& first, const Layout& second,
                   bool fat64) {
    const std::size_t table_end = 8U + 2U * 32U;
    const std::size_t first_offset = align_up(table_end, kTextSize);
    const std::size_t second_offset =
        align_up(first_offset + first.bytes.size(), kTextSize);
    const std::size_t total = second_offset + second.bytes.size();

    FatLayout result;
    result.bytes.assign(total, 0U);
    result.fat64 = fat64;
    result.first_offset = first_offset;
    result.second_offset = second_offset;
    put_be32(result.bytes, 0U, fat64 ? 0xCAFEBABFU : 0xCAFEBABEU);
    put_be32(result.bytes, 4U, 2U);

    const std::size_t first_entry = 8U;
    put_be32(result.bytes, first_entry, first.cpu_type);
    put_be32(result.bytes, first_entry + 4U, first.cpu_subtype);
    if (fat64) {
        result.first_size_field = first_entry + 16U;
        put_be64(result.bytes, first_entry + 8U,
                 static_cast<std::uint64_t>(first_offset));
        put_be64(result.bytes, first_entry + 16U,
                 static_cast<std::uint64_t>(first.bytes.size()));
        put_be32(result.bytes, first_entry + 24U, 12U);
    } else {
        result.first_size_field = first_entry + 12U;
        put_be32(result.bytes, first_entry + 8U,
                 static_cast<std::uint32_t>(first_offset));
        put_be32(result.bytes, first_entry + 12U,
                 static_cast<std::uint32_t>(first.bytes.size()));
        put_be32(result.bytes, first_entry + 16U, 12U);
    }

    const std::size_t second_entry = 8U + 32U;
    put_be32(result.bytes, second_entry, second.cpu_type);
    put_be32(result.bytes, second_entry + 4U, second.cpu_subtype);
    if (fat64) {
        put_be64(result.bytes, second_entry + 8U,
                 static_cast<std::uint64_t>(second_offset));
        put_be64(result.bytes, second_entry + 16U,
                 static_cast<std::uint64_t>(second.bytes.size()));
        put_be32(result.bytes, second_entry + 24U, 12U);
    } else {
        put_be32(result.bytes, second_entry + 8U,
                 static_cast<std::uint32_t>(second_offset));
        put_be32(result.bytes, second_entry + 12U,
                 static_cast<std::uint32_t>(second.bytes.size()));
        put_be32(result.bytes, second_entry + 16U, 12U);
    }

    std::copy(first.bytes.begin(), first.bytes.end(),
              result.bytes.begin() +
                  static_cast<std::ptrdiff_t>(first_offset));
    std::copy(second.bytes.begin(), second.bytes.end(),
              result.bytes.begin() +
                  static_cast<std::ptrdiff_t>(second_offset));
    return result;
}

bool has_issue(const AuditReport& report, IssueCode code) {
    return std::any_of(
        report.issues.begin(), report.issues.end(),
        [code](const macho_audit::Issue& issue) {
            return issue.code == code;
        });
}

void print_issues(const AuditReport& report) {
    for (const macho_audit::Issue& issue : report.issues) {
        std::cerr << "  " << macho_audit::to_string(issue.code) << " @"
                  << issue.offset << " arch=" << issue.architecture << ": "
                  << issue.detail << '\n';
    }
}

void test_sha256_vectors() {
    const std::vector<std::uint8_t> empty;
    const detail::Digest empty_digest =
        detail::sha256(empty.data(), empty.size());
    EXPECT(detail::hex(empty_digest) ==
           "e3b0c44298fc1c149afbf4c8996fb924"
           "27ae41e4649b934ca495991b7852b855");

    const std::string abc = "abc";
    const detail::Digest abc_digest = detail::sha256(
        reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size());
    EXPECT(detail::hex(abc_digest) ==
           "ba7816bf8f01cfea414140de5dae2223"
           "b00361a396177a9cb410ff61f20015ad");

    const std::string two_blocks =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const detail::Digest two_block_digest = detail::sha256(
        reinterpret_cast<const std::uint8_t*>(two_blocks.data()),
        two_blocks.size());
    EXPECT(detail::hex(two_block_digest) ==
           "248d6a61d20638b8e5c026930c3e6039"
           "a33ce45964ff2167f6ecedd419db06c1");
}

void test_valid_single_architecture() {
    const Layout fixture = make_slice({});
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    if (!report.ok()) {
        print_issues(report);
    }
    EXPECT(report.ok());
    EXPECT(report.error_count() == 0U);
    EXPECT(report.architectures.size() == 1U);
    EXPECT(report.architectures.size() == 1U &&
           report.architectures[0].signature_parsed);
    EXPECT(report.architectures.size() == 1U &&
           report.architectures[0].code_limit == kTextSize);
}

void test_valid_fat_binaries() {
    const Layout x86 = make_slice({});
    SliceOptions arm_options;
    arm_options.cpu_type = kCpuTypeArm64;
    arm_options.cpu_subtype = kCpuSubtypeArm64;
    const Layout arm = make_slice(arm_options);
    const FatLayout fat32 = make_fat(x86, arm, false);
    const FatLayout fat64 = make_fat(x86, arm, true);

    const AuditReport report32 = macho_audit::audit_bytes(fat32.bytes);
    if (!report32.ok()) {
        print_issues(report32);
    }
    EXPECT(report32.ok());
    EXPECT(report32.architectures.size() == 2U);
    const AuditReport report64 = macho_audit::audit_bytes(fat64.bytes);
    if (!report64.ok()) {
        print_issues(report64);
    }
    EXPECT(report64.ok());
    EXPECT(report64.architectures.size() == 2U);
}

void test_fat_slice_overlap() {
    const Layout x86 = make_slice({});
    SliceOptions arm_options;
    arm_options.cpu_type = kCpuTypeArm64;
    arm_options.cpu_subtype = kCpuSubtypeArm64;
    const Layout arm = make_slice(arm_options);
    FatLayout fat = make_fat(x86, arm, false);
    const std::size_t enlarged =
        fat.second_offset - fat.first_offset + 128U;
    put_be32(fat.bytes, fat.first_size_field,
             static_cast<std::uint32_t>(enlarged));
    const AuditReport report = macho_audit::audit_bytes(fat.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::fat_slice_overlap));
}

void test_fat_slice_alignment() {
    const Layout x86 = make_slice({});
    SliceOptions arm_options;
    arm_options.cpu_type = kCpuTypeArm64;
    arm_options.cpu_subtype = kCpuSubtypeArm64;
    const Layout arm = make_slice(arm_options);
    FatLayout fat = make_fat(x86, arm, false);
    const std::size_t second_entry = 8U + 32U;
    put_be32(fat.bytes, second_entry + 16U, 13U);
    const AuditReport report = macho_audit::audit_bytes(fat.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::fat_slice_alignment_invalid));
}

void test_code_limit_tail_smuggling() {
    Layout fixture = make_slice({});
    put_be32(fixture.bytes, fixture.code_directory_offset + 32U,
             static_cast<std::uint32_t>(kTextSize - 256U));
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::code_limit_unsigned_gap));
    EXPECT(has_issue(report, IssueCode::code_limit_mismatch));
}

void test_code_limit64_tail_smuggling() {
    Layout fixture = make_slice({});
    put_be64(fixture.bytes, fixture.code_directory_offset + 56U,
             static_cast<std::uint64_t>(kTextSize - 256U));
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::code_limit_unsigned_gap));
    EXPECT(has_issue(report, IssueCode::code_limit_mismatch));
}

void test_text_page_hash_mismatch() {
    Layout fixture = make_slice({});
    fixture.bytes[0x100U] ^= 0x01U;
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::page_hash_mismatch));
}

void test_entitlements_special_hash_mismatch() {
    Layout fixture = make_slice({});
    fixture.bytes[fixture.entitlements_payload_offset + 20U] ^= 0x20U;
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::special_hash_mismatch));
}

void test_superblob_blob_out_of_bounds() {
    Layout fixture = make_slice({});
    put_be32(fixture.bytes, fixture.code_directory_offset + 4U,
             static_cast<std::uint32_t>(fixture.super_size));
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::blob_out_of_bounds));
}

void test_superblob_index_out_of_bounds() {
    Layout fixture = make_slice({});
    put_be32(fixture.bytes, fixture.super_offset + 16U,
             static_cast<std::uint32_t>(fixture.super_size - 1U));
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::superblob_index_invalid));
}

void test_fat_duplicate_architecture() {
    const Layout x86 = make_slice({});
    const Layout duplicate = make_slice({});
    const FatLayout fat = make_fat(x86, duplicate, false);
    const AuditReport report = macho_audit::audit_bytes(fat.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::fat_duplicate_architecture));
}

void test_adhoc_and_missing_hard_flags() {
    Layout adhoc = make_slice({});
    put_be32(adhoc.bytes, adhoc.code_directory_offset + 12U,
             kCsAdhoc | kCsKill);
    const AuditReport adhoc_report =
        macho_audit::audit_bytes(adhoc.bytes);
    EXPECT(!adhoc_report.ok());
    EXPECT(has_issue(adhoc_report, IssueCode::adhoc_signature));
    EXPECT(has_issue(adhoc_report, IssueCode::hardened_flag_missing));
}

void test_get_task_allow_xml_and_der() {
    SliceOptions xml_options;
    xml_options.entitlements =
        "<?xml version=\"1.0\"?><plist><dict>"
        "<key>get-task-allow</key><true/>"
        "</dict></plist>";
    const Layout xml_fixture = make_slice(xml_options);
    const AuditReport xml_report =
        macho_audit::audit_bytes(xml_fixture.bytes);
    EXPECT(!xml_report.ok());
    EXPECT(has_issue(xml_report, IssueCode::get_task_allow_enabled));

    SliceOptions der_options;
    der_options.include_der = true;
    const std::string key = "get-task-allow";
    der_options.der_payload.assign(key.begin(), key.end());
    der_options.der_payload.push_back(0x01U);
    der_options.der_payload.push_back(0x01U);
    der_options.der_payload.push_back(0xffU);
    const Layout der_fixture = make_slice(der_options);
    const AuditReport der_report =
        macho_audit::audit_bytes(der_fixture.bytes);
    EXPECT(!der_report.ok());
    EXPECT(has_issue(der_report, IssueCode::get_task_allow_enabled));
}

void test_load_commands_out_of_bounds() {
    Layout fixture = make_slice({});
    put_le32(fixture.bytes, 20U, 0x10000U);
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report,
                     IssueCode::mach_load_commands_out_of_bounds));
}

void test_segment_overlap() {
    Layout fixture = make_slice({});
    put_le64(fixture.bytes, 32U + 48U,
             static_cast<std::uint64_t>(kTextSize + 1U));
    const AuditReport report = macho_audit::audit_bytes(fixture.bytes);
    EXPECT(!report.ok());
    EXPECT(has_issue(report, IssueCode::segment_overlap));
}

void test_all_truncated_prefixes_are_rejected() {
    const Layout fixture = make_slice({});
    bool all_rejected = true;
    for (std::size_t size = 0; size < fixture.bytes.size(); ++size) {
        const std::vector<std::uint8_t> prefix(
            fixture.bytes.begin(),
            fixture.bytes.begin() + static_cast<std::ptrdiff_t>(size));
        const AuditReport report = macho_audit::audit_bytes(prefix);
        if (report.ok()) {
            all_rejected = false;
            break;
        }
    }
    EXPECT(all_rejected);
}

}  // namespace

int main() {
    test_sha256_vectors();
    test_valid_single_architecture();
    test_valid_fat_binaries();
    test_fat_slice_overlap();
    test_fat_slice_alignment();
    test_code_limit_tail_smuggling();
    test_code_limit64_tail_smuggling();
    test_text_page_hash_mismatch();
    test_entitlements_special_hash_mismatch();
    test_superblob_blob_out_of_bounds();
    test_superblob_index_out_of_bounds();
    test_fat_duplicate_architecture();
    test_adhoc_and_missing_hard_flags();
    test_get_task_allow_xml_and_der();
    test_load_commands_out_of_bounds();
    test_segment_overlap();
    test_all_truncated_prefixes_are_rejected();

    if (g_failures != 0) {
        std::cerr << g_failures << " assertion(s) failed\n";
        return 1;
    }
    std::cout << "all macho_audit tests passed\n";
    return 0;
}
