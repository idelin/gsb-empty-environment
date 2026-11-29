#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "dotnet_audit/dotnet_audit.hpp"
#include "dotnet_audit/detail/compressed_int.hpp"
#include "test_fixture.hpp"

namespace {

using dotnet_audit::AuditPolicy;
using dotnet_audit::AuditReport;
using dotnet_audit::Sha256Digest;
using dotnet_audit::audit_assembly;
using dotnet_audit::has_finding;
using dotnet_audit::sha256;
using dotnet_audit::test::FixtureBuilder;
using dotnet_audit::test::FixtureOptions;
namespace fc = dotnet_audit::finding_code;
namespace detail = dotnet_audit::detail;

uint32_t read_u32_le(const std::vector<uint8_t>& buf, std::size_t offset) {
    return static_cast<uint32_t>(buf[offset]) |
           (static_cast<uint32_t>(buf[offset + 1u]) << 8) |
           (static_cast<uint32_t>(buf[offset + 2u]) << 16) |
           (static_cast<uint32_t>(buf[offset + 3u]) << 24);
}

int g_tests = 0;
int g_failures = 0;

void check(bool condition, const std::string& name) {
    ++g_tests;
    if (condition) {
        return;
    }
    ++g_failures;
    std::printf("FAIL: %s\n", name.c_str());
}

std::size_t stream_header(const dotnet_audit::test::Fixture& f,
                          const std::string& name) {
    for (const auto& entry : f.stream_headers) {
        if (entry.first == name) {
            return entry.second;
        }
    }
    return 0;
}

AuditPolicy strict_policy() {
    AuditPolicy policy;
    policy.require_strong_name = true;
    policy.require_il_only = true;
    return policy;
}

void test_valid_pe32_plus_passes() {
    auto f = FixtureBuilder().build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(report.ok(), "valid PE32+ strong-named assembly passes");
    check(report.info.pe32_plus, "PE32+ magic recorded");
    check(report.info.cor20_cb == 72u, "cb == 72 recorded");
    check((report.info.cor20_flags &
           dotnet_audit::kComImageFlagsStrongNameSigned) != 0u,
          "strong-name flag recorded");
    check(report.info.stream_count == 4u, "four streams recorded");
    check(report.info.table_row_counts[0x00] == 1u,
          "Module row count recorded");
    check(report.info.table_row_counts[0x20] == 1u,
          "Assembly row count recorded");
    check(report.info.has_public_key, "public key parsed");
}

void test_valid_pe32_passes() {
    FixtureOptions options;
    options.pe32_plus = false;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(report.ok(), "valid PE32 strong-named assembly passes");
    check(!report.info.pe32_plus, "PE32 magic recorded");
}

void test_wide_heaps_pass() {
    FixtureOptions options;
    options.wide_heaps = true;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(report.ok(), "4-byte heap indices (HeapSizes=0x07) pass");
}

void test_strings_blob_stream_overlap() {
    auto f = FixtureBuilder().build();
    const std::size_t blob_hdr = stream_header(f, "#Blob");
    const std::size_t strings_hdr = stream_header(f, "#Strings");
    const std::size_t strings_offset_field =
        f.metadata_offset + strings_hdr;
    const uint32_t strings_offset =
        read_u32_le(f.image, strings_offset_field);
    dotnet_audit::test::put_u32(
        f.image, f.metadata_offset + blob_hdr, strings_offset);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdStreamOverlap),
          "#Strings/#Blob physical overlap rejected");
}

void test_dual_table_streams() {
    FixtureOptions options;
    options.add_minus_stream = true;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdDualTableStream),
          "simultaneous #~ and #- rejected");
}

void test_methoddef_string_index_out_of_bounds() {
    auto f = FixtureBuilder().build();
    dotnet_audit::test::put_u16(f.image, f.methoddef_name_index_offset,
                                0xFFFFu);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdStringIndex),
          "MethodDef #Strings OOB index rejected");
}

