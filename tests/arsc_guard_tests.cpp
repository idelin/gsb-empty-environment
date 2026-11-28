#include "arsc_guard/arsc_guard.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using Byte = std::uint8_t;
using Blob = std::vector<Byte>;

struct StringLocation {
  std::size_t prefix = 0;
  std::size_t char_length = 0;
  std::size_t byte_length = 0;
  std::size_t data = 0;
  std::size_t terminator = 0;
};

struct PoolBuild {
  Blob bytes;
  std::size_t string_offset_table = 0;
  std::size_t strings_start_field = 0;
  std::size_t first_span_name = 0;
  std::size_t first_span_first = 0;
  std::size_t first_span_last = 0;
  std::size_t first_span_terminator = 0;
  std::vector<StringLocation> locations;
};

struct TypeBuild {
  Blob bytes;
  std::size_t first_key_index = 0;
};

struct PackageBuild {
  Blob bytes;
  std::size_t type_chunk_offset = 0;
  std::size_t first_key_index = 0;
};

struct Fixture {
  Blob bytes;
  std::size_t package_offset = 0;
  std::size_t string_offset_table = 0;
  std::size_t strings_start_field = 0;
  std::size_t first_span_name = 0;
  std::size_t first_span_first = 0;
  std::size_t first_span_last = 0;
  std::size_t first_span_terminator = 0;
  std::size_t first_key_index = 0;
  StringLocation first_string;
};

int g_failures = 0;

