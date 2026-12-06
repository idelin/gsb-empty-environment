#include "xcoff64/analyzer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace xcoff64 {
namespace {

constexpr std::uint32_t kStypText = 0x0020;
constexpr std::uint32_t kStypData = 0x0040;
constexpr std::uint32_t kStypBss = 0x0080;
constexpr std::uint32_t kStypTdata = 0x0400;
constexpr std::uint32_t kStypTbss = 0x0800;

constexpr std::uint32_t kExecutableFlags = kStypText;
constexpr std::uint32_t kWritableFlags =
    kStypData | kStypBss | kStypTdata | kStypTbss;
constexpr std::uint32_t kLoadableFlags =
    kExecutableFlags | kWritableFlags;
constexpr std::uint32_t kBssFlags = kStypBss | kStypTbss;

struct FileHeader {
  std::uint16_t magic = 0;
  std::uint16_t section_count = 0;
  std::uint32_t timestamp = 0;
  std::uint64_t symbol_table_offset = 0;
  std::uint16_t optional_header_size = 0;
  std::uint16_t flags = 0;
  std::uint32_t symbol_count = 0;
};

struct AoutHeader {
  bool present = false;
  std::uint16_t magic = 0;
  std::uint16_t version = 0;
  std::uint32_t debugger = 0;
  std::uint64_t text_start = 0;
  std::uint64_t data_start = 0;
  std::uint64_t toc = 0;
  std::uint64_t text_size = 0;
  std::uint64_t data_size = 0;
  std::uint64_t bss_size = 0;
  std::uint64_t entry = 0;
};

struct SectionHeader {
  std::array<std::uint8_t, 8> raw_name{};
  std::uint64_t physical_address = 0;
  std::uint64_t virtual_address = 0;
  std::uint64_t size = 0;
  std::uint64_t file_offset = 0;
  std::uint64_t relocation_offset = 0;
  std::uint64_t line_number_offset = 0;
  std::uint32_t relocation_count = 0;
  std::uint32_t line_number_count = 0;
  std::uint32_t flags = 0;
  std::uint32_t padding = 0;

  [[nodiscard]] std::string name() const {
    std::size_t length = 0;
    while (length < raw_name.size() && raw_name[length] != 0) {
      ++length;
    }
    return std::string(reinterpret_cast<const char*>(raw_name.data()), length);
  }

  [[nodiscard]] bool is_bss() const noexcept {
    return (flags & kBssFlags) != 0;
  }

