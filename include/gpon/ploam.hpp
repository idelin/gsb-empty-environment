#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "gpon/secure.hpp"

namespace gponsec::ploam {

// PLOAM field is a fixed 13-octet message:
//   octet 0      : ONU-ID (destination for PLOAMd, source for PLOAMu)
//   octet 1      : Message Type (MT)
//   octets 2..11 : Message Data (10 octets)
//   octet 12     : CRC-8 over octets 0..11
constexpr size_t MESSAGE_SIZE = 13;
constexpr size_t DATA_SIZE = 10;
constexpr uint8_t BROADCAST_ONU_ID = 0xFF;

// G.984.3 clause 9 PLOAM message type codes for the security subset.
// The key-management codes follow the standard's downstream table ordering
// (Request_Key = 0x0C, Key_Switching_Time = 0x0D); upstream and downstream
// type spaces are direction-specific, so the upstream Encryption_Key code is
// kept as a named constant that can be remapped to a vendor profile.
constexpr uint8_t TYPE_DOWNSTREAM_UPSTREAM_OVERHEAD = 0x01;
constexpr uint8_t TYPE_DOWNSTREAM_SERIAL_NUMBER_MASK = 0x02;
constexpr uint8_t TYPE_DOWNSTREAM_ASSIGN_ONU_ID = 0x03;
constexpr uint8_t TYPE_DOWNSTREAM_RANGING_TIME = 0x04;
constexpr uint8_t TYPE_DOWNSTREAM_DEACTIVATE_ONU_ID = 0x05;
constexpr uint8_t TYPE_DOWNSTREAM_REQUEST_PASSWORD = 0x06;
constexpr uint8_t TYPE_DOWNSTREAM_ASSIGN_ALLOC_ID = 0x07;
constexpr uint8_t TYPE_DOWNSTREAM_EXTENDED_BURST_LENGTH = 0x08;
constexpr uint8_t TYPE_DOWNSTREAM_CONFIGURE_PORT_ID = 0x09;
constexpr uint8_t TYPE_DOWNSTREAM_ENCRYPTED_PORT_ID = 0x0A;
constexpr uint8_t TYPE_DOWNSTREAM_BER_INTERVAL = 0x0B;
constexpr uint8_t TYPE_DOWNSTREAM_REQUEST_KEY = 0x0C;
constexpr uint8_t TYPE_DOWNSTREAM_KEY_SWITCHING_TIME = 0x0D;

constexpr uint8_t TYPE_UPSTREAM_SERIAL_NUMBER_ONU = 0x01;
constexpr uint8_t TYPE_UPSTREAM_RANGING_REQUEST = 0x03;
constexpr uint8_t TYPE_UPSTREAM_PASSWORD = 0x05;
constexpr uint8_t TYPE_UPSTREAM_ACKNOWLEDGE = 0x06;
constexpr uint8_t TYPE_UPSTREAM_REI = 0x07;
constexpr uint8_t TYPE_UPSTREAM_ENCRYPTION_KEY = 0x0C;

// Fragment index carried in Encryption_Key messages: the 128-bit key is sent
// as two 8-octet pieces; each piece is transmitted three times for redundancy.
constexpr uint8_t KEY_FRAGMENT_FIRST = 0; // key bytes 0..7
constexpr uint8_t KEY_FRAGMENT_SECOND = 1; // key bytes 8..15
constexpr size_t KEY_PART_SIZE = 8;
constexpr size_t KEY_FRAGMENT_COUNT = 2;
constexpr uint8_t KEY_REDUNDANCY_COPIES = 3;

// CRC-8 with generator polynomial x^8 + x^2 + x + 1 (0x07), init 0x00,
// MSB-first, no reflection, no final XOR (G.984.3 PLOAM CRC).
uint8_t crc8(const uint8_t* data, size_t length);

struct Message {
    uint8_t onuId = 0;
    uint8_t type = 0;
    std::array<uint8_t, DATA_SIZE> data{};
};

// Serialize with a freshly computed CRC-8.
std::array<uint8_t, MESSAGE_SIZE> encode(const Message& message);
std::vector<uint8_t> encodeVector(const Message& message);

struct DecodeResult {
    bool wellFormed = false; // length/shape accepted
    bool crcValid = false;   // CRC-8 matches
    Message message;
};

DecodeResult decode(const uint8_t* raw, size_t length);
DecodeResult decode(const std::array<uint8_t, MESSAGE_SIZE>& raw);

// ---- Key exchange message content helpers ---------------------------------

// Request_Key (OLT -> ONU). The 10 data octets are reserved/zero in the
// base procedure; requestId is optional bookkeeping for the TC scheduler.
Message buildRequestKey(uint8_t onuId, uint8_t requestId = 0);

// Encryption_Key fragment (ONU -> OLT):
//   data[0] = Key_Index (incremented per generated key by the ONU)
//   data[1] = fragment index (KEY_FRAGMENT_FIRST / KEY_FRAGMENT_SECOND)
//   data[2..9] = 8 key bytes of this fragment
Message buildEncryptionKeyFragment(uint8_t onuId,
                                   uint8_t keyIndex,
                                   uint8_t fragmentIndex,
                                   const std::array<uint8_t, KEY_PART_SIZE>& piece);

struct KeyFragment {
    uint8_t keyIndex = 0;
    uint8_t fragmentIndex = 0;
    std::array<uint8_t, KEY_PART_SIZE> piece{};
};

bool parseEncryptionKeyFragment(const Message& message, KeyFragment& fragment);

// Key_Switching_Time (OLT -> ONU):
//   data[0]     = Key_Index of the key to activate
//   data[1..4]  = target superframe number (30-bit SFC, big-endian)
//   data[5..9]  = reserved zero
Message buildKeySwitchingTime(uint8_t onuId, uint8_t keyIndex, uint32_t targetSfc);
bool parseKeySwitchingTime(const Message& message, uint8_t& keyIndex, uint32_t& targetSfc);

// Generic upstream Acknowledge (ONU -> OLT), optionally referencing the
// acknowledged message type/index.
Message buildAcknowledge(uint8_t onuId, uint8_t referencedType, uint8_t keyIndex = 0);
bool parseAcknowledge(const Message& message, uint8_t& referencedType, uint8_t& keyIndex);

// Encrypted_Port_ID (OLT -> ONU): carries up to four (Port-ID, encrypted)
// entries per message:
//   data[0]      = entry count n (<= 4)
//   data[1..]    = n * 2-byte big-endian entries: bit15 = encrypted flag,
//                  bits 11..0 = GEM Port-ID (12 bits)
Message buildEncryptedPortId(uint8_t onuId,
                             const std::vector<std::pair<uint16_t, bool>>& ports);
bool parseEncryptedPortId(const Message& message,
                          std::vector<std::pair<uint16_t, bool>>& ports);

// Splits a 128-bit key into the two PLOAM fragments.
void splitKey(const Key128& key,
              std::array<uint8_t, KEY_PART_SIZE>& first,
              std::array<uint8_t, KEY_PART_SIZE>& second);
Key128 assembleKey(const std::array<uint8_t, KEY_PART_SIZE>& first,
                   const std::array<uint8_t, KEY_PART_SIZE>& second);

} // namespace gponsec::ploam
