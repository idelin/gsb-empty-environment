#pragma once

#include "crypto.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace l2tpsec {

constexpr std::uint16_t kControlFlagT = 0x8000U;
constexpr std::uint16_t kControlFlagL = 0x4000U;
constexpr std::uint16_t kControlFlagS = 0x2000U;
constexpr std::uint16_t kControlVersionMask = 0x000FU;
constexpr std::uint16_t kControlVersion3 = 3U;
constexpr std::uint16_t kControlRequiredWord =
    kControlFlagT | kControlFlagL | kControlFlagS | kControlVersion3;
constexpr std::uint16_t kControlHeaderSize = 12U;

constexpr std::uint16_t kAvpFlagMandatory = 0x8000U;
constexpr std::uint16_t kAvpFlagHidden = 0x4000U;
constexpr std::uint16_t kAvpLengthMask = 0x03FFU;
constexpr std::uint16_t kAvpHeaderSize = 6U;
constexpr std::uint16_t kAvpLengthMaximum = 1023U;

constexpr std::uint16_t kMessageTypeAvpType = 0U;
constexpr std::uint16_t kRandomVectorAvpType = 36U;
constexpr std::uint16_t kAssignedCookieAvpType = 65U;
constexpr std::uint16_t kMessageDigestAvpType = 59U;
constexpr std::uint16_t kControlNonceAvpType = 73U;

constexpr std::uint16_t kSccrqMessageType = 1U;
constexpr std::uint16_t kSccrpMessageType = 2U;
constexpr std::uint16_t kScccnMessageType = 3U;

constexpr std::uint8_t kDigestAlgorithmHmacSha256 = 2U;
constexpr std::size_t kSha256BlockSize = Sha256::kBlockSize;
constexpr std::size_t kSha256DigestSize = Sha256::kDigestSize;

struct ControlHeader {
    std::uint16_t flagsVersion = kControlRequiredWord;
    std::uint16_t length = kControlHeaderSize;
    std::uint32_t controlConnectionId = 0;
    std::uint16_t ns = 0;
    std::uint16_t nr = 0;
};

struct Avp {
    bool mandatory = false;
    bool hidden = false;
    std::uint16_t vendorId = 0;
    std::uint16_t attributeType = 0;
    ByteString value;
    std::size_t wireOffset = 0;
};

struct ControlMessage {
    ControlHeader header;
    std::vector<Avp> avps;
    ByteString raw;
};

enum class AlertSeverity {
    Information,
    Warning,
    TunnelTermination
};

enum class AlertCode {
    MalformedControlHeader,
    ControlHeaderFlags,
    ControlLengthOutOfRange,
    AvpHeaderTruncated,
    AvpLengthTooSmall,
    AvpLengthExceedsPacket,
    UnknownMandatoryAvp,
    ZeroControlConnectionId,
    MissingMessageDigest,
    MessageDigestNotFirst,
    UnsupportedDigestAlgorithm,
    BadMessageDigest,
    MissingRandomVector,
    InvalidRandomVector,
    HiddenAvpDecodeFailed,
    SequenceReplay,
    SequenceOutsideWindow,
    UnknownSessionId,
    ZeroSessionId,
    DataHeaderTruncated,
    CookieMismatch
};

struct ProtocolAlert {
    AlertSeverity severity = AlertSeverity::Warning;
    AlertCode code = AlertCode::MalformedControlHeader;
    std::string message;
    std::uint16_t attributeType = 0;
};

class AvpRegistry {
public:
    AvpRegistry() {
        const std::uint16_t standardTypes[] = {
            0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
            31, 32, 33, 34, 35, 36, 37, 38,
            58, 59, 60, 61, 62, 63, 64, 65,
            68, 69, 70, 71, 72, 73, 74};
        for (std::uint16_t type : standardTypes) {
            known_.insert({0, type});
        }
    }

    void registerAvp(std::uint16_t vendorId, std::uint16_t attributeType) {
        known_.insert({vendorId, attributeType});
    }

    bool isKnown(std::uint16_t vendorId, std::uint16_t attributeType) const {
        return known_.find({vendorId, attributeType}) != known_.end();
    }

private:
    std::set<std::pair<std::uint16_t, std::uint16_t>> known_;
};

inline const AvpRegistry& standardAvpRegistry() {
    static const AvpRegistry registry;
    return registry;
}

inline ByteString encodeAvp(const Avp& avp) {
    if (avp.value.size() > kAvpLengthMaximum - kAvpHeaderSize) {
        throw std::invalid_argument("AVP value exceeds the 10-bit Overall Length");
    }
    const std::uint16_t overallLength =
        static_cast<std::uint16_t>(kAvpHeaderSize + avp.value.size());
    std::uint16_t flagsAndLength = overallLength & kAvpLengthMask;
    if (avp.mandatory) {
        flagsAndLength |= kAvpFlagMandatory;
    }
    if (avp.hidden) {
        flagsAndLength |= kAvpFlagHidden;
    }

    ByteString encoded;
    encoded.reserve(overallLength);
    encoded.push_back(static_cast<Byte>(flagsAndLength >> 8));
    encoded.push_back(static_cast<Byte>(flagsAndLength));
    encoded.push_back(static_cast<Byte>(avp.vendorId >> 8));
    encoded.push_back(static_cast<Byte>(avp.vendorId));
    encoded.push_back(static_cast<Byte>(avp.attributeType >> 8));
    encoded.push_back(static_cast<Byte>(avp.attributeType));
    encoded.insert(encoded.end(), avp.value.begin(), avp.value.end());
    return encoded;
}

