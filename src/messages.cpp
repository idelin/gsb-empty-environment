#include "spdmv/messages.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "spdmv/constants.hpp"

namespace spdmv {

const char* errorName(Error code) {
    switch (code) {
        case Error::Ok: return "Ok";
        case Error::Truncated: return "Truncated";
        case Error::LengthMismatch: return "LengthMismatch";
        case Error::BadHeader: return "BadHeader";
        case Error::ReservedBitsSet: return "ReservedBitsSet";
        case Error::UnknownCode: return "UnknownCode";
        case Error::VersionEmpty: return "VersionEmpty";
        case Error::VersionNotIntersection: return "VersionNotIntersection";
        case Error::AlgoZeroSelection: return "AlgoZeroSelection";
        case Error::AlgoMultiBit: return "AlgoMultiBit";
        case Error::AlgoUnsupported: return "AlgoUnsupported";
        case Error::CapabilityViolation: return "CapabilityViolation";
        case Error::MeasurementBlockOverflow: return "MeasurementBlockOverflow";
        case Error::MeasurementRecordMismatch: return "MeasurementRecordMismatch";
        case Error::SignatureInvalid: return "SignatureInvalid";
        case Error::MacInvalid: return "MacInvalid";
        case Error::TranscriptOrder: return "TranscriptOrder";
        case Error::PhaseSkip: return "PhaseSkip";
        case Error::ReplayDetected: return "ReplayDetected";
        case Error::NotAllowedInPhase: return "NotAllowedInPhase";
        case Error::ContextTooLong: return "ContextTooLong";
        case Error::CallbackMissing: return "CallbackMissing";
        case Error::Internal: return "Internal";
    }
    return "Unknown";
}

size_t asymRawSignatureSize(uint32_t asymBit) {
    switch (asymBit) {
        case ASYM_RSASSA_2048:
        case ASYM_RSAPSS_2048: return 256;
        case ASYM_RSASSA_3072:
        case ASYM_RSAPSS_3072: return 384;
        case ASYM_ECDSA_P256: return 64;
        case ASYM_RSASSA_4096:
        case ASYM_RSAPSS_4096: return 512;
        case ASYM_ECDSA_P384: return 96;
        case ASYM_ECDSA_P521: return 132;
        default: return 0;
    }
}

size_t dhePublicKeySize(uint32_t dheBit) {
    switch (dheBit) {
        case DHE_FFDHE_2048: return 256;
        case DHE_FFDHE_3072: return 384;
        case DHE_FFDHE_4096: return 512;
        case DHE_FFDHE_8192: return 1024;
        case DHE_SECP256R1: return 65;   // uncompressed point
        case DHE_SECP384R1: return 97;
        case DHE_SECP521R1: return 133;
        default: return 0;
    }
}

size_t baseHashDigestSize(uint32_t hashBit) {
    switch (hashBit) {
        case HASH_SHA256:
        case HASH_SHA3_256:
        case HASH_SM3: return 32;
        case HASH_SHA384:
        case HASH_SHA3_384: return 48;
        case HASH_SHA512:
        case HASH_SHA3_512: return 64;
        default: return 0;
    }
}

Status readHeader(const uint8_t* msg, size_t length, MessageHeader& out) {
    if (msg == nullptr || length < SPDM_HEADER_SIZE) {
        return Status::failure(Error::Truncated,
                               "message shorter than 4-byte SPDM header");
    }
    out.spdmVersion = msg[0];
    out.requestResponseCode = msg[1];
    out.param1 = msg[2];
    out.param2 = msg[3];
    return Status::success();
}

Status readHeader(const Bytes& msg, MessageHeader& out) {
    return readHeader(msg.data(), msg.size(), out);
}

namespace {

Status requireCode(const MessageHeader& header, uint8_t expected,
                   const char* messageName) {
    if (header.requestResponseCode != expected) {
        return Status::failure(
            Error::BadHeader,
            std::string(messageName) + " expected code 0x" +
                [](uint8_t v) { char buf[4]; std::snprintf(buf, sizeof(buf), "%02X", v); return std::string(buf); }(expected) +
                " but got 0x" +
                [](uint8_t v) { char buf[4]; std::snprintf(buf, sizeof(buf), "%02X", v); return std::string(buf); }(header.requestResponseCode));
    }
    return Status::success();
}

}  // namespace

// ---------------------------------------------------------------------------
// VERSION
// ---------------------------------------------------------------------------
Status parseVersionResponse(const uint8_t* msg, size_t length,
                            VersionResponse& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    st = requireCode(out.header, CODE_VERSION, "VERSION");
    if (!st.ok()) return st;
    if (out.header.param1 != 0 || out.header.param2 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "VERSION Param1/Param2 reserved fields must be zero");
    }
    if (length < 5) {
        return Status::failure(Error::Truncated,
                               "VERSION missing VersionNumberEntryCount");
    }
    out.versionEntryCount = msg[4];
    size_t expected = 5u + out.versionEntryCount;
    if (length != expected) {
        return Status::failure(Error::LengthMismatch,
                               "VERSION length does not match entry count");
    }
    out.versions.assign(msg + 5, msg + length);
    if (out.versions.empty()) {
        return Status::failure(Error::VersionEmpty,
                               "VERSION advertised no SPDM versions");
    }
    return Status::success();
}

