#include "gpon/ploam.hpp"

#include <algorithm>
#include <cstring>

#include "gpon/counter.hpp"

namespace gponsec::ploam {

uint8_t crc8(const uint8_t* data, size_t length) {
    uint8_t crc = 0x00;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x80u) != 0) {
                crc = static_cast<uint8_t>((static_cast<unsigned>(crc) << 1) ^ 0x07u);
            } else {
                crc = static_cast<uint8_t>(static_cast<unsigned>(crc) << 1);
            }
        }
    }
    return crc;
}

std::array<uint8_t, MESSAGE_SIZE> encode(const Message& message) {
    std::array<uint8_t, MESSAGE_SIZE> raw{};
    raw[0] = message.onuId;
    raw[1] = message.type;
    std::memcpy(raw.data() + 2, message.data.data(), DATA_SIZE);
    raw[MESSAGE_SIZE - 1] = crc8(raw.data(), MESSAGE_SIZE - 1);
    return raw;
}

std::vector<uint8_t> encodeVector(const Message& message) {
    const auto raw = encode(message);
    return std::vector<uint8_t>(raw.begin(), raw.end());
}

DecodeResult decode(const uint8_t* raw, size_t length) {
    DecodeResult result;
    if (raw == nullptr || length != MESSAGE_SIZE) {
        return result;
    }
    result.wellFormed = true;
    result.message.onuId = raw[0];
    result.message.type = raw[1];
    std::memcpy(result.message.data.data(), raw + 2, DATA_SIZE);
    result.crcValid = (crc8(raw, MESSAGE_SIZE - 1) == raw[MESSAGE_SIZE - 1]);
    return result;
}

DecodeResult decode(const std::array<uint8_t, MESSAGE_SIZE>& raw) {
    return decode(raw.data(), raw.size());
}

Message buildRequestKey(uint8_t onuId, uint8_t requestId) {
    Message message;
    message.onuId = onuId;
    message.type = TYPE_DOWNSTREAM_REQUEST_KEY;
    message.data.fill(0);
    message.data[0] = requestId;
    return message;
}

Message buildEncryptionKeyFragment(uint8_t onuId,
                                   uint8_t keyIndex,
                                   uint8_t fragmentIndex,
                                   const std::array<uint8_t, KEY_PART_SIZE>& piece) {
    Message message;
    message.onuId = onuId;
    message.type = TYPE_UPSTREAM_ENCRYPTION_KEY;
    message.data.fill(0);
    message.data[0] = keyIndex;
    message.data[1] = static_cast<uint8_t>(fragmentIndex & 0x01u);
    std::memcpy(message.data.data() + 2, piece.data(), KEY_PART_SIZE);
    return message;
}

bool parseEncryptionKeyFragment(const Message& message, KeyFragment& fragment) {
    if (message.type != TYPE_UPSTREAM_ENCRYPTION_KEY) {
        return false;
    }
    fragment.keyIndex = message.data[0];
    fragment.fragmentIndex = static_cast<uint8_t>(message.data[1] & 0x01u);
    std::memcpy(fragment.piece.data(), message.data.data() + 2, KEY_PART_SIZE);
    return fragment.fragmentIndex == KEY_FRAGMENT_FIRST ||
           fragment.fragmentIndex == KEY_FRAGMENT_SECOND;
}

Message buildKeySwitchingTime(uint8_t onuId, uint8_t keyIndex, uint32_t targetSfc) {
    Message message;
    message.onuId = onuId;
    message.type = TYPE_DOWNSTREAM_KEY_SWITCHING_TIME;
    message.data.fill(0);
    message.data[0] = keyIndex;
    const uint32_t masked = targetSfc & GPON_SFC_MASK;
    message.data[1] = static_cast<uint8_t>((masked >> 24) & 0xFFu);
    message.data[2] = static_cast<uint8_t>((masked >> 16) & 0xFFu);
    message.data[3] = static_cast<uint8_t>((masked >> 8) & 0xFFu);
    message.data[4] = static_cast<uint8_t>(masked & 0xFFu);
    return message;
}

