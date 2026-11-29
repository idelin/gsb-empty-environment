#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oat_audit {
namespace {

using internal::AuditContext;
using internal::BinaryReader;
using internal::ElfImage;

constexpr std::uint16_t kClassVerified = 10;
constexpr std::uint16_t kClassInitialized = 12;

constexpr std::uint16_t kOatClassAllCompiled = 0;
constexpr std::uint16_t kOatClassSomeCompiled = 1;
constexpr std::uint16_t kOatClassNoneCompiled = 2;

struct OatHeaderInfo {
  std::uint32_t adler32_checksum = 0;
  std::uint32_t instruction_set = 0;
  std::uint32_t dex_file_count = 0;
  std::uint32_t oat_dex_files_offset = 0;
  std::uint32_t executable_offset = 0;
  std::uint32_t key_value_store_size = 0;
};

struct DexInfo {
  bool valid = false;
  std::uint64_t start = 0;
  std::uint64_t end = 0;
  std::uint32_t checksum = 0;
  std::uint32_t class_count = 0;
  std::vector<std::uint32_t> method_counts;
};

struct ByteRange {
  std::uint64_t start = 0;
  std::uint64_t end = 0;
};

[[nodiscard]] bool AddOffset(std::uint64_t base, std::uint64_t increment,
                             std::uint64_t& result) noexcept {
  if (increment > std::numeric_limits<std::uint64_t>::max() - base) {
    return false;
  }
  result = base + increment;
  return true;
}

[[nodiscard]] bool RangeWithin(std::uint64_t start, std::uint64_t length,
                               std::uint64_t lower,
                               std::uint64_t upper) noexcept {
  std::uint64_t end = 0;
  return start >= lower && AddOffset(start, length, end) && end <= upper;
}

[[nodiscard]] bool IsValidClassStatus(std::uint16_t status) noexcept {
  return status <= kClassInitialized;
}

[[nodiscard]] bool IsVerifiedStatus(std::uint16_t status) noexcept {
  return status == kClassVerified || status == kClassInitialized;
}

[[nodiscard]] std::uint32_t InstructionAlignment(
    std::uint32_t instruction_set) noexcept {
  switch (instruction_set) {
    case 1U:  // kArm
    case 2U:  // kArm64
    case 6U:  // kMips
    case 7U:  // kMips64
    case 8U:  // kRiscv64
      return 4U;
    case 3U:  // kThumb2
      return 2U;
    case 4U:  // kX86
    case 5U:  // kX86_64
      return 1U;
    default:
      return 0U;
  }
}

[[nodiscard]] unsigned int PopCount(std::uint32_t value) noexcept {
  unsigned int count = 0;
  while (value != 0U) {
    value &= value - 1U;
    ++count;
  }
  return count;
}

[[nodiscard]] bool HasParentTraversal(std::string_view path) {
  std::size_t component_start = 0;
  for (std::size_t i = 0; i <= path.size(); ++i) {
    if (i != path.size() && path[i] != '/' && path[i] != '\\') {
      continue;
    }
    const std::string_view component =
        path.substr(component_start, i - component_start);
    if (component == "..") {
      return true;
    }
    component_start = i + 1U;
  }
  return false;
}

[[nodiscard]] bool ReadUleb128(const BinaryReader& reader, std::uint64_t& pos,
                               std::uint64_t end, std::uint32_t& value) {
  value = 0;
  unsigned int shift = 0;
  for (std::uint32_t byte_index = 0;
       byte_index < internal::kMaxUleb128Bytes; ++byte_index) {
    if (pos >= end) {
      return false;
    }
    const std::uint8_t byte = reader.U8(pos);
    ++pos;
    const std::uint32_t payload =
        static_cast<std::uint32_t>(byte & 0x7fU);
    if (shift == 28U && payload > 0x0fU) {
      return false;
    }
    value |= static_cast<std::uint32_t>(payload << shift);
    if ((byte & 0x80U) == 0U) {
      return true;
    }
    shift += 7U;
  }
  return false;
}

[[nodiscard]] bool SkipUleb128(const BinaryReader& reader, std::uint64_t& pos,
                               std::uint64_t end, std::uint64_t count) {
  for (std::uint64_t i = 0; i < count; ++i) {
    std::uint32_t ignored = 0;
    if (!ReadUleb128(reader, pos, end, ignored)) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] bool ParseClassMethodCount(const BinaryReader& reader,
                                         std::uint64_t dex_start,
                                         std::uint64_t dex_end,
                                         std::uint32_t class_data_offset,
                                         std::uint32_t& method_count) {
  method_count = 0;
  if (class_data_offset == 0U) {
    return true;
  }
  std::uint64_t position = 0;
  if (!AddOffset(dex_start, class_data_offset, position) ||
      position >= dex_end) {
    return false;
  }

  std::uint32_t static_fields = 0;
  std::uint32_t instance_fields = 0;
  std::uint32_t direct_methods = 0;
  std::uint32_t virtual_methods = 0;
  if (!ReadUleb128(reader, position, dex_end, static_fields) ||
      !ReadUleb128(reader, position, dex_end, instance_fields) ||
      !ReadUleb128(reader, position, dex_end, direct_methods) ||
      !ReadUleb128(reader, position, dex_end, virtual_methods)) {
    return false;
  }
  const std::uint64_t field_count =
      static_cast<std::uint64_t>(static_fields) + instance_fields;
  const std::uint64_t method_count64 =
      static_cast<std::uint64_t>(direct_methods) + virtual_methods;
  if (method_count64 > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  if (!SkipUleb128(reader, position, dex_end,
                   field_count * static_cast<std::uint64_t>(2U)) ||
      !SkipUleb128(reader, position, dex_end,
                   method_count64 * static_cast<std::uint64_t>(3U))) {
    return false;
  }
  method_count = static_cast<std::uint32_t>(method_count64);
  return true;
}

[[nodiscard]] bool ParseOatHeader(AuditContext& context,
                                  const ElfImage& elf,
                                  OatHeaderInfo& header) {
  const std::uint64_t start = elf.oatdata_offset;
  if (!RangeWithin(start, internal::kOatHeaderSize, start,
                   elf.oatexec_offset)) {
    context.Add(ErrorCode::kInvalidOatHeader, start,
                "OatHeader does not fit before oatexec");
    return false;
  }
  static constexpr std::array<std::uint8_t, 4> kMagic{'o', 'a', 't', '\n'};
  for (std::size_t i = 0; i < kMagic.size(); ++i) {
    if (context.reader.U8(start + i) != kMagic[i]) {
      context.Add(ErrorCode::kInvalidOatHeader, start + i,
                  "OatHeader magic must be \"oat\\n\"");
      return false;
    }
  }
  const std::string version =
      internal::AsciiRange(context.reader, start + 4U, 4U);
  if (version.size() != 4U || version[3] != '\0' ||
      version[0] < '0' || version[0] > '9' ||
      version[1] < '0' || version[1] > '9' ||
      version[2] < '0' || version[2] > '9') {
    context.Add(ErrorCode::kInvalidOatHeader, start + 4U,
                "OatHeader version must be three ASCII digits plus NUL");
    return false;
  }
  const int version_number =
      (static_cast<int>(version[0]) - static_cast<int>('0')) * 100 +
      (static_cast<int>(version[1]) - static_cast<int>('0')) * 10 +
      (static_cast<int>(version[2]) - static_cast<int>('0'));
  if (version_number < 170 || version_number > 230) {
    context.Add(ErrorCode::kUnsupportedOatVersion, start + 4U,
                "OatHeader version is outside 170..230");
    return false;
  }

  header.adler32_checksum =
      context.reader.U32(start + internal::kOatChecksumOffset);
  header.instruction_set =
      context.reader.U32(start + internal::kOatInstructionSetOffset);
  header.dex_file_count =
      context.reader.U32(start + internal::kOatDexFileCountOffset);
  header.oat_dex_files_offset =
      context.reader.U32(start + internal::kOatDexFilesOffsetField);
  header.executable_offset =
      context.reader.U32(start + internal::kOatExecutableOffsetField);
  header.key_value_store_size =
      context.reader.U32(start + internal::kOatKeyValueStoreSizeOffset);
  context.report.declared_dex_file_count = header.dex_file_count;

  bool valid = true;
  if (header.instruction_set < 1U || header.instruction_set > 8U) {
    context.Add(ErrorCode::kInvalidInstructionSet,
                start + internal::kOatInstructionSetOffset,
                "OatHeader instruction_set is not a known ART enum value");
    valid = false;
  }
  if (header.dex_file_count == 0U) {
    context.Add(ErrorCode::kInvalidDexFileCount,
                start + internal::kOatDexFileCountOffset,
                "OatHeader dex_file_count must be at least one");
    valid = false;
  }
  const std::uint64_t expected_executable = elf.oatexec_offset - start;
  if (static_cast<std::uint64_t>(header.executable_offset) !=
      expected_executable) {
    context.Add(ErrorCode::kInvalidExecutableOffset,
                start + internal::kOatExecutableOffsetField,
                "OatHeader executable_offset does not equal oatexec - oatdata");
    valid = false;
  }

  std::uint64_t key_store_end = 0;
  if (!AddOffset(start + internal::kOatHeaderSize,
                 header.key_value_store_size, key_store_end) ||
      key_store_end > elf.oatexec_offset ||
      !context.reader.Contains(start + internal::kOatHeaderSize,
                               header.key_value_store_size)) {
    context.Add(ErrorCode::kInvalidKeyValueStore,
                start + internal::kOatKeyValueStoreSizeOffset,
                "key_value_store is outside the data segment");
    return false;
  }

  std::array<std::uint8_t, internal::kOatHeaderSize> checksum_header{};
  for (std::size_t i = 0; i < checksum_header.size(); ++i) {
    checksum_header[i] = context.reader.U8(start + i);
  }
  checksum_header[internal::kOatChecksumOffset] = 0U;
  checksum_header[internal::kOatChecksumOffset + 1U] = 0U;
  checksum_header[internal::kOatChecksumOffset + 2U] = 0U;
  checksum_header[internal::kOatChecksumOffset + 3U] = 0U;
  internal::Adler32State checksum;
  checksum.Update(checksum_header.data(), checksum_header.size());
  checksum.Update(context.reader.data + static_cast<std::size_t>(
                                           start + internal::kOatHeaderSize),
                  header.key_value_store_size);
  if (checksum.value() != header.adler32_checksum) {
    context.Add(ErrorCode::kOatChecksumMismatch,
                start + internal::kOatChecksumOffset,
                "OatHeader Adler-32 does not match the header and key store");
    valid = false;
  }

  std::uint64_t table_end = 0;
  if (header.oat_dex_files_offset < internal::kOatHeaderSize ||
      !AddOffset(start, header.oat_dex_files_offset, table_end)) {
    context.Add(ErrorCode::kInvalidOatDexFilesOffset,
                start + internal::kOatDexFilesOffsetField,
                "oat_dex_files_offset is invalid");
    valid = false;
  } else {
    const std::uint64_t table_size =
        static_cast<std::uint64_t>(header.dex_file_count) *
        internal::kOatDexFileSize;
    std::uint64_t table_limit = 0;
    if (!AddOffset(table_end, table_size, table_limit) ||
        table_limit > elf.oatexec_offset ||
        !context.reader.Contains(table_end, table_size)) {
      context.Add(ErrorCode::kInvalidOatDexFilesOffset,
                  start + internal::kOatDexFilesOffsetField,
                  "OatDexFile table is outside the data segment");
      valid = false;
    }
  }
  return valid;
}

[[nodiscard]] bool ParseKeyValueStore(
    AuditContext& context, const ElfImage& elf,
    const OatHeaderInfo& header, bool& has_compiler_filter,
    std::string& compiler_filter) {
  const std::uint64_t start =
      elf.oatdata_offset + internal::kOatHeaderSize;
  const std::uint64_t size = header.key_value_store_size;
  if (!RangeWithin(start, size, elf.oatdata_offset, elf.oatexec_offset) ||
      !context.reader.Contains(start, size)) {
    context.Add(ErrorCode::kInvalidKeyValueStore, start,
                "key_value_store is outside the OAT data section");
    return false;
  }
  std::set<std::string> keys;
  std::uint64_t position = 0;
  bool valid = true;
  while (position < size) {
    const std::uint64_t key_start = position;
    while (position < size &&
           context.reader.U8(start + position) != 0U) {
      if (!internal::IsAsciiByte(context.reader.U8(start + position))) {
        context.Add(ErrorCode::kInvalidKeyValueStore, start + position,
                    "key_value_store key is not printable ASCII");
        return false;
      }
      ++position;
    }
    if (position == size) {
      context.Add(ErrorCode::kInvalidKeyValueStore, start + key_start,
                  "key_value_store has an unterminated key");
      return false;
    }
    if (position == key_start) {
      context.Add(ErrorCode::kInvalidKeyValueStore, start + key_start,
                  "key_value_store contains an empty key");
      return false;
    }
    const std::string key = internal::AsciiRange(
        context.reader, start + key_start, position - key_start);
    ++position;

    const std::uint64_t value_start = position;
    while (position < size &&
           context.reader.U8(start + position) != 0U) {
      if (!internal::IsAsciiByte(context.reader.U8(start + position))) {
        context.Add(ErrorCode::kInvalidKeyValueStore, start + position,
                    "key_value_store value is not printable ASCII");
        return false;
      }
      ++position;
    }
    if (position == size) {
      context.Add(ErrorCode::kInvalidKeyValueStore, start + value_start,
                  "key_value_store has a key without a terminated value");
      return false;
    }
    const std::string value = internal::AsciiRange(
        context.reader, start + value_start, position - value_start);
    ++position;

    if (!keys.insert(key).second) {
      context.Add(ErrorCode::kDuplicateKey, start + key_start,
                  "duplicate key_value_store key: " + key);
      valid = false;
    }
    if (key == "compiler-filter") {
      if (has_compiler_filter) {
        context.Add(ErrorCode::kDuplicateKey, start + key_start,
                    "duplicate compiler-filter key");
        valid = false;
      }
      has_compiler_filter = true;
      compiler_filter = value;
      const auto allowed =
          std::find(context.policy.allowed_compiler_filters.begin(),
                    context.policy.allowed_compiler_filters.end(), value);
      if (allowed == context.policy.allowed_compiler_filters.end()) {
        context.Add(ErrorCode::kRejectedCompilerFilter, start + value_start,
                    "compiler-filter=" + value +
                        " is not permitted by the audit policy");
        valid = false;
      }
    }
  }
  return valid;
}

[[nodiscard]] bool ParseDexRecords(AuditContext& context,
                                   const ElfImage& elf,
                                   const OatHeaderInfo& header,
                                   std::vector<DexInfo>& dex_files) {
  if (header.dex_file_count == 0U) {
    return false;
  }
  std::uint64_t table_start = 0;
  if (!AddOffset(elf.oatdata_offset, header.oat_dex_files_offset,
                 table_start) ||
      table_start < elf.oatdata_offset ||
      !RangeWithin(table_start,
                   static_cast<std::uint64_t>(header.dex_file_count) *
                       internal::kOatDexFileSize,
                   elf.oatdata_offset, elf.oatexec_offset)) {
    return false;
  }

  dex_files.reserve(static_cast<std::size_t>(header.dex_file_count));
  bool valid = true;
  for (std::uint32_t i = 0; i < header.dex_file_count; ++i) {
    DexInfo dex;
    const std::uint64_t record =
        table_start + static_cast<std::uint64_t>(i) *
                          internal::kOatDexFileSize;
    const std::uint32_t location_size = context.reader.U32(record);
    const std::uint32_t location_offset = context.reader.U32(record + 4U);
    const std::uint32_t location_checksum =
        context.reader.U32(record + 8U);
    const std::uint32_t dex_file_offset = context.reader.U32(record + 12U);
    std::uint64_t location_start = 0;
    if (location_size == 0U ||
        !AddOffset(elf.oatdata_offset, location_offset, location_start) ||
        !RangeWithin(location_start, location_size, elf.oatdata_offset,
                     elf.oatexec_offset) ||
        !context.reader.Contains(location_start, location_size)) {
      context.Add(ErrorCode::kInvalidDexLocation, record,
                  "dex_file_location is empty or outside the OAT data");
      valid = false;
      dex_files.push_back(std::move(dex));
      continue;
    }
    std::string location = internal::AsciiRange(
        context.reader, location_start, location_size);
    if (!location.empty() && location.back() == '\0') {
      location.pop_back();
    }
    bool location_ascii = !location.empty();
    bool location_has_nul = false;
    for (const char character : location) {
      const auto byte = static_cast<std::uint8_t>(character);
      if (byte == 0U) {
        location_has_nul = true;
      }
      if (!internal::IsAsciiByte(byte)) {
        location_ascii = false;
      }
    }
    if (!location_ascii || location_has_nul ||
        HasParentTraversal(location)) {
      context.Add(ErrorCode::kInvalidDexLocation, location_start,
                  "dex_file_location is non-ASCII, NUL-truncated or contains "
                  "a '..' path component");
      valid = false;
    }

    std::uint64_t dex_start = 0;
    if (!AddOffset(elf.oatdata_offset, dex_file_offset, dex_start) ||
        dex_start < elf.oatdata_offset ||
        dex_start >= elf.oatexec_offset ||
        !context.reader.Contains(dex_start, 8U)) {
      context.Add(ErrorCode::kInvalidDexRange, record + 12U,
                  "embedded DEX offset is outside [oatdata, oatexec)");
      valid = false;
      dex_files.push_back(std::move(dex));
      continue;
    }
    static constexpr std::array<std::uint8_t, 4> kDexMagic{'d', 'e', 'x', '\n'};
    bool magic_ok = true;
    for (std::size_t byte = 0; byte < kDexMagic.size(); ++byte) {
      if (context.reader.U8(dex_start + byte) != kDexMagic[byte]) {
        magic_ok = false;
      }
    }
    const std::uint8_t version_tens = context.reader.U8(dex_start + 4U);
    const std::uint8_t version_ones = context.reader.U8(dex_start + 5U);
    const std::uint8_t version_units = context.reader.U8(dex_start + 6U);
    const std::uint8_t version_nul = context.reader.U8(dex_start + 7U);
    const bool version_ok =
        version_tens == static_cast<std::uint8_t>('0') &&
        ((version_ones == static_cast<std::uint8_t>('3') &&
          version_units >= static_cast<std::uint8_t>('5') &&
          version_units <= static_cast<std::uint8_t>('9')) ||
         (version_ones == static_cast<std::uint8_t>('4') &&
          version_units == static_cast<std::uint8_t>('0'))) &&
        version_nul == 0U;
    if (!magic_ok || !version_ok) {
      context.Add(ErrorCode::kInvalidDexHeader, dex_start,
                  "embedded file magic is not dex\\n035..040");
      valid = false;
      dex_files.push_back(std::move(dex));
      continue;
    }
    if (!context.reader.Contains(dex_start, internal::kDexHeaderSize)) {
      context.Add(ErrorCode::kInvalidDexHeader, dex_start,
                  "embedded DEX header is truncated");
      valid = false;
      dex_files.push_back(std::move(dex));
      continue;
    }

    const std::uint32_t dex_file_size =
        context.reader.U32(dex_start + 32U);
    const std::uint32_t dex_header_size =
        context.reader.U32(dex_start + 36U);
    const std::uint32_t endian_tag =
        context.reader.U32(dex_start + 40U);
    std::uint64_t dex_end = 0;
    if (dex_file_size < internal::kDexHeaderSize ||
        dex_header_size != internal::kDexHeaderSize ||
        endian_tag != 0x12345678U ||
        !AddOffset(dex_start, dex_file_size, dex_end) ||
        dex_end > elf.oatexec_offset ||
        !context.reader.Contains(dex_start, dex_file_size)) {
      context.Add(ErrorCode::kInvalidDexHeader, dex_start,
                  "embedded DEX file_size/header_size/endian tag is invalid "
                  "or escapes [oatdata, oatexec)");
      valid = false;
      dex_files.push_back(std::move(dex));
      continue;
    }

    dex.valid = true;
    dex.start = dex_start;
    dex.end = dex_end;
    dex.checksum = context.reader.U32(dex_start + 8U);
    if (dex.checksum != location_checksum) {
      context.Add(ErrorCode::kInvalidDexHeader, record + 8U,
                  "OatDexFile location checksum differs from DEX checksum");
      valid = false;
    }

    if (context.policy.validate_dex_hashes) {
      const std::uint32_t computed_adler = Adler32(
          context.reader.data + static_cast<std::size_t>(dex_start + 12U),
          static_cast<std::size_t>(dex_file_size - 12U));
      if (computed_adler != dex.checksum) {
        context.Add(ErrorCode::kDexAdler32Mismatch, dex_start + 8U,
                    "embedded DEX Adler-32 mismatch");
        valid = false;
      }
      const Sha1Digest computed_sha = Sha1(
          context.reader.data + static_cast<std::size_t>(dex_start + 32U),
          static_cast<std::size_t>(dex_file_size - 32U));
      bool sha_match = true;
      for (std::size_t byte = 0; byte < computed_sha.bytes.size(); ++byte) {
        if (computed_sha.bytes[byte] !=
            context.reader.U8(dex_start + 12U + byte)) {
          sha_match = false;
        }
      }
      if (!sha_match) {
        context.Add(ErrorCode::kDexSha1Mismatch, dex_start + 12U,
                    "embedded DEX SHA-1 mismatch");
        valid = false;
      }
    }

    dex.class_count = context.reader.U32(dex_start + 96U);
    const std::uint32_t class_defs_offset =
        context.reader.U32(dex_start + 100U);
    std::uint64_t class_defs_start = 0;
    if (dex.class_count != 0U &&
        (!AddOffset(dex_start, class_defs_offset, class_defs_start) ||
         !RangeWithin(class_defs_start,
                      static_cast<std::uint64_t>(dex.class_count) *
                          internal::kDexClassDefSize,
                      dex_start, dex_end))) {
      context.Add(ErrorCode::kInvalidClassOffsets, dex_start + 100U,
                  "DEX class_defs table is outside the embedded DEX");
      valid = false;
    } else {
      dex.method_counts.reserve(
          static_cast<std::size_t>(dex.class_count));
      for (std::uint32_t class_index = 0;
           class_index < dex.class_count; ++class_index) {
        const std::uint64_t class_def =
            class_defs_start + static_cast<std::uint64_t>(class_index) *
                                   internal::kDexClassDefSize;
        const std::uint32_t class_data_offset =
            context.reader.U32(class_def + 24U);
        std::uint32_t method_count = 0;
        if (!ParseClassMethodCount(context.reader, dex_start, dex_end,
                                   class_data_offset, method_count)) {
          context.Add(ErrorCode::kInvalidClassOffsets, class_def + 24U,
                      "DEX class_data method table is malformed");
          valid = false;
        }
        dex.method_counts.push_back(method_count);
      }
    }
    dex_files.push_back(std::move(dex));
  }
  return valid;
}

void AuditCompiledMethod(AuditContext& context, const ElfImage& elf,
                         std::uint32_t instruction_set,
                         std::uint32_t code_offset,
                         std::uint64_t class_record_offset) {
  std::uint64_t code_address = 0;
  if (!AddOffset(elf.oatdata_offset, code_offset, code_address) ||
      code_address < elf.oatexec_offset ||
      code_address >= elf.oatlastword_offset) {
    context.Add(ErrorCode::kInvalidCodeOffset, class_record_offset,
                "compiled method code_offset does not point into "
                "[oatexec, oatlastword)");
    return;
  }
  const std::uint32_t alignment = InstructionAlignment(instruction_set);
  if (alignment > 1U && code_address % alignment != 0U) {
    context.Add(ErrorCode::kInvalidCodeAlignment, class_record_offset,
                "compiled method code pointer does not satisfy target "
                "architecture alignment");
  }
  ++context.report.checked_compiled_methods;
}

[[nodiscard]] bool AuditOatClass(
    AuditContext& context, const ElfImage& elf,
    const OatHeaderInfo& header, std::uint64_t class_address,
    std::uint32_t method_count, bool has_compiler_filter,
    const std::string& compiler_filter, ByteRange& class_range) {
  if (!RangeWithin(class_address, 4U, elf.oatdata_offset, elf.oatexec_offset)) {
    context.Add(ErrorCode::kInvalidClassOffsets, class_address,
                "OatClass header is outside [oatdata, oatexec)");
    return false;
  }
  ++context.report.checked_oat_classes;
  bool valid = true;
  const std::uint16_t status = context.reader.U16(class_address);
  const std::uint16_t type = context.reader.U16(class_address + 2U);
  if (!IsValidClassStatus(status)) {
    context.Add(ErrorCode::kInvalidClassStatus, class_address,
                "OatClass status is not a valid ART ClassStatus value");
    valid = false;
  } else if (context.policy.require_verified_classes &&
             !IsVerifiedStatus(status)) {
    context.Add(ErrorCode::kInvalidClassStatus, class_address,
                "OatClass is not verified/initialized and cannot be executed");
    valid = false;
  }
  if (IsVerifiedStatus(status) && has_compiler_filter) {
    const auto allowed =
        std::find(context.policy.allowed_compiler_filters.begin(),
                  context.policy.allowed_compiler_filters.end(),
                  compiler_filter);
    if (allowed == context.policy.allowed_compiler_filters.end()) {
      context.Add(ErrorCode::kInvalidClassStatus, class_address,
                  "compiler-filter=" + compiler_filter +
                      " cannot assert a verified class status");
      valid = false;
    }
  }
  if (type > kOatClassNoneCompiled) {
    context.Add(ErrorCode::kInvalidClassType, class_address + 2U,
                "OatClass type is greater than kOatClassNoneCompiled");
    return false;
  }

  const std::uint64_t expected_bitmap_words =
      (static_cast<std::uint64_t>(method_count) + 31U) / 32U;
  const std::uint64_t expected_bitmap_bytes = expected_bitmap_words * 4U;
  if (type == kOatClassSomeCompiled) {
    if (method_count == 0U) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address,
                  "some-compiled OatClass cannot have zero DEX methods");
      return false;
    }
    if (!RangeWithin(class_address, 8U, elf.oatdata_offset,
                     elf.oatexec_offset)) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address,
                  "OatClass bitmap size field is truncated");
      return false;
    }
    const std::uint32_t bitmap_size =
        context.reader.U32(class_address + 4U);
    if (bitmap_size != expected_bitmap_bytes) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address + 4U,
                  "OatClass bitmap length does not match DEX method count");
      valid = false;
    }
    if (bitmap_size % 4U != 0U) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address + 4U,
                  "OatClass bitmap byte length is not word aligned");
      valid = false;
    }
    const std::uint64_t bitmap_words =
        static_cast<std::uint64_t>(bitmap_size) / 4U;
    std::uint64_t bitmap_bytes = 0;
    if (!AddOffset(bitmap_size, 8U, bitmap_bytes) ||
        !RangeWithin(class_address, bitmap_bytes, elf.oatdata_offset,
                     elf.oatexec_offset)) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address + 4U,
                  "OatClass method bitmap overflows its data section");
      return false;
    }
    std::uint64_t compiled_count = 0;
    for (std::uint64_t word_index = 0; word_index < bitmap_words;
         ++word_index) {
      const std::uint32_t word = context.reader.U32(
          class_address + 8U + word_index * 4U);
      if (word_index >= expected_bitmap_words) {
        if (word != 0U) {
          context.Add(ErrorCode::kInvalidClassBitmap,
                      class_address + 8U + word_index * 4U,
                      "OatClass bitmap has bits beyond the DEX method count");
          valid = false;
        }
      } else if (word_index + 1U == expected_bitmap_words &&
                 method_count % 32U != 0U) {
        const std::uint32_t valid_bits = method_count % 32U;
        const std::uint32_t mask = (1U << valid_bits) - 1U;
        if ((word & ~mask) != 0U) {
          context.Add(ErrorCode::kInvalidClassBitmap,
                      class_address + 8U + word_index * 4U,
                      "OatClass bitmap sets bits beyond the DEX method count");
          valid = false;
        }
      }
      compiled_count += PopCount(word);
    }
    std::uint64_t offsets_start = 0;
    std::uint64_t offsets_bytes = 0;
    if (compiled_count >
            std::numeric_limits<std::uint64_t>::max() / 4U ||
        !AddOffset(class_address + 8U, bitmap_size, offsets_start) ||
        !AddOffset(offsets_start, compiled_count * 4U, offsets_bytes) ||
        offsets_bytes > elf.oatexec_offset) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address + 4U,
                  "OatClass method offset table overflows");
      return false;
    }
    class_range.start = class_address;
    class_range.end = offsets_bytes;
    for (std::uint64_t method = 0; method < compiled_count; ++method) {
      const std::uint32_t code_offset = context.reader.U32(
          offsets_start + method * 4U);
      AuditCompiledMethod(context, elf, header.instruction_set, code_offset,
                          offsets_start + method * 4U);
    }
  } else if (type == kOatClassAllCompiled) {
    std::uint64_t offsets_start = 0;
    std::uint64_t offsets_end = 0;
    if (!AddOffset(class_address + 4U, 0U, offsets_start) ||
        !AddOffset(offsets_start,
                   static_cast<std::uint64_t>(method_count) * 4U,
                   offsets_end) ||
        offsets_end > elf.oatexec_offset) {
      context.Add(ErrorCode::kInvalidClassBitmap, class_address + 4U,
                  "all-compiled OatClass method table overflows");
      return false;
    }
    class_range.start = class_address;
    class_range.end = offsets_end;
    for (std::uint32_t method = 0; method < method_count; ++method) {
      const std::uint32_t code_offset =
          context.reader.U32(offsets_start +
                             static_cast<std::uint64_t>(method) * 4U);
      AuditCompiledMethod(context, elf, header.instruction_set, code_offset,
                          offsets_start +
                              static_cast<std::uint64_t>(method) * 4U);
    }
  } else if (type == kOatClassNoneCompiled) {
    class_range.start = class_address;
    class_range.end = class_address + 4U;
  }
  return valid;
}