void Check(bool condition, const char* expression, int line) {
  if (!condition) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expression) Check((expression), #expression, __LINE__)

void PutU8(Blob& blob, std::uint8_t value) {
  blob.push_back(value);
}

void PutU16(Blob& blob, std::uint16_t value) {
  blob.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  blob.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void PutU32(Blob& blob, std::uint32_t value) {
  blob.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  blob.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
  blob.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
  blob.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

void WriteU8(Blob& blob, std::size_t offset, std::uint8_t value) {
  blob[offset] = value;
}

void WriteU16(Blob& blob, std::size_t offset, std::uint16_t value) {
  blob[offset] = static_cast<std::uint8_t>(value & 0xFFU);
  blob[offset + 1U] =
      static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void WriteU32(Blob& blob, std::size_t offset, std::uint32_t value) {
  blob[offset] = static_cast<std::uint8_t>(value & 0xFFU);
  blob[offset + 1U] =
      static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  blob[offset + 2U] =
      static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
  blob[offset + 3U] =
      static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void Append(Blob& destination, const Blob& source) {
  destination.insert(destination.end(), source.begin(), source.end());
}

std::size_t Append(Blob& destination, const Blob& source,
                   std::size_t& copied_at) {
  copied_at = destination.size();
  Append(destination, source);
  return copied_at;
}

void Align4(Blob& blob) {
  while ((blob.size() & 3U) != 0U) {
    PutU8(blob, 0U);
  }
}

void EncodeUtf8Length(Blob& blob, std::uint32_t length) {
  if (length < 0x80U) {
    PutU8(blob, static_cast<std::uint8_t>(length));
    return;
  }
  PutU8(blob, static_cast<std::uint8_t>(0x80U | (length & 0x7FU)));
  PutU8(blob, static_cast<std::uint8_t>(length >> 7U));
}

void EncodeUtf16Length(Blob& blob, std::uint32_t length) {
  if (length < 0x8000U) {
    PutU16(blob, static_cast<std::uint16_t>(length));
    return;
  }
  PutU16(blob, static_cast<std::uint16_t>(0x8000U | (length & 0x7FFFU)));
  PutU16(blob, static_cast<std::uint16_t>(length >> 15U));
}

PoolBuild BuildStringPool(const std::vector<std::string>& strings,
                          bool utf8, bool with_style) {
  PoolBuild build;
  Blob& out = build.bytes;
  const std::uint32_t string_count =
      static_cast<std::uint32_t>(strings.size());
  const std::uint32_t style_count = with_style ? 1U : 0U;

  PutU16(out, arsc_guard::kResStringPoolType);
  PutU16(out, 28U);
  const std::size_t size_field = out.size();
  PutU32(out, 0U);
  PutU32(out, string_count);
  PutU32(out, style_count);
  PutU32(out, utf8 ? arsc_guard::kUtf8Flag : 0U);
  build.strings_start_field = out.size();
  PutU32(out, 0U);
  const std::size_t styles_start_field = out.size();
  PutU32(out, 0U);

  build.string_offset_table = out.size();
  for (std::uint32_t i = 0; i < string_count; ++i) {
    PutU32(out, 0U);
  }
  const std::size_t style_offset_table = out.size();
  for (std::uint32_t i = 0; i < style_count; ++i) {
    PutU32(out, 0U);
  }

  const std::size_t strings_start = out.size();
  WriteU32(out, build.strings_start_field,
           static_cast<std::uint32_t>(strings_start));

  build.locations.resize(static_cast<std::size_t>(string_count));
  for (std::uint32_t i = 0; i < string_count; ++i) {
    StringLocation& location =
        build.locations[static_cast<std::size_t>(i)];
    location.prefix = out.size();
    const std::string& text = strings[static_cast<std::size_t>(i)];
    const std::uint32_t char_length =
        static_cast<std::uint32_t>(text.size());
    const std::uint32_t byte_length =
        static_cast<std::uint32_t>(text.size());

    if (utf8) {
      location.char_length = out.size();
      EncodeUtf8Length(out, char_length);
      location.byte_length = out.size();
      EncodeUtf8Length(out, byte_length);
      location.data = out.size();
      for (const char character : text) {
        PutU8(out, static_cast<std::uint8_t>(character));
      }
      location.terminator = out.size();
      PutU8(out, 0U);
    } else {
      location.char_length = out.size();
      EncodeUtf16Length(out, char_length);
      location.byte_length = out.size();
      location.data = out.size();
      for (const char character : text) {
        PutU16(out, static_cast<std::uint16_t>(
                       static_cast<std::uint8_t>(character)));
      }
      location.terminator = out.size();
      PutU16(out, 0U);
    }
    WriteU32(out, build.string_offset_table +
                       static_cast<std::size_t>(i) * 4U,
             static_cast<std::uint32_t>(location.prefix - strings_start));
  }

  if (with_style) {
    Align4(out);
    const std::size_t styles_start = out.size();
    WriteU32(out, styles_start_field,
             static_cast<std::uint32_t>(styles_start));
    WriteU32(out, style_offset_table, 0U);
    build.first_span_name = out.size();
    PutU32(out, 1U);
    build.first_span_first = out.size();
    PutU32(out, 1U);
    build.first_span_last = out.size();
    PutU32(out, 3U);
    build.first_span_terminator = out.size();
    PutU32(out, arsc_guard::kStringPoolSpanEnd);
  }

  Align4(out);
  WriteU32(out, size_field, static_cast<std::uint32_t>(out.size()));
  return build;
}

Blob BuildTypeSpec(std::uint8_t id, std::uint32_t entry_count) {
  Blob out;
  PutU16(out, arsc_guard::kResTableTypeSpecType);
  PutU16(out, 16U);
  const std::size_t size_field = out.size();
  PutU32(out, 0U);
  PutU8(out, id);
  PutU8(out, 0U);
  PutU16(out, 0U);
  PutU32(out, entry_count);
  for (std::uint32_t i = 0; i < entry_count; ++i) {
    PutU32(out, 0U);
  }
  WriteU32(out, size_field, static_cast<std::uint32_t>(out.size()));
  return out;
}

TypeBuild BuildType(std::uint8_t id) {
  TypeBuild build;
  Blob& out = build.bytes;
  const std::uint32_t entry_count = 2U;
  const std::uint32_t config_size = 4U;
  const std::uint16_t header_size =
      static_cast<std::uint16_t>(20U + config_size);

  PutU16(out, arsc_guard::kResTableTypeType);
  PutU16(out, header_size);
  const std::size_t size_field = out.size();
  PutU32(out, 0U);
  PutU8(out, id);
  PutU8(out, 0U);
  PutU16(out, 0U);
  PutU32(out, entry_count);
  const std::size_t entries_start_field = out.size();
  PutU32(out, 0U);
  PutU32(out, config_size);

  const std::size_t entries_offset_table = out.size();
  PutU32(out, 0U);
  PutU32(out, 0U);
  const std::size_t entries_start = out.size();
  WriteU32(out, entries_start_field,
           static_cast<std::uint32_t>(entries_start));

  PutU16(out, 8U);
  PutU16(out, 0U);
  PutU32(out, 0U);
  build.first_key_index = out.size() - 4U;
  PutU16(out, 8U);
  PutU8(out, 0U);
  PutU8(out, arsc_guard::kResValueTypeString);
  PutU32(out, 0U);

  const std::size_t second_entry = out.size() - entries_start;
  WriteU32(out, entries_offset_table + 4U,
           static_cast<std::uint32_t>(second_entry));

  PutU16(out, 16U);
  PutU16(out, arsc_guard::kResTableEntryFlagComplex);
  PutU32(out, 1U);
  PutU32(out, 0U);
  PutU32(out, 2U);
  PutU32(out, 0x01000000U);
  PutU16(out, 8U);
  PutU8(out, 0U);
  PutU8(out, arsc_guard::kResValueTypeString);
  PutU32(out, 1U);
  PutU32(out, 0x01000001U);
  PutU16(out, 8U);
  PutU8(out, 0U);
  PutU8(out, 0x10U);
  PutU32(out, 42U);

  Align4(out);
  WriteU32(out, size_field, static_cast<std::uint32_t>(out.size()));
  return build;
}

PackageBuild BuildPackage(bool utf8, bool duplicate_type) {
  PackageBuild build;
  Blob& out = build.bytes;
  const std::uint32_t package_id = 0x7FU;

  PutU16(out, arsc_guard::kResTablePackageType);
  PutU16(out, 288U);
  const std::size_t package_size_field = out.size();
  PutU32(out, 0U);
  PutU32(out, package_id);
  for (std::uint32_t i = 0; i < 128U; ++i) {
    PutU16(out, 0U);
  }
  const std::size_t type_strings_field = out.size();
  PutU32(out, 0U);
  PutU32(out, 0U);
  const std::size_t key_strings_field = out.size();
  PutU32(out, 0U);
  PutU32(out, 0U);
  PutU32(out, 0U);

  const std::string package_name = "com.example";
  for (std::size_t i = 0; i < package_name.size(); ++i) {
    WriteU16(out, 12U + i * 2U,
             static_cast<std::uint16_t>(
                 static_cast<std::uint8_t>(package_name[i])));
  }

  std::size_t type_pool_offset = 0U;
  PoolBuild type_pool = BuildStringPool({"string"}, utf8, false);
  Append(out, type_pool.bytes, type_pool_offset);
  std::size_t key_pool_offset = 0U;
  PoolBuild key_pool = BuildStringPool({"app_name", "icon"}, utf8, false);
  Append(out, key_pool.bytes, key_pool_offset);
  WriteU32(out, type_strings_field,
           static_cast<std::uint32_t>(type_pool_offset));
  WriteU32(out, key_strings_field,
           static_cast<std::uint32_t>(key_pool_offset));

  Append(out, BuildTypeSpec(1U, 2U));
  build.type_chunk_offset = out.size();
  TypeBuild type = BuildType(1U);
  build.first_key_index =
      build.type_chunk_offset + type.first_key_index;
  Append(out, type.bytes);
  if (duplicate_type) {
    Append(out, type.bytes);
  }

  Align4(out);
  WriteU32(out, package_size_field,
           static_cast<std::uint32_t>(out.size()));
  return build;
}

Fixture BuildFixture(bool utf8, bool duplicate_type) {
  Fixture fixture;
  Blob& out = fixture.bytes;
  PutU16(out, arsc_guard::kResTableType);
  PutU16(out, 12U);
  const std::size_t size_field = out.size();
  PutU32(out, 0U);
  PutU32(out, 1U);

  PoolBuild global =
      BuildStringPool({"hello", "world", "styled"}, utf8, true);
  const std::size_t global_offset = out.size();
  Append(out, global.bytes);

  fixture.string_offset_table =
      global_offset + global.string_offset_table;
  fixture.strings_start_field =
      global_offset + global.strings_start_field;
  fixture.first_span_name = global_offset + global.first_span_name;
  fixture.first_span_first = global_offset + global.first_span_first;
  fixture.first_span_last = global_offset + global.first_span_last;
  fixture.first_span_terminator =
      global_offset + global.first_span_terminator;
  fixture.first_string = global.locations.front();
  fixture.first_string.prefix = global_offset + fixture.first_string.prefix;
  fixture.first_string.char_length =
      global_offset + fixture.first_string.char_length;
  fixture.first_string.byte_length =
      global_offset + fixture.first_string.byte_length;
  fixture.first_string.data =
      global_offset + fixture.first_string.data;
  fixture.first_string.terminator =
      global_offset + fixture.first_string.terminator;

  fixture.package_offset = out.size();
  PackageBuild package = BuildPackage(utf8, duplicate_type);
  fixture.first_key_index =
      fixture.package_offset + package.first_key_index;
  Append(out, package.bytes);

  WriteU32(out, size_field, static_cast<std::uint32_t>(out.size()));
  return fixture;
}

void ExpectOk(const arsc_guard::ParseResult& result, const char* label) {
  if (!result.ok) {
    std::fprintf(stderr, "FAIL %s: %d at %llu: %s\n", label,
                 static_cast<int>(result.error.code),
                 static_cast<unsigned long long>(result.error.offset),
                 result.error.message.c_str());
    ++g_failures;
  }
  CHECK(result.ok);
}

void ExpectError(const arsc_guard::ParseResult& result,
                 arsc_guard::ErrorCode expected, const char* label) {
  if (result.ok || result.error.code != expected) {
    std::fprintf(stderr, "FAIL %s: expected %d, got %d at %llu: %s\n",
                 label, static_cast<int>(expected),
                 static_cast<int>(result.error.code),
                 static_cast<unsigned long long>(result.error.offset),
                 result.error.message.c_str());
    ++g_failures;
  }
  CHECK(!result.ok);
  CHECK(result.error.code == expected);
}

void VerifyValidFixture(const Fixture& fixture, bool utf8,
                        const char* label) {
  const arsc_guard::ParseResult result =
      arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size());
  ExpectOk(result, label);
  if (!result.ok) {
    return;
  }

  CHECK(result.table.global_strings.utf8 == utf8);
  CHECK(result.table.global_strings.string_count == 3U);
  CHECK(result.table.global_strings.style_count == 1U);
  CHECK(result.table.global_strings.strings.size() == 3U);
  CHECK(result.table.global_strings.strings[0] == "hello");
  CHECK(result.table.global_strings.strings[1] == "world");
  CHECK(result.table.global_strings.strings[2] == "styled");
  CHECK(result.table.global_strings.spans.size() == 1U);
  CHECK(result.table.global_strings.spans[0].name_index == 1U);
  CHECK(result.table.global_strings.spans[0].first_char == 1U);
  CHECK(result.table.global_strings.spans[0].last_char == 3U);

  CHECK(result.table.packages.size() == 1U);
  const arsc_guard::PackageInfo& package = result.table.packages[0];
  CHECK(package.id == 0x7FU);
  CHECK(package.name == "com.example");
  CHECK(package.type_strings.strings.size() == 1U);
  CHECK(package.type_strings.strings[0] == "string");
  CHECK(package.key_strings.strings.size() == 2U);
  CHECK(package.key_strings.strings[0] == "app_name");
  CHECK(package.key_strings.strings[1] == "icon");
  CHECK(package.type_specs.size() == 1U);
  CHECK(package.type_specs[0].id == 1U);
  CHECK(package.type_specs[0].entry_count == 2U);
  CHECK(package.type_specs[0].flags.size() == 2U);

  CHECK(package.types.size() == 1U);
  const arsc_guard::TypeInfo& type = package.types[0];
  CHECK(type.id == 1U);
  CHECK(type.entry_count == 2U);
  CHECK(type.config.size() == 4U);
  CHECK(type.entries.size() == 2U);
  CHECK(type.entries[0].key_index == 0U);
  CHECK(!type.entries[0].complex);
  CHECK(type.entries[0].value.data_type == arsc_guard::kResValueTypeString);
  CHECK(type.entries[0].value.data == 0U);
  CHECK(type.entries[1].complex);
  CHECK(type.entries[1].key_index == 1U);
  CHECK(type.entries[1].maps.size() == 2U);
  CHECK(type.entries[1].maps[0].value.data_type ==
        arsc_guard::kResValueTypeString);
  CHECK(type.entries[1].maps[0].value.data == 1U);
  CHECK(type.entries[1].maps[1].value.data == 42U);
}

void TestValidUtf8() {
  Fixture fixture = BuildFixture(true, false);
  VerifyValidFixture(fixture, true, "valid utf8");
}

void TestValidUtf16() {
  Fixture fixture = BuildFixture(false, false);
  VerifyValidFixture(fixture, false, "valid utf16");
}

void TestStringOffsetOutOfBounds() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.string_offset_table, 0xFFFFFF00U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kStringOffsetOutOfBounds,
              "string offset out of bounds");
}

void TestOffsetTableOverlapsStrings() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.strings_start_field, 28U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidStringPoolLayout,
              "offset table overlaps stringsStart");
}

