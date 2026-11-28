#include "arsc_guard/arsc_guard.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace arsc_guard {
namespace {

using Byte = std::uint8_t;

struct Chunk {
  std::uint16_t type = 0;
  std::uint16_t header_size = 0;
  std::uint32_t size = 0;
  std::size_t offset = 0;
  std::size_t end = 0;
};

struct EntryRange {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::uint32_t index = 0;
};

class Parser {
 public:
  Parser(const Byte* data, std::size_t size, ParseResult& result)
      : data_(data), size_(size), result_(result) {}

  bool Run() {
    if (data_ == nullptr || size_ == 0) {
      return Fail(ErrorCode::kNullInput, 0, "input is empty");
    }
    if (size_ < 12U) {
      return Fail(ErrorCode::kTruncated, 0, "file is smaller than ResTable_header");
    }

    Chunk table;
    if (!ParseChunk(0, size_, table)) {
      return false;
    }
    if (table.type != kResTableType) {
      return Fail(ErrorCode::kInvalidTableHeader, 0, "top-level chunk is not RES_TABLE_TYPE");
    }
    if (table.header_size != 12U) {
      return Fail(ErrorCode::kInvalidTableHeader, table.offset,
                  "ResTable_header.headerSize must be 12");
    }
    if (table.size != size_) {
      return Fail(ErrorCode::kHiddenTrailingData, table.offset,
                  "top-level size does not equal file size");
    }

    const std::uint32_t package_count = ReadU32(8);
    if (package_count == 0U) {
      return Fail(ErrorCode::kInvalidPackageCount, 8, "packageCount must be at least one");
    }

    std::vector<Chunk> table_children;
    if (!ParseSequence(table.offset + table.header_size, table.end, table_children)) {
      return false;
    }
    if (table_children.empty() ||
        table_children.front().type != kResStringPoolType) {
      return Fail(ErrorCode::kMissingGlobalStringPool, table.offset + table.header_size,
                  "the first table child must be the global string pool");
    }
    if (!ParseStringPool(table_children.front(), result_.table.global_strings)) {
      return false;
    }

    std::size_t package_chunks = 0;
    for (std::size_t i = 1; i < table_children.size(); ++i) {
      const Chunk& child = table_children[i];
      if (child.type == kResStringPoolType) {
        return Fail(ErrorCode::kDuplicateGlobalStringPool, child.offset,
                    "additional top-level string pool is not allowed");
      }
      if (child.type != kResTablePackageType) {
        return Fail(ErrorCode::kInvalidChunkType, child.offset,
                    "unexpected top-level table child");
      }
      PackageInfo package;
      if (!ParsePackage(child, package)) {
        return false;
      }
      result_.table.packages.push_back(std::move(package));
      ++package_chunks;
    }

    if (package_chunks != package_count) {
      return Fail(ErrorCode::kPackageCountMismatch, 8,
                  "packageCount does not match RES_TABLE_PACKAGE chunks");
    }

    result_.ok = true;
    return true;
  }

 private:
  bool Fail(ErrorCode code, std::uint64_t offset, std::string message) {
    result_.ok = false;
    result_.error.code = code;
    result_.error.offset = offset;
    result_.error.message = std::move(message);
    return false;
  }

  bool Range(std::uint64_t offset, std::uint64_t length,
             std::uint64_t end) const {
    return offset <= end && length <= end - offset;
  }

  std::uint16_t ReadU16(std::size_t offset) const {
    return static_cast<std::uint16_t>(
        std::uint32_t(data_[offset]) |
        (std::uint32_t(data_[offset + 1U]) << 8U));
  }

  std::uint32_t ReadU32(std::size_t offset) const {
    return std::uint32_t(data_[offset]) |
           (std::uint32_t(data_[offset + 1U]) << 8U) |
           (std::uint32_t(data_[offset + 2U]) << 16U) |
           (std::uint32_t(data_[offset + 3U]) << 24U);
  }

  bool ParseChunk(std::size_t offset, std::size_t parent_end, Chunk& out) {
    if (offset > parent_end || parent_end - offset < 8U) {
      return Fail(ErrorCode::kTruncated, offset, "chunk header is truncated");
    }

    const std::uint16_t type = ReadU16(offset);
    const std::uint16_t header_size = ReadU16(offset + 2U);
    const std::uint32_t size = ReadU32(offset + 4U);

    if (size < 8U) {
      return Fail(ErrorCode::kInvalidChunkHeader, offset + 4U,
                  "ResChunk_header.size is smaller than 8");
    }
    if (header_size < 8U || header_size > size) {
      return Fail(ErrorCode::kInvalidChunkHeader, offset + 2U,
                  "ResChunk_header.headerSize is invalid");
    }

    const std::uint64_t end64 = std::uint64_t(offset) + std::uint64_t(size);
    if (end64 > std::uint64_t(parent_end)) {
      return Fail(ErrorCode::kChunkOutOfBounds, offset,
                  "child chunk extends beyond its parent");
    }

    out.type = type;
    out.header_size = header_size;
    out.size = size;
    out.offset = offset;
    out.end = static_cast<std::size_t>(end64);
    return true;
  }

