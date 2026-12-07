#include "eap_ikev2/ike.hpp"

namespace eap_ikev2 {

namespace {

void requireSize(std::size_t actual, std::size_t required, const char* what) {
    if (actual < required) throw EngineError(ErrorCode::TruncatedFrame, std::string("truncated ") + what);
}

} // namespace

IkeMessage parseIkeMessage(const Bytes& raw) {
    requireSize(raw.size(), IKE_HEADER_LENGTH, "IKE header");
    IkeMessage message;
    message.raw = raw;
    const std::uint8_t* p = raw.data();
    message.header.initiatorSpi = 0;
    for (int i = 0; i < 8; ++i) {
        message.header.initiatorSpi = (message.header.initiatorSpi << 8) | p[i];
        message.header.responderSpi = (message.header.responderSpi << 8) | p[8 + i];
    }
    message.header.nextPayload = p[16];
    message.header.version = p[17];
    message.header.exchangeType = p[18];
    message.header.flags = p[19];
    message.header.messageId = loadBe32(p + 20);
    message.header.length = loadBe32(p + 24);

    if (message.header.length != raw.size()) {
        throw EngineError(ErrorCode::InvalidIkeHeader, "IKE Message Length does not match frame size");
    }
    if (message.header.version != IKE_VERSION) {
        throw EngineError(ErrorCode::InvalidIkeHeader, "unsupported IKE version");
    }
    if (message.header.exchangeType != IKE_EXCHANGE_SA_INIT &&
        message.header.exchangeType != IKE_EXCHANGE_AUTH &&
        message.header.exchangeType != IKE_EXCHANGE_INFORMATIONAL) {
        throw EngineError(ErrorCode::InvalidIkeHeader, "unsupported IKE exchange type");
    }

    std::size_t offset = IKE_HEADER_LENGTH;
    std::uint8_t nextType = message.header.nextPayload;
    while (nextType != IKE_PAYLOAD_NONE) {
        if (offset + 4 > raw.size()) {
            throw EngineError(ErrorCode::TruncatedFrame, "truncated IKE payload header");
        }
        std::uint8_t payloadNext = raw[offset];
        std::uint8_t criticalByte = raw[offset + 1];
        std::uint16_t payloadLength = loadBe16(raw.data() + offset + 2);
        if (payloadLength < 4 || offset + payloadLength > raw.size()) {
            throw EngineError(ErrorCode::InvalidIkeHeader, "IKE payload length is out of bounds");
        }

        IkePayload payload;
        payload.type = nextType;
        payload.nextPayload = payloadNext;
        payload.critical = (criticalByte & 0x80) != 0;
        payload.body.assign(raw.begin() + offset + 4, raw.begin() + offset + payloadLength);
        message.payloads.push_back(std::move(payload));

        offset += payloadLength;
        if (nextType == IKE_PAYLOAD_ENCRYPTED) break;
        nextType = payloadNext;
    }

    if (offset != raw.size()) {
        throw EngineError(ErrorCode::InvalidIkeHeader, "IKE payload chain leaves trailing octets");
    }
    return message;
}

const IkePayload* findIkePayload(const IkeMessage& message, std::uint8_t type) {
    for (const IkePayload& payload : message.payloads) {
        if (payload.type == type) return &payload;
    }
    return nullptr;
}

std::vector<IkePayload> parseIkePayloadChain(const Bytes& data, std::uint8_t firstPayloadType) {
    std::vector<IkePayload> payloads;
    std::size_t offset = 0;
    std::uint8_t nextType = firstPayloadType;
    while (nextType != IKE_PAYLOAD_NONE) {
        if (offset + 4 > data.size()) {
            throw EngineError(ErrorCode::TruncatedFrame, "truncated inner IKE payload header");
        }
        std::uint8_t payloadNext = data[offset];
        std::uint8_t criticalByte = data[offset + 1];
        std::uint16_t payloadLength = loadBe16(data.data() + offset + 2);
        if (payloadLength < 4 || offset + payloadLength > data.size()) {
            throw EngineError(ErrorCode::InvalidIkeHeader, "inner IKE payload length is out of bounds");
        }
        IkePayload payload;
        payload.type = nextType;
        payload.nextPayload = payloadNext;
        payload.critical = (criticalByte & 0x80) != 0;
        payload.body.assign(data.begin() + offset + 4, data.begin() + offset + payloadLength);
        payloads.push_back(std::move(payload));
        offset += payloadLength;
        nextType = payloadNext;
    }
    if (offset != data.size()) {
        throw EngineError(ErrorCode::InvalidIkeHeader, "inner IKE payload chain leaves trailing octets");
    }
    return payloads;
}

Bytes encodeIkePayloadHeader(std::uint8_t type, std::uint16_t payloadLength,
                            std::uint8_t nextPayload, bool critical) {
    Writer header(4);
    header.writeU8(nextPayload);
    header.writeU8(critical ? 0x80 : 0x00);
    header.writeBe16(payloadLength);
    (void)type;
    return header.take();
}

Bytes encodeIkePayload(std::uint8_t type, const Bytes& body, std::uint8_t nextPayload, bool critical) {
    Bytes payload = encodeIkePayloadHeader(type, static_cast<std::uint16_t>(4 + body.size()),
                                          nextPayload, critical);
    payload.insert(payload.end(), body.begin(), body.end());
    return payload;
}

Bytes buildIkePayloadChain(const std::vector<std::pair<std::uint8_t, Bytes>>& payloads) {
    Bytes chain;
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        std::uint8_t next = (i + 1 < payloads.size()) ? payloads[i + 1].first : IKE_PAYLOAD_NONE;
        Bytes payload = encodeIkePayload(payloads[i].first, payloads[i].second, next);
        chain.insert(chain.end(), payload.begin(), payload.end());
    }
    return chain;
}

