#include "peauth/authenticode.hpp"
#include "peauth/asn1.hpp"
#include "peauth/sha256.hpp"

#include "pe_fixture.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void reportFailure(const char* file, int line, const char* expression) {
    ++g_failures;
    std::cerr << "  FAIL " << file << ':' << line << "  " << expression << '\n';
}

#define CHECK(condition)                                                                \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(condition)) {                                                             \
            reportFailure(__FILE__, __LINE__, #condition);                             \
        }                                                                              \
    } while (false)

#define CHECK_EQ(actual, expected)                                                     \
    do {                                                                               \
        ++g_checks;                                                                    \
        const auto check_actual_ = (actual);                                           \
        const auto check_expected_ = (expected);                                      \
        if (!(check_actual_ == check_expected_)) {                                     \
            std::cerr << "  FAIL " << __FILE__ << ':' << __LINE__ << "  " #actual      \
                      " == " #expected "  (got " << static_cast<long long>(check_actual_) \
                      << ", expected " << static_cast<long long>(check_expected_) << ")\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (false)

using peauth::testutil::ByteVec;
using peauth::testutil::Fixture;
using peauth::testutil::FixtureOptions;
using peauth::testutil::SectionSpec;

ByteVec patternBytes(std::size_t length, std::uint8_t seed) {
    ByteVec bytes(length);
    for (std::size_t i = 0; i < length; ++i) {
        bytes[i] = static_cast<std::uint8_t>(seed + static_cast<unsigned>(i) * 17u);
    }
    return bytes;
}

std::vector<SectionSpec> twoSections() {
    SectionSpec text;
    text.name = ".text";
    text.raw = patternBytes(64, 0x10);

    SectionSpec rdata;
    rdata.name = ".rdata";
    rdata.raw = patternBytes(37, 0x80);
    rdata.characteristics = 0x40000040u;  // INITIALIZED_DATA | MEM_READ
    return {text, rdata};
}

std::vector<SectionSpec> threeSectionsWithEmpty() {
    std::vector<SectionSpec> sections = twoSections();
    SectionSpec bss;
    bss.name = ".bss";
    bss.raw = ByteVec{};  // SizeOfRawData == 0 must be skipped
    bss.characteristics = 0x80000080u;  // UNINITIALIZED_DATA | MEM_READ | MEM_WRITE
    sections.push_back(bss);
    return sections;
}

void writeFile(const std::string& path, const ByteVec& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
}

// ---------------------------------------------------------------------------
// SHA-256 primitive tests (known answer vectors + streaming equivalence)
// ---------------------------------------------------------------------------

void testSha256KnownVectors() {
    std::cout << "[run] sha256 known-answer vectors\n";
    const auto empty = peauth::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(""), 0);
    CHECK(peauth::digestToHex(empty) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const ByteVec abc = {'a', 'b', 'c'};
    const auto abc_digest = peauth::Sha256::hash(abc);
    CHECK(peauth::digestToHex(abc_digest) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";  // 56 bytes
    const auto long_digest = peauth::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(long_message.data()),
        long_message.size());
    CHECK(peauth::digestToHex(long_digest) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    // Streaming in arbitrary chunk sizes must equal one-shot hashing.
    const ByteVec random_like = patternBytes(4097, 0x33);
    const auto one_shot = peauth::Sha256::hash(random_like);
    for (std::size_t chunk = 1; chunk <= 70; ++chunk) {
        peauth::Sha256 hasher;
        for (std::size_t offset = 0; offset < random_like.size();
             offset += chunk) {
            const std::size_t length =
                std::min(chunk, random_like.size() - offset);
            hasher.update(random_like.data() + offset, length);
        }
        CHECK(hasher.finalize() == one_shot);
    }
}

void testConstantTimeEqual() {
    std::cout << "[run] constant-time comparison\n";
    const peauth::Sha256::Digest a{};
    peauth::Sha256::Digest b{};
    CHECK(peauth::constantTimeEqual(a.data(), b.data(), a.size()));
    b[31] = 0x01;
    CHECK(!peauth::constantTimeEqual(a.data(), b.data(), a.size()));
    b[31] = 0x00;
    b[0] = 0xff;
    CHECK(!peauth::constantTimeEqual(a.data(), b.data(), a.size()));
    CHECK(peauth::constantTimeEqual(nullptr, nullptr, 0));
}

void testDerPrimitives() {
    std::cout << "[run] DER TLV/OID primitives\n";
    const ByteVec sha_oid_content = peauth::testutil::oidSha256Content();
    const ByteVec oid_tlv = peauth::testutil::derOid(sha_oid_content);
    peauth::asn1::TlvView view;
    CHECK(peauth::asn1::parseTlv(oid_tlv.data(), oid_tlv.size(), 0, view));
    CHECK_EQ(static_cast<int>(view.tag), 0x06);
    CHECK_EQ(view.content_length, sha_oid_content.size());
    CHECK(peauth::asn1::decodeOid(sha_oid_content.data(),
                                  sha_oid_content.size()) ==
          "2.16.840.1.101.3.4.2.1");

    // Long-form length with minimal encoding round-trips.
    const ByteVec big_content(300, 0x5a);
    const ByteVec big_tlv = peauth::testutil::derOctetString(big_content);
    peauth::asn1::TlvView big_view;
    CHECK(peauth::asn1::parseTlv(big_tlv.data(), big_tlv.size(), 0, big_view));
    CHECK_EQ(big_view.content_length, 300u);
    CHECK_EQ(big_view.total_length, big_tlv.size());

    // Non-minimal length encoding (0x82 0x00 0x2a) must be rejected.
    const std::uint8_t bad_length[] = {0x30, 0x82, 0x00, 0x2a};
    peauth::asn1::TlvView bad_view;
    CHECK(!peauth::asn1::parseTlv(bad_length, sizeof(bad_length), 0, bad_view));

    // Truncated TLV must be rejected.
    const std::uint8_t truncated[] = {0x30, 0x82, 0x01};
    CHECK(!peauth::asn1::parseTlv(truncated, sizeof(truncated), 0, bad_view));
}

// ---------------------------------------------------------------------------
// Required Authenticode scenarios
// ---------------------------------------------------------------------------

void testPe32ValidAuthenticode() {
    std::cout << "[run] valid PE32 Authenticode digest reconstruction\n";
    FixtureOptions options;
    options.sections = twoSections();
    const Fixture fixture = buildFixture(options);

    // Precise offset arithmetic for PE32: e_lfanew=0x80, optional starts at
    // 0x98; CheckSum at optional+64 == 0xd8; Security directory at
    // optional+128 == 0x118.
    CHECK_EQ(fixture.checksum_offset, static_cast<std::size_t>(0xd8));
    CHECK_EQ(fixture.security_directory_offset, static_cast<std::size_t>(0x118));

    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK_EQ(parsed.pe.magic, peauth::PeMagic::Pe32);
    CHECK_EQ(parsed.pe.checksum_offset, fixture.checksum_offset);
    CHECK_EQ(parsed.pe.security_directory_offset,
             fixture.security_directory_offset);
    CHECK_EQ(parsed.pe.number_of_sections, 2u);
    CHECK_EQ(parsed.pe.security_cert_file_offset, fixture.certificate_offset);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK(report.signed_pe);
    CHECK(report.digest_verified);
    CHECK(report.computed_digest == fixture.sorted_digest);
    CHECK(report.declared_digest == fixture.sorted_digest);
    CHECK(report.digest_algorithm_oid == "2.16.840.1.101.3.4.2.1");
    CHECK(report.pkcs7_der_length > 0u);
    CHECK_EQ(report.certificate_offset, fixture.certificate_offset);
}

void testPe32PlusValidAuthenticode() {
    std::cout << "[run] valid PE32+ Authenticode digest reconstruction\n";
    FixtureOptions options;
    options.pe32_plus = true;
    options.sections = threeSectionsWithEmpty();
    const Fixture fixture = buildFixture(options);

    // PE32+: Security directory lives at optional+144 == 0x128.
    CHECK_EQ(fixture.checksum_offset, static_cast<std::size_t>(0xd8));
    CHECK_EQ(fixture.security_directory_offset, static_cast<std::size_t>(0x128));

    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK_EQ(parsed.pe.magic, peauth::PeMagic::Pe32Plus);
    CHECK_EQ(parsed.pe.number_of_sections, 3u);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK(report.digest_verified);
    CHECK(report.computed_digest == fixture.sorted_digest);
    CHECK(report.declared_digest == fixture.sorted_digest);
}

void testSectionTableOutOfOrder() {
    std::cout << "[run] out-of-order section table sorted hashing\n";
    FixtureOptions options;
    options.sections = twoSections();
    options.header_order = {1, 0};  // .rdata header emitted before .text
    const Fixture fixture = buildFixture(options);

    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    // Header table order is indeed reversed relative to raw layout.
    CHECK(parsed.pe.sections[0].name == ".rdata");
    CHECK(parsed.pe.sections[1].name == ".text");
    CHECK(parsed.pe.sections[0].pointer_to_raw_data >
          parsed.pe.sections[1].pointer_to_raw_data);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK(report.digest_verified);
    // The engine must hash by ascending PointerToRawData ...
    CHECK(report.computed_digest == fixture.sorted_digest);
    // ... and that result must differ from naive section-table-order hashing.
    CHECK(fixture.sorted_digest != fixture.table_order_digest);
    CHECK(report.computed_digest != fixture.table_order_digest);
}

void testPreCertOverlayIsCovered() {
    std::cout << "[run] pre-certificate overlay is part of the hash\n";
    FixtureOptions options;
    options.sections = twoSections();
    options.pre_cert_overlay =
        ByteVec{'O', 'V', 'E', 'R', 'L', 'A', 'Y', '-', 'B', 'E', 'F', 'O',
                'R', 'E', '-', 'D', 'A', 'T', 'A', '!'};
    const Fixture fixture = buildFixture(options);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK(report.digest_verified);
    CHECK(report.computed_digest == fixture.sorted_digest);
}

void testCve20133900CertPaddingSmuggle() {
    std::cout << "[run] CVE-2013-3900 certificate padding smuggling blocked\n";
    FixtureOptions options;
    options.sections = twoSections();
    options.padding_smuggle = true;  // 32 payload bytes hidden in cert padding
    const Fixture fixture = buildFixture(options);

    // The underlying PE structure is still parseable; the attack is in the
    // certificate table padding.
    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::CertPaddingTooLarge));
    CHECK(!report.digest_verified);

    // With the EnableCertPaddingCheck gate disabled the same bytes would pass
    // the digest comparison, proving the padding check is the blocking control.
    peauth::VerifyOptions relaxed;
    relaxed.enableCertPaddingCheck = false;
    const peauth::AuthenticodeReport relaxed_report =
        peauth::verifyAuthenticode(fixture.image, relaxed);
    CHECK_EQ(static_cast<int>(relaxed_report.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK(relaxed_report.digest_verified);
}

void testOverlayAfterCertificateRejected() {
    std::cout << "[run] unsigned overlay after certificate rejected\n";
    FixtureOptions options;
    options.sections = twoSections();
    options.post_cert_overlay =
        ByteVec{'M', 'A', 'L', 'I', 'C', 'I', 'O', 'U', 'S', '-', 'O',
                'V', 'E', 'R', 'L', 'A', 'Y', '-', 'P', 'A', 'Y', 'L', 'O',
                'A', 'D', '!'};
    const Fixture fixture = buildFixture(options);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::CertificateNotAtEnd));
    CHECK(!report.digest_verified);
}

void testMalformedElfanewRejected() {
    std::cout << "[run] malformed e_lfanew rejected\n";
    FixtureOptions options;
    options.sections = twoSections();
    const Fixture fixture = buildFixture(options);

    ByteVec huge = fixture.image;
    peauth::testutil::putLe32(huge, 0x3cu, 0xffffff00u);
    const peauth::ParsePeResult huge_parsed = peauth::parsePe(huge);
    CHECK_EQ(static_cast<int>(huge_parsed.error),
             static_cast<int>(peauth::ErrorCode::BadElfanew));
    const peauth::AuthenticodeReport huge_report =
        peauth::verifyAuthenticode(huge);
    CHECK_EQ(static_cast<int>(huge_report.error),
             static_cast<int>(peauth::ErrorCode::BadElfanew));

    ByteVec tiny = fixture.image;
    peauth::testutil::putLe32(tiny, 0x3cu, 0x00000010u);
    CHECK_EQ(static_cast<int>(peauth::parsePe(tiny).error),
             static_cast<int>(peauth::ErrorCode::BadElfanew));
}

// ---------------------------------------------------------------------------
// Structural hardening and tamper detection
// ---------------------------------------------------------------------------

void testSectionOverlapAndBoundsRejected() {
    std::cout << "[run] section overlap / out-of-bounds / SizeOfHeaders checks\n";
    FixtureOptions options;
    options.sections = twoSections();
    const Fixture fixture = buildFixture(options);
    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    CHECK(parsed.pe.sections.size() >= 2u);

    ByteVec overlap = fixture.image;
    peauth::testutil::putLe32(
        overlap, parsed.pe.sections[1].header_offset + 20,
        parsed.pe.sections[0].pointer_to_raw_data);
    CHECK_EQ(static_cast<int>(peauth::parsePe(overlap).error),
             static_cast<int>(peauth::ErrorCode::SectionOverlap));

    ByteVec beyond_eof = fixture.image;
    peauth::testutil::putLe32(
        beyond_eof, parsed.pe.sections[1].header_offset + 16, 0xffffffffu);
    CHECK_EQ(static_cast<int>(peauth::parsePe(beyond_eof).error),
             static_cast<int>(peauth::ErrorCode::SectionRawOutOfBounds));

    ByteVec bad_headers = fixture.image;
    peauth::testutil::putLe32(
        bad_headers, parsed.pe.optional_header_offset + 60, 0xffffffffu);
    CHECK_EQ(static_cast<int>(peauth::parsePe(bad_headers).error),
             static_cast<int>(peauth::ErrorCode::SizeOfHeadersOutOfBounds));

    ByteVec bad_mz = fixture.image;
    bad_mz[0] = 'X';
    CHECK_EQ(static_cast<int>(peauth::parsePe(bad_mz).error),
             static_cast<int>(peauth::ErrorCode::BadDosMagic));

    ByteVec bad_sig = fixture.image;
    bad_sig[parsed.pe.pe_signature_offset] = 'X';
    CHECK_EQ(static_cast<int>(peauth::parsePe(bad_sig).error),
             static_cast<int>(peauth::ErrorCode::BadPeSignature));

    ByteVec bad_magic = fixture.image;
    peauth::testutil::putLe16(bad_magic, parsed.pe.optional_header_offset,
                              0x1234u);
    CHECK_EQ(static_cast<int>(peauth::parsePe(bad_magic).error),
             static_cast<int>(peauth::ErrorCode::UnsupportedOptionalMagic));
}

void testTamperedSectionDetected() {
    std::cout << "[run] tampered section content breaks digest\n";
    FixtureOptions options;
    options.sections = twoSections();
    const Fixture fixture = buildFixture(options);
    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));

    ByteVec tampered = fixture.image;
    const std::size_t target =
        parsed.pe.sections[0].pointer_to_raw_data + 10u;
    tampered[target] = static_cast<std::uint8_t>(tampered[target] ^ 0xffu);
    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(tampered);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::DigestMismatch));
}

