#include "pe_import_audit/pe_import_audit.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pe_import_audit {
namespace {

constexpr std::uint32_t kDosMagic = 0x5A4D;
constexpr std::uint32_t kPeSignature = 0x00004550;
constexpr std::uint16_t kPe32Magic = 0x010B;
constexpr std::uint16_t kPe32PlusMagic = 0x020B;
constexpr std::uint32_t kImportDirectoryIndex = 1;
constexpr std::uint32_t kExportDirectoryIndex = 0;
constexpr std::uint64_t kMaxU32 =
    static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max());

struct DataDirectory {
  std::uint32_t rva = 0;
  std::uint32_t size = 0;
};

struct Section {
  std::uint32_t virtual_address = 0;
  std::uint32_t virtual_size = 0;
  std::uint32_t raw_size = 0;
  std::uint32_t raw_offset = 0;
  std::uint64_t virtual_end = 0;
  std::uint64_t raw_end = 0;
};

struct ParsedPe {
  bool pe32plus = false;
  std::uint32_t size_of_headers = 0;
  std::uint32_t size_of_image = 0;
  std::uint32_t directory_count = 0;
  std::vector<Section> sections;
  std::vector<DataDirectory> directories;
};

struct FileRange {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
};

[[nodiscard]] bool checkedAdd(std::uint64_t left, std::uint64_t right,
                              std::uint64_t& result) noexcept {
  if (left > std::numeric_limits<std::uint64_t>::max() - right) {
    return false;
  }
  result = left + right;
  return true;
}

[[nodiscard]] AuditError makeError(ErrorCode code, std::string message,
                                   std::uint64_t rva = 0,
                                   std::uint64_t file_offset = 0,
                                   std::string dll = {},
                                   std::string symbol = {}) {
  AuditError error;
  error.code = code;
  error.message = std::move(message);
  error.rva = rva;
  error.file_offset = file_offset;
  error.dll = std::move(dll);
  error.symbol = std::move(symbol);
  return error;
}

[[nodiscard]] bool readU16(ByteView image, std::uint64_t offset,
                           std::uint16_t& value) noexcept {
  if (offset > static_cast<std::uint64_t>(image.size) ||
      static_cast<std::uint64_t>(image.size) - offset < 2) {
    return false;
  }
  const std::size_t index = static_cast<std::size_t>(offset);
  value = static_cast<std::uint16_t>(image.data[index]);
  value = static_cast<std::uint16_t>(
      value | static_cast<std::uint16_t>(
                  static_cast<std::uint16_t>(image.data[index + 1U]) << 8U));
  return true;
}

[[nodiscard]] bool readU32(ByteView image, std::uint64_t offset,
                           std::uint32_t& value) noexcept {
  if (offset > static_cast<std::uint64_t>(image.size) ||
      static_cast<std::uint64_t>(image.size) - offset < 4) {
    return false;
  }
  const std::size_t index = static_cast<std::size_t>(offset);
  std::uint32_t decoded = static_cast<std::uint32_t>(image.data[index]);
  decoded |= static_cast<std::uint32_t>(image.data[index + 1U]) << 8U;
  decoded |= static_cast<std::uint32_t>(image.data[index + 2U]) << 16U;
  decoded |= static_cast<std::uint32_t>(image.data[index + 3U]) << 24U;
  value = decoded;
  return true;
}

[[nodiscard]] bool readU64(ByteView image, std::uint64_t offset,
                           std::uint64_t& value) noexcept {
  std::uint32_t low = 0;
  std::uint32_t high = 0;
  if (!readU32(image, offset, low) ||
      !readU32(image, offset + 4U, high)) {
    return false;
  }
  value = static_cast<std::uint64_t>(low) |
          (static_cast<std::uint64_t>(high) << 32U);
  return true;
}

[[nodiscard]] bool rangesOverlap(const FileRange& left,
                                 const FileRange& right) noexcept {
  return left.begin < right.end && right.begin < left.end;
}

[[nodiscard]] bool isZeroDescriptor(const std::uint32_t fields[5]) noexcept {
  return fields[0] == 0 && fields[1] == 0 && fields[2] == 0 &&
         fields[3] == 0 && fields[4] == 0;
}

[[nodiscard]] bool isAsciiVisible(std::uint8_t value,
                                  bool allow_space) noexcept {
  if (value == static_cast<std::uint8_t>(' ')) {
    return allow_space;
  }
  return value >= 0x21U && value <= 0x7EU;
}

[[nodiscard]] bool isAllowedSymbolChar(std::uint8_t value,
                                       bool allow_space) noexcept {
  if (!isAsciiVisible(value, allow_space)) {
    return false;
  }
  return value != static_cast<std::uint8_t>('/') &&
         value != static_cast<std::uint8_t>('\\') &&
         value != static_cast<std::uint8_t>(':');
}

[[nodiscard]] std::string asciiLower(std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (const char character : text) {
    const unsigned char byte = static_cast<unsigned char>(character);
    if (byte >= static_cast<unsigned char>('A') &&
        byte <= static_cast<unsigned char>('Z')) {
      result.push_back(
          static_cast<char>(byte - static_cast<unsigned char>('A') +
                            static_cast<unsigned char>('a')));
    } else {
      result.push_back(character);
    }
  }
  return result;
}

