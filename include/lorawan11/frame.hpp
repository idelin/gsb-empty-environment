// LoRaWAN MHDR / FHDR parsing and zero-copy frame views.
#pragma once

#include "lorawan11/types.hpp"

namespace lorawan11 {

// MHDR MType field (bits 7..5).
enum class MType : uint8_t {
    JoinRequest = 0x00,
    JoinAccept = 0x01,
    UnconfirmedDataUp = 0x02,
    ConfirmedDataUp = 0x03,
    UnconfirmedDataDown = 0x04,
    ConfirmedDataDown = 0x05,
    RejoinRequest = 0x06,
    Proprietary = 0x07,
};

const char* mtypeToString(MType type);
bool isDataMType(MType type);
bool isUplinkMType(MType type);
bool isDownlinkDataMType(MType type);

// MIC direction discriminator encoded in the B0 block (0 = uplink, 1 = downlink).
enum class Direction : uint8_t {
    Uplink = 0x00,
    Downlink = 0x01,
};

struct Mhdr {
    uint8_t raw = 0;
    MType mtype = MType::Proprietary;
    uint8_t rfu = 0;    // bits 4..2
    uint8_t major = 0;  // bits 1..0: LoRaWAN R1 uses 0

    static Mhdr parse(uint8_t byte);
};

struct FCtrl {
    uint8_t raw = 0;
    uint8_t foptsLen = 0;    // bits 3..0 (0..15)
    bool ack = false;        // bit 4
    bool adrAckReq = false;  // bit 5: ADRACKReq on uplink
    bool adr = false;        // bit 6
    bool fDir = false;       // bit 7: false = uplink, true = downlink

    static FCtrl parse(uint8_t byte);
    Direction direction() const {
        return fDir ? Direction::Downlink : Direction::Uplink;
    }
};

// Parsed FHDR. `fopts` aliases the caller buffer and stays valid while the
// source frame buffer is alive.
struct Fhdr {
    uint32_t devAddr = 0;
    FCtrl fctrl{};
    uint16_t fcnt16 = 0;
    ByteView fopts;
    std::size_t length = 0;  // 7 + FOptsLen octets
};

// Zero-copy view of a complete PHYPayload:
//   MHDR | MACPayload(FHDR [FPort] [FRMPayload]) | MIC(4)
struct ParsedFrame {
    const uint8_t* buffer = nullptr;
    std::size_t length = 0;

    Mhdr mhdr{};
    Fhdr fhdr{};

    bool hasFPort = false;
    uint8_t fPort = 0;
    ByteView frmPayload;  // empty when no FPort or no application payload

    ByteView macPayload;  // FHDR | FPort | FRMPayload (bytes after MHDR)
    ByteView message;     // MHDR | MACPayload = MIC input
    ByteView mic;         // trailing 4 MIC octets
    std::size_t micOffset = 0;
};

struct FrameParseResult {
    Status status = Status::Ok;
    ParsedFrame frame{};

    bool ok() const { return status == Status::Ok; }
};

// Parse a data frame with MType 2..5. Performs all structural length checks so
// that downstream crypto/counter code never reads out of bounds.
FrameParseResult parseDataFrame(const uint8_t* data, std::size_t length);
FrameParseResult parseDataFrame(ByteView frame);

// Validate the MHDR and split off the trailing MIC for join frames
// (JoinRequest / JoinAccept / RejoinRequest), which have no FHDR.
struct JoinFrameView {
    Mhdr mhdr{};
    ByteView message;  // MHDR | join payload (MIC input)
    ByteView mic;      // trailing 4 octets
};

Status parseJoinFrameView(const uint8_t* data, std::size_t length,
                          MType expectedType, JoinFrameView& out);
Status parseJoinFrameView(ByteView frame, MType expectedType, JoinFrameView& out);

}  // namespace lorawan11
