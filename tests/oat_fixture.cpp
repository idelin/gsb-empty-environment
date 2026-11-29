#include "oat_fixture.hpp"

#include "oat_audit/oat_audit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oat_test {
namespace {

constexpr std::uint32_t kElfPfX = 0x1U;
constexpr std::uint32_t kElfPfW = 0x2U;
constexpr std::uint32_t kElfPfR = 0x4U;
constexpr std::uint32_t kElfShfWrite = 0x1U;
constexpr std::uint32_t kElfShfAlloc = 0x2U;
constexpr std::uint32_t kElfShfExecInstr = 0x4U;
constexpr std::uint32_t kElfShtProgBits = 1U;
constexpr std::uint32_t kElfShtStrtab = 3U;
constexpr std::uint32_t kElfShtDynsym = 11U;

[[nodiscard]] std::uint64_t Align4(std::uint64_t value) noexcept {
  return (value + 3U) & ~static_cast<std::uint64_t>(3U);
}

void AppendKeyValue(std::string& store, std::string_view key,
                    std::string_view value) {
  store.append(key.data(), key.size());
  store.push_back('\0');
  store.append(value.data(), value.size());
  store.push_back('\0');
}

void WriteBytes(std::vector<std::uint8_t>& image, std::uint64_t offset,
                std::string_view value) {
  for (std::size_t i = 0; i < value.size(); ++i) {
    image[static_cast<std::size_t>(offset) + i] =
        static_cast<std::uint8_t>(value[i]);
  }
}

void WriteZeros(std::vector<std::uint8_t>& image, std::uint64_t offset,
                std::uint64_t size) {
  std::fill(
      image.begin() + static_cast<std::ptrdiff_t>(offset),
      image.begin() + static_cast<std::ptrdiff_t>(offset + size),
      static_cast<std::uint8_t>(0U));
}

void WriteSection(std::vector<std::uint8_t>& image, std::size_t index,
                  std::uint32_t name, std::uint32_t type,
                  std::uint64_t flags, std::uint64_t address,
                  std::uint64_t offset, std::uint64_t size,
                  std::uint32_t link, std::uint32_t info,
                  std::uint64_t alignment, std::uint64_t entry_size) {
  const std::uint64_t base =
      kSectionHeaderOffset + static_cast<std::uint64_t>(index) * 64U;
  WriteU32(image, base, name);
  WriteU32(image, base + 4U, type);
  WriteU64(image, base + 8U, flags);
  WriteU64(image, base + 16U, address);
  WriteU64(image, base + 24U, offset);
  WriteU64(image, base + 32U, size);
  WriteU32(image, base + 40U, link);
  WriteU32(image, base + 44U, info);
  WriteU64(image, base + 48U, alignment);
  WriteU64(image, base + 56U, entry_size);
}

void WriteProgramHeader(std::vector<std::uint8_t>& image, std::size_t index,
                        std::uint32_t type, std::uint32_t flags,
                        std::uint64_t offset, std::uint64_t address,
                        std::uint64_t file_size,
                        std::uint64_t memory_size) {
  const std::uint64_t base =
      kProgramHeaderOffset + static_cast<std::uint64_t>(index) * 56U;
  WriteU32(image, base, type);
  WriteU32(image, base + 4U, flags);
  WriteU64(image, base + 8U, offset);
  WriteU64(image, base + 16U, address);
  WriteU64(image, base + 24U, address);
  WriteU64(image, base + 32U, file_size);
  WriteU64(image, base + 40U, memory_size);
  WriteU64(image, base + 48U, 0x1000U);
}

void WriteSymbol(std::vector<std::uint8_t>& image, std::size_t index,
                 std::uint32_t name_offset, std::uint16_t section_index,
                 std::uint64_t value, std::uint64_t size) {
  const std::uint64_t base =
      kDynsymOffset + static_cast<std::uint64_t>(index) * 24U;
  WriteU32(image, base, name_offset);
  image[static_cast<std::size_t>(base + 4U)] = 0x11U;
  WriteU16(image, base + 6U, section_index);
  WriteU64(image, base + 8U, value);
  WriteU64(image, base + 16U, size);
}

void WriteUleb128(std::vector<std::uint8_t>& image, std::uint64_t& offset,
                  std::uint32_t value) {
  do {
    std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fU);
    value >>= 7U;
    if (value != 0U) {
      byte = static_cast<std::uint8_t>(byte | 0x80U);
    }
    image[static_cast<std::size_t>(offset)] = byte;
    ++offset;
  } while (value != 0U);
}