void testTamperedDeclaredDigestDetected() {
    std::cout << "[run] tampered certificate digest breaks comparison\n";
    FixtureOptions options;
    options.sections = twoSections();
    const Fixture fixture = buildFixture(options);

    const auto& digest = fixture.sorted_digest;
    auto found = std::search(fixture.image.begin(), fixture.image.end(),
                              digest.begin(), digest.end());
    CHECK(found != fixture.image.end());
    ByteVec tampered = fixture.image;
    const std::size_t position =
        static_cast<std::size_t>(found - fixture.image.begin());
    tampered[position + 5] = static_cast<std::uint8_t>(tampered[position + 5] ^ 0x01u);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(tampered);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::DigestMismatch));
}

void testUnsignedPeReported() {
    std::cout << "[run] unsigned PE reports NoSecurityDirectory\n";
    FixtureOptions options;
    options.sections = twoSections();
    options.omit_security_directory = true;
    const Fixture fixture = buildFixture(options);

    const peauth::AuthenticodeReport report =
        peauth::verifyAuthenticode(fixture.image);
    CHECK_EQ(static_cast<int>(report.error),
             static_cast<int>(peauth::ErrorCode::NoSecurityDirectory));
    CHECK(!report.signed_pe);
}

void testBadCertificateHeaderFields() {
    std::cout << "[run] bad WIN_CERTIFICATE revision/type rejected\n";
    FixtureOptions options;
    options.sections = twoSections();
    const Fixture fixture = buildFixture(options);
    const peauth::ParsePeResult parsed = peauth::parsePe(fixture.image);
    CHECK_EQ(static_cast<int>(parsed.error),
             static_cast<int>(peauth::ErrorCode::Ok));
    const std::size_t cert = parsed.pe.security_cert_file_offset;

    ByteVec bad_revision = fixture.image;
    peauth::testutil::putLe16(bad_revision, cert + 4, 0x0100u);
    CHECK_EQ(static_cast<int>(peauth::verifyAuthenticode(bad_revision).error),
             static_cast<int>(peauth::ErrorCode::CertificateRevisionMismatch));

    ByteVec bad_type = fixture.image;
    peauth::testutil::putLe16(bad_type, cert + 6, 0x0001u);
    CHECK_EQ(static_cast<int>(peauth::verifyAuthenticode(bad_type).error),
             static_cast<int>(peauth::ErrorCode::CertificateTypeMismatch));
}

