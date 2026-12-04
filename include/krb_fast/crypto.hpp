#pragma once

#include "krb_fast/bytes.hpp"

#include <cstdint>
#include <string>

namespace krb_fast {

// Kerberos encryption types relevant to FAST. The verification library only
// arbitrates etypes 17/18; weak legacy etypes are rejected by policy.
inline constexpr std::int32_t kEtypeDesCbcCrc = 1;
inline constexpr std::int32_t kEtypeDesCbcMd4 = 2;
inline constexpr std::int32_t kEtypeDesCbcMd5 = 3;
inline constexpr std::int32_t kEtypeDes3CbcSha1 = 16;
inline constexpr std::int32_t kEtypeAes128CtsHmacSha196 = 17;
inline constexpr std::int32_t kEtypeAes256CtsHmacSha196 = 18;
inline constexpr std::int32_t kEtypeRc4Hmac = 23;
inline constexpr std::int32_t kEtypeRc4HmacExp = 24;

// RFC 3962 checksum types paired with etype 17/18.
inline constexpr std::int32_t kCksumHmacSha196Aes128 = 15;
inline constexpr std::int32_t kCksumHmacSha196Aes256 = 16;

// RFC 6113 key usage numbers (Section 7 / protocol constants).
enum class KeyUsage : std::int32_t {
    FastReqChecksum = 50,  // req-checksum over the outer KDC-REQ-BODY
    FastEncReq = 51,       // enc-fast-req (KrbFastReq)
    FastEncRep = 52,       // enc-fast-rep (KrbFastResponse)
    FastFinished = 53,     // KrbFastFinished ticket-checksum
};

// PA-DATA types.
inline constexpr std::int32_t kPaDataTgsReq = 1;
inline constexpr std::int32_t kPaDataEncTimestamp = 2;
inline constexpr std::int32_t kPaDataFxCookie = 133;
inline constexpr std::int32_t kPaDataFxFast = 136;
inline constexpr std::int32_t kPaDataFxError = 137;

// FAST armor types (IANA Kerberos Parameters / RFC 6113).
inline constexpr std::int32_t kFastArmorApRequest = 1;

// RFC 6113 Section 5.1 CF2 pepper strings used by the FAST key schedule.
inline constexpr const char* kPepperSubkeyArmor = "subkeyarmor";
inline constexpr const char* kPepperTicketArmor = "ticketarmor";
inline constexpr const char* kPepperStrengthenKey = "strengthenkey";
inline constexpr const char* kPepperReplyKey = "replykey";

struct Key {
    std::int32_t etype = 0;
    Bytes material;

    bool validAes() const {
        return (etype == kEtypeAes128CtsHmacSha196 && material.size() == 16) ||
               (etype == kEtypeAes256CtsHmacSha196 && material.size() == 32);
    }
};

struct CryptoStatus {
    bool ok = true;
    std::string error;

    static CryptoStatus success() { return CryptoStatus{true, {}}; }
    static CryptoStatus failure(std::string message) {
        return CryptoStatus{false, std::move(message)};
    }
};

// Host-injected cryptographic backend. The verification core never implements
// Kerberos crypto itself: an enterprise gateway supplies an engine backed by
// its HSM / KMS / vetted crypto module. The reference SoftwareCrypto in
// software_crypto.hpp is a zero-dependency example used by the unit tests.
class ICryptoEngine {
public:
    virtual ~ICryptoEngine() = default;

    // KRB-FX-CF2 (RFC 6113 Section 5.1):
    //   out = random-to-key( PRF+(K1, pepper1) XOR PRF+(K2, pepper2) )
    // The output key has `out_etype` (17 -> 16 octets, 18 -> 32 octets).
    virtual CryptoStatus cf2(const Key& key1, ByteSpan pepper1,
                              const Key& key2, ByteSpan pepper2,
                              std::int32_t out_etype, Key& out) = 0;

    // Seal a Kerberos plaintext structure (DER of KrbFastReq/KrbFastResponse)
    // with the AES-CTS-HMAC-SHA1-96 profile (etype 17/18) and key usage.
    // Returns the EncryptedData.cipher octets (Kerberos framing included).
    virtual CryptoStatus aesEncrypt(const Key& key, KeyUsage usage,
                                     ByteSpan plaintext, Bytes& cipher) = 0;

    // Open the cipher produced by aesEncrypt; verifies the integrated MAC
    // and returns the plaintext structure bytes.
    virtual CryptoStatus aesDecrypt(const Key& key, KeyUsage usage,
                                    ByteSpan cipher, Bytes& plaintext) = 0;

    // Keyed checksum (HMAC-SHA1-96, cksumtype 15/16) over `data` with the
    // given key usage folded in according to the Kerberos usage convention.
    virtual CryptoStatus checksum(std::int32_t cksum_type, const Key& key,
                                  KeyUsage usage, ByteSpan data,
                                  Bytes& mac) = 0;
};

}  // namespace krb_fast