void WriteElfHeaders(std::vector<std::uint8_t>& image,
                     const FixtureConfig& config) {
  image[0] = 0x7fU;
  image[1] = static_cast<std::uint8_t>('E');
  image[2] = static_cast<std::uint8_t>('L');
  image[3] = static_cast<std::uint8_t>('F');
  image[4] = 2U;
  image[5] = 1U;
  image[6] = 1U;
  WriteU16(image, 16U, 3U);
  WriteU16(image, 18U, 183U);
  WriteU32(image, 20U, 1U);
  WriteU64(image, 24U, kOatexecOffset);
  WriteU64(image, 32U, kProgramHeaderOffset);
  WriteU64(image, 40U, kSectionHeaderOffset);
  WriteU16(image, 52U, 64U);
  WriteU16(image, 54U, 56U);
  WriteU16(image, 56U, 2U);
  WriteU16(image, 58U, 64U);
  WriteU16(image, 60U, 6U);
  WriteU16(image, 62U, 3U);

  WriteProgramHeader(image, 0U, 1U, kElfPfR, 0U, 0U, kOatexecOffset,
                     kOatexecOffset);
  const std::uint32_t text_flags =
      kElfPfR | kElfPfX | (config.writable_text_segment ? kElfPfW : 0U);
  WriteProgramHeader(image, 1U, 1U, text_flags, kOatexecOffset,
                     kOatexecOffset,
                     kOatlastwordOffset - kOatexecOffset,
                     kOatlastwordOffset - kOatexecOffset);

  static constexpr std::string_view kDynstr =
      std::string_view("\0oatdata\0oatexec\0oatlastword\0", 29U);
  WriteBytes(image, kDynstrOffset, kDynstr);
  WriteSymbol(image, 0U, 1U, 4U, kOatdataOffset,
              kOatexecOffset - kOatdataOffset);
  WriteSymbol(image, 1U, 9U, 5U, kOatexecOffset,
              kOatlastwordOffset - kOatexecOffset);
  WriteSymbol(image, 2U, 17U, 5U, kOatlastwordOffset, 0U);

  static constexpr std::string_view kShstrtab =
      std::string_view("\0.dynsym\0.dynstr\0.shstrtab\0.oatdata\0.text\0",
                       42U);
  WriteBytes(image, kShstrtabOffset, kShstrtab);
  const std::uint64_t text_section_flags =
      kElfShfAlloc | kElfShfExecInstr |
      (config.writable_text_section ? kElfShfWrite : 0U);
  WriteSection(image, 1U, 1U, kElfShtDynsym, kElfShfAlloc, kDynsymOffset,
               kDynsymOffset, 72U, 2U, 1U, 8U, 24U);
  WriteSection(image, 2U, 9U, kElfShtStrtab, kElfShfAlloc, kDynstrOffset,
               kDynstrOffset, 29U, 0U, 0U, 1U, 0U);
  WriteSection(image, 3U, 17U, kElfShtStrtab, 0U, 0U, kShstrtabOffset,
               42U, 0U, 0U, 1U, 0U);
  WriteSection(image, 4U, 27U, kElfShtProgBits, kElfShfAlloc,
               kOatdataOffset, kOatdataOffset,
               kOatexecOffset - kOatdataOffset, 0U, 0U, 0x1000U, 0U);
  WriteSection(image, 5U, 36U, kElfShtProgBits, text_section_flags,
               kOatexecOffset, kOatexecOffset,
               kOatlastwordOffset - kOatexecOffset, 0U, 0U, 0x1000U, 0U);
}

void WriteDex(std::vector<std::uint8_t>& image, const DexConfig& config,
              std::uint64_t offset) {
  WriteZeros(image, offset, config.dex_size);
  const std::string magic =
      std::string("dex\n") + config.version + std::string(1, '\0');
  WriteBytes(image, offset, magic);
  WriteU32(image, offset + 32U, config.dex_size);
  WriteU32(image, offset + 36U, 0x70U);
  WriteU32(image, offset + 40U, 0x12345678U);
  WriteU32(image, offset + 96U, config.class_count);
  WriteU32(image, offset + 100U, 0x70U);

  std::uint64_t class_data_offset =
      Align4(0x70U + static_cast<std::uint64_t>(config.class_count) * 32U);
  if (class_data_offset + 20U +
          static_cast<std::uint64_t>(config.methods_in_dex) * 15U >
      config.dex_size) {
    return;
  }
  WriteU32(image, offset + 104U,
           config.dex_size - static_cast<std::uint32_t>(class_data_offset));
  WriteU32(image, offset + 108U,
           static_cast<std::uint32_t>(class_data_offset));
  for (std::uint32_t class_index = 0; class_index < config.class_count;
       ++class_index) {
    const std::uint64_t class_def =
        offset + 0x70U + static_cast<std::uint64_t>(class_index) * 32U;
    WriteU32(image, class_def + 24U,
             static_cast<std::uint32_t>(class_data_offset));
  }
  std::uint64_t cursor = offset + class_data_offset;
  WriteUleb128(image, cursor, 0U);
  WriteUleb128(image, cursor, 0U);
  WriteUleb128(image, cursor, config.methods_in_dex);
  WriteUleb128(image, cursor, 0U);
  for (std::uint32_t method = 0; method < config.methods_in_dex; ++method) {
    WriteUleb128(image, cursor, method == 0U ? 0U : 1U);
    WriteUleb128(image, cursor, 1U);
    WriteUleb128(image, cursor, 0U);
  }
}

