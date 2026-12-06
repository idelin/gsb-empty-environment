#include "av2/set_key.hpp"

#include "av2/wire.hpp"

#include <cstring>

namespace av2 {

Bytes encodeSetKeyRequest(const SetKeyRequest& request) noexcept {
    Bytes message;
    message.reserve(kSetKeyRequestSize);
    message.push_back(request.mmv);
    appendU16Le(message, kMmtSetKeyRequest);
    message.push_back(request.keyType);
    appendU32Le(message, request.myNonce);
    appendU32Le(message, request.yourNonce);
    appendU16Le(message, request.prn);
    appendU16Le(message, request.pmn);
    message.insert(message.end(), request.nid.begin(), request.nid.end());
    message.push_back(request.newEks);
    message.insert(message.end(), request.newKey.begin(), request.newKey.end());
    return message;
}

Bytes encodeSetKeyConfirm(const SetKeyConfirm& confirm) noexcept {
    Bytes message;
    message.reserve(kSetKeyConfirmSize);
    message.push_back(confirm.mmv);
    appendU16Le(message, kMmtSetKeyConfirm);
    message.push_back(confirm.keyType);
    appendU32Le(message, confirm.myNonce);
    appendU32Le(message, confirm.yourNonce);
    appendU16Le(message, confirm.prn);
    appendU16Le(message, confirm.pmn);
    message.insert(message.end(), confirm.nid.begin(), confirm.nid.end());
    message.push_back(confirm.newEks);
    message.push_back(confirm.result);
    return message;
}

SetKeyStatus decodeSetKeyRequest(const Bytes& message,
                                 SetKeyRequest& request) noexcept {
    if (message.size() != kSetKeyRequestSize) {
        return SetKeyStatus::Malformed;
    }
    if (readU16Le(message.data() + 1) != kMmtSetKeyRequest) {
        return SetKeyStatus::WrongMmtType;
    }
    if (message[0] != kMmvAv2) {
        return SetKeyStatus::UnsupportedMmv;
    }
    request.mmv = message[0];
    request.keyType = message[3];
    request.myNonce = readU32Le(message.data() + 4);
    request.yourNonce = readU32Le(message.data() + 8);
    request.prn = readU16Le(message.data() + 12);
    request.pmn = readU16Le(message.data() + 14);
    std::memcpy(request.nid.data(), message.data() + 16, request.nid.size());
    if (!nidReservedBitsClear(request.nid)) {
        return SetKeyStatus::ReservedNidBits;
    }
    request.newEks = message[23];
    std::memcpy(request.newKey.data(), message.data() + 24,
                request.newKey.size());
    return SetKeyStatus::Ok;
}

SetKeyStatus decodeSetKeyConfirm(const Bytes& message,
                                 SetKeyConfirm& confirm) noexcept {
    if (message.size() != kSetKeyConfirmSize) {
        return SetKeyStatus::Malformed;
    }
    if (readU16Le(message.data() + 1) != kMmtSetKeyConfirm) {
        return SetKeyStatus::WrongMmtType;
    }
    if (message[0] != kMmvAv2) {
        return SetKeyStatus::UnsupportedMmv;
    }
    confirm.mmv = message[0];
    confirm.keyType = message[3];
    confirm.myNonce = readU32Le(message.data() + 4);
    confirm.yourNonce = readU32Le(message.data() + 8);
    confirm.prn = readU16Le(message.data() + 12);
    confirm.pmn = readU16Le(message.data() + 14);
    std::memcpy(confirm.nid.data(), message.data() + 16, confirm.nid.size());
    if (!nidReservedBitsClear(confirm.nid)) {
        return SetKeyStatus::ReservedNidBits;
    }
    confirm.newEks = message[23];
    confirm.result = message[24];
    return SetKeyStatus::Ok;
}

bool isValidKeyType(std::uint8_t value) noexcept {
    return value == static_cast<std::uint8_t>(KeyType::Nmk) ||
           value == static_cast<std::uint8_t>(KeyType::Nek);
}

bool isValidSecureEks(std::uint8_t value) noexcept {
    return value < kEksSlotCount && (value & 0xF0U) == 0;
}

bool isZeroKey(const Key128& key) noexcept {
    std::uint8_t any = 0;
    for (const std::uint8_t byte : key) {
        any |= byte;
    }
    return any == 0;
}

}  // namespace av2