void test_methoddef_string_missing_nul() {
    auto f = FixtureBuilder().build();
    const std::size_t strings_hdr = stream_header(f, "#Strings");
    const std::size_t size_field =
        f.metadata_offset + strings_hdr + 4u;
    const uint32_t strings_size = read_u32_le(f.image, size_field);
    for (uint32_t i = 1u; i < strings_size; ++i) {
        f.image[f.strings_stream_file_offset + i] =
            static_cast<uint8_t>('X');
    }
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdStringIndex),
          "#Strings entry without NUL terminator rejected");
}

void test_blob_compressed_length_overrun() {
    auto f = FixtureBuilder().build();
    // The PublicKey blob is the last blob in the heap. Its real length (160)
    // uses a 2-byte compressed encoding. Rewrite it to claim 0x3FFF bytes,
    // which must run past the #Blob stream end.
    f.image[f.blob_pk_length_offset] = 0xBFu;
    f.image[f.blob_pk_length_offset + 1u] = 0xFFu;
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdBlobCompressed),
          "blob compressed length overrunning stream end rejected");
}

void test_blob_index_out_of_bounds() {
    auto f = FixtureBuilder().build();
    dotnet_audit::test::put_u16(f.image, f.methoddef_sig_index_offset,
                                0xFFFFu);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdBlobIndex),
          "MethodDef #Blob OOB index rejected");
}

void test_zero_strong_name_delayed_sign() {
    FixtureOptions options;
    options.zero_strong_name = true;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(has_finding(report, fc::kSnAllZero),
          "all-zero StrongNameSignature delayed-sign placeholder rejected");
}

void test_ilonly_cleared() {
    FixtureOptions options;
    options.il_only = false;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(has_finding(report, fc::kPolicyIlOnly),
          "ILONLY cleared (mixed native) rejected");
}

void test_native_entry_point_flag() {
    FixtureOptions options;
    options.native_entry_point = true;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(has_finding(report, fc::kPolicyNativeEntryPoint),
          "NATIVE_ENTRYPOINT flag rejected under pure-managed policy");
}

void test_strong_name_size_too_small() {
    auto f = FixtureBuilder().build();
    dotnet_audit::test::put_u32(f.image, f.strong_name_size_field, 64u);
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(has_finding(report, fc::kSnSize),
          "StrongNameSignature smaller than 128 bytes rejected");
}

void test_strong_name_overlaps_metadata() {
    auto f = FixtureBuilder().build();
    // Repoint the StrongName RVA at the BSJB metadata root.
    dotnet_audit::test::put_u32(f.image, f.strong_name_rva_field,
                                f.metadata_rva);
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(has_finding(report, fc::kSnOverlap) ||
              has_finding(report, fc::kSnRva),
          "StrongName overlapping metadata rejected");
}

void test_strong_name_flag_clear_with_policy() {
    FixtureOptions options;
    options.strong_name_signed = false;
    auto f = FixtureBuilder(options).build();
    const AuditReport report = audit_assembly(f.image, strict_policy());
    check(has_finding(report, fc::kSnNotSigned),
          "unsigned assembly rejected when policy requires strong name");
}

void test_public_key_whitelist_enforced() {
    auto f = FixtureBuilder().build();
    const Sha256Digest actual =
        sha256(f.public_key_blob.data(), f.public_key_blob.size());

    AuditPolicy allowed = strict_policy();
    allowed.enforce_public_key_whitelist = true;
    allowed.allowed_public_key_hashes.push_back(actual);
    check(audit_assembly(f.image, allowed).ok(),
          "matching public key whitelist accepted");

    AuditPolicy blocked = strict_policy();
    blocked.enforce_public_key_whitelist = true;
    Sha256Digest wrong{};
    wrong.fill(0xCDu);
    blocked.allowed_public_key_hashes.push_back(wrong);
    const AuditReport blocked_report = audit_assembly(f.image, blocked);
    check(has_finding(blocked_report, fc::kSnWhitelist),
          "non-whitelisted public key rejected");
}

