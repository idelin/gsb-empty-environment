#include "dexaudit/dex_audit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dexaudit {

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::TruncatedInput:
      return "TRUNCATED_INPUT";
    case ErrorCode::BadMagic:
      return "BAD_MAGIC";
    case ErrorCode::UnsupportedDexVersion:
      return "UNSUPPORTED_DEX_VERSION";
    case ErrorCode::BadEndianTag:
      return "BAD_ENDIAN_TAG";
    case ErrorCode::BadHeaderSize:
      return "BAD_HEADER_SIZE";
    case ErrorCode::FileSizeMismatch:
      return "FILE_SIZE_MISMATCH";
    case ErrorCode::BadChecksum:
      return "BAD_CHECKSUM";
    case ErrorCode::BadSignature:
      return "BAD_SIGNATURE";
    case ErrorCode::BadLinkSection:
      return "BAD_LINK_SECTION";
    case ErrorCode::BadDataSection:
      return "BAD_DATA_SECTION";
    case ErrorCode::MisalignedOffset:
      return "MISALIGNED_OFFSET";
    case ErrorCode::TableCountOverflow:
      return "TABLE_COUNT_OVERFLOW";
    case ErrorCode::TableOutOfBounds:
      return "TABLE_OUT_OF_BOUNDS";
    case ErrorCode::TableOverlap:
      return "TABLE_OVERLAP";
    case ErrorCode::BadMapList:
      return "BAD_MAP_LIST";
    case ErrorCode::MapOutOfBounds:
      return "MAP_OUT_OF_BOUNDS";
    case ErrorCode::DuplicateMapType:
      return "DUPLICATE_MAP_TYPE";
    case ErrorCode::MapHeaderMismatch:
      return "MAP_HEADER_MISMATCH";
    case ErrorCode::MapListMismatch:
      return "MAP_LIST_MISMATCH";
    case ErrorCode::SectionOutOfData:
      return "SECTION_OUT_OF_DATA";
    case ErrorCode::SectionOverlap:
      return "SECTION_OVERLAP";
    case ErrorCode::InvalidLeb128:
      return "INVALID_LEB128";
    case ErrorCode::InvalidMutf8:
      return "INVALID_MUTF8";
    case ErrorCode::StringLengthMismatch:
      return "STRING_LENGTH_MISMATCH";
    case ErrorCode::InvalidStringData:
      return "INVALID_STRING_DATA";
    case ErrorCode::InvalidIndex:
      return "INVALID_INDEX";
    case ErrorCode::BadClassData:
      return "BAD_CLASS_DATA";
    case ErrorCode::BadCodeItem:
      return "BAD_CODE_ITEM";
    case ErrorCode::RegisterSizeMismatch:
      return "REGISTER_SIZE_MISMATCH";
    case ErrorCode::InsnsOutOfBounds:
      return "INSNS_OUT_OF_BOUNDS";
    case ErrorCode::BadTryItem:
      return "BAD_TRY_ITEM";
    case ErrorCode::BadExceptionHandler:
      return "BAD_EXCEPTION_HANDLER";
    case ErrorCode::DiagnosticLimit:
      return "DIAGNOSTIC_LIMIT";
  }
  return "UNKNOWN";
}