void TestMissingUtf8Terminator() {
  Fixture fixture = BuildFixture(true, false);
  WriteU8(fixture.bytes, fixture.first_string.terminator, 'X');
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kMissingStringTerminator,
              "missing utf8 terminator");
}

void TestMissingUtf16Terminator() {
  Fixture fixture = BuildFixture(false, false);
  WriteU16(fixture.bytes, fixture.first_string.terminator, 0x0041U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kMissingStringTerminator,
              "missing utf16 terminator");
}

void TestUtf8LengthPrefixOverflow() {
  Fixture fixture = BuildFixture(true, false);
  WriteU8(fixture.bytes, fixture.first_string.byte_length, 0xFFU);
  WriteU8(fixture.bytes, fixture.first_string.byte_length + 1U, 0x7FU);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidStringLengthPrefix,
              "utf8 byte-length prefix overflow");
}

void TestUtf8ForgedCharacterLength() {
  Fixture fixture = BuildFixture(true, false);
  WriteU8(fixture.bytes, fixture.first_string.char_length, 4U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidStringLengthPrefix,
              "utf8 forged character length");
}

void TestInvalidUtf8Sequence() {
  Fixture fixture = BuildFixture(true, false);
  WriteU8(fixture.bytes, fixture.first_string.data, 0xFFU);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidUtf8String,
              "invalid utf8 sequence");
}