Status parseVersionResponse(const Bytes& msg, VersionResponse& out) {
    return parseVersionResponse(msg.data(), msg.size(), out);
}

Bytes buildGetVersionRequest(uint8_t headerVersion) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_GET_VERSION);
    appendByte(msg, 0);  // Param1 reserved
    appendByte(msg, 0);  // Param2 reserved
    return msg;
}

Bytes buildVersionResponse(uint8_t headerVersion,
                          const std::vector<uint8_t>& advertisedVersions) {
    Bytes msg;
    msg.reserve(5 + advertisedVersions.size());
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_VERSION);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendByte(msg, static_cast<uint8_t>(advertisedVersions.size()));
    appendBytes(msg, advertisedVersions.data(), advertisedVersions.size());
    return msg;
}

Status selectCommonVersion(const std::vector<uint8_t>& localVersions,
                           const std::vector<uint8_t>& remoteVersions,
                           uint8_t& selected) {
    uint8_t best = 0;
    for (uint8_t local : localVersions) {
        for (uint8_t remote : remoteVersions) {
            if (local == remote && local > best) {
                best = local;
            }
        }
    }
    if (best == 0) {
        return Status::failure(Error::VersionNotIntersection,
                               "no SPDM version lies in the local/remote intersection");
    }
    selected = best;
    return Status::success();
}

// ---------------------------------------------------------------------------
// CAPABILITIES
// ---------------------------------------------------------------------------
Status parseCapabilitiesResponse(const uint8_t* msg, size_t length,
                                 CapabilitiesResponse& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    st = requireCode(out.header, CODE_CAPABILITIES, "CAPABILITIES");
    if (!st.ok()) return st;
    if (out.header.param1 != 0 || out.header.param2 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "CAPABILITIES Param1/Param2 reserved fields must be zero");
    }
    if (length < CAP_MSG_BASE_SIZE) {
        return Status::failure(Error::Truncated,
                               "CAPABILITIES shorter than 12-byte fixed body");
    }
    out.reserved0 = msg[CAP_MSG_OFFSET_RESERVED0];
    out.ctExponent = msg[CAP_MSG_OFFSET_CT_EXPONENT];
    out.reserved16 = leRead16(msg + CAP_MSG_OFFSET_RESERVED16);
    out.flags = leRead32(msg + CAP_MSG_OFFSET_FLAGS);

    if (out.reserved0 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "CAPABILITIES Reserved byte after header is non-zero");
    }
    if (out.reserved16 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "CAPABILITIES Reserved16 field is non-zero");
    }

    if (length == CAP_MSG_BASE_SIZE) {
        out.hasTransferSizes = false;
    } else if (length == CAP_MSG_V12_SIZE) {
        out.hasTransferSizes = true;
        out.dataTransferSize = leRead32(msg + 12);
        out.maxSpdmMessageSize = leRead32(msg + 16);
    } else {
        return Status::failure(Error::LengthMismatch,
                               "CAPABILITIES length must be 12 or 20 bytes");
    }
    return Status::success();
}

Status parseCapabilitiesResponse(const Bytes& msg, CapabilitiesResponse& out) {
    return parseCapabilitiesResponse(msg.data(), msg.size(), out);
}

Bytes buildGetCapabilitiesRequest(uint8_t headerVersion) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_GET_CAPABILITIES);
    appendByte(msg, 0);
    appendByte(msg, 0);
    return msg;
}