void FinalizeDex(std::vector<std::uint8_t>& image, std::uint64_t offset,
                 std::uint32_t size) {
  const auto sha = oat_audit::Sha1(
      image.data() + static_cast<std::size_t>(offset + 32U),
      static_cast<std::size_t>(size - 32U));
  for (std::size_t i = 0; i < sha.bytes.size(); ++i) {
    image[static_cast<std::size_t>(offset + 12U) + i] = sha.bytes[i];
  }
  const std::uint32_t adler = oat_audit::Adler32(
      image.data() + static_cast<std::size_t>(offset + 12U),
      static_cast<std::size_t>(size - 12U));
  WriteU32(image, offset + 8U, adler);
}

void WriteOatClass(std::vector<std::uint8_t>& image, std::uint64_t offset,
                   const DexConfig& config) {
  WriteU16(image, offset, config.class_status);
  WriteU16(image, offset + 2U, config.class_type);
  if (config.class_type == 1U) {
    WriteU32(image, offset + 4U, config.bitmap_size);
    WriteU32(image, offset + 8U, config.bitmap);
    for (std::size_t i = 0; i < config.code_offsets.size(); ++i) {
      WriteU32(image, offset + 12U + i * 4U, config.code_offsets[i]);
    }
  } else if (config.class_type == 0U) {
    for (std::size_t i = 0; i < config.code_offsets.size(); ++i) {
      WriteU32(image, offset + 4U + i * 4U, config.code_offsets[i]);
    }
  }
}

}  // namespace

FixtureConfig::FixtureConfig() {
  DexConfig first;
  first.location = "classes.dex";
  first.dex_offset = static_cast<std::uint32_t>(kDexBase0 - kOatdataOffset);
  first.version = "035";

  DexConfig second;
  second.location = "classes2.dex";
  second.dex_offset = static_cast<std::uint32_t>(kDexBase1 - kOatdataOffset);
  second.version = "039";
  second.code_offsets = {0x2008U};

  dexes.push_back(first);
  dexes.push_back(second);
}

