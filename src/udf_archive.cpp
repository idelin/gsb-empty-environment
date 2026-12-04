#include "udf_archive/udf_archive.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <sstream>
#include <utility>

namespace udf_archive {

namespace {

constexpr uint32_t kMaxVdsSectors = 256;

std::string decodeDString(const uint8_t* data, std::size_t length) {
  if (length == 0) {
    return {};
  }

  const uint8_t encoding = data[0];
  if (encoding == 0x08U && length > 1) {
    std::string value(reinterpret_cast<const char*>(data + 1), length - 1);
    const std::size_t nul = value.find('\0');
    if (nul != std::string::npos) {
      value.resize(nul);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\0')) {
      value.pop_back();
    }
    return value;
  }

  if (encoding == 0x10U && length >= 3) {
    std::string value;
    for (std::size_t offset = 1; offset + 1 < length; offset += 2) {
      const uint16_t code_unit = static_cast<uint16_t>(
          (static_cast<uint16_t>(data[offset]) << 8) | data[offset + 1]);
      if (code_unit == 0) {
        break;
      }
      if (code_unit < 0x80U) {
        value.push_back(static_cast<char>(code_unit));
      } else if (code_unit < 0x800U) {
        value.push_back(static_cast<char>(0xC0U | (code_unit >> 6)));
        value.push_back(static_cast<char>(0x80U | (code_unit & 0x3FU)));
      } else {
        value.push_back(static_cast<char>(0xE0U | (code_unit >> 12)));
        value.push_back(static_cast<char>(0x80U | ((code_unit >> 6) & 0x3FU)));
        value.push_back(static_cast<char>(0x80U | (code_unit & 0x3FU)));
      }
    }
    return value;
  }

  std::string value(reinterpret_cast<const char*>(data), length);
  const std::size_t nul = value.find('\0');
  if (nul != std::string::npos) {
    value.resize(nul);
  }
  return value;
}

EntityId readEntityId(const uint8_t* pointer) {
  EntityId identifier;
  identifier.flags = pointer[0];
  std::memcpy(identifier.identifier.data(), pointer + 1, identifier.identifier.size());
  std::memcpy(identifier.suffix.data(), pointer + 24, identifier.suffix.size());
  return identifier;
}

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](char character) {
                   return static_cast<char>(std::tolower(
                       static_cast<unsigned char>(character)));
                 });
  return value;
}

}  // namespace

UdfError::UdfError(std::string message, ErrorCode code)
    : std::runtime_error(std::move(message)), code_(code) {}

ErrorCode UdfError::code() const noexcept { return code_; }

uint64_t MemoryImage::size() const noexcept {
  return static_cast<uint64_t>(bytes_.size());
}

void MemoryImage::readAt(uint64_t offset, void* destination,
                         std::size_t length) const {
  if (length == 0) {
    return;
  }
  if (offset > bytes_.size() || length > bytes_.size() - static_cast<std::size_t>(offset)) {
    throw UdfError("memory image read is outside the image", ErrorCode::ReadFailed);
  }
  std::memcpy(destination, bytes_.data() + static_cast<std::size_t>(offset), length);
}

FileImage::FileImage(const std::string& path) : stream_(path, std::ios::binary) {
  if (!stream_) {
    throw UdfError("cannot open UDF image: " + path, ErrorCode::ReadFailed);
  }
  stream_.seekg(0, std::ios::end);
  const std::streamoff end_position = stream_.tellg();
  if (end_position < 0) {
    throw UdfError("cannot determine UDF image size: " + path, ErrorCode::ReadFailed);
  }
  size_ = static_cast<uint64_t>(end_position);
  stream_.seekg(0, std::ios::beg);
  if (!stream_) {
    throw UdfError("cannot rewind UDF image: " + path, ErrorCode::ReadFailed);
  }
}

uint64_t FileImage::size() const noexcept { return size_; }

void FileImage::readAt(uint64_t offset, void* destination,
                       std::size_t length) const {
  if (length == 0) {
    return;
  }
  if (offset > size_ || length > size_ - offset) {
    throw UdfError("file image read is outside the image", ErrorCode::ReadFailed);
  }
  if (length > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
    throw UdfError("requested read is too large", ErrorCode::ReadFailed);
  }

  stream_.clear();
  stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  if (!stream_) {
    throw UdfError("cannot seek in UDF image", ErrorCode::ReadFailed);
  }
  stream_.read(static_cast<char*>(destination), static_cast<std::streamsize>(length));
  if (!stream_) {
    throw UdfError("cannot read UDF image data", ErrorCode::ReadFailed);
  }
}

uint16_t readLe16(const uint8_t* pointer) noexcept {
  uint16_t value = static_cast<uint16_t>(pointer[0]);
  value |= static_cast<uint16_t>(static_cast<uint16_t>(pointer[1]) << 8);
  return value;
}

