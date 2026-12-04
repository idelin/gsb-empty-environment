#include <bitlocker/bitlocker.hpp>

#include "test_crypto.hpp"
#include "test_fixture.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;
int g_tests = 0;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(condition)) {                                                              \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        }                                                                                 \
    } while (false)

#define CHECK_STATUS(expression, expected)                                                \
    do {                                                                                  \
        const bitlocker::Status actual_status = (expression);                             \
        ++g_checks;                                                                       \
        if (actual_status != (expected)) {                                                \
            ++g_failures;                                                                 \
            std::fprintf(stderr,                                                          \
                         "STATUS failed %s:%d: expected %s, actual %s\n",               \
                         __FILE__, __LINE__,                                              \
                         bitlocker::statusName(expected),                                 \
                         bitlocker::statusName(actual_status));                           \
        }                                                                                 \
    } while (false)

#define RUN_TEST(name)                                                                    \
    do {                                                                                  \
        ++g_tests;                                                                        \
        std::printf("[ RUN  ] %s\n", #name);                                              \
        test_##name();                                                                    \
        std::printf("[ DONE ] %s\n", #name);                                              \
    } while (false)

bitlocker::UnlockRequest makeRequest(const testfixture::ReplicaSpec& spec) {
    bitlocker::UnlockRequest request;
    request.protection_id = spec.protection_id;
    request.secret = spec.secret;
    request.min_stretch_iterations = 16;
    return request;
}

void test_crypto_known_vectors() {
    std::array<std::uint8_t, 32> digest{};
    testcrypto::sha256(reinterpret_cast<const std::uint8_t*>("abc"), 3, digest.data());
    const std::array<std::uint8_t, 32> expected_sha = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad};
    CHECK(digest == expected_sha);

    const std::vector<std::uint8_t> aes_key = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    const std::array<std::uint8_t, 16> plaintext = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    const std::array<std::uint8_t, 16> expected_cipher = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    testcrypto::AesEcb aes(aes_key);
    std::array<std::uint8_t, 16> cipher{};
    aes.encryptBlock(plaintext.data(), cipher.data());
    CHECK(cipher == expected_cipher);
}

void test_info_header_decoding() {
    const testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    const testfixture::Bytes media = testfixture::buildStandardImage(spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};

    bitlocker::FveInfoHeader info;
    std::string error;
    CHECK_STATUS(engine.parseInfoHeader(bitlocker::ByteView(media), info, &error),
                 bitlocker::Status::Ok);
    CHECK(info.signature == bitlocker::kFveSignature);
    CHECK(info.volume_guid[0] == 0x9A);
    CHECK(info.volume_guid[15] == 0x99);
    CHECK(info.next_nonce_counter == 1U);
    CHECK(info.metadata_offsets[0] == testfixture::kCopyOffset0);
    CHECK(info.metadata_offsets[1] == testfixture::kCopyOffset1);
    CHECK(info.metadata_offsets[2] == testfixture::kCopyOffset2);

    testfixture::Bytes bad_magic = media;
    bad_magic[0] = static_cast<std::uint8_t>('X');
    CHECK_STATUS(engine.parseInfoHeader(bitlocker::ByteView(bad_magic), info),
                 bitlocker::Status::InvalidMagic);

    CHECK_STATUS(engine.parseInfoHeader(bitlocker::ByteView(media.data(), 32), info),
                 bitlocker::Status::MediaTooShort);
}

void test_three_replica_consensus() {
    const testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    const testfixture::Bytes media = testfixture::buildStandardImage(spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    bitlocker::MemoryWatermark watermark(0);
    bitlocker::ConsensusResult consensus;

    CHECK_STATUS(engine.resolveConsensus(bitlocker::ByteView(media), &watermark,
                                        consensus),
                 bitlocker::Status::Ok);
    CHECK(consensus.selected_index == 0U);
    CHECK(consensus.generation == 3U);
    CHECK(consensus.metadata.version == 2U);
    CHECK(consensus.metadata.header_size == 48U);
    CHECK(consensus.replicas.size() == 3U);
    for (const bitlocker::ReplicaReport& report : consensus.replicas) {
        CHECK(report.status == bitlocker::Status::Ok);
        CHECK(report.structurally_valid);
        CHECK(report.validation_valid);
    }
    CHECK(consensus.tree.entries.size() == 3U);
    CHECK(consensus.tree.entries[0].entry_type ==
          static_cast<std::uint16_t>(bitlocker::EntryType::Vmk));
    CHECK(consensus.tree.entries[0].value_type ==
          static_cast<std::uint16_t>(bitlocker::ValueType::Vmk));
    CHECK(consensus.tree.entries[0].children.size() == 2U);
    CHECK(consensus.tree.entries[1].entry_type ==
          static_cast<std::uint16_t>(bitlocker::EntryType::Fvek));
    CHECK(consensus.tree.entries[2].entry_type ==
          static_cast<std::uint16_t>(bitlocker::EntryType::TailValidation));
}

void test_tampered_replica_is_excluded() {
    const testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    testfixture::Bytes media = testfixture::buildStandardImage(spec);
    media[testfixture::kCopyOffset1 + 120] ^= 0xFFU;

    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    bitlocker::ConsensusResult consensus;
    CHECK_STATUS(engine.resolveConsensus(bitlocker::ByteView(media), nullptr,
                                        consensus),
                 bitlocker::Status::Ok);
    CHECK(consensus.selected_index == 0U);
    CHECK(consensus.replicas[0].validation_valid);
    CHECK(consensus.replicas[2].validation_valid);
    CHECK(consensus.replicas[1].status ==
          bitlocker::Status::ValidationDigestMismatch);
    CHECK(!consensus.replicas[1].validation_valid);
}

void test_rollback_is_blocked_by_watermark() {
    testfixture::ReplicaSpec old_spec = testfixture::defaultSpec();
    old_spec.generation = 1;
    const testfixture::Bytes media = testfixture::buildStandardImage(old_spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};

    bitlocker::MemoryWatermark high_watermark(2);
    bitlocker::ConsensusResult consensus;
    CHECK_STATUS(engine.resolveConsensus(bitlocker::ByteView(media), &high_watermark,
                                        consensus),
                 bitlocker::Status::GenerationRollback);
    CHECK(high_watermark.generation() == 2U);

    bitlocker::MemoryWatermark low_watermark(0);
    CHECK_STATUS(engine.resolveConsensus(bitlocker::ByteView(media), &low_watermark,
                                        consensus),
                 bitlocker::Status::Ok);
    CHECK(consensus.generation == 1U);

    const bitlocker::UnlockRequest request = makeRequest(old_spec);
    bitlocker::UnlockResult unlocked;
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(media), request, &high_watermark,
                              unlocked),
                 bitlocker::Status::GenerationRollback);
    CHECK(high_watermark.generation() == 2U);
}

