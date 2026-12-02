#pragma once

#include "secoc/bitstream.hpp"
#include "secoc/cmac.hpp"
#include "secoc/config.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace secoc {

// Bit offsets (in bits from frame start) of the three consecutive fields.
struct FrameLayout {
    unsigned payloadOffset = 0;
    unsigned freshnessOffset = 0;
    unsigned authenticatorOffset = 0;
    unsigned totalBits = 0;
};

FrameLayout layoutOf(const DataIdConfig& config);

// Result of bit-level extraction from a raw CAN-FD frame.
struct ExtractedFrame {
    bool ok = false;
    BitSequence payload;             // exactly payloadBits canonical bits
    uint64_t truncatedFv = 0;        // FreshnessValueTxLength-bit integer
    unsigned truncatedFvBits = 0;
    uint64_t truncatedMac = 0;       // AuthInfoTxLength-bit integer (top MAC bits)
    unsigned truncatedMacBits = 0;
    size_t frameBytes = 0;
    std::string error;
};

// Extract payload / truncated FV / truncated MAC with full bounds checking.
// Accepts raw CAN-FD frames up to 64 bytes; the configured layout must fit.
bool extractSecuredFrame(const DataIdConfig& config, const uint8_t* frame, size_t frameLen,
                        ExtractedFrame& out);

// Build the DataToAuthenticator bit string
//
//     SecOCDataId(16) || AuthenticPayload(payloadBits) || FullFreshnessValue(64)
//
// serialized through the configured BitOrder and zero-padded at the tail to a
// whole number of bytes (bit-alignment zero padding). Returns the padded byte
// buffer; `messageBitsOut` receives the unpadded logical bit length.
std::vector<uint8_t> buildMacMessage(const DataIdConfig& config, const BitSequence& payload,
                                     uint64_t fullFv, size_t& messageBitsOut);

// Reference packer for the Secured I-PDU wire layout
// [Payload][Truncated FV][Truncated MAC]. Returns ceil(totalBits/8) bytes
// (trailing padding bits are zero).
std::vector<uint8_t> packSecuredFrame(const DataIdConfig& config, const BitSequence& payload,
                                      uint64_t truncatedFv, uint64_t truncatedMac,
                                      std::string& error);

// Reference sender: builds the MAC message for `fullFv`, invokes the injected
// CMAC callback, truncates to the top AuthInfoTxLength bits and packs the
// complete Secured I-PDU. Useful for tests, examples and host-side simulation.
std::vector<uint8_t> buildSecuredFrame(const DataIdConfig& config, const BitSequence& payload,
                                       uint64_t fullFv, CmacCallbackFn macCallback,
                                       void* macUserContext, const uint8_t* key, size_t keyLen,
                                       std::string& error);

// Convenience: build a canonical MSB-first payload BitSequence from bytes and
// an explicit bit length (bits are taken in canonical order from the bytes).
BitSequence makePayloadSequence(const uint8_t* bytes, size_t byteCount, unsigned payloadBits);

} // namespace secoc