uint32_t readLe32(const uint8_t* pointer) noexcept {
  uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= static_cast<uint32_t>(pointer[index]) << static_cast<unsigned>(index * 8U);
  }
  return value;
}

uint64_t readLe64(const uint8_t* pointer) noexcept {
  uint64_t value = 0;
  for (std::size_t index = 0; index < 8; ++index) {
    value |= static_cast<uint64_t>(pointer[index]) << static_cast<unsigned>(index * 8U);
  }
  return value;
}

uint8_t computeTagChecksum(const uint8_t tag[16]) noexcept {
  unsigned int sum = 0;
  for (int index = 0; index < 16; ++index) {
    if (index != 4) {
      sum += tag[index];
    }
  }
  return static_cast<uint8_t>(sum & 0xFFU);
}

bool verifyTagChecksum(const uint8_t tag[16]) noexcept {
  return computeTagChecksum(tag) == tag[4];
}

uint16_t crcItuT(const uint8_t* data, std::size_t length,
                 uint16_t initial) noexcept {
  uint16_t crc = initial;
  for (std::size_t index = 0; index < length; ++index) {
    crc = static_cast<uint16_t>(
        crc ^ static_cast<uint16_t>(static_cast<uint16_t>(data[index]) << 8));
    for (int bit = 0; bit < 8; ++bit) {
      if ((crc & 0x8000U) != 0) {
        crc = static_cast<uint16_t>(
            (static_cast<uint32_t>(crc) << 1) ^ 0x1021U);
      } else {
        crc = static_cast<uint16_t>(static_cast<uint32_t>(crc) << 1);
      }
    }
  }
  return crc;
}

DescriptorTag parseDescriptorTag(const uint8_t* data, std::size_t available) {
  if (available < 16) {
    throw UdfError("descriptor tag is truncated", ErrorCode::TruncatedImage);
  }

  DescriptorTag tag;
  tag.identifier = readLe16(data);
  tag.descriptor_version = readLe16(data + 2);
  tag.checksum = data[4];
  tag.reserved = data[5];
  tag.serial_number = readLe16(data + 6);
  tag.descriptor_crc = readLe16(data + 8);
  tag.crc_length = readLe16(data + 10);
  tag.location = readLe32(data + 12);
  return tag;
}

TagCheckResult checkDescriptorTag(const uint8_t* buffer,
                                  std::size_t buffer_size) {
  TagCheckResult result;
  result.tag = parseDescriptorTag(buffer, buffer_size);
  result.checksum_valid = verifyTagChecksum(buffer);

  const std::size_t crc_end =
      16U + static_cast<std::size_t>(result.tag.crc_length);
  if (crc_end > buffer_size) {
    result.crc_valid = false;
    result.computed_crc = 0;
    return result;
  }

  result.computed_crc =
      crcItuT(buffer + 16, result.tag.crc_length);
  result.crc_valid = result.computed_crc == result.tag.descriptor_crc;
  return result;
}

void validateDescriptorTagOrThrow(const uint8_t* buffer,
                                  std::size_t buffer_size) {
  const TagCheckResult result = checkDescriptorTag(buffer, buffer_size);
  if (!result.checksum_valid) {
    throw UdfError("ECMA-167 descriptor tag checksum mismatch",
                   ErrorCode::InvalidTagChecksum);
  }
  if (!result.crc_valid) {
    std::ostringstream message;
    message << "descriptor CRC mismatch: expected 0x" << std::hex
            << static_cast<unsigned>(result.tag.descriptor_crc)
            << ", computed 0x" << static_cast<unsigned>(result.computed_crc);
    throw UdfError(message.str(), ErrorCode::InvalidDescriptorCrc);
  }
}

std::string EntityId::identifierText() const {
  std::size_t length = 0;
  while (length < identifier.size() && identifier[length] != '\0') {
    ++length;
  }
  return std::string(identifier.data(), length);
}

bool EntityId::containsIdentifier(std::string_view needle) const {
  const std::string text = toLowerAscii(identifierText());
  return text.find(toLowerAscii(std::string(needle))) != std::string::npos;
}

VatMapping::VatMapping(VatHeaderInfo header, uint32_t backing_partition_start)
    : header_(std::move(header)), backing_partition_start_(backing_partition_start) {}

uint32_t VatMapping::rawEntry(std::size_t virtual_lbn) const {
  if (virtual_lbn >= header_.entries.size()) {
    throw UdfError("VAT virtual LBN is outside the VAT array",
                   ErrorCode::IndexOutOfRange);
  }
  return header_.entries[virtual_lbn];
}

uint32_t VatMapping::resolve(std::size_t virtual_lbn) const {
  const uint64_t physical =
      static_cast<uint64_t>(rawEntry(virtual_lbn)) + backing_partition_start_;
  if (physical > std::numeric_limits<uint32_t>::max()) {
    throw UdfError("resolved VAT physical LBN exceeds 32 bits",
                   ErrorCode::IndexOutOfRange);
  }
  return static_cast<uint32_t>(physical);
}

