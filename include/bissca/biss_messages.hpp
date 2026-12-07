#pragma once

#include "bissca/aes128.hpp"
#include "bissca/bigint.hpp"
#include "bissca/rsa_oaep.hpp"
#include "bissca/sha256.hpp"

namespace bissca {

// Wire profile for the BISS-CA-style control messages implemented here.
// All multi-byte integers are big-endian. Every message starts with a fixed
// 12-byte envelope:
//   u16 magic=0x4243 ('BC') | u8 version=1 | u8 type (1=EMM,2=ECM)
//   u32 seq | u16 bodyLength | u8 flags | u8 reserved
// followed by exactly bodyLength body bytes.

constexpr uint16_t BISS_CA_MAGIC = 0x4243;
constexpr uint8_t BISS_CA_VERSION = 1;
constexpr uint8_t MSG_TYPE_EMM = 0x01;
constexpr uint8_t MSG_TYPE_ECM = 0x02;

constexpr size_t RSA2048_CIPHERTEXT_LEN = 256;
constexpr size_t RECEIVER_DIGEST_LEN = Sha256::DIGEST_SIZE; // 32
constexpr size_t ESW_LEN = 16;   // session word = AES-128 key material seed
constexpr size_t CW_LEN = 16;    // even/odd control word = AES-128 key
constexpr size_t ECM_IV_LEN = 16;
constexpr size_t ECM_CW_ENVELOPE_LEN = 32; // AES-128-CBC + PKCS#7 of 16-byte CW
constexpr size_t ECM_MAC_LEN = Sha256::DIGEST_SIZE;

struct ReceiverIdentity {
    Bytes id;                 // raw receiver identifier (e.g. smartcard/host id)
    uint32_t index = 0;       // bit position in the EMM revocation bitmap

    Bytes digest() const { return sha256(id); }
};

struct MessageHeader {
    uint16_t magic = BISS_CA_MAGIC;
    uint8_t version = BISS_CA_VERSION;
    uint8_t type = 0;
    uint32_t seq = 0;
    uint16_t bodyLength = 0;
    uint8_t flags = 0;
    uint8_t reserved = 0;
};

MessageHeader parseMessageHeader(const Bytes& message, uint8_t expectedType);
Bytes buildEnvelope(uint8_t type, uint32_t seq, uint8_t flags, const Bytes& body);

// ---- EMM (Entitlement Management Message) -----------------------------------
// Body: u8 receiverDigest[32] | u16 bitmapLength | bitmap[] | u8 oaep[256]
// The OAEP-SHA-256 ciphertext wraps the 16-byte ESW to the receiver RSA key.

struct ParsedEmm {
    MessageHeader header;
    uint32_t seq = 0;
    Bytes targetDigest;
    Bytes revocationBitmap;
    Bytes oaepCiphertext;
};

Bytes buildEmm(const RsaPublicKey& receiverPublicKey, const ReceiverIdentity& receiver,
               uint32_t emmSeq, const Bytes& revocationBitmap,
               const Bytes& esw, Rng& rng, uint8_t flags = 0);
ParsedEmm parseEmm(const Bytes& message);

// ---- ECM (Entitlement Control Message) --------------------------------------
// Body (104 authenticated bytes + 32-byte HMAC):
//   u32 cp | u16 targetPid | u8 flags | u8 reserved
//   u8 ivEven[16] | u8 cwEvenEnc[32]
//   u8 ivOdd[16]  | u8 cwOddEnc[32]
//   u8 hmac[32]  (HMAC-SHA256 over the whole message prefix, key derived from ESW)

struct EcmKeys {
    Bytes aesKey; // 16-byte AES-128 key derived from ESW
    Bytes macKey; // 32-byte HMAC key derived from ESW
};

EcmKeys deriveEcmKeys(const Bytes& esw);

struct EcmPlaintext {
    uint32_t cp = 0;              // 32-bit crypto period number
    uint16_t pid = 0;             // data PID the CWs are bound to
    Bytes cwEven;                 // 16 bytes
    Bytes cwOdd;                  // 16 bytes
};

struct ParsedEcm {
    MessageHeader header;
    uint32_t cp = 0;
    uint16_t pid = 0;
    uint8_t flags = 0;
    Bytes ivEven;
    Bytes cwEvenEnc;
    Bytes ivOdd;
    Bytes cwOddEnc;
    Bytes mac;
};

Bytes buildEcm(const Bytes& esw, const EcmPlaintext& ecm, Rng& rng,
               uint32_t ecmSeq = 0, uint8_t flags = 0);
ParsedEcm parseEcm(const Bytes& message);

bool verifyEcmMac(const Bytes& message, const ParsedEcm& ecm, const EcmKeys& keys);

struct DecryptedCws {
    Bytes cwEven;
    Bytes cwOdd;
};

DecryptedCws decryptEcmCws(const ParsedEcm& ecm, const EcmKeys& keys);

} // namespace bissca