Bytes buildIkeSaBody() {
    Writer proposal;
    proposal.writeU8(0);                 // Last substructure: last proposal
    proposal.writeU8(0);                 // Reserved
    proposal.writeBe16(0);               // Proposal length patched later
    proposal.writeU8(1);                 // Proposal number
    proposal.writeU8(1);                 // Protocol ID: IKE
    proposal.writeU8(0);                 // SPI size
    proposal.writeU8(4);                 // Number of transforms

    auto writeTransform = [&](std::uint8_t type, std::uint16_t id, std::uint16_t keyLength) {
        std::size_t transformStart = proposal.size();
        proposal.writeU8(0);             // Last substructure
        proposal.writeU8(0);             // Reserved
        proposal.writeBe16(0);           // Transform length patched later
        proposal.writeU8(type);
        proposal.writeBe16(id);
        proposal.writeU8(0);             // Reserved
        if (keyLength != 0) {
            proposal.writeBe16(IKE_ATTRIBUTE_KEY_LENGTH);
            proposal.writeBe16(2);
            proposal.writeBe16(keyLength);
        }
        std::uint16_t transformLength = static_cast<std::uint16_t>(proposal.size() - transformStart);
        storeBe16(const_cast<std::uint8_t*>(proposal.bytes().data()) + transformStart + 2, transformLength);
    };

    writeTransform(1, IKE_TRANSFORM_ENCR_AES_CBC, 256);
    writeTransform(2, IKE_TRANSFORM_PRF_HMAC_SHA256, 0);
    writeTransform(3, IKE_TRANSFORM_INTEG_HMAC_SHA256_128, 0);
    writeTransform(4, IKE_TRANSFORM_DH_CURVE25519, 0);

    std::uint16_t proposalLength = static_cast<std::uint16_t>(proposal.size());
    storeBe16(const_cast<std::uint8_t*>(proposal.bytes().data()) + 2, proposalLength);
    return proposal.take();
}