SpareSlotState classifySpareLocation(uint32_t location) noexcept {
  if (location == kSparingFreeSlot) {
    return SpareSlotState::AvailableSlot;
  }
  if (location == kSparingDamagedSlot) {
    return SpareSlotState::DamagedSlot;
  }
  return SpareSlotState::Normal;
}

UdfReader::UdfReader(std::shared_ptr<IImage> image, ParseOptions options)
    : image_(std::move(image)), options_(options) {
  if (!image_) {
    throw UdfError("UDF reader requires a non-null image", ErrorCode::ReadFailed);
  }
  if (options_.sector_size < 512U || options_.sector_size > 32768U ||
      (options_.sector_size & (options_.sector_size - 1U)) != 0) {
    throw UdfError("UDF sector size must be a power of two from 512 to 32768",
                   ErrorCode::MalformedDescriptor);
  }
}

std::vector<uint8_t> UdfReader::readBytes(uint64_t offset,
                                          std::size_t length) const {
  if (length == 0) {
    return {};
  }
  std::vector<uint8_t> buffer(length);
  image_->readAt(offset, buffer.data(), length);
  return buffer;
}

std::vector<uint8_t> UdfReader::readSector(uint32_t lbn) const {
  const uint64_t offset = static_cast<uint64_t>(lbn) * options_.sector_size;
  return readBytes(offset, options_.sector_size);
}

std::vector<uint8_t> UdfReader::readSectorIfPresent(uint32_t lbn,
                                                    bool* present) const {
  const uint64_t offset = static_cast<uint64_t>(lbn) * options_.sector_size;
  const uint64_t end = offset + options_.sector_size;
  if (end > image_->size()) {
    *present = false;
    return {};
  }
  *present = true;
  return readSector(lbn);
}

TagCheckResult UdfReader::checkSectorTag(uint32_t lbn) const {
  const std::vector<uint8_t> sector = readSector(lbn);
  return checkDescriptorTag(sector.data(), sector.size());
}

const PartitionDescriptor* UdfReader::findPartition(
    uint16_t partition_number) const {
  for (const PartitionDescriptor& partition : layout_.partitions) {
    if (partition.number == partition_number) {
      return &partition;
    }
  }
  return nullptr;
}

const PartitionMap* UdfReader::findMap(PartitionMapKind kind) const {
  for (const LogicalVolumeDescriptor& volume : layout_.logical_volumes) {
    for (const PartitionMap& map : volume.maps) {
      if (map.kind == kind) {
        return &map;
      }
    }
  }
  return nullptr;
}

const VolumeLayout& UdfReader::parseVolume() {
  if (parsed_) {
    return layout_;
  }

  layout_ = VolumeLayout{};
  layout_.sector_size = options_.sector_size;

  const uint64_t image_size = image_->size();
  const uint64_t sector_count64 = image_size / options_.sector_size;
  if (sector_count64 > std::numeric_limits<uint32_t>::max()) {
    throw UdfError("image has too many sectors for this library",
                   ErrorCode::UnsupportedDescriptor);
  }
  const uint32_t sector_count = static_cast<uint32_t>(sector_count64);

  std::vector<uint32_t> candidates;
  auto addCandidate = [&candidates, sector_count](uint32_t lbn) {
    if (lbn >= sector_count) {
      return;
    }
    if (std::find(candidates.begin(), candidates.end(), lbn) == candidates.end()) {
      candidates.push_back(lbn);
    }
  };

  addCandidate(kAvdpPrimarySector);
  if (sector_count > 0) {
    addCandidate(sector_count - 1U);
  }
  if (sector_count >= kAvdpTailOffset) {
    addCandidate(sector_count - kAvdpTailOffset);
  }
  if (sector_count >= kAvdpTailOffset + 1U) {
    addCandidate(sector_count - kAvdpTailOffset - 1U);
  }

  std::vector<AnchorVolumeDescriptor> valid_anchors;
  ErrorCode last_error_code = ErrorCode::NotFound;
  std::string last_error;

  for (const uint32_t candidate_lbn : candidates) {
    bool present = false;
    std::vector<uint8_t> sector = readSectorIfPresent(candidate_lbn, &present);
    if (!present) {
      continue;
    }

    TagCheckResult tag_result = checkDescriptorTag(sector.data(), sector.size());
    if (!tag_result.checksum_valid || !tag_result.crc_valid) {
      continue;
    }
    if (tag_result.tag.identifier != kTagIdentAnchorVolumeDescriptorPointer) {
      continue;
    }
    if (options_.verify_tag_location && tag_result.tag.location != candidate_lbn) {
      continue;
    }
    if (sector.size() < 32U) {
      continue;
    }

    AnchorVolumeDescriptor anchor;
    anchor.candidate_lbn = candidate_lbn;
    anchor.tag = tag_result.tag;
    anchor.main_vds.length = readLe32(sector.data() + 16);
    anchor.main_vds.location = readLe32(sector.data() + 20);
    anchor.reserve_vds.length = readLe32(sector.data() + 24);
    anchor.reserve_vds.location = readLe32(sector.data() + 28);
    valid_anchors.push_back(anchor);

    const ExtentAddress extents[2] = {anchor.main_vds, anchor.reserve_vds};
    for (const ExtentAddress& extent : extents) {
      if (extent.length == 0 || extent.location >= sector_count) {
        continue;
      }

      layout_ = VolumeLayout{};
      layout_.sector_size = options_.sector_size;
      try {
        parseVolumeDescriptorSequence(extent.location, extent.length);
      } catch (const UdfError& error) {
        last_error = error.what();
        last_error_code = error.code();
        layout_ = VolumeLayout{};
        layout_.sector_size = options_.sector_size;
        continue;
      }

      if (!layout_.logical_volumes.empty() && !layout_.partitions.empty()) {
        layout_.anchor = anchor;
        layout_.anchor_found = true;
        layout_.main_vds_lbn = extent.location;
        layout_.main_vds_length = extent.length;
        layout_.candidate_anchors = std::move(valid_anchors);
        parsed_ = true;
        return layout_;
      }
    }
  }

  if (!last_error.empty()) {
    throw UdfError(last_error, last_error_code);
  }
  throw UdfError("no valid Anchor Volume Descriptor Pointer found at sectors 256, N or N-256",
                 ErrorCode::NotFound);
}

