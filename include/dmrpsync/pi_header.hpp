#pragma once

#include <cstddef>
#include <cstdint>

#include "dmrpsync/common.hpp"
#include "dmrpsync/key_registry.hpp"

namespace dmrpsync {

// DMR Privacy Indicator (PI) Header as carried by the voice-header / PI
// control channel of this component. All multi-byte fields are big-endian.
//
// Wire layout (12 octets):
//   offset  size  field
//   0       2     magic "PI" = 0x50 0x49
//   2       1     header version (currently 0x01)
//   3       1     Algorithm ID (0x25 = AES-256; 0x00 clear; 0x01 BP; 0x24 AES-128)
//   4       2     Key ID
//   6       4     32-bit Message Indicator (MI), initial/current chain value
//   10      2     CRC-16/CCITT-FALSE over octets [0, 10)
struct PiHeader {
    static constexpr size_t WIRE_SIZE = 12;
    static constexpr uint8_t MAGIC0 = 0x50; // 'P'
    static constexpr uint8_t MAGIC1 = 0x49; // 'I'
    static constexpr uint8_t WIRE_VERSION = 0x01;

    uint8_t version = WIRE_VERSION;
    uint8_t algorithmId = ALG_AES256;
    uint16_t keyId = 0;
    uint32_t mi = 0;
    uint16_t crc = 0;

    // Serialize with a freshly computed CRC.
    Bytes serialize() const;

    // Structural parse: length, magic, version and CRC-16. Does not apply
    // algorithm/key policy; use validate() or DmrSyncReceiver::ingestPi().
    static Status parse(const uint8_t* data, size_t length, PiHeader& out);

    // Security policy: Algorithm ID must be AES-256 (0x25) and the Key ID
    // must be present in the registry.
    Status validate(const KeyRegistry& registry,
                    uint8_t requiredAlgorithm = ALG_AES256) const;
};

} // namespace dmrpsync