void TestUtf16LengthPrefixOverflow() {
  Fixture fixture = BuildFixture(false, false);
  WriteU16(fixture.bytes, fixture.first_string.char_length, 0xFFFFU);
  WriteU16(fixture.bytes, fixture.first_string.char_length + 2U, 0x0001U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidStringLengthPrefix,
              "utf16 length prefix overflow");
}

void TestInvalidUtf16Surrogate() {
  Fixture fixture = BuildFixture(false, false);
  WriteU16(fixture.bytes, fixture.first_string.data, 0xD800U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidUtf16String,
              "invalid utf16 surrogate");
}

void TestStyleSpanStringIndex() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.first_span_name, 3U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidStyleSpanReference,
              "style span string index");
}

void TestStyleSpanRange() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.first_span_first, 4U);
  WriteU32(fixture.bytes, fixture.first_span_last, 3U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidStyleSpanReference,
              "style span range");
}

void TestStyleSpanTermination() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.first_span_terminator, 0U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kStyleSpanWithoutTerminator,
              "style span termination");
}

void TestInvalidKeyIndex() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.first_key_index, 2U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidKeyIndex,
              "invalid key index");
}

void TestDuplicateTypeConfig() {
  Fixture fixture = BuildFixture(true, true);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kDuplicateTypeConfig,
              "duplicate type config");
}

