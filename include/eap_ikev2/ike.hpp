#pragma once

#include "eap_ikev2/common.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace eap_ikev2 {

constexpr std::uint8_t IKE_VERSION = 0x20;
constexpr std::uint8_t IKE_EXCHANGE_SA_INIT = 34;
constexpr std::uint8_t IKE_EXCHANGE_AUTH = 35;
constexpr std::uint8_t IKE_EXCHANGE_INFORMATIONAL = 36;

constexpr std::uint8_t IKE_HEADER_FLAG_INITIATOR = 0x08;
constexpr std::uint8_t IKE_HEADER_FLAG_RESPONSE = 0x20;

constexpr std::uint8_t IKE_PAYLOAD_NONE = 0;
constexpr std::uint8_t IKE_PAYLOAD_SA = 1;
constexpr std::uint8_t IKE_PAYLOAD_KE = 2;
constexpr std::uint8_t IKE_PAYLOAD_IDI = 3;
constexpr std::uint8_t IKE_PAYLOAD_IDR = 4;
constexpr std::uint8_t IKE_PAYLOAD_AUTH = 8;
constexpr std::uint8_t IKE_PAYLOAD_NONCE = 9;
constexpr std::uint8_t IKE_PAYLOAD_NOTIFY = 11;
constexpr std::uint8_t IKE_PAYLOAD_ENCRYPTED = 46;
constexpr std::uint8_t IKE_PAYLOAD_PROTECTED_RESULT = 0xf0;

constexpr std::uint8_t IKE_AUTH_METHOD_PSK = 1;
constexpr std::uint8_t IKE_ID_TYPE_KEY_ID = 9;

constexpr std::uint16_t IKE_TRANSFORM_ENCR_AES_CBC = 12;
constexpr std::uint16_t IKE_TRANSFORM_PRF_HMAC_SHA256 = 4;
constexpr std::uint16_t IKE_TRANSFORM_INTEG_HMAC_SHA256_128 = 5;
constexpr std::uint16_t IKE_TRANSFORM_DH_CURVE25519 = 31;
constexpr std::uint16_t IKE_ATTRIBUTE_KEY_LENGTH = 1;

constexpr std::size_t IKE_HEADER_LENGTH = 28;
constexpr std::size_t IKE_NONCE_LENGTH = 32;

struct IkeHeader {
    std::uint64_t initiatorSpi = 0;
    std::uint64_t responderSpi = 0;
    std::uint8_t nextPayload = 0;
    std::uint8_t version = IKE_VERSION;
    std::uint8_t exchangeType = 0;
    std::uint8_t flags = 0;
    std::uint32_t messageId = 0;
    std::uint32_t length = 0;
};

struct IkePayload {
    std::uint8_t type = 0;
    std::uint8_t nextPayload = 0;
    bool critical = false;
    Bytes body;
    std::optional<std::uint8_t> nextPayloadOverride;
};

struct IkeMessage {
    IkeHeader header;
    std::vector<IkePayload> payloads;
    Bytes raw;
};

struct SaSuite {
    std::uint16_t encryption = IKE_TRANSFORM_ENCR_AES_CBC;
    std::uint16_t prf = IKE_TRANSFORM_PRF_HMAC_SHA256;
    std::uint16_t integrity = IKE_TRANSFORM_INTEG_HMAC_SHA256_128;
    std::uint16_t dh = IKE_TRANSFORM_DH_CURVE25519;
    std::uint16_t encryptionKeyLength = 256;
};

IkeMessage parseIkeMessage(const Bytes& raw);
const IkePayload* findIkePayload(const IkeMessage& message, std::uint8_t type);
std::vector<IkePayload> parseIkePayloadChain(const Bytes& data, std::uint8_t firstPayloadType);
Bytes encodeIkePayloadHeader(std::uint8_t type, std::uint16_t payloadLength,
                             std::uint8_t nextPayload, bool critical = false);
Bytes encodeIkePayload(std::uint8_t type, const Bytes& body, std::uint8_t nextPayload,
                       bool critical = false);
Bytes buildIkePayloadChain(const std::vector<std::pair<std::uint8_t, Bytes>>& payloads);

Bytes buildIkeSaBody();
SaSuite parseIkeSaBody(const Bytes& body);
void validateSupportedSa(const SaSuite& suite);

Bytes buildIdentityPayloadBody(std::uint8_t idType, const Bytes& identity);
Bytes buildAuthPayloadBody(std::uint8_t authMethod, const Bytes& authData);

struct ProtectedResult {
    std::uint8_t version = 1;
    std::uint8_t result = 1;
    std::uint32_t sequence = 1;
    Bytes sessionId;
    Bytes nonce;
    Bytes mac;
};

Bytes buildProtectedResultBody(const ProtectedResult& result);
ProtectedResult parseProtectedResultBody(const Bytes& body);

class IkeMessageBuilder {
public:
    IkeMessageBuilder(std::uint64_t initiatorSpi, std::uint64_t responderSpi,
                     std::uint8_t exchangeType, std::uint8_t flags, std::uint32_t messageId);

    void addPayload(std::uint8_t type, Bytes body, bool critical = false,
                    std::optional<std::uint8_t> nextPayloadOverride = std::nullopt);

    Bytes build();

private:
    IkeHeader header_;
    std::vector<IkePayload> payloads_;
};

} // namespace eap_ikev2
