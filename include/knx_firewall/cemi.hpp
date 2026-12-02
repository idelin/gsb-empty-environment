// Decoder for the decrypted inner cEMI frame carried by a KNXnet/IP Secure
// Wrapper. The task scope is the L_Data family layout:
//
//   Message Code (1)
//   Additional Information Length (1)
//   Additional Information TLV chain (variable):
//       Type (1) | Length (1) | Data (Length) ...
//   Control Field 1 (1)
//   Control Field 2 (1)
//   Source Physical Address (2, big-endian)
//   Destination Address (2, big-endian; 16-bit group address when the
//       address-type bit in Control Field 2 is set)
//   NPDU Length (1)
//   NPDU (NPDU Length bytes)

#pragma once

#include "knx_firewall/common.hpp"

#include <cstdint>
#include <vector>

namespace knxfw {

// cEMI Message Codes for the L_Data link-layer family (ISO 22510 Annex D /
// KNX cEMI specification).
constexpr Byte kCemiMessageCodeLDataInd = 0x10;  // L_Data.ind
constexpr Byte kCemiMessageCodeLDataReq = 0x11;  // L_Data.req
constexpr Byte kCemiMessageCodeLDataCon = 0x2E;  // L_Data.con

// Control Field 1, bit 6 (mask 0x40) is reserved by the cEMI/link-layer
// definition and shall be zero.
constexpr Byte kCemiControl1ReservedMask = 0x40;

// Control Field 2 address-type bit: 1 = destination is a group address.
constexpr Byte kCemiControl2GroupAddressBit = 0x80;

struct CemiAdditionalInfo {
    Byte type = 0;
    ByteVector data;
};

struct CemiFrame {
    Byte messageCode = 0;
    std::vector<CemiAdditionalInfo> additionalInfo;
    Byte controlField1 = 0;
    Byte controlField2 = 0;
    std::uint16_t sourceAddress = 0;       // cEMI source physical (individual) address
    std::uint16_t destinationAddress = 0;  // target group address (or individual)
    Byte npduLength = 0;
    ByteView npdu;                         // view into the parsed payload buffer

    bool isLDataFamily() const;
    bool isGroupDestination() const {
        return (controlField2 & kCemiControl2GroupAddressBit) != 0;
    }
    // Hop count is encoded in Control Field 2 bits 6..4.
    Byte hopCount() const {
        return static_cast<Byte>((controlField2 >> 4) & 0x07u);
    }
    bool control1ReservedBitsClear() const {
        return (controlField1 & kCemiControl1ReservedMask) == 0;
    }
};

struct CemiParseResult {
    ErrorCode error = ErrorCode::Ok;
    CemiFrame frame;
};

// Strictly decode a cEMI frame. Every TLV and fixed field is bounds-checked;
// a TLV chain that extends past the Additional Information length or the
// buffer yields ErrorCode::CemiAdditionalInfoTruncated.
CemiParseResult parseCemiFrame(ByteView payload);

// KNX individual (physical) address: area (4 bits) << 12 | line (4 bits) << 8
// | device (8 bits). Example: 1.1.1 -> 0x1101.
std::uint16_t encodePhysicalAddress(Byte area, Byte line, Byte device);
void decodePhysicalAddress(std::uint16_t address, Byte& area, Byte& line,
                           Byte& device);

// KNX 3-level group address: main group (5 bits) << 11 | middle group
// (3 bits) << 8 | sub group (8 bits). Example: 1/1/1 -> 0x0901.
std::uint16_t encodeGroupAddress3Level(Byte mainGroup, Byte middleGroup,
                                      Byte subGroup);
void decodeGroupAddress3Level(std::uint16_t address, Byte& mainGroup,
                              Byte& middleGroup, Byte& subGroup);

}  // namespace knxfw
