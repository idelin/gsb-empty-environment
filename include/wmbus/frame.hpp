#pragma once

#include "wmbus/types.hpp"

#include <cstdint>

namespace wmbus {

// Wire constants for the engine's canonical Wireless M-Bus / OMS v4 framing.
constexpr Byte kCiAfl = 0x90;          // CI identifying the AFL layer
constexpr Byte kCiTplShort = 0x7A;     // short transport layer header
constexpr Byte kCiTplLong = 0x7B;      // long transport layer header

constexpr std::size_t kDllHeaderSize = 10; // L(1) C(1) M(2) A(6)
constexpr std::size_t kTplHeaderSize = 5;  // CI(1) ACC(1) Status(1) CFG(2)
constexpr std::size_t kAflMacSize = 8;
constexpr std::size_t kAflMcrSize = 4;
constexpr std::size_t kAflKiSize = 2;

// FCL (Fragmentation and Control field) bit packing, serialized big-endian.
//   bit 15      MF    : More Fragments
//   bit 14      MCLD  : control flag (carried/validated, reserved policy)
//   bit 13      MLD   : MAC length designator (0 => 8-byte truncated MAC)
//   bit 12      KLD   : Key Information (2 bytes KI) present
//   bit 11      MCRD  : Message Counter (4 bytes MCR) present
//   bits 10..0  FID   : fragment sequence number (0..2047)
constexpr std::uint16_t kFclMf = 0x8000u;
constexpr std::uint16_t kFclMcld = 0x4000u;
constexpr std::uint16_t kFclMld = 0x2000u;
constexpr std::uint16_t kFclKld = 0x1000u;
constexpr std::uint16_t kFclMcrd = 0x0800u;
constexpr std::uint16_t kFclFidMask = 0x07FFu;

std::uint16_t packFcl(bool moreFragments, bool mcld, bool mld, bool kiPresent,
                      bool mcrPresent, std::uint16_t fragmentId);

struct FclInfo {
    std::uint16_t raw = 0;
    bool mf = false;
    bool mcld = false;
    bool mld = false;
    bool kld = false;
    bool mcrd = false;
    std::uint16_t fid = 0;
};

FclInfo decodeFcl(std::uint16_t raw);

// Configuration Field (2 octets, big-endian u16):
//   bits 15..8 : SecurityMode value (0 / 5 / 7)
//   bits 7..0  : N, number of encrypted 16-byte blocks
struct ConfigField {
    SecurityMode mode = SecurityMode::Plain;
    std::uint8_t blocks = 0;
};

std::uint16_t packConfig(const ConfigField& config);
ConfigField unpackConfig(std::uint16_t raw);

struct DllHeader {
    Byte lField = 0;
    Byte cField = 0;
    Bytes mField; // 2 bytes
    Bytes aField; // 6 bytes

    DeviceAddress address() const;
};

struct AflHeader {
    Byte ci = kCiAfl;
    Byte afll = 0;
    FclInfo fcl;
    bool hasKi = false;
    std::uint8_t keyId = 0;
    std::uint8_t keyVersion = 0;
    bool hasMcr = false;
    std::uint32_t mcr = 0;
    bool hasMac = false;
    Bytes mac; // exactly 8 bytes when present
};

struct TplHeader {
    Byte ci = 0;
    Byte acc = 0;
    Byte status = 0;
    std::uint16_t configRaw = 0;
    ConfigField config;
    bool longHeader = false;
};

struct Frame {
    Bytes raw;
    DllHeader dll;
    bool hasAfl = false;
    AflHeader afl;
    TplHeader tpl;
    std::size_t payloadOffset = 0;

    ByteView payload() const {
        return ByteView(raw.data() + payloadOffset, raw.size() - payloadOffset);
    }
};

// Strictly parses one complete frame. Every length boundary (L-field, AFLL,
// CFG block count and actual buffer size) is cross-checked.
Result<Frame> parseFrame(ByteView raw);

struct FrameBuildSpec {
    Byte cField = 0x44;
    DeviceAddress address;

    bool hasAfl = false;
    AflHeader afl; // used when hasAfl == true

    Byte tplCi = kCiTplShort;
    Byte acc = 0x01;
    Byte status = 0x00;
    ConfigField config;
    ByteView payload;
};

// Serializes a frame and patches the L-field. Rejects inconsistent payload /
// block counts and frames longer than 256 bytes.
Result<Bytes> buildFrame(const FrameBuildSpec& spec);

// Best-effort extraction of the device address from a raw frame, used for
// event attribution when full parsing fails. Returns false when the buffer
// is too short to contain M/A fields.
bool peekDeviceAddress(ByteView raw, DeviceAddress* address);

} // namespace wmbus
