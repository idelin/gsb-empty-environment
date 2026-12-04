#pragma once

#include <cstdint>

namespace teap {

constexpr std::uint8_t EAP_CODE_REQUEST = 1;
constexpr std::uint8_t EAP_CODE_RESPONSE = 2;
constexpr std::uint8_t EAP_CODE_SUCCESS = 3;
constexpr std::uint8_t EAP_CODE_FAILURE = 4;

constexpr std::uint8_t EAP_TYPE_TEAP = 55;
constexpr std::uint8_t TEAP_VERSION_1 = 1;

constexpr std::uint8_t TEAP_FLAG_LENGTH_INCLUDED = 0x80;
constexpr std::uint8_t TEAP_FLAG_MORE_FRAGMENTS = 0x40;
constexpr std::uint8_t TEAP_FLAG_START = 0x20;
constexpr std::uint8_t TEAP_FLAG_KNOWN_MASK = 0xE0;

constexpr std::uint16_t TLV_MANDATORY_BIT = 0x8000;
constexpr std::uint16_t TLV_RESERVED_BIT = 0x4000;
constexpr std::uint16_t TLV_TYPE_MASK = 0x3FFF;

constexpr std::size_t CRYPTO_BINDING_NONCE_LENGTH = 32;
constexpr std::size_t COMPOUND_MAC_LENGTH = 20;
constexpr std::size_t CRYPTO_BINDING_VALUE_LENGTH =
    4 + CRYPTO_BINDING_NONCE_LENGTH + 2 * COMPOUND_MAC_LENGTH;

enum class TlvType : std::uint16_t {
    AuthorityId = 1,
    IdentityType = 2,
    Result = 3,
    Nak = 4,
    Error = 5,
    ChannelBinding = 6,
    VendorSpecific = 7,
    RequestAction = 8,
    EapPayload = 9,
    IntermediateResult = 10,
    PacDeprecated = 11,
    CryptoBinding = 12,
    BasicPasswordAuthRequest = 13,
    BasicPasswordAuthResponse = 14,
    Pkcs7 = 15,
    Pkcs10 = 16,
    TrustedServerRoot = 17,
    CsrAttributes = 18,
    IdentityHint = 19
};

enum class ResultStatus : std::uint16_t {
    Success = 1,
    Failure = 2
};

enum class IdentityTypeValue : std::uint16_t {
    User = 1,
    Machine = 2
};

enum class BindingSubType : std::uint8_t {
    Request = 0,
    Response = 1
};

enum class BindingLevel : std::uint8_t {
    ZeroMsk = 0,
    Emsk = 1,
    Msk = 2,
    EmskAndMsk = 3
};

enum class BindingRequirement : std::uint8_t {
    Any = 0,
    Emsk = 1,
    Msk = 2,
    EmskAndMsk = 3
};

constexpr bool binding_requirement_allows(BindingRequirement required,
                                         BindingLevel actual) noexcept {
    const std::uint8_t required_mask = static_cast<std::uint8_t>(required);
    const std::uint8_t actual_mask = static_cast<std::uint8_t>(actual);
    if (required == BindingRequirement::Any) {
        return true;
    }
    return (static_cast<unsigned>(actual_mask) & static_cast<unsigned>(required_mask)) ==
           static_cast<unsigned>(required_mask);
}

} // namespace teap
