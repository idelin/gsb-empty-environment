#include "test_framework.hpp"

#include "ccm_known_vectors.hpp"
#include "isa100/ccm_star.hpp"

using namespace isa100;
using namespace isa100_test;

namespace {

std::array<Byte, 16> to_key(const std::vector<std::uint8_t>& input) {
    std::array<Byte, 16> key{};
    for (std::size_t i = 0; i < key.size() && i < input.size(); ++i) key[i] = input[i];
    return key;
}

std::array<Byte, 13> to_nonce(const std::vector<std::uint8_t>& input) {
    std::array<Byte, 13> nonce{};
    for (std::size_t i = 0; i < nonce.size() && i < input.size(); ++i) nonce[i] = input[i];
    return nonce;
}

} // namespace

TEST_CASE(ccm_known_answer_vectors_match_independent_oracle) {
    for (const test_vectors::CcmVector& vector : test_vectors::ccm_vectors()) {
        CcmStarParams params;
        params.key = to_key(vector.key);
        params.nonce = to_nonce(vector.nonce);
        params.aad = ByteSpan(vector.aad);
        params.mic_len = vector.mic_len;
        params.encrypt_payload = true;

        Result<Bytes> sealed = ccm_star_seal(params, ByteSpan(vector.plaintext));
        CHECK_STATUS_OK(sealed.status());
        if (sealed.ok()) {
            Bytes expected;
            expected.insert(expected.end(), vector.ciphertext.begin(), vector.ciphertext.end());
            expected.insert(expected.end(), vector.mic.begin(), vector.mic.end());
            CHECK_EQ(hex_encode(sealed.value()), hex_encode(expected));

            Bytes input = expected;
            Result<Bytes> opened = ccm_star_open(params, ByteSpan(input));
            CHECK_STATUS_OK(opened.status());
            if (opened.ok()) {
                CHECK_EQ(hex_encode(opened.value()), hex_encode(vector.plaintext));
            }
        }
    }
}

TEST_CASE(ccm_rfc3610_vector_exact_bytes) {
    const auto vectors = test_vectors::ccm_vectors();
    const test_vectors::CcmVector* v4 = nullptr;
    const test_vectors::CcmVector* v16 = nullptr;
    for (const auto& vector : vectors) {
        if (std::string(vector.name) == "rfc3610_v1_mic32") v4 = &vector;
        if (std::string(vector.name) == "rfc3610_v1_mic128") v16 = &vector;
    }
    CHECK(v4 != nullptr);
    CHECK(v16 != nullptr);
    if (v4 != nullptr) {
        CHECK_EQ(hex_encode(v4->ciphertext), "604bb2fa70ecf7a447e6948bc310035b");
        CHECK_EQ(hex_encode(v4->mic), "869d3ce3");
    }
    if (v16 != nullptr) {
        CHECK_EQ(hex_encode(v16->mic), "0f8a26190fdf64ecba7aa4352ccc7417");
    }
}

TEST_CASE(ccm_auth_only_mic_matches_ccm_oracle_tag) {
    const auto vectors = test_vectors::ccm_vectors();
    const test_vectors::CcmVector* vector = nullptr;
    for (const auto& candidate : vectors) {
        if (std::string(candidate.name) == "rfc3610_v1_mic128") vector = &candidate;
    }
    CHECK(vector != nullptr);
    if (vector == nullptr) return;

    CcmStarParams params;
    params.key = to_key(vector->key);
    params.nonce = to_nonce(vector->nonce);
    params.aad = ByteSpan(vector->aad);
    params.mic_len = 16;
    params.encrypt_payload = false; // MIC-only security level

    Result<Bytes> sealed = ccm_star_seal(params, ByteSpan(vector->plaintext));
    CHECK_STATUS_OK(sealed.status());
    if (sealed.ok()) {
        const Bytes& output = sealed.value();
        CHECK_EQ(output.size(), vector->plaintext.size() + 16);
        CHECK(std::equal(output.begin(), output.begin() + static_cast<std::ptrdiff_t>(vector->plaintext.size()),
                         vector->plaintext.begin()));
        Bytes mic_suffix(output.end() - 16, output.end());
        CHECK_EQ(hex_encode(mic_suffix), hex_encode(vector->mic));

        Result<Bytes> opened = ccm_star_open(params, ByteSpan(output));
        CHECK_STATUS_OK(opened.status());
        if (opened.ok()) CHECK_EQ(hex_encode(opened.value()), hex_encode(vector->plaintext));
    }
}

TEST_CASE(ccm_detects_ciphertext_and_mic_tampering) {
    const auto vectors = test_vectors::ccm_vectors();
    const test_vectors::CcmVector& vector = vectors.front();
    CcmStarParams params;
    params.key = to_key(vector.key);
    params.nonce = to_nonce(vector.nonce);
    params.aad = ByteSpan(vector.aad);
    params.mic_len = vector.mic_len;
    params.encrypt_payload = true;

    Bytes frame = vector.ciphertext;
    frame.insert(frame.end(), vector.mic.begin(), vector.mic.end());

    Bytes tampered_payload = frame;
    tampered_payload[0] = static_cast<Byte>(tampered_payload[0] ^ 0x01);
    CHECK_ERROR_CODE(ccm_star_open(params, ByteSpan(tampered_payload)), ErrorCode::MicInvalid);

    Bytes tampered_mic = frame;
    tampered_mic.back() = static_cast<Byte>(tampered_mic.back() ^ 0xFF);
    CHECK_ERROR_CODE(ccm_star_open(params, ByteSpan(tampered_mic)), ErrorCode::MicInvalid);

    Bytes tampered_aad = vector.aad;
    if (!tampered_aad.empty()) {
        CcmStarParams aad_params = params;
        aad_params.aad = ByteSpan(tampered_aad);
        tampered_aad[0] = static_cast<Byte>(tampered_aad[0] ^ 0x80);
        CHECK_ERROR_CODE(ccm_star_open(aad_params, ByteSpan(frame)), ErrorCode::MicInvalid);
    }
}

TEST_CASE(ccm_all_mic_lengths_roundtrip) {
    const std::array<Byte, 16> key = hex16("0123456789abcdef0123456789abcdef");
    const std::array<Byte, 13> nonce = hex_array<13>("0102030405060708090a0b0c0d");
    const Bytes aad = hex_decode("aabbccdd");
    const Bytes payload = hex_decode("000102030405060708090a0b0c0d0e0f101112");

    for (const std::size_t mic_len : {4u, 8u, 16u}) {
        for (const bool encrypted : {true, false}) {
            CcmStarParams params{key, nonce, ByteSpan(aad), mic_len, encrypted};
            Result<Bytes> sealed = ccm_star_seal(params, ByteSpan(payload));
            CHECK_STATUS_OK(sealed.status());
            if (!sealed.ok()) continue;
            CHECK_EQ(sealed.value().size(), payload.size() + mic_len);

            Result<Bytes> opened = ccm_star_open(params, ByteSpan(sealed.value()));
            CHECK_STATUS_OK(opened.status());
            if (opened.ok()) CHECK_EQ(hex_encode(opened.value()), hex_encode(payload));
        }
    }
}

TEST_CASE(ccm_rejects_unsupported_mic_length) {
    CcmStarParams params;
    params.mic_len = 5;
    const Bytes payload = {0x01, 0x02};
    CHECK_ERROR_CODE(ccm_star_seal(params, ByteSpan(payload)), ErrorCode::InvalidArgument);
}
