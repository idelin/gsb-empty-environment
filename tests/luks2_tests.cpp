// Unit tests for the luks2guard LUKS2 metadata security verification library.
//
// Zero external test framework: a tiny CHECK macro harness. Build with the
// same strict flags as the library (see CMakeLists.txt / Makefile) and run the
// resulting binary directly or via `ctest`.

#include "luks2_guard/json.hpp"
#include "luks2_guard/luks2.hpp"
#include "luks2_guard/sha256.hpp"
#include "luks2_fixture.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <iostream>
#include <string>
#include <vector>

#ifndef LUKS2_FIXTURE_DIR
#define LUKS2_FIXTURE_DIR "luks2_fixtures"
#endif

namespace {

int g_checks = 0;
int g_failures = 0;
std::string g_current_test;

void reportCheck(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "  FAIL [" << g_current_test << "] " << file << ":" << line
                  << " CHECK(" << expression << ")\n";
    }
}

#define CHECK(condition) \
    reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

bool hasError(const luks2guard::VerifyResult& result, const std::string& needle) {
    for (const std::string& error : result.errors) {
        if (error.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool hasWarning(const luks2guard::VerifyResult& result, const std::string& needle) {
    for (const std::string& warning : result.warnings) {
        if (warning.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string toHex(const std::array<std::uint8_t, 32>& digest) {
    static const char* digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (std::uint8_t byte : digest) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 0x0fU]);
    }
    return hex;
}

luks2guard::VerifyResult verifyImage(const luks2guard::testutil::BuiltImage& image,
                                     const luks2guard::Policy& policy = {}) {
    return luks2guard::verifyMetadata(image.bytes.data(), image.bytes.size(),
                                      image.volume_size, policy);
}

void expectAccepted(const luks2guard::testutil::BuiltImage& image,
                    const luks2guard::Policy& policy = {}) {
    const luks2guard::VerifyResult result = verifyImage(image, policy);
    if (!result.valid) {
        ++g_failures;
        std::cerr << "  FAIL [" << g_current_test << "] expected ACCEPT but got REJECT:\n"
                  << luks2guard::formatReport(result);
    }
    CHECK(result.valid);
}

void expectRejected(const luks2guard::testutil::BuiltImage& image,
                    const std::string& error_needle,
                    const luks2guard::Policy& policy = {}) {
    const luks2guard::VerifyResult result = verifyImage(image, policy);
    CHECK(!result.valid);
    CHECK(hasError(result, error_needle));
    if (result.valid || !hasError(result, error_needle)) {
        std::cerr << "    wanted error containing '" << error_needle << "', report:\n"
                  << luks2guard::formatReport(result);
    }
}

// --- SHA-256 known-answer tests -------------------------------------------------

void testSha256KnownVectors() {
    g_current_test = "sha256_known_vectors";
    CHECK(toHex(luks2guard::sha256String("")) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(toHex(luks2guard::sha256String("abc")) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(toHex(luks2guard::sha256String(
              "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(toHex(luks2guard::sha256String(
              "The quick brown fox jumps over the lazy dog")) ==
          "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");

    // Streaming, one byte at a time over 1,000,000 'a' (multi-block path).
    luks2guard::Sha256 hasher;
    const std::string million_a(1000000, 'a');
    for (char ch : million_a) {
        hasher.update(reinterpret_cast<const std::uint8_t*>(&ch), 1);
    }
    CHECK(toHex(hasher.finalize()) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    std::uint8_t left[4] = {1, 2, 3, 4};
    std::uint8_t right_equal[4] = {1, 2, 3, 4};
    std::uint8_t right_diff[4] = {1, 2, 3, 5};
    CHECK(luks2guard::constantTimeEqual(left, right_equal, 4));
    CHECK(!luks2guard::constantTimeEqual(left, right_diff, 4));
}

// --- Strict JSON parser tests ---------------------------------------------------

void testJsonParserStrictness() {
    g_current_test = "json_parser_strictness";

    const std::string sample =
        "{\"keyslots\":{\"0\":{\"type\":\"luks2\",\"area\":{\"offset\":65536,"
        "\"size\":131072},\"kdf\":{\"type\":\"argon2id\",\"memory\":1048576}}},"
        "\"ok\":true,\"nothing\":null,\"ratio\":1.5,\"neg\":-7}";
    const luks2guard::json::Value root = luks2guard::json::parse(sample);
    CHECK(root.type == luks2guard::json::Type::Object);
    CHECK(root.find("ok")->boolean);
    CHECK(root.find("nothing")->type == luks2guard::json::Type::Null);
    CHECK(root.find("ratio")->type == luks2guard::json::Type::Number);
    CHECK(root.find("neg")->is_integer && root.find("neg")->negative);
    const luks2guard::json::Value* area = root.find("keyslots")->find("0")->find("area");
    CHECK(luks2guard::json::readU64(*area->find("offset"), "area.offset") == 65536ULL);

    // String-encoded uint64 (LUKS2 serialization quirk) is accepted by the
    // typed reader.
    const luks2guard::json::Value encoded =
        luks2guard::json::parse("{\"offset\":\"290816\"}");
    CHECK(luks2guard::json::readU64(*encoded.find("offset"), "offset") == 290816ULL);

    auto expectParseError = [](const std::string& text, const std::string& needle) {
        try {
            luks2guard::json::parse(text);
            ++g_failures;
            std::cerr << "  FAIL [" << g_current_test << "] parse accepted bad JSON: "
                      << text << "\n";
        } catch (const luks2guard::json::JsonError& e) {
            CHECK(std::string(e.what()).find(needle) != std::string::npos);
        }
    };

    expectParseError("{\"a\":1,\"a\":2}", "duplicate JSON object key");
    expectParseError("{\"k\":{\"x\":1,\"x\":2}}", "duplicate JSON object key");
    expectParseError("{} trailing", "trailing characters");
    expectParseError("{\"a\":01}", "invalid JSON number");
    expectParseError("{\"a\":.5}", "unexpected character '.'");
    expectParseError("{\"a\":\"unterminated}", "unterminated");
    expectParseError("{\"a\":[1,2,]}", "unexpected character ']'");
    expectParseError(std::string(60, '[') + "0" + std::string(60, ']'),
                     "nesting depth");

    // Unicode escapes decode to UTF-8 (e + surrogate pair for U+1F600).
    const luks2guard::json::Value unicode =
        luks2guard::json::parse("{\"s\":\"a\\u00e9\\uD83D\\uDE00\"}");
    const std::string& decoded = unicode.find("s")->string;
    CHECK(decoded == std::string("a") + "\xC3\xA9" + "\xF0\x9F\x98\x80");
}

// --- Happy path: compliant primary + backup LUKS2 with Argon2id ---------------

void testCompliantDualHeaderImage() {
    g_current_test = "compliant_dual_header_argon2id";
    luks2guard::testutil::FixtureOptions options;
    const luks2guard::testutil::BuiltImage image =
        luks2guard::testutil::buildImage(options);

    const luks2guard::VerifyResult result = verifyImage(image);
    if (!result.valid) {
        std::cerr << luks2guard::formatReport(result);
    }
    CHECK(result.valid);
    CHECK(result.errors.empty());

    CHECK(result.primary.magic_ok);
    CHECK(result.backup_present);
    CHECK(result.backup.magic_ok);
    CHECK(result.primary.version_ok && result.primary.version == 2);
    CHECK(result.backup.version_ok && result.backup.version == 2);
    CHECK(result.primary.hdr_size_valid && result.primary.hdr_size == 16384ULL);
    CHECK(result.backup.hdr_size == 16384ULL);
    CHECK(result.primary.hdr_offset_ok && result.primary.hdr_offset == 0);
    CHECK(result.backup.hdr_offset_ok && result.backup.hdr_offset == 16384ULL);
    CHECK(result.primary.checksum_computed && result.primary.checksum_valid);
    CHECK(result.backup.checksum_computed && result.backup.checksum_valid);
    CHECK(result.primary.seqid == 7ULL && result.backup.seqid == 7ULL);
    CHECK(result.primary.uuid == options.uuid);
    CHECK(result.backup.uuid == options.uuid);
    CHECK(result.primary.checksum_alg == "sha256");

    CHECK(result.keyslots.size() == 1U);
    const luks2guard::KeyslotInfo& slot = result.keyslots.front();
    CHECK(slot.type == "luks2");
    CHECK(slot.kdf_type == "argon2id");
    CHECK(slot.kdf_time == 4ULL);
    CHECK(slot.kdf_memory_kib == 1048576ULL);
    CHECK(slot.kdf_threads == 4ULL);
    CHECK(slot.offset == 65536ULL && slot.size == 131072ULL && slot.end == 196608ULL);
    CHECK(slot.interval_valid);

    CHECK(result.segments.size() == 1U);
    const luks2guard::SegmentInfo& segment = result.segments.front();
    CHECK(segment.encryption == "aes-xts-plain64");
    CHECK(segment.key_size == 64ULL);
    CHECK(segment.offset == (16ULL * 1024ULL * 1024ULL));
    CHECK(segment.end == (48ULL * 1024ULL * 1024ULL));

    // 2 header regions + 1 keyslot area + 1 segment.
    CHECK(result.regions.size() == 4U);
    CHECK(result.digest_count == 1U);
    CHECK(result.token_count == 1U);
    CHECK(result.config_json_size_present && result.config_json_size == 12288ULL);
    CHECK(result.warnings.empty());
}

void testAllowedGcmAndArgon2Boundaries() {
    g_current_test = "allowed_gcm_and_argon2_boundaries";

    luks2guard::testutil::FixtureOptions gcm;
    gcm.encryption = "aes-gcm-random";
    gcm.segment_key_size = 32;
    expectAccepted(luks2guard::testutil::buildImage(gcm));

    luks2guard::testutil::FixtureOptions gcm16;
    gcm16.encryption = "aes-gcm-random";
    gcm16.segment_key_size = 16;
    expectAccepted(luks2guard::testutil::buildImage(gcm16));

    luks2guard::testutil::FixtureOptions gcmWeakKey;
    gcmWeakKey.encryption = "aes-gcm-random";
    gcmWeakKey.segment_key_size = 12;
    expectRejected(luks2guard::testutil::buildImage(gcmWeakKey), "aes-gcm-random");

    // Exactly at the default policy baselines must pass.
    luks2guard::testutil::FixtureOptions boundary;
    boundary.kdf_time = 4;
    boundary.kdf_memory_kib = 262144; // 256 MiB
    expectAccepted(luks2guard::testutil::buildImage(boundary));

    // A caller-tuned policy can lower the baseline for embedded deployments.
    luks2guard::Policy relaxed;
    relaxed.argon2id_min_time = 1;
    relaxed.argon2id_min_memory_kib = 1024;
    luks2guard::testutil::FixtureOptions tinyArgon;
    tinyArgon.kdf_time = 1;
    tinyArgon.kdf_memory_kib = 1024;
    expectAccepted(luks2guard::testutil::buildImage(tinyArgon), relaxed);
}

// --- Checksum tampering detection ----------------------------------------------

void testChecksumTamperDetection() {
    g_current_test = "sha256_checksum_tamper";

    // Flip one byte inside the PRIMARY JSON area after sealing.
    {
        luks2guard::testutil::FixtureOptions options;
        options.mutate_after_seal = [](std::vector<std::uint8_t>& image) {
            image[luks2guard::kBinarySectorSize + 20U] ^= 0xffU;
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "checksum mismatch"));
        CHECK(!result.primary.checksum_valid);
    }

    // Flip one byte inside the PRIMARY binary sector (salt field).
    {
        luks2guard::testutil::FixtureOptions options;
        options.mutate_after_seal = [](std::vector<std::uint8_t>& image) {
            image[luks2guard::kOffsetSalt] ^= 0x01U;
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "primary LUKS2 header SHA-256 checksum mismatch"));
    }

    // Single-sided BACKUP tampering must flag only the backup checksum while
    // the primary copy still verifies.
    {
        luks2guard::testutil::FixtureOptions options;
        const std::uint64_t hdr = options.hdr_size;
        options.mutate_after_seal = [hdr](std::vector<std::uint8_t>& image) {
            image[static_cast<std::size_t>(hdr) + luks2guard::kBinarySectorSize + 12U] ^=
                0xffU;
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(result.primary.checksum_valid);
        CHECK(!result.backup.checksum_valid);
        CHECK(hasError(result, "backup LUKS2 header SHA-256 checksum mismatch"));
    }
}

// --- Crypto downgrade rejection -------------------------------------------------

void testKdfAndCipherDowngradeRejection() {
    g_current_test = "weak_pbkdf2_and_cipher_downgrade";

    luks2guard::testutil::FixtureOptions pbkdf2Sha1;
    pbkdf2Sha1.kdf_type = "pbkdf2";
    pbkdf2Sha1.kdf_hash = "sha1";
    pbkdf2Sha1.kdf_iterations = 1000;
    expectRejected(luks2guard::testutil::buildImage(pbkdf2Sha1), "pbkdf2-sha1");

    luks2guard::testutil::FixtureOptions pbkdf2Sha256;
    pbkdf2Sha256.kdf_type = "pbkdf2";
    pbkdf2Sha256.kdf_hash = "sha256";
    expectRejected(luks2guard::testutil::buildImage(pbkdf2Sha256),
                   "only 'argon2id'");

    luks2guard::testutil::FixtureOptions weakArgonTime;
    weakArgonTime.kdf_time = 2;
    weakArgonTime.kdf_memory_kib = 1048576;
    expectRejected(luks2guard::testutil::buildImage(weakArgonTime), "time cost");

    luks2guard::testutil::FixtureOptions weakArgonMemory;
    weakArgonMemory.kdf_time = 4;
    weakArgonMemory.kdf_memory_kib = 8192; // 8 MiB
    expectRejected(luks2guard::testutil::buildImage(weakArgonMemory), "memory cost");

    luks2guard::testutil::FixtureOptions ecb;
    ecb.encryption = "aes-ecb";
    ecb.segment_key_size = 16;
    expectRejected(luks2guard::testutil::buildImage(ecb), "ecb");

    luks2guard::testutil::FixtureOptions cbc;
    cbc.encryption = "aes-cbc-plain";
    cbc.segment_key_size = 32;
    expectRejected(luks2guard::testutil::buildImage(cbc), "cbc");

    luks2guard::testutil::FixtureOptions unknownCipher;
    unknownCipher.encryption = "aes-ctr-plain64";
    unknownCipher.segment_key_size = 32;
    expectRejected(luks2guard::testutil::buildImage(unknownCipher), "not allowed");

    luks2guard::testutil::FixtureOptions xtsWrongKey;
    xtsWrongKey.encryption = "aes-xts-plain64";
    xtsWrongKey.segment_key_size = 32; // AES-128-XTS, policy requires 512-bit
    expectRejected(luks2guard::testutil::buildImage(xtsWrongKey), "512-bit XTS key");
}

// --- Physical interval overlap audit -------------------------------------------

void testPhysicalOverlapAudit() {
    g_current_test = "keyslot_segment_overlap";

    // Keyslot area invades the data segment start.
    {
        luks2guard::testutil::FixtureOptions options;
        options.keyslot_offset = options.segment_offset - 4096ULL;
        options.keyslot_size = 8192;
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "physical offset overlap"));
        CHECK(hasError(result, "keyslot:0.area"));
        CHECK(hasError(result, "segment:0"));
    }

    // Malicious keyslot area overlaps the BACKUP header copy.
    {
        luks2guard::testutil::FixtureOptions options;
        options.keyslot_offset = options.hdr_size + 256ULL; // inside backup sector/JSON
        options.keyslot_size = 4096;
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "backup-header"));
        CHECK(hasError(result, "keyslot:0.area"));
    }

    // Segment interval overlaps an existing keyslot area (reverse direction).
    {
        luks2guard::testutil::FixtureOptions options;
        options.segment_offset = 100000;
        options.segment_size = 100000; // [100000, 200000) vs keyslot [65536,196608)
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "physical offset overlap"));
    }

    // Overflow protection: offset + size wraps uint64.
    {
        luks2guard::testutil::FixtureOptions options;
        options.segment_offset = std::numeric_limits<std::uint64_t>::max() - 100ULL;
        options.segment_size = 1000;
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "overflows uint64"));
    }

    // Region extends past the declared volume size.
    {
        luks2guard::testutil::FixtureOptions options;
        options.segment_offset = 60ULL * 1024ULL * 1024ULL;
        options.segment_size = 16ULL * 1024ULL * 1024ULL; // ends at 76 MiB > 64 MiB
        options.volume_size = 64ULL * 1024ULL * 1024ULL;
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "falls outside the volume"));
    }

    // Dynamic segment covers [offset, volume_size); a keyslot after the segment
    // offset must be reported as overlap.
    {
        luks2guard::testutil::FixtureOptions options;
        options.segment_dynamic = true;
        options.segment_offset = 1ULL * 1024ULL * 1024ULL; // 1 MiB
        options.keyslot_offset = 2ULL * 1024ULL * 1024ULL; // 2 MiB
        options.keyslot_size = 131072; // [2MiB, 2.125MiB) inside dynamic [1MiB,64MiB)
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "physical offset overlap"));
    }
}