void UdfReader::parseVolumeDescriptorSequence(uint32_t start_lbn,
                                             uint32_t length_bytes) {
  const uint32_t sector_size = options_.sector_size;
  const uint64_t descriptor_sectors64 =
      (static_cast<uint64_t>(length_bytes) + sector_size - 1U) / sector_size;
  const uint64_t start_byte = static_cast<uint64_t>(start_lbn) * sector_size;
  const uint64_t available_bytes =
      image_->size() > start_byte ? image_->size() - start_byte : 0;
  const uint32_t available_sectors =
      static_cast<uint32_t>(available_bytes / sector_size);
  const uint32_t descriptor_sectors =
      static_cast<uint32_t>(std::min<uint64_t>(descriptor_sectors64, available_sectors));
  const uint32_t sector_count = std::min(descriptor_sectors, kMaxVdsSectors);

  if (sector_count == 0) {
    throw UdfError("Volume Descriptor Sequence extent is empty or outside image",
                   ErrorCode::MalformedDescriptor);
  }

  for (uint32_t index = 0; index < sector_count; ++index) {
    const uint32_t lbn = start_lbn + index;
    const std::vector<uint8_t> sector = readSector(lbn);
    const TagCheckResult tag_result =
        checkDescriptorTag(sector.data(), sector.size());
    validateDescriptorTagOrThrow(sector.data(), sector.size());
    const DescriptorTag& tag = tag_result.tag;

    if (tag.identifier == 0 ||
        tag.identifier == kTagIdentTerminatingDescriptor) {
      break;
    }

    if (tag.identifier == kTagIdentPrimaryVolumeDescriptor) {
      if (sector.size() < 56U) {
        throw UdfError("Primary Volume Descriptor is truncated",
                       ErrorCode::TruncatedImage);
      }
      PrimaryVolumeDescriptor descriptor;
      descriptor.location_lbn = lbn;
      descriptor.tag = tag;
      descriptor.sequence_number = readLe32(sector.data() + 16);
      descriptor.primary_number = readLe32(sector.data() + 20);
      descriptor.volume_identifier = decodeDString(sector.data() + 24, 32);
      layout_.primary_descriptors.push_back(std::move(descriptor));
    } else if (tag.identifier == kTagIdentPartitionDescriptor) {
      if (sector.size() < 228U) {
        throw UdfError("Partition Descriptor is truncated", ErrorCode::TruncatedImage);
      }
      PartitionDescriptor descriptor;
      descriptor.location_lbn = lbn;
      descriptor.tag = tag;
      descriptor.sequence_number = readLe32(sector.data() + 16);
      descriptor.flags = readLe16(sector.data() + 20);
      descriptor.number = readLe16(sector.data() + 22);
      descriptor.contents = readEntityId(sector.data() + 24);
      descriptor.access_type = readLe32(sector.data() + 184);
      descriptor.start_lbn = readLe32(sector.data() + 188);
      descriptor.length_lbns = readLe32(sector.data() + 192);
      descriptor.implementation_identifier = readEntityId(sector.data() + 196);
      layout_.partitions.push_back(std::move(descriptor));
    } else if (tag.identifier == kTagIdentLogicalVolumeDescriptor) {
      if (sector.size() < 272U) {
        throw UdfError("Logical Volume Descriptor is truncated",
                       ErrorCode::TruncatedImage);
      }
      LogicalVolumeDescriptor descriptor;
      descriptor.location_lbn = lbn;
      descriptor.tag = tag;
      descriptor.sequence_number = readLe32(sector.data() + 16);
      descriptor.logical_block_size = readLe32(sector.data() + 212);
      if (descriptor.logical_block_size == 0) {
        descriptor.logical_block_size = sector_size;
      }
      descriptor.volume_identifier = decodeDString(sector.data() + 84, 128);
      descriptor.map_table_length = readLe32(sector.data() + 264);
      parsePartitionMapTable(descriptor, sector.data(), sector.size());
      layout_.logical_volumes.push_back(std::move(descriptor));
    }
  }
}

