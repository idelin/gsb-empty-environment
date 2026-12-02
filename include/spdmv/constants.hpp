#pragma once

#include <cstddef>
#include <cstdint>

namespace spdmv {

// ---------------------------------------------------------------------------
// SPDM version byte encoding (high nibble major, low nibble minor).
// DSP0274 v1.2 uses 0x12.
// ---------------------------------------------------------------------------
constexpr uint8_t SPDM_VER_1_0 = 0x10;
constexpr uint8_t SPDM_VER_1_1 = 0x11;
constexpr uint8_t SPDM_VER_1_2 = 0x12;
constexpr uint8_t SPDM_VER_1_3 = 0x13;

// The GET_VERSION / VERSION header itself is encoded with the base header
// version so that every revision can parse the version negotiation exchange.
constexpr uint8_t SPDM_HEADER_VERSION_NEGOTIATION = SPDM_VER_1_0;

// ---------------------------------------------------------------------------
// Request / response codes (DSP0274 v1.2 message code table).
// Requests carry bit 7 (0x80); responses use the assigned response codes.
// ---------------------------------------------------------------------------
constexpr uint8_t CODE_GET_VERSION = 0x84;
constexpr uint8_t CODE_VERSION = 0x04;

constexpr uint8_t CODE_GET_CAPABILITIES = 0x81;
constexpr uint8_t CODE_CAPABILITIES = 0x61;

constexpr uint8_t CODE_NEGOTIATE_ALGORITHMS = 0x82;
constexpr uint8_t CODE_ALGORITHMS = 0x62;

constexpr uint8_t CODE_GET_DIGESTS = 0x83;
constexpr uint8_t CODE_DIGESTS = 0x03;

constexpr uint8_t CODE_GET_CERTIFICATE = 0x85;
constexpr uint8_t CODE_CERTIFICATE = 0x02;

constexpr uint8_t CODE_CHALLENGE = 0x86;
constexpr uint8_t CODE_CHALLENGE_AUTH = 0x64;

constexpr uint8_t CODE_GET_MEASUREMENTS = 0x87;
constexpr uint8_t CODE_MEASUREMENTS = 0x60;

constexpr uint8_t CODE_KEY_EXCHANGE = 0x88;
constexpr uint8_t CODE_KEY_EXCHANGE_RSP = 0x65;

constexpr uint8_t CODE_FINISH = 0x89;
constexpr uint8_t CODE_FINISH_RSP = 0x66;

constexpr uint8_t CODE_ERROR = 0x7F;

// ---------------------------------------------------------------------------
// Fixed sizes
// ---------------------------------------------------------------------------
constexpr size_t SPDM_HEADER_SIZE = 4;
constexpr size_t SPDM_NONCE_SIZE = 32;
constexpr size_t SPDM_MAX_HASH_SIZE = 64;  // SHA-512

// DMTF measurement block common header:
//   MeasurementSpecification(1) + MeasurementIndex(1) +
//   DMTFSpecMeasurementValueSize(3, LE)
constexpr size_t DMTF_MEASUREMENT_BLOCK_HEADER_SIZE = 5;
constexpr uint8_t DMTF_MEASUREMENT_SPECIFICATION = 0x01;
constexpr uint8_t MEASUREMENT_INDEX_ALL = 0xFF;

// GET_MEASUREMENTS header Param1 attribute bits.
constexpr uint8_t MEAS_ATTR_SIGNATURE_REQUESTED = 0x01;
constexpr uint8_t MEAS_ATTR_RAW_BIT_STREAM_REQUESTED = 0x02;

// ---------------------------------------------------------------------------
// CAPABILITIES response Flags field (32-bit little-endian).
//
// The bit positions follow the DSP0274 v1.2 capability-flag table (the wire
// map is sparse; bit 0 and bit 5 are reserved holes).  The same positions are
// used by the DMTF conformance tooling and independent SPDM stacks.
// ---------------------------------------------------------------------------
constexpr uint32_t CAP_CERT = (1u << 1);                    // CERT_CAP
constexpr uint32_t CAP_CHAL = (1u << 2);                    // CHAL_CAP
constexpr uint32_t CAP_MEAS = (1u << 3);                    // MEAS_CAP
constexpr uint32_t CAP_MEAS_FRESH = (1u << 4);              // MEAS_FRESH_CAP
constexpr uint32_t CAP_ENCRYPT = (1u << 6);                 // ENCRYPT_CAP
constexpr uint32_t CAP_MAC = (1u << 7);                     // MAC_CAP
constexpr uint32_t CAP_MUT_AUTH = (1u << 8);                // MUT_AUTH_CAP
constexpr uint32_t CAP_KEY_EX = (1u << 9);                  // KEY_EX_CAP

// PSK_CAP is a 2-bit field at bits [11:10]: 00 = absent,
// bit10 = PSK_CAP, bit11 = PSK_HINT_CAP.
constexpr uint32_t CAP_PSK_FIELD_MASK = (0x3u << 10);
constexpr uint32_t CAP_PSK = (1u << 10);
constexpr uint32_t CAP_PSK_HINT = (1u << 11);

constexpr uint32_t CAP_ENCAP = (1u << 12);                  // ENCAP_CAP
constexpr uint32_t CAP_HEARTBEAT = (1u << 13);             // HEARTBEAT_CAP
constexpr uint32_t CAP_KEY_UPDATE = (1u << 14);             // KEY_UPDATE_CAP
constexpr uint32_t CAP_HANDSHAKE_IN_CLEAR = (1u << 15);     // HANDSHAKE_IN_THE_CLEAR_CAP
constexpr uint32_t CAP_PUB_KEY_ID = (1u << 16);            // PUB_KEY_ID_CAP

// Flags defined by DSP0274 v1.2 (through PUB_KEY_ID_CAP).  Every other bit
// (including reserved holes bit 0 / bit 5 and bits 17..31) must read zero.
constexpr uint32_t CAP_DEFINED_V12_MASK =
    CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_MEAS_FRESH |
    CAP_ENCRYPT | CAP_MAC | CAP_MUT_AUTH | CAP_KEY_EX |
    CAP_PSK_FIELD_MASK | CAP_ENCAP | CAP_HEARTBEAT | CAP_KEY_UPDATE |
    CAP_HANDSHAKE_IN_CLEAR | CAP_PUB_KEY_ID;

constexpr uint32_t CAP_RESERVED_V12_MASK = ~CAP_DEFINED_V12_MASK;

// Capability message fixed layout offsets.
constexpr size_t CAP_MSG_OFFSET_RESERVED0 = 4;  // must be 0
constexpr size_t CAP_MSG_OFFSET_CT_EXPONENT = 5;
constexpr size_t CAP_MSG_OFFSET_RESERVED16 = 6;  // 2 bytes, must be 0
constexpr size_t CAP_MSG_OFFSET_FLAGS = 8;        // 4 bytes LE
constexpr size_t CAP_MSG_BASE_SIZE = 12;         // through Flags
constexpr size_t CAP_MSG_V12_SIZE = 20;          // + DataTransferSize + MaxSpdmMsgSize

// ---------------------------------------------------------------------------
// BaseHashAlgo bit mask (ALGORITHMS message, uint32 LE)
// ---------------------------------------------------------------------------
constexpr uint32_t HASH_SHA256 = (1u << 0);
constexpr uint32_t HASH_SHA384 = (1u << 1);
constexpr uint32_t HASH_SHA512 = (1u << 2);
constexpr uint32_t HASH_SHA3_256 = (1u << 3);
constexpr uint32_t HASH_SHA3_384 = (1u << 4);
constexpr uint32_t HASH_SHA3_512 = (1u << 5);
constexpr uint32_t HASH_SM3 = (1u << 6);

// ---------------------------------------------------------------------------
// BaseAsymAlgo bit mask (ALGORITHMS message, uint32 LE).
// ---------------------------------------------------------------------------
constexpr uint32_t ASYM_RSASSA_2048 = (1u << 0);
constexpr uint32_t ASYM_RSAPSS_2048 = (1u << 1);
constexpr uint32_t ASYM_RSASSA_3072 = (1u << 2);
constexpr uint32_t ASYM_RSAPSS_3072 = (1u << 3);
constexpr uint32_t ASYM_ECDSA_P256 = (1u << 4);
constexpr uint32_t ASYM_RSASSA_4096 = (1u << 5);
constexpr uint32_t ASYM_RSAPSS_4096 = (1u << 6);
constexpr uint32_t ASYM_ECDSA_P384 = (1u << 7);
constexpr uint32_t ASYM_ECDSA_P521 = (1u << 8);

// ---------------------------------------------------------------------------
// Algorithm table entry types and per-type bit masks.
// ---------------------------------------------------------------------------
constexpr uint8_t ALG_TYPE_DHE = 0x01;
constexpr uint8_t ALG_TYPE_AEAD = 0x02;
constexpr uint8_t ALG_TYPE_KEY_SCHEDULE = 0x03;

// DHE named-group mask (stored in the fixed algorithm-set field).
constexpr uint32_t DHE_FFDHE_2048 = (1u << 0);
constexpr uint32_t DHE_FFDHE_3072 = (1u << 1);
constexpr uint32_t DHE_FFDHE_4096 = (1u << 2);
constexpr uint32_t DHE_FFDHE_8192 = (1u << 3);
constexpr uint32_t DHE_SECP256R1 = (1u << 4);
constexpr uint32_t DHE_SECP384R1 = (1u << 5);
constexpr uint32_t DHE_SECP521R1 = (1u << 6);

// AEAD cipher-suite mask.
constexpr uint32_t AEAD_AES_128_GCM = (1u << 0);
constexpr uint32_t AEAD_AES_256_GCM = (1u << 1);
constexpr uint32_t AEAD_CHACHA20_POLY1305 = (1u << 2);
constexpr uint32_t AEAD_AES_128_CCM = (1u << 3);
constexpr uint32_t AEAD_AES_256_CCM = (1u << 4);

// KeySchedule mask (only HMAC-hash based schedule is defined in v1.2).
constexpr uint32_t KEY_SCHEDULE_HMAC_HASH = (1u << 0);

// Fixed prefix of NEGOTIATE_ALGORITHMS / ALGORITHMS before the table.
constexpr size_t ALG_MSG_PREFIX_SIZE = 16;
constexpr size_t ALG_OFFSET_NUMBER_OF_ALGORITHMS = 4;
constexpr size_t ALG_OFFSET_EXT_ALG_COUNT = 5;
constexpr size_t ALG_OFFSET_RESERVED = 6;   // 2 bytes, must be 0
constexpr size_t ALG_OFFSET_BASE_ASYM = 8;  // uint32 LE
constexpr size_t ALG_OFFSET_BASE_HASH = 12; // uint32 LE

// MEASUREMENTS response fixed prefix: header(4) + NumberOfBlocks(1) +
// MeasurementRecordLength(3 LE).
constexpr size_t MEAS_MSG_PREFIX_SIZE = 8;
constexpr size_t MEAS_OFFSET_NUMBER_OF_BLOCKS = 4;
constexpr size_t MEAS_OFFSET_RECORD_LENGTH = 5;

// KEY_EXCHANGE / KEY_EXCHANGE_RSP fixed fields.
constexpr size_t KEX_OFFSET_REQUESTER_NONCE = SPDM_HEADER_SIZE;       // 4
constexpr size_t KEX_OFFSET_RESPONDER_NONCE = SPDM_HEADER_SIZE;       // 4
constexpr size_t KEX_NONCE_SIZE = SPDM_NONCE_SIZE;

// Size of a raw (r || s) ECDSA signature for the negotiated BaseAsym bit.
size_t asymRawSignatureSize(uint32_t asymBit);
// Size in bytes of a DHE public share for the negotiated DHE bit.
size_t dhePublicKeySize(uint32_t dheBit);
// Digest size for a BaseHashAlgo bit (0 when unknown).
size_t baseHashDigestSize(uint32_t hashBit);

}  // namespace spdmv
