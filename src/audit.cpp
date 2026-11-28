#include "pcapng/audit.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace pcapng_audit {
namespace {

std::uint16_t read_u16(const std::uint8_t* data, ByteOrder order) noexcept {
  if (order == ByteOrder::LittleEndian) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
  }
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[0]) << 8U) |
      static_cast<std::uint16_t>(data[1]));
}

std::uint32_t read_u32(const std::uint8_t* data, ByteOrder order) noexcept {
  std::uint32_t value = 0;
  if (order == ByteOrder::LittleEndian) {
    for (std::size_t i = 0; i < 4; ++i) {
      value |= static_cast<std::uint32_t>(
          static_cast<std::uint32_t>(data[i]) << (8U * static_cast<unsigned>(i)));
    }
  } else {
    for (std::size_t i = 0; i < 4; ++i) {
      value = static_cast<std::uint32_t>(
          (value << 8U) | static_cast<std::uint32_t>(data[i]));
    }
  }
  return value;
}

std::uint64_t read_u64(const std::uint8_t* data, ByteOrder order) noexcept {
  std::uint64_t value = 0;
  if (order == ByteOrder::LittleEndian) {
    for (std::size_t i = 0; i < 8; ++i) {
      value |= static_cast<std::uint64_t>(
          static_cast<std::uint64_t>(data[i])
          << (8U * static_cast<unsigned>(i)));
    }
  } else {
    for (std::size_t i = 0; i < 8; ++i) {
      value = static_cast<std::uint64_t>(
          (value << 8U) | static_cast<std::uint64_t>(data[i]));
    }
  }
  return value;
}

std::uint64_t padded_length(std::uint64_t length) noexcept {
  return (length + 3U) & ~static_cast<std::uint64_t>(3U);
}

bool is_section_header(const std::uint8_t* data) noexcept {
  return data[0] == 0x0AU && data[1] == 0x0DU && data[2] == 0x0DU &&
         data[3] == 0x0AU;
}

bool is_known_block_type(std::uint32_t type) noexcept {
  switch (type) {
    case kSectionHeaderBlock:
    case kInterfaceDescriptionBlock:
    case kSimplePacketBlock:
    case kNameResolutionBlock:
    case kInterfaceStatisticsBlock:
    case kEnhancedPacketBlock:
      return true;
    default:
      return false;
  }
}