void UdfReader::parsePartitionMapTable(LogicalVolumeDescriptor& lvd,
                                       const uint8_t* sector,
                                       std::size_t sector_size) {
  constexpr std::size_t kMapTableOffset = 268;
  if (sector_size < kMapTableOffset) {
    throw UdfError("partition map table offset is outside sector",
                   ErrorCode::TruncatedImage);
  }

  const uint8_t* table = sector + kMapTableOffset;
  const std::size_t available = sector_size - kMapTableOffset;
  if (static_cast<uint64_t>(lvd.map_table_length) > available) {
    throw UdfError("partition map table exceeds descriptor sector",
                   ErrorCode::MalformedDescriptor);
  }

  std::size_t offset = 0;
  while (offset < lvd.map_table_length) {
    if (lvd.map_table_length - offset < 2U) {
      throw UdfError("truncated partition map entry", ErrorCode::MalformedDescriptor);
    }

    PartitionMap map;
    map.map_type = table[offset];
    map.map_length = table[offset + 1];
    if (map.map_length < 2U ||
        offset + static_cast<std::size_t>(map.map_length) > lvd.map_table_length) {
      throw UdfError("invalid partition map entry length",
                     ErrorCode::MalformedDescriptor);
    }

    if (map.map_type == 1U) {
      if (map.map_length < 6U) {
        throw UdfError("truncated Type 1 partition map",
                       ErrorCode::MalformedDescriptor);
      }
      map.volume_sequence_number = readLe16(table + offset + 2);
      map.partition_number = readLe16(table + offset + 4);
      map.kind = PartitionMapKind::Type1Physical;
    } else if (map.map_type == 2U) {
      if (map.map_length < 40U) {
        throw UdfError("truncated Type 2 partition map",
                       ErrorCode::MalformedDescriptor);
      }
      map.partition_identifier = readEntityId(table + offset + 4);
      map.volume_sequence_number = readLe16(table + offset + 36);
      map.partition_number = readLe16(table + offset + 38);

      if (map.partition_identifier.containsIdentifier("SPARABLE")) {
        map.kind = PartitionMapKind::Type2Sparable;
        if (map.map_length >= 64U) {
          map.packet_length = readLe16(table + offset + 40);
          map.sparing_table_count = table[offset + 42];
          map.sparing_table_size = readLe32(table + offset + 44);
          const uint8_t table_count =
              std::min<uint8_t>(map.sparing_table_count, 4U);
          for (uint8_t index = 0; index < table_count; ++index) {
            const std::size_t location_offset = offset + 48U +
                static_cast<std::size_t>(index) * 4U;
            if (location_offset + 4U > offset + map.map_length) {
              throw UdfError("sparing table location is outside map",
                             ErrorCode::MalformedDescriptor);
            }
            map.sparing_table_locations[index] =
                readLe32(table + location_offset);
          }
        }
      } else if (map.partition_identifier.containsIdentifier("VIRTUAL")) {
        map.kind = PartitionMapKind::Type2Virtual;
      } else if (map.partition_identifier.containsIdentifier("METADATA")) {
        map.kind = PartitionMapKind::Type2Metadata;
      } else {
        map.kind = PartitionMapKind::Unknown;
      }
    } else {
      map.kind = PartitionMapKind::Unknown;
    }

    lvd.maps.push_back(std::move(map));
    offset += map.map_length;
  }
}

AllocationChain UdfReader::parseAllocationChain(uint32_t file_entry_lbn,
                                               uint32_t partition_base) const {
  const std::vector<uint8_t> sector = readSector(file_entry_lbn);
  return parseFileEntrySector(sector.data(), file_entry_lbn, partition_base);
}