// ---------------------------------------------------------------------------
// Fixture dumping for the independent Node cross-check script
// ---------------------------------------------------------------------------

int dumpFixtures(const std::string& directory) {
    auto dump = [&](const std::string& name, const Fixture& fixture) {
        writeFile(directory + "/" + name, fixture.image);
        std::cout << "wrote " << directory << '/' << name << " ("
                  << fixture.image.size() << " bytes)\n";
    };

    FixtureOptions pe32_options;
    pe32_options.sections = twoSections();
    const Fixture pe32 = buildFixture(pe32_options);
    dump("pe32_valid.bin", pe32);

    FixtureOptions pe32plus_options;
    pe32plus_options.pe32_plus = true;
    pe32plus_options.sections = threeSectionsWithEmpty();
    dump("pe32plus_valid.bin", buildFixture(pe32plus_options));

    FixtureOptions shuffled_options;
    shuffled_options.sections = twoSections();
    shuffled_options.header_order = {1, 0};
    dump("pe32_shuffled.bin", buildFixture(shuffled_options));

    FixtureOptions overlay_options;
    overlay_options.sections = twoSections();
    overlay_options.pre_cert_overlay =
        ByteVec{'O', 'V', 'E', 'R', 'L', 'A', 'Y', '-', 'B', 'E', 'F', 'O',
                'R', 'E', '-', 'D', 'A', 'T', 'A', '!'};
    dump("pe32_preoverlay.bin", buildFixture(overlay_options));

    FixtureOptions cve_options;
    cve_options.sections = twoSections();
    cve_options.padding_smuggle = true;
    dump("cve_padding_smuggle.bin", buildFixture(cve_options));

    FixtureOptions trailing_options;
    trailing_options.sections = twoSections();
    trailing_options.post_cert_overlay =
        ByteVec{'M', 'A', 'L', 'I', 'C', 'I', 'O', 'U', 'S', '-', 'O', 'V',
                'E', 'R', 'L', 'A', 'Y', '!'};
    dump("overlay_after_cert.bin", buildFixture(trailing_options));

    Fixture bad_elfanew = pe32;
    peauth::testutil::putLe32(bad_elfanew.image, 0x3cu, 0xffffff00u);
    dump("bad_elfanew.bin", bad_elfanew);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--dump") {
        return dumpFixtures(argv[2]);
    }

    struct TestEntry {
        const char* name;
        void (*function)();
    };
    const TestEntry tests[] = {
        {"sha256_known_vectors", testSha256KnownVectors},
        {"constant_time_equal", testConstantTimeEqual},
        {"der_primitives", testDerPrimitives},
        {"pe32_valid_authenticode", testPe32ValidAuthenticode},
        {"pe32plus_valid_authenticode", testPe32PlusValidAuthenticode},
        {"section_table_out_of_order", testSectionTableOutOfOrder},
        {"pre_cert_overlay_is_covered", testPreCertOverlayIsCovered},
        {"cve2013_3900_padding_smuggle", testCve20133900CertPaddingSmuggle},
        {"overlay_after_certificate_rejected", testOverlayAfterCertificateRejected},
        {"malformed_elfanew_rejected", testMalformedElfanewRejected},
        {"section_overlap_and_bounds", testSectionOverlapAndBoundsRejected},
        {"tampered_section_detected", testTamperedSectionDetected},
        {"tampered_declared_digest_detected", testTamperedDeclaredDigestDetected},
        {"unsigned_pe_reported", testUnsignedPeReported},
        {"bad_certificate_header_fields", testBadCertificateHeaderFields},
    };

    for (const TestEntry& test : tests) {
        test.function();
    }

    std::cout << "\n========================================\n";
    std::cout << "checks: " << g_checks << "  failures: " << g_failures << '\n';
    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cout << "TEST SUITE FAILED\n";
    return 1;
}