class Parser {
 public:
  Parser(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  AuditResult run() {
    if (data_ == nullptr) {
      if (size_ == 0U) {
        add_diagnostic(DiagnosticCode::EmptyInput, Severity::Error, 0U,
                       "input is empty", kNoIndex, kNoIndex);
      } else {
        add_diagnostic(DiagnosticCode::NullInput, Severity::Error, 0U,
                       "input pointer is null", kNoIndex, kNoIndex);
      }
      return std::move(result_);
    }

    if (size_ == 0U) {
      add_diagnostic(DiagnosticCode::EmptyInput, Severity::Error, 0U,
                     "input is empty", kNoIndex, kNoIndex);
      return std::move(result_);
    }

    while (cursor_ < size_) {
      if (size_ - cursor_ < 4U) {
        add_diagnostic(DiagnosticCode::TruncatedBlockHeader, Severity::Error,
                       cursor_, "fewer than four bytes remain for a block type",
                       result_.blocks.size(), current_section_);
        break;
      }

      if (is_section_header(data_ + cursor_)) {
        if (!parse_section_header()) {
          break;
        }
      } else {
        if (!section_active_) {
          add_diagnostic(
              DiagnosticCode::FirstBlockNotSectionHeader, Severity::Error,
              cursor_, "the first block must be a Section Header Block",
              result_.blocks.size(), kNoIndex);
          break;
        }
        if (!parse_regular_block()) {
          break;
        }
      }
    }

    if (cursor_ == size_ && section_active_) {
      finalize_section(size_);
    }

    return std::move(result_);
  }

 private:
  void add_diagnostic(DiagnosticCode code, Severity severity,
                      std::size_t offset, std::string message,
                      std::size_t block_index, std::size_t section_index) {
    Diagnostic diagnostic;
    diagnostic.severity = severity;
    diagnostic.code = code;
    diagnostic.message = std::move(message);
    diagnostic.offset = offset;
    diagnostic.block_index = block_index;
    diagnostic.section_index = section_index;
    result_.diagnostics.push_back(std::move(diagnostic));
  }

  bool validate_common_block_length(std::uint32_t total_length,
                                    std::size_t offset,
                                    std::size_t block_index,
                                    std::size_t section_index) {
    if (total_length < 12U) {
      add_diagnostic(DiagnosticCode::InvalidBlockLength, Severity::Error,
                     offset + 4U,
                     "Block Total Length is smaller than 12 bytes", block_index,
                     section_index);
      return false;
    }

    if ((total_length & 3U) != 0U) {
      add_diagnostic(DiagnosticCode::UnalignedBlockLength, Severity::Error,
                     offset + 4U,
                     "Block Total Length is not a multiple of four bytes",
                     block_index, section_index);
      return false;
    }

    const std::size_t length = static_cast<std::size_t>(total_length);
    if (length > size_ - offset) {
      add_diagnostic(DiagnosticCode::BlockOutOfBounds, Severity::Error,
                     offset + 4U,
                     "Block Total Length extends beyond the input", block_index,
                     section_index);
      return false;
    }
    return true;
  }

  void validate_trailing_length(std::size_t offset, std::uint32_t total_length,
                                ByteOrder order, std::size_t block_index,
                                std::size_t section_index) {
    const std::size_t trailing_offset =
        offset + static_cast<std::size_t>(total_length) - 4U;
    const std::uint32_t trailing_length =
        read_u32(data_ + trailing_offset, order);
    if (trailing_length != total_length) {
      add_diagnostic(
          DiagnosticCode::TrailingLengthMismatch, Severity::Error,
          trailing_offset,
          "trailing Block Total Length does not match the leading value",
          block_index, section_index);
    }
  }

  void finalize_section(std::size_t next_section_offset) {
    if (!section_active_ || current_section_ == kNoIndex) {
      return;
    }

    SectionInfo& section = result_.sections[current_section_];
    const std::size_t content_start =
        section.header_offset + section.header_block_length;
    section.actual_length =
        static_cast<std::uint64_t>(next_section_offset - content_start);
    section.interface_count = section_interface_count_;

    if (section.declared_length != kUnspecifiedSectionLength &&
        section.declared_length != section.actual_length) {
      add_diagnostic(
          DiagnosticCode::SectionLengthMismatch, Severity::Error,
          section.section_length_offset,
          "Section Length does not equal the bytes through the next SHB or EOF",
          section.header_block_index, current_section_);
    }

    section_active_ = false;
    current_section_ = kNoIndex;
  }

  bool parse_section_header() {
    const std::size_t offset = cursor_;
    const std::size_t block_index = result_.blocks.size();
    const std::size_t new_section_index = result_.sections.size();

    if (section_active_) {
      finalize_section(offset);
    }

    if (size_ - offset < 12U) {
      add_diagnostic(DiagnosticCode::TruncatedSectionHeader, Severity::Error,
                     offset,
                     "Section Header Block is too short to contain a byte-order magic",
                     block_index, kNoIndex);
      return false;
    }

    const std::uint8_t* const block = data_ + offset;
    ByteOrder order = ByteOrder::LittleEndian;
    if (read_u32(block + 8U, ByteOrder::LittleEndian) == kByteOrderMagic) {
      order = ByteOrder::LittleEndian;
    } else if (read_u32(block + 8U, ByteOrder::BigEndian) == kByteOrderMagic) {
      order = ByteOrder::BigEndian;
    } else {
      add_diagnostic(DiagnosticCode::UnknownByteOrderMagic, Severity::Error,
                     offset + 8U,
                     "Section Header Block byte-order magic is unknown",
                     block_index, kNoIndex);
      return false;
    }

    const std::uint32_t total_length = read_u32(block + 4U, order);
    if (!validate_common_block_length(total_length, offset, block_index,
                                      new_section_index)) {
      return false;
    }

    validate_trailing_length(offset, total_length, order, block_index,
                             new_section_index);

    if (total_length < 28U) {
      add_diagnostic(DiagnosticCode::TruncatedSectionHeader, Severity::Error,
                     offset,
                     "Section Header Block is shorter than its fixed fields",
                     block_index, kNoIndex);
      return false;
    }

    const std::uint16_t major = read_u16(block + 12U, order);
    const std::uint16_t minor = read_u16(block + 14U, order);
    const std::uint64_t section_length = read_u64(block + 16U, order);

    BlockInfo block_info;
    block_info.type = kSectionHeaderBlock;
    block_info.index = block_index;
    block_info.offset = offset;
    block_info.total_length = static_cast<std::size_t>(total_length);
    block_info.section_index = new_section_index;
    block_info.byte_order = order;
    result_.blocks.push_back(block_info);

    SectionInfo section;
    section.index = new_section_index;
    section.byte_order = order;
    section.major = major;
    section.minor = minor;
    section.declared_length = section_length;
    section.header_offset = offset;
    section.header_block_index = block_index;
    section.header_block_length = static_cast<std::size_t>(total_length);
    section.section_length_offset = offset + 16U;
    section.block_count = 1U;
    result_.sections.push_back(section);

    current_section_ = new_section_index;
    section_active_ = true;
    current_order_ = order;
    section_content_start_ = offset + static_cast<std::size_t>(total_length);
    section_interface_count_ = 0U;
    last_timestamps_.clear();
    timestamp_seen_.clear();

    if (major != 1U || minor != 0U) {
      add_diagnostic(DiagnosticCode::UnsupportedVersion, Severity::Error,
                     offset + 12U,
                     "unsupported pcapng version; expected 1.0", block_index,
                     current_section_);
    }

    const std::size_t options_begin = offset + 24U;
    const std::size_t options_end =
        offset + static_cast<std::size_t>(total_length) - 4U;
    parse_options(options_begin, options_end, block_index, current_section_);

    cursor_ = section_content_start_;
    return true;
  }

  bool parse_regular_block() {
    const std::size_t offset = cursor_;
    const std::size_t block_index = result_.blocks.size();

    if (size_ - offset < 8U) {
      add_diagnostic(DiagnosticCode::TruncatedBlockHeader, Severity::Error,
                     offset, "fewer than eight bytes remain for a block header",
                     block_index, current_section_);
      return false;
    }

    const std::uint32_t type = read_u32(data_ + offset, current_order_);
    const std::uint32_t total_length =
        read_u32(data_ + offset + 4U, current_order_);
    if (!validate_common_block_length(total_length, offset, block_index,
                                      current_section_)) {
      return false;
    }

    const std::size_t block_end =
        offset + static_cast<std::size_t>(total_length);
    validate_trailing_length(offset, total_length, current_order_, block_index,
                             current_section_);

    BlockInfo block_info;
    block_info.type = type;
    block_info.index = block_index;
    block_info.offset = offset;
    block_info.total_length = static_cast<std::size_t>(total_length);
    block_info.section_index = current_section_;
    block_info.byte_order = current_order_;
    result_.blocks.push_back(block_info);
    ++result_.sections[current_section_].block_count;

    if (!is_known_block_type(type)) {
      add_diagnostic(DiagnosticCode::UnknownBlockType, Severity::Warning,
                     offset,
                     "unknown block type was skipped after boundary validation",
                     block_index, current_section_);
      cursor_ = block_end;
      return true;
    }

    switch (type) {
      case kInterfaceDescriptionBlock:
        parse_interface_description(offset, block_end, total_length,
                                    block_index);
        break;
      case kEnhancedPacketBlock:
        parse_enhanced_packet(offset, block_end, total_length, block_index);
        break;
      case kSimplePacketBlock:
        parse_simple_packet(offset, block_end, total_length, block_index);
        break;
      case kInterfaceStatisticsBlock:
        parse_interface_statistics(offset, block_end, total_length,
                                   block_index);
        break;
      case kNameResolutionBlock:
        parse_name_resolution(offset, block_end, total_length, block_index);
        break;
      default:
        break;
    }

    cursor_ = block_end;
    return true;
  }

  void parse_interface_description(std::size_t offset, std::size_t block_end,
                                   std::uint32_t total_length,
                                   std::size_t block_index) {
    if (total_length < 20U) {
      add_diagnostic(DiagnosticCode::TruncatedInterfaceDescription,
                     Severity::Error, offset,
                     "Interface Description Block is shorter than its fixed fields",
                     block_index, current_section_);
      return;
    }

    const std::uint16_t link_type =
        read_u16(data_ + offset + 8U, current_order_);
    const std::uint16_t reserved =
        read_u16(data_ + offset + 10U, current_order_);
    const std::uint32_t snap_len =
        read_u32(data_ + offset + 12U, current_order_);

    InterfaceInfo interface;
    interface.id = static_cast<std::uint32_t>(section_interface_count_);
    interface.link_type = link_type;
    interface.reserved = reserved;
    interface.snap_len = snap_len;
    interface.block_index = block_index;
    interface.section_index = current_section_;
    result_.interfaces.push_back(interface);
    ++section_interface_count_;
    result_.sections[current_section_].interface_count =
        section_interface_count_;
    last_timestamps_.push_back(0U);
    timestamp_seen_.push_back(false);

    parse_options(offset + 16U, block_end - 4U, block_index, current_section_);
  }

  void parse_enhanced_packet(std::size_t offset, std::size_t block_end,
                             std::uint32_t total_length,
                             std::size_t block_index) {
    if (total_length < 32U) {
      add_diagnostic(DiagnosticCode::TruncatedEnhancedPacket, Severity::Error,
                     offset,
                     "Enhanced Packet Block is shorter than its fixed fields",
                     block_index, current_section_);
      return;
    }

    const std::uint32_t interface_id =
        read_u32(data_ + offset + 8U, current_order_);
    const std::uint64_t timestamp_high =
        static_cast<std::uint64_t>(read_u32(data_ + offset + 12U, current_order_));
    const std::uint64_t timestamp_low =
        static_cast<std::uint64_t>(read_u32(data_ + offset + 16U, current_order_));
    const std::uint32_t captured_length =
        read_u32(data_ + offset + 20U, current_order_);
    const std::uint32_t original_length =
        read_u32(data_ + offset + 24U, current_order_);
    const std::uint64_t timestamp = (timestamp_high << 32U) | timestamp_low;

    const std::size_t interface_index =
        static_cast<std::size_t>(interface_id);
    if (interface_index >= section_interface_count_) {
      add_diagnostic(DiagnosticCode::InterfaceOutOfRange, Severity::Error,
                     offset + 8U,
                     "Enhanced Packet Block Interface ID is not declared in this section",
                     block_index, current_section_);
    }

    if (captured_length > original_length) {
      add_diagnostic(
          DiagnosticCode::CapturedExceedsOriginal, Severity::Error,
          offset + 20U,
          "Captured Packet Length is greater than Original Packet Length",
          block_index, current_section_);
    }

    if (interface_index < section_interface_count_) {
      const std::uint32_t snap_len =
          result_.interfaces[
              result_.interfaces.size() - section_interface_count_ +
              interface_index]
              .snap_len;
      if (snap_len > 0U && captured_length > snap_len) {
        add_diagnostic(
            DiagnosticCode::CapturedExceedsSnapLen, Severity::Error,
            offset + 20U,
            "Captured Packet Length is greater than the Interface SnapLen",
            block_index, current_section_);
      }

      if (timestamp_seen_[interface_index] &&
          timestamp < last_timestamps_[interface_index]) {
        add_diagnostic(DiagnosticCode::TimestampRegression,
                       Severity::Warning, offset + 12U,
                       "packet timestamp regressed relative to the previous packet on this interface",
                       block_index, current_section_);
      }
      last_timestamps_[interface_index] = timestamp;
      timestamp_seen_[interface_index] = true;
    }

    PacketInfo packet;
    packet.block_index = block_index;
    packet.section_index = current_section_;
    packet.interface_id = interface_id;
    packet.timestamp = timestamp;
    packet.captured_length = captured_length;
    packet.original_length = original_length;
    result_.packets.push_back(packet);

    const std::size_t data_offset = offset + 28U;
    const std::size_t options_end = block_end - 4U;
    const std::uint64_t padded_packet_length =
        padded_length(static_cast<std::uint64_t>(captured_length));
    const std::size_t available = options_end - data_offset;
    if (padded_packet_length > static_cast<std::uint64_t>(available)) {
      add_diagnostic(
          DiagnosticCode::PacketDataOverflow, Severity::Error, data_offset,
          "captured packet data and alignment padding exceed the block body",
          block_index, current_section_);
      return;
    }

    const std::size_t options_begin =
        data_offset + static_cast<std::size_t>(padded_packet_length);
    parse_options(options_begin, options_end, block_index, current_section_);
  }

  void parse_simple_packet(std::size_t offset, std::size_t block_end,
                           std::uint32_t total_length,
                           std::size_t block_index) {
    if (total_length < 16U) {
      add_diagnostic(DiagnosticCode::TruncatedSimplePacket, Severity::Error,
                     offset,
                     "Simple Packet Block is shorter than its fixed fields",
                     block_index, current_section_);
      return;
    }
    (void)block_end;
  }

  void parse_interface_statistics(std::size_t offset, std::size_t block_end,
                                  std::uint32_t total_length,
                                  std::size_t block_index) {
    if (total_length < 24U) {
      add_diagnostic(DiagnosticCode::TruncatedInterfaceStatistics,
                     Severity::Error, offset,
                     "Interface Statistics Block is shorter than its fixed fields",
                     block_index, current_section_);
      return;
    }

    const std::uint32_t interface_id =
        read_u32(data_ + offset + 8U, current_order_);
    if (static_cast<std::size_t>(interface_id) >= section_interface_count_) {
      add_diagnostic(
          DiagnosticCode::InterfaceOutOfRange, Severity::Error, offset + 8U,
          "Interface Statistics Block Interface ID is not declared in this section",
          block_index, current_section_);
    }

    parse_options(offset + 20U, block_end - 4U, block_index,
                  current_section_);
  }

  void parse_name_resolution(std::size_t offset, std::size_t block_end,
                             std::uint32_t total_length,
                             std::size_t block_index) {
    if (total_length < 16U) {
      add_diagnostic(DiagnosticCode::TruncatedNameResolution, Severity::Error,
                     offset,
                     "Name Resolution Block is shorter than its fixed fields",
                     block_index, current_section_);
      return;
    }

    const std::size_t records_begin = offset + 12U;
    const std::size_t options_end = block_end - 4U;
    std::size_t record_cursor = records_begin;
    bool records_ended = false;

    while (record_cursor < options_end) {
      if (options_end - record_cursor < 4U) {
        add_diagnostic(DiagnosticCode::InvalidNameResolutionRecord,
                       Severity::Error, record_cursor,
                       "truncated Name Resolution Block record header",
                       block_index, current_section_);
        return;
      }

      const std::uint16_t record_type =
          read_u16(data_ + record_cursor, current_order_);
      const std::uint16_t record_length =
          read_u16(data_ + record_cursor + 2U, current_order_);
      if (record_type == 0U) {
        if (record_length != 0U) {
          add_diagnostic(
              DiagnosticCode::InvalidNameResolutionRecord, Severity::Error,
              record_cursor,
              "Name Resolution Block end record must have length zero",
              block_index, current_section_);
          return;
        }
        record_cursor += 4U;
        records_ended = true;
        break;
      }

      const std::uint64_t padded_record_length =
          padded_length(static_cast<std::uint64_t>(record_length));
      const std::size_t available = options_end - record_cursor - 4U;
      if (padded_record_length > static_cast<std::uint64_t>(available)) {
        add_diagnostic(
            DiagnosticCode::InvalidNameResolutionRecord, Severity::Error,
            record_cursor,
            "Name Resolution Block record length exceeds the record area",
            block_index, current_section_);
        return;
      }
      record_cursor +=
          4U + static_cast<std::size_t>(padded_record_length);
    }

    if (!records_ended && options_end != records_begin) {
      add_diagnostic(
          DiagnosticCode::MissingNameResolutionRecordEnd, Severity::Error,
          records_begin,
          "Name Resolution Block records are not terminated by record type 0 / length 0",
          block_index, current_section_);
      return;
    }

    parse_options(record_cursor, options_end, block_index, current_section_);
  }

  void parse_options(std::size_t begin, std::size_t end,
                     std::size_t block_index, std::size_t section_index) {
    if (begin == end) {
      return;
    }

    std::size_t option_cursor = begin;
    while (option_cursor < end) {
      if (end - option_cursor < 4U) {
        add_diagnostic(DiagnosticCode::OptionTruncated, Severity::Error,
                       option_cursor,
                       "truncated option header at the end of the options area",
                       block_index, section_index);
        return;
      }

      const std::uint16_t code =
          read_u16(data_ + option_cursor, current_order_);
      const std::uint16_t length =
          read_u16(data_ + option_cursor + 2U, current_order_);

      if (code == 0U) {
        if (length != 0U) {
          add_diagnostic(
              DiagnosticCode::InvalidEndOfOptions, Severity::Error,
              option_cursor,
              "opt_endofopt must have a zero option length", block_index,
              section_index);
          return;
        }
        if (option_cursor + 4U != end) {
          add_diagnostic(
              DiagnosticCode::TrailingBytesAfterOptions, Severity::Error,
              option_cursor + 4U,
              "bytes remain after opt_endofopt in the block body", block_index,
              section_index);
        }
        return;
      }

      const std::uint64_t padded_option_length =
          padded_length(static_cast<std::uint64_t>(length));
      const std::size_t available = end - option_cursor - 4U;
      if (padded_option_length > static_cast<std::uint64_t>(available)) {
        add_diagnostic(
            DiagnosticCode::OptionLengthOverflow, Severity::Error,
            option_cursor,
            "option length and alignment padding exceed the options area",
            block_index, section_index);
        return;
      }

      OptionInfo option;
      option.code = code;
      option.length = length;
      option.header_offset = option_cursor;
      option.value_offset = option_cursor + 4U;
      option.block_index = block_index;
      option.section_index = section_index;
      result_.options.push_back(option);

      option_cursor +=
          4U + static_cast<std::size_t>(padded_option_length);
    }

    add_diagnostic(DiagnosticCode::MissingEndOfOptions, Severity::Error, begin,
                   "option list is not terminated by opt_endofopt",
                   block_index, section_index);
  }

  const std::uint8_t* data_;
  std::size_t size_;
  AuditResult result_;
  std::size_t cursor_ = 0U;
  std::size_t current_section_ = kNoIndex;
  ByteOrder current_order_ = ByteOrder::LittleEndian;
  bool section_active_ = false;
  std::size_t section_content_start_ = 0U;
  std::size_t section_interface_count_ = 0U;
  std::vector<std::uint64_t> last_timestamps_;
  std::vector<bool> timestamp_seen_;
};

}  // namespace