AllocationChain UdfReader::parseFileEntrySector(const uint8_t* sector,
                                                uint32_t entry_lbn,
                                                uint32_t partition_base) const {
  validateDescriptorTagOrThrow(sector, options_.sector_size);
  const TagCheckResult tag_result = checkDescriptorTag(sector, options_.sector_size);
  if (tag_result.tag.identifier != kTagIdentFileEntry) {
    throw UdfError("expected a File Entry for allocation descriptor chain",
                   ErrorCode::InvalidTagIdentifier);
  }
  if (options_.sector_size < 176U) {
    throw UdfError("File Entry sector is too small", ErrorCode::TruncatedImage);
  }

  const uint16_t icb_flags = readLe16(sector + 34);
  const uint8_t descriptor_kind = static_cast<uint8_t>(icb_flags & 0x0003U);
  const uint32_t extended_attribute_length = readLe32(sector + 168);
  const uint32_t allocation_descriptor_length = readLe32(sector + 172);
  const std::size_t descriptor_offset =
      176U + static_cast<std::size_t>(extended_attribute_length);

  if (descriptor_offset > options_.sector_size ||
      allocation_descriptor_length >
          options_.sector_size - descriptor_offset) {
    throw UdfError("allocation descriptor area is outside File Entry sector",
                   ErrorCode::MalformedDescriptor);
  }

  AllocationChain chain;
  chain.allocation_descriptor_kind = descriptor_kind;
  chain.file_entry_lbn = entry_lbn;
  parseAllocationDescriptorArray(
      sector + descriptor_offset, allocation_descriptor_length,
      descriptor_kind, partition_base, entry_lbn, chain, 0);
  return chain;
}

void UdfReader::parseAllocationDescriptorArray(
    const uint8_t* data, std::size_t length, uint8_t descriptor_kind,
    uint32_t partition_base, uint32_t /*entry_lbn*/, AllocationChain& chain,
    int depth) const {
  if (depth > static_cast<int>(options_.allocation_chain_limit)) {
    throw UdfError("allocation extent chain is too long",
                   ErrorCode::MalformedDescriptor);
  }
  if (descriptor_kind == 2U) {
    throw UdfError("extended allocation descriptors are not supported by this mapper",
                   ErrorCode::UnsupportedDescriptor);
  }

  const std::size_t stride = descriptor_kind == 1U ? 16U : 8U;
  std::size_t offset = 0;
  while (offset + stride <= length) {
    const uint32_t encoded_length = readLe32(data + offset);
    const auto extent_type = static_cast<AllocationExtentType>(
        (encoded_length >> 30) & 0x3U);
    const uint32_t extent_length = encoded_length & 0x3FFFFFFFU;
    const uint32_t raw_location = readLe32(data + offset + 4);
    const uint16_t partition_reference =
        descriptor_kind == 1U ? readLe16(data + offset + 8) : 0;

    const uint64_t resolved =
        static_cast<uint64_t>(raw_location) + partition_base;
    if (resolved > std::numeric_limits<uint32_t>::max()) {
      throw UdfError("allocation extent LBN exceeds 32 bits",
                     ErrorCode::IndexOutOfRange);
    }
    const uint32_t physical_lbn = static_cast<uint32_t>(resolved);

    AllocationExtent extent;
    extent.type = extent_type;
    extent.encoded_length = encoded_length;
    extent.length = extent_length;
    extent.raw_location = raw_location;
    extent.physical_lbn = physical_lbn;
    extent.partition_reference = partition_reference;

    if (extent_type == AllocationExtentType::NextExtentChain) {
      extent.chain_link = true;
      chain.extents.push_back(extent);

      const std::vector<uint8_t> next_sector = readSector(physical_lbn);
      validateDescriptorTagOrThrow(next_sector.data(), next_sector.size());
      const TagCheckResult next_tag =
          checkDescriptorTag(next_sector.data(), next_sector.size());
      if (next_tag.tag.identifier != kTagIdentAllocationExtentDescriptor) {
        throw UdfError("next extent chain target is not an Allocation Extent Descriptor",
                       ErrorCode::InvalidTagIdentifier);
      }
      if (next_sector.size() < 24U) {
        throw UdfError("Allocation Extent Descriptor is truncated",
                       ErrorCode::TruncatedImage);
      }
      const uint32_t next_ad_length = readLe32(next_sector.data() + 20);
      if (24U + static_cast<std::size_t>(next_ad_length) > next_sector.size()) {
        throw UdfError("chained allocation descriptor array is truncated",
                       ErrorCode::MalformedDescriptor);
      }
      parseAllocationDescriptorArray(next_sector.data() + 24, next_ad_length,
                                     descriptor_kind, partition_base,
                                     physical_lbn, chain, depth + 1);
    } else {
      chain.extents.push_back(extent);
    }

    offset += stride;
  }
}

