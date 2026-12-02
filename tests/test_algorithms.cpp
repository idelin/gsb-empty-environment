#include "spdmv_test.hpp"

#include "spdmv/spdmv.hpp"

using namespace spdmv;

static Bytes legalAlgorithmsResponse() {
    return buildAlgorithmsResponse(SPDM_VER_1_2, ASYM_ECDSA_P256, HASH_SHA256,
                                   DHE_SECP256R1, AEAD_AES_128_GCM,
                                   KEY_SCHEDULE_HMAC_HASH);
}

SPDMV_TEST(algorithm_legal_single_bit_selection) {
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(legalAlgorithmsResponse(), parsed));
    AlgorithmReport report;
    CHECK_STATUS_OK(
        validateAlgorithmSelection(parsed, defaultAlgorithmOffer(), &report));
    CHECK_EQ(report.selectedBaseAsym, ASYM_ECDSA_P256);
    CHECK_EQ(report.selectedBaseHash, HASH_SHA256);
    CHECK_EQ(report.selectedDhe, DHE_SECP256R1);
    CHECK_EQ(report.selectedAead, AEAD_AES_128_GCM);
    CHECK_EQ(report.selectedKeySchedule, KEY_SCHEDULE_HMAC_HASH);
    CHECK_EQ(std::string(baseHashName(report.selectedBaseHash)), "SHA-256");
    CHECK_EQ(std::string(dheName(report.selectedDhe)), "SECP256R1");
}

SPDMV_TEST(algorithm_multi_bit_base_asym_blocked) {
    Bytes msg = legalAlgorithmsResponse();
    leWrite32(msg.data() + ALG_OFFSET_BASE_ASYM,
              ASYM_ECDSA_P256 | ASYM_ECDSA_P384);  // two bits
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));
    AlgorithmReport report;
    Status st = validateAlgorithmSelection(parsed, defaultAlgorithmOffer(), &report);
    CHECK_ERROR_CODE(st, AlgoMultiBit);
    CHECK_FALSE(report.valid);
    bool mentions = false;
    for (const auto& v : report.violations)
        if (v.find("BaseAsymAlgo selects multiple bits") != std::string::npos)
            mentions = true;
    CHECK_TRUE(mentions);
}

SPDMV_TEST(algorithm_zero_base_hash_blocked) {
    Bytes msg = legalAlgorithmsResponse();
    leWrite32(msg.data() + ALG_OFFSET_BASE_HASH, 0);
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));
    AlgorithmReport report;
    CHECK_ERROR_CODE(validateAlgorithmSelection(parsed, defaultAlgorithmOffer(),
                                                 &report),
                     AlgoZeroSelection);
}

SPDMV_TEST(algorithm_multi_bit_dhe_blocked) {
    Bytes msg = legalAlgorithmsResponse();
    // First table entry (DHE) starts at ALG_MSG_PREFIX_SIZE; its u16 mask is
    // at offset +2.
    leWrite16(msg.data() + ALG_MSG_PREFIX_SIZE + 2,
              static_cast<uint16_t>(DHE_SECP256R1 | DHE_SECP384R1));
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));
    CHECK_EQ(popcount32(parsed.dheMask), 2u);
    CHECK_ERROR_CODE(validateAlgorithmSelection(parsed, defaultAlgorithmOffer()),
                     AlgoMultiBit);
}

SPDMV_TEST(algorithm_zero_aead_blocked) {
    Bytes msg = legalAlgorithmsResponse();
    // AEAD is the second 4-byte classic entry: offset 16 + 4.
    leWrite16(msg.data() + ALG_MSG_PREFIX_SIZE + 4 + 2, 0);
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));
    CHECK_EQ(parsed.aeadMask, 0u);
    CHECK_ERROR_CODE(validateAlgorithmSelection(parsed, defaultAlgorithmOffer()),
                     AlgoZeroSelection);
}