  [[nodiscard]] bool is_loadable() const noexcept {
    return (flags & kLoadableFlags) != 0;
  }
};

struct LoaderHeader {
  std::uint32_t version = 0;
  std::uint32_t symbol_count = 0;
  std::uint32_t relocation_count = 0;
  std::uint32_t import_string_length = 0;
  std::uint32_t import_count = 0;
  std::uint32_t string_length = 0;
  std::uint64_t import_offset = 0;
  std::uint64_t string_offset = 0;
  std::uint64_t symbol_offset = 0;
  std::uint64_t relocation_offset = 0;
};

struct Interval {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
  std::string label;
  int section_index = -1;
};

struct LocalInterval {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
  std::string label;
};

[[nodiscard]] std::int16_t signed16(std::uint16_t value) noexcept {
  return value <= 0x7FFFu ? static_cast<std::int16_t>(value)
                          : static_cast<std::int16_t>(
                                static_cast<std::int32_t>(value) - 0x10000);
}

[[nodiscard]] std::int32_t signed32(std::uint32_t value) noexcept {
  return value <= 0x7FFFFFFFu
             ? static_cast<std::int32_t>(value)
             : static_cast<std::int32_t>(
                   static_cast<std::int64_t>(value) - 0x100000000LL);
}

[[nodiscard]] bool checked_add(std::uint64_t left, std::uint64_t right,
                               std::uint64_t& result) noexcept {
  if (right > std::numeric_limits<std::uint64_t>::max() - left) {
    return false;
  }
  result = left + right;
  return true;
}

[[nodiscard]] bool checked_multiply(std::uint64_t left, std::uint64_t right,
                                    std::uint64_t& result) noexcept {
  if (left != 0U && right > std::numeric_limits<std::uint64_t>::max() / left) {
    return false;
  }
  result = left * right;
  return true;
}

[[nodiscard]] bool section_number_is_valid(std::int16_t section_number,
                                           std::uint16_t section_count) noexcept {
  constexpr std::int16_t kNundef = 0;
  constexpr std::int16_t kAbs = -1;
  constexpr std::int16_t kDebug = -2;
  if (section_number == kNundef || section_number == kAbs ||
      section_number == kDebug) {
    return true;
  }
  return section_number > 0 &&
         static_cast<std::uint32_t>(section_number) <= section_count;
}

class Analyzer {
 public:
  Analyzer(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  Report run() {
    if (data_ == nullptr) {
      if (size_ == 0U) {
        add(Rule::TruncatedFile, 0, -1, "input is empty");
      } else {
        add(Rule::InvalidInput, 0, -1,
            "input byte pointer is null but size is non-zero");
      }
      return std::move(report_);
    }

    if (size_ < kFileHeaderSize) {
      add(Rule::TruncatedFile, size_, -1,
          "file is smaller than the 24-byte XCOFF64 file header");
      return std::move(report_);
    }

    if (!parse_file_header()) {
      return std::move(report_);
    }
    parse_optional_header();
    parse_section_headers();
    parse_symbol_table();
    validate_section_relocations();
    validate_loader_sections();
    validate_virtual_layout();
    check_physical_overlaps();
    return std::move(report_);
  }

 private:
  [[nodiscard]] std::uint64_t file_size() const noexcept {
    return static_cast<std::uint64_t>(size_);
  }

  [[nodiscard]] bool fits(std::uint64_t offset, std::uint64_t length) const {
    return offset <= file_size() && length <= file_size() - offset;
  }

  bool read_u8(std::uint64_t offset, std::uint8_t& value) const {
    if (!fits(offset, 1)) {
      return false;
    }
    value = data_[static_cast<std::size_t>(offset)];
    return true;
  }

  bool read_u16(std::uint64_t offset, std::uint16_t& value) const {
    if (!fits(offset, 2)) {
      return false;
    }
    const std::size_t pos = static_cast<std::size_t>(offset);
    value = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data_[pos]) << 8U) |
        static_cast<std::uint16_t>(data_[pos + 1]));
    return true;
  }

  bool read_u32(std::uint64_t offset, std::uint32_t& value) const {
    if (!fits(offset, 4)) {
      return false;
    }
    const std::size_t pos = static_cast<std::size_t>(offset);
    value = (static_cast<std::uint32_t>(data_[pos]) << 24U) |
            (static_cast<std::uint32_t>(data_[pos + 1]) << 16U) |
            (static_cast<std::uint32_t>(data_[pos + 2]) << 8U) |
            static_cast<std::uint32_t>(data_[pos + 3]);
    return true;
  }

  bool read_u64(std::uint64_t offset, std::uint64_t& value) const {
    std::uint32_t high = 0;
    std::uint32_t low = 0;
    if (!read_u32(offset, high) || !read_u32(offset + 4, low)) {
      return false;
    }
    value = (static_cast<std::uint64_t>(high) << 32U) |
            static_cast<std::uint64_t>(low);
    return true;
  }

  void add(Rule rule, std::uint64_t offset, int section_index,
           std::string message) {
    Finding finding;
    finding.rule = rule;
    finding.severity = rule == Rule::WritableExecutableSection
                           ? Severity::Critical
                           : Severity::High;
    finding.file_offset = offset;
    finding.section_index = section_index;
    finding.message = std::move(message);
    report_.findings.push_back(std::move(finding));
  }

  bool add_physical_interval(std::vector<Interval>& intervals,
                             std::uint64_t offset, std::uint64_t length,
                             std::string label, int section_index,
                             Rule out_of_bounds_rule = Rule::TableOutOfBounds) {
    if (length == 0U) {
      return true;
    }
    std::uint64_t end = 0;
    if (!checked_add(offset, length, end)) {
      add(Rule::ArithmeticOverflow, offset, section_index,
          label + " range wraps the 64-bit address space");
      return false;
    }
    const bool in_file = end <= file_size();
    if (!in_file) {
      add(out_of_bounds_rule, offset, section_index,
          label + " extends beyond the input file");
    }
    intervals.push_back(Interval{offset, end, std::move(label), section_index});
    return in_file;
  }

  bool parse_file_header() {
    if (!read_u16(0, header_.magic)) {
      return false;
    }
    if (header_.magic != kMagicXcoff64) {
      add(Rule::InvalidMagic, 0, -1,
          "file magic is not XCOFF64 (0x01F7)");
      return false;
    }
    read_u16(2, header_.section_count);
    read_u32(4, header_.timestamp);
    read_u64(8, header_.symbol_table_offset);
    read_u16(16, header_.optional_header_size);
    read_u16(18, header_.flags);
    read_u32(20, header_.symbol_count);

    std::uint64_t section_table_offset = 0;
    if (!checked_add(kFileHeaderSize, header_.optional_header_size,
                     section_table_offset)) {
      add(Rule::ArithmeticOverflow, 16, -1,
          "optional header size wraps the section-header table offset");
      return false;
    }
    section_table_offset_ = section_table_offset;
    return true;
  }

  void parse_optional_header() {
    const std::uint64_t optional_offset = kFileHeaderSize;
    const std::uint64_t optional_size = header_.optional_header_size;
    if (optional_size == 0U) {
      return;
    }

    aout_.present = true;
    if (fits(optional_offset, optional_size)) {
      if (optional_size >= 2U) {
        read_u16(optional_offset, aout_.magic);
      }
      if (optional_size >= 4U) {
        read_u16(optional_offset + 2, aout_.version);
      }
      if (optional_size >= 8U) {
        read_u32(optional_offset + 4, aout_.debugger);
      }
      if (optional_size >= 16U) {
        read_u64(optional_offset + 8, aout_.text_start);
      }
      if (optional_size >= 24U) {
        read_u64(optional_offset + 16, aout_.data_start);
      }
      if (optional_size >= 32U) {
        read_u64(optional_offset + 24, aout_.toc);
      }
      if (optional_size >= 64U) {
        read_u64(optional_offset + 56, aout_.text_size);
      }
      if (optional_size >= 72U) {
        read_u64(optional_offset + 64, aout_.data_size);
      }
      if (optional_size >= 80U) {
        read_u64(optional_offset + 72, aout_.bss_size);
      }
      if (optional_size >= 88U) {
        read_u64(optional_offset + 80, aout_.entry);
      }
    }
    add_physical_interval(physical_intervals_, optional_offset, optional_size,
                          "optional aouthdr", -1);
  }

  void parse_section_headers() {
    std::uint64_t table_bytes = 0;
    if (!checked_multiply(header_.section_count, kSectionHeaderSize,
                          table_bytes)) {
      add(Rule::ArithmeticOverflow, 2, -1,
          "section-header entry count multiplication overflows 64 bits");
      return;
    }

    add_physical_interval(physical_intervals_, section_table_offset_, table_bytes,
                          "section-header table", -1);
    if (!fits(section_table_offset_, table_bytes)) {
      return;
    }

    sections_.reserve(header_.section_count);
    for (std::uint32_t index = 0; index < header_.section_count; ++index) {
      const std::uint64_t record_offset =
          section_table_offset_ +
          static_cast<std::uint64_t>(index) * kSectionHeaderSize;
      SectionHeader section;
      const std::size_t name_pos = static_cast<std::size_t>(record_offset);
      std::copy_n(data_ + name_pos, section.raw_name.size(),
                  section.raw_name.begin());
      read_u64(record_offset + 8, section.physical_address);
      read_u64(record_offset + 16, section.virtual_address);
      read_u64(record_offset + 24, section.size);
      read_u64(record_offset + 32, section.file_offset);
      read_u64(record_offset + 40, section.relocation_offset);
      read_u64(record_offset + 48, section.line_number_offset);
      read_u32(record_offset + 56, section.relocation_count);
      read_u32(record_offset + 60, section.line_number_count);
      read_u32(record_offset + 64, section.flags);
      read_u32(record_offset + 68, section.padding);
      sections_.push_back(std::move(section));
    }

    for (std::size_t index = 0; index < sections_.size(); ++index) {
      const SectionHeader& section = sections_[index];
      const int section_number = static_cast<int>(index) + 1;

      if (!section.is_bss() && section.size != 0U) {
        add_physical_interval(
            physical_intervals_, section.file_offset, section.size,
            "section " + section.name() + " data", section_number);
      }

      if (section.relocation_count != 0U) {
        std::uint64_t relocation_bytes = 0;
        if (!checked_multiply(section.relocation_count, kRelocationSize,
                              relocation_bytes)) {
          add(Rule::ArithmeticOverflow, section.relocation_offset, section_number,
              "section relocation entry multiplication overflows 64 bits");
        } else {
          add_physical_interval(
              physical_intervals_, section.relocation_offset, relocation_bytes,
              "section " + section.name() + " relocation table",
              section_number);
        }
      }

      if (section.is_loadable() &&
          (section.flags & kExecutableFlags) != 0U &&
          (section.flags & kWritableFlags) != 0U) {
        add(Rule::WritableExecutableSection, section.file_offset, section_number,
            "section " + section.name() +
                " declares both writable and executable mappings");
      }

      if (section.is_loadable() && section.size != 0U) {
        std::uint64_t end = 0;
        if (!checked_add(section.virtual_address, section.size, end)) {
          add(Rule::VirtualAddressOverflow, section.file_offset, section_number,
              "section " + section.name() +
                  " virtual range wraps the 64-bit address space");
        } else {
          virtual_intervals_.push_back(
              Interval{section.virtual_address, end,
                       "section " + section.name(), section_number});
        }
      }
    }
  }

  void parse_symbol_table() {
    if (header_.symbol_count == 0U) {
      return;
    }

    std::uint64_t symbol_bytes = 0;
    if (!checked_multiply(header_.symbol_count, kSymbolEntrySize,
                          symbol_bytes)) {
      add(Rule::ArithmeticOverflow, header_.symbol_table_offset, -1,
          "symbol entry count multiplication overflows 64 bits");
      return;
    }

    const bool symbols_in_file = add_physical_interval(
        physical_intervals_, header_.symbol_table_offset, symbol_bytes,
        "symbol table", -1);

    std::uint64_t string_offset = 0;
    if (!checked_add(header_.symbol_table_offset, symbol_bytes,
                     string_offset)) {
      add(Rule::ArithmeticOverflow, header_.symbol_table_offset, -1,
          "symbol table end wraps the 64-bit address space");
      return;
    }

    if (!fits(string_offset, 4)) {
      add(Rule::TableOutOfBounds, string_offset, -1,
          "string table length field is outside the file");
    } else {
      std::uint32_t string_length = 0;
      read_u32(string_offset, string_length);
      if (string_length < 4U) {
        add(Rule::TableOutOfBounds, string_offset, -1,
            "string table declared length is smaller than its 4-byte header");
      } else {
        add_physical_interval(
            physical_intervals_, string_offset, string_length,
            "symbol string table", -1);
      }
    }

    if (!symbols_in_file) {
      return;
    }

    struct SymbolLayout {
      std::vector<std::uint8_t> state;
      bool complete = true;
    } layout;
    layout.state.assign(header_.symbol_count, 0U);

    std::uint64_t index = 0;
    while (index < header_.symbol_count) {
      layout.state[static_cast<std::size_t>(index)] = 1U;
      const std::uint64_t record_offset =
          header_.symbol_table_offset + index * kSymbolEntrySize;

      std::uint16_t raw_section_number = 0;
      if (!read_u16(record_offset + 12, raw_section_number)) {
        break;
      }
      const std::int16_t section_number = signed16(raw_section_number);
      if (!section_number_is_valid(section_number,
                                   header_.section_count)) {
        add(Rule::InvalidSectionIndex, record_offset + 12, -1,
            "symbol " + std::to_string(index) +
                " references a nonexistent section number " +
                std::to_string(section_number));
      }

      std::uint8_t auxiliary_count = 0;
      if (!read_u8(record_offset + 17, auxiliary_count)) {
        break;
      }
      const std::uint64_t next_index =
          index + 1U + static_cast<std::uint64_t>(auxiliary_count);
      if (next_index > header_.symbol_count) {
        add(Rule::SymbolAuxOverrun, record_offset + 17, -1,
            "symbol " + std::to_string(index) + " declares " +
                std::to_string(auxiliary_count) +
                " auxiliary entries but only " +
                std::to_string(header_.symbol_count - index - 1U) +
                " symbol slots remain");
        layout.complete = false;
        break;
      }
      for (std::uint64_t auxiliary = index + 1U; auxiliary < next_index;
           ++auxiliary) {
        layout.state[static_cast<std::size_t>(auxiliary)] = 2U;
      }
      index = next_index;
    }

    symbol_slots_ = std::move(layout.state);
    symbol_layout_complete_ = layout.complete;
  }

  void validate_section_relocations() {
    for (std::size_t index = 0; index < sections_.size(); ++index) {
      const SectionHeader& section = sections_[index];
      if (section.relocation_count == 0U) {
        continue;
      }

      std::uint64_t relocation_bytes = 0;
      if (!checked_multiply(section.relocation_count, kRelocationSize,
                            relocation_bytes) ||
          !fits(section.relocation_offset, relocation_bytes)) {
        continue;
      }

      const int section_number = static_cast<int>(index) + 1;
      for (std::uint64_t relocation = 0;
           relocation < section.relocation_count; ++relocation) {
        const std::uint64_t record_offset =
            section.relocation_offset + relocation * kRelocationSize;
        std::uint32_t symbol_index = 0;
        if (!read_u32(record_offset + 8, symbol_index)) {
          break;
        }
        if (symbol_index >= header_.symbol_count) {
          add(Rule::RelocationSymbolOutOfRange, record_offset + 8,
              section_number,
              "relocation " + std::to_string(relocation) + " in section " +
                  section.name() + " references symbol index " +
                  std::to_string(symbol_index) + " outside the " +
                  std::to_string(header_.symbol_count) + "-entry symbol table");
          continue;
        }

        const std::size_t symbol_slot =
            static_cast<std::size_t>(symbol_index);
        if (symbol_slot < symbol_slots_.size() &&
            symbol_slots_[symbol_slot] == 2U) {
          add(Rule::RelocationHitsAuxSymbol, record_offset + 8, section_number,
              "relocation " + std::to_string(relocation) + " in section " +
                  section.name() + " references auxiliary symbol slot " +
                  std::to_string(symbol_index));
        } else if (symbol_slot < symbol_slots_.size() &&
                   symbol_slots_[symbol_slot] == 0U &&
                   symbol_layout_complete_) {
          add(Rule::RelocationSymbolOutOfRange, record_offset + 8,
              section_number,
              "relocation " + std::to_string(relocation) + " in section " +
                  section.name() + " references an unclassified symbol slot " +
                  std::to_string(symbol_index));
        }
      }
    }
  }

  bool validate_local_table(std::uint64_t loader_base, std::uint64_t loader_size,
                            std::uint64_t offset, std::uint64_t length,
                            const std::string& label, int section_number,
                            std::vector<LocalInterval>& intervals) {
    if (offset > loader_size || length > loader_size - offset) {
      std::uint64_t diagnostic_offset = loader_base;
      std::uint64_t absolute_offset = 0;
      if (checked_add(loader_base, offset, absolute_offset)) {
        diagnostic_offset = absolute_offset;
      }
      add(Rule::LoaderTableOutOfBounds, diagnostic_offset, section_number,
          label + " is not fully contained in the .loader section");
      return false;
    }
    if (length != 0U) {
      intervals.push_back(
          LocalInterval{offset, offset + length, label + " range"});
    }
    return true;
  }

  void check_local_overlaps(const std::vector<LocalInterval>& intervals,
                            std::uint64_t loader_base, int section_number) {
    if (intervals.size() < 2U) {
      return;
    }
    std::vector<LocalInterval> sorted = intervals;
    std::sort(sorted.begin(), sorted.end(),
              [](const LocalInterval& left, const LocalInterval& right) {
                if (left.begin != right.begin) {
                  return left.begin < right.begin;
                }
                return left.end < right.end;
              });

    std::uint64_t maximum_end = sorted[0].end;
    const LocalInterval* maximum_item = &sorted[0];
    for (std::size_t index = 1; index < sorted.size(); ++index) {
      if (sorted[index].begin < maximum_end) {
        std::uint64_t absolute_offset = 0;
        if (!checked_add(loader_base, sorted[index].begin, absolute_offset)) {
          absolute_offset = loader_base;
        }
        add(Rule::LoaderTableOverlap, absolute_offset, section_number,
            sorted[index].label + " overlaps " + maximum_item->label);
      }
      if (sorted[index].end > maximum_end) {
        maximum_end = sorted[index].end;
        maximum_item = &sorted[index];
      }
    }
  }

  bool string_is_terminated(std::uint64_t start, std::uint64_t length) const {
    if (!fits(start, length)) {
      return false;
    }
    const std::size_t position = static_cast<std::size_t>(start);
    const std::size_t end = position + static_cast<std::size_t>(length);
    for (std::size_t cursor = position; cursor < end; ++cursor) {
      if (data_[cursor] == 0U) {
        return true;
      }
    }
    return false;
  }

  void validate_loader_sections() {
    for (std::size_t index = 0; index < sections_.size(); ++index) {
      const SectionHeader& section = sections_[index];
      if (section.name() != ".loader") {
        continue;
      }
      const int section_number = static_cast<int>(index) + 1;
      const std::uint64_t loader_base = section.file_offset;
      const std::uint64_t loader_size = section.size;

      if (loader_size < kLoaderHeaderSize ||
          !fits(loader_base, kLoaderHeaderSize)) {
        add(Rule::LoaderHeaderOutOfBounds, loader_base, section_number,
            ".loader is too small or too close to EOF for its ldhdr");
        continue;
      }
      if (!fits(loader_base, loader_size)) {
        add(Rule::LoaderTableOutOfBounds, loader_base, section_number,
            ".loader section body extends beyond the input file");
      }

      LoaderHeader loader;
      read_u32(loader_base, loader.version);
      read_u32(loader_base + 4, loader.symbol_count);
      read_u32(loader_base + 8, loader.relocation_count);
      read_u32(loader_base + 12, loader.import_string_length);
      read_u32(loader_base + 16, loader.import_count);
      read_u32(loader_base + 20, loader.string_length);
      read_u64(loader_base + 24, loader.import_offset);
      read_u64(loader_base + 32, loader.string_offset);
      read_u64(loader_base + 40, loader.symbol_offset);
      read_u64(loader_base + 48, loader.relocation_offset);

      std::uint64_t loader_symbol_bytes = 0;
      const bool symbol_size_ok =
          checked_multiply(loader.symbol_count, kLoaderSymbolSize,
                           loader_symbol_bytes);
      if (!symbol_size_ok) {
        add(Rule::ArithmeticOverflow, loader_base + 4, section_number,
            "loader symbol entry count multiplication overflows 64 bits");
      }
      std::uint64_t loader_relocation_bytes = 0;
      const bool relocation_size_ok =
          checked_multiply(loader.relocation_count, kLoaderRelocationSize,
                           loader_relocation_bytes);
      if (!relocation_size_ok) {
        add(Rule::ArithmeticOverflow, loader_base + 8, section_number,
            "loader relocation entry count multiplication overflows 64 bits");
      }

      std::vector<LocalInterval> tables;
      tables.push_back(
          LocalInterval{0U, kLoaderHeaderSize, "loader header"});
      const bool symbols_ok =
          symbol_size_ok &&
          validate_local_table(loader_base, loader_size, loader.symbol_offset,
                               loader_symbol_bytes, "loader symbol table",
                               section_number, tables);
      const bool relocations_ok =
          relocation_size_ok &&
          validate_local_table(loader_base, loader_size,
                               loader.relocation_offset, loader_relocation_bytes,
                               "loader relocation table", section_number,
                               tables);
      const bool imports_ok = validate_local_table(
          loader_base, loader_size, loader.import_offset,
          loader.import_string_length, "loader import string table",
          section_number, tables);
      const bool strings_ok = validate_local_table(
          loader_base, loader_size, loader.string_offset, loader.string_length,
          "loader symbol string table", section_number, tables);
      check_local_overlaps(tables, loader_base, section_number);

      std::uint64_t string_table_absolute = 0;
      if (strings_ok &&
          checked_add(loader_base, loader.string_offset,
                      string_table_absolute) &&
          loader.string_length != 0U) {
        std::uint64_t string_table_end = 0;
        if (checked_add(string_table_absolute, loader.string_length,
                        string_table_end) &&
            string_table_end > file_size()) {
          add(Rule::LoaderTableOutOfBounds, string_table_absolute,
              section_number,
              "loader symbol string table extends beyond the input file");
        }
      }

      if (symbols_ok && strings_ok) {
        for (std::uint64_t symbol = 0; symbol < loader.symbol_count; ++symbol) {
          const std::uint64_t record_offset =
              loader_base + loader.symbol_offset +
              symbol * kLoaderSymbolSize;
          std::uint32_t name_offset = 0;
          std::uint16_t raw_section_number = 0;
          if (!read_u32(record_offset + 8, name_offset) ||
              !read_u16(record_offset + 12, raw_section_number)) {
            break;
          }

          const std::int16_t symbol_section = signed16(raw_section_number);
          if (!section_number_is_valid(symbol_section,
                                       header_.section_count)) {
            add(Rule::InvalidSectionIndex, record_offset + 12,
                section_number,
                "loader symbol " + std::to_string(symbol) +
                    " references nonexistent section number " +
                    std::to_string(symbol_section));
          }

          if (loader.string_length == 0U ||
              name_offset >= loader.string_length) {
            add(Rule::LoaderStringOutOfBounds, record_offset + 8,
                section_number,
                "loader symbol " + std::to_string(symbol) +
                    " name offset is outside the declared loader string table");
            continue;
          }

          const std::uint64_t name_start =
              string_table_absolute + static_cast<std::uint64_t>(name_offset);
          const std::uint64_t remaining =
              static_cast<std::uint64_t>(loader.string_length) - name_offset;
          if (!string_is_terminated(name_start, remaining)) {
            add(Rule::LoaderStringNotTerminated, name_start, section_number,
                "loader symbol " + std::to_string(symbol) +
                    " name is not NUL-terminated inside the declared string table");
          }
        }
      }

      if (imports_ok && loader.import_count != 0U &&
          loader.import_string_length == 0U) {
        std::uint64_t diagnostic_offset = loader_base;
        std::uint64_t absolute_offset = 0;
        if (checked_add(loader_base, loader.import_offset, absolute_offset)) {
          diagnostic_offset = absolute_offset;
        }
        add(Rule::LoaderStringNotTerminated, diagnostic_offset,
            section_number,
            "loader declares imported files but its import string table is empty");
      } else if (imports_ok && loader.import_string_length != 0U) {
        std::uint64_t import_absolute = 0;
        if (!checked_add(loader_base, loader.import_offset,
                         import_absolute)) {
          add(Rule::ArithmeticOverflow, loader_base + 24, section_number,
              "loader import string table offset wraps the 64-bit address space");
        } else {
          std::uint64_t cursor = 0;
          const std::uint64_t import_length = loader.import_string_length;
          for (std::uint32_t import = 0; import < loader.import_count;
               ++import) {
            if (cursor >= import_length) {
              add(Rule::LoaderStringNotTerminated,
                  import_absolute + cursor, section_number,
                  "loader import string " + std::to_string(import) +
                      " exceeds the declared import string table length");
              break;
            }
            const std::uint64_t remaining = import_length - cursor;
            const std::uint64_t start = import_absolute + cursor;
            if (!string_is_terminated(start, remaining)) {
              add(Rule::LoaderStringNotTerminated, start, section_number,
                  "loader import string " + std::to_string(import) +
                      " is not NUL-terminated inside the declared import "
                      "string table");
              break;
            }
            const std::size_t position = static_cast<std::size_t>(start);
            const std::size_t end =
                position + static_cast<std::size_t>(remaining);
            std::size_t terminator = position;
            while (terminator < end && data_[terminator] != 0U) {
              ++terminator;
            }
            cursor += static_cast<std::uint64_t>(terminator - position) + 1U;
          }
        }
      }

      if (relocations_ok && loader.relocation_count != 0U) {
        for (std::uint64_t relocation = 0;
             relocation < loader.relocation_count; ++relocation) {
          const std::uint64_t record_offset =
              loader_base + loader.relocation_offset +
              relocation * kLoaderRelocationSize;
          std::uint16_t raw_section_number = 0;
          std::uint32_t raw_symbol_index = 0;
          if (!read_u16(record_offset + 10, raw_section_number) ||
              !read_u32(record_offset + 12, raw_symbol_index)) {
            break;
          }

          const std::int16_t relocated_section =
              signed16(raw_section_number);
          if (relocated_section < 0 ||
              static_cast<std::uint32_t>(relocated_section) >
                  header_.section_count) {
            add(Rule::InvalidSectionIndex, record_offset + 10,
                section_number,
                "loader relocation " + std::to_string(relocation) +
                    " references nonexistent section number " +
                    std::to_string(relocated_section));
          }

          const std::int32_t symbol_index = signed32(raw_symbol_index);
          if (symbol_index < 0 ||
              static_cast<std::uint64_t>(symbol_index) >=
                  loader.symbol_count) {
            add(Rule::RelocationSymbolOutOfRange, record_offset + 12,
                section_number,
                "loader relocation " + std::to_string(relocation) +
                    " references symbol index " +
                    std::to_string(symbol_index) +
                    " outside the loader symbol table");
          }
        }
      }
    }
  }

  void validate_virtual_layout() {
    if (virtual_intervals_.empty()) {
      return;
    }

    std::vector<Interval> sorted = virtual_intervals_;
    std::sort(sorted.begin(), sorted.end(),
              [](const Interval& left, const Interval& right) {
                if (left.begin != right.begin) {
                  return left.begin < right.begin;
                }
                return left.end < right.end;
              });

    std::uint64_t maximum_end = sorted[0].end;
    const Interval* maximum_item = &sorted[0];
    for (std::size_t index = 1; index < sorted.size(); ++index) {
      if (sorted[index].begin < maximum_end) {
        add(Rule::VirtualSectionOverlap, sorted[index].begin,
            sorted[index].section_index,
            sorted[index].label + " virtual range overlaps " +
                maximum_item->label);
      }
      if (sorted[index].end > maximum_end) {
        maximum_end = sorted[index].end;
        maximum_item = &sorted[index];
      }
    }
  }

  void check_physical_overlaps() {
    if (physical_intervals_.size() < 2U) {
      return;
    }

    std::vector<Interval> sorted = physical_intervals_;
    std::sort(sorted.begin(), sorted.end(),
              [](const Interval& left, const Interval& right) {
                if (left.begin != right.begin) {
                  return left.begin < right.begin;
                }
                return left.end < right.end;
              });

    std::uint64_t maximum_end = sorted[0].end;
    const Interval* maximum_item = &sorted[0];
    for (std::size_t index = 1; index < sorted.size(); ++index) {
      if (sorted[index].begin < maximum_end) {
        add(Rule::PhysicalOverlap, sorted[index].begin,
            sorted[index].section_index,
            sorted[index].label + " file range overlaps " +
                maximum_item->label);
      }
      if (sorted[index].end > maximum_end) {
        maximum_end = sorted[index].end;
        maximum_item = &sorted[index];
      }
    }
  }

  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  Report report_;
  FileHeader header_;
  [[maybe_unused]] AoutHeader aout_;
  std::uint64_t section_table_offset_ = kFileHeaderSize;
  std::vector<SectionHeader> sections_;
  std::vector<std::uint8_t> symbol_slots_;
  bool symbol_layout_complete_ = false;
  std::vector<Interval> physical_intervals_;
  std::vector<Interval> virtual_intervals_;
};

}  // namespace