inline ByteString encodeControlMessage(const ControlMessage& message) {
    std::size_t avpBytes = 0;
    for (const Avp& avp : message.avps) {
        const std::size_t avpSize = kAvpHeaderSize + avp.value.size();
        if (avpSize > kAvpLengthMaximum) {
            throw std::invalid_argument("AVP exceeds the 10-bit Overall Length");
        }
        avpBytes += avpSize;
    }
    if (kControlHeaderSize + avpBytes > 0xFFFFU) {
        throw std::invalid_argument("Control message exceeds the 16-bit Length");
    }

    ControlHeader header = message.header;
    header.flagsVersion = kControlRequiredWord;
    header.length = static_cast<std::uint16_t>(kControlHeaderSize + avpBytes);

    ByteString packet(kControlHeaderSize, 0);
    writeBe16(packet.data(), header.flagsVersion);
    writeBe16(packet.data() + 2, header.length);
    writeBe32(packet.data() + 4, header.controlConnectionId);
    writeBe16(packet.data() + 8, header.ns);
    writeBe16(packet.data() + 10, header.nr);
    for (const Avp& avp : message.avps) {
        const ByteString encodedAvp = encodeAvp(avp);
        packet.insert(packet.end(), encodedAvp.begin(), encodedAvp.end());
    }
    return packet;
}

struct ControlParseResult {
    bool ok = false;
    std::string error;
    ControlMessage message;
    std::vector<ProtocolAlert> alerts;

    bool hasAlert(AlertCode code) const {
        for (const ProtocolAlert& alert : alerts) {
            if (alert.code == code) {
                return true;
            }
        }
        return false;
    }

    bool hasTunnelTerminationAlert() const {
        for (const ProtocolAlert& alert : alerts) {
            if (alert.severity == AlertSeverity::TunnelTermination) {
                return true;
            }
        }
        return false;
    }
};

inline void addAlert(ControlParseResult& result,
                     AlertSeverity severity,
                     AlertCode code,
                     std::string message,
                     std::uint16_t attributeType = 0) {
    result.alerts.push_back({severity, code, std::move(message), attributeType});
}

inline ControlParseResult parseControlPacket(
    const ByteString& packet,
    const AvpRegistry& registry = standardAvpRegistry()) {
    ControlParseResult result;
    if (packet.size() < kControlHeaderSize) {
        result.error = "L2TPv3 control header is truncated";
        addAlert(result, AlertSeverity::TunnelTermination,
                 AlertCode::MalformedControlHeader, result.error);
        return result;
    }

    const Byte* header = packet.data();
    const std::uint16_t flagsVersion = readBe16(header);
    const std::uint16_t length = readBe16(header + 2);
    const std::uint16_t requiredBits =
        kControlFlagT | kControlFlagL | kControlFlagS | kControlVersionMask;
    if ((flagsVersion & requiredBits) != kControlRequiredWord) {
        result.error = "L2TPv3 control header requires T=L=S=1 and Version=3";
        addAlert(result, AlertSeverity::TunnelTermination,
                 AlertCode::ControlHeaderFlags, result.error);
        return result;
    }
    if (length < kControlHeaderSize) {
        result.error = "Control Length is smaller than the fixed header";
        addAlert(result, AlertSeverity::TunnelTermination,
                 AlertCode::ControlLengthOutOfRange, result.error);
        return result;
    }
    if (length > packet.size() || length != packet.size()) {
        result.error = "Control Length does not match the complete UDP payload";
        addAlert(result, AlertSeverity::TunnelTermination,
                 AlertCode::ControlLengthOutOfRange, result.error);
        return result;
    }

    result.message.header.flagsVersion = flagsVersion;
    result.message.header.length = length;
    result.message.header.controlConnectionId = readBe32(header + 4);
    result.message.header.ns = readBe16(header + 8);
    result.message.header.nr = readBe16(header + 10);
    result.message.raw = packet;

    std::size_t position = kControlHeaderSize;
    while (position < length) {
        if (length - position < kAvpHeaderSize) {
            result.error = "AVP header is truncated";
            addAlert(result, AlertSeverity::TunnelTermination,
                     AlertCode::AvpHeaderTruncated, result.error);
            return result;
        }

        const std::uint16_t avpWord = readBe16(packet.data() + position);
        const std::uint16_t avpLength = avpWord & kAvpLengthMask;
        if (avpLength < kAvpHeaderSize) {
            result.error = "AVP Overall Length is less than 6";
            addAlert(result, AlertSeverity::TunnelTermination,
                     AlertCode::AvpLengthTooSmall, result.error,
                     readBe16(packet.data() + position + 4));
            return result;
        }
        if (avpLength > length - position) {
            result.error = "AVP extends beyond the control message";
            addAlert(result, AlertSeverity::TunnelTermination,
                     AlertCode::AvpLengthExceedsPacket, result.error,
                     readBe16(packet.data() + position + 4));
            return result;
        }

        Avp avp;
        avp.wireOffset = position;
        avp.mandatory = (avpWord & kAvpFlagMandatory) != 0;
        avp.hidden = (avpWord & kAvpFlagHidden) != 0;
        avp.vendorId = readBe16(packet.data() + position + 2);
        avp.attributeType = readBe16(packet.data() + position + 4);
        avp.value.assign(packet.begin() + position + kAvpHeaderSize,
                         packet.begin() + position + avpLength);

        if (avp.mandatory && !registry.isKnown(avp.vendorId, avp.attributeType)) {
            addAlert(result, AlertSeverity::TunnelTermination,
                     AlertCode::UnknownMandatoryAvp,
                     "Unknown mandatory AVP requires tunnel termination",
                     avp.attributeType);
        }

        result.message.avps.push_back(std::move(avp));
        position += avpLength;
    }

    std::uint16_t messageType = 0xFFFFU;
    for (const Avp& avp : result.message.avps) {
        if (avp.vendorId == 0 && avp.attributeType == kMessageTypeAvpType &&
            avp.value.size() >= 2) {
            messageType = readBe16(avp.value.data());
            break;
        }
    }

    if (result.message.header.controlConnectionId == 0 &&
        messageType != kSccrqMessageType) {
        addAlert(result, AlertSeverity::TunnelTermination,
                 AlertCode::ZeroControlConnectionId,
                 "Control Connection ID zero is permitted only in the first SCCRQ");
    }

    result.ok = true;
    return result;
}

