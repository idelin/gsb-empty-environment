#include "rplsec/codec.hpp"

#include <algorithm>

namespace {

std::uint32_t readU32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void appendU32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 24U));
    output.push_back(static_cast<std::uint8_t>(value >> 16U));
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value));
}

} // namespace

namespace rplsec {

bool SecureRplCodec::parseSecuritySection(const std::uint8_t* data,
                                          std::size_t length,
                                          SecuritySection& security,
                                          std::size_t& securityLength,
                                          ErrorCode& error) {
    if (data == nullptr || length < 6U) {
        error = ErrorCode::MalformedSecuritySection;
        return false;
    }

    const std::uint8_t control = data[0];
    security.counterIsTime = (control & 0x80U) != 0U;
    const std::uint8_t algorithm =
        static_cast<std::uint8_t>((control >> 4U) & 0x07U);
    const std::uint8_t kim =
        static_cast<std::uint8_t>((control >> 2U) & 0x03U);
    const std::uint8_t level = static_cast<std::uint8_t>(control & 0x07U);

    if (algorithm != static_cast<std::uint8_t>(
                         SecurityAlgorithm::Aes128Ccm)) {
        error = ErrorCode::UnsupportedAlgorithm;
        return false;
    }
    if (!isValidSecurityLevel(level)) {
        error = ErrorCode::UnsupportedSecurityLevel;
        return false;
    }

    security.algorithm = SecurityAlgorithm::Aes128Ccm;
    security.kim = static_cast<KeyIdMode>(kim);
    security.level = static_cast<SecurityLevel>(level);
    security.flags = data[1];
    security.counter = readU32(data + 2);
    security.keySource.fill(0U);
    security.keyIndex = 0;

    securityLength = securitySectionLength(security.kim);
    if (length < securityLength) {
        error = ErrorCode::MalformedSecuritySection;
        return false;
    }

    const std::size_t sourceLength = keySourceLength(security.kim);
    if (sourceLength != 0U) {
        std::copy(data + 6U, data + 6U + sourceLength,
                  security.keySource.begin());
    }
    if (keyIndexPresent(security.kim)) {
        security.keyIndex = data[6U + sourceLength];
    }

    error = ErrorCode::Ok;
    return true;
}

bool SecureRplCodec::encodeSecuritySection(
    const SecuritySection& security, std::vector<std::uint8_t>& output,
    ErrorCode& error) {
    if (security.algorithm != SecurityAlgorithm::Aes128Ccm) {
        error = ErrorCode::UnsupportedAlgorithm;
        return false;
    }
    const std::uint8_t level = static_cast<std::uint8_t>(security.level);
    const std::uint8_t kim = static_cast<std::uint8_t>(security.kim);
    if (!isValidSecurityLevel(level)) {
        error = ErrorCode::UnsupportedSecurityLevel;
        return false;
    }
    if (kim > static_cast<std::uint8_t>(KeyIdMode::GroupKeySource8)) {
        error = ErrorCode::UnsupportedKeyMode;
        return false;
    }

    const std::uint8_t control = static_cast<std::uint8_t>(
        (security.counterIsTime ? 0x80U : 0U) |
        (static_cast<std::uint8_t>(security.algorithm) << 4U) |
        (kim << 2U) | level);
    output.push_back(control);
    output.push_back(security.flags);
    appendU32(output, security.counter);

    const std::size_t sourceLength = keySourceLength(security.kim);
    if (sourceLength != 0U) {
        output.insert(output.end(), security.keySource.begin(),
                      security.keySource.begin() +
                          static_cast<std::ptrdiff_t>(sourceLength));
    }
    if (keyIndexPresent(security.kim)) {
        output.push_back(security.keyIndex);
    }
    error = ErrorCode::Ok;
    return true;
}

bool SecureRplCodec::seal(const RplControlMessage& message,
                          const Aes128Key& key, const SourceId& sourceId,
                          std::vector<std::uint8_t>& packet,
                          ErrorCode& error) {
    packet.clear();
    if (!isSecureControlCode(message.code) ||
        !isKnownControlCode(message.code)) {
        error = ErrorCode::UnsupportedControlCode;
        return false;
    }
    if (message.security.counter == 0xFFFFFFFFU) {
        error = ErrorCode::CounterExhausted;
        return false;
    }
    const std::size_t tagLength = micLength(message.security.level);
    if (tagLength == 0U) {
        error = ErrorCode::UnsupportedSecurityLevel;
        return false;
    }

    std::vector<std::uint8_t> body;
    if (!encodeControlBody(message, body, error)) {
        return false;
    }

    std::vector<std::uint8_t> securityBytes;
    if (!encodeSecuritySection(message.security, securityBytes, error)) {
        return false;
    }

    std::vector<std::uint8_t> aad;
    aad.reserve(4U + securityBytes.size());
    aad.push_back(kIcmpv6RplType);
    aad.push_back(static_cast<std::uint8_t>(message.code));
    aad.push_back(0U);
    aad.push_back(0U);
    aad.insert(aad.end(), securityBytes.begin(), securityBytes.end());

    const CcmNonce nonce = makeCcmNonce(
        sourceId, message.security.counter, message.security.kim,
        message.security.level);
    Mic128 mic{};
    std::vector<std::uint8_t> protectedBody;
    if (isConfidential(message.security.level)) {
        if (!ccm::seal(key, nonce.data(), nonce.size(), aad.data(),
                       aad.size(), body.data(), body.size(), tagLength,
                       protectedBody, mic, error)) {
            return false;
        }
    } else {
        protectedBody = body;
        if (!ccm::authenticate(key, nonce.data(), nonce.size(), aad.data(),
                               aad.size(), body.data(), body.size(),
                               tagLength, mic, error)) {
            return false;
        }
    }

    packet.reserve(4U + securityBytes.size() + protectedBody.size() +
                   tagLength);
    packet.push_back(kIcmpv6RplType);
    packet.push_back(static_cast<std::uint8_t>(message.code));
    packet.push_back(static_cast<std::uint8_t>(message.icmpChecksum >> 8U));
    packet.push_back(static_cast<std::uint8_t>(message.icmpChecksum));
    packet.insert(packet.end(), securityBytes.begin(), securityBytes.end());
    packet.insert(packet.end(), protectedBody.begin(), protectedBody.end());
    packet.insert(packet.end(), mic.begin(),
                  mic.begin() + static_cast<std::ptrdiff_t>(tagLength));
    error = ErrorCode::Ok;
    return true;
}

bool SecureRplCodec::open(const std::uint8_t* data, std::size_t length,
                          const Aes128Key& key, const SourceId& sourceId,
                          RplControlMessage& message, ErrorCode& error) {
    if (data == nullptr || length < 4U) {
        error = ErrorCode::PacketTooShort;
        return false;
    }
    if (data[0] != kIcmpv6RplType) {
        error = ErrorCode::InvalidIcmpType;
        return false;
    }
    const std::uint8_t rawCode = data[1];
    const ControlCode code = static_cast<ControlCode>(rawCode);
    if (!isKnownControlCode(code) || !isSecureControlCode(code)) {
        error = ErrorCode::UnsupportedControlCode;
        return false;
    }

    SecuritySection security;
    std::size_t securityLength = 0;
    if (!parseSecuritySection(data + 4U, length - 4U, security,
                              securityLength, error)) {
        return false;
    }
    const std::size_t tagLength = micLength(security.level);
    if (tagLength == 0U) {
        error = ErrorCode::UnsupportedSecurityLevel;
        return false;
    }
    if (length < 4U + securityLength + tagLength) {
        error = ErrorCode::PacketTooShort;
        return false;
    }

    const std::size_t bodyLength = length - 4U - securityLength - tagLength;
    const std::uint8_t* bodyData = data + 4U + securityLength;
    const std::uint8_t* tagData = bodyData + bodyLength;

    std::vector<std::uint8_t> aad;
    aad.reserve(4U + securityLength);
    aad.push_back(data[0]);
    aad.push_back(data[1]);
    aad.push_back(0U);
    aad.push_back(0U);
    aad.insert(aad.end(), data + 4U, data + 4U + securityLength);

    const CcmNonce nonce = makeCcmNonce(
        sourceId, security.counter, security.kim, security.level);
    std::vector<std::uint8_t> body;
    if (isConfidential(security.level)) {
        if (!ccm::open(key, nonce.data(), nonce.size(), aad.data(),
                       aad.size(), bodyData, bodyLength, tagData, tagLength,
                       body, error)) {
            return false;
        }
    } else {
        if (!ccm::verify(key, nonce.data(), nonce.size(), aad.data(),
                         aad.size(), bodyData, bodyLength, tagData,
                         tagLength, error)) {
            return false;
        }
        body.assign(bodyData, bodyData + bodyLength);
    }

    message.code = code;
    message.icmpChecksum = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[2]) << 8U) | data[3]);
    message.security = security;
    if (!decodeControlBody(code, body.data(), body.size(), message, error)) {
        return false;
    }
    error = ErrorCode::Ok;
    return true;
}

} // namespace rplsec