Bytes buildCapabilitiesResponse(uint8_t headerVersion, uint8_t ctExponent,
                                uint32_t flags,
                                uint32_t dataTransferSize,
                                uint32_t maxSpdmMessageSize) {
    Bytes msg;
    msg.reserve(CAP_MSG_V12_SIZE);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_CAPABILITIES);
    appendByte(msg, 0);  // Param1 reserved
    appendByte(msg, 0);  // Param2 reserved
    appendByte(msg, 0);  // Reserved (offset 4)
    appendByte(msg, ctExponent);
    appendLe16(msg, 0);  // Reserved16
    appendLe32(msg, flags);
    appendLe32(msg, dataTransferSize);
    appendLe32(msg, maxSpdmMessageSize);
    return msg;
}

// ---------------------------------------------------------------------------
// ALGORITHMS
// ---------------------------------------------------------------------------
AlgorithmOffer defaultAlgorithmOffer() {
    AlgorithmOffer offer;
    offer.baseAsym = ASYM_ECDSA_P256 | ASYM_ECDSA_P384;
    offer.baseHash = HASH_SHA256 | HASH_SHA384;
    offer.dhe = DHE_SECP256R1 | DHE_SECP384R1;
    offer.aead = AEAD_AES_128_GCM | AEAD_AES_256_GCM;
    offer.keySchedule = KEY_SCHEDULE_HMAC_HASH;
    return offer;
}

Status parseAlgorithmsMessage(const uint8_t* msg, size_t length,
                              AlgorithmsMessage& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    if (out.header.requestResponseCode != CODE_ALGORITHMS &&
        out.header.requestResponseCode != CODE_NEGOTIATE_ALGORITHMS) {
        return Status::failure(Error::BadHeader,
                               "expected ALGORITHMS/NEGOTIATE_ALGORITHMS code");
    }
    if (out.header.param1 != 0 || out.header.param2 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "ALGORITHMS Param1/Param2 reserved fields must be zero");
    }
    if (length < ALG_MSG_PREFIX_SIZE) {
        return Status::failure(Error::Truncated,
                               "ALGORITHMS shorter than 16-byte fixed prefix");
    }
    out.numberOfAlgorithms = msg[ALG_OFFSET_NUMBER_OF_ALGORITHMS];
    out.extAlgCount = msg[ALG_OFFSET_EXT_ALG_COUNT];
    out.reserved = leRead16(msg + ALG_OFFSET_RESERVED);
    out.baseAsymAlgo = leRead32(msg + ALG_OFFSET_BASE_ASYM);
    out.baseHashAlgo = leRead32(msg + ALG_OFFSET_BASE_HASH);

    if (out.reserved != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "ALGORITHMS reserved u16 field is non-zero");
    }

    size_t pos = ALG_MSG_PREFIX_SIZE;
    for (uint8_t i = 0; i < out.numberOfAlgorithms; ++i) {
        if (pos + 2 > length) {
            return Status::failure(Error::Truncated,
                                   "algorithm table entry header truncated");
        }
        AlgorithmTableEntry entry;
        entry.algorithmType = msg[pos];
        entry.countByte = msg[pos + 1];
        pos += 2;

        if ((entry.countByte & 0xF0u) != 0) {
            // DSP0274 generalized table encoding: high nibble = number of
            // fixed-mask bytes, low nibble = external algorithm count.
            entry.packedEncoding = true;
            uint32_t fixedBytes = (entry.countByte >> 4) & 0x0Fu;
            uint32_t externalCount = entry.countByte & 0x0Fu;
            if (fixedBytes > 4) {
                return Status::failure(Error::LengthMismatch,
                                       "algorithm fixed mask wider than 32 bits");
            }
            if (pos + fixedBytes + externalCount * 4u > length) {
                return Status::failure(Error::Truncated,
                                       "packed algorithm entry exceeds message");
            }
            uint32_t mask = 0;
            for (uint32_t b = 0; b < fixedBytes; ++b) {
                mask |= static_cast<uint32_t>(msg[pos + b]) << (8 * b);
            }
            entry.mask = mask;
            pos += fixedBytes;
            for (uint32_t e = 0; e < externalCount; ++e) {
                entry.externalAlgos.push_back(leRead32(msg + pos));
                pos += 4;
            }
        } else {
            // Classic v1.2 table entry: {type, count, uint16 set[count]}.
            entry.packedEncoding = false;
            uint32_t wordCount = entry.countByte;
            if (wordCount == 0 || pos + 2u * wordCount > length) {
                return Status::failure(Error::Truncated,
                                       "classic algorithm set array truncated");
            }
            entry.mask = leRead16(msg + pos);
            pos += 2u * wordCount;
        }
        out.entries.push_back(entry);

        switch (entry.algorithmType) {
            case ALG_TYPE_DHE:
                if (out.dheMask != 0) {
                    return Status::failure(Error::BadHeader, "duplicate DHE table entry");
                }
                out.dheMask = entry.mask;
                break;
            case ALG_TYPE_AEAD:
                if (out.aeadMask != 0) {
                    return Status::failure(Error::BadHeader, "duplicate AEAD table entry");
                }
                out.aeadMask = entry.mask;
                break;
            case ALG_TYPE_KEY_SCHEDULE:
                if (out.keyScheduleMask != 0) {
                    return Status::failure(Error::BadHeader,
                                           "duplicate KeySchedule table entry");
                }
                out.keyScheduleMask = entry.mask;
                break;
            default:
                // Unknown/extended algorithm types are retained but not used
                // by this verifier's selection checks.
                break;
        }
    }

    if (pos != length) {
        return Status::failure(Error::LengthMismatch,
                               "ALGORITHMS has trailing bytes after the table");
    }
    return Status::success();
}