inline const Avp* findAvp(const ControlMessage& message, std::uint16_t type,
                          std::uint16_t vendorId = 0) {
    for (const Avp& avp : message.avps) {
        if (avp.attributeType == type && avp.vendorId == vendorId) {
            return &avp;
        }
    }
    return nullptr;
}

inline bool hasAvpType(const ControlMessage& message, std::uint16_t type,
                       std::uint16_t vendorId = 0) {
    return findAvp(message, type, vendorId) != nullptr;
}

inline std::uint16_t controlMessageType(const ControlMessage& message) {
    const Avp* messageType = findAvp(message, kMessageTypeAvpType);
    if (messageType == nullptr || messageType->value.size() < 2) {
        return 0xFFFFU;
    }
    return readBe16(messageType->value.data());
}

inline Avp messageTypeAvp(std::uint16_t type, bool mandatory = true) {
    Avp avp;
    avp.mandatory = mandatory;
    avp.attributeType = kMessageTypeAvpType;
    avp.value = encodeBe16(type);
    return avp;
}

inline Avp controlNonceAvp(const ByteString& nonce) {
    Avp avp;
    avp.mandatory = true;
    avp.attributeType = kControlNonceAvpType;
    avp.value = nonce;
    return avp;
}

inline Avp randomVectorAvp(const ByteString& vector) {
    Avp avp;
    avp.mandatory = true;
    avp.attributeType = kRandomVectorAvpType;
    avp.value = vector;
    return avp;
}

inline Avp messageDigestAvp(std::uint8_t algorithmId, const ByteString& digest) {
    Avp avp;
    avp.mandatory = true;
    avp.attributeType = kMessageDigestAvpType;
    avp.value.push_back(algorithmId);
    avp.value.insert(avp.value.end(), digest.begin(), digest.end());
    return avp;
}

inline bool serialLess(std::uint16_t left, std::uint16_t right) {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(left - right)) < 0;
}

inline bool serialGreater(std::uint16_t left, std::uint16_t right) {
    return serialLess(right, left);
}

struct SequenceAcceptResult {
    bool accepted = false;
    bool duplicate = false;
    bool advanced = false;
    std::uint16_t nextExpected = 0;
};

class ReplayWindow {
public:
    ReplayWindow(std::uint16_t expected = 0, std::size_t windowSize = 64)
        : expected_(expected), windowSize_(windowSize), seen_(windowSize, false) {
        if (windowSize == 0 || windowSize > 32768U) {
            throw std::invalid_argument("RFC 1982 window must be in [1, 32768]");
        }
    }

    std::uint16_t expected() const {
        return expected_;
    }

    std::size_t windowSize() const {
        return windowSize_;
    }

    SequenceAcceptResult accept(std::uint16_t sequence) {
        SequenceAcceptResult result;
        result.nextExpected = expected_;
        const int forward =
            static_cast<int>(static_cast<std::int16_t>(static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(sequence - expected_))));

        if (forward < 0) {
            const std::size_t backwardDistance = static_cast<std::size_t>(-forward);
            result.duplicate = backwardDistance < windowSize_;
            return result;
        }
        if (static_cast<std::size_t>(forward) >= windowSize_) {
            return result;
        }