namespace {

constexpr std::uint16_t kMapHeader = 0x0000U;
constexpr std::uint16_t kMapStringId = 0x0001U;
constexpr std::uint16_t kMapTypeId = 0x0002U;
constexpr std::uint16_t kMapProtoId = 0x0003U;
constexpr std::uint16_t kMapFieldId = 0x0004U;
constexpr std::uint16_t kMapMethodId = 0x0005U;
constexpr std::uint16_t kMapClassDef = 0x0006U;
constexpr std::uint16_t kMapStringData = 0x0007U;
constexpr std::uint16_t kMapTypeList = 0x0008U;
constexpr std::uint16_t kMapClassData = 0x000bU;
constexpr std::uint16_t kMapCodeItem = 0x000cU;
constexpr std::uint16_t kMapList = 0x1000U;
constexpr std::uint32_t kNoIndex = 0xffffffffU;
constexpr std::size_t kMapItemSize = 12U;

struct Header {
  std::uint32_t checksum{0U};
  std::array<std::uint8_t, 20U> signature{};
  std::uint32_t file_size{0U};
  std::uint32_t header_size{0U};
  std::uint32_t endian_tag{0U};
  std::uint32_t link_size{0U};
  std::uint32_t link_off{0U};
  std::uint32_t map_off{0U};
  std::uint32_t string_ids_size{0U};
  std::uint32_t string_ids_off{0U};
  std::uint32_t type_ids_size{0U};
  std::uint32_t type_ids_off{0U};
  std::uint32_t proto_ids_size{0U};
  std::uint32_t proto_ids_off{0U};
  std::uint32_t field_ids_size{0U};
  std::uint32_t field_ids_off{0U};
  std::uint32_t method_ids_size{0U};
  std::uint32_t method_ids_off{0U};
  std::uint32_t class_defs_size{0U};
  std::uint32_t class_defs_off{0U};
  std::uint32_t data_size{0U};
  std::uint32_t data_off{0U};
};

struct Table {
  const char* name{""};
  std::uint32_t count{0U};
  std::uint32_t offset{0U};
  std::size_t bytes{0U};
  bool bounds_ok{false};
};

struct MapItem {
  std::uint16_t type{0U};
  std::uint16_t unused{0U};
  std::uint32_t size{0U};
  std::uint32_t offset{0U};
  std::size_t entry_offset{0U};
};

struct Section {
  std::size_t begin{0U};
  std::size_t end{0U};
  std::string label;
};

struct TryEntry {
  std::size_t offset{0U};
  std::uint32_t start_addr{0U};
  std::uint16_t insn_count{0U};
  std::uint16_t handler_off{0U};
};

bool range_within(std::size_t begin, std::size_t length, std::size_t limit) noexcept {
  return begin <= limit && length <= limit - begin;
}

bool ranges_overlap(std::size_t first_begin, std::size_t first_end, std::size_t second_begin,
                    std::size_t second_end) noexcept {
  return first_begin < second_end && second_begin < first_end;
}

bool checked_product(std::uint32_t left, std::size_t right, std::size_t& result) noexcept {
  if (left == 0U || right == 0U) {
    result = 0U;
    return true;
  }
  const std::size_t converted = static_cast<std::size_t>(left);
  if (converted > std::numeric_limits<std::size_t>::max() / right) {
    return false;
  }
  result = converted * right;
  return true;
}

bool checked_add(std::size_t left, std::size_t right, std::size_t& result) noexcept {
  if (right > std::numeric_limits<std::size_t>::max() - left) {
    return false;
  }
  result = left + right;
  return true;
}

std::string hex_u32(std::uint32_t value) {
  constexpr std::array<char, 16U> digits = {'0', '1', '2', '3', '4', '5', '6', '7',
                                            '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  std::string output;
  output.reserve(6U);
  output += "0x";
  bool started = false;
  for (std::uint32_t shift_index = 0U; shift_index < 8U; ++shift_index) {
    const std::uint32_t shift = 28U - (4U * shift_index);
    const std::uint32_t digit_value = (value >> shift) & 0x0fU;
    if (!started && digit_value == 0U && shift_index != 7U) {
      continue;
    }
    started = true;
    output.push_back(digits[static_cast<std::size_t>(digit_value)]);
  }
  return output;
}

std::string digest_hex(const Sha1Digest& digest) {
  std::string output;
  output.reserve(40U);
  for (std::uint8_t byte : digest.bytes) {
    const std::uint32_t high = static_cast<std::uint32_t>(byte >> 4U);
    const std::uint32_t low = static_cast<std::uint32_t>(byte & 0x0fU);
    constexpr std::array<char, 16U> digits = {'0', '1', '2', '3', '4', '5', '6', '7',
                                              '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    output.push_back(digits[static_cast<std::size_t>(high)]);
    output.push_back(digits[static_cast<std::size_t>(low)]);
  }
  return output;
}

bool scan_mutf8(const std::uint8_t* data, std::size_t size, std::size_t& code_units,
                std::size_t& terminator, const char*& reason) noexcept {
  code_units = 0U;
  terminator = 0U;
  std::size_t position = 0U;
  while (position < size) {
    const std::uint8_t lead = data[position];
    if (lead == 0U) {
      terminator = position;
      return true;
    }
    if (lead < 0x80U) {
      ++code_units;
      ++position;
      continue;
    }
    if (lead <= 0xbfU) {
      reason = "unexpected UTF-8 continuation byte";
      return false;
    }
    if (lead <= 0xdfU) {
      if (position + 1U >= size) {
        reason = "truncated two-byte sequence";
        return false;
      }
      const std::uint8_t second = data[position + 1U];
      if ((second & 0xc0U) != 0x80U) {
        reason = "invalid two-byte continuation";
        return false;
      }
      if ((lead == 0xc0U && second != 0x80U) || lead == 0xc1U) {
        reason = "overlong two-byte sequence";
        return false;
      }
      ++code_units;
      position += 2U;
      continue;
    }
    if (lead <= 0xefU) {
      if (position + 2U >= size) {
        reason = "truncated three-byte sequence";
        return false;
      }
      const std::uint8_t second = data[position + 1U];
      const std::uint8_t third = data[position + 2U];
      if ((second & 0xc0U) != 0x80U || (third & 0xc0U) != 0x80U) {
        reason = "invalid three-byte continuation";
        return false;
      }
      if (lead == 0xe0U && second < 0xa0U) {
        reason = "overlong three-byte sequence";
        return false;
      }
      ++code_units;
      position += 3U;
      continue;
    }
    reason = "four-byte and invalid UTF-8 sequences are not valid MUTF-8";
    return false;
  }
  reason = "missing NUL terminator";
  return false;
}

class Auditor {
 public:
  Auditor(const std::uint8_t* data, std::size_t size) noexcept
      : data_(data), size_(size) {}

  AuditResult run();

 private:
  void add(ErrorCode code, std::size_t offset, std::string message);
  bool read_u16(std::size_t offset, std::uint16_t& value) const noexcept;
  bool read_u32(std::size_t offset, std::uint32_t& value) const noexcept;
  bool in_file(std::size_t offset, std::size_t length) const noexcept;
  bool in_data(std::size_t offset, std::size_t length) const noexcept;
  void register_section(std::size_t begin, std::size_t length, std::string label,
                        ErrorCode bounds_code, bool require_data);

  void parse_header();
  void check_header_identity();
  void check_integrity();
  void check_link_and_data();
  void validate_table(Table& table, std::size_t item_size);
  void validate_core_tables();
  void check_core_table_overlaps();

  void parse_map_list();
  void check_map_consistency();
  const MapItem* find_map_item(std::uint16_t type) const noexcept;
  void check_variable_map_section(std::uint16_t type, const char* name,
                                  const std::unordered_set<std::uint32_t>& observed);

  void validate_string_ids();
  void validate_type_ids();
  void validate_proto_ids();
  void validate_field_ids();
  void validate_method_ids();
  void validate_class_defs();

  void validate_string_data(std::uint32_t offset, std::uint32_t string_index);
  bool parse_type_list(std::uint32_t offset, const char* owner);
  bool parse_class_data(std::uint32_t offset, std::uint32_t class_index);
  bool parse_code_item(std::uint32_t offset, std::uint32_t method_index);

  bool read_uleb(std::size_t& position, std::size_t end, const char* context,
                 std::uint32_t& value);
  bool read_sleb(std::size_t& position, std::size_t end, const char* context,
                 std::int32_t& value);
  bool check_data_reference(std::uint32_t offset, const char* label, std::uint32_t alignment);
  void check_reference_alignment(std::uint32_t offset, const char* label, std::uint32_t alignment);
  void check_sections_for_overlap();

  const std::uint8_t* data_{nullptr};
  std::size_t size_{0U};
  std::size_t file_end_{0U};
  std::size_t data_off_{0U};
  std::size_t data_end_{0U};
  bool data_layout_ok_{false};
  Header header_{};
  Table strings_{"string_ids", 0U, 0U, 0U, false};
  Table types_{"type_ids", 0U, 0U, 0U, false};
  Table protos_{"proto_ids", 0U, 0U, 0U, false};
  Table fields_{"field_ids", 0U, 0U, 0U, false};
  Table methods_{"method_ids", 0U, 0U, 0U, false};
  Table classes_{"class_defs", 0U, 0U, 0U, false};
  std::vector<MapItem> map_items_;
  std::vector<Section> sections_;
  AuditResult result_;
  std::unordered_set<std::uint32_t> observed_strings_;
  std::unordered_set<std::uint32_t> observed_type_lists_;
  std::unordered_set<std::uint32_t> observed_class_data_;
  std::unordered_set<std::uint32_t> observed_code_items_;
};

void Auditor::add(ErrorCode code, std::size_t offset, std::string message) {
  if (result_.diagnostics.size() >= kMaxDiagnostics - 1U) {
    if (!result_.diagnostics_truncated) {
      result_.diagnostics_truncated = true;
      result_.diagnostics.push_back(
          Diagnostic{ErrorCode::DiagnosticLimit, offset, "diagnostic limit reached"});
    }
    return;
  }
  result_.diagnostics.push_back(Diagnostic{code, offset, std::move(message)});
}

bool Auditor::read_u16(std::size_t offset, std::uint16_t& value) const noexcept {
  if (!range_within(offset, 2U, size_)) {
    return false;
  }
  value = static_cast<std::uint16_t>(
      static_cast<std::uint32_t>(data_[offset]) |
      (static_cast<std::uint32_t>(data_[offset + 1U]) << 8U));
  return true;
}

bool Auditor::read_u32(std::size_t offset, std::uint32_t& value) const noexcept {
  if (!range_within(offset, 4U, size_)) {
    return false;
  }
  value = static_cast<std::uint32_t>(data_[offset]) |
          (static_cast<std::uint32_t>(data_[offset + 1U]) << 8U) |
          (static_cast<std::uint32_t>(data_[offset + 2U]) << 16U) |
          (static_cast<std::uint32_t>(data_[offset + 3U]) << 24U);
  return true;
}

bool Auditor::in_file(std::size_t offset, std::size_t length) const noexcept {
  return range_within(offset, length, file_end_);
}

bool Auditor::in_data(std::size_t offset, std::size_t length) const noexcept {
  return data_layout_ok_ && range_within(offset, length, data_end_) &&
         offset >= data_off_;
}

void Auditor::register_section(std::size_t begin, std::size_t length, std::string label,
                               ErrorCode bounds_code, bool require_data) {
  if (length == 0U) {
    return;
  }
  if (!in_file(begin, length)) {
    add(bounds_code, begin, label + " extends beyond the declared DEX file");
    return;
  }
  if (require_data && !in_data(begin, length)) {
    add(ErrorCode::SectionOutOfData, begin, label + " is outside the data section");
    return;
  }
  sections_.push_back(Section{begin, begin + length, std::move(label)});
}

void Auditor::parse_header() {
  read_u32(8U, header_.checksum);
  for (std::size_t i = 0U; i < header_.signature.size(); ++i) {
    header_.signature[i] = data_[12U + i];
  }
  read_u32(32U, header_.file_size);
  read_u32(36U, header_.header_size);
  read_u32(40U, header_.endian_tag);
  read_u32(44U, header_.link_size);
  read_u32(48U, header_.link_off);
  read_u32(52U, header_.map_off);
  read_u32(56U, header_.string_ids_size);
  read_u32(60U, header_.string_ids_off);
  read_u32(64U, header_.type_ids_size);
  read_u32(68U, header_.type_ids_off);
  read_u32(72U, header_.proto_ids_size);
  read_u32(76U, header_.proto_ids_off);
  read_u32(80U, header_.field_ids_size);
  read_u32(84U, header_.field_ids_off);
  read_u32(88U, header_.method_ids_size);
  read_u32(92U, header_.method_ids_off);
  read_u32(96U, header_.class_defs_size);
  read_u32(100U, header_.class_defs_off);
  read_u32(104U, header_.data_size);
  read_u32(108U, header_.data_off);
}

void Auditor::check_header_identity() {
  bool prefix_ok = data_[0] == 'd' && data_[1] == 'e' && data_[2] == 'x' &&
                   data_[3] == '\n';
  const bool version_terminator_ok = data_[7] == 0U;
  const char first_digit = static_cast<char>(data_[4]);
  const char second_digit = static_cast<char>(data_[5]);
  const char third_digit = static_cast<char>(data_[6]);
  const int version = (static_cast<int>(first_digit) - static_cast<int>('0')) * 100 +
                      (static_cast<int>(second_digit) - static_cast<int>('0')) * 10 +
                      (static_cast<int>(third_digit) - static_cast<int>('0'));
  const bool digits_ok = first_digit >= '0' && first_digit <= '9' &&
                         second_digit >= '0' && second_digit <= '9' &&
                         third_digit >= '0' && third_digit <= '9';
  if (!prefix_ok || !version_terminator_ok) {
    add(ErrorCode::BadMagic, 0U,
        "DEX magic must be 'dex\\nVVV\\0' with a supported version");
  } else if (!digits_ok || version < 35 || version > 41) {
    add(ErrorCode::UnsupportedDexVersion, 4U,
        "supported DEX versions are 035 through 041");
  }
  if (header_.endian_tag != kDexEndianTag) {
    add(ErrorCode::BadEndianTag, 40U,
        "endian_tag must be 0x12345678, found " + hex_u32(header_.endian_tag));
  }
  if (header_.header_size != kDexHeaderSize) {
    add(ErrorCode::BadHeaderSize, 36U,
        "header_size must be 112, found " + std::to_string(header_.header_size));
  }
}

void Auditor::check_integrity() {
  const std::uint64_t actual_size = static_cast<std::uint64_t>(size_);
  const std::uint64_t declared_size = static_cast<std::uint64_t>(header_.file_size);
  if (actual_size != declared_size) {
    add(ErrorCode::FileSizeMismatch, 32U,
        "header file_size=" + std::to_string(declared_size) +
            " but input length=" + std::to_string(actual_size));
  }

  file_end_ = header_.file_size <= size_ ? static_cast<std::size_t>(header_.file_size) : size_;

  if (header_.file_size >= 12U && header_.file_size <= size_) {
    const std::uint32_t computed =
        adler32(data_ + 12U, static_cast<std::size_t>(header_.file_size) - 12U);
    if (computed != header_.checksum) {
      add(ErrorCode::BadChecksum, 8U,
          "Adler-32 mismatch: header=" + hex_u32(header_.checksum) +
              ", recomputed=" + hex_u32(computed));
    }
  }

  if (header_.file_size >= 32U && header_.file_size <= size_) {
    Sha1Digest computed = sha1(data_ + 32U, static_cast<std::size_t>(header_.file_size) - 32U);
    Sha1Digest declared;
    declared.bytes = header_.signature;
    if (computed != declared) {
      add(ErrorCode::BadSignature, 12U,
          "SHA-1 mismatch: header=" + digest_hex(declared) +
              ", recomputed=" + digest_hex(computed));
    }
  }
}

void Auditor::check_link_and_data() {
  register_section(0U, kDexHeaderSize, "header",
                   ErrorCode::TableOutOfBounds, false);

  const bool data_end_is_aligned = (header_.data_off % 4U) == 0U;
  if (!data_end_is_aligned) {
    add(ErrorCode::MisalignedOffset, 108U, "data_off must be 4-byte aligned");
  }
  if (header_.data_off < kDexHeaderSize) {
    add(ErrorCode::BadDataSection, 108U, "data_off overlaps the 112-byte header");
  }
  if (header_.data_off > file_end_) {
    add(ErrorCode::BadDataSection, 108U, "data_off is beyond the DEX file");
  } else {
    const std::size_t data_offset = static_cast<std::size_t>(header_.data_off);
    const bool size_fits =
        static_cast<std::size_t>(header_.data_size) <= file_end_ - data_offset;
    if (!size_fits) {
      add(ErrorCode::BadDataSection, 104U, "data_size extends beyond the DEX file");
    } else {
      data_off_ = data_offset;
      data_end_ = data_offset + static_cast<std::size_t>(header_.data_size);
      data_layout_ok_ = true;
      if (data_end_ != file_end_) {
        add(ErrorCode::BadDataSection, 104U,
            "data_off + data_size must equal file_size; unaccounted bytes remain");
      }
    }
  }

  if (header_.link_size != 0U || header_.link_off != 0U) {
    if (header_.link_size == 0U || header_.link_off == 0U) {
      add(ErrorCode::BadLinkSection, 44U,
          "link_size and link_off must both be zero or both be non-zero");
    } else {
      check_reference_alignment(header_.link_off, "link section", 4U);
      const std::size_t link_off = static_cast<std::size_t>(header_.link_off);
      const std::size_t link_size = static_cast<std::size_t>(header_.link_size);
      if (!in_file(link_off, link_size)) {
        add(ErrorCode::BadLinkSection, 48U, "link section is outside the DEX file");
      } else {
        if (link_off < kDexHeaderSize) {
          add(ErrorCode::BadLinkSection, 48U, "link section overlaps the DEX header");
        }
        if (data_layout_ok_ && link_off + link_size > data_off_) {
          add(ErrorCode::BadLinkSection, 48U, "link section overlaps the data section");
        }
        sections_.push_back(Section{link_off, link_off + link_size, "link"});
      }
    }
  }
}

void Auditor::validate_table(Table& table, std::size_t item_size) {
  table.bounds_ok = false;
  table.bytes = 0U;

  if ((table.offset % 4U) != 0U) {
    add(ErrorCode::MisalignedOffset, table.offset,
        std::string(table.name) + " offset must be 4-byte aligned");
  }
  if (static_cast<std::size_t>(table.offset) > file_end_) {
    add(ErrorCode::TableOutOfBounds, table.offset,
        std::string(table.name) + " offset is beyond the DEX file");
    return;
  }
  if (!checked_product(table.count, item_size, table.bytes)) {
    add(ErrorCode::TableCountOverflow, table.offset,
        std::string(table.name) + " count multiplication overflows");
    return;
  }
  const std::size_t offset = static_cast<std::size_t>(table.offset);
  if (!in_file(offset, table.bytes)) {
    add(ErrorCode::TableOutOfBounds, table.offset,
        std::string(table.name) + " table extends beyond the DEX file");
    return;
  }
  table.bounds_ok = true;

  if (table.bytes != 0U) {
    if (data_layout_ok_ && offset + table.bytes > data_off_) {
      add(ErrorCode::TableOutOfBounds, table.offset,
          std::string(table.name) + " overlaps or follows the data section start");
    }
    register_section(offset, table.bytes, table.name, ErrorCode::TableOutOfBounds, false);
  }
}

void Auditor::validate_core_tables() {
  strings_.count = header_.string_ids_size;
  strings_.offset = header_.string_ids_off;
  validate_table(strings_, 4U);

  types_.count = header_.type_ids_size;
  types_.offset = header_.type_ids_off;
  validate_table(types_, 4U);

  protos_.count = header_.proto_ids_size;
  protos_.offset = header_.proto_ids_off;
  validate_table(protos_, 12U);

  fields_.count = header_.field_ids_size;
  fields_.offset = header_.field_ids_off;
  validate_table(fields_, 8U);

  methods_.count = header_.method_ids_size;
  methods_.offset = header_.method_ids_off;
  validate_table(methods_, 8U);

  classes_.count = header_.class_defs_size;
  classes_.offset = header_.class_defs_off;
  validate_table(classes_, 32U);
}

void Auditor::check_core_table_overlaps() {
  struct NamedRange {
    std::size_t begin;
    std::size_t end;
    const char* name;
  };
  std::vector<NamedRange> ranges;
  ranges.push_back(NamedRange{0U, kDexHeaderSize, "header"});
  const Table* tables[] = {&strings_, &types_, &protos_, &fields_, &methods_, &classes_};
  for (const Table* table : tables) {
    if (table->bounds_ok && table->bytes != 0U) {
      ranges.push_back(NamedRange{static_cast<std::size_t>(table->offset),
                                  static_cast<std::size_t>(table->offset) + table->bytes,
                                  table->name});
    }
  }
  if (header_.link_size != 0U && header_.link_off != 0U &&
      in_file(static_cast<std::size_t>(header_.link_off),
              static_cast<std::size_t>(header_.link_size))) {
    const std::size_t begin = static_cast<std::size_t>(header_.link_off);
    ranges.push_back(NamedRange{begin,
                                begin + static_cast<std::size_t>(header_.link_size), "link"});
  }

  for (std::size_t i = 0U; i < ranges.size(); ++i) {
    for (std::size_t j = i + 1U; j < ranges.size(); ++j) {
      if (ranges_overlap(ranges[i].begin, ranges[i].end, ranges[j].begin,
                         ranges[j].end)) {
        add(ErrorCode::TableOverlap, ranges[j].begin,
            std::string("core range overlap between ") + ranges[i].name + " and " +
                ranges[j].name);
      }
    }
  }
}

void Auditor::parse_map_list() {
  const std::uint32_t map_off = header_.map_off;
  if (map_off == 0U) {
    add(ErrorCode::BadMapList, 52U, "map_off is zero; map_list is required");
    return;
  }
  if ((map_off % 4U) != 0U) {
    add(ErrorCode::MisalignedOffset, 52U, "map_off must be 4-byte aligned");
  }
  if (!data_layout_ok_ ||
      static_cast<std::size_t>(map_off) < data_off_ ||
      static_cast<std::size_t>(map_off) >= data_end_) {
    add(ErrorCode::MapOutOfBounds, 52U, "map_list is outside the data section");
    return;
  }

  std::uint32_t map_size = 0U;
  if (!read_u32(static_cast<std::size_t>(map_off), map_size)) {
    add(ErrorCode::BadMapList, map_off, "map_list size field is truncated");
    return;
  }
  if (map_size == 0U) {
    add(ErrorCode::BadMapList, map_off, "map_list must contain at least the header item");
  }
  std::size_t items_bytes = 0U;
  if (!checked_product(map_size, kMapItemSize, items_bytes)) {
    add(ErrorCode::BadMapList, map_off, "map_list item count multiplication overflows");
    return;
  }
  std::size_t map_bytes = 0U;
  if (!checked_add(4U, items_bytes, map_bytes)) {
    add(ErrorCode::BadMapList, map_off, "map_list byte size overflows");
    return;
  }
  const std::size_t map_begin = static_cast<std::size_t>(map_off);
  if (!in_file(map_begin, map_bytes) || !in_data(map_begin, map_bytes)) {
    add(ErrorCode::MapOutOfBounds, map_off, "map_list extends beyond the data section");
    return;
  }
  register_section(map_begin, map_bytes, "map_list", ErrorCode::MapOutOfBounds, true);

  std::unordered_set<std::uint16_t> seen_types;
  std::unordered_set<std::uint32_t> seen_offsets;
  for (std::uint32_t index = 0U; index < map_size; ++index) {
    const std::size_t entry_offset =
        map_begin + 4U + (static_cast<std::size_t>(index) * kMapItemSize);
    MapItem item;
    item.entry_offset = entry_offset;
    if (!read_u16(entry_offset, item.type) ||
        !read_u16(entry_offset + 2U, item.unused) ||
        !read_u32(entry_offset + 4U, item.size) ||
        !read_u32(entry_offset + 8U, item.offset)) {
      add(ErrorCode::BadMapList, entry_offset, "truncated map_item");
      return;
    }
    if (item.unused != 0U) {
      add(ErrorCode::BadMapList, entry_offset + 2U, "map_item unused field must be zero");
    }
    if (!seen_types.insert(item.type).second) {
      add(ErrorCode::DuplicateMapType, entry_offset,
          "duplicate map_item type " + hex_u32(item.type));
    }

    if (item.size != 0U) {
      if (!seen_offsets.insert(item.offset).second) {
        add(ErrorCode::SectionOverlap, entry_offset + 8U,
            "multiple non-empty map_items share offset " + hex_u32(item.offset));
      }
      if (item.type >= kMapStringData) {
        if (!data_layout_ok_ ||
            static_cast<std::size_t>(item.offset) < data_off_ ||
            static_cast<std::size_t>(item.offset) >= data_end_) {
          add(ErrorCode::MapOutOfBounds, entry_offset + 8U,
              "map_item data section begins outside the data section");
        }
      } else if (static_cast<std::size_t>(item.offset) >= file_end_) {
        add(ErrorCode::MapOutOfBounds, entry_offset + 8U,
            "map_item section begins outside the DEX file");
      }
    }
    map_items_.push_back(item);
  }
}

const MapItem* Auditor::find_map_item(std::uint16_t type) const noexcept {
  for (const MapItem& item : map_items_) {
    if (item.type == type) {
      return &item;
    }
  }
  return nullptr;
}

void Auditor::check_map_consistency() {
  const MapItem* header_item = find_map_item(kMapHeader);
  if (header_item == nullptr) {
    add(ErrorCode::MapHeaderMismatch, 52U, "map_list is missing the header map_item");
  } else if (header_item->size != 1U || header_item->offset != 0U) {
    add(ErrorCode::MapHeaderMismatch, header_item->entry_offset,
        "header map_item must be (size=1, offset=0)");
  }

  const MapItem* map_item = find_map_item(kMapList);
  if (map_item == nullptr) {
    add(ErrorCode::MapHeaderMismatch, 52U, "map_list is missing its own map_item");
  } else if (map_item->size != 1U ||
             map_item->offset != static_cast<std::uint32_t>(header_.map_off)) {
    add(ErrorCode::MapHeaderMismatch, map_item->entry_offset,
        "map_list map_item must describe exactly one map at map_off");
  }

  struct CoreMap {
    std::uint16_t type;
    const char* name;
    std::uint32_t size;
    std::uint32_t offset;
  };
  const CoreMap core_items[] = {
      {kMapStringId, "string_ids", header_.string_ids_size, header_.string_ids_off},
      {kMapTypeId, "type_ids", header_.type_ids_size, header_.type_ids_off},
      {kMapProtoId, "proto_ids", header_.proto_ids_size, header_.proto_ids_off},
      {kMapFieldId, "field_ids", header_.field_ids_size, header_.field_ids_off},
      {kMapMethodId, "method_ids", header_.method_ids_size, header_.method_ids_off},
      {kMapClassDef, "class_defs", header_.class_defs_size, header_.class_defs_off}};

  for (const CoreMap& expected : core_items) {
    const MapItem* actual = find_map_item(expected.type);
    const bool header_has_table = expected.size != 0U || expected.offset != 0U;
    if (actual == nullptr) {
      if (header_has_table) {
        add(ErrorCode::MapHeaderMismatch, 52U,
            std::string("map_list is missing ") + expected.name +
                " declared by the header");
      }
      continue;
    }
    if (actual->size != expected.size || actual->offset != expected.offset) {
      add(ErrorCode::MapHeaderMismatch, actual->entry_offset,
          std::string(expected.name) + " map_item is (size=" +
              std::to_string(actual->size) + ", offset=" + hex_u32(actual->offset) +
              "), header declares (size=" + std::to_string(expected.size) + ", offset=" +
              hex_u32(expected.offset) + ")");
    }
  }
}

void Auditor::check_variable_map_section(
    std::uint16_t type, const char* name,
    const std::unordered_set<std::uint32_t>& observed) {
  const MapItem* item = find_map_item(type);
  if (observed.empty()) {
    if (item != nullptr && item->size != 0U) {
      add(ErrorCode::MapListMismatch, item->entry_offset,
          std::string(name) + " map_item declares entries but none were parsed");
    }
    return;
  }
  if (item == nullptr) {
    add(ErrorCode::MapListMismatch, 52U,
        std::string("map_list is missing ") + name);
    return;
  }
  std::uint32_t first_offset = std::numeric_limits<std::uint32_t>::max();
  for (std::uint32_t value : observed) {
    first_offset = std::min(first_offset, value);
  }
  if (item->size != static_cast<std::uint32_t>(observed.size()) ||
      item->offset != first_offset) {
    add(ErrorCode::MapListMismatch, item->entry_offset,
        std::string(name) + " map_item count/offset does not match parsed entries");
  }
}

void Auditor::validate_string_data(std::uint32_t offset, std::uint32_t string_index) {
  const std::size_t position = static_cast<std::size_t>(offset);
  if (!in_data(position, 1U)) {
    add(ErrorCode::SectionOutOfData, position,
        "string_data for string_id[" + std::to_string(string_index) +
            "] is outside the data section");
    return;
  }

  Uleb128Result length = decode_uleb128(data_ + position, data_end_ - position);
  if (!length.ok()) {
    add(ErrorCode::InvalidLeb128, position,
        "string_data utf16_size for string_id[" + std::to_string(string_index) +
            "]: " + leb128_status_name(length.status));
    return;
  }
  const std::size_t content = position + length.bytes_consumed;
  std::size_t code_units = 0U;
  std::size_t terminator = 0U;
  const char* reason = "invalid MUTF-8";
  const bool valid = scan_mutf8(data_ + content, data_end_ - content, code_units,
                                terminator, reason);
  if (!valid) {
    add(ErrorCode::InvalidMutf8, content,
        "string_id[" + std::to_string(string_index) + "]: " + reason);
    return;
  }
  if (code_units != static_cast<std::size_t>(length.value)) {
    add(ErrorCode::StringLengthMismatch, position,
        "string_id[" + std::to_string(string_index) + "] declares " +
            std::to_string(length.value) + " UTF-16 units but encodes " +
            std::to_string(code_units));
  }
  const std::size_t end = content + terminator + 1U;
  register_section(position, end - position,
                   "string_data[" + std::to_string(string_index) + "]",
                   ErrorCode::SectionOutOfData, true);
  if (!observed_strings_.insert(offset).second) {
    add(ErrorCode::SectionOverlap, position,
        "duplicate string_data offset " + hex_u32(offset));
  }
}

void Auditor::validate_string_ids() {
  if (!strings_.bounds_ok) {
    return;
  }
  for (std::uint32_t index = 0U; index < strings_.count; ++index) {
    const std::size_t entry =
        static_cast<std::size_t>(strings_.offset) + static_cast<std::size_t>(index) * 4U;
    std::uint32_t string_offset = 0U;
    if (!read_u32(entry, string_offset)) {
      add(ErrorCode::TableOutOfBounds, entry, "truncated string_id");
      return;
    }
    validate_string_data(string_offset, index);
  }
}

void Auditor::validate_type_ids() {
  if (!types_.bounds_ok) {
    return;
  }
  for (std::uint32_t index = 0U; index < types_.count; ++index) {
    const std::size_t entry =
        static_cast<std::size_t>(types_.offset) + static_cast<std::size_t>(index) * 4U;
    std::uint32_t descriptor_index = 0U;
    if (!read_u32(entry, descriptor_index)) {
      add(ErrorCode::TableOutOfBounds, entry, "truncated type_id");
      return;
    }
    if (descriptor_index >= header_.string_ids_size) {
      add(ErrorCode::InvalidIndex, entry,
          "type_id[" + std::to_string(index) + "] string index " +
              std::to_string(descriptor_index) + " is out of range");
    }
  }
}

bool Auditor::check_data_reference(std::uint32_t offset, const char* label,
                                   std::uint32_t alignment) {
  if (offset == 0U) {
    return true;
  }
  const std::size_t reference = static_cast<std::size_t>(offset);
  if (!in_data(reference, 1U)) {
    add(ErrorCode::SectionOutOfData, reference,
        std::string(label) + " is outside the data section");
    return false;
  }
  if (alignment != 0U && (offset % alignment) != 0U) {
    add(ErrorCode::MisalignedOffset, reference,
        std::string(label) + " must be aligned to " + std::to_string(alignment) +
            " bytes");
  }
  return true;
}

void Auditor::check_reference_alignment(std::uint32_t offset, const char* label,
                                        std::uint32_t alignment) {
  if (alignment != 0U && (offset % alignment) != 0U) {
    add(ErrorCode::MisalignedOffset, static_cast<std::size_t>(offset),
        std::string(label) + " must be aligned to " + std::to_string(alignment) +
            " bytes");
    return;
  }
  (void)label;
}

bool Auditor::parse_type_list(std::uint32_t offset, const char* owner) {
  if (offset == 0U) {
    return true;
  }
  if (!check_data_reference(offset, owner, 4U)) {
    return false;
  }
  const std::size_t begin = static_cast<std::size_t>(offset);
  if (!observed_type_lists_.insert(offset).second) {
    return true;
  }

  std::uint32_t count = 0U;
  if (!read_u32(begin, count)) {
    add(ErrorCode::BadDataSection, begin, std::string(owner) + " type_list is truncated");
    return false;
  }
  std::size_t entries_bytes = 0U;
  if (!checked_product(count, 2U, entries_bytes)) {
    add(ErrorCode::BadDataSection, begin,
        std::string(owner) + " type_list entry count overflows");
    return false;
  }
  std::size_t total = 0U;
  if (!checked_add(4U, entries_bytes, total)) {
    add(ErrorCode::BadDataSection, begin,
        std::string(owner) + " type_list byte size overflows");
    return false;
  }
  if (!in_data(begin, total)) {
    add(ErrorCode::SectionOutOfData, begin,
        std::string(owner) + " type_list extends outside the data section");
    return false;
  }
  for (std::uint32_t index = 0U; index < count; ++index) {
    const std::size_t entry = begin + 4U + static_cast<std::size_t>(index) * 2U;
    std::uint16_t type_index = 0U;
    if (!read_u16(entry, type_index)) {
      add(ErrorCode::BadDataSection, entry, std::string(owner) + " type_list is truncated");
      return false;
    }
    if (type_index >= header_.type_ids_size) {
      add(ErrorCode::InvalidIndex, entry,
          std::string(owner) + " type_list entry " + std::to_string(type_index) +
              " is out of range");
    }
  }
  register_section(begin, total, std::string(owner) + " type_list",
                   ErrorCode::SectionOutOfData, true);
  return true;
}

void Auditor::validate_proto_ids() {
  if (!protos_.bounds_ok) {
    return;
  }
  for (std::uint32_t index = 0U; index < protos_.count; ++index) {
    const std::size_t entry =
        static_cast<std::size_t>(protos_.offset) + static_cast<std::size_t>(index) * 12U;
    std::uint32_t shorty_index = 0U;
    std::uint32_t return_type_index = 0U;
    std::uint32_t parameters_off = 0U;
    if (!read_u32(entry, shorty_index) || !read_u32(entry + 4U, return_type_index) ||
        !read_u32(entry + 8U, parameters_off)) {
      add(ErrorCode::TableOutOfBounds, entry, "truncated proto_id");
      return;
    }
    if (shorty_index >= header_.string_ids_size) {
      add(ErrorCode::InvalidIndex, entry,
          "proto_id[" + std::to_string(index) + "] shorty index is out of range");
    }
    if (return_type_index >= header_.type_ids_size) {
      add(ErrorCode::InvalidIndex, entry + 4U,
          "proto_id[" + std::to_string(index) + "] return type is out of range");
    }
    if (parameters_off != 0U) {
      parse_type_list(parameters_off, "proto parameters");
    }
  }
}

void Auditor::validate_field_ids() {
  if (!fields_.bounds_ok) {
    return;
  }
  for (std::uint32_t index = 0U; index < fields_.count; ++index) {
    const std::size_t entry =
        static_cast<std::size_t>(fields_.offset) + static_cast<std::size_t>(index) * 8U;
    std::uint16_t class_index = 0U;
    std::uint16_t type_index = 0U;
    std::uint32_t name_index = 0U;
    if (!read_u16(entry, class_index) || !read_u16(entry + 2U, type_index) ||
        !read_u32(entry + 4U, name_index)) {
      add(ErrorCode::TableOutOfBounds, entry, "truncated field_id");
      return;
    }
    if (class_index >= header_.type_ids_size || type_index >= header_.type_ids_size) {
      add(ErrorCode::InvalidIndex, entry,
          "field_id[" + std::to_string(index) + "] class/type index is out of range");
    }
    if (name_index >= header_.string_ids_size) {
      add(ErrorCode::InvalidIndex, entry + 4U,
          "field_id[" + std::to_string(index) + "] name index is out of range");
    }
  }
}

void Auditor::validate_method_ids() {
  if (!methods_.bounds_ok) {
    return;
  }
  for (std::uint32_t index = 0U; index < methods_.count; ++index) {
    const std::size_t entry =
        static_cast<std::size_t>(methods_.offset) + static_cast<std::size_t>(index) * 8U;
    std::uint16_t class_index = 0U;
    std::uint16_t proto_index = 0U;
    std::uint32_t name_index = 0U;
    if (!read_u16(entry, class_index) || !read_u16(entry + 2U, proto_index) ||
        !read_u32(entry + 4U, name_index)) {
      add(ErrorCode::TableOutOfBounds, entry, "truncated method_id");
      return;
    }
    if (class_index >= header_.type_ids_size) {
      add(ErrorCode::InvalidIndex, entry,
          "method_id[" + std::to_string(index) + "] class index is out of range");
    }
    if (proto_index >= header_.proto_ids_size) {
      add(ErrorCode::InvalidIndex, entry + 2U,
          "method_id[" + std::to_string(index) + "] proto index is out of range");
    }
    if (name_index >= header_.string_ids_size) {
      add(ErrorCode::InvalidIndex, entry + 4U,
          "method_id[" + std::to_string(index) + "] name index is out of range");
    }
  }
}

void Auditor::validate_class_defs() {
  if (!classes_.bounds_ok) {
    return;
  }
  for (std::uint32_t index = 0U; index < classes_.count; ++index) {
    const std::size_t entry =
        static_cast<std::size_t>(classes_.offset) + static_cast<std::size_t>(index) * 32U;
    std::uint32_t class_index = 0U;
    std::uint32_t access_flags = 0U;
    std::uint32_t superclass_index = 0U;
    std::uint32_t interfaces_off = 0U;
    std::uint32_t source_file_index = 0U;
    std::uint32_t annotations_off = 0U;
    std::uint32_t class_data_off = 0U;
    std::uint32_t static_values_off = 0U;
    if (!read_u32(entry, class_index) || !read_u32(entry + 4U, access_flags) ||
        !read_u32(entry + 8U, superclass_index) ||
        !read_u32(entry + 12U, interfaces_off) ||
        !read_u32(entry + 16U, source_file_index) ||
        !read_u32(entry + 20U, annotations_off) ||
        !read_u32(entry + 24U, class_data_off) ||
        !read_u32(entry + 28U, static_values_off)) {
      add(ErrorCode::TableOutOfBounds, entry, "truncated class_def");
      return;
    }
    if (class_index >= header_.type_ids_size) {
      add(ErrorCode::InvalidIndex, entry,
          "class_def[" + std::to_string(index) + "] class index is out of range");
    }
    if (superclass_index != kNoIndex && superclass_index >= header_.type_ids_size) {
      add(ErrorCode::InvalidIndex, entry + 8U,
          "class_def[" + std::to_string(index) + "] superclass index is out of range");
    }
    if (source_file_index != kNoIndex && source_file_index >= header_.string_ids_size) {
      add(ErrorCode::InvalidIndex, entry + 16U,
          "class_def[" + std::to_string(index) + "] source file index is out of range");
    }
    if (interfaces_off != 0U) {
      parse_type_list(interfaces_off, "class interfaces");
    }
    if (annotations_off != 0U) {
      check_data_reference(annotations_off, "class annotations directory", 4U);
    }
    if (class_data_off != 0U) {
      parse_class_data(class_data_off, index);
    }
    if (static_values_off != 0U) {
      check_data_reference(static_values_off, "class static values", 4U);
    }
    (void)access_flags;
  }
}

bool Auditor::read_uleb(std::size_t& position, std::size_t end, const char* context,
                        std::uint32_t& value) {
  if (position > end || position >= size_) {
    add(ErrorCode::InvalidLeb128, position,
        std::string(context) + ": ULEB128 starts beyond the input");
    return false;
  }
  Uleb128Result decoded = decode_uleb128(data_ + position, end - position);
  if (!decoded.ok()) {
    add(ErrorCode::InvalidLeb128, position,
        std::string(context) + ": " + leb128_status_name(decoded.status));
    return false;
  }
  position += decoded.bytes_consumed;
  value = decoded.value;
  return true;
}

bool Auditor::read_sleb(std::size_t& position, std::size_t end, const char* context,
                        std::int32_t& value) {
  if (position > end || position >= size_) {
    add(ErrorCode::InvalidLeb128, position,
        std::string(context) + ": SLEB128 starts beyond the input");
    return false;
  }
  Sleb128Result decoded = decode_sleb128(data_ + position, end - position);
  if (!decoded.ok()) {
    add(ErrorCode::InvalidLeb128, position,
        std::string(context) + ": " + leb128_status_name(decoded.status));
    return false;
  }
  position += decoded.bytes_consumed;
  value = decoded.value;
  return true;
}

bool Auditor::parse_class_data(std::uint32_t offset, std::uint32_t class_index) {
  if (offset == 0U) {
    return true;
  }
  if (!check_data_reference(offset, "class_data_item", 0U)) {
    return false;
  }
  const std::size_t begin = static_cast<std::size_t>(offset);
  if (!observed_class_data_.insert(offset).second) {
    add(ErrorCode::SectionOverlap, begin,
        "class_data_item is referenced more than once");
    return true;
  }

  std::size_t position = begin;
  std::uint32_t static_fields = 0U;
  std::uint32_t instance_fields = 0U;
  std::uint32_t direct_methods = 0U;
  std::uint32_t virtual_methods = 0U;
  const std::string owner = "class_def[" + std::to_string(class_index) + "] class_data";
  if (!read_uleb(position, data_end_, (owner + " static_fields_size").c_str(),
                 static_fields) ||
      !read_uleb(position, data_end_, (owner + " instance_fields_size").c_str(),
                 instance_fields) ||
      !read_uleb(position, data_end_, (owner + " direct_methods_size").c_str(),
                 direct_methods) ||
      !read_uleb(position, data_end_, (owner + " virtual_methods_size").c_str(),
                 virtual_methods)) {
    register_section(begin, position - begin, owner + " (partial)",
                     ErrorCode::SectionOutOfData, true);
    return false;
  }

  if (static_fields > std::numeric_limits<std::uint32_t>::max() - instance_fields) {
    add(ErrorCode::BadClassData, begin,
        owner + " static_fields_size + instance_fields_size overflows");
    register_section(begin, position - begin, owner + " (partial)",
                     ErrorCode::SectionOutOfData, true);
    return false;
  }

  bool valid = true;
  std::uint32_t field_index = 0U;
  const std::uint32_t field_total = static_fields + instance_fields;
  for (std::uint32_t index = 0U; index < field_total; ++index) {
    const bool first_in_list = index == 0U || index == static_fields;
    if (first_in_list) {
      field_index = 0U;
    }
    std::uint32_t diff = 0U;
    std::uint32_t access_flags = 0U;
    if (!read_uleb(position, data_end_, (owner + " encoded_field diff").c_str(), diff) ||
        !read_uleb(position, data_end_, (owner + " encoded_field flags").c_str(),
                   access_flags)) {
      register_section(begin, position - begin, owner + " (partial)",
                       ErrorCode::SectionOutOfData, true);
      return false;
    }
    if (diff > std::numeric_limits<std::uint32_t>::max() - field_index) {
      add(ErrorCode::BadClassData, position,
          owner + " field index difference overflows");
      valid = false;
      break;
    }
    if (!first_in_list && diff == 0U) {
      add(ErrorCode::BadClassData, position,
          owner + " field indices are not strictly increasing");
      valid = false;
    }
    field_index += diff;
    if (field_index >= header_.field_ids_size) {
      add(ErrorCode::InvalidIndex, position,
          owner + " field index " + std::to_string(field_index) + " is out of range");
      valid = false;
    }
    (void)access_flags;
  }

  if (direct_methods > std::numeric_limits<std::uint32_t>::max() - virtual_methods) {
    add(ErrorCode::BadClassData, position,
        owner + " direct_methods_size + virtual_methods_size overflows");
    register_section(begin, position - begin, owner + " (partial)",
                     ErrorCode::SectionOutOfData, true);
    return false;
  }

  std::uint32_t method_index = 0U;
  const std::uint32_t method_total = direct_methods + virtual_methods;
  for (std::uint32_t index = 0U; index < method_total; ++index) {
    const bool first_in_list = index == 0U || index == direct_methods;
    if (first_in_list) {
      method_index = 0U;
    }
    std::uint32_t diff = 0U;
    std::uint32_t access_flags = 0U;
    std::uint32_t code_off = 0U;
    if (!read_uleb(position, data_end_, (owner + " encoded_method diff").c_str(), diff) ||
        !read_uleb(position, data_end_, (owner + " encoded_method flags").c_str(),
                   access_flags) ||
        !read_uleb(position, data_end_, (owner + " encoded_method code_off").c_str(),
                   code_off)) {
      register_section(begin, position - begin, owner + " (partial)",
                       ErrorCode::SectionOutOfData, true);
      return false;
    }
    if (diff > std::numeric_limits<std::uint32_t>::max() - method_index) {
      add(ErrorCode::BadClassData, position,
          owner + " method index difference overflows");
      valid = false;
      break;
    }
    if (!first_in_list && diff == 0U) {
      add(ErrorCode::BadClassData, position,
          owner + " method indices are not strictly increasing");
      valid = false;
    }
    method_index += diff;
    if (method_index >= header_.method_ids_size) {
      add(ErrorCode::InvalidIndex, position,
          owner + " method index " + std::to_string(method_index) + " is out of range");
      valid = false;
    }
    if (code_off != 0U) {
      const bool code_ok = parse_code_item(code_off, method_index);
      valid = valid && code_ok;
    }
    (void)access_flags;
  }

  register_section(begin, position - begin, owner, ErrorCode::SectionOutOfData, true);
  return valid;
}

bool Auditor::parse_code_item(std::uint32_t offset, std::uint32_t method_index) {
  if (offset == 0U) {
    return true;
  }
  if (!check_data_reference(offset, "code_item", 4U)) {
    return false;
  }
  const std::size_t begin = static_cast<std::size_t>(offset);
  if (!observed_code_items_.insert(offset).second) {
    add(ErrorCode::SectionOverlap, begin,
        "code_item is referenced more than once");
    return true;
  }
  if (!in_data(begin, 16U)) {
    add(ErrorCode::InsnsOutOfBounds, begin, "code_item header extends beyond the data section");
    return false;
  }

  std::uint16_t registers_size = 0U;
  std::uint16_t ins_size = 0U;
  std::uint16_t outs_size = 0U;
  std::uint16_t tries_size = 0U;
  std::uint32_t debug_info_off = 0U;
  std::uint32_t insns_size = 0U;
  if (!read_u16(begin, registers_size) || !read_u16(begin + 2U, ins_size) ||
      !read_u16(begin + 4U, outs_size) || !read_u16(begin + 6U, tries_size) ||
      !read_u32(begin + 8U, debug_info_off) ||
      !read_u32(begin + 12U, insns_size)) {
    add(ErrorCode::BadCodeItem, begin, "truncated code_item header");
    return false;
  }

  bool valid = true;
  if (ins_size > registers_size) {
    add(ErrorCode::RegisterSizeMismatch, begin + 2U,
        "method_id[" + std::to_string(method_index) + "] ins_size=" +
            std::to_string(ins_size) + " exceeds registers_size=" +
            std::to_string(registers_size));
    valid = false;
  }
  if (outs_size > registers_size) {
    add(ErrorCode::RegisterSizeMismatch, begin + 4U,
        "method_id[" + std::to_string(method_index) + "] outs_size=" +
            std::to_string(outs_size) + " exceeds registers_size=" +
            std::to_string(registers_size));
    valid = false;
  }
  if (debug_info_off != 0U) {
    check_data_reference(debug_info_off, "code_item debug_info", 0U);
  }

  std::size_t insns_bytes = 0U;
  if (!checked_product(insns_size, 2U, insns_bytes)) {
    add(ErrorCode::InsnsOutOfBounds, begin + 12U, "insns_size byte count overflows");
    return false;
  }
  const std::size_t insns_begin = begin + 16U;
  if (!in_data(insns_begin, insns_bytes)) {
    add(ErrorCode::InsnsOutOfBounds, begin + 12U,
        "method_id[" + std::to_string(method_index) +
            "] instruction stream extends beyond the data section");
    return false;
  }
  const std::size_t insns_end = insns_begin + insns_bytes;

  if (tries_size == 0U) {
    register_section(begin, insns_end - begin,
                     "code_item[" + std::to_string(method_index) + "]",
                     ErrorCode::SectionOutOfData, true);
    return valid;
  }

  std::size_t tries_begin = insns_end;
  if ((insns_size % 2U) != 0U) {
    if (!in_data(tries_begin, 2U)) {
      add(ErrorCode::BadTryItem, tries_begin, "missing code_item try alignment padding");
      return false;
    }
    tries_begin += 2U;
  }
  std::size_t tries_bytes = 0U;
  if (!checked_product(tries_size, 8U, tries_bytes) || !in_data(tries_begin, tries_bytes)) {
    add(ErrorCode::BadTryItem, begin + 6U,
        "try_items extend beyond the data section");
    return false;
  }

  std::vector<TryEntry> try_entries;
  try_entries.reserve(static_cast<std::size_t>(tries_size));
  for (std::uint32_t index = 0U; index < tries_size; ++index) {
    const std::size_t entry =
        tries_begin + static_cast<std::size_t>(index) * 8U;
    std::uint32_t start_addr = 0U;
    std::uint16_t insn_count = 0U;
    std::uint16_t handler_off = 0U;
    if (!read_u32(entry, start_addr) || !read_u16(entry + 4U, insn_count) ||
        !read_u16(entry + 6U, handler_off)) {
      add(ErrorCode::BadTryItem, entry, "truncated try_item");
      return false;
    }
    const bool covers_insns =
        insn_count <= insns_size && start_addr <= insns_size - insn_count;
    if (!covers_insns) {
      add(ErrorCode::BadTryItem, entry,
          "try_item start_addr=" + std::to_string(start_addr) +
              " insn_count=" + std::to_string(insn_count) +
              " exceeds insns_size=" + std::to_string(insns_size));
      valid = false;
    }
    try_entries.push_back(TryEntry{entry, start_addr, insn_count, handler_off});
  }

  const std::size_t handler_list_start = tries_begin + tries_bytes;
  std::size_t handler_position = handler_list_start;
  std::uint32_t handler_count = 0U;
  if (!read_uleb(handler_position, data_end_, "encoded_catch_handler_list size",
                 handler_count)) {
    return false;
  }
  const std::size_t handlers_base = handler_position;
  std::vector<std::uint32_t> handler_boundaries;
  std::vector<std::uint32_t> handler_boundaries_from_list_start;
  for (std::uint32_t handler_index = 0U; handler_index < handler_count; ++handler_index) {
    const std::size_t boundary_delta = handler_position - handlers_base;
    const std::size_t list_delta = handler_position - handler_list_start;
    if (boundary_delta > std::numeric_limits<std::uint32_t>::max() ||
        list_delta > std::numeric_limits<std::uint32_t>::max()) {
      add(ErrorCode::BadExceptionHandler, handler_position,
          "exception handler offset exceeds 32 bits");
      return false;
    }
    handler_boundaries.push_back(static_cast<std::uint32_t>(boundary_delta));
    handler_boundaries_from_list_start.push_back(static_cast<std::uint32_t>(list_delta));

    std::int32_t handler_size = 0;
    if (!read_sleb(handler_position, data_end_, "encoded_catch_handler size",
                   handler_size)) {
      return false;
    }
    const std::int64_t pair_count =
        handler_size < 0 ? -static_cast<std::int64_t>(handler_size)
                         : static_cast<std::int64_t>(handler_size);
    for (std::int64_t pair = 0; pair < pair_count; ++pair) {
      std::uint32_t type_index = 0U;
      std::uint32_t address = 0U;
      if (!read_uleb(handler_position, data_end_, "catch type index", type_index) ||
          !read_uleb(handler_position, data_end_, "catch target address", address)) {
        return false;
      }
      if (type_index >= header_.type_ids_size) {
        add(ErrorCode::InvalidIndex, handler_position,
            "catch handler type index " + std::to_string(type_index) +
                " is out of range");
        valid = false;
      }
      if (address >= insns_size) {
        add(ErrorCode::BadExceptionHandler, handler_position,
            "catch target address " + std::to_string(address) +
                " exceeds insns_size=" + std::to_string(insns_size));
        valid = false;
      }
    }
    if (handler_size < 0) {
      std::uint32_t catch_all_address = 0U;
      if (!read_uleb(handler_position, data_end_, "catch-all target address",
                     catch_all_address)) {
        return false;
      }
      if (catch_all_address >= insns_size) {
        add(ErrorCode::BadExceptionHandler, handler_position,
            "catch-all target address " + std::to_string(catch_all_address) +
                " exceeds insns_size=" + std::to_string(insns_size));
        valid = false;
      }
    }
  }

  for (const TryEntry& entry : try_entries) {
    const bool found =
        std::find(handler_boundaries.begin(), handler_boundaries.end(),
                  static_cast<std::uint32_t>(entry.handler_off)) !=
            handler_boundaries.end() ||
        std::find(handler_boundaries_from_list_start.begin(),
                  handler_boundaries_from_list_start.end(),
                  static_cast<std::uint32_t>(entry.handler_off)) !=
            handler_boundaries_from_list_start.end();
    if (!found) {
      add(ErrorCode::BadExceptionHandler, entry.offset + 6U,
          "try_item handler_off " + std::to_string(entry.handler_off) +
              " does not point to an encoded handler boundary");
      valid = false;
    }
  }

  register_section(begin, handler_position - begin,
                   "code_item[" + std::to_string(method_index) + "]",
                   ErrorCode::SectionOutOfData, true);
  return valid;
}

void Auditor::check_sections_for_overlap() {
  std::sort(sections_.begin(), sections_.end(),
            [](const Section& left, const Section& right) {
              if (left.begin != right.begin) {
                return left.begin < right.begin;
              }
              return left.end < right.end;
            });

  std::size_t previous_end = 0U;
  std::string previous_label;
  for (const Section& section : sections_) {
    if (section.begin < previous_end) {
      add(ErrorCode::SectionOverlap, section.begin,
          "range overlap: " + section.label + " overlaps " + previous_label);
    }
    if (section.end > previous_end) {
      previous_end = section.end;
      previous_label = section.label;
    }
  }
}

AuditResult Auditor::run() {
  if (data_ == nullptr && size_ != 0U) {
    add(ErrorCode::TruncatedInput, 0U, "null input buffer with non-zero size");
    return std::move(result_);
  }
  if (size_ < kDexHeaderSize) {
    add(ErrorCode::TruncatedInput, 0U,
        "DEX header requires 112 bytes, input has " + std::to_string(size_));
    return std::move(result_);
  }

  parse_header();
  check_header_identity();
  check_integrity();
  check_link_and_data();
  validate_core_tables();
  check_core_table_overlaps();
  parse_map_list();
  check_map_consistency();

  validate_string_ids();
  validate_type_ids();
  validate_proto_ids();
  validate_field_ids();
  validate_method_ids();
  validate_class_defs();

  check_variable_map_section(kMapStringData, "string_data", observed_strings_);
  check_variable_map_section(kMapTypeList, "type_list", observed_type_lists_);
  check_variable_map_section(kMapClassData, "class_data", observed_class_data_);
  check_variable_map_section(kMapCodeItem, "code_item", observed_code_items_);

  check_sections_for_overlap();
  return std::move(result_);
}

}  // namespace

AuditResult audit_dex(const std::uint8_t* data, std::size_t size) {
  Auditor auditor(data, size);
  return auditor.run();
}

AuditResult audit_dex(const std::vector<std::uint8_t>& data) {
  return audit_dex(data.data(), data.size());
}

}  // namespace dexaudit