SaSuite parseIkeSaBody(const Bytes& body) {
    Reader reader(body);
    SaSuite suite;
    bool sawEncryption = false, sawPrf = false, sawIntegrity = false, sawDh = false;

    while (!reader.eof()) {
        std::size_t proposalStart = reader.position();
        std::uint8_t lastProposal = reader.readU8();
        reader.readU8();
        std::uint16_t proposalLength = reader.readBe16();
        if (proposalLength < 8 || proposalLength > reader.remaining() + 4) {
            throw EngineError(ErrorCode::UnsupportedSaProfile, "invalid IKE proposal length");
        }
        std::size_t proposalEnd = proposalStart + proposalLength;
        reader.readU8(); // proposal number
        std::uint8_t protocolId = reader.readU8();
        std::uint8_t spiSize = reader.readU8();
        std::uint8_t transformCount = reader.readU8();
        reader.skip(spiSize);
        if (protocolId != 1) throw EngineError(ErrorCode::UnsupportedSaProfile, "only IKE protocol proposals are supported");

        for (std::uint8_t transformIndex = 0; transformIndex < transformCount; ++transformIndex) {
            std::size_t transformStart = reader.position();
            reader.readU8(); // last substructure
            reader.readU8(); // reserved
            std::uint16_t transformLength = reader.readBe16();
            if (transformLength < 8 || transformStart + transformLength > proposalEnd) {
                throw EngineError(ErrorCode::UnsupportedSaProfile, "invalid IKE transform length");
            }
            std::uint8_t transformType = reader.readU8();
            std::uint16_t transformId = reader.readBe16();
            reader.readU8(); // reserved
            std::size_t transformEnd = transformStart + transformLength;
            std::uint16_t keyLength = 0;
            while (reader.position() < transformEnd) {
                std::uint16_t attributeType = reader.readBe16();
                std::uint16_t attributeLength = reader.readBe16();
                if (reader.position() + attributeLength > transformEnd) {
                    throw EngineError(ErrorCode::UnsupportedSaProfile, "IKE transform attribute exceeds transform");
                }
                Bytes attributeValue = reader.readBytes(attributeLength);
                if ((attributeType & 0x7fff) == IKE_ATTRIBUTE_KEY_LENGTH && attributeLength == 2) {
                    keyLength = loadBe16(attributeValue.data());
                }
            }
            if (reader.position() != transformEnd) {
                reader.skip(transformEnd - reader.position());
            }

            switch (transformType) {
            case 1:
                suite.encryption = transformId;
                suite.encryptionKeyLength = keyLength;
                sawEncryption = true;
                break;
            case 2:
                suite.prf = transformId;
                sawPrf = true;
                break;
            case 3:
                suite.integrity = transformId;
                sawIntegrity = true;
                break;
            case 4:
                suite.dh = transformId;
                sawDh = true;
                break;
            default:
                break;
            }
        }

        if (reader.position() < proposalEnd) reader.skip(proposalEnd - reader.position());
        if (lastProposal == 0) break;
    }

    if (!sawEncryption || !sawPrf || !sawIntegrity || !sawDh) {
        throw EngineError(ErrorCode::UnsupportedSaProfile, "SA proposal missing required transforms");
    }
    validateSupportedSa(suite);
    return suite;
}

void validateSupportedSa(const SaSuite& suite) {
    if (suite.encryption != IKE_TRANSFORM_ENCR_AES_CBC || suite.encryptionKeyLength != 256 ||
        suite.prf != IKE_TRANSFORM_PRF_HMAC_SHA256 ||
        suite.integrity != IKE_TRANSFORM_INTEG_HMAC_SHA256_128 ||
        suite.dh != IKE_TRANSFORM_DH_CURVE25519) {
        throw EngineError(ErrorCode::UnsupportedSaProfile,
                          "engine supports only AES-CBC-256, HMAC-SHA256 PRF, HMAC-SHA256-128, Curve25519");
    }
}

Bytes buildIdentityPayloadBody(std::uint8_t idType, const Bytes& identity) {
    Writer body;
    body.writeU8(idType);
    body.writeZero(3);
    body.writeBytes(identity);
    return body.take();
}

Bytes buildAuthPayloadBody(std::uint8_t authMethod, const Bytes& authData) {
    Writer body;
    body.writeU8(authMethod);
    body.writeZero(3);
    body.writeBytes(authData);
    return body.take();
}