void test_same_generation_content_conflict() {
    testfixture::ReplicaSpec first = testfixture::defaultSpec();
    first.generation = 3;
    testfixture::ReplicaSpec divergent = testfixture::defaultSpec();
    divergent.generation = 3;
    divergent.vmk[0] ^= 0xFFU;
    testfixture::ReplicaSpec third = testfixture::defaultSpec();
    third.generation = 3;

    const testfixture::Bytes first_copy = testfixture::buildReplica(first);
    const testfixture::Bytes divergent_copy = testfixture::buildReplica(divergent);
    const testfixture::Bytes third_copy = testfixture::buildReplica(third);
    const testfixture::Bytes media = testfixture::buildImage(
        {first_copy, divergent_copy, third_copy});

    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    bitlocker::ConsensusResult consensus;
    CHECK_STATUS(engine.resolveConsensus(bitlocker::ByteView(media), nullptr,
                                        consensus),
                 bitlocker::Status::GenerationConflict);
    for (const bitlocker::ReplicaReport& report : consensus.replicas) {
        CHECK(report.validation_valid);
    }
}

void test_layout_rejects_overlap_and_overflow() {
    const testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    const testfixture::Bytes media = testfixture::buildStandardImage(spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};

    bitlocker::FveInfoHeader info;
    CHECK_STATUS(engine.parseInfoHeader(bitlocker::ByteView(media), info),
                 bitlocker::Status::Ok);
    std::array<bitlocker::MetadataHeader, 3> headers{};
    for (std::size_t i = 0; i < 3; ++i) {
        const std::size_t offset = static_cast<std::size_t>(info.metadata_offsets[i]);
        CHECK_STATUS(engine.parseMetadataHeader(
                         bitlocker::ByteView(media.data() + offset, media.size() - offset),
                         headers[i]),
                     bitlocker::Status::Ok);
    }

    bitlocker::FveInfoHeader overlap_info = info;
    overlap_info.metadata_offsets = {1024, 2048, 4096};
    std::array<bitlocker::MetadataHeader, 3> overlapping = headers;
    for (bitlocker::MetadataHeader& header : overlapping) {
        header.copy_size = 4096;
    }
    CHECK_STATUS(engine.validateLayout(bitlocker::ByteView(media), overlap_info,
                                      overlapping),
                 bitlocker::Status::CopyOverlap);

    bitlocker::FveInfoHeader overflow_info = info;
    overflow_info.metadata_offsets = {16200, 4096, 8192};
    CHECK_STATUS(engine.validateLayout(bitlocker::ByteView(media), overflow_info,
                                      headers),
                 bitlocker::Status::LayoutOverflow);

    bitlocker::MetadataHeader too_small = headers[0];
    too_small.size = 40;
    too_small.header_size = 48;
    CHECK_STATUS(engine.validateLayout(
                     bitlocker::ByteView(media), info,
                     std::array<bitlocker::MetadataHeader, 3>{
                         too_small, headers[1], headers[2]}),
                 bitlocker::Status::SizeBelowHeader);
}

