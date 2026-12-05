#pragma once

#include "rplsec/error.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rplsec {

static constexpr std::uint8_t kIcmpv6RplType = 155;
static constexpr std::uint16_t kInfiniteRank = 0xFFFF;

using SourceId = std::array<std::uint8_t, 8>;
using DodagId = std::array<std::uint8_t, 16>;
using CcNonce = std::array<std::uint8_t, 16>;
using CcmNonce = std::array<std::uint8_t, 13>;

enum class ControlCode : std::uint8_t {
    Dis = 0x00,
    Dio = 0x01,
    Dao = 0x02,
    DaoAck = 0x03,
    SecureDis = 0x80,
    SecureDio = 0x81,
    SecureDao = 0x82,
    SecureDaoAck = 0x83,
    ConsistencyCheck = 0x8A
};

enum class SecurityAlgorithm : std::uint8_t {
    Aes128Ccm = 0
};

enum class KeyIdMode : std::uint8_t {
    GroupKeyIndex = 0,
    PerPairKey = 1,
    GroupKeySource4 = 2,
    GroupKeySource8 = 3
};

enum class SecurityLevel : std::uint8_t {
    Mac32 = 0,
    EncMac32 = 1,
    Mac64 = 2,
    EncMac64 = 3
};

enum class OptionType : std::uint8_t {
    Pad1 = 0,
    PadN = 1,
    DodagConfiguration = 4,
    RplTarget = 5,
    TransitInformation = 6,
    PrefixInformation = 8
};

inline bool isSecureControlCode(ControlCode code) noexcept {
    return static_cast<std::uint8_t>(code) >= 0x80;
}

inline bool isKnownControlCode(ControlCode code) noexcept {
    switch (code) {
    case ControlCode::Dis:
    case ControlCode::Dio:
    case ControlCode::Dao:
    case ControlCode::DaoAck:
    case ControlCode::SecureDis:
    case ControlCode::SecureDio:
    case ControlCode::SecureDao:
    case ControlCode::SecureDaoAck:
    case ControlCode::ConsistencyCheck:
        return true;
    }
    return false;
}

inline std::size_t keySourceLength(KeyIdMode kim) noexcept {
    switch (kim) {
    case KeyIdMode::GroupKeyIndex:
    case KeyIdMode::PerPairKey:
        return 0;
    case KeyIdMode::GroupKeySource4:
        return 4;
    case KeyIdMode::GroupKeySource8:
        return 8;
    }
    return 0;
}

inline bool keyIndexPresent(KeyIdMode kim) noexcept {
    return kim != KeyIdMode::PerPairKey;
}

inline std::size_t micLength(SecurityLevel level) noexcept {
    switch (level) {
    case SecurityLevel::Mac32:
    case SecurityLevel::EncMac32:
        return 4;
    case SecurityLevel::Mac64:
    case SecurityLevel::EncMac64:
        return 8;
    }
    return 0;
}

inline bool isConfidential(SecurityLevel level) noexcept {
    return level == SecurityLevel::EncMac32 ||
           level == SecurityLevel::EncMac64;
}

inline bool isValidSecurityLevel(std::uint8_t level) noexcept {
    return level <= static_cast<std::uint8_t>(SecurityLevel::EncMac64);
}

inline std::size_t securitySectionLength(KeyIdMode kim) noexcept {
    return 6U + keySourceLength(kim) + (keyIndexPresent(kim) ? 1U : 0U);
}

struct SecuritySection {
    bool counterIsTime = false;
    SecurityAlgorithm algorithm = SecurityAlgorithm::Aes128Ccm;
    KeyIdMode kim = KeyIdMode::GroupKeyIndex;
    SecurityLevel level = SecurityLevel::EncMac64;
    std::uint8_t flags = 0;
    std::uint32_t counter = 0;
    std::array<std::uint8_t, 8> keySource{};
    std::uint8_t keyIndex = 0;
};

struct RplOption {
    std::uint8_t type = 0;
    std::vector<std::uint8_t> value;
};

struct DisObject {
    std::uint8_t flags = 0;
};

struct DioObject {
    std::uint8_t instanceId = 0;
    std::uint8_t versionNumber = 240;
    std::uint16_t rank = 256;
    bool grounded = false;
    std::uint8_t mop = 0;
    std::uint8_t prf = 0;
    std::uint8_t dtsn = 0;
    std::uint8_t flags = 0;
    std::uint8_t reserved = 0;
    DodagId dodagId{};
    std::vector<RplOption> options;
};

struct DaoObject {
    std::uint8_t instanceId = 0;
    bool daoAckRequested = false;
    bool dodagIdPresent = false;
    std::uint8_t flags = 0;
    std::uint8_t reserved = 0;
    std::uint8_t daoSequence = 0;
    DodagId dodagId{};
    std::vector<RplOption> options;
};

struct DaoAckObject {
    std::uint8_t instanceId = 0;
    bool dodagIdPresent = false;
    std::uint8_t flags = 0;
    std::uint8_t reserved = 0;
    std::uint8_t daoSequence = 0;
    std::uint8_t status = 0;
    DodagId dodagId{};
    std::vector<RplOption> options;
};

struct CcObject {
    bool response = false;
    CcNonce nonce{};
};

struct RplControlMessage {
    ControlCode code = ControlCode::SecureDio;
    std::uint16_t icmpChecksum = 0;
    SecuritySection security;
    DisObject dis;
    DioObject dio;
    DaoObject dao;
    DaoAckObject daoAck;
    CcObject cc;
};

bool encodeControlBody(const RplControlMessage& message,
                       std::vector<std::uint8_t>& body, ErrorCode& error);

bool decodeControlBody(ControlCode code, const std::uint8_t* data,
                       std::size_t length, RplControlMessage& message,
                       ErrorCode& error);

bool parseRplOptions(const std::uint8_t* data, std::size_t length,
                     std::size_t& offset, std::vector<RplOption>& options,
                     ErrorCode& error);

bool encodeRplOptions(const std::vector<RplOption>& options,
                      std::vector<std::uint8_t>& output, ErrorCode& error);

CcmNonce makeCcmNonce(const SourceId& sourceId, std::uint32_t counter,
                      KeyIdMode kim, SecurityLevel level) noexcept;

enum class LollipopOrder : std::uint8_t {
    Older,
    Same,
    Newer,
    Invalid
};

LollipopOrder compareLollipop(std::uint8_t candidate,
                              std::uint8_t current) noexcept;

bool decodeUnsecureControl(const std::uint8_t* data, std::size_t length,
                           RplControlMessage& message, ErrorCode& error);

} // namespace rplsec