        const std::size_t index = static_cast<std::size_t>(sequence) % windowSize_;
        if (seen_[index]) {
            result.duplicate = true;
            return result;
        }

        seen_[index] = true;
        result.accepted = true;
        if (sequence == expected_) {
            while (seen_[static_cast<std::size_t>(expected_) % windowSize_]) {
                seen_[static_cast<std::size_t>(expected_) % windowSize_] = false;
                expected_ = static_cast<std::uint16_t>(expected_ + 1U);
                result.advanced = true;
            }
        }
        result.nextExpected = expected_;
        return result;
    }

private:
    std::uint16_t expected_;
    std::size_t windowSize_;
    std::vector<bool> seen_;
};

struct HiddenDecodeResult {
    bool ok = false;
    std::string error;
    ByteString value;
    std::size_t paddingLength = 0;
};

class HiddenAvpCodec {
public:
    explicit HiddenAvpCodec(ByteString sharedSecret) : secret_(std::move(sharedSecret)) {}

    ByteString encryptSubformat(std::uint16_t attributeType,
                                const ByteString& randomVector,
                                const ByteString& subformat) const {
        ByteString output(subformat.size());
        ByteString previousCipherBlock;
        std::size_t position = 0;
        while (position < subformat.size()) {
            const ByteString mask = nextMask(attributeType, randomVector,
                                            previousCipherBlock, position == 0);
            const std::size_t blockLength =
                std::min(kSha256DigestSize, subformat.size() - position);
            for (std::size_t index = 0; index < blockLength; ++index) {
                output[position + index] =
                    static_cast<Byte>(subformat[position + index] ^ mask[index]);
            }
            previousCipherBlock.assign(output.begin() + static_cast<std::ptrdiff_t>(position),
                                       output.begin() +
                                           static_cast<std::ptrdiff_t>(position + blockLength));
            position += blockLength;
        }
        return output;
    }

    HiddenDecodeResult decryptSubformat(std::uint16_t attributeType,
                                        const ByteString& randomVector,
                                        const ByteString& ciphertext) const {
        HiddenDecodeResult result;
        if (randomVector.empty()) {
            result.error = "Random Vector AVP is required before hidden AVP decoding";
            return result;
        }
        if (ciphertext.size() < 2) {
            result.error = "Hidden AVP payload is shorter than the length prefix";
            return result;
        }

        ByteString plaintext(ciphertext.size());
        ByteString previousCipherBlock;
        std::size_t position = 0;
        while (position < ciphertext.size()) {
            const ByteString mask = nextMask(attributeType, randomVector,
                                             previousCipherBlock, position == 0);
            const std::size_t blockLength =
                std::min(kSha256DigestSize, ciphertext.size() - position);
            for (std::size_t index = 0; index < blockLength; ++index) {
                plaintext[position + index] =
                    static_cast<Byte>(ciphertext[position + index] ^ mask[index]);
            }
            previousCipherBlock.assign(
                ciphertext.begin() + static_cast<std::ptrdiff_t>(position),
                ciphertext.begin() +
                    static_cast<std::ptrdiff_t>(position + blockLength));
            position += blockLength;
        }

        const std::uint16_t originalLength = readBe16(plaintext.data());
        if (static_cast<std::size_t>(originalLength) + 2U > plaintext.size()) {
            result.error = "Decrypted original AVP length is outside the hidden payload";
            return result;
        }

        result.paddingLength = plaintext.size() - 2U - originalLength;
        result.value.assign(plaintext.begin() + 2,
                            plaintext.begin() + 2 + originalLength);
        result.ok = true;
        return result;
    }

    ByteString encodeValue(std::uint16_t attributeType,
                           const ByteString& randomVector,
                           const ByteString& plainValue,
                           const ByteString& padding = ByteString{}) const {
        ByteString subformat = encodeBe16(static_cast<std::uint16_t>(plainValue.size()));
        subformat.insert(subformat.end(), plainValue.begin(), plainValue.end());
        subformat.insert(subformat.end(), padding.begin(), padding.end());
        return encryptSubformat(attributeType, randomVector, subformat);
    }

    HiddenDecodeResult decodeValue(std::uint16_t attributeType,
                                   const ByteString& randomVector,
                                   const ByteString& cipherValue) const {
        return decryptSubformat(attributeType, randomVector, cipherValue);
    }

    Avp hideAvp(const Avp& clearAvp,
                const ByteString& randomVector,
                const ByteString& padding = ByteString{}) const {
        Avp hidden = clearAvp;
        hidden.hidden = true;
        hidden.value = encodeValue(clearAvp.attributeType, randomVector,
                                   clearAvp.value, padding);
        return hidden;
    }

    HiddenDecodeResult revealAvp(const Avp& hiddenAvp,
                                 const ByteString& randomVector) const {
        if (!hiddenAvp.hidden) {
            return {true, {}, hiddenAvp.value, 0};
        }
        return decodeValue(hiddenAvp.attributeType, randomVector, hiddenAvp.value);
    }

private:
    ByteString nextMask(std::uint16_t attributeType,
                        const ByteString& randomVector,
                        const ByteString& previousCipherBlock,
                        bool firstBlock) const {
        Sha256 hasher;
        if (firstBlock) {
            hasher.update(encodeBe16(attributeType));
            hasher.update(secret_);
            hasher.update(randomVector);
        } else {
            hasher.update(secret_);
            hasher.update(previousCipherBlock);
        }
        return hasher.finalize();
    }