// --- Primary/backup divergence --------------------------------------------------

void testBackupSeqidAndUuidConflict() {
    g_current_test = "backup_seqid_conflict";

    {
        luks2guard::testutil::FixtureOptions options;
        options.seqid = 5;
        options.backup_seqid_override = 9;
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(result.primary.checksum_valid);
        CHECK(result.backup.checksum_valid); // divergence is not a checksum failure
        CHECK(!result.valid);
        CHECK(hasError(result, "seqid conflict"));
        CHECK(result.primary.seqid == 5ULL);
        CHECK(result.backup.seqid == 9ULL);
    }

    {
        luks2guard::testutil::FixtureOptions options;
        options.backup_uuid_override = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "uuid divergence"));
    }

    // Wrong hdr_offset self-reference in each copy.
    {
        luks2guard::testutil::FixtureOptions options;
        options.mutate_after_seal = [](std::vector<std::uint8_t>& image) {
            luks2guard::testutil::putLe64(image.data() + luks2guard::kOffsetHdrOffset,
                                          0x12345678ULL);
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "hdr_offset self-reference error"));
    }
    {
        luks2guard::testutil::FixtureOptions options;
        const std::uint64_t hdr = options.hdr_size;
        options.mutate_after_seal = [hdr](std::vector<std::uint8_t>& image) {
            luks2guard::testutil::putLe64(
                image.data() + static_cast<std::size_t>(hdr) +
                    luks2guard::kOffsetHdrOffset,
                0); // backup claims to live at device offset 0
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "backup hdr_offset self-reference error"));
    }
}