Status parseAlgorithmsMessage(const Bytes& msg, AlgorithmsMessage& out) {
    return parseAlgorithmsMessage(msg.data(), msg.size(), out);
}

Bytes buildNegotiateAlgorithmsRequest(uint8_t headerVersion,
                                      const AlgorithmOffer& offer) {
    Bytes msg;
    msg.reserve(ALG_MSG_PREFIX_SIZE + 3 * 4);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_NEGOTIATE_ALGORITHMS);
    appendByte(msg, 0);  // Param1 reserved
    appendByte(msg, 0);  // Param2 reserved
    appendByte(msg, 3);  // NumberOfAlgorithms: DHE, AEAD, KeySchedule
    appendByte(msg, 0);  // ExtAlgCount
    appendLe16(msg, 0);  // Reserved
    appendLe32(msg, offer.baseAsym);
    appendLe32(msg, offer.baseHash);

    // Classic v1.2 table entries: {type, count=1, uint16 mask}.
    appendByte(msg, ALG_TYPE_DHE);
    appendByte(msg, 1);
    appendLe16(msg, static_cast<uint16_t>(offer.dhe & 0xFFFFu));
    appendByte(msg, ALG_TYPE_AEAD);
    appendByte(msg, 1);
    appendLe16(msg, static_cast<uint16_t>(offer.aead & 0xFFFFu));
    appendByte(msg, ALG_TYPE_KEY_SCHEDULE);
    appendByte(msg, 1);
    appendLe16(msg, static_cast<uint16_t>(offer.keySchedule & 0xFFFFu));
    return msg;
}

Bytes buildAlgorithmsResponse(uint8_t headerVersion,
                             uint32_t selectedBaseAsym,
                             uint32_t selectedBaseHash,
                             uint32_t selectedDhe,
                             uint32_t selectedAead,
                             uint32_t selectedKeySchedule) {
    Bytes msg;
    msg.reserve(ALG_MSG_PREFIX_SIZE + 3 * 4);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_ALGORITHMS);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendByte(msg, 3);
    appendByte(msg, 0);
    appendLe16(msg, 0);
    appendLe32(msg, selectedBaseAsym);
    appendLe32(msg, selectedBaseHash);
    appendByte(msg, ALG_TYPE_DHE);
    appendByte(msg, 1);
    appendLe16(msg, static_cast<uint16_t>(selectedDhe & 0xFFFFu));
    appendByte(msg, ALG_TYPE_AEAD);
    appendByte(msg, 1);
    appendLe16(msg, static_cast<uint16_t>(selectedAead & 0xFFFFu));
    appendByte(msg, ALG_TYPE_KEY_SCHEDULE);
    appendByte(msg, 1);
    appendLe16(msg, static_cast<uint16_t>(selectedKeySchedule & 0xFFFFu));
    return msg;
}