bool AuditResult::ok() const noexcept {
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.severity == Severity::Error) {
      return false;
    }
  }
  return true;
}

bool AuditResult::clean() const noexcept { return diagnostics.empty(); }

std::size_t AuditResult::error_count() const noexcept {
  std::size_t count = 0U;
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.severity == Severity::Error) {
      ++count;
    }
  }
  return count;
}

std::size_t AuditResult::warning_count() const noexcept {
  std::size_t count = 0U;
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.severity == Severity::Warning) {
      ++count;
    }
  }
  return count;
}

AuditResult audit_pcapng(const std::uint8_t* data, std::size_t size) {
  Parser parser(data, size);
  return parser.run();
}

AuditResult audit_pcapng(const std::vector<std::uint8_t>& data) {
  return audit_pcapng(data.data(), data.size());
}

const char* to_string(DiagnosticCode code) noexcept {
  switch (code) {
    case DiagnosticCode::EmptyInput:
      return "empty_input";
    case DiagnosticCode::NullInput:
      return "null_input";
    case DiagnosticCode::FirstBlockNotSectionHeader:
      return "first_block_not_section_header";
    case DiagnosticCode::TruncatedBlockHeader:
      return "truncated_block_header";
    case DiagnosticCode::UnknownBlockType:
      return "unknown_block_type";
    case DiagnosticCode::UnknownByteOrderMagic:
      return "unknown_byte_order_magic";
    case DiagnosticCode::UnsupportedVersion:
      return "unsupported_version";
    case DiagnosticCode::InvalidBlockLength:
      return "invalid_block_length";
    case DiagnosticCode::UnalignedBlockLength:
      return "unaligned_block_length";
    case DiagnosticCode::BlockOutOfBounds:
      return "block_out_of_bounds";
    case DiagnosticCode::TrailingLengthMismatch:
      return "trailing_length_mismatch";
    case DiagnosticCode::SectionLengthMismatch:
      return "section_length_mismatch";
    case DiagnosticCode::TruncatedSectionHeader:
      return "truncated_section_header";
    case DiagnosticCode::TruncatedInterfaceDescription:
      return "truncated_interface_description";
    case DiagnosticCode::TruncatedEnhancedPacket:
      return "truncated_enhanced_packet";
    case DiagnosticCode::TruncatedSimplePacket:
      return "truncated_simple_packet";
    case DiagnosticCode::TruncatedInterfaceStatistics:
      return "truncated_interface_statistics";
    case DiagnosticCode::TruncatedNameResolution:
      return "truncated_name_resolution";
    case DiagnosticCode::InvalidNameResolutionRecord:
      return "invalid_name_resolution_record";
    case DiagnosticCode::MissingNameResolutionRecordEnd:
      return "missing_name_resolution_record_end";
    case DiagnosticCode::OptionTruncated:
      return "option_truncated";
    case DiagnosticCode::OptionLengthOverflow:
      return "option_length_overflow";
    case DiagnosticCode::MissingEndOfOptions:
      return "missing_end_of_options";
    case DiagnosticCode::InvalidEndOfOptions:
      return "invalid_end_of_options";
    case DiagnosticCode::TrailingBytesAfterOptions:
      return "trailing_bytes_after_options";
    case DiagnosticCode::InterfaceOutOfRange:
      return "interface_out_of_range";
    case DiagnosticCode::CapturedExceedsOriginal:
      return "captured_exceeds_original";
    case DiagnosticCode::CapturedExceedsSnapLen:
      return "captured_exceeds_snaplen";
    case DiagnosticCode::PacketDataOverflow:
      return "packet_data_overflow";
    case DiagnosticCode::TimestampRegression:
      return "timestamp_regression";
  }
  return "unknown";
}

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::Warning:
      return "warning";
    case Severity::Error:
      return "error";
  }
  return "unknown";
}

const char* to_string(ByteOrder byte_order) noexcept {
  switch (byte_order) {
    case ByteOrder::LittleEndian:
      return "little-endian";
    case ByteOrder::BigEndian:
      return "big-endian";
  }
  return "unknown";
}

}  // namespace pcapng_audit