Bytes buildProtectedResultBody(const ProtectedResult& result) {
    if (result.sessionId.size() != 32 || result.nonce.size() != 16 || result.mac.size() != 32) {
        throw EngineError(ErrorCode::ConfigurationError, "Protected Result fields have fixed lengths");
    }
    Writer body(86);
    body.writeU8(result.version);
    body.writeU8(result.result);
    body.writeBe32(result.sequence);
    body.writeBytes(result.sessionId);
    body.writeBytes(result.nonce);
    body.writeBytes(result.mac);
    return body.take();
}

ProtectedResult parseProtectedResultBody(const Bytes& body) {
    if (body.size() != 86) throw EngineError(ErrorCode::InvalidIkeHeader, "invalid Protected Result payload length");
    Reader reader(body);
    ProtectedResult result;
    result.version = reader.readU8();
    result.result = reader.readU8();
    result.sequence = reader.readBe32();
    result.sessionId = reader.readBytes(32);
    result.nonce = reader.readBytes(16);
    result.mac = reader.readBytes(32);
    if (result.version != 1) throw EngineError(ErrorCode::InvalidIkeHeader, "unsupported Protected Result version");
    return result;
}

IkeMessageBuilder::IkeMessageBuilder(std::uint64_t initiatorSpi, std::uint64_t responderSpi,
                                     std::uint8_t exchangeType, std::uint8_t flags, std::uint32_t messageId) {
    header_.initiatorSpi = initiatorSpi;
    header_.responderSpi = responderSpi;
    header_.version = IKE_VERSION;
    header_.exchangeType = exchangeType;
    header_.flags = flags;
    header_.messageId = messageId;
}

void IkeMessageBuilder::addPayload(std::uint8_t type, Bytes body, bool critical,
                                  std::optional<std::uint8_t> nextPayloadOverride) {
    IkePayload payload;
    payload.type = type;
    payload.body = std::move(body);
    payload.critical = critical;
    payload.nextPayload = nextPayloadOverride.value_or(0);
    payload.nextPayloadOverride = nextPayloadOverride;
    payloads_.push_back(std::move(payload));
}

Bytes IkeMessageBuilder::build() {
    if (payloads_.empty()) throw EngineError(ErrorCode::ConfigurationError, "IKE message requires payloads");

    for (std::size_t i = 0; i < payloads_.size(); ++i) {
        if (payloads_[i].nextPayloadOverride.has_value()) {
            payloads_[i].nextPayload = *payloads_[i].nextPayloadOverride;
        } else {
            payloads_[i].nextPayload = (i + 1 < payloads_.size()) ? payloads_[i + 1].type : IKE_PAYLOAD_NONE;
        }
    }

    std::size_t payloadBytes = 0;
    for (const IkePayload& payload : payloads_) payloadBytes += 4 + payload.body.size();
    header_.nextPayload = payloads_.front().type;
    header_.length = static_cast<std::uint32_t>(IKE_HEADER_LENGTH + payloadBytes);

    Writer writer(header_.length);
    for (int i = 7; i >= 0; --i) writer.writeU8(static_cast<std::uint8_t>((header_.initiatorSpi >> (8 * i)) & 0xff));
    for (int i = 7; i >= 0; --i) writer.writeU8(static_cast<std::uint8_t>((header_.responderSpi >> (8 * i)) & 0xff));
    writer.writeU8(header_.nextPayload);
    writer.writeU8(header_.version);
    writer.writeU8(header_.exchangeType);
    writer.writeU8(header_.flags);
    writer.writeBe32(header_.messageId);
    writer.writeBe32(header_.length);

    for (std::size_t i = 0; i < payloads_.size(); ++i) {
        const IkePayload& payload = payloads_[i];
        std::uint8_t nextType = payload.nextPayload;
        writer.writeU8(nextType);
        writer.writeU8(payload.critical ? 0x80 : 0x00);
        writer.writeBe16(static_cast<std::uint16_t>(4 + payload.body.size()));
        writer.writeBytes(payload.body);
    }
    return writer.take();
}

} // namespace eap_ikev2
