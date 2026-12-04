#include "sake/eap_sake.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <stdexcept>

namespace sake {
namespace {

constexpr std::uint8_t knownMandatoryMinimum = 1;
constexpr std::uint8_t knownMandatoryMaximum = 10;

bool isKnownMandatory(std::uint8_t type) {
    return type >= knownMandatoryMinimum && type <= knownMandatoryMaximum;
}

bool isKnownSkippable(std::uint8_t type) {
    return type >= static_cast<std::uint8_t>(AttributeType::EncryptedData) &&
           type <= static_cast<std::uint8_t>(AttributeType::MskLifetime);
}

void append(Bytes& destination, const Bytes& source) {
    destination.insert(destination.end(), source.begin(), source.end());
}

void appendByte(Bytes& destination, std::uint8_t value) {
    destination.push_back(value);
}

std::uint16_t readBigEndian16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

void writeBigEndian16(Bytes& destination, std::uint16_t value) {
    destination.push_back(static_cast<std::uint8_t>(value >> 8U));
    destination.push_back(static_cast<std::uint8_t>(value));
}

Bytes zeroMic(const SakePacket& packet, std::uint8_t micType) {
    SakePacket copy = packet;
    for (auto& attribute : copy.attributes) {
        if (attribute.type == micType) {
            attribute.value.assign(kMicLength, 0);
        }
    }
    return copy.serialize();
}

Bytes makeCipherPadding(std::size_t alreadyEncodedLength) {
    if (alreadyEncodedLength % 16U == 0) {
        return {};
    }
    const std::size_t valueLength =
        (16U - ((alreadyEncodedLength + 2U) % 16U)) % 16U;
    Attribute padding{
        static_cast<std::uint8_t>(AttributeType::Padding), Bytes(valueLength, 0)};
    return serializeAttributes({padding});
}

}  // namespace

Bytes serializeAttributes(const std::vector<Attribute>& attributes) {
    Bytes output;
    for (const auto& attribute : attributes) {
        if (attribute.value.size() > 253U) {
            throw std::invalid_argument("SAKE attribute is too large");
        }
        output.push_back(attribute.type);
        output.push_back(static_cast<std::uint8_t>(attribute.value.size() + 2U));
        append(output, attribute.value);
    }
    return output;
}

AttributeParseResult parseAttributes(const Bytes& encoded) {
    AttributeParseResult result;
    std::set<std::uint8_t> seenKnown;
    std::size_t offset = 0;
    while (offset < encoded.size()) {
        if (encoded.size() - offset < 2U) {
            result.error = "truncated SAKE attribute header";
            return result;
        }
        const std::uint8_t type = encoded[offset];
        const std::uint8_t length = encoded[offset + 1U];
        if (length < 2U) {
            result.error = "SAKE attribute length is smaller than its header";
            return result;
        }
        if (encoded.size() - offset < length) {
            result.error = "truncated SAKE attribute value";
            return result;
        }
        if (type == 0 || (type < 128U && !isKnownMandatory(type))) {
            result.error = "unknown non-skippable SAKE attribute";
            return result;
        }
        if (isKnownMandatory(type) || isKnownSkippable(type)) {
            if (!seenKnown.insert(type).second) {
                result.error = "duplicate SAKE attribute";
                return result;
            }
        }

        Attribute attribute;
        attribute.type = type;
        attribute.value.assign(encoded.begin() + offset + 2,
                               encoded.begin() + offset + length);

        if (type == static_cast<std::uint8_t>(AttributeType::RandS) ||
            type == static_cast<std::uint8_t>(AttributeType::RandP)) {
            if (attribute.value.size() != kNonceLength) {
                result.error = "SAKE nonce attribute has an invalid length";
                return result;
            }
        }
        if (type == static_cast<std::uint8_t>(AttributeType::MicS) ||
            type == static_cast<std::uint8_t>(AttributeType::MicP)) {
            if (attribute.value.size() != kMicLength) {
                result.error = "SAKE MIC attribute has an invalid length";
                return result;
            }
        }
        if (type == static_cast<std::uint8_t>(AttributeType::AnyIdReq) ||
            type == static_cast<std::uint8_t>(AttributeType::PermIdReq)) {
            if (attribute.value.size() != 2U || attribute.value[0] != 0 ||
                attribute.value[1] != 0) {
                result.error = "SAKE identity request attribute is malformed";
                return result;
            }
        }
        if ((type == static_cast<std::uint8_t>(AttributeType::SpiS) ||
             type == static_cast<std::uint8_t>(AttributeType::SpiP)) &&
            attribute.value.empty()) {
            result.error = "SAKE SPI attribute is empty";
            return result;
        }
        if (type == static_cast<std::uint8_t>(AttributeType::Iv) &&
            attribute.value.size() != kAesBlockLength) {
            result.error = "SAKE IV attribute has an invalid length";
            return result;
        }
        if (type == static_cast<std::uint8_t>(AttributeType::EncryptedData) &&
            (attribute.value.empty() ||
             attribute.value.size() % kAesBlockLength != 0)) {
            result.error = "SAKE encrypted data is not a whole number of AES blocks";
            return result;
        }
        if (type == static_cast<std::uint8_t>(AttributeType::Padding)) {
            if (std::any_of(attribute.value.begin(), attribute.value.end(),
                            [](std::uint8_t byte) { return byte != 0; })) {
                result.error = "SAKE padding contains non-zero bytes";
                return result;
            }
        }

        result.attributes.push_back(std::move(attribute));
        offset += length;
    }
    result.ok = true;
    return result;
}

Bytes SakePacket::serialize() const {
    Bytes output;
    output.reserve(64U);
    output.push_back(static_cast<std::uint8_t>(code));
    output.push_back(identifier);
    writeBigEndian16(output, 0);
    output.push_back(kEapSakeType);
    output.push_back(version);
    output.push_back(sessionId);
    output.push_back(static_cast<std::uint8_t>(subtype));
    append(output, serializeAttributes(attributes));
    if (output.size() > 0xffffU) {
        throw std::invalid_argument("SAKE packet is too large for EAP Length");
    }
    const std::uint16_t totalLength =
        static_cast<std::uint16_t>(output.size());
    output[2] = static_cast<std::uint8_t>(totalLength >> 8U);
    output[3] = static_cast<std::uint8_t>(totalLength);
    return output;
}

Attribute* SakePacket::find(std::uint8_t type) {
    for (auto& attribute : attributes) {
        if (attribute.type == type) {
            return &attribute;
        }
    }
    return nullptr;
}

const Attribute* SakePacket::find(std::uint8_t type) const {
    for (const auto& attribute : attributes) {
        if (attribute.type == type) {
            return &attribute;
        }
    }
    return nullptr;
}

std::size_t SakePacket::count(std::uint8_t type) const {
    return static_cast<std::size_t>(
        std::count_if(attributes.begin(), attributes.end(),
                      [type](const Attribute& attribute) {
                          return attribute.type == type;
                      }));
}

ParseResult SakePacket::parse(const Bytes& packet) {
    ParseResult result;
    if (packet.size() < 8U) {
        result.error = "EAP-SAKE packet is shorter than its fixed header";
        return result;
    }
    const std::uint16_t declaredLength = readBigEndian16(packet.data() + 2);
    if (declaredLength != packet.size()) {
        result.error = "EAP Length does not match the supplied packet size";
        return result;
    }
    const std::uint8_t code = packet[0];
    if (code != static_cast<std::uint8_t>(EapCode::Request) &&
        code != static_cast<std::uint8_t>(EapCode::Response)) {
        result.error = "packet is not an EAP Request or Response";
        return result;
    }
    if (packet[4] != kEapSakeType) {
        result.error = "EAP Type is not EAP-SAKE";
        return result;
    }
    if (packet[5] != kSakeVersion) {
        result.error = "unsupported EAP-SAKE version";
        return result;
    }
    const std::uint8_t subtype = packet[7];
    if (subtype < static_cast<std::uint8_t>(SakeSubtype::Challenge) ||
        subtype > static_cast<std::uint8_t>(SakeSubtype::Identity)) {
        result.error = "unknown EAP-SAKE subtype";
        return result;
    }

    SakePacket decoded;
    decoded.code = static_cast<EapCode>(code);
    decoded.identifier = packet[1];
    decoded.version = packet[5];
    decoded.sessionId = packet[6];
    decoded.subtype = static_cast<SakeSubtype>(subtype);
    const Bytes encodedAttributes(packet.begin() + 8, packet.end());
    auto attributes = parseAttributes(encodedAttributes);
    if (!attributes.ok) {
        result.error = attributes.error;
        return result;
    }
    decoded.attributes = std::move(attributes.attributes);
    result.ok = true;
    result.packet = std::move(decoded);
    return result;
}

Bytes eapSakeKdf(const Bytes& key, const std::string& label,
                 const Bytes& message, std::size_t outputLength,
                 HashAlgorithm algorithm) {
    if (key.empty()) {
        throw std::invalid_argument("EAP-SAKE KDF key must not be empty");
    }
    const std::size_t digestLength =
        algorithm == HashAlgorithm::Sha256 ? 32U : 20U;
    Bytes output;
    output.reserve(outputLength);
    std::uint8_t counter = 0;
    while (output.size() < outputLength) {
        Bytes input(label.begin(), label.end());
        input.push_back(0);
        append(input, message);
        input.push_back(counter);
        const Bytes digest =
            algorithm == HashAlgorithm::Sha256 ? hmacSha256(key, input)
                                               : hmacSha1(key, input);
        const std::size_t remaining = outputLength - output.size();
        const std::size_t take = std::min(remaining, digestLength);
        output.insert(output.end(), digest.begin(), digest.begin() + take);
        ++counter;
    }
    return output;
}

SakeKeys deriveSakeKeys(const Bytes& rootSecretA, const Bytes& rootSecretB,
                        const Bytes& randS, const Bytes& randP,
                        HashAlgorithm algorithm) {
    if (rootSecretA.size() != 16U || rootSecretB.size() != 16U) {
        throw std::invalid_argument(
            "both EAP-SAKE root secrets must be exactly 16 bytes");
    }
    if (randS.size() != kNonceLength || randP.size() != kNonceLength) {
        throw std::invalid_argument(
            "both EAP-SAKE nonces must be exactly 16 bytes");
    }

    Bytes noncesPeerFirst = randP;
    append(noncesPeerFirst, randS);
    Bytes noncesServerFirst = randS;
    append(noncesServerFirst, randP);

    SakeKeys keys;
    keys.smsA = eapSakeKdf(rootSecretA, "SAKE Master Secret A",
                           noncesPeerFirst, 16U, algorithm);
    const Bytes tek = eapSakeKdf(keys.smsA, "Transient EAP Key",
                                 noncesServerFirst, 32U, algorithm);
    keys.tekAuth.assign(tek.begin(), tek.begin() + 16);
    keys.tekCipher.assign(tek.begin() + 16, tek.end());

    keys.smsB = eapSakeKdf(rootSecretB, "SAKE Master Secret B",
                           noncesPeerFirst, 16U, algorithm);
    const Bytes sessionKeyBlock =
        eapSakeKdf(keys.smsB, "Master Session Key", noncesServerFirst, 128U,
                   algorithm);
    keys.msk.assign(sessionKeyBlock.begin(), sessionKeyBlock.begin() + 64);
    keys.emsk.assign(sessionKeyBlock.begin() + 64, sessionKeyBlock.end());
    return keys;
}

Bytes computeSakeMic(const Bytes& tekAuth, HashAlgorithm algorithm,
                     const Bytes& randS, const Bytes& randP,
                     const Bytes& serverId, const Bytes& peerId, bool peer,
                     const SakePacket& packet) {
    if (tekAuth.size() != 16U) {
        throw std::invalid_argument("TEK-Auth must be exactly 16 bytes");
    }

    Bytes message;
    if (peer) {
        append(message, randS);
        append(message, randP);
    } else {
        append(message, randP);
        append(message, randS);
    }
    if (peer) {
        append(message, peerId);
        appendByte(message, 0);
        append(message, serverId);
        appendByte(message, 0);
    } else {
        append(message, serverId);
        appendByte(message, 0);
        append(message, peerId);
        appendByte(message, 0);
    }
    append(message,
           zeroMic(packet, static_cast<std::uint8_t>(
                              peer ? AttributeType::MicP : AttributeType::MicS)));
    return eapSakeKdf(tekAuth, peer ? "Peer MIC" : "Server MIC", message,
                      kMicLength, algorithm);
}

SealedAttributes sealAttributes(const SakeKeys& keys,
                               const std::vector<Attribute>& attributes,
                               const Bytes& iv, HashAlgorithm algorithm) {
    (void)algorithm;
    if (keys.tekCipher.size() != 16U) {
        throw std::invalid_argument("TEK-Cipher must be exactly 16 bytes");
    }
    Bytes plaintext = serializeAttributes(attributes);
    const Bytes padding = makeCipherPadding(plaintext.size());
    append(plaintext, padding);
    if (iv.size() != kAesBlockLength) {
        throw std::invalid_argument("AT_IV must be exactly 16 bytes");
    }
    SealedAttributes sealed;
    sealed.iv = iv;
    sealed.ciphertext = aes128CbcEncrypt(keys.tekCipher, iv, plaintext);
    return sealed;
}

OpenAttributesResult openAttributes(const SakeKeys& keys, const Bytes& iv,
                                    const Bytes& ciphertext,
                                    HashAlgorithm algorithm) {
    (void)algorithm;
    OpenAttributesResult result;
    if (keys.tekCipher.size() != 16U) {
        result.error = "TEK-Cipher must be exactly 16 bytes";
        return result;
    }
    if (iv.size() != kAesBlockLength) {
        result.error = "AT_IV must be exactly 16 bytes";
        return result;
    }
    if (ciphertext.empty() || ciphertext.size() % kAesBlockLength != 0) {
        result.error = "AT_ENCR_DATA must contain whole AES blocks";
        return result;
    }
    const Bytes plaintext =
        aes128CbcDecrypt(keys.tekCipher, iv, ciphertext);
    auto decoded = parseAttributes(plaintext);
    if (!decoded.ok) {
        result.error = decoded.error;
        return result;
    }
    for (std::size_t index = 0; index < decoded.attributes.size(); ++index) {
        if (decoded.attributes[index].type ==
                static_cast<std::uint8_t>(AttributeType::Padding) &&
            index + 1U != decoded.attributes.size()) {
            result.error = "AT_PADDING must be the last encrypted attribute";
            return result;
        }
    }
    result.ok = true;
    result.attributes = std::move(decoded.attributes);
    return result;
}

bool TemporaryIdentityStore::issue(const Bytes& identity) {
    if (identity.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key(identity.begin(), identity.end());
    if (entries_.find(key) != entries_.end()) {
        return false;
    }
    entries_.emplace(key, EntryState::Issued);
    return true;
}

TemporaryIdentityStore::ConsumeResult TemporaryIdentityStore::consumeOnce(
    const Bytes& identity) {
    if (identity.empty()) {
        return ConsumeResult::Unknown;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key(identity.begin(), identity.end());
    auto entry = entries_.find(key);
    if (entry == entries_.end()) {
        return ConsumeResult::Unknown;
    }
    if (entry->second == EntryState::Consumed) {
        return ConsumeResult::AlreadyConsumed;
    }
    entry->second = EntryState::Consumed;
    return ConsumeResult::Accepted;
}

bool TemporaryIdentityStore::isKnown(const Bytes& identity) const {
    if (identity.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key(identity.begin(), identity.end());
    return entries_.find(key) != entries_.end();
}

}  // namespace sake