SPDMV_TEST(algorithm_selection_must_lie_in_offer_intersection) {
    Bytes msg = buildAlgorithmsResponse(SPDM_VER_1_2, ASYM_ECDSA_P384,
                                       HASH_SHA384, DHE_SECP384R1,
                                       AEAD_AES_256_GCM,
                                       KEY_SCHEDULE_HMAC_HASH);
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));

    AlgorithmOffer sha256Only = defaultAlgorithmOffer();
    sha256Only.baseHash = HASH_SHA256;
    sha256Only.baseAsym = ASYM_ECDSA_P256;
    sha256Only.dhe = DHE_SECP256R1;
    sha256Only.aead = AEAD_AES_128_GCM;
    CHECK_ERROR_CODE(validateAlgorithmSelection(parsed, sha256Only),
                     AlgoUnsupported);

    // The full default offer is the intersection the responder chose from.
    CHECK_STATUS_OK(
        validateAlgorithmSelection(parsed, defaultAlgorithmOffer()));
}

SPDMV_TEST(algorithm_unknown_single_bit_rejected) {
    Bytes msg = legalAlgorithmsResponse();
    leWrite32(msg.data() + ALG_OFFSET_BASE_HASH, (1u << 31));  // unknown bit
    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));
    CHECK_TRUE(exactlyOneBit(parsed.baseHashAlgo));
    CHECK_ERROR_CODE(validateAlgorithmSelection(parsed, defaultAlgorithmOffer()),
                     AlgoUnsupported);
}

SPDMV_TEST(algorithm_reserved_and_truncation) {
    Bytes msg = legalAlgorithmsResponse();
    leWrite16(msg.data() + ALG_OFFSET_RESERVED, 0x0001);
    AlgorithmsMessage parsed;
    CHECK_ERROR_CODE(parseAlgorithmsMessage(msg, parsed), ReservedBitsSet);

    Bytes truncated = legalAlgorithmsResponse();
    truncated.resize(ALG_MSG_PREFIX_SIZE + 1);
    CHECK_ERROR_CODE(parseAlgorithmsMessage(truncated, parsed), Truncated);

    Bytes trailing = legalAlgorithmsResponse();
    trailing.push_back(0x00);
    CHECK_ERROR_CODE(parseAlgorithmsMessage(trailing, parsed), LengthMismatch);
}

SPDMV_TEST(algorithm_packed_table_encoding_tolerated) {
    // Hand-craft a v1.2/generalized table entry whose count byte is 0x20
    // (FixedAlgByteCount=2, ExtAlgCount=0) followed by a u16 DHE mask.
    Bytes msg;
    appendByte(msg, SPDM_VER_1_2);
    appendByte(msg, CODE_ALGORITHMS);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendByte(msg, 1);  // one table entry
    appendByte(msg, 0);  // outer ExtAlgCount
    appendLe16(msg, 0);  // reserved
    appendLe32(msg, ASYM_ECDSA_P256);
    appendLe32(msg, HASH_SHA256);
    appendByte(msg, ALG_TYPE_DHE);
    appendByte(msg, 0x20);  // packed: 2 fixed mask bytes
    appendLe16(msg, DHE_SECP256R1);

    AlgorithmsMessage parsed;
    CHECK_STATUS_OK(parseAlgorithmsMessage(msg, parsed));
    CHECK_EQ(parsed.entries.size(), 1u);
    CHECK_TRUE(parsed.entries[0].packedEncoding);
    CHECK_EQ(parsed.dheMask, DHE_SECP256R1);

    AlgorithmOffer offer = defaultAlgorithmOffer();
    // Missing AEAD/KeySchedule entries -> report violations but DHE itself ok.
    AlgorithmReport report;
    Status st = validateAlgorithmSelection(parsed, offer, &report);
    CHECK_FALSE(st.ok());
    bool missingAead = false;
    for (const auto& v : report.violations)
        if (v.find("AEAD algorithm table entry missing") != std::string::npos)
            missingAead = true;
    CHECK_TRUE(missingAead);
}
