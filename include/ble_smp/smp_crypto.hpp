#pragma once

#include "ble_smp/types.hpp"

#include <array>
#include <cstdint>

namespace ble_smp::smp_crypto {

struct F5Keys {
    Bytes16 macKey{};
    Bytes16 ltk{};
};

// All 128/256-bit integer parameters use SMP on-wire order: the least
// significant octet is first. AddressParameter is the 7-octet A1/A2 value as
// assembled by an SMP stack (six address octets in HCI order followed by the
// address type). The functions convert each integer to the MSB-first stream
// required by the Core Specification cryptographic toolbox.
bool f4(const Bytes32 &uPublicKeyXWire, const Bytes32 &vPublicKeyXWire,
        const Bytes16 &xRandomWire, std::uint8_t z, Bytes16 &confirmWire);

bool f5(const Bytes32 &dhKeyWire, const Bytes16 &n1Wire, const Bytes16 &n2Wire,
        const AddressParameter &a1Wire, const AddressParameter &a2Wire, F5Keys &keysWire);

bool f6(const Bytes16 &macKeyWire, const Bytes16 &n1Wire, const Bytes16 &n2Wire,
        const Bytes16 &rWire, const IoCapabilitiesOctets &ioCapabilities,
        const AddressParameter &a1Wire, const AddressParameter &a2Wire,
        Bytes16 &checkWire);

std::uint32_t g2(const Bytes32 &uPublicKeyXWire, const Bytes32 &vPublicKeyXWire,
                 const Bytes16 &xRandomWire, const Bytes16 &yRandomWire);

std::uint32_t numericComparisonCode(const Bytes32 &initiatorPublicKeyXWire,
                                    const Bytes32 &responderPublicKeyXWire,
                                    const Bytes16 &initiatorRandomWire,
                                    const Bytes16 &responderRandomWire);

std::array<char, 7> formatNumericComparison(std::uint32_t code);

} // namespace ble_smp::smp_crypto