// --- Structural header validation ------------------------------------------------

void testStructuralHeaderValidation() {
    g_current_test = "structural_header_validation";

    {
        luks2guard::testutil::FixtureOptions options;
        options.mutate_after_seal = [](std::vector<std::uint8_t>& image) {
            for (std::size_t i = 0; i < luks2guard::kMagicLength; ++i) {
                image[i] = 0;
            }
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "magic mismatch"));
    }

    {
        luks2guard::testutil::FixtureOptions options;
        options.mutate_after_seal = [](std::vector<std::uint8_t>& image) {
            image[luks2guard::kOffsetVersion] = 1U; // version 1 (low byte)
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "version mismatch"));
    }

    for (std::uint64_t bad_size : {12345ULL, 8ULL * 1024ULL * 1024ULL}) {
        luks2guard::testutil::FixtureOptions options;
        options.mutate_after_seal = [bad_size](std::vector<std::uint8_t>& image) {
            luks2guard::testutil::putLe64(image.data() + luks2guard::kOffsetHdrSize,
                                          bad_size);
        };
        const auto image = luks2guard::testutil::buildImage(options);
        const auto result = verifyImage(image);
        CHECK(!result.valid);
        CHECK(hasError(result, "hdr_size"));
    }

    // Truncated inputs.
    {
        const luks2guard::VerifyResult result =
            luks2guard::verifyMetadata(nullptr, 0, 64ULL * 1024ULL * 1024ULL);
        CHECK(!result.valid);
        CHECK(hasError(result, "too short"));
    }
    {
        luks2guard::testutil::FixtureOptions options;
        const auto image = luks2guard::testutil::buildImage(options);
        const luks2guard::VerifyResult result =
            luks2guard::verifyMetadata(image.bytes.data(), luks2guard::kBinarySectorSize,
                                      image.volume_size);
        CHECK(!result.valid);
        CHECK(hasError(result, "truncated"));
    }
}

