#pragma once

#include "av2/common.hpp"

#include <cstdint>

namespace av2 {

inline constexpr std::uint8_t kMmvAv2 = 0x02U;
inline constexpr std::uint16_t kMmtSetKeyRequest = 0x0018U;
inline constexpr std::uint16_t kMmtSetKeyConfirm = 0x0019U;
inline constexpr std::size_t kSetKeyRequestSize = 40U;
inline constexpr std::size_t kSetKeyConfirmSize = 25U;

enum class KeyType : std::uint8_t {
    Nmk = 0x00U,
    Nek = 0x01U,
};

struct SetKeyRequest {
    ~SetKeyRequest() {
        secureZero(newKey.data(), newKey.size());
    }

    std::uint8_t mmv = kMmvAv2;
    std::uint8_t keyType = static_cast<std::uint8_t>(KeyType::Nmk);
    std::uint32_t myNonce = 0;
    std::uint32_t yourNonce = 0;
    std::uint16_t prn = 0;
    std::uint16_t pmn = 0;
    Nid nid{};
    std::uint8_t newEks = 0;
    Key128 newKey{};
};

struct SetKeyConfirm {
    std::uint8_t mmv = kMmvAv2;
    std::uint8_t keyType = static_cast<std::uint8_t>(KeyType::Nmk);
    std::uint32_t myNonce = 0;
    std::uint32_t yourNonce = 0;
    std::uint16_t prn = 0;
    std::uint16_t pmn = 0;
    Nid nid{};
    std::uint8_t newEks = 0;
    std::uint8_t result = 0;
};

enum class SetKeyStatus : std::uint8_t {
    Ok = 0,
    Malformed,
    UnsupportedMmv,
    WrongMmtType,
    WrongNid,
    ReservedNidBits,
    NoPendingChallenge,
    NonceMismatch,
    ReplayNonce,
    ReplayPrn,
    ReplayPmn,
    UnauthenticatedCco,
    InvalidKeyType,
    InvalidEks,
    InvalidKey,
    NoPendingRequest,
    ResponseMismatch,
};

Bytes encodeSetKeyRequest(const SetKeyRequest& request) noexcept;
Bytes encodeSetKeyConfirm(const SetKeyConfirm& confirm) noexcept;

SetKeyStatus decodeSetKeyRequest(const Bytes& message,
                                 SetKeyRequest& request) noexcept;
SetKeyStatus decodeSetKeyConfirm(const Bytes& message,
                                 SetKeyConfirm& confirm) noexcept;

bool isValidKeyType(std::uint8_t value) noexcept;
bool isValidSecureEks(std::uint8_t value) noexcept;
bool isZeroKey(const Key128& key) noexcept;

}  // namespace av2
