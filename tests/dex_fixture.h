#ifndef DEXAUDIT_TEST_DEX_FIXTURE_H
#define DEXAUDIT_TEST_DEX_FIXTURE_H

#include "dexaudit/dex_audit.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace testdex {

inline constexpr std::size_t kHeaderSize = 112U;
inline constexpr std::size_t kMapItemBytes = 12U;

struct Fixture {
  std::vector<std::uint8_t> bytes;
  std::size_t map_off{0U};
  std::size_t string_data_off{0U};
  std::size_t type_list_off{0U};
  std::size_t class_data_off{0U};
  std::size_t code_off{0U};
  std::vector<std::pair<std::uint16_t, std::size_t>> map_entries;

  std::size_t map_entry(std::uint16_t type) const {
    for (const auto& entry : map_entries) {
      if (entry.first == type) {
        return entry.second;
      }
    }
    throw std::runtime_error("map type not present in fixture");
  }
};

inline std::size_t align4(std::size_t value) {
  return (value + 3U) & ~static_cast<std::size_t>(3U);
}

inline void write_u16(std::vector<std::uint8_t>& buffer, std::size_t offset,
                      std::uint16_t value) {
  if (offset + 2U > buffer.size()) {
    throw std::runtime_error("fixture write outside buffer");
  }
  buffer[offset] = static_cast<std::uint8_t>(value & 0xffU);
  buffer[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

inline void write_u32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                      std::uint32_t value) {
  if (offset + 4U > buffer.size()) {
    throw std::runtime_error("fixture write outside buffer");
  }
  buffer[offset] = static_cast<std::uint8_t>(value & 0xffU);
  buffer[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
  buffer[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
  buffer[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

inline std::vector<std::uint8_t> encode_uleb(std::uint32_t value) {
  std::vector<std::uint8_t> output;
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fU);
    value >>= 7U;
    if (value != 0U) {
      byte = static_cast<std::uint8_t>(byte | 0x80U);
    }
    output.push_back(byte);
  } while (value != 0U);
  return output;
}

inline void append_uleb(std::vector<std::uint8_t>& buffer, std::uint32_t value) {
  const std::vector<std::uint8_t> encoded = encode_uleb(value);
  buffer.insert(buffer.end(), encoded.begin(), encoded.end());
}

inline void append_string_data(std::vector<std::uint8_t>& buffer, const std::string& text) {
  append_uleb(buffer, static_cast<std::uint32_t>(text.size()));
  buffer.insert(buffer.end(), text.begin(), text.end());
  buffer.push_back(0U);
}

inline std::size_t class_data_length(std::uint32_t code_off) {
  return 4U + 2U + 1U + 1U + encode_uleb(code_off).size();
}

inline void append_class_data(std::vector<std::uint8_t>& buffer, std::uint32_t code_off) {
  buffer.push_back(0U);
  buffer.push_back(1U);
  buffer.push_back(1U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(2U);
  buffer.push_back(0U);
  buffer.push_back(1U);
  append_uleb(buffer, code_off);
}

inline void append_code_item(std::vector<std::uint8_t>& buffer) {
  buffer.push_back(2U);
  buffer.push_back(0U);
  buffer.push_back(1U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(1U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(1U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0x0eU);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(1U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(0U);
  buffer.push_back(1U);
  buffer.push_back(1U);
  buffer.push_back(3U);
  buffer.push_back(0U);
}

inline void refresh_hashes(std::vector<std::uint8_t>& bytes) {
  if (bytes.size() < 32U) {
    throw std::runtime_error("fixture cannot hash a tiny DEX");
  }
  bytes[8U] = 0U;
  bytes[9U] = 0U;
  bytes[10U] = 0U;
  bytes[11U] = 0U;
  const dexaudit::Sha1Digest digest =
      dexaudit::sha1(bytes.data() + 32U, bytes.size() - 32U);
  std::copy(digest.bytes.begin(), digest.bytes.end(), bytes.begin() + 12);
  write_u32(bytes, 8U, dexaudit::adler32(bytes.data() + 12U, bytes.size() - 12U));
}

inline void refresh_checksum(std::vector<std::uint8_t>& bytes) {
  write_u32(bytes, 8U, dexaudit::adler32(bytes.data() + 12U, bytes.size() - 12U));
}

inline Fixture make_dex(std::uint16_t version = 35U) {
  if (version < 35U || version > 41U) {
    throw std::runtime_error("unsupported fixture version");
  }

  const std::vector<std::string> strings = {
      "I", "Ldemo/Other;", "Ldemo/Sample;", "Ljava/lang/Object;",
      "V", "run", "value"};

  const std::size_t string_ids_off = kHeaderSize;
  const std::size_t type_ids_off = string_ids_off + strings.size() * 4U;
  const std::size_t proto_ids_off = type_ids_off + 5U * 4U;
  const std::size_t field_ids_off = proto_ids_off + 1U * 12U;
  const std::size_t method_ids_off = field_ids_off + 1U * 8U;
  const std::size_t class_defs_off = method_ids_off + 1U * 8U;
  const std::size_t data_off = class_defs_off + 1U * 32U;
  if (data_off != 220U) {
    throw std::runtime_error("unexpected fixture fixed-table layout");
  }

  Fixture fixture;
  fixture.bytes.assign(data_off, 0U);

  std::vector<std::uint32_t> string_offsets;
  for (const std::string& text : strings) {
    string_offsets.push_back(static_cast<std::uint32_t>(fixture.bytes.size()));
    append_string_data(fixture.bytes, text);
  }
  fixture.string_data_off = string_offsets.front();

  while ((fixture.bytes.size() % 4U) != 0U) {
    fixture.bytes.push_back(0U);
  }
  fixture.type_list_off = fixture.bytes.size();
  fixture.bytes.push_back(1U);
  fixture.bytes.push_back(0U);
  fixture.bytes.push_back(0U);
  fixture.bytes.push_back(0U);
  fixture.bytes.push_back(1U);
  fixture.bytes.push_back(0U);

  while ((fixture.bytes.size() % 4U) != 0U) {
    fixture.bytes.push_back(0U);
  }
  fixture.class_data_off = fixture.bytes.size();
  const std::uint32_t predicted_code =
      static_cast<std::uint32_t>(align4(fixture.class_data_off + class_data_length(400U)));
  append_class_data(fixture.bytes, predicted_code);
  while ((fixture.bytes.size() % 4U) != 0U) {
    fixture.bytes.push_back(0U);
  }
  fixture.code_off = fixture.bytes.size();
  if (fixture.code_off != static_cast<std::size_t>(predicted_code)) {
    throw std::runtime_error("fixture code offset prediction failed");
  }
  append_code_item(fixture.bytes);

  while ((fixture.bytes.size() % 4U) != 0U) {
    fixture.bytes.push_back(0U);
  }
  fixture.map_off = fixture.bytes.size();

  struct MapEntry {
    std::uint16_t type;
    std::uint32_t size;
    std::uint32_t offset;
  };
  const std::array<MapEntry, 12U> entries = {{
      {0x0000U, 1U, 0U},
      {0x0001U, static_cast<std::uint32_t>(strings.size()),
       static_cast<std::uint32_t>(string_ids_off)},
      {0x0002U, 5U, static_cast<std::uint32_t>(type_ids_off)},
      {0x0003U, 1U, static_cast<std::uint32_t>(proto_ids_off)},
      {0x0004U, 1U, static_cast<std::uint32_t>(field_ids_off)},
      {0x0005U, 1U, static_cast<std::uint32_t>(method_ids_off)},
      {0x0006U, 1U, static_cast<std::uint32_t>(class_defs_off)},
      {0x0007U, static_cast<std::uint32_t>(strings.size()),
       static_cast<std::uint32_t>(fixture.string_data_off)},
      {0x0008U, 1U, static_cast<std::uint32_t>(fixture.type_list_off)},
      {0x000bU, 1U, static_cast<std::uint32_t>(fixture.class_data_off)},
      {0x000cU, 1U, static_cast<std::uint32_t>(fixture.code_off)},
      {0x1000U, 1U, static_cast<std::uint32_t>(fixture.map_off)},
  }};

  fixture.bytes.resize(fixture.map_off + 4U + entries.size() * kMapItemBytes, 0U);
  write_u32(fixture.bytes, fixture.map_off, static_cast<std::uint32_t>(entries.size()));
  for (std::size_t index = 0U; index < entries.size(); ++index) {
    const std::size_t entry_offset =
        fixture.map_off + 4U + index * kMapItemBytes;
    write_u16(fixture.bytes, entry_offset, entries[index].type);
    write_u16(fixture.bytes, entry_offset + 2U, 0U);
    write_u32(fixture.bytes, entry_offset + 4U, entries[index].size);
    write_u32(fixture.bytes, entry_offset + 8U, entries[index].offset);
    fixture.map_entries.emplace_back(entries[index].type, entry_offset);
  }

  const std::array<char, 8U> magic = {'d', 'e', 'x', '\n',
                                      static_cast<char>('0' + (version / 100U)),
                                      static_cast<char>('0' + ((version / 10U) % 10U)),
                                      static_cast<char>('0' + (version % 10U)), '\0'};
  std::copy(magic.begin(), magic.end(), fixture.bytes.begin());
  write_u32(fixture.bytes, 32U, static_cast<std::uint32_t>(fixture.bytes.size()));
  write_u32(fixture.bytes, 36U, static_cast<std::uint32_t>(kHeaderSize));
  write_u32(fixture.bytes, 40U, dexaudit::kDexEndianTag);
  write_u32(fixture.bytes, 44U, 0U);
  write_u32(fixture.bytes, 48U, 0U);
  write_u32(fixture.bytes, 52U, static_cast<std::uint32_t>(fixture.map_off));
  write_u32(fixture.bytes, 56U, static_cast<std::uint32_t>(strings.size()));
  write_u32(fixture.bytes, 60U, static_cast<std::uint32_t>(string_ids_off));
  write_u32(fixture.bytes, 64U, 5U);
  write_u32(fixture.bytes, 68U, static_cast<std::uint32_t>(type_ids_off));
  write_u32(fixture.bytes, 72U, 1U);
  write_u32(fixture.bytes, 76U, static_cast<std::uint32_t>(proto_ids_off));
  write_u32(fixture.bytes, 80U, 1U);
  write_u32(fixture.bytes, 84U, static_cast<std::uint32_t>(field_ids_off));
  write_u32(fixture.bytes, 88U, 1U);
  write_u32(fixture.bytes, 92U, static_cast<std::uint32_t>(method_ids_off));
  write_u32(fixture.bytes, 96U, 1U);
  write_u32(fixture.bytes, 100U, static_cast<std::uint32_t>(class_defs_off));
  write_u32(fixture.bytes, 104U,
            static_cast<std::uint32_t>(fixture.bytes.size() - data_off));
  write_u32(fixture.bytes, 108U, static_cast<std::uint32_t>(data_off));

  for (std::size_t index = 0U; index < strings.size(); ++index) {
    write_u32(fixture.bytes, string_ids_off + index * 4U, string_offsets[index]);
  }
  const std::array<std::uint32_t, 5U> type_descriptors = {0U, 1U, 2U, 3U, 4U};
  for (std::size_t index = 0U; index < type_descriptors.size(); ++index) {
    write_u32(fixture.bytes, type_ids_off + index * 4U, type_descriptors[index]);
  }
  write_u32(fixture.bytes, proto_ids_off, 4U);
  write_u32(fixture.bytes, proto_ids_off + 4U, 4U);
  write_u32(fixture.bytes, proto_ids_off + 8U, 0U);
  write_u16(fixture.bytes, field_ids_off, 2U);
  write_u16(fixture.bytes, field_ids_off + 2U, 0U);
  write_u32(fixture.bytes, field_ids_off + 4U, 6U);
  write_u16(fixture.bytes, method_ids_off, 2U);
  write_u16(fixture.bytes, method_ids_off + 2U, 0U);
  write_u32(fixture.bytes, method_ids_off + 4U, 5U);
  write_u32(fixture.bytes, class_defs_off, 2U);
  write_u32(fixture.bytes, class_defs_off + 4U, 1U);
  write_u32(fixture.bytes, class_defs_off + 8U, 3U);
  write_u32(fixture.bytes, class_defs_off + 12U,
            static_cast<std::uint32_t>(fixture.type_list_off));
  write_u32(fixture.bytes, class_defs_off + 16U, 0xffffffffU);
  write_u32(fixture.bytes, class_defs_off + 20U, 0U);
  write_u32(fixture.bytes, class_defs_off + 24U,
            static_cast<std::uint32_t>(fixture.class_data_off));
  write_u32(fixture.bytes, class_defs_off + 28U, 0U);

  refresh_hashes(fixture.bytes);
  return fixture;
}

}  // namespace testdex

#endif
