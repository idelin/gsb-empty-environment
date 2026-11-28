#ifndef PCAPNG_AUDIT_AUDIT_HPP
#define PCAPNG_AUDIT_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pcapng_audit {

inline constexpr std::uint32_t kSectionHeaderBlock = 0x0A0D0D0AU;
inline constexpr std::uint32_t kInterfaceDescriptionBlock = 0x00000001U;
inline constexpr std::uint32_t kPacketBlock = 0x00000002U;
inline constexpr std::uint32_t kSimplePacketBlock = 0x00000003U;
inline constexpr std::uint32_t kNameResolutionBlock = 0x00000004U;
inline constexpr std::uint32_t kInterfaceStatisticsBlock = 0x00000005U;
inline constexpr std::uint32_t kEnhancedPacketBlock = 0x00000006U;
inline constexpr std::uint32_t kByteOrderMagic = 0x1A2B3C4DU;
inline constexpr std::uint64_t kUnspecifiedSectionLength = UINT64_MAX;
inline constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);

enum class ByteOrder {
  LittleEndian,
  BigEndian,
};

enum class Severity {
  Warning,
  Error,
};

enum class DiagnosticCode {
  EmptyInput,
  NullInput,
  FirstBlockNotSectionHeader,
  TruncatedBlockHeader,
  UnknownBlockType,
  UnknownByteOrderMagic,
  UnsupportedVersion,
  InvalidBlockLength,
  UnalignedBlockLength,
  BlockOutOfBounds,
  TrailingLengthMismatch,
  SectionLengthMismatch,
  TruncatedSectionHeader,
  TruncatedInterfaceDescription,
  TruncatedEnhancedPacket,
  TruncatedSimplePacket,
  TruncatedInterfaceStatistics,
  TruncatedNameResolution,
  InvalidNameResolutionRecord,
  MissingNameResolutionRecordEnd,
  OptionTruncated,
  OptionLengthOverflow,
  MissingEndOfOptions,
  InvalidEndOfOptions,
  TrailingBytesAfterOptions,
  InterfaceOutOfRange,
  CapturedExceedsOriginal,
  CapturedExceedsSnapLen,
  PacketDataOverflow,
  TimestampRegression,
};

struct Diagnostic {
  Severity severity = Severity::Error;
  DiagnosticCode code = DiagnosticCode::EmptyInput;
  std::string message;
  std::size_t offset = 0;
  std::size_t block_index = kNoIndex;
  std::size_t section_index = kNoIndex;
};

struct SectionInfo {
  std::size_t index = 0;
  ByteOrder byte_order = ByteOrder::LittleEndian;
  std::uint16_t major = 0;
  std::uint16_t minor = 0;
  std::uint64_t declared_length = kUnspecifiedSectionLength;
  std::uint64_t actual_length = 0;
  std::size_t header_offset = 0;
  std::size_t header_block_index = 0;
  std::size_t header_block_length = 0;
  std::size_t section_length_offset = 0;
  std::size_t interface_count = 0;
  std::size_t block_count = 0;
};

struct InterfaceInfo {
  std::uint32_t id = 0;
  std::uint16_t link_type = 0;
  std::uint16_t reserved = 0;
  std::uint32_t snap_len = 0;
  std::size_t block_index = 0;
  std::size_t section_index = 0;
};

struct BlockInfo {
  std::uint32_t type = 0;
  std::size_t index = 0;
  std::size_t offset = 0;
  std::size_t total_length = 0;
  std::size_t section_index = 0;
  ByteOrder byte_order = ByteOrder::LittleEndian;
};

struct OptionInfo {
  std::uint16_t code = 0;
  std::uint16_t length = 0;
  std::size_t header_offset = 0;
  std::size_t value_offset = 0;
  std::size_t block_index = 0;
  std::size_t section_index = 0;
};

struct PacketInfo {
  std::size_t block_index = 0;
  std::size_t section_index = 0;
  std::uint32_t interface_id = 0;
  std::uint64_t timestamp = 0;
  std::uint32_t captured_length = 0;
  std::uint32_t original_length = 0;
};

struct AuditResult {
  std::vector<Diagnostic> diagnostics;
  std::vector<SectionInfo> sections;
  std::vector<InterfaceInfo> interfaces;
  std::vector<BlockInfo> blocks;
  std::vector<OptionInfo> options;
  std::vector<PacketInfo> packets;

  bool ok() const noexcept;
  bool clean() const noexcept;
  std::size_t error_count() const noexcept;
  std::size_t warning_count() const noexcept;
};

AuditResult audit_pcapng(const std::uint8_t* data, std::size_t size);
AuditResult audit_pcapng(const std::vector<std::uint8_t>& data);

const char* to_string(DiagnosticCode code) noexcept;
const char* to_string(Severity severity) noexcept;
const char* to_string(ByteOrder byte_order) noexcept;

}  // namespace pcapng_audit

#endif  // PCAPNG_AUDIT_AUDIT_HPP