[[nodiscard]] bool AuditClasses(AuditContext& context, const ElfImage& elf,
                                const OatHeaderInfo& header,
                                const std::vector<DexInfo>& dex_files,
                                bool has_compiler_filter,
                                const std::string& compiler_filter) {
  bool valid = true;
  std::vector<ByteRange> class_ranges;
  for (const DexInfo& dex : dex_files) {
    if (!dex.valid) {
      continue;
    }
    if (dex.class_count != dex.method_counts.size()) {
      // A malformed class_data table was already reported. Do not attempt to
      // infer a shorter offset array from incomplete DEX metadata.
      continue;
    }
    if (dex.class_count == 0U) {
      continue;
    }

    const std::uint64_t record =
        elf.oatdata_offset;
    const std::uint64_t table_start =
        record + header.oat_dex_files_offset;
    const std::size_t dex_index =
        static_cast<std::size_t>(&dex - dex_files.data());
    const std::uint64_t oat_dex_file =
        table_start + static_cast<std::uint64_t>(dex_index) *
                          internal::kOatDexFileSize;
    const std::uint32_t class_offsets_offset =
        context.reader.U32(oat_dex_file + 16U);
    std::uint64_t offsets_start = 0;
    const std::uint64_t offsets_size =
        static_cast<std::uint64_t>(dex.class_count) * 4U;
    if (class_offsets_offset == 0U ||
        !AddOffset(elf.oatdata_offset, class_offsets_offset,
                   offsets_start) ||
        !RangeWithin(offsets_start, offsets_size, elf.oatdata_offset,
                     elf.oatexec_offset) ||
        !context.reader.Contains(offsets_start, offsets_size)) {
      context.Add(ErrorCode::kInvalidClassOffsets, oat_dex_file + 16U,
                  "oat_class_offsets_pointer[] is missing, truncated or "
                  "outside [oatdata, oatexec)");
      valid = false;
      continue;
    }

    for (std::uint32_t class_index = 0;
         class_index < dex.class_count; ++class_index) {
      const std::uint32_t class_offset = context.reader.U32(
          offsets_start + static_cast<std::uint64_t>(class_index) * 4U);
      const std::uint32_t method_count = dex.method_counts[class_index];
      if (class_offset == 0U) {
        if (method_count != 0U) {
          context.Add(ErrorCode::kInvalidClassOffsets,
                      offsets_start +
                          static_cast<std::uint64_t>(class_index) * 4U,
                      "DEX class with methods has no OatClass record");
          valid = false;
        }
        continue;
      }
      std::uint64_t class_address = 0;
      if (!AddOffset(elf.oatdata_offset, class_offset, class_address)) {
        context.Add(ErrorCode::kInvalidClassOffsets,
                    offsets_start +
                        static_cast<std::uint64_t>(class_index) * 4U,
                    "OatClass offset wraps");
        valid = false;
        continue;
      }
      ByteRange class_range;
      if (!AuditOatClass(context, elf, header, class_address, method_count,
                         has_compiler_filter, compiler_filter,
                         class_range)) {
        valid = false;
      }
      if (class_range.end > class_range.start) {
        class_ranges.push_back(class_range);
      }
    }
  }

  std::sort(class_ranges.begin(), class_ranges.end(),
            [](const ByteRange& left, const ByteRange& right) {
              return left.start < right.start;
            });
  std::uint64_t maximum_end = 0;
  if (!class_ranges.empty()) {
    maximum_end = class_ranges[0].end;
  }
  for (std::size_t i = 1; i < class_ranges.size(); ++i) {
    if (class_ranges[i].start < maximum_end) {
      context.Add(ErrorCode::kClassRangeOverlap, class_ranges[i].start,
                  "OatClass records physically overlap");
      valid = false;
    }
    maximum_end = std::max(maximum_end, class_ranges[i].end);
  }
  return valid;
}