  bool ParseSequence(std::size_t begin, std::size_t end,
                     std::vector<Chunk>& children) {
    if (begin > end) {
      return Fail(ErrorCode::kChunkOutOfBounds, begin,
                  "child sequence begins beyond its parent");
    }
    std::size_t cursor = begin;
    while (cursor < end) {
      Chunk child;
      if (!ParseChunk(cursor, end, child)) {
        return false;
      }
      if (child.end > end) {
        return Fail(ErrorCode::kChunkOutOfBounds, child.offset,
                    "child chunk exceeds its parent");
      }
      children.push_back(child);
      cursor = child.end;
    }
    if (cursor != end) {
      return Fail(ErrorCode::kChunkOutOfBounds, cursor,
                  "child chunks do not cover the parent exactly");
    }
    return true;
  }

  bool DecodeUtf8Length(std::uint64_t& position, std::uint64_t limit,
                        std::uint32_t& length) {
    if (position >= limit) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, position,
                  "truncated UTF-8 length prefix");
    }

    const std::uint32_t first = ReadU8(static_cast<std::size_t>(position));
    ++position;
    if ((first & 0x80U) == 0U) {
      length = first;
      return true;
    }

    if (position >= limit) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, position,
                  "truncated two-byte UTF-8 length prefix");
    }
    const std::uint32_t second =
        ReadU8(static_cast<std::size_t>(position));
    ++position;
    length = (first & 0x7FU) | (second << 7U);
    if (length < 0x80U) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, position - 2U,
                  "non-canonical two-byte UTF-8 length prefix");
    }
    return true;
  }

  bool DecodeUtf16Length(std::size_t& position, std::size_t limit,
                         std::uint32_t& length) {
    if (position > limit || limit - position < 2U) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, position,
                  "truncated UTF-16 length prefix");
    }

    const std::uint32_t first = ReadU16(position);
    position += 2U;
    if ((first & 0x8000U) == 0U) {
      length = first;
      return true;
    }

    if (position > limit || limit - position < 2U) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, position,
                  "truncated four-byte UTF-16 length prefix");
    }
    const std::uint32_t second = ReadU16(position);
    position += 2U;
    length = (first & 0x7FFFU) | (second << 15U);
    if (length < 0x8000U) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, position - 4U,
                  "non-canonical four-byte UTF-16 length prefix");
    }
    return true;
  }

  std::uint8_t ReadU8(std::size_t offset) const { return data_[offset]; }

  bool ValidateUtf8(std::size_t begin, std::size_t end,
                    std::uint64_t& utf16_units) {
    std::size_t cursor = begin;
    utf16_units = 0;
    while (cursor < end) {
      const std::uint32_t lead = ReadU8(cursor);
      if (lead <= 0x7FU) {
        ++cursor;
        ++utf16_units;
        continue;
      }
      if (lead >= 0xC2U && lead <= 0xDFU) {
        if (end - cursor < 2U) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "truncated two-byte UTF-8 sequence");
        }
        const std::uint32_t second = ReadU8(cursor + 1U);
        if ((second & 0xC0U) != 0x80U) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "invalid UTF-8 continuation byte");
        }
        cursor += 2U;
        ++utf16_units;
        continue;
      }
      if (lead >= 0xE0U && lead <= 0xEFU) {
        if (end - cursor < 3U) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "truncated three-byte UTF-8 sequence");
        }
        const std::uint32_t second = ReadU8(cursor + 1U);
        const std::uint32_t third = ReadU8(cursor + 2U);
        if ((second & 0xC0U) != 0x80U || (third & 0xC0U) != 0x80U) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "invalid UTF-8 continuation byte");
        }
        if ((lead == 0xE0U && second < 0xA0U) ||
            (lead == 0xEDU && second >= 0xA0U)) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "overlong or surrogate UTF-8 sequence");
        }
        cursor += 3U;
        ++utf16_units;
        continue;
      }
      if (lead >= 0xF0U && lead <= 0xF4U) {
        if (end - cursor < 4U) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "truncated four-byte UTF-8 sequence");
        }
        const std::uint32_t second = ReadU8(cursor + 1U);
        const std::uint32_t third = ReadU8(cursor + 2U);
        const std::uint32_t fourth = ReadU8(cursor + 3U);
        if ((second & 0xC0U) != 0x80U || (third & 0xC0U) != 0x80U ||
            (fourth & 0xC0U) != 0x80U) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "invalid UTF-8 continuation byte");
        }
        if ((lead == 0xF0U && second < 0x90U) ||
            (lead == 0xF4U && second > 0x8FU)) {
          return Fail(ErrorCode::kInvalidUtf8String, cursor,
                      "overlong or out-of-range UTF-8 sequence");
        }
        cursor += 4U;
        utf16_units += 2U;
        continue;
      }
      return Fail(ErrorCode::kInvalidUtf8String, cursor,
                  "invalid UTF-8 lead byte");
    }
    return true;
  }

  void AppendUtf8CodePoint(std::string& output, std::uint32_t code_point) {
    if (code_point <= 0x7FU) {
      output.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
      output.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
      output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
      output.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
      output.push_back(
          static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
      output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else {
      output.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
      output.push_back(
          static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
      output.push_back(
          static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
      output.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
  }

  bool DecodeUtf8String(std::size_t begin, std::size_t limit,
                        std::string& output) {
    std::uint64_t cursor = begin;
    std::uint32_t char_length = 0;
    std::uint32_t byte_length = 0;
    if (!DecodeUtf8Length(cursor, limit, char_length) ||
        !DecodeUtf8Length(cursor, limit, byte_length)) {
      return false;
    }
    if (byte_length > limit - cursor) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, cursor,
                  "UTF-8 byte length exceeds string-pool data");
    }

    const std::size_t bytes_begin = static_cast<std::size_t>(cursor);
    const std::size_t bytes_end = bytes_begin + byte_length;
    if (bytes_end >= limit) {
      return Fail(ErrorCode::kMissingStringTerminator, bytes_end,
                  "UTF-8 string has no terminating NUL");
    }
    if (ReadU8(bytes_end) != 0U) {
      return Fail(ErrorCode::kMissingStringTerminator, bytes_end,
                  "UTF-8 string does not end with an exact NUL at byteLength");
    }

    std::uint64_t utf16_units = 0;
    if (!ValidateUtf8(bytes_begin, bytes_end, utf16_units)) {
      return false;
    }
    if (utf16_units != char_length) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, begin,
                  "UTF-8 character length does not match decoded text");
    }

    output.assign(reinterpret_cast<const char*>(data_ + bytes_begin),
                  byte_length);
    return true;
  }

  bool DecodeUtf16String(std::size_t begin, std::size_t limit,
                         std::string& output) {
    std::size_t cursor = begin;
    std::uint32_t char_length = 0;
    if (!DecodeUtf16Length(cursor, limit, char_length)) {
      return false;
    }
    if (std::uint64_t(char_length) * 2U > std::uint64_t(limit - cursor)) {
      return Fail(ErrorCode::kInvalidStringLengthPrefix, cursor,
                  "UTF-16 character length exceeds string-pool data");
    }

    const std::size_t bytes_end = cursor + std::size_t(char_length) * 2U;
    if (limit - bytes_end < 2U) {
      return Fail(ErrorCode::kMissingStringTerminator, bytes_end,
                  "UTF-16 string has no terminating NUL");
    }
    if (ReadU16(bytes_end) != 0U) {
      return Fail(ErrorCode::kMissingStringTerminator, bytes_end,
                  "UTF-16 string does not end with an exact NUL at length");
    }

    output.clear();
    std::size_t unit = cursor;
    while (unit < bytes_end) {
      std::uint32_t first = ReadU16(unit);
      unit += 2U;
      if (first >= 0xD800U && first <= 0xDBFFU) {
        if (unit >= bytes_end) {
          return Fail(ErrorCode::kInvalidUtf16String, unit,
                      "unpaired high UTF-16 surrogate");
        }
        const std::uint32_t second = ReadU16(unit);
        unit += 2U;
        if (second < 0xDC00U || second > 0xDFFFU) {
          return Fail(ErrorCode::kInvalidUtf16String, unit - 2U,
                      "invalid low UTF-16 surrogate");
        }
        const std::uint32_t code_point =
            0x10000U + ((first - 0xD800U) << 10U) + (second - 0xDC00U);
        AppendUtf8CodePoint(output, code_point);
        continue;
      }
      if (first >= 0xDC00U && first <= 0xDFFFU) {
        return Fail(ErrorCode::kInvalidUtf16String, unit - 2U,
                    "unpaired low UTF-16 surrogate");
      }
      AppendUtf8CodePoint(output, first);
    }
    return true;
  }

  bool ParseStringPool(const Chunk& chunk, StringPoolInfo& pool) {
    if (chunk.type != kResStringPoolType) {
      return Fail(ErrorCode::kInvalidStringPoolHeader, chunk.offset,
                  "expected RES_STRING_POOL_TYPE");
    }
    if (chunk.header_size < 28U) {
      return Fail(ErrorCode::kInvalidStringPoolHeader, chunk.offset + 2U,
                  "ResStringPool_header is smaller than 28 bytes");
    }

    const std::uint32_t string_count = ReadU32(chunk.offset + 8U);
    const std::uint32_t style_count = ReadU32(chunk.offset + 12U);
    const std::uint32_t flags = ReadU32(chunk.offset + 16U);
    const std::uint32_t strings_start = ReadU32(chunk.offset + 20U);
    const std::uint32_t styles_start = ReadU32(chunk.offset + 24U);

    const std::uint64_t offsets_count =
        std::uint64_t(string_count) + std::uint64_t(style_count);
    const std::uint64_t offsets_table_start =
        std::uint64_t(chunk.offset) + std::uint64_t(chunk.header_size);
    const std::uint64_t strings_table_end =
        offsets_table_start + std::uint64_t(string_count) * 4U;
    const std::uint64_t offsets_table_end =
        strings_table_end + std::uint64_t(style_count) * 4U;
    const std::uint64_t strings_absolute =
        std::uint64_t(chunk.offset) + std::uint64_t(strings_start);

    if (!Range(offsets_table_start, offsets_count * 4U, chunk.end)) {
      return Fail(ErrorCode::kInvalidStringPoolLayout, offsets_table_start,
                  "string/style offset table exceeds the pool");
    }
    if (strings_absolute > std::uint64_t(chunk.end) ||
        strings_absolute < offsets_table_end) {
      return Fail(ErrorCode::kInvalidStringPoolLayout, strings_absolute,
                  "offset tables overlap or pass stringsStart");
    }
    if (strings_start < chunk.header_size) {
      return Fail(ErrorCode::kInvalidStringPoolLayout, strings_absolute,
                  "stringsStart precedes the string-pool header");
    }

    std::uint64_t strings_limit = std::uint64_t(chunk.end);
    if (style_count > 0U) {
      if (styles_start == 0U) {
        return Fail(ErrorCode::kInvalidStringPoolLayout, chunk.offset + 24U,
                    "stylesStart is zero while styleCount is non-zero");
      }
      const std::uint64_t styles_absolute =
          std::uint64_t(chunk.offset) + std::uint64_t(styles_start);
      if (styles_absolute < strings_absolute ||
          styles_absolute > std::uint64_t(chunk.end)) {
        return Fail(ErrorCode::kInvalidStringPoolLayout, styles_absolute,
                    "stylesStart is outside the string data region");
      }
      strings_limit = styles_absolute;
    } else if (styles_start != 0U) {
      return Fail(ErrorCode::kInvalidStringPoolLayout, chunk.offset + 24U,
                  "stylesStart must be zero when styleCount is zero");
    }

    pool.flags = flags;
    pool.utf8 = (flags & kUtf8Flag) != 0U;
    pool.string_count = string_count;
    pool.style_count = style_count;
    pool.strings.clear();
    pool.spans.clear();

    for (std::uint64_t i = 0; i < std::uint64_t(string_count); ++i) {
      const std::uint32_t relative =
          ReadU32(static_cast<std::size_t>(offsets_table_start + i * 4U));
      const std::uint64_t absolute =
          strings_absolute + std::uint64_t(relative);
      if (absolute >= strings_limit) {
        return Fail(ErrorCode::kStringOffsetOutOfBounds, absolute,
                    "string offset points outside the string data");
      }
      std::string decoded;
      if (pool.utf8) {
        if (!DecodeUtf8String(static_cast<std::size_t>(absolute), strings_limit,
                              decoded)) {
          return false;
        }
      } else {
        if (!DecodeUtf16String(static_cast<std::size_t>(absolute),
                               strings_limit, decoded)) {
          return false;
        }
      }
      pool.strings.push_back(std::move(decoded));
    }

    if (style_count > 0U) {
      const std::uint64_t styles_absolute =
          std::uint64_t(chunk.offset) + std::uint64_t(styles_start);
      for (std::uint64_t i = 0; i < std::uint64_t(style_count); ++i) {
        const std::uint32_t relative =
            ReadU32(static_cast<std::size_t>(strings_table_end + i * 4U));
        std::uint64_t position =
            styles_absolute + std::uint64_t(relative);
        if (position > std::uint64_t(chunk.end)) {
          return Fail(ErrorCode::kStyleSpanOutOfBounds,
                      static_cast<std::size_t>(chunk.end),
                      "style offset points outside the string pool");
        }
        bool terminated = false;
        while (position <= std::uint64_t(chunk.end) &&
               std::uint64_t(chunk.end) - position >= 4U) {
          if (!seen_style_records_.insert(position).second) {
            return Fail(ErrorCode::kStyleSpanOutOfBounds,
                        static_cast<std::size_t>(position),
                        "style span chains overlap");
          }
          const std::uint32_t name = ReadU32(static_cast<std::size_t>(position));
          if (name == kStringPoolSpanEnd) {
            terminated = true;
            break;
          }
          if (std::uint64_t(chunk.end) - position < 12U) {
            break;
          }
          const std::uint32_t first =
              ReadU32(static_cast<std::size_t>(position + 4U));
          const std::uint32_t last =
              ReadU32(static_cast<std::size_t>(position + 8U));
          if (name >= string_count) {
            return Fail(ErrorCode::kInvalidStyleSpanReference,
                        static_cast<std::size_t>(position),
                        "style span string index is out of range");
          }
          if (first > last) {
            return Fail(ErrorCode::kInvalidStyleSpanReference,
                        static_cast<std::size_t>(position + 4U),
                        "style span firstChar is greater than lastChar");
          }
          StyleSpan span;
          span.style_index = static_cast<std::uint32_t>(i);
          span.name_index = name;
          span.first_char = first;
          span.last_char = last;
          pool.spans.push_back(span);
          position += 12U;
        }
        if (!terminated) {
          return Fail(ErrorCode::kStyleSpanWithoutTerminator,
                      static_cast<std::size_t>(
                          std::min(position, std::uint64_t(chunk.end))),
                      "style span chain is not terminated");
        }
      }
    }
    return true;
  }

  bool DecodePackageName(const Chunk& chunk, std::string& name) {
    const std::size_t name_offset = chunk.offset + 12U;
    std::uint32_t units = 0;
    while (units < 128U) {
      const std::uint16_t unit = ReadU16(name_offset + std::size_t(units) * 2U);
      if (unit == 0U) {
        break;
      }
      ++units;
    }
    if (units == 128U) {
      return Fail(ErrorCode::kInvalidPackageName, name_offset,
                  "package name is not NUL-terminated");
    }
    for (std::uint32_t i = units + 1U; i < 128U; ++i) {
      if (ReadU16(name_offset + std::size_t(i) * 2U) != 0U) {
        return Fail(ErrorCode::kInvalidPackageName,
                    name_offset + std::size_t(i) * 2U,
                    "package name contains data after its terminator");
      }
    }

    name.clear();
    std::uint32_t unit_index = 0;
    while (unit_index < units) {
      std::uint32_t first =
          ReadU16(name_offset + std::size_t(unit_index) * 2U);
      ++unit_index;
      if (first >= 0xD800U && first <= 0xDBFFU) {
        if (unit_index >= units) {
          return Fail(ErrorCode::kInvalidPackageName, name_offset,
                      "package name has an unpaired high surrogate");
        }
        const std::uint32_t second =
            ReadU16(name_offset + std::size_t(unit_index) * 2U);
        ++unit_index;
        if (second < 0xDC00U || second > 0xDFFFU) {
          return Fail(ErrorCode::kInvalidPackageName, name_offset,
                      "package name has an unpaired high surrogate");
        }
        const std::uint32_t code_point =
            0x10000U + ((first - 0xD800U) << 10U) + (second - 0xDC00U);
        AppendUtf8CodePoint(name, code_point);
        continue;
      }
      if (first >= 0xDC00U && first <= 0xDFFFU) {
        return Fail(ErrorCode::kInvalidPackageName, name_offset,
                    "package name has an unpaired low surrogate");
      }
      AppendUtf8CodePoint(name, first);
    }
    return true;
  }

  bool ParsePackage(const Chunk& chunk, PackageInfo& package) {
    if (chunk.header_size < 288U) {
      return Fail(ErrorCode::kInvalidPackageHeader, chunk.offset + 2U,
                  "ResTable_package header is smaller than 288 bytes");
    }
    const std::uint32_t id = ReadU32(chunk.offset + 8U);
    if (id == 0U || id > 0xFFU) {
      return Fail(ErrorCode::kInvalidPackageId, chunk.offset + 8U,
                  "package id must be in the range 1..255");
    }
    package.id = id;
    if (!DecodePackageName(chunk, package.name)) {
      return false;
    }

    const std::uint32_t type_strings = ReadU32(chunk.offset + 268U);
    const std::uint32_t key_strings = ReadU32(chunk.offset + 276U);
    std::vector<Chunk> children;
    if (!ParseSequence(chunk.offset + chunk.header_size, chunk.end, children)) {
      return false;
    }
    if (children.size() < 2U) {
      return Fail(ErrorCode::kInvalidPackageHeader, chunk.offset + 268U,
                  "package must contain type and key string pools");
    }
    if (children[0].type != kResStringPoolType ||
        std::uint64_t(chunk.offset) + std::uint64_t(type_strings) !=
            std::uint64_t(children[0].offset)) {
      return Fail(ErrorCode::kInvalidPackageStringPoolOffset,
                  chunk.offset + 268U,
                  "typeStrings does not identify the first package string pool");
    }
    if (children[1].type != kResStringPoolType ||
        std::uint64_t(chunk.offset) + std::uint64_t(key_strings) !=
            std::uint64_t(children[1].offset)) {
      return Fail(ErrorCode::kInvalidPackageStringPoolOffset,
                  chunk.offset + 276U,
                  "keyStrings does not identify the second package string pool");
    }
    if (!ParseStringPool(children[0], package.type_strings) ||
        !ParseStringPool(children[1], package.key_strings)) {
      return false;
    }

    for (std::size_t i = 2U; i < children.size(); ++i) {
      const Chunk& child = children[i];
      if (child.type == kResTableTypeSpecType) {
        TypeSpecInfo spec;
        if (!ParseTypeSpec(child, spec)) {
          return false;
        }
        package.type_specs.push_back(std::move(spec));
      } else if (child.type == kResTableTypeType) {
        TypeInfo type;
        if (!ParseType(child, package, type)) {
          return false;
        }
        package.types.push_back(std::move(type));
      } else {
        return Fail(ErrorCode::kUnknownPackageChunk, child.offset,
                    "unsupported RES_TABLE_PACKAGE child type");
      }
    }
    return true;
  }

  bool ParseTypeSpec(const Chunk& chunk, TypeSpecInfo& spec) {
    if (chunk.header_size < 16U) {
      return Fail(ErrorCode::kInvalidTypeSpecHeader, chunk.offset + 2U,
                  "ResTable_typeSpec header is smaller than 16 bytes");
    }
    const std::uint8_t id = ReadU8(chunk.offset + 8U);
    if (id == 0U) {
      return Fail(ErrorCode::kInvalidTypeSpecHeader, chunk.offset + 8U,
                  "TYPE_SPEC id must be at least one");
    }
    const std::uint32_t entry_count = ReadU32(chunk.offset + 12U);
    const std::uint64_t flags_start =
        std::uint64_t(chunk.offset) + std::uint64_t(chunk.header_size);
    const std::uint64_t flags_end =
        flags_start + std::uint64_t(entry_count) * 4U;
    if (flags_end > std::uint64_t(chunk.end) ||
        flags_end != std::uint64_t(chunk.end)) {
      return Fail(ErrorCode::kInvalidTypeSpecHeader, chunk.offset + 12U,
                  "TYPE_SPEC flag array does not exactly fill the chunk");
    }

    spec.id = id;
    spec.entry_count = entry_count;
    spec.flags.clear();
    for (std::uint64_t i = 0; i < std::uint64_t(entry_count); ++i) {
      spec.flags.push_back(
          ReadU32(static_cast<std::size_t>(flags_start + i * 4U)));
    }
    return true;
  }

  std::string ConfigIdentity(std::uint32_t package_id,
                             std::uint8_t type_id,
                             const std::vector<std::uint8_t>& config) const {
    std::string key;
    key.reserve(5U + config.size());
    key.push_back(static_cast<char>((package_id >> 24U) & 0xFFU));
    key.push_back(static_cast<char>((package_id >> 16U) & 0xFFU));
    key.push_back(static_cast<char>((package_id >> 8U) & 0xFFU));
    key.push_back(static_cast<char>(package_id & 0xFFU));
    key.push_back(static_cast<char>(type_id));

    std::size_t meaningful = config.size();
    while (meaningful > 4U && config[meaningful - 1U] == 0U) {
      --meaningful;
    }
    for (std::size_t i = 4U; i < meaningful; ++i) {
      key.push_back(static_cast<char>(config[i]));
    }
    return key;
  }

  bool ParseType(const Chunk& chunk, const PackageInfo& package,
                 TypeInfo& type) {
    if (chunk.header_size < 24U) {
      return Fail(ErrorCode::kInvalidTypeChunkHeader, chunk.offset + 2U,
                  "ResTable_type header is too small for config.size");
    }
    const std::uint8_t id = ReadU8(chunk.offset + 8U);
    if (id == 0U) {
      return Fail(ErrorCode::kInvalidTypeChunkHeader, chunk.offset + 8U,
                  "TYPE id must be at least one");
    }
    const std::uint8_t flags = ReadU8(chunk.offset + 9U);
    const std::uint32_t entry_count = ReadU32(chunk.offset + 12U);
    const std::uint32_t entries_start = ReadU32(chunk.offset + 16U);
    const std::uint32_t config_size = ReadU32(chunk.offset + 20U);

    if (config_size < 4U ||
        std::uint64_t(config_size) + 20U !=
            std::uint64_t(chunk.header_size)) {
      return Fail(ErrorCode::kInvalidTypeConfig, chunk.offset + 20U,
                  "ResTable_config.size does not exactly fill the TYPE header");
    }
    const std::uint64_t config_end =
        std::uint64_t(chunk.offset) + 20U + std::uint64_t(config_size);
    if (config_end > std::uint64_t(chunk.end)) {
      return Fail(ErrorCode::kInvalidTypeConfig, chunk.offset + 20U,
                  "ResTable_config extends beyond the TYPE chunk");
    }
    if (entries_start < chunk.header_size ||
        std::uint64_t(entries_start) > std::uint64_t(chunk.size)) {
      return Fail(ErrorCode::kInvalidTypeChunkHeader, chunk.offset + 16U,
                  "entriesStart points outside the TYPE chunk");
    }

    const std::uint64_t offsets_start =
        std::uint64_t(chunk.offset) + std::uint64_t(chunk.header_size);
    const std::uint64_t offsets_end =
        offsets_start + std::uint64_t(entry_count) * 4U;
    const std::uint64_t entries_absolute =
        std::uint64_t(chunk.offset) + std::uint64_t(entries_start);
    if (offsets_end > std::uint64_t(chunk.end) ||
        offsets_end > entries_absolute ||
        offsets_end != entries_absolute) {
      return Fail(ErrorCode::kInvalidTypeChunkHeader, chunk.offset + 12U,
                  "entry offset table does not exactly end at entriesStart");
    }

    std::vector<std::uint8_t> config;
    config.resize(static_cast<std::size_t>(config_size));
    for (std::size_t i = 0; i < config.size(); ++i) {
      config[i] = ReadU8(static_cast<std::size_t>(chunk.offset) + 20U + i);
    }
    const std::string key = ConfigIdentity(package.id, id, config);
    if (!seen_type_configs_.emplace(key, chunk.offset).second) {
      return Fail(ErrorCode::kDuplicateTypeConfig, chunk.offset,
                  "duplicate (package_id, type_id, config) TYPE chunk");
    }

    type.id = id;
    type.flags = flags;
    type.entry_count = entry_count;
    type.entries_start = entries_start;
    type.config = std::move(config);
    type.entries.clear();

    std::vector<EntryRange> ranges;
    for (std::uint64_t i = 0; i < std::uint64_t(entry_count); ++i) {
      const std::uint32_t offset =
          ReadU32(static_cast<std::size_t>(offsets_start + i * 4U));
      if (offset == kNoEntry) {
        continue;
      }
      if ((offset & 3U) != 0U) {
        return Fail(ErrorCode::kInvalidEntryOffset,
                    static_cast<std::size_t>(offsets_start + i * 4U),
                    "resource entry offset is not 4-byte aligned");
      }
      if (std::uint64_t(offset) > std::uint64_t(chunk.size) ||
          entries_absolute + std::uint64_t(offset) >
              std::uint64_t(chunk.end)) {
        return Fail(ErrorCode::kInvalidEntryOffset,
                    static_cast<std::size_t>(offsets_start + i * 4U),
                    "resource entry offset points outside the TYPE chunk");
      }

      ResourceEntry entry;
      std::size_t entry_end = 0;
      if (!ParseEntry(chunk,
                      static_cast<std::size_t>(entries_absolute),
                      offset, static_cast<std::uint32_t>(i), package, entry,
                      entry_end)) {
        return false;
      }
      EntryRange range;
      range.begin = static_cast<std::size_t>(entries_absolute) +
                    std::size_t(offset);
      range.end = entry_end;
      range.index = static_cast<std::uint32_t>(i);
      ranges.push_back(range);
      type.entries.push_back(std::move(entry));
    }

    std::sort(ranges.begin(), ranges.end(),
              [](const EntryRange& left, const EntryRange& right) {
                return left.begin < right.begin;
              });
    for (std::size_t i = 1U; i < ranges.size(); ++i) {
      if (ranges[i - 1U].end > ranges[i].begin) {
        return Fail(ErrorCode::kOverlappingEntries, ranges[i].begin,
                    "resource entries overlap inside a TYPE chunk");
      }
    }
    return true;
  }

  bool ParseEntry(const Chunk& chunk, std::size_t entries_absolute,
                  std::uint32_t relative_offset, std::uint32_t entry_index,
                  const PackageInfo& package, ResourceEntry& entry,
                  std::size_t& entry_end) {
    const std::uint64_t begin64 =
        std::uint64_t(entries_absolute) + std::uint64_t(relative_offset);
    if (begin64 > std::uint64_t(chunk.end) ||
        std::uint64_t(chunk.end) - begin64 < 8U) {
      return Fail(ErrorCode::kEntryOutOfBounds, begin64,
                  "ResTable_entry header is truncated");
    }
    const std::size_t begin = static_cast<std::size_t>(begin64);
    const std::uint16_t entry_size = ReadU16(begin);
    const std::uint16_t entry_flags = ReadU16(begin + 2U);
    const std::uint32_t key_index = ReadU32(begin + 4U);

    if (entry_size < 8U ||
        std::uint64_t(entry_size) > std::uint64_t(chunk.end) - begin64) {
      return Fail(ErrorCode::kInvalidEntryHeader, begin,
                  "ResTable_entry.size is invalid");
    }
    if (key_index >= package.key_strings.string_count) {
      return Fail(ErrorCode::kInvalidKeyIndex, begin + 4U,
                  "ResTable_entry key.index exceeds keyStrings.count");
    }

    entry.index = entry_index;
    entry.flags = entry_flags;
    entry.key_index = key_index;
    entry.complex = (entry_flags & kResTableEntryFlagComplex) != 0U;
    entry.parent = 0;
    entry.value = ResourceValue{};
    entry.maps.clear();

    if (!entry.complex) {
      if (entry_size < 8U) {
        return Fail(ErrorCode::kInvalidEntryHeader, begin,
                    "simple ResTable_entry is truncated");
      }
      const std::uint64_t value_begin64 = begin64 + entry_size;
      if (value_begin64 > std::uint64_t(chunk.end) ||
          std::uint64_t(chunk.end) - value_begin64 < 8U) {
        return Fail(ErrorCode::kInvalidResValue, value_begin64,
                    "Res_value is truncated");
      }
      const std::size_t value_begin = static_cast<std::size_t>(value_begin64);
      const std::uint16_t value_size = ReadU16(value_begin);
      if (value_size != 8U) {
        return Fail(ErrorCode::kInvalidResValue, value_begin,
                    "Res_value.size must be 8");
      }
      entry.value.size = value_size;
      entry.value.data_type = ReadU8(value_begin + 3U);
      entry.value.data = ReadU32(value_begin + 4U);
      if (entry.value.data_type == kResValueTypeString &&
          entry.value.data >= result_.table.global_strings.string_count) {
        return Fail(ErrorCode::kInvalidResourceValueString, value_begin + 4U,
                    "string Res_value index exceeds globalStringPool.count");
      }
      entry_end = value_begin + 8U;
      return true;
    }

    if (entry_size < 16U) {
      return Fail(ErrorCode::kInvalidEntryHeader, begin,
                  "ResTable_map_entry header is smaller than 16 bytes");
    }
    const std::uint32_t parent = ReadU32(begin + 8U);
    const std::uint32_t count = ReadU32(begin + 12U);
    const std::uint64_t maps_begin64 = begin64 + entry_size;
    const std::uint64_t maps_end64 =
        maps_begin64 + std::uint64_t(count) * 12U;
    if (maps_end64 > std::uint64_t(chunk.end)) {
      return Fail(ErrorCode::kInvalidMapEntry, maps_begin64,
                  "ResTable_map array exceeds the TYPE chunk");
    }

    entry.parent = parent;
    for (std::uint64_t i = 0; i < std::uint64_t(count); ++i) {
      const std::uint64_t map64 = maps_begin64 + i * 12U;
      const std::size_t map = static_cast<std::size_t>(map64);
      MapEntry item;
      item.name = ReadU32(map);
      item.value.size = ReadU16(map + 4U);
      if (item.value.size != 8U) {
        return Fail(ErrorCode::kInvalidResValue, map + 4U,
                    "Res_value.size inside ResTable_map must be 8");
      }
      item.value.data_type = ReadU8(map + 7U);
      item.value.data = ReadU32(map + 8U);
      if (item.value.data_type == kResValueTypeString &&
          item.value.data >= result_.table.global_strings.string_count) {
        return Fail(ErrorCode::kInvalidResourceValueString, map + 8U,
                    "string Res_value index exceeds globalStringPool.count");
      }
      entry.maps.push_back(std::move(item));
    }
    entry_end = static_cast<std::size_t>(maps_end64);
    return true;
  }

  const Byte* data_;
  std::size_t size_;
  ParseResult& result_;
  std::map<std::string, std::size_t> seen_type_configs_;
  std::set<std::uint64_t> seen_style_records_;
};

}  // namespace

ParseResult Parse(const void* data, std::size_t size) {
  ParseResult result;
  Parser parser(static_cast<const Byte*>(data), size, result);
  parser.Run();
  return result;
}

ParseResult ParseFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) {
    ParseResult result;
    result.error.code = ErrorCode::kFileError;
    result.error.message = "cannot open resources.arsc";
    return result;
  }
  const std::ifstream::pos_type end = input.tellg();
  if (end < std::ifstream::pos_type(0) ||
      static_cast<std::uint64_t>(end) >
          static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    ParseResult result;
    result.error.code = ErrorCode::kFileError;
    result.error.message = "file size is not representable";
    return result;
  }
  const std::size_t size = static_cast<std::size_t>(end);
  std::vector<Byte> bytes(size);
  input.seekg(0, std::ios::beg);
  if (size > 0U &&
      !input.read(reinterpret_cast<char*>(bytes.data()),
                  static_cast<std::streamsize>(size))) {
    ParseResult result;
    result.error.code = ErrorCode::kFileError;
    result.error.message = "cannot read resources.arsc";
    return result;
  }
  return Parse(bytes.data(), bytes.size());
}

}  // namespace arsc_guard
