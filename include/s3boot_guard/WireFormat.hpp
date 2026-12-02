#pragma once

//
// WireFormat.hpp - Little-endian on-disk encoding of the ACPI S3
// Boot Script table (UEFI PI S3 Resume / EFI_BOOT_SCRIPT_* format).
//
// The encoding is a packed byte stream.  All multi-byte integers are
// stored little-endian and records are parsed through explicit readers
// (never through packed C struct casts) so that unaligned fields and
// malformed input cannot trigger undefined behaviour.
//
// Table layout:
//
//   EFI_BOOT_SCRIPT_TABLE_HEADER (8 bytes)
//     offset 0  u8  OpCode        = 0xAA (EFI_BOOT_SCRIPT_TABLE_OPCODE)
//     offset 1  u8  Length         = 8    (header length)
//     offset 2  u16 Version        = 0x0001 (EFI_BOOT_SCRIPT_TABLE_VERSION)
//     offset 4  u32 TableLength    = total table bytes (header + records + 0xFF)
//
// Every normal record starts with:
//     offset 0  u8  OpCode
//     offset 1  u8  Length        = total record length in bytes (>= 2)
// The stream ends with a single EFI_BOOT_SCRIPT_TERMINATE_OPCODE (0xFF)
// byte, which has no Length field.
//
// Width enumeration (only the four natural widths are accepted):
//     0 = EfiBootScriptWidthUint8  (1 byte)
//     1 = EfiBootScriptWidthUint16 (2 bytes)
//     2 = EfiBootScriptWidthUint32 (4 bytes)
//     3 = EfiBootScriptWidthUint64 (8 bytes)
//
// Record operand layouts (all offsets relative to record start):
//
//   IO_WRITE (0x00) / MEM_WRITE (0x02) / PCI_CONFIG_WRITE (0x04)
//     2  u8  Width
//     3  u64 Address            (I/O port / MMIO / packed PCI address)
//     11 u32 Count
//     15 u8  Data[Count * WidthBytes]  (contiguous elements, address++)
//     fixed prefix = 15
//
//   IO_READ_WRITE (0x01) / MEM_READ_WRITE (0x03) /
//   PCI_CONFIG_READ_WRITE (0x05)
//     2  u8  Width
//     3  u64 Address
//     11 u8  Data[WidthBytes]      (OR value)
//     11+w   u8  DataMask[WidthBytes] (AND mask)
//     fixed prefix = 11 ; semantics: new = (read & DataMask) | Data
//
//   MEM_POLL (0x0E)
//     2  u8  Width
//     3  u64 Address
//     11 u64 DelayUs              (per-iteration stall budget, microseconds)
//     19 u64 LoopTimes            (maximum poll iterations)
//     27 u8  BitMask[WidthBytes]  (AND mask)
//     27+w   u8  BitValue[WidthBytes] (expected masked value)
//     fixed prefix = 27 ; ready when (read & BitMask) == BitValue
//
//   DISPATCH (0x08)
//     2  u64 EntryPoint           (record length == 10)
//   DISPATCH_2 (0x09)
//     2  u64 EntryPoint
//     10 u64 Context              (record length == 18)
//
//   INFORMATION (0x0A)
//     2  u32 InformationLength
//     6  u8  Information[InformationLength] (debug/no-op record)

#include <cstddef>
#include <cstdint>
#include <string>