std::vector<uint8_t> UdfReader::readChainPayload(
    const AllocationChain& chain) const {
  std::vector<uint8_t> payload;
  for (const AllocationExtent& extent : chain.extents) {
    if (extent.chain_link) {
      continue;
    }
    if (extent.type == AllocationExtentType::RecordedAllocated) {
      const uint64_t byte_offset =
          static_cast<uint64_t>(extent.physical_lbn) * options_.sector_size;
      if (byte_offset + extent.length > image_->size()) {
        throw UdfError("allocation extent data is outside image",
                       ErrorCode::ReadFailed);
      }
      std::vector<uint8_t> chunk = readBytes(byte_offset, extent.length);
      payload.insert(payload.end(), chunk.begin(), chunk.end());
    } else {
      payload.insert(payload.end(), extent.length, uint8_t{0});
    }
  }
  return payload;
}

VatMapping UdfReader::findLatestVat(uint32_t scan_sectors) const {
  if (!parsed_) {
    throw UdfError("parseVolume() must be called before locating the VAT",
                   ErrorCode::NotFound);
  }

  const uint64_t sector_count64 = image_->size() / options_.sector_size;
  if (sector_count64 > std::numeric_limits<uint32_t>::max()) {
    throw UdfError("image has too many sectors for VAT scan",
                   ErrorCode::UnsupportedDescriptor);
  }
  const uint32_t sector_count = static_cast<uint32_t>(sector_count64);
  const uint32_t window = scan_sectors != 0 ? scan_sectors : options_.vat_scan_sectors;
  const uint32_t first_lbn =
      sector_count > window ? sector_count - window : 0;

  for (uint32_t lbn = sector_count - 1U;; --lbn) {
    bool present = false;
    std::vector<uint8_t> sector = readSectorIfPresent(lbn, &present);
    if (present) {
      const TagCheckResult tag_result =
          checkDescriptorTag(sector.data(), sector.size());
      if (tag_result.checksum_valid && tag_result.crc_valid &&
          tag_result.tag.identifier == kTagIdentFileEntry &&
          (!options_.verify_tag_location || tag_result.tag.location == lbn) &&
          sector.size() > 27U && sector[27] == kIcbFileTypeVat) {
        uint32_t backing_start = 0;
        for (const PartitionDescriptor& partition : layout_.partitions) {
          const uint64_t begin = partition.start_lbn;
          const uint64_t end = begin + partition.length_lbns;
          if (static_cast<uint64_t>(lbn) >= begin &&
              static_cast<uint64_t>(lbn) < end) {
            backing_start = partition.start_lbn;
            break;
          }
        }

        try {
          const AllocationChain chain =
              parseFileEntrySector(sector.data(), lbn, backing_start);
          const std::vector<uint8_t> vat_data = readChainPayload(chain);
          return parseVatData(vat_data, lbn, backing_start);
        } catch (const UdfError&) {
          // A damaged or superseded candidate is skipped; continue toward
          // older sectors to find the latest intact VAT ICB.
        }
      }
    }

    if (lbn == first_lbn) {
      break;
    }
  }

  throw UdfError("no valid VAT ICB with FileType 248 was found near the last sector",
                 ErrorCode::NotFound);
}

VatMapping UdfReader::parseVatData(const std::vector<uint8_t>& data,
                                   uint32_t icb_lbn,
                                   uint32_t backing_partition_start) const {
  constexpr std::size_t kFixedVatHeaderSize = 152;
  if (data.size() < kFixedVatHeaderSize) {
    throw UdfError("VAT data is shorter than its fixed header",
                   ErrorCode::MalformedDescriptor);
  }

  VatHeaderInfo header;
  header.icb_lbn = icb_lbn;
  header.header_length = readLe16(data.data());
  header.implementation_use_length = readLe16(data.data() + 2);
  if (header.header_length < kFixedVatHeaderSize ||
      static_cast<std::size_t>(header.header_length) > data.size()) {
    throw UdfError("VAT header length is invalid", ErrorCode::MalformedDescriptor);
  }

  header.logical_volume_identifier = decodeDString(data.data() + 4, 128);
  header.previous_vat = readLe32(data.data() + 132);
  header.file_count = readLe32(data.data() + 136);
  header.directory_count = readLe32(data.data() + 140);
  header.minimum_read_revision = readLe16(data.data() + 144);
  header.minimum_write_revision = readLe16(data.data() + 146);
  header.maximum_write_revision = readLe16(data.data() + 148);
  header.entry_offset = header.header_length;
  header.backing_partition_start = backing_partition_start;

  const std::size_t entry_bytes = data.size() - header.entry_offset;
  const std::size_t entry_count = entry_bytes / sizeof(uint32_t);
  header.entries.reserve(entry_count);
  for (std::size_t index = 0; index < entry_count; ++index) {
    header.entries.push_back(
        readLe32(data.data() + header.entry_offset + index * sizeof(uint32_t)));
  }
  return VatMapping(std::move(header), backing_partition_start);
}

