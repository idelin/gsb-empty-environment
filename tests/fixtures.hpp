// Shared deterministic fixtures and a trivial non-cryptographic MAC used to
// stand in for caller-injected signature callbacks. These helpers are test
// only; the library itself never implements or assumes any crypto.
#pragma once

#include "minitest.hpp"
#include "pivguard/pivguard.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pivtest {

using namespace pivguard;

// Test-only concatenation sugar: pivguard::Bytes is std::vector<Byte>, which
// has no operator+ / operator+=. These overloads live in the test helper
// namespace and are never part of the library.
inline Bytes& operator+=(Bytes& destination, const Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
    return destination;
}

inline Bytes operator+(const Bytes& left, const Bytes& right) {
    Bytes combined = left;
    combined += right;
    return combined;
}

// Deterministic keyed 128-bit transform (FNV-1a lanes). Not a real signature;
// it gives the injected verifier a stable, key-separated check to exercise
// transcript/slot binding.
inline Bytes testMac(const Bytes& data, std::uint8_t key) {
    std::uint64_t h1 = 1469598103934665603ULL ^
                        (static_cast<std::uint64_t>(key) * 0x9e3779b97f4a7c15ULL);
    std::uint64_t h2 = 0xcbf29ce484222325ULL ^
                        (static_cast<std::uint64_t>(key) * 0xd6e8feb86659fd93ULL);
    for (std::size_t i = 0; i < data.size(); ++i) {
        h1 ^= static_cast<std::uint64_t>(data[i]) ^ key;
        h1 *= 1099511628211ULL;
        h2 ^= static_cast<std::uint64_t>(data[i]) + key +
              static_cast<std::uint64_t>(i & 0xff);
        h2 *= 1099511628211ULL;
    }
    Bytes mac(16);
    for (std::size_t i = 0; i < 8; ++i) {
        mac[i] = static_cast<Byte>((h1 >> (8 * (7 - static_cast<int>(i)))) & 0xff);
        mac[8 + i] =
            static_cast<Byte>((h2 >> (8 * (7 - static_cast<int>(i)))) & 0xff);
    }
    return mac;
}

inline VerifyResult checkTestMac(const Bytes& data, std::uint8_t key,
                                 const Bytes& signature) {
    const Bytes expected = testMac(data, key);
    if (signature.size() != expected.size()) {
        return VerifyResult::failure(ErrorCode::SignatureRejected,
                                     "test MAC length mismatch");
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (signature[i] != expected[i]) {
            return VerifyResult::failure(ErrorCode::SignatureRejected,
                                         "test MAC mismatch (wrong key/transcript)");
        }
    }
    return VerifyResult::success();
}

inline ChuidSignatureVerifier chuidVerifier(std::uint8_t issuerKey) {
    return [issuerKey](const Bytes& region, const Bytes& signature) {
        return checkTestMac(region, issuerKey, signature);
    };
}

// Simulates the per-slot key set of one card. Each P2 slot has an independent
// key, so a response produced by 9E cannot verify under a 9A request.
struct SlotKeyRing {
    std::map<std::uint8_t, std::uint8_t> keys = {
        {0x9A, 0xA1}, {0x9C, 0xC2}, {0x9D, 0xD3}, {0x9E, 0xE4}};

    GaResponseVerifier verifier() {
        return [this](std::uint8_t algorithmId, std::uint8_t slot,
                      const Bytes& transcript, const Bytes& signature) {
            (void)algorithmId;
            auto it = keys.find(slot);
            if (it == keys.end()) {
                return VerifyResult::failure(ErrorCode::UnknownKeyReference,
                                             "no test key for requested slot");
            }
            return checkTestMac(transcript, it->second, signature);
        };
    }

    Bytes signSlot(std::uint8_t slot, const Bytes& transcript) const {
        auto it = keys.find(slot);
        return testMac(transcript, it != keys.end() ? it->second : 0x00);
    }
};

inline Bytes responseApdu(const Bytes& body, Byte sw1 = 0x90, Byte sw2 = 0x00) {
    Bytes apdu = body;
    apdu.push_back(sw1);
    apdu.push_back(sw2);
    return apdu;
}

inline Bytes statusApdu(Byte sw1, Byte sw2) { return Bytes{sw1, sw2}; }

inline Bytes gaResponseApdu(const Bytes& signature, Byte sw1 = 0x90,
                            Byte sw2 = 0x00) {
    const Bytes responseTlv = BerTlvNode::encodeTlv(0x82, signature);
    const Bytes templateTlv = BerTlvNode::encodeTlv(0x7C, responseTlv);
    return responseApdu(templateTlv, sw1, sw2);
}

// Build a complete CHUID 0x53 TLV from explicit fields and a test signature.
inline Bytes buildChuidTlv(const Bytes& fascn25, const Bytes& guid16,
                            const std::string& expiry, std::uint8_t issuerKey,
                            bool sign = true) {
    const Bytes expiryBytes(expiry.data(), expiry.data() + expiry.size());
    const Bytes region = buildChuidSignedRegion(fascn25, guid16, expiry);
    Bytes inner;
    inner += BerTlvNode::encodeTlv(kTagFascn, fascn25);
    inner += BerTlvNode::encodeTlv(kTagGuid, guid16);
    inner += BerTlvNode::encodeTlv(kTagExpiry, expiryBytes);
    if (sign) {
        const Bytes signature = testMac(region, issuerKey);
        inner += BerTlvNode::encodeTlv(kTagChuidSignature, signature);
    } else {
        inner += BerTlvNode::encodeTlv(kTagChuidSignature, Bytes{0x00, 0x01, 0x02});
    }
    return BerTlvNode::encodeTlv(kTagChuid, inner);
}

struct ValidChuid {
    FascnFields fields{
        "1234", "567890", "12345678901234", "0001", "0002"};
    Bytes guid = bytesFromHex("0102030405060708090A0B0C0D0E0F10");
    std::string expiry = "20301231";
    std::uint8_t issuerKey = 0x77;
    Bytes fascn;
    Bytes chuidTlv;
};

inline ValidChuid makeValidChuid() {
    ValidChuid fixture;
    std::array<Byte, kFascnLength> raw{};
    VerifyResult encoded = FascnCodec::encode(fixture.fields, raw);
    if (!encoded.ok()) {
        throw std::runtime_error("fixture FASC-N encode failed: " +
                                encoded.toString());
    }
    fixture.fascn.assign(raw.begin(), raw.end());
    fixture.chuidTlv = buildChuidTlv(fixture.fascn, fixture.guid,
                                     fixture.expiry, fixture.issuerKey);
    return fixture;
}

// Deterministic non-repeating challenge/witness bytes.
inline Bytes patternedBytes(std::uint8_t seed, std::size_t length) {
    Bytes out(length);
    for (std::size_t i = 0; i < length; ++i) {
        out[i] = static_cast<Byte>(seed + static_cast<std::uint8_t>(i * 7 + 3));
    }
    return out;
}

}  // namespace pivtest
