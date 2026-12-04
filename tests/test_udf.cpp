#include "udf_archive/udf_archive.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace udf_archive;

namespace {

int g_failures = 0;

void reportFailure(const char* file, int line, const std::string& message) {
  std::cerr << "CHECK failed at " << file << ':' << line << ": " << message << '\n';
  ++g_failures;
}

#define CHECK(condition)                                                          \
  do {                                                                            \
    if (!(condition)) {                                                           \
      reportFailure(__FILE__, __LINE__, "CHECK(" #condition ")");                \
    }                                                                             \
  } while (false)

template <typename Actual, typename Expected>
void checkEqual(const char* file, int line, const char* actual_expression,
                const char* expected_expression, const Actual& actual,
                const Expected& expected) {
  if (static_cast<bool>(actual == expected)) {
    return;
  }
  std::cerr << "CHECK_EQ failed at " << file << ':' << line << ": "
            << actual_expression << " != " << expected_expression << '\n';
  ++g_failures;
}

#define CHECK_EQ(actual, expected)                                                 \
  checkEqual(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

template <typename Function>
bool throwsErrorCode(Function&& function, ErrorCode expected_code) {
  try {
    function();
  } catch (const UdfError& error) {
    return error.code() == expected_code;
  } catch (...) {
    return false;
  }
  return false;
}

#define CHECK_THROWS_CODE(code, expression)                                        \
  CHECK(throwsErrorCode([&]() { expression; }, code))

class ImageBuilder {
 public:
  static constexpr uint32_t kSectorSize = kDefaultSectorSize;

  explicit ImageBuilder(uint32_t sector_count = 1024)
      : sector_count_(sector_count),
        image_(static_cast<std::size_t>(sector_count) * kSectorSize, 0) {}

  uint8_t* sector(uint32_t lbn) {
    return image_.data() + static_cast<std::size_t>(lbn) * kSectorSize;
  }

  const uint8_t* sector(uint32_t lbn) const {
    return image_.data() + static_cast<std::size_t>(lbn) * kSectorSize;
  }

  const std::vector<uint8_t>& image() const noexcept { return image_; }
  std::vector<uint8_t> takeImage() { return std::move(image_); }
  std::shared_ptr<IImage> memoryImage() {
    return std::make_shared<MemoryImage>(std::move(image_));
  }

  static void put16(uint8_t* pointer, uint16_t value) {
    pointer[0] = static_cast<uint8_t>(value & 0xFFU);
    pointer[1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
  }

  static void put32(uint8_t* pointer, uint32_t value) {
    for (int index = 0; index < 4; ++index) {
      pointer[index] =
          static_cast<uint8_t>((value >> static_cast<unsigned>(index * 8)) & 0xFFU);
    }
  }

  static void put64(uint8_t* pointer, uint64_t value) {
    for (int index = 0; index < 8; ++index) {
      pointer[index] =
          static_cast<uint8_t>((value >> static_cast<unsigned>(index * 8)) & 0xFFU);
    }
  }

  static void writeEntityId(uint8_t* pointer, const char* identifier) {
    std::memset(pointer, 0, 32);
    pointer[0] = 0;
    const std::size_t length = std::strlen(identifier);
    const std::size_t copy_length = length > 23U ? 23U : length;
    std::memcpy(pointer + 1, identifier, copy_length);
  }

  static void writeDString(uint8_t* pointer, std::size_t length,
                           const std::string& text) {
    std::memset(pointer, 0, length);
    if (length < 2U || text.empty()) {
      return;
    }
    pointer[0] = 0x08U;
    const std::size_t copy_length =
        std::min(text.size(), length - 1U);
    std::memcpy(pointer + 1, text.data(), copy_length);
  }

  void writeTagAt(uint8_t* tag, uint16_t identifier, uint32_t location,
                  uint16_t crc_length, uint16_t serial_number = 1,
                  uint16_t descriptor_version = 2) {
    put16(tag + 0, identifier);
    put16(tag + 2, descriptor_version);
    tag[4] = 0;
    tag[5] = 0;
    put16(tag + 6, serial_number);
    put16(tag + 8, 0);
    put16(tag + 10, crc_length);
    put32(tag + 12, location);

    const uint16_t crc = crcItuT(tag + 16, crc_length);
    put16(tag + 8, crc);
    tag[4] = computeTagChecksum(tag);
  }

  void writeDescriptor(uint32_t lbn, uint16_t identifier, uint16_t crc_length,
                       uint16_t serial_number = 1) {
    writeTagAt(sector(lbn), identifier, lbn, crc_length, serial_number);
  }

  void corruptByte(uint32_t lbn, std::size_t offset, uint8_t xor_value = 0xA5U) {
    sector(lbn)[offset] = static_cast<uint8_t>(sector(lbn)[offset] ^ xor_value);
  }

 private:
  uint32_t sector_count_;
  std::vector<uint8_t> image_;
};

void appendLe16(std::vector<uint8_t>& bytes, std::size_t offset, uint16_t value) {
  ImageBuilder::put16(bytes.data() + offset, value);
}

void appendLe32(std::vector<uint8_t>& bytes, std::size_t offset, uint32_t value) {
  ImageBuilder::put32(bytes.data() + offset, value);
}

void appendType1Map(std::vector<uint8_t>& maps, uint16_t volume_sequence,
                   uint16_t partition_number) {
  const std::size_t offset = maps.size();
  maps.resize(offset + 6U, 0);
  maps[offset + 0] = 1;
  maps[offset + 1] = 6;
  appendLe16(maps, offset + 2, volume_sequence);
  appendLe16(maps, offset + 4, partition_number);
}

void appendType2MapHeader(std::vector<uint8_t>& maps, const char* identifier,
                          uint16_t volume_sequence, uint16_t partition_number) {
  const std::size_t offset = maps.size();
  maps.resize(offset + 64U, 0);
  maps[offset + 0] = 2;
  maps[offset + 1] = 64;
  ImageBuilder::writeEntityId(maps.data() + offset + 4, identifier);
  appendLe16(maps, offset + 36, volume_sequence);
  appendLe16(maps, offset + 38, partition_number);
}

void appendVirtualMap(std::vector<uint8_t>& maps, uint16_t partition_number) {
  appendType2MapHeader(maps, "*UDF Virtual Partition", 1, partition_number);
}

void appendSparableMap(std::vector<uint8_t>& maps, uint16_t partition_number,
                       uint16_t packet_length, uint8_t table_count,
                       const std::array<uint32_t, 4>& locations) {
  appendType2MapHeader(maps, "*UDF Sparable Partition", 1, partition_number);
  const std::size_t offset = maps.size() - 64U;
  appendLe16(maps, offset + 40, packet_length);
  maps[offset + 42] = table_count;
  maps[offset + 43] = 0;
  appendLe32(maps, offset + 44, ImageBuilder::kSectorSize);
  for (uint8_t index = 0; index < table_count; ++index) {
    appendLe32(maps, offset + 48U + static_cast<std::size_t>(index) * 4U,
               locations[index]);
  }
}

void writeVolumeDescriptors(ImageBuilder& builder,
                            const std::vector<uint8_t>& partition_maps,
                            uint16_t partition_number, uint32_t partition_start,
                            uint32_t partition_length) {
  uint8_t* pvd = builder.sector(257);
  ImageBuilder::put32(pvd + 16, 1);
  ImageBuilder::put32(pvd + 20, 1);
  ImageBuilder::writeDString(pvd + 24, 32, "UDF-ARCHIVE");
  builder.writeDescriptor(257, kTagIdentPrimaryVolumeDescriptor, 496);

  uint8_t* partition = builder.sector(258);
  ImageBuilder::put32(partition + 16, 1);
  ImageBuilder::put16(partition + 20, 0);
  ImageBuilder::put16(partition + 22, partition_number);
  ImageBuilder::writeEntityId(partition + 24, "+NSR03");
  ImageBuilder::put32(partition + 184, 4);
  ImageBuilder::put32(partition + 188, partition_start);
  ImageBuilder::put32(partition + 192, partition_length);
  ImageBuilder::writeEntityId(partition + 196, "*UDF Archive");
  builder.writeDescriptor(258, kTagIdentPartitionDescriptor, 496);

  uint8_t* logical = builder.sector(259);
  ImageBuilder::put32(logical + 16, 1);
  ImageBuilder::writeDString(logical + 84, 128, "UDF-ARCHIVE-VOL");
  ImageBuilder::put32(logical + 212, ImageBuilder::kSectorSize);
  ImageBuilder::writeEntityId(logical + 216, "*OSTA UDF Compliant");
  ImageBuilder::put32(logical + 264, static_cast<uint32_t>(partition_maps.size()));
  std::memcpy(logical + 268, partition_maps.data(), partition_maps.size());
  builder.writeDescriptor(259, kTagIdentLogicalVolumeDescriptor, 496);

  builder.writeDescriptor(260, kTagIdentTerminatingDescriptor, 0);
}

void writeAvdp(ImageBuilder& builder, uint32_t lbn, uint32_t vds_start) {
  uint8_t* anchor = builder.sector(lbn);
  const uint32_t vds_length = 4U * ImageBuilder::kSectorSize;
  ImageBuilder::put32(anchor + 16, vds_length);
  ImageBuilder::put32(anchor + 20, vds_start);
  ImageBuilder::put32(anchor + 24, vds_length);
  ImageBuilder::put32(anchor + 28, vds_start);
  builder.writeDescriptor(lbn, kTagIdentAnchorVolumeDescriptorPointer, 496);
}

void writeVatHeader(uint8_t* data, const std::vector<uint32_t>& entries,
                   uint32_t previous_vat) {
  ImageBuilder::put16(data + 0, 152);
  ImageBuilder::put16(data + 2, 0);
  ImageBuilder::writeDString(data + 4, 128, "UDF-VAT");
  ImageBuilder::put32(data + 132, previous_vat);
  ImageBuilder::put32(data + 136, static_cast<uint32_t>(entries.size()));
  ImageBuilder::put32(data + 140, 2);
  ImageBuilder::put16(data + 144, 0x0250);
  ImageBuilder::put16(data + 146, 0x0250);
  ImageBuilder::put16(data + 148, 0x0250);
  ImageBuilder::put16(data + 150, 0);
  for (std::size_t index = 0; index < entries.size(); ++index) {
    ImageBuilder::put32(data + 152 + index * 4U, entries[index]);
  }
}

void writeVatFileEntry(ImageBuilder& builder, uint32_t icb_lbn,
                       uint32_t raw_data_lbn, uint32_t vat_size) {
  uint8_t* entry = builder.sector(icb_lbn);
  entry[27] = kIcbFileTypeVat;
  ImageBuilder::put16(entry + 34, 0);
  ImageBuilder::put64(entry + 56, vat_size);
  ImageBuilder::put32(entry + 168, 0);
  ImageBuilder::put32(entry + 172, 8);
  ImageBuilder::put32(entry + 176, vat_size);
  ImageBuilder::put32(entry + 180, raw_data_lbn);
  builder.writeDescriptor(icb_lbn, kTagIdentFileEntry, 496);
}

void writeVatVersion(ImageBuilder& builder, uint32_t icb_lbn,
                     uint32_t data_lbn, const std::vector<uint32_t>& entries,
                     uint32_t previous_vat, uint32_t partition_start) {
  writeVatHeader(builder.sector(data_lbn), entries, previous_vat);
  const uint32_t raw_location = data_lbn - partition_start;
  const uint32_t vat_size = 152U + static_cast<uint32_t>(entries.size()) * 4U;
  writeVatFileEntry(builder, icb_lbn, raw_location, vat_size);
}

void writeSparingTable(ImageBuilder& builder, uint32_t lbn,
                      const std::vector<SparingEntry>& entries,
                      uint32_t sequence_number) {
  uint8_t* table = builder.sector(lbn);
  ImageBuilder::writeEntityId(table + 16, "*UDF Sparing Table");
  ImageBuilder::put16(table + 48, static_cast<uint16_t>(entries.size()));
  ImageBuilder::put16(table + 50, 0);
  ImageBuilder::put32(table + 52, sequence_number);
  for (std::size_t index = 0; index < entries.size(); ++index) {
    const std::size_t offset = 56U + index * 8U;
    ImageBuilder::put32(table + offset, entries[index].original_location);
    ImageBuilder::put32(table + offset + 4, entries[index].mapped_location);
  }
  const uint16_t crc_length =
      static_cast<uint16_t>(56U + entries.size() * 8U - 16U);
  builder.writeDescriptor(lbn, 0, crc_length, static_cast<uint16_t>(lbn & 0xFFFFU));
}

std::shared_ptr<IImage> buildFailoverImage(bool corrupt_primary_anchor,
                                           bool tamper_vds_crc,
                                           uint32_t fallback_lbn = 767) {
  ImageBuilder builder(1024);
  std::vector<uint8_t> maps;
  appendType1Map(maps, 1, 0);
  writeVolumeDescriptors(builder, maps, 0, 512, 416);
  writeAvdp(builder, 256, 257);
  writeAvdp(builder, fallback_lbn, 257);
  if (corrupt_primary_anchor) {
    builder.corruptByte(256, 4);
  }
  if (tamper_vds_crc) {
    builder.corruptByte(257, 16 + 30);
  }
  return builder.memoryImage();
}

std::shared_ptr<IImage> buildVatImage() {
  ImageBuilder builder(1024);
  std::vector<uint8_t> maps;
  appendType1Map(maps, 1, 0);
  appendVirtualMap(maps, 1);
  writeVolumeDescriptors(builder, maps, 0, 300, 700);
  writeAvdp(builder, 256, 257);
  writeAvdp(builder, 767, 257);

  writeVatVersion(builder, 880, 881, {100, 101, 102, 103},
                  kSparingFreeSlot, 300);
  writeVatVersion(builder, 900, 901, {200, 101, 202, 203}, 880, 300);
  return builder.memoryImage();
}

std::shared_ptr<IImage> buildSparingImage() {
  ImageBuilder builder(1024);
  std::array<uint32_t, 4> locations{930, 931, 932, 0};
  std::vector<uint8_t> maps;
  appendSparableMap(maps, 4, 32, 3, locations);
  writeVolumeDescriptors(builder, maps, 4, 512, 416);
  writeAvdp(builder, 256, 257);

  const std::vector<SparingEntry> entries = {
      {128, 960},
      {160, kSparingDamagedSlot},
      {kSparingFreeSlot, kSparingFreeSlot},
  };
  writeSparingTable(builder, 930, entries, 10);
  writeSparingTable(builder, 931, entries, 11);
  writeSparingTable(builder, 932, entries, 12);
  builder.corruptByte(930, 60);
  return builder.memoryImage();
}

std::shared_ptr<IImage> buildAllocationChainImage() {
  ImageBuilder builder(1024);

  uint8_t* short_entry = builder.sector(600);
  short_entry[27] = 4;
  ImageBuilder::put16(short_entry + 34, 0);
  ImageBuilder::put32(short_entry + 168, 0);
  ImageBuilder::put32(short_entry + 172, 24);
  ImageBuilder::put32(short_entry + 176, 16);
  ImageBuilder::put32(short_entry + 180, 700);
  ImageBuilder::put32(short_entry + 184, static_cast<uint32_t>(1U << 30) | 16U);
  ImageBuilder::put32(short_entry + 188, 701);
  ImageBuilder::put32(short_entry + 192, static_cast<uint32_t>(3U << 30));
  ImageBuilder::put32(short_entry + 196, 702);
  builder.writeDescriptor(600, kTagIdentFileEntry, 496);

  std::memcpy(builder.sector(700), "0123456789ABCDEF", 16);

  uint8_t* aed = builder.sector(702);
  ImageBuilder::put32(aed + 16, 0);
  ImageBuilder::put32(aed + 20, 8);
  ImageBuilder::put32(aed + 24, 12);
  ImageBuilder::put32(aed + 28, 703);
  builder.writeDescriptor(702, kTagIdentAllocationExtentDescriptor, 16);
  std::memcpy(builder.sector(703), "CHAIN-DATA!!", 12);

  uint8_t* long_entry = builder.sector(610);
  long_entry[27] = 4;
  ImageBuilder::put16(long_entry + 34, 1);
  ImageBuilder::put32(long_entry + 168, 0);
  ImageBuilder::put32(long_entry + 172, 16);
  ImageBuilder::put32(long_entry + 176, 8);
  ImageBuilder::put32(long_entry + 180, 710);
  ImageBuilder::put16(long_entry + 184 + 4, 0);
  builder.writeDescriptor(610, kTagIdentFileEntry, 496);
  std::memcpy(builder.sector(710), "LONG-AD!", 8);

  return builder.memoryImage();
}

void testCrcAndTagChecksum() {
  const uint8_t known_crc_input[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  CHECK_EQ(crcItuT(known_crc_input, sizeof(known_crc_input)), 0x31C3U);

  ImageBuilder builder(1);
  builder.writeDescriptor(0, kTagIdentAnchorVolumeDescriptorPointer, 496);
  const TagCheckResult valid =
      checkDescriptorTag(builder.image().data(), builder.image().size());
  CHECK(valid.checksum_valid);
  CHECK(valid.crc_valid);
  CHECK_EQ(valid.tag.identifier, kTagIdentAnchorVolumeDescriptorPointer);
  CHECK_EQ(valid.tag.location, 0U);

  std::vector<uint8_t> bad_checksum = builder.image();
  bad_checksum[4] = static_cast<uint8_t>(bad_checksum[4] ^ 0x01U);
  const TagCheckResult checksum_result =
      checkDescriptorTag(bad_checksum.data(), bad_checksum.size());
  CHECK(!checksum_result.checksum_valid);
  CHECK(checksum_result.crc_valid);
  CHECK(throwsErrorCode(
      [&] { validateDescriptorTagOrThrow(bad_checksum.data(), bad_checksum.size()); },
      ErrorCode::InvalidTagChecksum));

  std::vector<uint8_t> bad_crc = builder.image();
  bad_crc[16 + 10] = static_cast<uint8_t>(bad_crc[16 + 10] ^ 0x01U);
  const TagCheckResult crc_result =
      checkDescriptorTag(bad_crc.data(), bad_crc.size());
  CHECK(crc_result.checksum_valid);
  CHECK(!crc_result.crc_valid);
  CHECK(throwsErrorCode(
      [&] { validateDescriptorTagOrThrow(bad_crc.data(), bad_crc.size()); },
      ErrorCode::InvalidDescriptorCrc));
}

void testAnchorFailover() {
  UdfReader reader(buildFailoverImage(true, false));
  const VolumeLayout& layout = reader.parseVolume();
  CHECK(layout.anchor_found);
  CHECK_EQ(layout.anchor.candidate_lbn, 767U);
  CHECK_EQ(layout.main_vds_lbn, 257U);
  CHECK_EQ(layout.primary_descriptors.size(), 1U);
  CHECK_EQ(layout.partitions.size(), 1U);
  CHECK_EQ(layout.logical_volumes.size(), 1U);
  CHECK_EQ(layout.logical_volumes.front().logical_block_size, 2048U);
  CHECK_EQ(layout.logical_volumes.front().maps.size(), 1U);
  CHECK_EQ(layout.logical_volumes.front().maps.front().kind,
           PartitionMapKind::Type1Physical);
  CHECK_EQ(layout.partitions.front().start_lbn, 512U);
  CHECK_EQ(layout.partitions.front().number, 0U);
}

void testAnchorCountBasedTailFallback() {
  UdfReader reader(buildFailoverImage(true, false, 768));
  const VolumeLayout& layout = reader.parseVolume();
  CHECK(layout.anchor_found);
  CHECK_EQ(layout.anchor.candidate_lbn, 768U);
}

void testTamperInterception() {
  UdfReader reader(buildFailoverImage(false, true));
  CHECK_THROWS_CODE(ErrorCode::InvalidDescriptorCrc, reader.parseVolume());
}

void testVatMultipleVersions() {
  UdfReader reader(buildVatImage());
  const VolumeLayout& layout = reader.parseVolume();
  CHECK_EQ(layout.anchor.candidate_lbn, 256U);

  const VatMapping vat = reader.findLatestVat(512);
  CHECK_EQ(vat.size(), 4U);
  CHECK_EQ(vat.header().icb_lbn, 900U);
  CHECK_EQ(vat.header().header_length, 152U);
  CHECK_EQ(vat.header().previous_vat, 880U);
  CHECK_EQ(vat.header().file_count, 4U);
  CHECK_EQ(vat.rawEntry(0), 200U);
  CHECK_EQ(vat.rawEntry(1), 101U);
  CHECK_EQ(vat.rawEntry(2), 202U);
  CHECK_EQ(vat.rawEntry(3), 203U);
  CHECK_EQ(vat.resolve(0), 500U);
  CHECK_EQ(vat.resolve(1), 401U);
  CHECK_EQ(vat.resolve(2), 502U);
  CHECK_EQ(vat.resolve(3), 503U);
  CHECK_THROWS_CODE(ErrorCode::IndexOutOfRange, vat.resolve(4));

  const AllocationChain old_chain = reader.parseAllocationChain(880, 300);
  const std::vector<uint8_t> old_payload = reader.readChainPayload(old_chain);
  CHECK_EQ(old_payload.size(), 168U);
  CHECK_EQ(readLe32(old_payload.data() + 152), 100U);
  CHECK_EQ(readLe32(old_payload.data() + 156), 101U);

  const PartitionMap* virtual_map = reader.findMap(PartitionMapKind::Type2Virtual);
  CHECK(virtual_map != nullptr);
  const PartitionMap* physical_map = reader.findMap(PartitionMapKind::Type1Physical);
  CHECK(physical_map != nullptr);
}

void testSparingRemapping() {
  UdfReader reader(buildSparingImage());
  reader.parseVolume();

  const PartitionMap* map = reader.findMap(PartitionMapKind::Type2Sparable);
  CHECK(map != nullptr);
  const PartitionDescriptor* partition = reader.findPartition(4);
  CHECK(partition != nullptr);
  if (map == nullptr || partition == nullptr) {
    return;
  }

  CHECK_EQ(map->packet_length, 32U);
  CHECK_EQ(map->sparing_table_count, 3U);
  CHECK_EQ(map->sparing_table_locations[0], 930U);
  CHECK_EQ(map->sparing_table_locations[1], 931U);
  CHECK_EQ(map->sparing_table_locations[2], 932U);

  const std::vector<SparingTableInfo> tables = reader.loadSparingTables(*map);
  CHECK_EQ(tables.size(), 3U);
  CHECK(!tables.front().valid);
  CHECK(tables[1].valid);
  CHECK(tables[2].valid);
  CHECK_EQ(tables[1].entries.size(), 3U);
  CHECK_EQ(tables[1].entries[0].original_location, 128U);
  CHECK_EQ(tables[1].entries[0].mapped_location, 960U);
  CHECK_EQ(tables[1].entries[1].mapped_location, kSparingDamagedSlot);
  CHECK_EQ(tables[1].entries[2].original_location, kSparingFreeSlot);

  CHECK_EQ(classifySpareLocation(kSparingFreeSlot), SpareSlotState::AvailableSlot);
  CHECK_EQ(classifySpareLocation(kSparingDamagedSlot), SpareSlotState::DamagedSlot);
  CHECK_EQ(classifySpareLocation(960U), SpareSlotState::Normal);

  const SparingTranslation remapped = reader.translateSparable(*map, *partition, 130);
  CHECK_EQ(remapped.resolution, SparingResolution::Remapped);
  CHECK_EQ(remapped.packet_lbn, 128U);
  CHECK_EQ(remapped.intra_packet_offset, 2U);
  CHECK_EQ(remapped.physical_lbn, 962U);
  CHECK_EQ(remapped.table_lbn, 931U);

  const SparingTranslation packet_start =
      reader.translateSparable(*map, *partition, 128);
  CHECK_EQ(packet_start.physical_lbn, 960U);

  const SparingTranslation packet_end =
      reader.translateSparable(*map, *partition, 159);
  CHECK_EQ(packet_end.physical_lbn, 991U);

  const SparingTranslation damaged =
      reader.translateSparable(*map, *partition, 160);
  CHECK_EQ(damaged.resolution, SparingResolution::DamagedSpare);
  CHECK_EQ(damaged.mapped_base, kSparingDamagedSlot);

  const SparingTranslation passthrough_start =
      reader.translateSparable(*map, *partition, 0);
  CHECK_EQ(passthrough_start.resolution, SparingResolution::Passthrough);
  CHECK_EQ(passthrough_start.physical_lbn, 512U);

  const SparingTranslation passthrough_mid =
      reader.translateSparable(*map, *partition, 200);
  CHECK_EQ(passthrough_mid.resolution, SparingResolution::Passthrough);
  CHECK_EQ(passthrough_mid.physical_lbn, 712U);
}

void testAllocationDescriptorsAndChains() {
  UdfReader reader(buildAllocationChainImage());

  const AllocationChain chain = reader.parseAllocationChain(600, 0);
  CHECK_EQ(chain.allocation_descriptor_kind, 0U);
  CHECK_EQ(chain.extents.size(), 4U);
  CHECK_EQ(chain.extents[0].type, AllocationExtentType::RecordedAllocated);
  CHECK_EQ(chain.extents[0].length, 16U);
  CHECK_EQ(chain.extents[0].physical_lbn, 700U);
  CHECK_EQ(chain.extents[1].type, AllocationExtentType::UnrecordedAllocated);
  CHECK_EQ(chain.extents[1].length, 16U);
  CHECK_EQ(chain.extents[2].type, AllocationExtentType::NextExtentChain);
  CHECK(chain.extents[2].chain_link);
  CHECK_EQ(chain.extents[2].physical_lbn, 702U);
  CHECK_EQ(chain.extents[3].type, AllocationExtentType::RecordedAllocated);
  CHECK_EQ(chain.extents[3].length, 12U);
  CHECK_EQ(chain.extents[3].physical_lbn, 703U);

  const std::vector<uint8_t> payload = reader.readChainPayload(chain);
  CHECK_EQ(payload.size(), 44U);
  CHECK(std::memcmp(payload.data(), "0123456789ABCDEF", 16) == 0);
  for (std::size_t index = 16; index < 32; ++index) {
    CHECK_EQ(payload[index], 0U);
  }
  CHECK(std::string(reinterpret_cast<const char*>(payload.data() + 32), 12) ==
        "CHAIN-DATA!!");

  const AllocationChain long_chain = reader.parseAllocationChain(610, 0);
  CHECK_EQ(long_chain.allocation_descriptor_kind, 1U);
  CHECK_EQ(long_chain.extents.size(), 1U);
  CHECK_EQ(long_chain.extents.front().type,
           AllocationExtentType::RecordedAllocated);
  CHECK_EQ(long_chain.extents.front().partition_reference, 0U);
  CHECK_EQ(long_chain.extents.front().physical_lbn, 710U);
  const std::vector<uint8_t> long_payload = reader.readChainPayload(long_chain);
  CHECK_EQ(long_payload.size(), 8U);
  CHECK(std::string(reinterpret_cast<const char*>(long_payload.data()), 8) ==
        "LONG-AD!");
}

void testFileImageBackend() {
  const char* temporary_directory = std::getenv("TMPDIR");
  if (temporary_directory == nullptr) {
    std::cout << "SKIP FileImage backend test because TMPDIR is unset\n";
    return;
  }

  const std::string path =
      std::string(temporary_directory) + "/udf-archive-file-image.bin";
  {
    ImageBuilder builder(1);
    builder.writeDescriptor(0, kTagIdentAnchorVolumeDescriptorPointer, 496);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    CHECK(output.good());
    output.write(reinterpret_cast<const char*>(builder.image().data()),
                 static_cast<std::streamsize>(builder.image().size()));
    output.close();
    CHECK(output.good());
  }

  auto image = std::make_shared<FileImage>(path);
  CHECK_EQ(image->size(), static_cast<uint64_t>(ImageBuilder::kSectorSize));
  UdfReader reader(image);
  const TagCheckResult tag = reader.checkSectorTag(0);
  CHECK(tag.checksum_valid);
  CHECK(tag.crc_valid);
  CHECK_EQ(tag.tag.identifier, kTagIdentAnchorVolumeDescriptorPointer);
}

}  // namespace

int main() {
  testCrcAndTagChecksum();
  testFileImageBackend();
  testAnchorFailover();
  testAnchorCountBasedTailFallback();
  testTamperInterception();
  testVatMultipleVersions();
  testSparingRemapping();
  testAllocationDescriptorsAndChains();

  if (g_failures == 0) {
    std::cout << "All UDF archive tests passed\n";
    return 0;
  }
  std::cerr << g_failures << " test check(s) failed\n";
  return 1;
}