bool parseKeySwitchingTime(const Message& message, uint8_t& keyIndex, uint32_t& targetSfc) {
    if (message.type != TYPE_DOWNSTREAM_KEY_SWITCHING_TIME) {
        return false;
    }
    keyIndex = message.data[0];
    targetSfc = (static_cast<uint32_t>(message.data[1]) << 24) |
                (static_cast<uint32_t>(message.data[2]) << 16) |
                (static_cast<uint32_t>(message.data[3]) << 8) |
                static_cast<uint32_t>(message.data[4]);
    targetSfc &= GPON_SFC_MASK;
    return true;
}

Message buildAcknowledge(uint8_t onuId, uint8_t referencedType, uint8_t keyIndex) {
    Message message;
    message.onuId = onuId;
    message.type = TYPE_UPSTREAM_ACKNOWLEDGE;
    message.data.fill(0);
    message.data[0] = referencedType;
    message.data[1] = keyIndex;
    return message;
}

bool parseAcknowledge(const Message& message, uint8_t& referencedType, uint8_t& keyIndex) {
    if (message.type != TYPE_UPSTREAM_ACKNOWLEDGE) {
        return false;
    }
    referencedType = message.data[0];
    keyIndex = message.data[1];
    return true;
}

Message buildEncryptedPortId(uint8_t onuId,
                             const std::vector<std::pair<uint16_t, bool>>& ports) {
    Message message;
    message.onuId = onuId;
    message.type = TYPE_DOWNSTREAM_ENCRYPTED_PORT_ID;
    message.data.fill(0);

    const size_t count = std::min<size_t>(ports.size(), 4);
    message.data[0] = static_cast<uint8_t>(count);
    for (size_t i = 0; i < count; ++i) {
        const uint16_t portId = static_cast<uint16_t>(ports[i].first & 0x0FFFu);
        const uint16_t packed = static_cast<uint16_t>(
            portId | (ports[i].second ? 0x8000u : 0x0000u));
        message.data[1 + i * 2] = static_cast<uint8_t>((packed >> 8) & 0xFFu);
        message.data[2 + i * 2] = static_cast<uint8_t>(packed & 0xFFu);
    }
    return message;
}

bool parseEncryptedPortId(const Message& message,
                          std::vector<std::pair<uint16_t, bool>>& ports) {
    if (message.type != TYPE_DOWNSTREAM_ENCRYPTED_PORT_ID) {
        return false;
    }
    const size_t count = message.data[0];
    if (count > 4 || 1 + count * 2 > DATA_SIZE) {
        return false;
    }
    ports.clear();
    ports.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const uint16_t packed =
            (static_cast<uint16_t>(message.data[1 + i * 2]) << 8) |
            static_cast<uint16_t>(message.data[2 + i * 2]);
        const uint16_t portId = static_cast<uint16_t>(packed & 0x0FFFu);
        const bool encrypted = (packed & 0x8000u) != 0;
        ports.emplace_back(portId, encrypted);
    }
    return true;
}

void splitKey(const Key128& key,
              std::array<uint8_t, KEY_PART_SIZE>& first,
              std::array<uint8_t, KEY_PART_SIZE>& second) {
    std::memcpy(first.data(), key.data(), KEY_PART_SIZE);
    std::memcpy(second.data(), key.data() + KEY_PART_SIZE, KEY_PART_SIZE);
}

Key128 assembleKey(const std::array<uint8_t, KEY_PART_SIZE>& first,
                   const std::array<uint8_t, KEY_PART_SIZE>& second) {
    Key128 key{};
    std::memcpy(key.data(), first.data(), KEY_PART_SIZE);
    std::memcpy(key.data() + KEY_PART_SIZE, second.data(), KEY_PART_SIZE);
    return key;
}

} // namespace gponsec::ploam