// ---------------------------------------------------------------------------
// MEASUREMENTS
// ---------------------------------------------------------------------------
Bytes buildGetMeasurementsRequest(uint8_t headerVersion,
                                  uint8_t attributes,
                                  uint8_t measurementIndex,
                                  const uint8_t nonce[NONCE_SIZE]) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE + 1 + NONCE_SIZE);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_GET_MEASUREMENTS);
    appendByte(msg, attributes);
    appendByte(msg, 0);  // Param2 reserved (index follows as body byte)
    appendByte(msg, measurementIndex);
    appendBytes(msg, nonce, NONCE_SIZE);
    return msg;
}

Status walkMeasurementBlocks(const uint8_t* record, size_t recordLength,
                             std::vector<MeasurementBlock>& blocks) {
    blocks.clear();
    size_t offset = 0;
    while (offset < recordLength) {
        if (recordLength - offset < DMTF_MEASUREMENT_BLOCK_HEADER_SIZE) {
            return Status::failure(
                Error::MeasurementBlockOverflow,
                "truncated DMTF measurement block header at record offset " +
                    std::to_string(offset));
        }
        MeasurementBlock block;
        block.recordOffset = offset;
        block.measurementSpecification = record[offset];
        block.measurementIndex = record[offset + 1];
        block.measurementValueSize = leRead24(record + offset + 2);

        size_t valueStart = offset + DMTF_MEASUREMENT_BLOCK_HEADER_SIZE;
        size_t valueEnd = valueStart + block.measurementValueSize;
        if (block.measurementValueSize > recordLength - valueStart ||
            valueEnd > recordLength) {
            return Status::failure(
                Error::MeasurementBlockOverflow,
                "DMTFSpecMeasurementValueSize=" +
                    std::to_string(block.measurementValueSize) +
                    " for block index " + std::to_string(block.measurementIndex) +
                    " escapes the measurement record (record length " +
                    std::to_string(recordLength) + ", offset " +
                    std::to_string(offset) + ")");
        }
        if (block.measurementSpecification != DMTF_MEASUREMENT_SPECIFICATION) {
            return Status::failure(
                Error::BadHeader,
                "unsupported measurement specification 0x" +
                    [](uint8_t v) { char buf[4]; std::snprintf(buf, sizeof(buf), "%02X", v); return std::string(buf); }(block.measurementSpecification) +
                    " (expected DMTF 0x01)");
        }
        block.measurementValue.assign(record + valueStart,
                                      record + valueEnd);
        blocks.push_back(std::move(block));
        offset = valueEnd;
    }
    return Status::success();
}

Status walkMeasurementBlocks(const Bytes& record,
                             std::vector<MeasurementBlock>& blocks) {
    return walkMeasurementBlocks(record.data(), record.size(), blocks);
}

Status parseMeasurementsResponse(const uint8_t* msg, size_t length,
                                 size_t signatureSize,
                                 MeasurementsResponse& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    st = requireCode(out.header, CODE_MEASUREMENTS, "MEASUREMENTS");
    if (!st.ok()) return st;
    if (out.header.param1 != 0 || out.header.param2 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "MEASUREMENTS Param1/Param2 reserved fields must be zero");
    }
    if (length < MEAS_MSG_PREFIX_SIZE) {
        return Status::failure(Error::Truncated,
                               "MEASUREMENTS shorter than 8-byte fixed prefix");
    }
    out.numberOfBlocks = msg[MEAS_OFFSET_NUMBER_OF_BLOCKS];
    out.measurementRecordLength = leRead24(msg + MEAS_OFFSET_RECORD_LENGTH);

    size_t recordStart = MEAS_MSG_PREFIX_SIZE;
    size_t recordEnd = recordStart + out.measurementRecordLength;
    size_t signatureStart = recordEnd;
    size_t expectedLength = signatureStart + signatureSize;
    if (recordEnd > length || expectedLength != length) {
        return Status::failure(
            Error::LengthMismatch,
            "MEASUREMENTS length " + std::to_string(length) +
                " inconsistent with record length " +
                std::to_string(out.measurementRecordLength) +
                " and signature size " + std::to_string(signatureSize));
    }

    out.measurementRecord.assign(msg + recordStart, msg + recordEnd);
    if (signatureSize > 0) {
        out.signature.assign(msg + signatureStart, msg + expectedLength);
    }

    st = walkMeasurementBlocks(out.measurementRecord, out.blocks);
    if (!st.ok()) return st;
    if (out.blocks.size() != out.numberOfBlocks) {
        return Status::failure(
            Error::MeasurementRecordMismatch,
            "NumberOfBlocks=" + std::to_string(out.numberOfBlocks) +
                " but block walk found " + std::to_string(out.blocks.size()));
    }
    return Status::success();
}

