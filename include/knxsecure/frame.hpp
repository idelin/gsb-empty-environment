#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "knxsecure/errors.hpp"
#include "knxsecure/security.hpp"
#include "knxsecure/types.hpp"

namespace knxsecure {

constexpr std::uint16_t kSecureApci = 0x03F1;
constexpr std::uint8_t kSecureApciHigh = 0xF1;

/// A KNX TP1 extended frame.
///
/// Wire layout used by this library:
///   [0]     control field 1
///   [1..2]  source individual address
///   [3..4]  destination address
///   [5]     control field 2 (DAF bit 7, hop count 6..4, EFF 3..0)
///   [6..]   APDU (TPCI octet, APCI octet, SCF, SeqNo, secure data, MAC)
///   last    TP1 XOR checksum
///
/// The TP1 medium determines the frame length physically; the checksum is
/// therefore the last octet.  A cEMI host that already has an explicit data
/// length can pass its APDU bytes to parseSecureApdu() directly.
struct ExtendedFrame {
    std::uint8_t control1 = 0x34;
    std::uint16_t source = 0;
    std::uint16_t destination = 0;
    std::uint8_t control2 = 0xE0;
    std::vector<std::uint8_t> apdu;

    DestinationType destinationType() const;
    std::uint8_t hopCount() const;
    std::uint8_t extendedFrameFormat() const;
};

Error parseExtendedFrame(const std::uint8_t* data, std::size_t size,
                         ExtendedFrame& out);
std::vector<std::uint8_t> serializeExtendedFrame(const ExtendedFrame& frame);

/// Parse the secure APDU carried by a TP1 extended frame.
struct SecureApdu {
    std::uint8_t tpci = 0x03;
    SecurityControlField scf;
    std::uint64_t sequence = 0;
    std::vector<std::uint8_t> body;  // ciphertext (or plaintext for Auth)
    std::uint32_t mac = 0;
};

Error parseSecureApdu(const std::uint8_t* data, std::size_t size, SecureApdu& out);
std::vector<std::uint8_t> serializeSecureApdu(const SecureApdu& apdu);

std::uint8_t computeTp1Checksum(const std::uint8_t* data, std::size_t size);

}  // namespace knxsecure