// --- JSON-level attacks via resealed primary JSON -------------------------------

void testJsonAttackVariants() {
    g_current_test = "json_attack_variants";

    luks2guard::testutil::FixtureOptions options;
    auto image = luks2guard::testutil::buildImage(options);

    luks2guard::testutil::resealCopy(image.bytes, 0, image.hdr_size,
                                     "{\"a\":1,\"a\":2}");
    auto result = verifyImage(image);
    CHECK(!result.valid);
    CHECK(hasError(result, "duplicate JSON object key"));

    image = luks2guard::testutil::buildImage(options);
    const std::string deep = std::string(80, '[') + "0" + std::string(80, ']');
    luks2guard::testutil::resealCopy(image.bytes, 0, image.hdr_size, deep);
    result = verifyImage(image);
    CHECK(!result.valid);
    CHECK(hasError(result, "nesting depth"));

    image = luks2guard::testutil::buildImage(options);
    luks2guard::testutil::resealCopy(image.bytes, 0, image.hdr_size, "{not valid json");
    result = verifyImage(image);
    CHECK(!result.valid);
    CHECK(hasError(result, "strict JSON metadata parse failed"));

    luks2guard::testutil::FixtureOptions badJsonSize;
    badJsonSize.config_json_size_override = 999;
    expectRejected(luks2guard::testutil::buildImage(badJsonSize), "config.json_size");
}