[[nodiscard]] bool validateDllName(std::string_view name, AuditError& error,
                                   std::uint64_t rva,
                                   std::uint64_t file_offset) {
  if (name.empty()) {
    error = makeError(ErrorCode::EmptyDllName, "DLL name is empty", rva,
                      file_offset);
    return false;
  }
  if (name.size() > 255U) {
    error = makeError(ErrorCode::InvalidDllName, "DLL name is too long", rva,
                      file_offset);
    return false;
  }
  if (name.find("..") != std::string_view::npos) {
    error = makeError(ErrorCode::DllNamePathTraversal,
                      "DLL name contains a parent-directory component", rva,
                      file_offset);
    return false;
  }
  if (name.front() == '.' || name.back() == '.') {
    error = makeError(ErrorCode::InvalidDllName,
                      "DLL name has a leading or trailing dot", rva,
                      file_offset);
    return false;
  }
  for (const char character : name) {
    const std::uint8_t byte = static_cast<std::uint8_t>(character);
    if (byte == static_cast<std::uint8_t>(':')) {
      error = makeError(ErrorCode::DllNameDriveLetter,
                        "DLL name contains a drive separator", rva,
                        file_offset);
      return false;
    }
    if (byte == static_cast<std::uint8_t>('\\') ||
        byte == static_cast<std::uint8_t>('/')) {
      error = makeError(ErrorCode::DllNamePathTraversal,
                        "DLL name contains a path separator", rva,
                        file_offset);
      return false;
    }
    if (!isAsciiVisible(byte, false)) {
      error = makeError(ErrorCode::DllNameInvalidChar,
                        "DLL name contains a control, space, or non-ASCII byte",
                        rva, file_offset);
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool parsePe(ByteView image, const AuditPolicy& policy,
                           ParsedPe& parsed, AuditError& error) {
  if (image.data == nullptr || image.size == 0U) {
    error = makeError(ErrorCode::InvalidImage, "image view is empty");
    return false;
  }
  if (image.size < 64U) {
    error = makeError(ErrorCode::ImageTooSmall,
                      "image is smaller than a DOS header");
    return false;
  }

  std::uint16_t dos_magic = 0;
  std::uint32_t pe_offset = 0;
  if (!readU16(image, 0U, dos_magic) || dos_magic != kDosMagic) {
    error = makeError(ErrorCode::InvalidDosMagic, "invalid DOS magic");
    return false;
  }
  if (!readU32(image, 0x3CU, pe_offset)) {
    error = makeError(ErrorCode::InvalidPeOffset,
                      "truncated DOS e_lfanew");
    return false;
  }
  std::uint64_t pe_header_end = 0;
  if (pe_offset < 64U || !checkedAdd(pe_offset, 24U, pe_header_end) ||
      pe_header_end > static_cast<std::uint64_t>(image.size)) {
    error = makeError(ErrorCode::InvalidPeOffset,
                      "e_lfanew does not point to a complete PE header",
                      pe_offset);
    return false;
  }

  std::uint32_t signature = 0;
  if (!readU32(image, pe_offset, signature) ||
      signature != kPeSignature) {
    error = makeError(ErrorCode::InvalidPeSignature,
                      "invalid PE signature", pe_offset);
    return false;
  }

  const std::uint64_t file_header = static_cast<std::uint64_t>(pe_offset) + 4U;
  std::uint16_t section_count = 0;
  std::uint16_t optional_size = 0;
  if (!readU16(image, file_header + 2U, section_count) ||
      !readU16(image, file_header + 16U, optional_size)) {
    error = makeError(ErrorCode::InvalidFileHeader,
                      "truncated IMAGE_FILE_HEADER", pe_offset);
    return false;
  }
  if (section_count == 0U) {
    error = makeError(ErrorCode::InvalidSectionTable,
                      "PE image has no sections", pe_offset);
    return false;
  }
  if (section_count > policy.max_sections) {
    error = makeError(ErrorCode::TooManySections,
                      "section count exceeds policy limit", pe_offset);
    return false;
  }

  const std::uint64_t optional_offset = file_header + 20U;
  std::uint64_t optional_end = 0;
  if (!checkedAdd(optional_offset, optional_size, optional_end) ||
      optional_end > static_cast<std::uint64_t>(image.size) ||
      optional_size < 2U) {
    error = makeError(ErrorCode::InvalidOptionalHeader,
                      "optional header is truncated", optional_offset);
    return false;
  }

  std::uint16_t optional_magic = 0;
  if (!readU16(image, optional_offset, optional_magic)) {
    error = makeError(ErrorCode::InvalidOptionalHeader,
                      "missing optional-header magic", optional_offset);
    return false;
  }
  bool pe32plus = false;
  if (optional_magic == kPe32Magic) {
    pe32plus = false;
  } else if (optional_magic == kPe32PlusMagic) {
    pe32plus = true;
  } else {
    error = makeError(ErrorCode::UnsupportedOptionalHeader,
                      "unsupported optional-header magic", optional_offset);
    return false;
  }

  const std::uint16_t minimum_optional_size = pe32plus ? 112U : 96U;
  if (optional_size < minimum_optional_size) {
    error = makeError(ErrorCode::InvalidOptionalHeader,
                      "optional header is shorter than its fixed fields",
                      optional_offset);
    return false;
  }

  const std::uint64_t size_of_image_offset = optional_offset + 56U;
  const std::uint64_t size_of_headers_offset = optional_offset + 60U;
  const std::uint64_t rva_count_offset =
      optional_offset + (pe32plus ? 108U : 92U);
  const std::uint64_t directory_offset =
      optional_offset + (pe32plus ? 112U : 96U);

  std::uint32_t size_of_image = 0;
  std::uint32_t size_of_headers = 0;
  std::uint32_t rva_count = 0;
  if (!readU32(image, size_of_image_offset, size_of_image) ||
      !readU32(image, size_of_headers_offset, size_of_headers) ||
      !readU32(image, rva_count_offset, rva_count)) {
    error = makeError(ErrorCode::InvalidOptionalHeader,
                      "optional-header fields are truncated", optional_offset);
    return false;
  }
  if (size_of_image == 0U) {
    error = makeError(ErrorCode::InvalidSizeOfImage,
                      "SizeOfImage is zero", optional_offset);
    return false;
  }
  if (size_of_headers == 0U ||
      static_cast<std::uint64_t>(size_of_headers) >
          static_cast<std::uint64_t>(image.size)) {
    error = makeError(ErrorCode::InvalidOptionalHeader,
                      "SizeOfHeaders is zero or exceeds the file",
                      optional_offset);
    return false;
  }

  const std::uint64_t optional_available =
      static_cast<std::uint64_t>(optional_size) -
      (directory_offset - optional_offset);
  const std::uint64_t available_directories = optional_available / 8U;
  if (static_cast<std::uint64_t>(rva_count) > available_directories) {
    error = makeError(ErrorCode::InvalidDataDirectories,
                      "NumberOfRvaAndSizes exceeds the optional header",
                      optional_offset);
    return false;
  }
  const std::uint32_t copied_directories =
      std::min<std::uint32_t>(rva_count, 16U);
  parsed.directory_count = rva_count;
  parsed.directories.assign(16U, DataDirectory{});
  for (std::uint32_t index = 0; index < copied_directories; ++index) {
    std::uint32_t rva = 0;
    std::uint32_t size = 0;
    const std::uint64_t entry_offset =
        directory_offset + static_cast<std::uint64_t>(index) * 8U;
    if (!readU32(image, entry_offset, rva) ||
        !readU32(image, entry_offset + 4U, size)) {
      error = makeError(ErrorCode::InvalidDataDirectories,
                        "data directory is truncated", entry_offset);
      return false;
    }
    parsed.directories[index].rva = rva;
    parsed.directories[index].size = size;
  }

  const std::uint64_t section_table_offset = optional_end;
  const std::uint64_t section_table_size =
      static_cast<std::uint64_t>(section_count) * 40U;
  std::uint64_t section_table_end = 0;
  if (!checkedAdd(section_table_offset, section_table_size,
                  section_table_end) ||
      section_table_end > static_cast<std::uint64_t>(image.size) ||
      section_table_end >
          static_cast<std::uint64_t>(size_of_headers)) {
    error = makeError(ErrorCode::InvalidSectionTable,
                      "section table is truncated or outside headers",
                      section_table_offset);
    return false;
  }

  parsed.pe32plus = pe32plus;
  parsed.size_of_headers = size_of_headers;
  parsed.size_of_image = size_of_image;
  parsed.sections.reserve(section_count);

  for (std::uint32_t index = 0; index < section_count; ++index) {
    const std::uint64_t entry_offset =
        section_table_offset + static_cast<std::uint64_t>(index) * 40U;
    Section section;
    if (!readU32(image, entry_offset + 8U, section.virtual_size) ||
        !readU32(image, entry_offset + 12U, section.virtual_address) ||
        !readU32(image, entry_offset + 16U, section.raw_size) ||
        !readU32(image, entry_offset + 20U, section.raw_offset)) {
      error = makeError(ErrorCode::InvalidSectionTable,
                        "truncated IMAGE_SECTION_HEADER", entry_offset);
      return false;
    }

    const std::uint32_t mapped_size =
        std::max(section.virtual_size, section.raw_size);
    std::uint64_t virtual_end = 0;
    if (!checkedAdd(section.virtual_address, mapped_size, virtual_end) ||
        virtual_end > static_cast<std::uint64_t>(size_of_image)) {
      error = makeError(ErrorCode::InvalidSizeOfImage,
                        "section virtual range wraps or exceeds SizeOfImage",
                        section.virtual_address, entry_offset);
      return false;
    }
    if (mapped_size > 0U &&
        section.virtual_address < static_cast<std::uint32_t>(size_of_headers)) {
      error = makeError(ErrorCode::SectionOverlapsHeaders,
                        "section virtual range overlaps PE headers",
                        section.virtual_address, entry_offset);
      return false;
    }
    section.virtual_end = virtual_end;

    std::uint64_t raw_end = 0;
    if (!checkedAdd(section.raw_offset, section.raw_size, raw_end) ||
        raw_end > kMaxU32 ||
        raw_end > static_cast<std::uint64_t>(image.size)) {
      error = makeError(ErrorCode::SectionOutOfFile,
                        "section raw range wraps or exceeds the file",
                        section.virtual_address, section.raw_offset);
      return false;
    }
    if (section.raw_size > 0U &&
        section.raw_offset < static_cast<std::uint32_t>(size_of_headers)) {
      error = makeError(ErrorCode::SectionOverlapsHeaders,
                        "section raw range overlaps PE headers",
                        section.virtual_address, section.raw_offset);
      return false;
    }
    section.raw_end = raw_end;
    parsed.sections.push_back(section);
  }

  for (std::size_t left = 0; left < parsed.sections.size(); ++left) {
    for (std::size_t right = left + 1U; right < parsed.sections.size();
         ++right) {
      const Section& first = parsed.sections[left];
      const Section& second = parsed.sections[right];
      const FileRange first_virtual{first.virtual_address, first.virtual_end};
      const FileRange second_virtual{second.virtual_address,
                                     second.virtual_end};
      if (first_virtual.begin != first_virtual.end &&
          second_virtual.begin != second_virtual.end &&
          rangesOverlap(first_virtual, second_virtual)) {
        error = makeError(ErrorCode::SectionVirtualOverlap,
                          "section virtual ranges overlap",
                          second.virtual_address);
        return false;
      }
      const FileRange first_raw{first.raw_offset, first.raw_end};
      const FileRange second_raw{second.raw_offset, second.raw_end};
      if (first.raw_size > 0U && second.raw_size > 0U &&
          rangesOverlap(first_raw, second_raw)) {
        error = makeError(ErrorCode::SectionPhysicalOverlap,
                          "section raw ranges overlap", second.virtual_address,
                          second.raw_offset);
        return false;
      }
    }
  }

  return true;
}

[[nodiscard]] const Section* findVirtualSection(const ParsedPe& parsed,
                                                 std::uint64_t rva) noexcept {
  for (const Section& section : parsed.sections) {
    if (rva >= section.virtual_address && rva < section.virtual_end) {
      return &section;
    }
  }
  return nullptr;
}

[[nodiscard]] bool mapRange(ByteView image, const ParsedPe& parsed,
                            std::uint64_t rva, std::uint64_t length,
                            std::uint64_t& file_offset, const Section*& section,
                            AuditError& error, ErrorCode unmapped_code,
                            const char* what) {
  if (length == 0U) {
    error = makeError(unmapped_code, std::string(what) + " has zero length",
                      rva);
    return false;
  }
  const Section* found = findVirtualSection(parsed, rva);
  if (found == nullptr) {
    error = makeError(unmapped_code,
                      std::string(what) + " RVA is outside every section", rva);
    return false;
  }
  const std::uint64_t offset_in_section =
      rva - static_cast<std::uint64_t>(found->virtual_address);
  if (offset_in_section >= static_cast<std::uint64_t>(found->raw_size) ||
      length > static_cast<std::uint64_t>(found->raw_size) - offset_in_section) {
    error = makeError(unmapped_code,
                      std::string(what) +
                          " points into a section hole or crosses its raw end",
                      rva, found->raw_offset);
    return false;
  }
  std::uint64_t mapped = 0;
  if (!checkedAdd(found->raw_offset, offset_in_section, mapped) ||
      mapped > static_cast<std::uint64_t>(image.size) ||
      length > static_cast<std::uint64_t>(image.size) - mapped) {
    error = makeError(unmapped_code,
                      std::string(what) + " maps outside the file", rva,
                      mapped);
    return false;
  }
  file_offset = mapped;
  section = found;
  return true;
}

[[nodiscard]] bool readStringAtRva(
    ByteView image, const ParsedPe& parsed, std::uint64_t rva,
    std::uint32_t max_bytes, bool allow_space, bool allow_path_characters,
    std::string& text, FileRange& full_range, AuditError& error,
    ErrorCode pointer_code, ErrorCode invalid_char_code,
    ErrorCode too_long_code, ErrorCode unterminated_code, const char* what) {
  std::uint64_t file_offset = 0;
  const Section* section = nullptr;
  if (!mapRange(image, parsed, rva, 1U, file_offset, section, error,
                pointer_code, what)) {
    return false;
  }
  const std::uint64_t section_available = section->raw_end - file_offset;
  if (section_available == 0U) {
    error = makeError(unterminated_code,
                      std::string(what) + " has no terminator in its section",
                      rva, file_offset);
    return false;
  }

  text.clear();
  for (std::uint64_t index = 0; index < section_available; ++index) {
    const std::uint8_t value =
        image.data[static_cast<std::size_t>(file_offset + index)];
    if (value == 0U) {
      full_range.begin = file_offset;
      full_range.end = file_offset + index + 1U;
      return true;
    }
    if (static_cast<std::uint64_t>(text.size()) >=
        static_cast<std::uint64_t>(max_bytes)) {
      error = makeError(too_long_code,
                        std::string(what) + " exceeds the policy length limit",
                        rva, file_offset + index);
      return false;
    }
    const bool character_valid =
        allow_path_characters
            ? isAsciiVisible(value, allow_space)
            : isAllowedSymbolChar(value, allow_space);
    if (!character_valid) {
      error = makeError(invalid_char_code,
                        std::string(what) +
                            " contains a disallowed or non-ASCII byte",
                        rva + index, file_offset + index);
      return false;
    }
    text.push_back(static_cast<char>(value));
  }

  error = makeError(unterminated_code,
                    std::string(what) + " is not NUL-terminated within one section",
                    rva, file_offset);
  return false;
}

}  // namespace

ImportAudit audit_imports(ByteView image, const AuditPolicy& policy) {
  ImportAudit result;
  ParsedPe parsed;
  if (!parsePe(image, policy, parsed, result.error)) {
    return result;
  }
  result.pe32plus = parsed.pe32plus;

  if (parsed.directory_count <= kImportDirectoryIndex) {
    result.error = makeError(ErrorCode::ImportDirectoryInvalid,
                             "optional header declares no import data directory");
    return result;
  }
  const DataDirectory directory =
      parsed.directories[kImportDirectoryIndex];
  if (directory.rva == 0U && directory.size == 0U) {
    return result;
  }
  if (directory.rva == 0U || directory.size == 0U) {
    result.error = makeError(ErrorCode::ImportDirectoryInvalid,
                             "import directory RVA/size is partially zero",
                             directory.rva);
    return result;
  }

  std::uint64_t directory_end = 0;
  if (!checkedAdd(directory.rva, directory.size, directory_end) ||
      directory_end > kMaxU32) {
    result.error = makeError(ErrorCode::ImportDirectoryInvalid,
                             "import directory range wraps", directory.rva);
    return result;
  }
  if (directory.size < 20U) {
    result.error = makeError(ErrorCode::ImportDescriptorTruncated,
                             "import directory cannot hold one descriptor",
                             directory.rva);
    return result;
  }

  std::uint64_t directory_file_offset = 0;
  const Section* directory_section = nullptr;
  if (!mapRange(image, parsed, directory.rva, directory.size,
                directory_file_offset, directory_section, result.error,
                ErrorCode::ImportDirectoryInvalid, "import directory")) {
    return result;
  }

  std::vector<FileRange> metadata_ranges;
  metadata_ranges.push_back(
      FileRange{directory_file_offset,
                directory_file_offset +
                    static_cast<std::uint64_t>(directory.size)});

  std::vector<FileRange> iat_ranges;
  std::set<std::string> normalized_dll_names;
  std::uint64_t descriptor_rva = directory.rva;
  std::uint32_t descriptor_count = 0;
  bool terminated = false;

  while (descriptor_rva < directory_end) {
    if (directory_end - descriptor_rva < 20U) {
      result.error = makeError(
          ErrorCode::ImportDirectoryUnterminated,
          "import directory ends before a full all-zero descriptor",
          descriptor_rva, directory_file_offset);
      return result;
    }
    std::uint64_t descriptor_file_offset = 0;
    const Section* descriptor_section = nullptr;
    if (!mapRange(image, parsed, descriptor_rva, 20U,
                  descriptor_file_offset, descriptor_section, result.error,
                  ErrorCode::ImportDescriptorTruncated,
                  "IMAGE_IMPORT_DESCRIPTOR")) {
      return result;
    }

    std::uint32_t fields[5] = {};
    for (std::uint32_t field = 0; field < 5U; ++field) {
      if (!readU32(image, descriptor_file_offset +
                               static_cast<std::uint64_t>(field) * 4U,
                    fields[field])) {
        result.error = makeError(ErrorCode::ImportDescriptorTruncated,
                                 "truncated IMAGE_IMPORT_DESCRIPTOR",
                                 descriptor_rva, descriptor_file_offset);
        return result;
      }
    }
    if (isZeroDescriptor(fields)) {
      terminated = true;
      break;
    }
    if (descriptor_count >= policy.max_import_descriptors) {
      result.error = makeError(ErrorCode::TooManyImportDescriptors,
                               "import descriptor count exceeds policy limit",
                               descriptor_rva, descriptor_file_offset);
      return result;
    }

    const std::uint32_t original_first_thunk = fields[0];
    const std::uint32_t name_rva = fields[3];
    const std::uint32_t first_thunk = fields[4];
    if (name_rva == 0U) {
      result.error = makeError(ErrorCode::InvalidDllName,
                               "import descriptor has a null Name RVA",
                               descriptor_rva, descriptor_file_offset);
      return result;
    }

    std::string dll_name;
    FileRange name_range;
    if (!readStringAtRva(image, parsed, name_rva, policy.max_name_bytes,
                         false, true, dll_name, name_range, result.error,
                         ErrorCode::InvalidDllName,
                         ErrorCode::DllNameInvalidChar,
                         ErrorCode::InvalidDllName,
                         ErrorCode::InvalidDllName,
                         "imported DLL name")) {
      return result;
    }
    if (!validateDllName(dll_name, result.error, name_rva,
                         name_range.begin)) {
      return result;
    }
    metadata_ranges.push_back(name_range);
    const std::string normalized_name = asciiLower(dll_name);
    if (!normalized_dll_names.insert(normalized_name).second) {
      result.error = makeError(ErrorCode::DuplicateDllName,
                               "duplicate DLL name after case folding", name_rva,
                               name_range.begin, dll_name);
      return result;
    }

    if (original_first_thunk == 0U) {
      result.error = makeError(ErrorCode::InvalidIltPointer,
                               "OriginalFirstThunk is null", descriptor_rva,
                               descriptor_file_offset, dll_name);
      return result;
    }
    if (first_thunk == 0U) {
      result.error = makeError(ErrorCode::InvalidIatPointer,
                               "FirstThunk is null", descriptor_rva,
                               descriptor_file_offset, dll_name);
      return result;
    }

    std::uint64_t ilt_file_offset = 0;
    const Section* ilt_section = nullptr;
    std::uint64_t iat_file_offset = 0;
    const Section* iat_section = nullptr;
    const std::uint32_t thunk_width = parsed.pe32plus ? 8U : 4U;
    if (!mapRange(image, parsed, original_first_thunk, thunk_width,
                  ilt_file_offset, ilt_section, result.error,
                  ErrorCode::InvalidIltPointer, "ILT")) {
      result.error.dll = dll_name;
      return result;
    }
    if (!mapRange(image, parsed, first_thunk, thunk_width, iat_file_offset,
                  iat_section, result.error, ErrorCode::InvalidIatPointer,
                  "IAT")) {
      result.error.dll = dll_name;
      return result;
    }

    ImportedDll imported;
    imported.name = dll_name;
    imported.descriptor_rva = static_cast<std::uint32_t>(descriptor_rva);
    imported.name_rva = name_rva;
    imported.ilt_rva = original_first_thunk;
    imported.iat_rva = first_thunk;

    std::uint64_t ilt_position = original_first_thunk;
    std::uint64_t iat_position = first_thunk;
    std::uint64_t ilt_bytes = 0;
    std::uint64_t iat_bytes = 0;
    bool table_terminated = false;

    while (true) {
      if (imported.symbols.size() > policy.max_thunks_per_dll) {
        result.error = makeError(ErrorCode::TooManyThunks,
                                 "thunk count exceeds policy limit",
                                 ilt_position, ilt_file_offset, dll_name);
        return result;
      }
      std::uint64_t current_ilt_file = 0;
      const Section* current_ilt_section = nullptr;
      std::uint64_t current_iat_file = 0;
      const Section* current_iat_section = nullptr;
      if (!mapRange(image, parsed, ilt_position, thunk_width,
                    current_ilt_file, current_ilt_section, result.error,
                    ErrorCode::UnterminatedThunkTable, "ILT entry")) {
        result.error.dll = dll_name;
        return result;
      }
      if (!mapRange(image, parsed, iat_position, thunk_width,
                    current_iat_file, current_iat_section, result.error,
                    ErrorCode::UnterminatedThunkTable, "IAT entry")) {
        result.error.dll = dll_name;
        return result;
      }

      std::uint64_t ilt_value = 0;
      std::uint64_t iat_value = 0;
      if (parsed.pe32plus) {
        if (!readU64(image, current_ilt_file, ilt_value) ||
            !readU64(image, current_iat_file, iat_value)) {
          result.error = makeError(ErrorCode::UnterminatedThunkTable,
                                   "truncated 64-bit thunk", ilt_position,
                                   current_ilt_file, dll_name);
          return result;
        }
      } else {
        std::uint32_t ilt32 = 0;
        std::uint32_t iat32 = 0;
        if (!readU32(image, current_ilt_file, ilt32) ||
            !readU32(image, current_iat_file, iat32)) {
          result.error = makeError(ErrorCode::UnterminatedThunkTable,
                                   "truncated 32-bit thunk", ilt_position,
                                   current_ilt_file, dll_name);
          return result;
        }
        ilt_value = static_cast<std::uint64_t>(ilt32);
        iat_value = static_cast<std::uint64_t>(iat32);
      }

      if (ilt_value == 0U) {
        if (iat_value != 0U) {
          result.error = makeError(
              ErrorCode::ThunkCountMismatch,
              "ILT terminates before a non-zero IAT entry", iat_position,
              current_iat_file, dll_name);
          return result;
        }
        ilt_bytes = ilt_position - original_first_thunk + thunk_width;
        iat_bytes = iat_position - first_thunk + thunk_width;
        table_terminated = true;
        break;
      }
      if (iat_value == 0U) {
        result.error = makeError(
            ErrorCode::ThunkCountMismatch,
            "IAT terminates before a non-zero ILT entry", ilt_position,
            current_ilt_file, dll_name);
        return result;
      }
      if (ilt_value != iat_value) {
        result.error = makeError(
            ErrorCode::ThunkValueMismatch,
            "ILT and IAT entries differ; dual-view import tampering",
            ilt_position, current_ilt_file, dll_name);
        return result;
      }

      ImportedSymbol symbol;
      symbol.ilt_value = ilt_value;
      symbol.iat_value = iat_value;
      symbol.ilt_file_offset = current_ilt_file;
      symbol.iat_file_offset = current_iat_file;

      const std::uint64_t ordinal_flag =
          parsed.pe32plus ? 0x8000000000000000ULL : 0x80000000ULL;
      if ((ilt_value & ordinal_flag) != 0U) {
        const std::uint64_t reserved =
            parsed.pe32plus
                ? (ilt_value & 0x7FFFFFFFFFFF0000ULL)
                : (ilt_value & 0x000000007FFF0000ULL);
        if (reserved != 0U) {
          result.error = makeError(
              ErrorCode::OrdinalReservedBits,
              "ordinal thunk has non-zero reserved bits", ilt_position,
              current_ilt_file, dll_name);
          return result;
        }
        const std::uint16_t ordinal =
            static_cast<std::uint16_t>(ilt_value & 0xFFFFU);
        if (ordinal == 0U) {
          result.error = makeError(ErrorCode::InvalidOrdinal,
                                   "ordinal import is zero", ilt_position,
                                   current_ilt_file, dll_name);
          return result;
        }
        symbol.kind = ImportKind::ByOrdinal;
        symbol.ordinal = ordinal;
      } else {
        if (parsed.pe32plus && ilt_value > kMaxU32) {
          result.error = makeError(
              ErrorCode::InvalidImportByNamePointer,
              "64-bit name thunk contains hidden high bits", ilt_position,
              current_ilt_file, dll_name);
          return result;
        }
        const std::uint32_t import_name_rva =
            static_cast<std::uint32_t>(ilt_value);
        std::uint64_t hint_file_offset = 0;
        const Section* hint_section = nullptr;
        if (!mapRange(image, parsed, import_name_rva, 2U, hint_file_offset,
                      hint_section, result.error,
                      ErrorCode::InvalidImportByNamePointer,
                      "IMAGE_IMPORT_BY_NAME hint")) {
          result.error.dll = dll_name;
          return result;
        }
        std::uint16_t hint = 0;
        if (!readU16(image, hint_file_offset, hint)) {
          result.error = makeError(
              ErrorCode::ImportByNameTruncated,
              "IMAGE_IMPORT_BY_NAME hint is truncated", import_name_rva,
              hint_file_offset, dll_name);
          return result;
        }

        std::uint64_t name_file_offset = 0;
        const Section* name_section = nullptr;
        if (!mapRange(image, parsed,
                      static_cast<std::uint64_t>(import_name_rva) + 2U, 1U,
                      name_file_offset, name_section, result.error,
                      ErrorCode::ImportByNameTruncated,
                      "IMAGE_IMPORT_BY_NAME name")) {
          result.error.dll = dll_name;
          return result;
        }
        if (name_section != hint_section) {
          result.error = makeError(
              ErrorCode::ImportByNameTruncated,
              "IMAGE_IMPORT_BY_NAME hint and name cross a section boundary",
              import_name_rva, hint_file_offset, dll_name);
          return result;
        }

        std::string function_name;
        FileRange function_range;
        if (!readStringAtRva(
                image, parsed,
                static_cast<std::uint64_t>(import_name_rva) + 2U,
                policy.max_name_bytes, policy.allow_space_in_symbols, false,
                function_name, function_range, result.error,
                ErrorCode::InvalidImportByNamePointer,
                ErrorCode::ImportNameInvalidChar,
                ErrorCode::ImportNameTooLong,
                ErrorCode::ImportNameUnterminated,
                "IMAGE_IMPORT_BY_NAME name")) {
          result.error.dll = dll_name;
          return result;
        }
        if (function_name.empty()) {
          result.error = makeError(ErrorCode::EmptyImportName,
                                   "import-by-name function name is empty",
                                   import_name_rva, hint_file_offset, dll_name);
          return result;
        }
        metadata_ranges.push_back(
            FileRange{hint_file_offset, function_range.end});
        symbol.kind = ImportKind::ByName;
        symbol.hint = hint;
        symbol.name_rva = import_name_rva;
        symbol.name = function_name;
      }

      imported.symbols.push_back(std::move(symbol));
      if (imported.symbols.size() > policy.max_thunks_per_dll) {
        result.error = makeError(ErrorCode::TooManyThunks,
                                 "thunk count exceeds policy limit",
                                 ilt_position, current_ilt_file, dll_name);
        return result;
      }
      ilt_position += thunk_width;
      iat_position += thunk_width;
    }

    if (!table_terminated) {
      result.error = makeError(ErrorCode::UnterminatedThunkTable,
                               "thunk table has no zero terminator",
                               ilt_position, ilt_file_offset, dll_name);
      return result;
    }
    imported.ilt_size = static_cast<std::uint32_t>(ilt_bytes);
    imported.iat_size = static_cast<std::uint32_t>(iat_bytes);
    metadata_ranges.push_back(
        FileRange{ilt_file_offset, ilt_file_offset + ilt_bytes});
    iat_ranges.push_back(
        FileRange{iat_file_offset, iat_file_offset + iat_bytes});
    result.dlls.push_back(std::move(imported));
    ++descriptor_count;
    descriptor_rva += 20U;
  }

  if (!terminated) {
    result.error = makeError(
        ErrorCode::ImportDirectoryUnterminated,
        "import directory has no all-zero descriptor before its boundary",
        descriptor_rva, directory_file_offset);
    return result;
  }

  std::sort(iat_ranges.begin(), iat_ranges.end(),
            [](const FileRange& left, const FileRange& right) {
              return left.begin < right.begin;
            });
  for (std::size_t index = 1; index < iat_ranges.size(); ++index) {
    if (rangesOverlap(iat_ranges[index - 1U], iat_ranges[index])) {
      result.error = makeError(ErrorCode::IatOverlap,
                               "IAT physical ranges overlap each other",
                               result.dlls[index].iat_rva,
                               iat_ranges[index].begin);
      return result;
    }
  }
  for (const FileRange& iat : iat_ranges) {
    for (const FileRange& metadata : metadata_ranges) {
      if (rangesOverlap(iat, metadata)) {
        result.error = makeError(
            ErrorCode::IatMetadataOverlap,
            "IAT overlaps import descriptors, names, or ILT metadata", 0U,
            iat.begin);
        return result;
      }
    }
  }

  return result;
}

namespace {

struct ForwardTarget {
  std::string dll_name;
  bool by_ordinal = false;
  std::uint16_t ordinal = 0;
  std::string symbol_name;
};

[[nodiscard]] bool parseForwarderText(std::string_view text,
                                      const AuditPolicy& policy,
                                      ForwardTarget& target,
                                      AuditError& error) {
  if (text.empty()) {
    error = makeError(ErrorCode::InvalidForwarderSyntax,
                      "forwarder string is empty");
    return false;
  }
  for (const char character : text) {
    const std::uint8_t byte = static_cast<std::uint8_t>(character);
    if (!isAsciiVisible(byte, policy.allow_space_in_symbols)) {
      error = makeError(ErrorCode::ForwarderStringInvalid,
                        "forwarder string contains a control or non-ASCII byte");
      return false;
    }
  }

  const std::size_t separator = text.rfind('.');
  if (separator == std::string_view::npos || separator == 0U ||
      separator + 1U >= text.size()) {
    error = makeError(ErrorCode::InvalidForwarderSyntax,
                      "forwarder must be DLLName.SymbolName or DLLName.#Ordinal");
    return false;
  }

  const std::string_view module_name = text.substr(0U, separator);
  const std::string_view symbol_name = text.substr(separator + 1U);
  if (!validateDllName(module_name, error, 0U, 0U)) {
    return false;
  }

  target = ForwardTarget{};
  target.dll_name = std::string(module_name);
  if (!symbol_name.empty() && symbol_name.front() == '#') {
    const std::string_view digits = symbol_name.substr(1U);
    if (digits.empty()) {
      error = makeError(ErrorCode::InvalidForwarderOrdinal,
                        "forwarder ordinal is empty");
      return false;
    }
    std::uint32_t ordinal = 0;
    for (const char character : digits) {
      if (character < '0' || character > '9') {
        error = makeError(ErrorCode::InvalidForwarderOrdinal,
                          "forwarder ordinal is not decimal");
        return false;
      }
      const std::uint32_t digit =
          static_cast<std::uint32_t>(character - '0');
      if (ordinal > (65535U - digit) / 10U) {
        error = makeError(ErrorCode::InvalidForwarderOrdinal,
                          "forwarder ordinal exceeds 0xFFFF");
        return false;
      }
      ordinal = ordinal * 10U + digit;
    }
    if (ordinal == 0U || ordinal > 65535U) {
      error = makeError(ErrorCode::InvalidForwarderOrdinal,
                        "forwarder ordinal must be in [1, 0xFFFF]");
      return false;
    }
    target.by_ordinal = true;
    target.ordinal = static_cast<std::uint16_t>(ordinal);
    return true;
  }

  for (const char character : symbol_name) {
    if (!isAllowedSymbolChar(static_cast<std::uint8_t>(character),
                             policy.allow_space_in_symbols)) {
      error = makeError(ErrorCode::InvalidForwarderSyntax,
                        "forwarder symbol contains a disallowed character");
      return false;
    }
  }
  if (symbol_name.empty()) {
    error = makeError(ErrorCode::InvalidForwarderSyntax,
                      "forwarder symbol is empty");
    return false;
  }
  target.symbol_name = std::string(symbol_name);
  return true;
}

[[nodiscard]] bool readForwarderString(ByteView image, const ParsedPe& parsed,
                                       std::uint64_t rva,
                                       std::uint64_t directory_end,
                                       std::uint32_t max_bytes,
                                       std::string& text,
                                       AuditError& error) {
  std::uint64_t file_offset = 0;
  const Section* section = nullptr;
  if (!mapRange(image, parsed, rva, 1U, file_offset, section, error,
                ErrorCode::ForwarderStringInvalid, "forwarder string")) {
    return false;
  }
  if (rva >= directory_end) {
    error = makeError(ErrorCode::ForwarderStringInvalid,
                      "forwarder string starts outside the export directory",
                      rva, file_offset);
    return false;
  }
  std::uint64_t directory_file_end = 0;
  if (!checkedAdd(file_offset, directory_end - rva, directory_file_end)) {
    error = makeError(ErrorCode::ForwarderStringInvalid,
                      "forwarder string range wraps", rva, file_offset);
    return false;
  }
  std::uint64_t limit = section->raw_end;
  if (directory_file_end < limit) {
    limit = directory_file_end;
  }
  if (limit <= file_offset) {
    error = makeError(ErrorCode::ForwarderStringInvalid,
                      "forwarder string has no readable bytes", rva,
                      file_offset);
    return false;
  }

  text.clear();
  for (std::uint64_t index = 0; index < limit - file_offset; ++index) {
    const std::uint8_t value =
        image.data[static_cast<std::size_t>(file_offset + index)];
    if (value == 0U) {
      return true;
    }
    if (static_cast<std::uint64_t>(text.size()) >=
        static_cast<std::uint64_t>(max_bytes)) {
      error = makeError(ErrorCode::ForwarderStringInvalid,
                        "forwarder string exceeds the policy length limit",
                        rva, file_offset + index);
      return false;
    }
    if (!isAsciiVisible(value, false)) {
      error = makeError(ErrorCode::ForwarderStringInvalid,
                        "forwarder string contains an invalid byte", rva,
                        file_offset + index);
      return false;
    }
    text.push_back(static_cast<char>(value));
  }

  error = makeError(ErrorCode::ForwarderStringInvalid,
                    "forwarder string is not NUL-terminated inside the "
                    "export directory",
                    rva, file_offset);
  return false;
}

[[nodiscard]] bool validateExportName(std::string_view name,
                                      const AuditPolicy& policy,
                                      AuditError& error, std::uint64_t rva,
                                      std::uint64_t file_offset) {
  if (name.empty()) {
    error = makeError(ErrorCode::ExportNameInvalid,
                      "export symbol name is empty", rva, file_offset);
    return false;
  }
  for (const char character : name) {
    if (!isAllowedSymbolChar(static_cast<std::uint8_t>(character),
                             policy.allow_space_in_symbols)) {
      error = makeError(ErrorCode::ExportNameInvalid,
                        "export symbol name contains a disallowed character",
                        rva, file_offset);
      return false;
    }
  }
  return true;
}

struct RawExportFunction {
  std::uint32_t function_rva = 0;
  bool is_forwarder = false;
  std::string forwarder;
  std::vector<std::string> names;
};

}  // namespace

ExportAudit parse_export_table(ByteView image, const AuditPolicy& policy) {
  ExportAudit result;
  ParsedPe parsed;
  if (!parsePe(image, policy, parsed, result.error)) {
    return result;
  }
  if (parsed.directory_count == 0U) {
    result.error = makeError(ErrorCode::ExportDirectoryMissing,
                             "optional header has no export directory");
    return result;
  }

  const DataDirectory directory =
      parsed.directories[kExportDirectoryIndex];
  if (directory.rva == 0U && directory.size == 0U) {
    result.error = makeError(ErrorCode::ExportDirectoryMissing,
                             "image has no export directory");
    return result;
  }
  if (directory.rva == 0U || directory.size < 40U) {
    result.error = makeError(ErrorCode::ExportDirectoryInvalid,
                             "export directory RVA/size is invalid",
                             directory.rva);
    return result;
  }

  std::uint64_t directory_end = 0;
  if (!checkedAdd(directory.rva, directory.size, directory_end) ||
      directory_end > kMaxU32) {
    result.error = makeError(ErrorCode::ExportDirectoryInvalid,
                             "export directory range wraps", directory.rva);
    return result;
  }
  std::uint64_t directory_file_offset = 0;
  const Section* directory_section = nullptr;
  if (!mapRange(image, parsed, directory.rva, directory.size,
                directory_file_offset, directory_section, result.error,
                ErrorCode::ExportDirectoryInvalid, "export directory")) {
    return result;
  }

  std::uint32_t name_rva = 0;
  std::uint32_t base_ordinal = 0;
  std::uint32_t function_count = 0;
  std::uint32_t name_count = 0;
  std::uint32_t functions_rva = 0;
  std::uint32_t names_rva = 0;
  std::uint32_t ordinals_rva = 0;
  if (!readU32(image, directory_file_offset + 12U, name_rva) ||
      !readU32(image, directory_file_offset + 16U, base_ordinal) ||
      !readU32(image, directory_file_offset + 20U, function_count) ||
      !readU32(image, directory_file_offset + 24U, name_count) ||
      !readU32(image, directory_file_offset + 28U, functions_rva) ||
      !readU32(image, directory_file_offset + 32U, names_rva) ||
      !readU32(image, directory_file_offset + 36U, ordinals_rva)) {
    result.error = makeError(ErrorCode::ExportDirectoryInvalid,
                             "truncated IMAGE_EXPORT_DIRECTORY",
                             directory.rva, directory_file_offset);
    return result;
  }
  if (function_count > policy.max_export_functions ||
      name_count > function_count) {
    result.error = makeError(ErrorCode::InvalidExportTable,
                             "export function/name counts exceed policy",
                             directory.rva, directory_file_offset);
    return result;
  }

  std::string dll_name;
  FileRange dll_name_range;
  if (name_rva == 0U ||
      !readStringAtRva(image, parsed, name_rva, policy.max_name_bytes, false,
                       true, dll_name, dll_name_range, result.error,
                       ErrorCode::ExportDirectoryInvalid,
                       ErrorCode::DllNameInvalidChar,
                       ErrorCode::InvalidDllName,
                       ErrorCode::InvalidDllName,
                       "export DLL name")) {
    if (name_rva == 0U && result.error.ok()) {
      result.error = makeError(ErrorCode::ExportDirectoryInvalid,
                               "export DLL Name RVA is zero", directory.rva,
                               directory_file_offset);
    }
    return result;
  }
  if (!validateDllName(dll_name, result.error, name_rva,
                       dll_name_range.begin)) {
    return result;
  }

  std::uint64_t functions_file = 0;
  std::uint64_t names_file = 0;
  std::uint64_t ordinals_file = 0;
  const Section* ignored_section = nullptr;
  if (function_count > 0U) {
    std::uint64_t functions_size = 0;
    if (!checkedAdd(static_cast<std::uint64_t>(function_count) * 4U, 0U,
                    functions_size) ||
        !mapRange(image, parsed, functions_rva, functions_size,
                  functions_file, ignored_section, result.error,
                  ErrorCode::InvalidExportTable,
                  "AddressOfFunctions")) {
      return result;
    }
  }
  if (name_count > 0U) {
    const std::uint64_t names_size =
        static_cast<std::uint64_t>(name_count) * 4U;
    const std::uint64_t ordinals_size =
        static_cast<std::uint64_t>(name_count) * 2U;
    if (!mapRange(image, parsed, names_rva, names_size, names_file,
                  ignored_section, result.error,
                  ErrorCode::InvalidExportTable, "AddressOfNames") ||
        !mapRange(image, parsed, ordinals_rva, ordinals_size, ordinals_file,
                  ignored_section, result.error,
                  ErrorCode::InvalidExportTable,
                  "AddressOfNameOrdinals")) {
      return result;
    }
  }

  std::vector<RawExportFunction> functions(function_count);
  for (std::uint32_t index = 0; index < function_count; ++index) {
    std::uint32_t function_rva = 0;
    if (!readU32(image,
                 functions_file + static_cast<std::uint64_t>(index) * 4U,
                 function_rva)) {
      result.error = makeError(ErrorCode::InvalidExportTable,
                               "truncated AddressOfFunctions entry",
                               functions_rva, functions_file);
      return result;
    }
    if (function_rva == 0U) {
      continue;
    }

    const std::uint64_t ordinal =
        static_cast<std::uint64_t>(base_ordinal) + index;
    if (ordinal == 0U || ordinal > 65535U) {
      result.error = makeError(ErrorCode::InvalidExportTable,
                               "export ordinal is outside [1, 0xFFFF]",
                               functions_rva,
                               functions_file +
                                   static_cast<std::uint64_t>(index) * 4U);
      return result;
    }

    RawExportFunction& function = functions[index];
    function.function_rva = function_rva;
    if (static_cast<std::uint64_t>(function_rva) >=
            static_cast<std::uint64_t>(directory.rva) &&
        static_cast<std::uint64_t>(function_rva) < directory_end) {
      if (!readForwarderString(image, parsed, function_rva, directory_end,
                               policy.max_name_bytes, function.forwarder,
                               result.error)) {
        return result;
      }
      ForwardTarget target;
      if (!parseForwarderText(function.forwarder, policy, target,
                              result.error)) {
        return result;
      }
      function.is_forwarder = true;
    } else {
      std::uint64_t target_file = 0;
      if (!mapRange(image, parsed, function_rva, 1U, target_file,
                    ignored_section, result.error,
                    ErrorCode::InvalidExportPointer,
                    "export function RVA")) {
        return result;
      }
    }
  }

  std::set<std::string> export_names;
  for (std::uint32_t index = 0; index < name_count; ++index) {
    const std::uint64_t name_entry =
        names_file + static_cast<std::uint64_t>(index) * 4U;
    const std::uint64_t ordinal_entry =
        ordinals_file + static_cast<std::uint64_t>(index) * 2U;
    std::uint32_t symbol_rva = 0;
    std::uint16_t function_index = 0;
    if (!readU32(image, name_entry, symbol_rva) ||
        !readU16(image, ordinal_entry, function_index)) {
      result.error = makeError(ErrorCode::InvalidExportTable,
                               "truncated export name/ordinal array",
                               names_rva, name_entry);
      return result;
    }
    if (static_cast<std::uint32_t>(function_index) >= function_count) {
      result.error = makeError(ErrorCode::InvalidExportTable,
                               "AddressOfNameOrdinals index is out of range",
                               ordinals_rva, ordinal_entry);
      return result;
    }
    if (functions[function_index].function_rva == 0U) {
      result.error = makeError(
          ErrorCode::InvalidExportPointer,
          "named export points at an unused AddressOfFunctions slot",
          functions_rva,
          functions_file +
              static_cast<std::uint64_t>(function_index) * 4U);
      return result;
    }

    std::string symbol_name;
    FileRange symbol_range;
    if (!readStringAtRva(image, parsed, symbol_rva, policy.max_name_bytes,
                         policy.allow_space_in_symbols, false, symbol_name,
                         symbol_range, result.error,
                         ErrorCode::ExportNameInvalid,
                         ErrorCode::ExportNameInvalid,
                         ErrorCode::ExportNameInvalid,
                         ErrorCode::ExportNameInvalid, "export symbol name") ||
        !validateExportName(symbol_name, policy, result.error, symbol_rva,
                            symbol_range.begin)) {
      return result;
    }
    if (!export_names.insert(symbol_name).second) {
      result.error = makeError(ErrorCode::DuplicateExportName,
                               "duplicate export symbol name", symbol_rva,
                               symbol_range.begin, dll_name, symbol_name);
      return result;
    }
    functions[function_index].names.push_back(std::move(symbol_name));
  }

  result.module.dll_name = dll_name;
  for (std::uint32_t index = 0; index < function_count; ++index) {
    const RawExportFunction& function = functions[index];
    if (function.function_rva == 0U) {
      continue;
    }
    const std::uint16_t ordinal = static_cast<std::uint16_t>(
        static_cast<std::uint64_t>(base_ordinal) + index);
    if (function.names.empty()) {
      ExportSymbol symbol;
      symbol.ordinal = ordinal;
      symbol.function_rva = function.function_rva;
      symbol.is_forwarder = function.is_forwarder;
      symbol.forwarder = function.forwarder;
      result.module.symbols.push_back(std::move(symbol));
      continue;
    }
    for (const std::string& name : function.names) {
      ExportSymbol symbol;
      symbol.name = name;
      symbol.ordinal = ordinal;
      symbol.function_rva = function.function_rva;
      symbol.is_forwarder = function.is_forwarder;
      symbol.forwarder = function.forwarder;
      result.module.symbols.push_back(std::move(symbol));
    }
  }
  return result;
}

namespace {

[[nodiscard]] std::string normalizeModuleKey(std::string_view name) {
  return asciiLower(name);
}

[[nodiscard]] const ExportModule* findModule(
    const std::map<std::string, const ExportModule*>& modules,
    std::string_view requested_name) {
  const std::string exact = normalizeModuleKey(requested_name);
  const auto exact_match = modules.find(exact);
  if (exact_match != modules.end()) {
    return exact_match->second;
  }
  if (exact.find('.') == std::string::npos) {
    const auto extension_match = modules.find(exact + ".dll");
    if (extension_match != modules.end()) {
      return extension_match->second;
    }
  }
  return nullptr;
}

[[nodiscard]] const ExportSymbol* findExportByName(
    const ExportModule& module, std::string_view name) {
  for (const ExportSymbol& symbol : module.symbols) {
    if (!symbol.name.empty() && symbol.name == name) {
      return &symbol;
    }
  }
  return nullptr;
}

[[nodiscard]] const ExportSymbol* findExportByOrdinal(
    const ExportModule& module, std::uint16_t ordinal) {
  for (const ExportSymbol& symbol : module.symbols) {
    if (symbol.ordinal == ordinal) {
      return &symbol;
    }
  }
  return nullptr;
}

[[nodiscard]] std::string targetKey(std::string_view module_name,
                                    bool by_ordinal, std::uint16_t ordinal,
                                    std::string_view symbol_name) {
  std::string key = normalizeModuleKey(module_name);
  key.push_back('\x1F');
  if (by_ordinal) {
    key.push_back('o');
    key += std::to_string(ordinal);
  } else {
    key.push_back('n');
    key += std::string(symbol_name);
  }
  return key;
}

[[nodiscard]] bool sameExportTarget(const ExportSymbol& left,
                                    const ExportSymbol& right) noexcept {
  return left.function_rva == right.function_rva &&
         left.is_forwarder == right.is_forwarder &&
         left.forwarder == right.forwarder;
}

}  // namespace

ForwardAudit audit_forwarders(const ImportAudit& imports,
                              const std::vector<ExportModule>& modules,
                              const AuditPolicy& policy) {
  ForwardAudit result;
  if (!imports.ok()) {
    result.error = imports.error;
    return result;
  }

  std::map<std::string, const ExportModule*> module_index;
  for (const ExportModule& module : modules) {
    if (!validateDllName(module.dll_name, result.error, 0U, 0U)) {
      return result;
    }
    const std::string key = normalizeModuleKey(module.dll_name);
    if (!module_index.emplace(key, &module).second) {
      result.error = makeError(ErrorCode::DuplicateExportModule,
                               "duplicate export module after case folding", 0U,
                               0U, module.dll_name);
      return result;
    }

    std::set<std::string> export_names;
    std::map<std::uint16_t, const ExportSymbol*> export_ordinals;
    for (const ExportSymbol& symbol : module.symbols) {
      if (symbol.ordinal == 0U) {
        result.error = makeError(ErrorCode::InvalidExportTable,
                                 "export module contains ordinal zero", 0U, 0U,
                                 module.dll_name);
        return result;
      }
      if (!symbol.name.empty()) {
        if (!validateExportName(symbol.name, policy, result.error, 0U, 0U)) {
          result.error.dll = module.dll_name;
          result.error.symbol = symbol.name;
          return result;
        }
        if (!export_names.insert(symbol.name).second) {
          result.error = makeError(ErrorCode::DuplicateExportName,
                                   "duplicate export name in module view", 0U,
                                   0U, module.dll_name, symbol.name);
          return result;
        }
      }
      if (symbol.is_forwarder) {
        ForwardTarget ignored;
        if (!parseForwarderText(symbol.forwarder, policy, ignored,
                                result.error)) {
          result.error.dll = module.dll_name;
          result.error.symbol = symbol.name;
          return result;
        }
      }
      const auto ordinal_entry = export_ordinals.find(symbol.ordinal);
      if (ordinal_entry != export_ordinals.end() &&
          !sameExportTarget(*ordinal_entry->second, symbol)) {
        result.error = makeError(
            ErrorCode::DuplicateExportOrdinal,
            "module view has conflicting targets for one ordinal", 0U, 0U,
            module.dll_name, symbol.name);
        return result;
      }
      if (ordinal_entry == export_ordinals.end()) {
        export_ordinals.emplace(symbol.ordinal, &symbol);
      }
    }
  }

  for (const ImportedDll& imported_dll : imports.dlls) {
    const ExportModule* initial_module =
        findModule(module_index, imported_dll.name);
    if (initial_module == nullptr) {
      continue;
    }

    for (const ImportedSymbol& imported_symbol : imported_dll.symbols) {
      ForwardChain chain;
      chain.imported_dll = imported_dll.name;
      chain.imported_by_ordinal =
          imported_symbol.kind == ImportKind::ByOrdinal;
      chain.imported_ordinal = imported_symbol.ordinal;
      chain.imported_symbol = imported_symbol.name;
      if (chain.imported_by_ordinal) {
        chain.imported_symbol =
            std::string("#") + std::to_string(imported_symbol.ordinal);
      }

      const ExportModule* current_module = initial_module;
      bool current_by_ordinal = imported_symbol.kind == ImportKind::ByOrdinal;
      std::uint16_t current_ordinal = imported_symbol.ordinal;
      std::string current_name = imported_symbol.name;

      std::set<std::string> visited;
      visited.insert(targetKey(current_module->dll_name, current_by_ordinal,
                               current_ordinal, current_name));
      std::uint32_t forwarders_followed = 0U;
      bool chain_error = false;

      while (true) {
        const ExportSymbol* exported =
            current_by_ordinal
                ? findExportByOrdinal(*current_module, current_ordinal)
                : findExportByName(*current_module, current_name);
        if (exported == nullptr) {
          result.error = makeError(
              ErrorCode::ForwarderTargetNotFound,
              "import or forwarder target does not exist", 0U, 0U,
              current_module->dll_name,
              current_by_ordinal
                  ? std::string("#") + std::to_string(current_ordinal)
                  : current_name);
          chain_error = true;
          break;
        }

        ForwardStep step;
        step.dll = current_module->dll_name;
        step.requested_by_ordinal = current_by_ordinal;
        step.requested_ordinal = current_ordinal;
        step.requested_symbol = current_name;
        if (current_by_ordinal) {
          step.requested_symbol.clear();
        }
        step.export_ordinal = exported->ordinal;
        step.export_name = exported->name;
        step.is_forwarder = exported->is_forwarder;
        step.forwarder_expression = exported->forwarder;
        chain.steps.push_back(std::move(step));

        if (!exported->is_forwarder) {
          chain.resolved = true;
          break;
        }
        if (forwarders_followed >= policy.max_forward_hops) {
          result.error = makeError(
              ErrorCode::ForwarderHopLimit,
              "forwarder chain exceeds policy.max_forward_hops", 0U, 0U,
              current_module->dll_name, exported->name);
          chain_error = true;
          break;
        }

        ForwardTarget target;
        if (!parseForwarderText(exported->forwarder, policy, target,
                                result.error)) {
          result.error.dll = current_module->dll_name;
          result.error.symbol =
              exported->name.empty()
                  ? std::string("#") + std::to_string(exported->ordinal)
                  : exported->name;
          chain_error = true;
          break;
        }

        const ExportModule* next_module =
            findModule(module_index, target.dll_name);
        if (next_module == nullptr) {
          result.error = makeError(
              ErrorCode::ForwarderTargetNotFound,
              "forwarder target module is not available", 0U, 0U,
              target.dll_name,
              target.by_ordinal
                  ? std::string("#") + std::to_string(target.ordinal)
                  : target.symbol_name);
          chain_error = true;
          break;
        }

        const std::string key =
            targetKey(next_module->dll_name, target.by_ordinal,
                      target.ordinal, target.symbol_name);
        if (!visited.insert(key).second) {
          result.error = makeError(
              ErrorCode::ForwarderCycle,
              "forwarder resolution revisits (dll, symbol/ordinal)", 0U, 0U,
              next_module->dll_name,
              target.by_ordinal
                  ? std::string("#") + std::to_string(target.ordinal)
                  : target.symbol_name);
          chain_error = true;
          break;
        }

        current_module = next_module;
        current_by_ordinal = target.by_ordinal;
        current_ordinal = target.ordinal;
        current_name = target.symbol_name;
        ++forwarders_followed;
      }

      result.chains.push_back(std::move(chain));
      if (chain_error) {
        return result;
      }
    }
  }

  return result;
}

}  // namespace pe_import_audit
