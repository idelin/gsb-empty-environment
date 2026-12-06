#pragma once

#include "ble_smp/types.hpp"

namespace ble_smp {

bool aes128EncryptBlock(const Bytes16 &key, const Bytes16 &block, Bytes16 &ciphertext);

bool aesCmac(const Bytes16 &key, const std::uint8_t *message, std::size_t messageLength,
             Bytes16 &mac);

template <std::size_t MessageSize>
bool aesCmac(const Bytes16 &key, const Octets<MessageSize> &message, Bytes16 &mac) {
    return aesCmac(key, message.data(), MessageSize, mac);
}

} // namespace ble_smp