void test_section_overlap_rejected() {
    auto f = FixtureBuilder().build();
    const std::size_t second = f.section_table_begin + 40u;
    f.image[second] = '.';
    f.image[second + 1u] = 'd';
    f.image[second + 2u] = 'a';
    f.image[second + 3u] = 't';
    f.image[second + 4u] = 'a';
    dotnet_audit::test::put_u32(f.image, second + 8u, 0x100u);
    dotnet_audit::test::put_u32(f.image, second + 12u, 0x4000u);
    dotnet_audit::test::put_u32(f.image, second + 16u, 0x200u);
    dotnet_audit::test::put_u32(f.image, second + 20u, 0x300u);
    dotnet_audit::test::put_u32(f.image, second + 36u, 0xC0000040u);
    dotnet_audit::test::put_u16(f.image, 0x80u + 4u + 2u, 2u);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kPeSectionOverlap),
          "overlapping section raw ranges rejected");
}

void test_truncated_and_bad_signatures() {
    auto f = FixtureBuilder().build();
    std::vector<uint8_t> truncated(f.image.begin(),
                                   f.image.begin() + 64);
    check(has_finding(audit_assembly(truncated), fc::kPeTruncated),
          "truncated image rejected");

    std::vector<uint8_t> bad_mz = f.image;
    bad_mz[0u] = 'Z';
    check(has_finding(audit_assembly(bad_mz), fc::kPeDosSignature),
          "bad MZ magic rejected");

    std::vector<uint8_t> bad_pe = f.image;
    dotnet_audit::test::put_u32(bad_pe, 0x80u, 0xDEADBEEFu);
    check(has_finding(audit_assembly(bad_pe), fc::kPeSignature),
          "bad PE signature rejected");

    std::vector<uint8_t> bad_bsjb = f.image;
    dotnet_audit::test::put_u32(bad_bsjb, f.metadata_offset,
                                0xDEADBEEFu);
    check(has_finding(audit_assembly(bad_bsjb), fc::kMdBsjbSignature),
          "bad BSJB magic rejected");
}

void test_cor20_cb_must_be_72() {
    auto f = FixtureBuilder().build();
    dotnet_audit::test::put_u32(f.image, f.cor20_offset, 71u);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kPeCor20Cb),
          "IMAGE_COR20_HEADER cb != 72 rejected");
}

void test_tilde_stream_size_mismatch() {
    auto f = FixtureBuilder().build();
    const uint32_t current =
        read_u32_le(f.image, f.tilde_stream_size_field);
    dotnet_audit::test::put_u32(f.image, f.tilde_stream_size_field,
                                current + 1u);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdTableSizeMismatch),
          "undeclared trailing #~ bytes rejected");
}

void test_stream_out_of_metadata_bounds() {
    auto f = FixtureBuilder().build();
    const std::size_t blob_hdr =
        f.metadata_offset + stream_header(f, "#Blob");
    dotnet_audit::test::put_u32(f.image, blob_hdr + 4u, 0xFFFFFFFFu);
    const AuditReport report = audit_assembly(f.image);
    check(has_finding(report, fc::kMdStreamOutOfBounds),
          "stream size wrapping / exceeding metadata rejected");
}

void test_compressed_integer_canonicality() {
    {
        const uint8_t data[] = {0x03u};
        const auto r = detail::decode_compressed_uint(data, 1);
        check(r.valid && r.canonical && r.value == 3u &&
                  r.bytes_consumed == 1u,
              "1-byte compressed int decodes");
    }
    {
        // Value 3 encoded with two bytes; canonical form is a single byte.
        const uint8_t data[] = {0x80u, 0x03u};
        const auto r = detail::decode_compressed_uint(data, 2);
        check(!r.valid, "non-canonical 2-byte encoding rejected");
    }
    {
        // 0x80 0x80 -> 128, the smallest value that legitimately needs 2 bytes.
        const uint8_t canonical[] = {0x80u, 0x80u};
        const auto rc = detail::decode_compressed_uint(canonical, 2);
        check(rc.valid && rc.value == 128u && rc.bytes_consumed == 2u,
              "canonical 2-byte boundary value accepted");
    }
    {
        const uint8_t data[] = {0xC0u, 0x00u, 0x00u, 0x80u};
        const auto r = detail::decode_compressed_uint(data, 4);
        check(!r.valid, "non-canonical 4-byte encoding rejected");
    }
    {
        const uint8_t data[] = {0xBFu, 0xFFu};
        const auto r = detail::decode_compressed_uint(data, 2);
        check(r.valid && r.value == 16383u && r.bytes_consumed == 2u,
              "max 2-byte compressed int decodes");
    }
    {
        const uint8_t data[] = {0xFFu};
        const auto r = detail::decode_compressed_uint(data, 1);
        check(!r.valid, "truncated 4-byte compressed int rejected");
    }
    {
        const uint8_t data[] = {0xE0u, 0x00u, 0x00u, 0x00u};
        const auto r = detail::decode_compressed_uint(data, 4);
        check(!r.valid, "0b111 prefix compressed int rejected");
    }
}