void test_datum_bounds_trailing_and_depth() {
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    bitlocker::DatumTree tree;

    testfixture::Bytes too_small_size(8, 0);
    testfixture::putLe16(too_small_size, 0, 7);
    testfixture::putLe16(too_small_size, 2,
                         static_cast<std::uint16_t>(bitlocker::EntryType::Vmk));
    testfixture::putLe16(too_small_size, 4,
                         static_cast<std::uint16_t>(bitlocker::ValueType::Vmk));
    CHECK_STATUS(engine.parseDatumTree(bitlocker::ByteView(too_small_size), tree),
                 bitlocker::Status::DatumSizeBelowHeader);

    testfixture::Bytes declared_beyond_region(8, 0);
    testfixture::putLe16(declared_beyond_region, 0, 100);
    testfixture::putLe16(declared_beyond_region, 2,
                         static_cast<std::uint16_t>(bitlocker::EntryType::Vmk));
    testfixture::putLe16(declared_beyond_region, 4,
                         static_cast<std::uint16_t>(bitlocker::ValueType::Vmk));
    CHECK_STATUS(engine.parseDatumTree(bitlocker::ByteView(declared_beyond_region), tree),
                 bitlocker::Status::DatumOutOfBounds);

    testfixture::Bytes malformed_child(8, 0);
    testfixture::putLe16(malformed_child, 0, 100);
    testfixture::putLe16(malformed_child, 2,
                         static_cast<std::uint16_t>(bitlocker::EntryType::Vmk));
    testfixture::putLe16(malformed_child, 4,
                         static_cast<std::uint16_t>(bitlocker::ValueType::Vmk));
    testfixture::Bytes container_value(16, 0xAA);
    container_value.insert(container_value.end(), malformed_child.begin(),
                          malformed_child.end());
    const testfixture::Bytes nested_out_of_bounds = testfixture::makeDatum(
        static_cast<std::uint16_t>(bitlocker::EntryType::Vmk),
        static_cast<std::uint16_t>(bitlocker::ValueType::Vmk),
        container_value);
    CHECK_STATUS(engine.parseDatumTree(bitlocker::ByteView(nested_out_of_bounds), tree),
                 bitlocker::Status::DatumOutOfBounds);

    testfixture::Bytes trailing = testfixture::makeDatum(
        static_cast<std::uint16_t>(bitlocker::EntryType::VolumeHeaderBlock),
        static_cast<std::uint16_t>(bitlocker::ValueType::Key),
        testfixture::Bytes{0x01, 0x02});
    trailing.push_back(0xEE);
    CHECK_STATUS(engine.parseDatumTree(bitlocker::ByteView(trailing), tree),
                 bitlocker::Status::TrailingBytes);

    const testfixture::Bytes deep_chain = testfixture::buildNestedChain(40);
    bitlocker::ParseOptions shallow_options;
    shallow_options.max_nesting_depth = 4;
    CHECK_STATUS(engine.parseDatumTree(bitlocker::ByteView(deep_chain), tree,
                                      shallow_options),
                 bitlocker::Status::NestingTooDeep);
}

