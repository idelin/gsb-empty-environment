#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "spdmv/endian.hpp"
#include "spdmv/error.hpp"
#include "spdmv/constants.hpp"

namespace spdmv {

// ---------------------------------------------------------------------------
// Common 4-byte SPDM message header (little-endian wire order).
// ---------------------------------------------------------------------------
struct MessageHeader {
    uint8_t spdmVersion = 0;
    uint8_t requestResponseCode = 0;
    uint8_t param1 = 0;
    uint8_t param2 = 0;
};

Status readHeader(const uint8_t* msg, size_t length, MessageHeader& out);
Status readHeader(const Bytes& msg, MessageHeader& out);

// ---------------------------------------------------------------------------
// VERSION (0x04)
// ---------------------------------------------------------------------------
struct VersionResponse {
    MessageHeader header;
    uint8_t versionEntryCount = 0;
    std::vector<uint8_t> versions;  // each entry is an SPDM version byte
};

Status parseVersionResponse(const uint8_t* msg, size_t length, VersionResponse& out);
Status parseVersionResponse(const Bytes& msg, VersionResponse& out);

Bytes buildGetVersionRequest(uint8_t headerVersion = SPDM_VER_1_0);
Bytes buildVersionResponse(uint8_t headerVersion,
                           const std::vector<uint8_t>& advertisedVersions);

// Select the highest version present in both the local offer and the
// responder list.  Returns Error::VersionNotIntersection when empty.
Status selectCommonVersion(const std::vector<uint8_t>& localVersions,
                           const std::vector<uint8_t>& remoteVersions,
                           uint8_t& selected);

// ---------------------------------------------------------------------------
// CAPABILITIES (0x61)
// ---------------------------------------------------------------------------
struct CapabilitiesResponse {
    MessageHeader header;
    uint8_t reserved0 = 0;      // offset 4, must be zero
    uint8_t ctExponent = 0;     // offset 5
    uint16_t reserved16 = 0;    // offset 6, must be zero
    uint32_t flags = 0;         // offset 8, little-endian
    bool hasTransferSizes = false;
    uint32_t dataTransferSize = 0;  // offset 12 (SPDM 1.1+)
    uint32_t maxSpdmMessageSize = 0;  // offset 16
};

Status parseCapabilitiesResponse(const uint8_t* msg, size_t length,
                                 CapabilitiesResponse& out);
Status parseCapabilitiesResponse(const Bytes& msg, CapabilitiesResponse& out);

Bytes buildGetCapabilitiesRequest(uint8_t headerVersion);
Bytes buildCapabilitiesResponse(uint8_t headerVersion, uint8_t ctExponent,
                                uint32_t flags,
                                uint32_t dataTransferSize = 0,
                                uint32_t maxSpdmMessageSize = 0);

// ---------------------------------------------------------------------------
// NEGOTIATE_ALGORITHMS (0x82) / ALGORITHMS (0x62)
// ---------------------------------------------------------------------------
struct AlgorithmTableEntry {
    uint8_t algorithmType = 0;
    uint8_t countByte = 0;   // raw second table byte
    bool packedEncoding = false;  // true: nibble-packed FixedAlgByteCount/ExtAlgCount
    uint32_t mask = 0;       // fixed algorithm-set mask (little-endian)
    std::vector<uint32_t> externalAlgos;
};

struct AlgorithmsMessage {
    MessageHeader header;
    uint8_t numberOfAlgorithms = 0;  // offset 4
    uint8_t extAlgCount = 0;         // offset 5
    uint16_t reserved = 0;           // offset 6
    uint32_t baseAsymAlgo = 0;       // offset 8
    uint32_t baseHashAlgo = 0;       // offset 12
    std::vector<AlgorithmTableEntry> entries;

