#include "eigrpsec/auth_tlv.hpp"

#include <algorithm>

namespace eigrpsec {

std::vector<uint8_t> AuthTlv::encodeValue() const {
    std::vector<uint8_t> encoded;
    encoded.reserve(kAuthValueFixedLength + digest.size());

    auto appendBe16 = [&](uint16_t value) {
        encoded.push_back(static_cast<uint8_t>(value >> 8));
        encoded.push_back(static_cast<uint8_t>(value & 0xff));
    };
    auto appendBe32 = [&](uint32_t value) {
        encoded.push_back(static_cast<uint8_t>(value >> 24));
        encoded.push_back(static_cast<uint8_t>(value >> 16));
        encoded.push_back(static_cast<uint8_t>(value >> 8));
        encoded.push_back(static_cast<uint8_t>(value & 0xff));
    };

    appendBe16(authType);
    appendBe16(keySize);
    appendBe32(keyId);
    appendBe32(keySequence);
    encoded.insert(encoded.end(), reserved.begin(), reserved.end());
    encoded.insert(encoded.end(), digest.begin(), digest.end());
    return encoded;
}

std::vector<uint8_t> AuthTlv::encode() const {
    const std::vector<uint8_t> value = encodeValue();
    return encodeTlv(kAuthTlvType, value);
}

bool decodeAuthTlv(const ParsedTlv& tlv, AuthTlv& output, std::string& error) {
    if (tlv.type != kAuthTlvType) {
        error = "not an Authentication TLV (type 0x0002)";
        return false;
    }
    if (tlv.value.size() < kAuthValueFixedLength) {
        error = "Authentication TLV value is truncated before its fixed fields";
        return false;
    }

    const uint8_t* value = tlv.value.data();
    output = AuthTlv{};
    output.authType = readBe16(value + 0);
    output.keySize = readBe16(value + 2);
    output.keyId = readBe32(value + 4);
    output.keySequence = readBe32(value + 8);
    std::copy(value + 12, value + 20, output.reserved.begin());

    const std::size_t digestLength = tlv.value.size() - kAuthValueFixedLength;
    if (static_cast<std::size_t>(output.keySize) != digestLength) {
        error = "Authentication Key Size does not match the available digest bytes";
        return false;
    }

    if (output.authType == kAuthTypeSha256 && output.keySize != kSha256DigestLength) {
        error = "SHA-256 authentication requires a 32-octet digest";
        return false;
    }
    if (output.authType == kAuthTypeMd5Legacy && output.keySize != kMd5DigestLength) {
        error = "MD5 authentication requires a 16-octet digest";
        return false;
    }

    output.digest.assign(value + kAuthValueFixedLength, value + tlv.value.size());
    return true;
}

std::size_t authDigestAbsoluteOffset(const ParsedTlv& authTlv) {
    return authTlv.offset + kAuthDigestOffsetInTlv;
}

std::vector<uint8_t> buildSigningInput(const std::vector<uint8_t>& packet,
                                       const ParsedTlv& authTlv,
                                       const IpAddress& sourceAddress,
                                       uint16_t autonomousSystem) {
    std::vector<uint8_t> input = packet;

    // Zero the 16-bit header checksum field (header offset 2).
    if (input.size() >= 4) {
        input[2] = 0;
        input[3] = 0;
    }

    // Zero the authentication digest region inside the Authentication TLV.
    const std::size_t digestOffset = authDigestAbsoluteOffset(authTlv);
    const std::size_t digestLength = authTlv.value.size() - kAuthValueFixedLength;
    if (digestOffset + digestLength <= input.size()) {
        std::fill(input.begin() + static_cast<std::ptrdiff_t>(digestOffset),
                  input.begin() + static_cast<std::ptrdiff_t>(digestOffset + digestLength),
                  static_cast<uint8_t>(0));
    }

    // Source address binding domain: 4 octets (IPv4) or 16 octets (IPv6).
    input.insert(input.end(), sourceAddress.data(),
                 sourceAddress.data() + sourceAddress.size());

    // Autonomous System binding domain: big-endian u16.
    input.push_back(static_cast<uint8_t>(autonomousSystem >> 8));
    input.push_back(static_cast<uint8_t>(autonomousSystem & 0xff));
    return input;
}

Sha256Digest computeEigrpHmac(const std::vector<uint8_t>& packet,
                              const ParsedTlv& authTlv,
                              const IpAddress& sourceAddress,
                              uint16_t autonomousSystem,
                              const std::vector<uint8_t>& keySecret) {
    const std::vector<uint8_t> input =
        buildSigningInput(packet, authTlv, sourceAddress, autonomousSystem);
    return hmacSha256(keySecret, input);
}

} // namespace eigrpsec