Fixture BuildFixture(const FixtureConfig& config) {
  Fixture fixture;
  fixture.image.assign(static_cast<std::size_t>(kFileSize), 0U);
  WriteElfHeaders(fixture.image, config);
  std::fill(fixture.image.begin() +
                static_cast<std::ptrdiff_t>(kOatexecOffset),
            fixture.image.begin() +
                static_cast<std::ptrdiff_t>(kOatlastwordOffset),
            0x90U);

  std::string key_store;
  AppendKeyValue(key_store, "compiler-filter", config.compiler_filter);
  if (config.duplicate_compiler_filter) {
    AppendKeyValue(key_store, "compiler-filter", config.compiler_filter);
  }
  for (const auto& entry : config.extra_key_values) {
    AppendKeyValue(key_store, entry.first, entry.second);
  }
  WriteBytes(fixture.image, kKeyValueStoreOffset, key_store);

  const std::uint64_t table_offset =
      Align4(kKeyValueStoreOffset + key_store.size());
  fixture.layout.dex_table_offset = table_offset;
  std::uint64_t location_cursor =
      table_offset + config.dexes.size() * 24U;
  for (std::size_t i = 0; i < config.dexes.size() && i < 2U; ++i) {
    fixture.layout.locations[i] = location_cursor;
    location_cursor += config.dexes[i].location.size() + 1U;
  }

  for (std::size_t i = 0; i < config.dexes.size() && i < 2U; ++i) {
    const DexConfig& dex = config.dexes[i];
    fixture.layout.class_arrays[i] =
        kClassArrayBase + static_cast<std::uint64_t>(i) * 0x10U;
    fixture.layout.class_records[i] =
        kClassRecordBase + static_cast<std::uint64_t>(i) * 0x60U;
    fixture.layout.dex_offsets[i] = kOatdataOffset + dex.dex_offset;

    const std::uint64_t record =
        table_offset + static_cast<std::uint64_t>(i) * 24U;
    WriteU32(fixture.image, record,
             static_cast<std::uint32_t>(dex.location.size() + 1U));
    WriteU32(fixture.image, record + 4U,
             static_cast<std::uint32_t>(fixture.layout.locations[i] -
                                        kOatdataOffset));
    WriteU32(fixture.image, record + 8U, 0U);
    WriteU32(fixture.image, record + 12U, dex.dex_offset);
    WriteU32(fixture.image, record + 16U,
             static_cast<std::uint32_t>(fixture.layout.class_arrays[i] -
                                        kOatdataOffset));
    WriteU32(fixture.image, record + 20U, 0U);
    WriteBytes(fixture.image, fixture.layout.locations[i], dex.location);
    fixture.image[static_cast<std::size_t>(
        fixture.layout.locations[i] + dex.location.size())] = 0U;

    for (std::uint32_t class_index = 0; class_index < dex.class_count;
         ++class_index) {
      const std::uint64_t class_record =
          fixture.layout.class_records[i] +
          static_cast<std::uint64_t>(class_index) * 0x20U;
      WriteU32(fixture.image,
               fixture.layout.class_arrays[i] +
                   static_cast<std::uint64_t>(class_index) * 4U,
               static_cast<std::uint32_t>(class_record - kOatdataOffset));
      WriteOatClass(fixture.image, class_record, dex);
    }
    WriteDex(fixture.image, dex, fixture.layout.dex_offsets[i]);
  }

  for (std::size_t i = 0; i < config.dexes.size() && i < 2U; ++i) {
    FinalizeDex(fixture.image, fixture.layout.dex_offsets[i],
                config.dexes[i].dex_size);
    const std::uint64_t record =
        table_offset + static_cast<std::uint64_t>(i) * 24U;
    WriteU32(fixture.image, record + 8U,
             ReadU32(fixture.image, fixture.layout.dex_offsets[i] + 8U));
  }

  WriteBytes(fixture.image, kOatHeaderOffset, "oat\n");
  WriteBytes(fixture.image, kOatHeaderOffset + 4U, "230\0");
  WriteU32(fixture.image, kOatHeaderOffset + 12U, 2U);
  WriteU32(fixture.image, kOatHeaderOffset + 20U,
           static_cast<std::uint32_t>(config.dexes.size()));
  WriteU32(fixture.image, kOatHeaderOffset + 24U,
           static_cast<std::uint32_t>(table_offset - kOatdataOffset));
  WriteU32(fixture.image, kOatHeaderOffset + 28U,
           static_cast<std::uint32_t>(kOatexecOffset - kOatdataOffset));
  WriteU32(fixture.image, kOatHeaderOffset + 72U,
           static_cast<std::uint32_t>(key_store.size()));

  std::array<std::uint8_t, 76> checksum_header{};
  for (std::size_t i = 0; i < checksum_header.size(); ++i) {
    checksum_header[i] = fixture.image[static_cast<std::size_t>(
        kOatHeaderOffset + i)];
  }
  checksum_header[8] = 0U;
  checksum_header[9] = 0U;
  checksum_header[10] = 0U;
  checksum_header[11] = 0U;
  std::vector<std::uint8_t> checksum_bytes(checksum_header.begin(),
                                           checksum_header.end());
  checksum_bytes.insert(checksum_bytes.end(), key_store.begin(),
                        key_store.end());
  WriteU32(fixture.image, kOatHeaderOffset + 8U,
           oat_audit::Adler32(checksum_bytes.data(), checksum_bytes.size()));
  return fixture;
}

void WriteU16(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint16_t value) {
  image[static_cast<std::size_t>(offset)] =
      static_cast<std::uint8_t>(value);
  image[static_cast<std::size_t>(offset + 1U)] =
      static_cast<std::uint8_t>(value >> 8U);
}

void WriteU32(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint32_t value) {
  for (std::size_t i = 0; i < 4U; ++i) {
    image[static_cast<std::size_t>(offset) + i] =
        static_cast<std::uint8_t>(value >> static_cast<unsigned int>(i * 8U));
  }
}

void WriteU64(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint64_t value) {
  for (std::size_t i = 0; i < 8U; ++i) {
    image[static_cast<std::size_t>(offset) + i] =
        static_cast<std::uint8_t>(value >> static_cast<unsigned int>(i * 8U));
  }
}

std::uint16_t ReadU16(const std::vector<std::uint8_t>& image,
                      std::uint64_t offset) {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(image[static_cast<std::size_t>(offset)]) |
      static_cast<std::uint16_t>(
          static_cast<std::uint16_t>(
              image[static_cast<std::size_t>(offset + 1U)])
          << 8U));
}

std::uint32_t ReadU32(const std::vector<std::uint8_t>& image,
                      std::uint64_t offset) {
  return static_cast<std::uint32_t>(
             image[static_cast<std::size_t>(offset)]) |
         (static_cast<std::uint32_t>(
              image[static_cast<std::size_t>(offset + 1U)])
          << 8U) |
         (static_cast<std::uint32_t>(
              image[static_cast<std::size_t>(offset + 2U)])
          << 16U) |
         (static_cast<std::uint32_t>(
              image[static_cast<std::size_t>(offset + 3U)])
          << 24U);
}

}  // namespace oat_test