bool Report::has_rule(Rule rule) const noexcept {
  return std::any_of(findings.begin(), findings.end(),
                     [rule](const Finding& finding) {
                       return finding.rule == rule;
                     });
}

const char* to_string(Rule rule) noexcept {
  switch (rule) {
    case Rule::InvalidInput:
      return "invalid-input";
    case Rule::TruncatedFile:
      return "truncated-file";
    case Rule::InvalidMagic:
      return "invalid-magic";
    case Rule::ArithmeticOverflow:
      return "arithmetic-overflow";
    case Rule::TableOutOfBounds:
      return "table-out-of-bounds";
    case Rule::PhysicalOverlap:
      return "physical-overlap";
    case Rule::SymbolAuxOverrun:
      return "symbol-aux-overrun";
    case Rule::RelocationSymbolOutOfRange:
      return "relocation-symbol-out-of-range";
    case Rule::RelocationHitsAuxSymbol:
      return "relocation-hits-aux-symbol";
    case Rule::LoaderHeaderOutOfBounds:
      return "loader-header-out-of-bounds";
    case Rule::LoaderTableOutOfBounds:
      return "loader-table-out-of-bounds";
    case Rule::LoaderTableOverlap:
      return "loader-table-overlap";
    case Rule::LoaderStringOutOfBounds:
      return "loader-string-out-of-bounds";
    case Rule::LoaderStringNotTerminated:
      return "loader-string-not-terminated";
    case Rule::VirtualAddressOverflow:
      return "virtual-address-overflow";
    case Rule::VirtualSectionOverlap:
      return "virtual-section-overlap";
    case Rule::WritableExecutableSection:
      return "writable-executable-section";
    case Rule::InvalidSectionIndex:
      return "invalid-section-index";
  }
  return "unknown";
}

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::Low:
      return "low";
    case Severity::Medium:
      return "medium";
    case Severity::High:
      return "high";
    case Severity::Critical:
      return "critical";
  }
  return "unknown";
}

Report analyze(const std::uint8_t* data, std::size_t size) {
  Analyzer analyzer(data, size);
  return analyzer.run();
}

Report analyze(const std::vector<std::uint8_t>& image) {
  return analyze(image.data(), image.size());
}

}  // namespace xcoff64