    // Convenience views of the negotiated selection masks.
    uint32_t dheMask = 0;
    uint32_t aeadMask = 0;
    uint32_t keyScheduleMask = 0;
};

Status parseAlgorithmsMessage(const uint8_t* msg, size_t length,
                              AlgorithmsMessage& out);
Status parseAlgorithmsMessage(const Bytes& msg, AlgorithmsMessage& out);

struct AlgorithmOffer {
    uint32_t baseAsym = 0;
    uint32_t baseHash = 0;
    uint32_t dhe = 0;
    uint32_t aead = 0;
    uint32_t keySchedule = 0;
};

// The default offer used by the verification host (SHA-256/384, ECDSA P-256
// and P-384, SECP256R1/SECP384R1 DHE, AES-GCM AEAD, HMAC key schedule).
AlgorithmOffer defaultAlgorithmOffer();

Bytes buildNegotiateAlgorithmsRequest(uint8_t headerVersion,
                                      const AlgorithmOffer& offer);
Bytes buildAlgorithmsResponse(uint8_t headerVersion,
                             uint32_t selectedBaseAsym,
                             uint32_t selectedBaseHash,
                             uint32_t selectedDhe,
                             uint32_t selectedAead,
                             uint32_t selectedKeySchedule);

// ---------------------------------------------------------------------------
// GET_MEASUREMENTS (0x87) / MEASUREMENTS (0x60)
// ---------------------------------------------------------------------------
constexpr size_t NONCE_SIZE = 32;

Bytes buildGetMeasurementsRequest(uint8_t headerVersion,
                                 uint8_t attributes,
                                 uint8_t measurementIndex,
                                 const uint8_t nonce[NONCE_SIZE]);

struct MeasurementBlock {
    uint8_t measurementSpecification = 0;
    uint8_t measurementIndex = 0;
    uint32_t measurementValueSize = 0;  // DMTFSpecMeasurementValueSize (24-bit)
    Bytes measurementValue;
    size_t recordOffset = 0;            // offset of the block header in the record
};

struct MeasurementsResponse {
    MessageHeader header;
    uint8_t numberOfBlocks = 0;
    uint32_t measurementRecordLength = 0;  // 24-bit
    Bytes measurementRecord;               // exact record region
    Bytes signature;                       // trailing signature domain (stripped)
    std::vector<MeasurementBlock> blocks;
};

// Walk the DMTF measurement block chain and validate every
// DMTFSpecMeasurementValueSize against the record bounds.
Status walkMeasurementBlocks(const uint8_t* record, size_t recordLength,
                              std::vector<MeasurementBlock>& blocks);
Status walkMeasurementBlocks(const Bytes& record,
                             std::vector<MeasurementBlock>& blocks);

// Parse a MEASUREMENTS response.  signatureSize is the negotiated BaseAsym
// signature length (0 when the response carries no signature); the trailing
// signature domain is sliced off exactly and returned separately.
Status parseMeasurementsResponse(const uint8_t* msg, size_t length,
                                 size_t signatureSize,
                                 MeasurementsResponse& out);
Status parseMeasurementsResponse(const Bytes& msg, size_t signatureSize,
                                 MeasurementsResponse& out);

Bytes buildMeasurementBlock(uint8_t specification, uint8_t index,
                             const uint8_t* value, size_t valueLength);
Bytes buildMeasurementsResponse(uint8_t headerVersion, uint8_t numberOfBlocks,
                                const Bytes& measurementRecord,
                                const Bytes& signature);

// ---------------------------------------------------------------------------
// CHALLENGE (0x86) / CHALLENGE_AUTH (0x64) -- M1/M2 transcript support
// ---------------------------------------------------------------------------
Bytes buildChallengeRequest(uint8_t headerVersion, uint8_t slotId,
                            const uint8_t nonce[NONCE_SIZE],
                            uint8_t measurementSummaryHashType);

struct ChallengeAuthResponse {
    MessageHeader header;
    Bytes certChainHash;    // hashSize bytes
    uint8_t nonce[NONCE_SIZE] = {};
    Bytes measurementSummaryHash;  // hashSize bytes (may be empty)
    Bytes signature;        // trailing asym signature
};

Status parseChallengeAuthResponse(const uint8_t* msg, size_t length,
                                  size_t hashSize, size_t signatureSize,
                                  bool includeMeasurementSummary,
                                  ChallengeAuthResponse& out);

// ---------------------------------------------------------------------------
// KEY_EXCHANGE (0x88) / KEY_EXCHANGE_RSP (0x65)
// ---------------------------------------------------------------------------
struct KeyExchangeRequest {
    MessageHeader header;
    uint8_t requesterNonce[NONCE_SIZE] = {};
    Bytes measurementSummaryHash;  // hashSize bytes
    Bytes dheData;                 // requester DHE public share
};

Bytes buildKeyExchangeRequest(uint8_t headerVersion,
                              const uint8_t requesterNonce[NONCE_SIZE],
                              const uint8_t measurementSummaryHash[],
                              size_t hashSize,
                              const uint8_t dheData[], size_t dheDataSize);

struct KeyExchangeRsp {
    MessageHeader header;
    uint8_t responderNonce[NONCE_SIZE] = {};
    Bytes measurementSummaryHash;  // hashSize bytes
    Bytes dheData;                 // responder DHE public share
    Bytes signature;               // responder signature over TH1
};

Status parseKeyExchangeRsp(const uint8_t* msg, size_t length,
                           size_t hashSize, size_t dheKeySize,
                           size_t signatureSize, KeyExchangeRsp& out);
Status parseKeyExchangeRsp(const Bytes& msg, size_t hashSize,
                           size_t dheKeySize, size_t signatureSize,
                           KeyExchangeRsp& out);

Bytes buildKeyExchangeRsp(uint8_t headerVersion,
                          const uint8_t responderNonce[NONCE_SIZE],
                          const uint8_t measurementSummaryHash[],
                          size_t hashSize,
                          const uint8_t dheData[], size_t dheDataSize,
                          const Bytes& signature);

// ---------------------------------------------------------------------------
// FINISH (0x89) / FINISH_RSP (0x66)
// ---------------------------------------------------------------------------
Bytes buildFinishRequest(uint8_t headerVersion, const Bytes& signature);

struct FinishRsp {
    MessageHeader header;
    Bytes verifyData;  // responder HMAC (hashSize bytes)
};

Status parseFinishRsp(const uint8_t* msg, size_t length, size_t hashSize,
                      FinishRsp& out);
Status parseFinishRsp(const Bytes& msg, size_t hashSize, FinishRsp& out);

Bytes buildFinishRsp(uint8_t headerVersion, const Bytes& verifyData);

}  // namespace spdmv