namespace s3bs {

constexpr std::uint8_t kTableOpcode = 0xAA;
constexpr std::uint8_t kTableHeaderLength = 8;
constexpr std::uint16_t kTableVersion = 0x0001;
constexpr std::uint8_t kTerminateOpcode = 0xFF;

constexpr std::size_t kHeaderSize = kTableHeaderLength;

// Record fixed-prefix sizes (see layout comment above).
constexpr std::size_t kWriteFixedSize = 15;
constexpr std::size_t kReadWriteFixedSize = 11;
constexpr std::size_t kMemPollFixedSize = 27;
constexpr std::size_t kDispatchRecordSize = 10;
constexpr std::size_t kDispatch2RecordSize = 18;
constexpr std::size_t kInformationFixedSize = 6;

// Standard PI S3 Boot Script opcodes.  The library only decodes and
// replays the security-relevant subset listed by the task; every other
// value (including other *standard* opcodes such as STALL/SMBUS/IO_POLL)
// is rejected fail-closed.
enum class Opcode : std::uint8_t {
  IoWrite = 0x00,
  IoReadWrite = 0x01,
  MemWrite = 0x02,
  MemReadWrite = 0x03,
  PciConfigWrite = 0x04,
  PciConfigReadWrite = 0x05,
  SmbusExecute = 0x06,
  Stall = 0x07,
  Dispatch = 0x08,
  Dispatch2 = 0x09,
  Information = 0x0A,
  PciConfig2Write = 0x0B,
  PciConfig2ReadWrite = 0x0C,
  IoPoll = 0x0D,
  MemPoll = 0x0E,
  PciConfigPoll = 0x0F,
  I2cExecute = 0x10,
  Terminate = 0xFF,
};

enum class Width : std::uint8_t {
  Uint8 = 0,
  Uint16 = 1,
  Uint32 = 2,
  Uint64 = 3,
};

inline bool IsValidWidthRaw(std::uint8_t raw) noexcept {
  return raw <= static_cast<std::uint8_t>(Width::Uint64);
}

inline std::size_t WidthBytes(Width width) noexcept {
  // Enum values 0..3 encode log2(width): 1, 2, 4, 8.
  return std::size_t{1} << static_cast<unsigned>(width);
}

inline std::size_t WidthBytesRaw(std::uint8_t raw) noexcept {
  return std::size_t{1} << (raw & 0x03U);
}

// Issue codes reported by decoding, policy evaluation and replay.
enum class IssueCode {
  Ok = 0,

  // Structural / wire-format errors.
  BufferTooSmallForHeader,
  BadTableMagic,
  BadTableHeaderLength,
  UnsupportedTableVersion,
  TableLengthTooSmall,
  TableLengthExceedsBuffer,
  TableLengthExceedsPolicyLimit,
  TruncatedRecordHeader,
  RecordLengthTooSmall,
  RecordBeyondTableEnd,
  IntegerOverflow,
  InvalidWidth,
  UnknownOpcode,
  UnsupportedOpcode,
  MissingTerminator,
  TrailingBytesAfterTerminator,

  // Security policy violations.
  WriteToProtectedMemory,
  WriteToUnauthorizedMemory,
  WriteToDeniedIoPort,
  WriteToUnauthorizedIoPort,
  PciRegisterBlocked,
  DispatchNotWhitelisted,
  PollAlignmentViolation,
  PollTimeoutExceeded,
  PollLoopLimitExceeded,
  DigestMismatch,

  // Sandbox / replay runtime outcomes.
  ReportNotVerified,
  ReplayPollTimeout,
  ReplayBusError,
  ReplayDispatchHandlerFailed,
};

inline const char* IssueCodeName(IssueCode code) noexcept {
  switch (code) {
  case IssueCode::Ok: return "Ok";
  case IssueCode::BufferTooSmallForHeader: return "BufferTooSmallForHeader";
  case IssueCode::BadTableMagic: return "BadTableMagic";
  case IssueCode::BadTableHeaderLength: return "BadTableHeaderLength";
  case IssueCode::UnsupportedTableVersion: return "UnsupportedTableVersion";
  case IssueCode::TableLengthTooSmall: return "TableLengthTooSmall";
  case IssueCode::TableLengthExceedsBuffer: return "TableLengthExceedsBuffer";
  case IssueCode::TableLengthExceedsPolicyLimit: return "TableLengthExceedsPolicyLimit";
  case IssueCode::TruncatedRecordHeader: return "TruncatedRecordHeader";
  case IssueCode::RecordLengthTooSmall: return "RecordLengthTooSmall";
  case IssueCode::RecordBeyondTableEnd: return "RecordBeyondTableEnd";
  case IssueCode::IntegerOverflow: return "IntegerOverflow";
  case IssueCode::InvalidWidth: return "InvalidWidth";
  case IssueCode::UnknownOpcode: return "UnknownOpcode";
  case IssueCode::UnsupportedOpcode: return "UnsupportedOpcode";
  case IssueCode::MissingTerminator: return "MissingTerminator";
  case IssueCode::TrailingBytesAfterTerminator: return "TrailingBytesAfterTerminator";
  case IssueCode::WriteToProtectedMemory: return "WriteToProtectedMemory";
  case IssueCode::WriteToUnauthorizedMemory: return "WriteToUnauthorizedMemory";
  case IssueCode::WriteToDeniedIoPort: return "WriteToDeniedIoPort";
  case IssueCode::WriteToUnauthorizedIoPort: return "WriteToUnauthorizedIoPort";
  case IssueCode::PciRegisterBlocked: return "PciRegisterBlocked";
  case IssueCode::DispatchNotWhitelisted: return "DispatchNotWhitelisted";
  case IssueCode::PollAlignmentViolation: return "PollAlignmentViolation";
  case IssueCode::PollTimeoutExceeded: return "PollTimeoutExceeded";
  case IssueCode::PollLoopLimitExceeded: return "PollLoopLimitExceeded";
  case IssueCode::DigestMismatch: return "DigestMismatch";
  case IssueCode::ReportNotVerified: return "ReportNotVerified";
  case IssueCode::ReplayPollTimeout: return "ReplayPollTimeout";
  case IssueCode::ReplayBusError: return "ReplayBusError";
  case IssueCode::ReplayDispatchHandlerFailed: return "ReplayDispatchHandlerFailed";
  }
  return "UnknownIssueCode";
}

struct Issue {
  IssueCode code = IssueCode::Ok;
  std::size_t offset = 0;  // Byte offset in the table buffer.
  std::uint8_t opcode = 0;
  std::string message;

