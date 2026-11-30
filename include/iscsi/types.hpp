#pragma once

#include <cstddef>
#include <cstdint>

namespace iscsi {

constexpr std::size_t kBhsSize = 48;
constexpr std::uint32_t kMaxDataSegmentLength = 0x00ffffffu;
constexpr std::uint32_t kInvalidTargetTransferTag = 0xffffffffu;

// The opcode field is the low six bits of byte 0.  Bit 6 is the
// Immediate (I) bit for initiator PDUs.
enum class Opcode : std::uint8_t {
    NopOut = 0x00,
    ScsiCommand = 0x01,
    ScsiDataOut = 0x05,
    NopIn = 0x20,
    ScsiResponse = 0x21,
    ScsiDataIn = 0x25,
    R2t = 0x31,
    Reject = 0x3f
};

constexpr std::uint8_t kOpcodeMask = 0x3fu;
constexpr std::uint8_t kImmediateOpcodeBit = 0x40u;

constexpr std::uint8_t opcode_value(Opcode opcode) noexcept {
    return static_cast<std::uint8_t>(opcode);
}

constexpr bool is_supported_opcode(Opcode opcode) noexcept {
    switch (opcode) {
    case Opcode::NopOut:
    case Opcode::ScsiCommand:
    case Opcode::ScsiDataOut:
    case Opcode::NopIn:
    case Opcode::ScsiResponse:
    case Opcode::ScsiDataIn:
    case Opcode::R2t:
    case Opcode::Reject:
        return true;
    }
    return false;
}

namespace flags {

// SCSI Command byte 1.
constexpr std::uint8_t kFinal = 0x80u;
constexpr std::uint8_t kRead = 0x40u;
constexpr std::uint8_t kWrite = 0x20u;
constexpr std::uint8_t kTaskAttributeMask = 0x07u;

// SCSI Data-In byte 1.
constexpr std::uint8_t kDataInFinal = 0x80u;
constexpr std::uint8_t kDataInAcknowledge = 0x40u;
constexpr std::uint8_t kDataInOverflow = 0x04u;
constexpr std::uint8_t kDataInUnderflow = 0x02u;
constexpr std::uint8_t kDataInStatus = 0x01u;

// SCSI Data-Out / SCSI Data-In final bit.
constexpr std::uint8_t kDataOutFinal = 0x80u;

} // namespace flags

enum class RejectReason : std::uint8_t {
    FormatError = 0x01,
    HeaderDigestError = 0x02,
    DataDigestError = 0x03,
    DataSnackReject = 0x04,
    CommandRetryReject = 0x05,
    ImmediateCommandReject = 0x06,
    TaskInProgress = 0x07,
    InvalidDataAck = 0x08,
    InvalidSnack = 0x09,
    InvalidPduField = 0x0a,
    LongOperation = 0x0b,
    NegotiationReset = 0x0c
};

enum class DigestError {
    None,
    Header,
    Data
};

struct DigestConfig {
    bool header_digest = false;
    bool data_digest = false;
};

} // namespace iscsi