std::vector<SparingTableInfo> UdfReader::loadSparingTables(
    const PartitionMap& map) const {
  std::vector<SparingTableInfo> tables;
  const uint8_t count = std::min<uint8_t>(map.sparing_table_count, 4U);

  for (uint8_t index = 0; index < count; ++index) {
    SparingTableInfo table;
    table.location_lbn = map.sparing_table_locations[index];
    try {
      const std::vector<uint8_t> sector = readSector(table.location_lbn);
      const TagCheckResult tag_result =
          checkDescriptorTag(sector.data(), sector.size());
      table.tag = tag_result.tag;
      if (!tag_result.checksum_valid || !tag_result.crc_valid) {
        table.valid = false;
        table.error = "sparing table descriptor tag checksum or CRC failed";
        tables.push_back(std::move(table));
        continue;
      }
      if (sector.size() < 56U) {
        table.valid = false;
        table.error = "sparing table header is truncated";
        tables.push_back(std::move(table));
        continue;
      }

      table.identifier = readEntityId(sector.data() + 16);
      table.reallocation_table_length = readLe16(sector.data() + 48);
      table.sequence_number = readLe32(sector.data() + 52);

      const uint64_t required_size =
          56ULL + static_cast<uint64_t>(table.reallocation_table_length) * 8ULL;
      if (required_size > sector.size()) {
        table.valid = false;
        table.error = "sparing reallocation array is outside the sector";
        tables.push_back(std::move(table));
        continue;
      }
      if (!table.identifier.containsIdentifier("SPARING")) {
        table.valid = false;
        table.error = "sparing table EntityID does not identify a Sparing Table";
        tables.push_back(std::move(table));
        continue;
      }

      for (uint16_t entry_index = 0;
           entry_index < table.reallocation_table_length; ++entry_index) {
        const std::size_t entry_offset =
            56U + static_cast<std::size_t>(entry_index) * 8U;
        SparingEntry entry;
        entry.original_location = readLe32(sector.data() + entry_offset);
        entry.mapped_location = readLe32(sector.data() + entry_offset + 4);
        table.entries.push_back(entry);
      }
      table.valid = true;
    } catch (const UdfError& error) {
      table.valid = false;
      table.error = error.what();
    }
    tables.push_back(std::move(table));
  }

  return tables;
}

SparingTranslation UdfReader::translateSparable(
    const PartitionMap& map, const PartitionDescriptor& partition,
    uint32_t partition_lbn) const {
  SparingTranslation translation;
  translation.partition_lbn = partition_lbn;

  const uint32_t packet_length = map.packet_length != 0 ? map.packet_length : 32U;
  translation.packet_lbn = (partition_lbn / packet_length) * packet_length;
  translation.intra_packet_offset = partition_lbn - translation.packet_lbn;

  bool damaged_match = false;
  uint32_t damaged_base = 0;
  uint32_t damaged_table = 0;

  const std::vector<SparingTableInfo> tables = loadSparingTables(map);
  for (const SparingTableInfo& table : tables) {
    if (!table.valid) {
      continue;
    }
    for (const SparingEntry& entry : table.entries) {
      if (entry.original_location == kSparingFreeSlot) {
        continue;
      }
      if (entry.original_location != translation.packet_lbn) {
        continue;
      }

      const SpareSlotState state = classifySpareLocation(entry.mapped_location);
      if (state == SpareSlotState::Normal) {
        const uint64_t physical =
            static_cast<uint64_t>(entry.mapped_location) +
            translation.intra_packet_offset;
        if (physical > std::numeric_limits<uint32_t>::max()) {
          throw UdfError("sparing mapped LBN exceeds 32 bits",
                         ErrorCode::IndexOutOfRange);
        }
        translation.resolution = SparingResolution::Remapped;
        translation.mapped_base = entry.mapped_location;
        translation.table_lbn = table.location_lbn;
        translation.physical_lbn = static_cast<uint32_t>(physical);
        return translation;
      }

      if (state == SpareSlotState::DamagedSlot) {
        damaged_match = true;
        damaged_base = entry.mapped_location;
        damaged_table = table.location_lbn;
      } else {
        translation.resolution = SparingResolution::FreeSlot;
        translation.mapped_base = entry.mapped_location;
        translation.table_lbn = table.location_lbn;
        translation.physical_lbn = entry.mapped_location;
        return translation;
      }
    }
  }

  if (damaged_match) {
    translation.resolution = SparingResolution::DamagedSpare;
    translation.mapped_base = damaged_base;
    translation.table_lbn = damaged_table;
    translation.physical_lbn = damaged_base;
    return translation;
  }

  const uint64_t physical =
      static_cast<uint64_t>(partition.start_lbn) + partition_lbn;
  if (physical > std::numeric_limits<uint32_t>::max()) {
    throw UdfError("passthrough partition LBN exceeds 32 bits",
                   ErrorCode::IndexOutOfRange);
  }
  translation.resolution = SparingResolution::Passthrough;
  translation.physical_lbn = static_cast<uint32_t>(physical);
  return translation;
}

}  // namespace udf_archive