  Issue() = default;
  Issue(IssueCode c, std::size_t off, std::uint8_t op, std::string msg)
      : code(c), offset(off), opcode(op), message(std::move(msg)) {}
};

// ---------------------------------------------------------------------------
// Little-endian readers (safe for unaligned access).
// ---------------------------------------------------------------------------

inline std::uint16_t LeReadU16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t LeReadU32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t LeReadU64(const std::uint8_t* p) noexcept {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

// Read a width-sized little-endian operand (1/2/4/8 bytes) and zero-extend.
inline std::uint64_t LeReadWidth(const std::uint8_t* p, std::size_t widthBytes) noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < widthBytes; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

inline void LeWriteU16(std::uint8_t* p, std::uint16_t value) noexcept {
  p[0] = static_cast<std::uint8_t>(value & 0xFFU);
  p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline void LeWriteU32(std::uint8_t* p, std::uint32_t value) noexcept {
  p[0] = static_cast<std::uint8_t>(value & 0xFFU);
  p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
  p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
  p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

inline void LeWriteU64(std::uint8_t* p, std::uint64_t value) noexcept {
  for (int i = 0; i < 8; ++i) {
    p[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
  }
}

inline void LeWriteWidth(std::uint8_t* p, std::size_t widthBytes,
                        std::uint64_t value) noexcept {
  for (std::size_t i = 0; i < widthBytes; ++i) {
    p[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
  }
}

// Overflow-checked size arithmetic.
inline bool CheckedMulSize(std::size_t a, std::size_t b, std::size_t* out) noexcept {
  if (b != 0 && a > static_cast<std::size_t>(-1) / b) {
    return false;
  }
  *out = a * b;
  return true;
}

inline bool CheckedAddSize(std::size_t a, std::size_t b, std::size_t* out) noexcept {
  if (a > static_cast<std::size_t>(-1) - b) {
    return false;
  }
  *out = a + b;
  return true;
}

// Packed PCI configuration address as used by EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL:
//   byte0 = config register low byte, byte1 = function, byte2 = device,
//   byte3 = bus, byte4 = extended register high byte.
struct PciAddress {
  std::uint8_t bus = 0;
  std::uint8_t device = 0;
  std::uint8_t function = 0;
  std::uint16_t reg = 0;  // Full little-endian config offset (typically 12 bits).
};

inline PciAddress DecodePciAddress(std::uint64_t packed) noexcept {
  PciAddress addr;
  addr.reg = static_cast<std::uint16_t>((packed & 0xFFU) |
                                        (((packed >> 32) & 0xFFU) << 8));
  addr.function = static_cast<std::uint8_t>((packed >> 8) & 0xFFU);
  addr.device = static_cast<std::uint8_t>((packed >> 16) & 0xFFU);
  addr.bus = static_cast<std::uint8_t>((packed >> 24) & 0xFFU);
  return addr;
}

inline std::uint64_t EncodePciAddress(std::uint8_t bus, std::uint8_t device,
                                      std::uint8_t function, std::uint16_t reg) noexcept {
  return static_cast<std::uint64_t>(reg & 0xFFU) |
         (static_cast<std::uint64_t>(function) << 8) |
         (static_cast<std::uint64_t>(device) << 16) |
         (static_cast<std::uint64_t>(bus) << 24) |
         (static_cast<std::uint64_t>((reg >> 8) & 0xFFU) << 32);
}

}  // namespace s3bs