Status parseMeasurementsResponse(const Bytes& msg, size_t signatureSize,
                                 MeasurementsResponse& out) {
    return parseMeasurementsResponse(msg.data(), msg.size(), signatureSize, out);
}

Bytes buildMeasurementBlock(uint8_t specification, uint8_t index,
                             const uint8_t* value, size_t valueLength) {
    Bytes block;
    block.reserve(DMTF_MEASUREMENT_BLOCK_HEADER_SIZE + valueLength);
    appendByte(block, specification);
    appendByte(block, index);
    appendLe24(block, static_cast<uint32_t>(valueLength));
    appendBytes(block, value, valueLength);
    return block;
}

Bytes buildMeasurementsResponse(uint8_t headerVersion, uint8_t numberOfBlocks,
                                const Bytes& measurementRecord,
                                const Bytes& signature) {
    Bytes msg;
    msg.reserve(MEAS_MSG_PREFIX_SIZE + measurementRecord.size() + signature.size());
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_MEASUREMENTS);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendByte(msg, numberOfBlocks);
    appendLe24(msg, static_cast<uint32_t>(measurementRecord.size()));
    appendBytes(msg, measurementRecord);
    appendBytes(msg, signature);
    return msg;
}

// ---------------------------------------------------------------------------
// CHALLENGE / CHALLENGE_AUTH
// ---------------------------------------------------------------------------
Bytes buildChallengeRequest(uint8_t headerVersion, uint8_t slotId,
                            const uint8_t nonce[NONCE_SIZE],
                            uint8_t measurementSummaryHashType) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE + 1 + NONCE_SIZE + 1);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_CHALLENGE);
    appendByte(msg, 0);  // Param1 reserved
    appendByte(msg, 0);  // Param2 reserved (slot id is a body byte in v1.2)
    appendByte(msg, slotId);
    appendBytes(msg, nonce, NONCE_SIZE);
    appendByte(msg, measurementSummaryHashType);
    return msg;
}

Status parseChallengeAuthResponse(const uint8_t* msg, size_t length,
                                  size_t hashSize, size_t signatureSize,
                                  bool includeMeasurementSummary,
                                  ChallengeAuthResponse& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    st = requireCode(out.header, CODE_CHALLENGE_AUTH, "CHALLENGE_AUTH");
    if (!st.ok()) return st;
    size_t pos = SPDM_HEADER_SIZE;
    if (pos + hashSize > length) {
        return Status::failure(Error::Truncated, "CHALLENGE_AUTH cert chain hash truncated");
    }
    out.certChainHash.assign(msg + pos, msg + pos + hashSize);
    pos += hashSize;
    if (pos + NONCE_SIZE > length) {
        return Status::failure(Error::Truncated, "CHALLENGE_AUTH nonce truncated");
    }
    std::memcpy(out.nonce, msg + pos, NONCE_SIZE);
    pos += NONCE_SIZE;
    if (includeMeasurementSummary) {
        if (pos + hashSize > length) {
            return Status::failure(Error::Truncated,
                                  "CHALLENGE_AUTH measurement summary hash truncated");
        }
        out.measurementSummaryHash.assign(msg + pos, msg + pos + hashSize);
        pos += hashSize;
    }
    if (pos + signatureSize != length) {
        return Status::failure(Error::LengthMismatch,
                                "CHALLENGE_AUTH signature domain length mismatch");
    }
    out.signature.assign(msg + pos, msg + length);
    return Status::success();
}

// ---------------------------------------------------------------------------
// KEY_EXCHANGE / KEY_EXCHANGE_RSP
// ---------------------------------------------------------------------------
Bytes buildKeyExchangeRequest(uint8_t headerVersion,
                              const uint8_t requesterNonce[NONCE_SIZE],
                              const uint8_t measurementSummaryHash[],
                              size_t hashSize,
                              const uint8_t dheData[], size_t dheDataSize) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE + NONCE_SIZE + hashSize + dheDataSize);
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_KEY_EXCHANGE);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendBytes(msg, requesterNonce, NONCE_SIZE);
    appendBytes(msg, measurementSummaryHash, hashSize);
    appendBytes(msg, dheData, dheDataSize);
    return msg;
}