void test_sha256_known_vectors() {
    {
        const Sha256Digest digest = sha256(nullptr, 0u);
        static const uint8_t kExpected[] = {
            0xe3u, 0xb0u, 0xc4u, 0x42u, 0x98u, 0xfcu, 0x1cu, 0x14u,
            0x9au, 0xfbu, 0xf4u, 0xc8u, 0x99u, 0x6fu, 0xb9u, 0x24u,
            0x27u, 0xaeu, 0x41u, 0xe4u, 0x64u, 0x9bu, 0x93u, 0x4cu,
            0xa4u, 0x95u, 0x99u, 0x1bu, 0x78u, 0x52u, 0xb8u, 0x55u};
        check(std::memcmp(digest.data(), kExpected, 32u) == 0,
              "SHA-256 empty string vector");
    }
    {
        const char* abc = "abc";
        const Sha256Digest digest =
            sha256(reinterpret_cast<const uint8_t*>(abc), 3u);
        static const uint8_t kExpected[] = {
            0xbau, 0x78u, 0x16u, 0xbfu, 0x8fu, 0x01u, 0xcfu, 0xeau,
            0x41u, 0x41u, 0x40u, 0xdeu, 0x5du, 0xaeu, 0x22u, 0x23u,
            0xb0u, 0x03u, 0x61u, 0xa3u, 0x96u, 0x17u, 0x7au, 0x9cu,
            0xb4u, 0x10u, 0xffu, 0x61u, 0xf2u, 0x00u, 0x15u, 0xadu};
        check(std::memcmp(digest.data(), kExpected, 32u) == 0,
              "SHA-256 abc vector");
    }
    {
        std::vector<uint8_t> million(1000000u, static_cast<uint8_t>('a'));
        const Sha256Digest digest = sha256(million);
        static const uint8_t kExpected[] = {
            0xcdu, 0xc7u, 0x6eu, 0x5cu, 0x99u, 0x14u, 0xfbu, 0x92u,
            0x81u, 0xa1u, 0xc7u, 0xe2u, 0x84u, 0xd7u, 0x3eu, 0x67u,
            0xf1u, 0x80u, 0x9au, 0x48u, 0xa4u, 0x97u, 0x20u, 0x0eu,
            0x04u, 0x6du, 0x39u, 0xccu, 0xc7u, 0x11u, 0x2cu, 0xd0u};
        check(std::memcmp(digest.data(), kExpected, 32u) == 0,
              "SHA-256 one-million-a vector");
    }
}

}  // namespace

int main() {
    test_valid_pe32_plus_passes();
    test_valid_pe32_passes();
    test_wide_heaps_pass();
    test_strings_blob_stream_overlap();
    test_dual_table_streams();
    test_methoddef_string_index_out_of_bounds();
    test_methoddef_string_missing_nul();
    test_blob_compressed_length_overrun();
    test_blob_index_out_of_bounds();
    test_zero_strong_name_delayed_sign();
    test_ilonly_cleared();
    test_native_entry_point_flag();
    test_strong_name_size_too_small();
    test_strong_name_overlaps_metadata();
    test_strong_name_flag_clear_with_policy();
    test_public_key_whitelist_enforced();
    test_section_overlap_rejected();
    test_truncated_and_bad_signatures();
    test_cor20_cb_must_be_72();
    test_tilde_stream_size_mismatch();
    test_stream_out_of_metadata_bounds();
    test_compressed_integer_canonicality();
    test_sha256_known_vectors();

    std::printf("%d tests, %d failures\n", g_tests, g_failures);
    return g_failures == 0 ? 0 : 1;
}