    ByteString secret_;
};

struct HiddenMessageResult {
    bool ok = false;
    std::string error;
    std::vector<ProtocolAlert> alerts;
    std::vector<std::pair<std::size_t, ByteString>> decodedValues;
};

inline HiddenMessageResult decodeHiddenAvps(std::vector<Avp>& avps,
                                            const ByteString& sharedSecret) {
    HiddenMessageResult result;
    HiddenAvpCodec codec(sharedSecret);
    bool hasRandomVector = false;
    ByteString randomVector;

    for (std::size_t index = 0; index < avps.size(); ++index) {
        Avp& avp = avps[index];
        if (avp.vendorId == 0 && avp.attributeType == kRandomVectorAvpType) {
            if (avp.hidden) {
                result.error = "Random Vector AVP must not have the H bit set";
                result.alerts.push_back({AlertSeverity::TunnelTermination,
                                         AlertCode::InvalidRandomVector, result.error,
                                         kRandomVectorAvpType});
                return result;
            }
            if (avp.value.empty()) {
                result.error = "Random Vector AVP value is empty";
                result.alerts.push_back({AlertSeverity::Warning,
                                         AlertCode::InvalidRandomVector, result.error,
                                         kRandomVectorAvpType});
                return result;
            }
            randomVector = avp.value;
            hasRandomVector = true;
            continue;
        }

        if (!avp.hidden) {
            continue;
        }
        if (!hasRandomVector) {
            result.error = "Hidden AVP appears before any preceding Random Vector AVP";
            result.alerts.push_back({AlertSeverity::TunnelTermination,
                                     AlertCode::MissingRandomVector, result.error,
                                     avp.attributeType});
            return result;
        }

        HiddenDecodeResult decoded = codec.revealAvp(avp, randomVector);
        if (!decoded.ok) {
            result.error = decoded.error;
            result.alerts.push_back({AlertSeverity::TunnelTermination,
                                     AlertCode::HiddenAvpDecodeFailed, result.error,
                                     avp.attributeType});
            return result;
        }

        result.decodedValues.emplace_back(index, decoded.value);
        avp.value = decoded.value;
        avp.hidden = false;
    }

    result.ok = true;
    return result;
}

struct DigestLocation {
    std::size_t avpStart = 0;
    std::size_t algorithmOffset = 0;
    std::size_t digestOffset = 0;
    std::size_t digestLength = 0;
};

inline bool locateDigestInRaw(const ByteString& packet, DigestLocation& location) {
    std::size_t position = kControlHeaderSize;
    while (position + kAvpHeaderSize <= packet.size()) {
        const std::uint16_t avpWord = readBe16(packet.data() + position);
        const std::uint16_t avpLength = avpWord & kAvpLengthMask;
        if (avpLength < kAvpHeaderSize || position + avpLength > packet.size()) {
            return false;
        }
        const std::uint16_t vendorId = readBe16(packet.data() + position + 2);
        const std::uint16_t attributeType = readBe16(packet.data() + position + 4);
        if (vendorId == 0 && attributeType == kMessageDigestAvpType) {
            if (avpLength < kAvpHeaderSize + 2U) {
                return false;
            }
            location.avpStart = position;
            location.algorithmOffset = position + kAvpHeaderSize;
            location.digestOffset = position + kAvpHeaderSize + 1U;
            location.digestLength = avpLength - kAvpHeaderSize - 1U;
            return true;
        }
        position += avpLength;
    }
    return false;
}

inline ByteString deriveControlDigestKey(const ByteString& sharedSecret,
                                        std::uint8_t algorithmId) {
    if (algorithmId != kDigestAlgorithmHmacSha256) {
        throw std::invalid_argument("Unsupported Message Digest algorithm id");
    }
    const ByteString derivationLabel{0x02};
    return hmacSha256(sharedSecret, derivationLabel);
}

inline ByteString computeControlDigest(const ByteString& sharedSecret,
                                       const ByteString& senderNonce,
                                       const ByteString& receiverNonce,
                                       const ByteString& zeroedMessage,
                                       std::uint8_t algorithmId =
                                           kDigestAlgorithmHmacSha256) {
    const ByteString derivedKey = deriveControlDigestKey(sharedSecret, algorithmId);
    ByteString material;
    material.reserve(senderNonce.size() + receiverNonce.size() + zeroedMessage.size());
    material.insert(material.end(), senderNonce.begin(), senderNonce.end());
    material.insert(material.end(), receiverNonce.begin(), receiverNonce.end());
    material.insert(material.end(), zeroedMessage.begin(), zeroedMessage.end());
    return hmacSha256(derivedKey, material);
}