[[nodiscard]] bool AuditDexOverlaps(AuditContext& context,
                                    const std::vector<DexInfo>& dex_files) {
  std::vector<const DexInfo*> present;
  present.reserve(dex_files.size());
  for (const DexInfo& dex : dex_files) {
    if (dex.valid) {
      present.push_back(&dex);
    }
  }
  std::sort(present.begin(), present.end(),
            [](const DexInfo* left, const DexInfo* right) {
              return left->start < right->start;
            });
  bool valid = true;
  std::uint64_t maximum_end = 0;
  if (!present.empty()) {
    maximum_end = present[0]->end;
  }
  for (std::size_t i = 1; i < present.size(); ++i) {
    if (present[i]->start < maximum_end) {
      context.Add(ErrorCode::kOverlappingDexFiles, present[i]->start,
                  "embedded DEX physical ranges overlap");
      valid = false;
    }
    maximum_end = std::max(maximum_end, present[i]->end);
  }
  context.report.checked_dex_files =
      static_cast<std::uint32_t>(present.size());
  return valid;
}

}  // namespace

AuditReport AuditOat(const std::uint8_t* data, std::size_t size,
                     const AuditPolicy& policy) {
  AuditReport report;
  if (data == nullptr && size != 0U) {
    report.issues.push_back(AuditIssue{
        ErrorCode::kInvalidElfHeader, 0U, "input buffer pointer is null"});
    return report;
  }
  AuditContext context{report, policy, BinaryReader{data, size}};
  ElfImage elf;
  if (!internal::ParseElf(context, elf)) {
    return context.report;
  }

  OatHeaderInfo header;
  const bool header_valid = ParseOatHeader(context, elf, header);
  bool has_compiler_filter = false;
  std::string compiler_filter;
  const bool key_store_valid =
      ParseKeyValueStore(context, elf, header, has_compiler_filter,
                         compiler_filter);
  std::vector<DexInfo> dex_files;
  const bool dex_valid =
      ParseDexRecords(context, elf, header, dex_files);
  const bool dex_overlap_valid = AuditDexOverlaps(context, dex_files);
  const bool classes_valid =
      AuditClasses(context, elf, header, dex_files, has_compiler_filter,
                   compiler_filter);
  (void)header_valid;
  (void)key_store_valid;
  (void)dex_valid;
  (void)dex_overlap_valid;
  (void)classes_valid;
  return context.report;
}

AuditReport AuditOat(const std::vector<std::uint8_t>& image,
                     const AuditPolicy& policy) {
  return AuditOat(image.data(), image.size(), policy);
}

AuditReport AuditOatFile(const std::string& path,
                         const AuditPolicy& policy) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    AuditReport report;
    report.issues.push_back(
        AuditIssue{ErrorCode::kIoError, 0U, "cannot open " + path});
    return report;
  }
  input.seekg(0, std::ios::end);
  const std::streamoff length = input.tellg();
  if (length < 0) {
    AuditReport report;
    report.issues.push_back(
        AuditIssue{ErrorCode::kIoError, 0U, "cannot determine size of " + path});
    return report;
  }
  input.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> image(
      static_cast<std::size_t>(length));
  if (!image.empty()) {
    input.read(reinterpret_cast<char*>(image.data()),
               static_cast<std::streamsize>(image.size()));
    if (!input) {
      AuditReport report;
      report.issues.push_back(
          AuditIssue{ErrorCode::kIoError, 0U, "cannot read " + path});
      return report;
    }
  }
  return AuditOat(image, policy);
}

}  // namespace oat_audit
