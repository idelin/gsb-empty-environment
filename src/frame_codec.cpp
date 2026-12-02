#include "secoc/frame_codec.hpp"

namespace secoc {

FrameLayout layoutOf(const DataIdConfig& config) {
    FrameLayout layout;
    layout.payloadOffset = 0;
    layout.freshnessOffset = config.payloadBits;
    layout.authenticatorOffset = config.payloadBits + config.freshnessValueTxLength;
    layout.totalBits = config.totalLayoutBits();
    return layout;
}

BitSequence makePayloadSequence(const uint8_t* bytes, size_t byteCount, unsigned payloadBits) {
    BitSequence sequence;
    sequence.bitLen = static_cast<uint16_t>(payloadBits);
    sequence.bytes.assign((static_cast<size_t>(payloadBits) + 7u) / 8u, 0u);
    for (unsigned k = 0; k < payloadBits; ++k) {
        const size_t sourceByte = k >> 3;
        const uint8_t bit = (sourceByte < byteCount)
                                ? static_cast<uint8_t>((bytes[sourceByte] >> (7 - (k & 7))) & 1u)
                                : 0u;
        if (bit) {
            sequence.bytes[k >> 3] |= static_cast<uint8_t>(0x80u >> (k & 7u));
        }
    }
    return sequence;
}

namespace {

// Normalize a caller-supplied payload to exactly config.payloadBits canonical
// bits (missing bits read as zero; excess bits ignored).
BitSequence normalizePayload(const BitSequence& payload, unsigned payloadBits) {
    BitSequence normalized;
    normalized.bitLen = static_cast<uint16_t>(payloadBits);
    normalized.bytes.assign((static_cast<size_t>(payloadBits) + 7u) / 8u, 0u);
    for (unsigned k = 0; k < payloadBits; ++k) {
        uint8_t bit = 0;
        if (k < payload.bitLen && payload.bytes.size() > (k >> 3)) {
            bit = payload.bitAt(k);
        }
        if (bit) {
            normalized.bytes[k >> 3] |= static_cast<uint8_t>(0x80u >> (k & 7u));
        }
    }
    return normalized;
}

} // namespace

bool extractSecuredFrame(const DataIdConfig& config, const uint8_t* frame, size_t frameLen,
                        ExtractedFrame& out) {
    out = ExtractedFrame{};
    if (frame == nullptr || frameLen == 0) {
        out.error = "empty CAN-FD frame";
        return false;
    }
    if (frameLen > 64u) {
        out.error = "CAN-FD frame longer than 64 bytes";
        return false;
    }
    std::string configError;
    if (!config.validate(configError)) {
        out.error = "invalid DataId configuration: " + configError;
        return false;
    }

    const FrameLayout layout = layoutOf(config);
    if (frameLen * 8u < layout.totalBits) {
        out.error = "frame is shorter than the configured Secured I-PDU bit layout";
        return false;
    }

    BitReader reader(frame, frameLen, config.bitOrder);
    if (!reader.readSequence(layout.payloadOffset, config.payloadBits, out.payload)) {
        out.error = "payload field extends beyond frame";
        return false;
    }
    out.truncatedFvBits = config.freshnessValueTxLength;
    if (!reader.readU64(layout.freshnessOffset, config.freshnessValueTxLength,
                        out.truncatedFv)) {
        out.error = "truncated Freshness Value field extends beyond frame";
        return false;
    }
    out.truncatedMacBits = config.authInfoTxLength;
    if (!reader.readU64(layout.authenticatorOffset, config.authInfoTxLength,
                        out.truncatedMac)) {
        out.error = "truncated Authenticator field extends beyond frame";
        return false;
    }
    out.frameBytes = frameLen;
    out.ok = true;
    return true;
}

std::vector<uint8_t> buildMacMessage(const DataIdConfig& config, const BitSequence& payload,
                                     uint64_t fullFv, size_t& messageBitsOut) {
    const BitSequence normalizedPayload = normalizePayload(payload, config.payloadBits);
    const size_t logicalBits = 16u + config.payloadBits + 64u;
    const size_t paddedBytes = (logicalBits + 7u) / 8u;

    std::vector<uint8_t> message(paddedBytes, 0u);
    BitWriter writer(message.data(), message.size(), config.bitOrder);

    size_t position = 0;
    if (!writer.writeU64(position, 16, config.dataId)) {
        return {};
    }
    position += 16u;
    if (!writer.writeSequence(position, normalizedPayload)) {
        return {};
    }
    position += config.payloadBits;
    if (!writer.writeU64(position, 64, fullFv)) {
        return {};
    }

    messageBitsOut = logicalBits;
    // Tail bits beyond logicalBits remain zero from initialization: the
    // bit-alignment zero padding required by the DataToAuthenticator concat.
    return message;
}

std::vector<uint8_t> packSecuredFrame(const DataIdConfig& config, const BitSequence& payload,
                                      uint64_t truncatedFv, uint64_t truncatedMac,
                                      std::string& error) {
    std::string validationError;
    if (!config.validate(validationError)) {
        error = validationError;
        return {};
    }
    const BitSequence normalizedPayload = normalizePayload(payload, config.payloadBits);
    const FrameLayout layout = layoutOf(config);
    const size_t frameBytes = config.layoutBytes();

    std::vector<uint8_t> frame(frameBytes, 0u);
    BitWriter writer(frame.data(), frame.size(), config.bitOrder);

    if (!writer.writeSequence(layout.payloadOffset, normalizedPayload)) {
        error = "payload write out of bounds";
        return {};
    }
    if (!writer.writeU64(layout.freshnessOffset, config.freshnessValueTxLength,
                          truncatedFv)) {
        error = "truncated FV write out of bounds";
        return {};
    }
    if (!writer.writeU64(layout.authenticatorOffset, config.authInfoTxLength, truncatedMac)) {
        error = "truncated MAC write out of bounds";
        return {};
    }
    return frame;
}

std::vector<uint8_t> buildSecuredFrame(const DataIdConfig& config, const BitSequence& payload,
                                       uint64_t fullFv, CmacCallbackFn macCallback,
                                       void* macUserContext, const uint8_t* key, size_t keyLen,
                                       std::string& error) {
    if (macCallback == nullptr) {
        error = "no CMAC callback provided";
        return {};
    }

    size_t messageBits = 0;
    std::vector<uint8_t> message = buildMacMessage(config, payload, fullFv, messageBits);
    if (message.empty()) {
        error = "failed building DataToAuthenticator";
        return {};
    }

    std::vector<uint8_t> mac(config.cmacFullLength, 0u);
    if (!macCallback(key, keyLen, message.data(), message.size(), mac.data(), mac.size(),
                     macUserContext)) {
        error = "injected CMAC callback failed";
        return {};
    }

    uint64_t truncatedMac = 0;
    if (!topMacBitsToU64(mac.data(), mac.size(), config.authInfoTxLength, truncatedMac)) {
        error = "CMAC output shorter than AuthInfoTxLength";
        return {};
    }

    const uint64_t fvLowMask = (uint64_t(1) << config.freshnessValueTxLength) - 1u;
    const uint64_t truncatedFv = fullFv & fvLowMask;

    return packSecuredFrame(config, payload, truncatedFv, truncatedMac, error);
}

} // namespace secoc