void test_stretch_key_derivation() {
    const testfixture::Bytes secret = bitlocker::encodeUtf16Le("password");
    const std::array<std::uint8_t, 16> salt = {
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
    std::array<std::uint8_t, bitlocker::kSha256Size> kek{};

    CHECK_STATUS(bitlocker::deriveStretchKek(
                     bitlocker::ByteView(secret), bitlocker::ByteView(salt),
                     8, 16, testcrypto::sha256Callback(), kek),
                 bitlocker::Status::WeakStretchIterations);

    constexpr std::uint32_t iterations = 8;
    CHECK_STATUS(bitlocker::deriveStretchKek(
                     bitlocker::ByteView(secret), bitlocker::ByteView(salt),
                     iterations, 1, testcrypto::sha256Callback(), kek),
                 bitlocker::Status::Ok);

    std::array<std::uint8_t, 32> secret_hash{};
    testcrypto::sha256(secret.data(), secret.size(), secret_hash.data());
    std::array<std::uint8_t, 32> password_hash{};
    testcrypto::sha256(secret_hash.data(), secret_hash.size(), password_hash.data());
    std::array<std::uint8_t, 32> expected{};
    for (std::uint32_t i = 0; i < iterations; ++i) {
        testfixture::Bytes block;
        block.insert(block.end(), expected.begin(), expected.end());
        block.insert(block.end(), password_hash.begin(), password_hash.end());
        block.insert(block.end(), salt.begin(), salt.end());
        const std::size_t counter_offset = block.size();
        block.resize(block.size() + 8);
        testfixture::putLe64(block, counter_offset, i);
        testcrypto::sha256(block.data(), block.size(), expected.data());
    }
    CHECK(kek == expected);

    int sha_calls = 0;
    const bitlocker::Sha256Callback counting_sha =
        [&](bitlocker::ByteView input,
            std::array<std::uint8_t, bitlocker::kSha256Size>& digest) {
            ++sha_calls;
            testcrypto::sha256(input.data, input.size, digest.data());
            return true;
        };
    std::array<std::uint8_t, 32> counted_kek{};
    CHECK_STATUS(bitlocker::deriveStretchKek(
                     bitlocker::ByteView(secret), bitlocker::ByteView(salt),
                     3, 1, counting_sha, counted_kek),
                 bitlocker::Status::Ok);
    CHECK(sha_calls == 5);
}

void test_vmk_fvek_unlock_success() {
    const testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    const testfixture::Bytes media = testfixture::buildStandardImage(spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    bitlocker::MemoryWatermark watermark(0);
    const bitlocker::UnlockRequest request = makeRequest(spec);
    bitlocker::UnlockResult result;

    CHECK_STATUS(engine.unlock(bitlocker::ByteView(media), request, &watermark,
                              result),
                 bitlocker::Status::Ok);
    CHECK(result.volume_master_key == spec.vmk);
    CHECK(result.full_volume_encryption_key == spec.fvek);
    CHECK(result.protection_id == spec.protection_id);
    CHECK(result.generation == 3U);
    CHECK(result.selected_copy == 0U);
    CHECK(result.stretch_iterations == spec.stretch_iterations);
    CHECK(result.volume_master_key.size() == 32U);
    CHECK(result.full_volume_encryption_key.size() == 32U);
    CHECK(watermark.generation() == 3U);
}

void test_protector_password_and_tag_failures() {
    const testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    const testfixture::Bytes media = testfixture::buildStandardImage(spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    const bitlocker::UnlockRequest request = makeRequest(spec);
    bitlocker::UnlockResult result;

    bitlocker::UnlockRequest wrong_id = request;
    wrong_id.protection_id.fill(0);
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(media), wrong_id, nullptr, result),
                 bitlocker::Status::ProtectionNotFound);

    bitlocker::UnlockRequest wrong_password = request;
    wrong_password.secret = bitlocker::encodeUtf16Le("incorrect-password");
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(media), wrong_password, nullptr,
                              result),
                 bitlocker::Status::AuthenticationFailed);

    testfixture::ReplicaSpec tampered = testfixture::defaultSpec();
    tampered.tamper_vmk_tag = true;
    const testfixture::Bytes tampered_media =
        testfixture::buildStandardImage(tampered);
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(tampered_media), request, nullptr,
                              result),
                 bitlocker::Status::AuthenticationFailed);
}