inline ByteString generateRandomBytes(std::size_t length) {
    ByteString bytes(length);
    std::random_device randomDevice;
    std::mt19937_64 generator(
        static_cast<std::uint64_t>(randomDevice()) ^
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    for (std::size_t offset = 0; offset < length; offset += 8) {
        const std::uint64_t value = generator();
        const std::size_t count = std::min<std::size_t>(8, length - offset);
        for (std::size_t index = 0; index < count; ++index) {
            bytes[offset + index] = static_cast<Byte>(value >> (8 * index));
        }
    }
    return bytes;
}

struct ControlChannelConfig {
    ByteString sharedSecret;
    ByteString localNonce;
    AvpRegistry avpRegistry;
    bool enforceAuthentication = true;
    bool decodeHiddenAvps = true;
    std::size_t receiveWindowSize = 64;
    std::uint16_t initialReceiveSequence = 0;
    std::uint8_t digestAlgorithmId = kDigestAlgorithmHmacSha256;
};

class ControlChannel {
public:
    explicit ControlChannel(const ControlChannelConfig& config)
        : config_(config),
          avpRegistry_(config.avpRegistry),
          receiveWindow_(config_.initialReceiveSequence, config_.receiveWindowSize),
          localNonce_(config_.localNonce) {
        if (config_.enforceAuthentication && localNonce_.empty()) {
            localNonce_ = generateRandomBytes(32);
        }
    }

    const ByteString& localNonce() const {
        return localNonce_;
    }

    void setLocalNonce(ByteString nonce) {
        localNonce_ = std::move(nonce);
    }

    const ByteString& peerNonce() const {
        return peerNonce_;
    }

    void setPeerNonce(ByteString nonce) {
        peerNonce_ = std::move(nonce);
    }

    std::uint16_t nextSendSequence() const {
        return sendSequence_;
    }

    std::uint16_t nextReceiveSequence() const {
        return receiveWindow_.expected();
    }

    std::uint16_t lastReceivedNr() const {
        return lastReceivedNr_;
    }

    ByteString buildSccrq(std::uint32_t controlConnectionId) {
        return buildControlMessage(controlConnectionId, kSccrqMessageType,
                                   {controlNonceAvp(localNonce_)}, false);
    }

    ByteString buildControlMessage(std::uint32_t controlConnectionId,
                                   std::uint16_t messageType,
                                   std::vector<Avp> additionalAvps,
                                   bool authenticate = true) {
        std::vector<Avp> ordered;
        ordered.reserve(additionalAvps.size() + 2);
        if (authenticate && config_.enforceAuthentication) {
            Avp digestPlaceholder;
            digestPlaceholder.mandatory = true;
            digestPlaceholder.attributeType = kMessageDigestAvpType;
            digestPlaceholder.value.push_back(config_.digestAlgorithmId);
            digestPlaceholder.value.insert(digestPlaceholder.value.end(),
                                           kSha256DigestSize, 0);
            ordered.push_back(std::move(digestPlaceholder));
        }
        ordered.push_back(messageTypeAvp(messageType));
        for (Avp& avp : additionalAvps) {
            ordered.push_back(std::move(avp));
        }

        ControlMessage message;
        message.header.controlConnectionId = controlConnectionId;
        message.header.ns = sendSequence_;
        message.header.nr = receiveWindow_.expected();
        message.avps = std::move(ordered);

        ByteString packet = encodeControlMessage(message);
        if (authenticate && config_.enforceAuthentication) {
            DigestLocation location;
            if (!locateDigestInRaw(packet, location) ||
                location.digestLength != kSha256DigestSize ||
                packet[location.algorithmOffset] != config_.digestAlgorithmId) {
                throw std::runtime_error("Failed to place Message Digest AVP");
            }
            const ByteString zeroedMessage = packet;
            const ByteString digest = computeControlDigest(
                config_.sharedSecret, localNonce_, peerNonce_, zeroedMessage,
                config_.digestAlgorithmId);
            std::copy(digest.begin(), digest.end(),
                      packet.begin() + static_cast<std::ptrdiff_t>(location.digestOffset));
        }
        ++sendSequence_;
        return packet;
    }

    bool verifyDigest(const ControlMessage& message) const {
        DigestLocation location;
        if (!locateDigestInRaw(message.raw, location)) {
            return false;
        }
        if (location.digestLength != kSha256DigestSize ||
            message.raw[location.algorithmOffset] != config_.digestAlgorithmId) {
            return false;
        }

        ByteString zeroedMessage = message.raw;
        std::fill(zeroedMessage.begin() + static_cast<std::ptrdiff_t>(location.digestOffset),
                  zeroedMessage.begin() +
                      static_cast<std::ptrdiff_t>(location.digestOffset + location.digestLength),
                  0);

        const Avp* nonceAvp = findAvp(message, kControlNonceAvpType);
        const ByteString& senderNonce =
            (nonceAvp != nullptr && !nonceAvp->value.empty()) ? nonceAvp->value : peerNonce_;
        const ByteString expected = computeControlDigest(
            config_.sharedSecret, senderNonce, localNonce_, zeroedMessage,
            config_.digestAlgorithmId);
        const ByteString actual(
            message.raw.begin() + static_cast<std::ptrdiff_t>(location.digestOffset),
            message.raw.begin() +
                static_cast<std::ptrdiff_t>(location.digestOffset + location.digestLength));
        return constantTimeEqual(expected, actual);
    }

    enum class ReceiveStatus {
        Accepted,
        Dropped,
        Terminated
    };

    struct ReceiveOutcome {
        ReceiveStatus status = ReceiveStatus::Dropped;
        std::string reason;
        ControlMessage message;
        std::vector<ProtocolAlert> alerts;

        bool hasAlert(AlertCode code) const {
            for (const ProtocolAlert& alert : alerts) {
                if (alert.code == code) {
                    return true;
                }
            }
            return false;
        }
    };

    ReceiveOutcome receive(const ByteString& packet) {
        ReceiveOutcome outcome;
        ControlParseResult parsed = parseControlPacket(packet, avpRegistry_);
        outcome.alerts = parsed.alerts;
        if (!parsed.ok) {
            outcome.reason = parsed.error;
            return outcome;
        }

        outcome.message = std::move(parsed.message);
        if (parsed.hasTunnelTerminationAlert()) {
            outcome.status = ReceiveStatus::Terminated;
            outcome.reason = "Mandatory protocol violation requires tunnel termination";
            return outcome;
        }

        const ControlMessage& message = outcome.message;
        const std::uint16_t messageType = controlMessageType(message);
        const bool firstAuthenticatedSccrq =
            config_.enforceAuthentication && messageType == kSccrqMessageType &&
            hasAvpType(message, kControlNonceAvpType);

        if (config_.enforceAuthentication) {
            if (firstAuthenticatedSccrq) {
                if (hasAvpType(message, kMessageDigestAvpType) && !verifyDigest(message)) {
                    outcome.reason = "First SCCRQ Message Digest verification failed";
                    return outcome;
                }
            } else {
                if (message.avps.empty() ||
                    message.avps.front().vendorId != 0 ||
                    message.avps.front().attributeType != kMessageDigestAvpType) {
                    outcome.reason = "Authenticated control message lacks first-position Message Digest";
                    addLocalAlert(outcome, AlertCode::MessageDigestNotFirst, outcome.reason);
                    return outcome;
                }
                if (!verifyDigest(message)) {
                    outcome.reason = "Message Digest authentication failed";
                    addLocalAlert(outcome, AlertCode::BadMessageDigest, outcome.reason);
                    return outcome;
                }
            }
        } else if (hasAvpType(message, kMessageDigestAvpType) && !verifyDigest(message)) {
            outcome.reason = "Optional Message Digest verification failed";
            return outcome;
        }

        if (const Avp* nonceAvp = findAvp(message, kControlNonceAvpType);
            nonceAvp != nullptr && !nonceAvp->value.empty()) {
            peerNonce_ = nonceAvp->value;
        }

        if (config_.decodeHiddenAvps) {
            HiddenMessageResult hiddenResult =
                decodeHiddenAvps(outcome.message.avps, config_.sharedSecret);
            if (!hiddenResult.ok) {
                outcome.reason = hiddenResult.error;
                outcome.alerts.insert(outcome.alerts.end(), hiddenResult.alerts.begin(),
                                      hiddenResult.alerts.end());
                return outcome;
            }
        }

        const SequenceAcceptResult sequenceResult =
            receiveWindow_.accept(outcome.message.header.ns);
        if (!sequenceResult.accepted) {
            outcome.reason = sequenceResult.duplicate
                                 ? "Duplicate or Replayed Ns"
                                 : "Ns is outside the RFC 1982 receive window";
            addLocalAlert(outcome,
                          sequenceResult.duplicate ? AlertCode::SequenceReplay
                                                   : AlertCode::SequenceOutsideWindow,
                          outcome.reason, outcome.message.header.ns);
            return outcome;
        }

        lastReceivedNr_ = outcome.message.header.nr;
        outcome.status = ReceiveStatus::Accepted;
        return outcome;
    }

private:
    static void addLocalAlert(ReceiveOutcome& outcome, AlertCode code,
                              const std::string& message, std::uint16_t type = 0) {
        outcome.alerts.push_back({AlertSeverity::Warning, code, message, type});
    }

    ControlChannelConfig config_;
    AvpRegistry avpRegistry_;
    ReplayWindow receiveWindow_;
    ByteString localNonce_;
    ByteString peerNonce_;
    std::uint16_t sendSequence_ = 0;
    std::uint16_t lastReceivedNr_ = 0;
};

struct DataHeaderView {
    bool ok = false;
    std::string error;
    std::uint32_t sessionId = 0;
    ByteString cookie;
    const Byte* payload = nullptr;
    std::size_t payloadSize = 0;
    std::size_t headerLength = 0;
};

inline DataHeaderView parseDataHeader(const Byte* data, std::size_t size,
                                      std::size_t cookieLength) {
    DataHeaderView view;
    if (size < 4) {
        view.error = "L2TPv3 data header is truncated";
        return view;
    }
    view.sessionId = readBe32(data);
    if (view.sessionId == 0) {
        view.error = "L2TPv3 Session ID must be nonzero";
        return view;
    }
    if (cookieLength != 4 && cookieLength != 8) {
        view.error = "L2TPv3 Cookie length must be 4 or 8 bytes";
        return view;
    }
    if (size < 4 + cookieLength) {
        view.error = "L2TPv3 data Cookie is truncated";
        return view;
    }
    view.cookie.assign(data + 4, data + 4 + cookieLength);
    view.headerLength = 4 + cookieLength;
    view.payload = data + view.headerLength;
    view.payloadSize = size - view.headerLength;
    view.ok = true;
    return view;
}

struct DataSessionBinding {
    std::uint32_t sessionId = 0;
    std::size_t cookieLength = 8;
    std::vector<ByteString> activeCookies;
};

class CookieRegistry {
public:
    bool addSession(std::uint32_t sessionId, const ByteString& cookie) {
        if (sessionId == 0 || (cookie.size() != 4 && cookie.size() != 8)) {
            return false;
        }
        DataSessionBinding binding;
        binding.sessionId = sessionId;
        binding.cookieLength = cookie.size();
        binding.activeCookies.push_back(cookie);
        sessions_[sessionId] = std::move(binding);
        return true;
    }

    bool addSession(std::uint32_t sessionId, std::uint64_t cookie,
                    std::size_t cookieLength = 8) {
        if (sessionId == 0 || (cookieLength != 4 && cookieLength != 8)) {
            return false;
        }
        if (cookieLength == 4 && cookie > 0xFFFFFFFFU) {
            return false;
        }
        return addSession(sessionId, encodeCookie(cookie, cookieLength));
    }

    bool rotateCookie(std::uint32_t sessionId, std::uint64_t newCookie,
                      bool retainPrevious = true) {
        auto iterator = sessions_.find(sessionId);
        if (iterator == sessions_.end()) {
            return false;
        }
        DataSessionBinding& binding = iterator->second;
        if (binding.cookieLength == 4 && newCookie > 0xFFFFFFFFU) {
            return false;
        }
        const ByteString encoded = encodeCookie(newCookie, binding.cookieLength);
        if (retainPrevious) {
            binding.activeCookies.insert(binding.activeCookies.begin(), encoded);
        } else {
            binding.activeCookies.clear();
            binding.activeCookies.push_back(encoded);
        }
        return true;
    }

    bool retirePreviousCookies(std::uint32_t sessionId) {
        auto iterator = sessions_.find(sessionId);
        if (iterator == sessions_.end() || iterator->second.activeCookies.empty()) {
            return false;
        }
        const ByteString current = std::move(iterator->second.activeCookies.front());
        iterator->second.activeCookies.clear();
        iterator->second.activeCookies.push_back(std::move(current));
        return true;
    }

    bool removeSession(std::uint32_t sessionId) {
        return sessions_.erase(sessionId) != 0;
    }

    std::size_t sessionCount() const {
        return sessions_.size();
    }

    DataHeaderView validate(const ByteString& packet) const {
        return validate(packet.data(), packet.size());
    }

    DataHeaderView validate(const Byte* data, std::size_t size) const {
        DataHeaderView failure;
        if (size < 4) {
            failure.error = "Data packet is too short for Session ID";
            return failure;
        }
        const std::uint32_t sessionId = readBe32(data);
        if (sessionId == 0) {
            failure.error = "Zero Session ID is rejected";
            return failure;
        }

        const auto iterator = sessions_.find(sessionId);
        if (iterator == sessions_.end()) {
            failure.sessionId = sessionId;
            failure.error = "Unknown Session ID";
            return failure;
        }

        DataHeaderView view = parseDataHeader(data, size, iterator->second.cookieLength);
        if (!view.ok) {
            view.sessionId = sessionId;
            return view;
        }

        Byte match = 0;
        for (const ByteString& cookie : iterator->second.activeCookies) {
            if (constantTimeEqual(view.cookie, cookie)) {
                match = 1;
            }
        }
        if (match == 0) {
            view.ok = false;
            view.error = "Cookie binding mismatch";
            view.payload = nullptr;
            view.payloadSize = 0;
        }
        return view;
    }

private:
    static ByteString encodeCookie(std::uint64_t cookie, std::size_t length) {
        if (length == 4) {
            return encodeBe32(static_cast<std::uint32_t>(cookie));
        }
        return encodeBe64(cookie);
    }

    std::unordered_map<std::uint32_t, DataSessionBinding> sessions_;
};

class L2tpSecurityGateway {
public:
    explicit L2tpSecurityGateway(ControlChannelConfig controlConfig)
        : controlChannel(std::move(controlConfig)) {}

    ControlChannel::ReceiveOutcome receiveControlPacket(const ByteString& packet) {
        return controlChannel.receive(packet);
    }

    DataHeaderView inspectDataPacket(const ByteString& packet) const {
        return cookieRegistry.validate(packet);
    }

    ControlChannel controlChannel;
    CookieRegistry cookieRegistry;
};

} // namespace l2tpsec