void TestChunkOutOfBounds() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, fixture.package_offset + 4U, 0xFFFFFFF0U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kChunkOutOfBounds,
              "package chunk out of bounds");
}

void TestHiddenTrailingPayload() {
  Fixture fixture = BuildFixture(true, false);
  fixture.bytes.push_back(0xA5U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kHiddenTrailingData,
              "hidden trailing payload");
}

void TestInvalidPackageCount() {
  Fixture fixture = BuildFixture(true, false);
  WriteU32(fixture.bytes, 8U, 0U);
  ExpectError(arsc_guard::Parse(fixture.bytes.data(), fixture.bytes.size()),
              arsc_guard::ErrorCode::kInvalidPackageCount,
              "invalid package count");
}

void TestNullInput() {
  ExpectError(arsc_guard::Parse(nullptr, 0U),
              arsc_guard::ErrorCode::kNullInput, "null input");
}

}  // namespace

int main() {
  TestValidUtf8();
  TestValidUtf16();
  TestStringOffsetOutOfBounds();
  TestOffsetTableOverlapsStrings();
  TestMissingUtf8Terminator();
  TestMissingUtf16Terminator();
  TestUtf8LengthPrefixOverflow();
  TestUtf8ForgedCharacterLength();
  TestInvalidUtf8Sequence();
  TestUtf16LengthPrefixOverflow();
  TestInvalidUtf16Surrogate();
  TestStyleSpanStringIndex();
  TestStyleSpanRange();
  TestStyleSpanTermination();
  TestInvalidKeyIndex();
  TestDuplicateTypeConfig();
  TestChunkOutOfBounds();
  TestHiddenTrailingPayload();
  TestInvalidPackageCount();
  TestNullInput();

  if (g_failures != 0) {
    std::fprintf(stderr, "%d test assertion(s) failed\n", g_failures);
    return 1;
  }
  std::printf("all ARSC guard tests passed\n");
  return 0;
}