// A weak digest hash is surfaced as a warning (digests only verify the master
// key passphrase; the hard KDF/cipher policy lives on keyslots/segments).
void testWeakDigestWarning() {
    g_current_test = "weak_digest_sha1_warning";
    luks2guard::testutil::FixtureOptions options;
    options.digest_hash = "sha1";
    const luks2guard::VerifyResult result = verifyImage(
        luks2guard::testutil::buildImage(options));
    CHECK(result.valid);
    CHECK(hasWarning(result, "pbkdf2-sha1"));
    CHECK(result.digest_count == 1U);
}

// --- File API + CLI fixture artifacts -------------------------------------------

void testFileApiAndWriteCliFixtures(const std::string& fixture_dir) {
    g_current_test = "file_api_and_cli_fixtures";
    std::error_code ec;
    std::filesystem::create_directories(fixture_dir, ec);
    CHECK(!ec);

    auto write = [&](const std::string& name,
                     const luks2guard::testutil::FixtureOptions& options) {
        const auto image = luks2guard::testutil::buildImage(options);
        const std::string path = fixture_dir + "/" + name;
        luks2guard::testutil::writeFixtureFile(image, path);
        return path;
    };

    const std::string compliant_path = write("compliant.luks2", {});

    luks2guard::testutil::FixtureOptions tampered;
    tampered.mutate_after_seal = [](std::vector<std::uint8_t>& image) {
        image[luks2guard::kBinarySectorSize + 20U] ^= 0xffU;
    };
    write("tampered-checksum.luks2", tampered);

    luks2guard::testutil::FixtureOptions overlap;
    overlap.keyslot_offset = overlap.segment_offset - 4096ULL;
    overlap.keyslot_size = 8192;
    write("overlap-keyslot-segment.luks2", overlap);

    luks2guard::testutil::FixtureOptions seqid;
    seqid.seqid = 5;
    seqid.backup_seqid_override = 9;
    write("seqid-conflict.luks2", seqid);

    luks2guard::testutil::FixtureOptions pbkdf2;
    pbkdf2.kdf_type = "pbkdf2";
    pbkdf2.kdf_hash = "sha1";
    write("weak-pbkdf2-sha1.luks2", pbkdf2);

    luks2guard::testutil::FixtureOptions ecb;
    ecb.encryption = "aes-ecb";
    ecb.segment_key_size = 16;
    write("ecb-downgrade.luks2", ecb);

    // The file API derives volume size from the (resized) file itself.
    const luks2guard::VerifyResult file_result = luks2guard::verifyFile(compliant_path);
    if (!file_result.valid) {
        std::cerr << luks2guard::formatReport(file_result);
    }
    CHECK(file_result.valid);

    const luks2guard::VerifyResult missing =
        luks2guard::verifyFile(fixture_dir + "/does-not-exist.luks2");
    CHECK(!missing.valid);
    CHECK(hasError(missing, "cannot stat"));

    const luks2guard::VerifyResult tampered_file =
        luks2guard::verifyFile(fixture_dir + "/tampered-checksum.luks2");
    CHECK(!tampered_file.valid);
    CHECK(hasError(tampered_file, "checksum mismatch"));
}

} // namespace

int main() {
    testSha256KnownVectors();
    testJsonParserStrictness();
    testCompliantDualHeaderImage();
    testAllowedGcmAndArgon2Boundaries();
    testChecksumTamperDetection();
    testKdfAndCipherDowngradeRejection();
    testPhysicalOverlapAudit();
    testBackupSeqidAndUuidConflict();
    testStructuralHeaderValidation();
    testJsonAttackVariants();
    testWeakDigestWarning();
    testFileApiAndWriteCliFixtures(LUKS2_FIXTURE_DIR);

    std::cout << "\n======================================================\n";
    std::cout << "luks2_guard tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    std::cout << (g_failures == 0 ? "ALL TESTS PASSED\n" : "TESTS FAILED\n");
    return g_failures == 0 ? 0 : 1;
}