void test_clear_key_and_algorithm_downgrade_blocked() {
    const testfixture::ReplicaSpec default_spec = testfixture::defaultSpec();
    const bitlocker::UnlockRequest request = makeRequest(default_spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    bitlocker::UnlockResult result;

    testfixture::ReplicaSpec clear_spec = testfixture::defaultSpec();
    clear_spec.algorithm =
        static_cast<std::uint32_t>(bitlocker::FvekAlgorithm::ClearKey);
    const testfixture::Bytes clear_media = testfixture::buildStandardImage(clear_spec);
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(clear_media), request, nullptr,
                              result),
                 bitlocker::Status::ClearKeyRejected);

    testfixture::ReplicaSpec downgraded_spec = testfixture::defaultSpec();
    downgraded_spec.algorithm =
        static_cast<std::uint32_t>(bitlocker::FvekAlgorithm::Aes128Ccm);
    const testfixture::Bytes downgraded_media =
        testfixture::buildStandardImage(downgraded_spec);
    bitlocker::UnlockRequest pinned_request = request;
    pinned_request.allowed_fvek_algorithms = {
        static_cast<std::uint32_t>(bitlocker::FvekAlgorithm::Aes256Ccm)};
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(downgraded_media),
                              pinned_request, nullptr, result),
                 bitlocker::Status::AlgorithmDowngrade);

    testfixture::ReplicaSpec raw_fvek_spec = testfixture::defaultSpec();
    raw_fvek_spec.raw_fvek = true;
    const testfixture::Bytes raw_fvek_media =
        testfixture::buildStandardImage(raw_fvek_spec);
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(raw_fvek_media), request, nullptr,
                              result),
                 bitlocker::Status::ClearKeyRejected);
}

void test_cross_item_nonce_reuse_blocked() {
    testfixture::ReplicaSpec spec = testfixture::defaultSpec();
    spec.fvek_nonce = spec.vmk_nonce;
    const testfixture::Bytes media = testfixture::buildStandardImage(spec);
    bitlocker::BitlockerMetadata engine{testcrypto::makeCryptoHost()};
    const bitlocker::UnlockRequest request = makeRequest(spec);
    bitlocker::UnlockResult result;
    CHECK_STATUS(engine.unlock(bitlocker::ByteView(media), request, nullptr, result),
                 bitlocker::Status::NonceReuse);
}

void test_missing_crypto_callback_reported() {
    const testfixture::Bytes media =
        testfixture::buildStandardImage(testfixture::defaultSpec());
    bitlocker::BitlockerMetadata engine{bitlocker::CryptoHost{}};
    bitlocker::ConsensusResult consensus;
    CHECK_STATUS(engine.resolveConsensus(bitlocker::ByteView(media), nullptr,
                                        consensus),
                 bitlocker::Status::CryptoCallbackMissing);
}

}  // namespace

int main() {
    RUN_TEST(crypto_known_vectors);
    RUN_TEST(info_header_decoding);
    RUN_TEST(three_replica_consensus);
    RUN_TEST(tampered_replica_is_excluded);
    RUN_TEST(rollback_is_blocked_by_watermark);
    RUN_TEST(same_generation_content_conflict);
    RUN_TEST(layout_rejects_overlap_and_overflow);
    RUN_TEST(datum_bounds_trailing_and_depth);
    RUN_TEST(stretch_key_derivation);
    RUN_TEST(vmk_fvek_unlock_success);
    RUN_TEST(protector_password_and_tag_failures);
    RUN_TEST(clear_key_and_algorithm_downgrade_blocked);
    RUN_TEST(cross_item_nonce_reuse_blocked);
    RUN_TEST(missing_crypto_callback_reported);

    std::printf("\n%d test groups, %d checks, %d failures\n", g_tests, g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