Status parseKeyExchangeRsp(const uint8_t* msg, size_t length,
                           size_t hashSize, size_t dheKeySize,
                           size_t signatureSize, KeyExchangeRsp& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    st = requireCode(out.header, CODE_KEY_EXCHANGE_RSP, "KEY_EXCHANGE_RSP");
    if (!st.ok()) return st;
    if (out.header.param1 != 0 || out.header.param2 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "KEY_EXCHANGE_RSP Param1/Param2 reserved fields must be zero");
    }
    size_t expected = SPDM_HEADER_SIZE + NONCE_SIZE + hashSize + dheKeySize + signatureSize;
    if (length != expected) {
        return Status::failure(Error::LengthMismatch,
                               "KEY_EXCHANGE_RSP length does not match nonce/hash/DHE/signature sizes");
    }
    size_t pos = SPDM_HEADER_SIZE;
    std::memcpy(out.responderNonce, msg + pos, NONCE_SIZE);
    pos += NONCE_SIZE;
    out.measurementSummaryHash.assign(msg + pos, msg + pos + hashSize);
    pos += hashSize;
    out.dheData.assign(msg + pos, msg + pos + dheKeySize);
    pos += dheKeySize;
    out.signature.assign(msg + pos, msg + pos + signatureSize);
    return Status::success();
}

Status parseKeyExchangeRsp(const Bytes& msg, size_t hashSize,
                           size_t dheKeySize, size_t signatureSize,
                           KeyExchangeRsp& out) {
    return parseKeyExchangeRsp(msg.data(), msg.size(), hashSize, dheKeySize,
                               signatureSize, out);
}

Bytes buildKeyExchangeRsp(uint8_t headerVersion,
                          const uint8_t responderNonce[NONCE_SIZE],
                          const uint8_t measurementSummaryHash[],
                          size_t hashSize,
                          const uint8_t dheData[], size_t dheDataSize,
                          const Bytes& signature) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE + NONCE_SIZE + hashSize + dheDataSize + signature.size());
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_KEY_EXCHANGE_RSP);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendBytes(msg, responderNonce, NONCE_SIZE);
    appendBytes(msg, measurementSummaryHash, hashSize);
    appendBytes(msg, dheData, dheDataSize);
    appendBytes(msg, signature);
    return msg;
}

// ---------------------------------------------------------------------------
// FINISH / FINISH_RSP
// ---------------------------------------------------------------------------
Bytes buildFinishRequest(uint8_t headerVersion, const Bytes& signature) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE + signature.size());
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_FINISH);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendBytes(msg, signature);
    return msg;
}

Status parseFinishRsp(const uint8_t* msg, size_t length, size_t hashSize,
                      FinishRsp& out) {
    Status st = readHeader(msg, length, out.header);
    if (!st.ok()) return st;
    st = requireCode(out.header, CODE_FINISH_RSP, "FINISH_RSP");
    if (!st.ok()) return st;
    if (out.header.param1 != 0 || out.header.param2 != 0) {
        return Status::failure(Error::ReservedBitsSet,
                               "FINISH_RSP Param1/Param2 reserved fields must be zero");
    }
    if (length != SPDM_HEADER_SIZE + hashSize) {
        return Status::failure(Error::LengthMismatch,
                               "FINISH_RSP length does not match verification-data size");
    }
    out.verifyData.assign(msg + SPDM_HEADER_SIZE, msg + length);
    return Status::success();
}

Status parseFinishRsp(const Bytes& msg, size_t hashSize, FinishRsp& out) {
    return parseFinishRsp(msg.data(), msg.size(), hashSize, out);
}

Bytes buildFinishRsp(uint8_t headerVersion, const Bytes& verifyData) {
    Bytes msg;
    msg.reserve(SPDM_HEADER_SIZE + verifyData.size());
    appendByte(msg, headerVersion);
    appendByte(msg, CODE_FINISH_RSP);
    appendByte(msg, 0);
    appendByte(msg, 0);
    appendBytes(msg, verifyData);
    return msg;
}

}  // namespace spdmv
