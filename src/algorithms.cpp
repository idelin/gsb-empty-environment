#include "spdmv/algorithms.hpp"

#include <cstdio>

#include "spdmv/constants.hpp"

namespace spdmv {

namespace {

std::string hex32(uint32_t value) {
    char buf[11];
    std::snprintf(buf, sizeof(buf), "0x%08X", value);
    return std::string(buf);
}

// Check a selection mask: exactly one bit, known supported bit, and that the
// bit is offered by the requester.
Status checkSelection(uint32_t selected, uint32_t offered,
                      uint32_t knownMask, const char* fieldName,
                      std::vector<std::string>& violations, uint32_t& out) {
    out = selected;
    if (selected == 0) {
        violations.emplace_back(std::string(fieldName) + " selects no algorithm bit");
        return Status::failure(Error::AlgoZeroSelection,
                               std::string(fieldName) + " mask is zero");
    }
    if (!exactlyOneBit(selected)) {
        violations.emplace_back(std::string(fieldName) + " selects multiple bits: " +
                                hex32(selected));
        return Status::failure(Error::AlgoMultiBit,
                               std::string(fieldName) + " mask " + hex32(selected) +
                                   " has more than one bit set");
    }
    if ((selected & knownMask) == 0) {
        violations.emplace_back(std::string(fieldName) + " selects an unsupported bit: " +
                                hex32(selected));
        return Status::failure(Error::AlgoUnsupported,
                               std::string(fieldName) + " selected bit is not a supported SPDM v1.2 algorithm");
    }
    if ((selected & offered) == 0) {
        violations.emplace_back(std::string(fieldName) + " selected " + hex32(selected) +
                                " is outside the requester offer " + hex32(offered));
        return Status::failure(Error::AlgoUnsupported,
                               std::string(fieldName) + " selection is not in the negotiated intersection");
    }
    return Status::success();
}

constexpr uint32_t KNOWN_HASH_MASK =
    HASH_SHA256 | HASH_SHA384 | HASH_SHA512 | HASH_SHA3_256 |
    HASH_SHA3_384 | HASH_SHA3_512 | HASH_SM3;

constexpr uint32_t KNOWN_ASYM_MASK =
    ASYM_RSASSA_2048 | ASYM_RSAPSS_2048 | ASYM_RSASSA_3072 |
    ASYM_RSAPSS_3072 | ASYM_ECDSA_P256 | ASYM_RSASSA_4096 |
    ASYM_RSAPSS_4096 | ASYM_ECDSA_P384 | ASYM_ECDSA_P521;

constexpr uint32_t KNOWN_DHE_MASK =
    DHE_FFDHE_2048 | DHE_FFDHE_3072 | DHE_FFDHE_4096 | DHE_FFDHE_8192 |
    DHE_SECP256R1 | DHE_SECP384R1 | DHE_SECP521R1;

constexpr uint32_t KNOWN_AEAD_MASK =
    AEAD_AES_128_GCM | AEAD_AES_256_GCM | AEAD_CHACHA20_POLY1305 |
    AEAD_AES_128_CCM | AEAD_AES_256_CCM;

}  // namespace

const char* baseHashName(uint32_t bit) {
    switch (bit) {
        case HASH_SHA256: return "SHA-256";
        case HASH_SHA384: return "SHA-384";
        case HASH_SHA512: return "SHA-512";
        case HASH_SHA3_256: return "SHA3-256";
        case HASH_SHA3_384: return "SHA3-384";
        case HASH_SHA3_512: return "SHA3-512";
        case HASH_SM3: return "SM3";
        default: return "UNKNOWN";
    }
}

const char* baseAsymName(uint32_t bit) {
    switch (bit) {
        case ASYM_RSASSA_2048: return "RSASSA-2048";
        case ASYM_RSAPSS_2048: return "RSAPSS-2048";
        case ASYM_RSASSA_3072: return "RSASSA-3072";
        case ASYM_RSAPSS_3072: return "RSAPSS-3072";
        case ASYM_ECDSA_P256: return "ECDSA-P256";
        case ASYM_RSASSA_4096: return "RSASSA-4096";
        case ASYM_RSAPSS_4096: return "RSAPSS-4096";
        case ASYM_ECDSA_P384: return "ECDSA-P384";
        case ASYM_ECDSA_P521: return "ECDSA-P521";
        default: return "UNKNOWN";
    }
}

const char* dheName(uint32_t bit) {
    switch (bit) {
        case DHE_FFDHE_2048: return "FFDHE-2048";
        case DHE_FFDHE_3072: return "FFDHE-3072";
        case DHE_FFDHE_4096: return "FFDHE-4096";
        case DHE_FFDHE_8192: return "FFDHE-8192";
        case DHE_SECP256R1: return "SECP256R1";
        case DHE_SECP384R1: return "SECP384R1";
        case DHE_SECP521R1: return "SECP521R1";
        default: return "UNKNOWN";
    }
}

const char* aeadName(uint32_t bit) {
    switch (bit) {
        case AEAD_AES_128_GCM: return "AES-128-GCM";
        case AEAD_AES_256_GCM: return "AES-256-GCM";
        case AEAD_CHACHA20_POLY1305: return "ChaCha20-Poly1305";
        case AEAD_AES_128_CCM: return "AES-128-CCM";
        case AEAD_AES_256_CCM: return "AES-256-CCM";
        default: return "UNKNOWN";
    }
}

const char* keyScheduleName(uint32_t bit) {
    return bit == KEY_SCHEDULE_HMAC_HASH ? "HMAC-HASH" : "UNKNOWN";
}

Status validateAlgorithmSelection(const AlgorithmsMessage& response,
                                 const AlgorithmOffer& offer,
                                 AlgorithmReport* report) {
    AlgorithmReport local;
    AlgorithmReport& r = report != nullptr ? *report : local;
    r.violations.clear();

    // The parser already enforced structural/reserved constraints.  Here we
    // enforce the cryptographic selection policy.
    Status firstError;
    auto check = [&](uint32_t selected, uint32_t offered, uint32_t knownMask,
                     const char* fieldName, uint32_t& out) {
        Status st = checkSelection(selected, offered, knownMask, fieldName,
                                   r.violations, out);
        if (!st.ok() && firstError.ok()) {
            firstError = st;
        }
    };
    check(response.baseAsymAlgo, offer.baseAsym, KNOWN_ASYM_MASK,
          "BaseAsymAlgo", r.selectedBaseAsym);
    check(response.baseHashAlgo, offer.baseHash, KNOWN_HASH_MASK,
          "BaseHashAlgo", r.selectedBaseHash);
    check(response.dheMask, offer.dhe, KNOWN_DHE_MASK,
          "DHE", r.selectedDhe);
    check(response.aeadMask, offer.aead, KNOWN_AEAD_MASK,
          "AEAD", r.selectedAead);
    check(response.keyScheduleMask, offer.keySchedule,
          KEY_SCHEDULE_HMAC_HASH, "KeySchedule", r.selectedKeySchedule);

    if (response.dheMask == 0) {
        r.violations.emplace_back("DHE algorithm table entry missing");
    }
    if (response.aeadMask == 0) {
        r.violations.emplace_back("AEAD algorithm table entry missing");
    }
    if (response.keyScheduleMask == 0) {
        r.violations.emplace_back("KeySchedule algorithm table entry missing");
    }

    r.valid = r.violations.empty();
    if (!r.valid) {
        if (firstError.ok()) {
            firstError = Status::failure(Error::AlgoZeroSelection,
                                         "missing required algorithm table entry");
        }
        firstError.message = "invalid algorithm selection: " + r.violations.front();
        return firstError;
    }
    return Status::success();
}

}  // namespace spdmv
