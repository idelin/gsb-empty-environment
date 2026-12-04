#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace udf_archive {

inline constexpr uint32_t kDefaultSectorSize = 2048;
inline constexpr uint32_t kAvdpPrimarySector = 256;
inline constexpr uint32_t kAvdpTailOffset = 256;

inline constexpr uint16_t kTagIdentPrimaryVolumeDescriptor = 1;
inline constexpr uint16_t kTagIdentAnchorVolumeDescriptorPointer = 2;
inline constexpr uint16_t kTagIdentVolumeDescriptorPointer = 3;
inline constexpr uint16_t kTagIdentPartitionDescriptor = 5;
inline constexpr uint16_t kTagIdentLogicalVolumeDescriptor = 6;
inline constexpr uint16_t kTagIdentUnallocatedSpaceDescriptor = 7;
inline constexpr uint16_t kTagIdentTerminatingDescriptor = 8;
inline constexpr uint16_t kTagIdentAllocationExtentDescriptor = 258;
inline constexpr uint16_t kTagIdentFileEntry = 261;
inline constexpr uint16_t kTagIdentExtendedFileEntry = 262;

inline constexpr uint8_t kIcbFileTypeVat = 248;

inline constexpr uint32_t kSparingFreeSlot = 0xFFFFFFFFu;
inline constexpr uint32_t kSparingDamagedSlot = 0xFFFFFFF0u;

enum class ErrorCode {
  Ok = 0,
  ReadFailed,
  TruncatedImage,
  InvalidTagChecksum,
  InvalidDescriptorCrc,
  InvalidTagIdentifier,
  InvalidTagLocation,
  MalformedDescriptor,
  UnsupportedDescriptor,
  NotFound,
  IndexOutOfRange
};

class UdfError : public std::runtime_error {
 public:
  UdfError(std::string message, ErrorCode code);

  ErrorCode code() const noexcept;

 private:
  ErrorCode code_;
};

class IImage {
 public:
  virtual ~IImage() = default;

  virtual uint64_t size() const noexcept = 0;
  virtual void readAt(uint64_t offset, void* destination, std::size_t length) const = 0;
};

class MemoryImage final : public IImage {
 public:
  MemoryImage() = default;
  explicit MemoryImage(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}

  uint64_t size() const noexcept override;
  void readAt(uint64_t offset, void* destination, std::size_t length) const override;

  const std::vector<uint8_t>& bytes() const noexcept { return bytes_; }

 private:
  std::vector<uint8_t> bytes_;
};

class FileImage final : public IImage {
 public:
  explicit FileImage(const std::string& path);

  uint64_t size() const noexcept override;
  void readAt(uint64_t offset, void* destination, std::size_t length) const override;

 private:
  mutable std::ifstream stream_;
  uint64_t size_ = 0;
};

uint16_t readLe16(const uint8_t* pointer) noexcept;
uint32_t readLe32(const uint8_t* pointer) noexcept;
uint64_t readLe64(const uint8_t* pointer) noexcept;

uint8_t computeTagChecksum(const uint8_t tag[16]) noexcept;
bool verifyTagChecksum(const uint8_t tag[16]) noexcept;

/// CRC-ITU-T/CRC-16/XMODEM-style ECMA-167 descriptor CRC: poly 0x1021,
/// initial value zero, no reflection and no final XOR.
uint16_t crcItuT(const uint8_t* data, std::size_t length,
                 uint16_t initial = 0) noexcept;

struct DescriptorTag {
  uint16_t identifier = 0;
  uint16_t descriptor_version = 2;
  uint8_t checksum = 0;
  uint8_t reserved = 0;
  uint16_t serial_number = 1;
  uint16_t descriptor_crc = 0;
  uint16_t crc_length = 0;
  uint32_t location = 0;
};

DescriptorTag parseDescriptorTag(const uint8_t* data, std::size_t available);

struct TagCheckResult {
  DescriptorTag tag;
  bool checksum_valid = false;
  bool crc_valid = false;
  uint16_t computed_crc = 0;
};

TagCheckResult checkDescriptorTag(const uint8_t* buffer, std::size_t buffer_size);
void validateDescriptorTagOrThrow(const uint8_t* buffer, std::size_t buffer_size);

struct ExtentAddress {
  uint32_t length = 0;
  uint32_t location = 0;
};

struct LbAddress {
  uint32_t logical_block = 0;
  uint16_t partition_reference = 0;
};

struct EntityId {
  uint8_t flags = 0;
  std::array<char, 23> identifier{};
  std::array<uint8_t, 8> suffix{};

  std::string identifierText() const;
  bool containsIdentifier(std::string_view needle) const;
};

enum class PartitionMapKind {
  Unknown,
  Type1Physical,
  Type2Virtual,
  Type2Sparable,
  Type2Metadata
};

struct PartitionMap {
  uint8_t map_type = 0;
  uint8_t map_length = 0;
  uint16_t volume_sequence_number = 0;
  uint16_t partition_number = 0;
  EntityId partition_identifier;
  PartitionMapKind kind = PartitionMapKind::Unknown;

  uint16_t packet_length = 0;
  uint8_t sparing_table_count = 0;
  uint32_t sparing_table_size = 0;
  std::array<uint32_t, 4> sparing_table_locations{};
};

struct PartitionDescriptor {
  uint32_t location_lbn = 0;
  DescriptorTag tag;
  uint32_t sequence_number = 0;
  uint16_t flags = 0;
  uint16_t number = 0;
  EntityId contents;
  uint32_t access_type = 0;
  uint32_t start_lbn = 0;
  uint32_t length_lbns = 0;
  EntityId implementation_identifier;
};

struct PrimaryVolumeDescriptor {
  uint32_t location_lbn = 0;
  DescriptorTag tag;
  uint32_t sequence_number = 0;
  uint32_t primary_number = 0;
  std::string volume_identifier;
};

struct LogicalVolumeDescriptor {
  uint32_t location_lbn = 0;
  DescriptorTag tag;
  uint32_t sequence_number = 0;
  uint32_t logical_block_size = kDefaultSectorSize;
  std::string volume_identifier;
  uint32_t map_table_length = 0;
  std::vector<PartitionMap> maps;
};

struct AnchorVolumeDescriptor {
  uint32_t candidate_lbn = 0;
  DescriptorTag tag;
  ExtentAddress main_vds;
  ExtentAddress reserve_vds;
};

struct VolumeLayout {
  uint32_t sector_size = kDefaultSectorSize;
  AnchorVolumeDescriptor anchor;
  bool anchor_found = false;
  uint32_t main_vds_lbn = 0;
  uint32_t main_vds_length = 0;
  std::vector<AnchorVolumeDescriptor> candidate_anchors;
  std::vector<PrimaryVolumeDescriptor> primary_descriptors;
  std::vector<PartitionDescriptor> partitions;
  std::vector<LogicalVolumeDescriptor> logical_volumes;
};

struct ParseOptions {
  uint32_t sector_size = kDefaultSectorSize;
  bool verify_tag_location = true;
  uint32_t vat_scan_sectors = 512;
  uint32_t allocation_chain_limit = 32;
};

enum class AllocationExtentType : uint8_t {
  RecordedAllocated = 0,
  UnrecordedAllocated = 1,
  NotRecordedNotAllocated = 2,
  NextExtentChain = 3
};

struct AllocationExtent {
  AllocationExtentType type = AllocationExtentType::RecordedAllocated;
  uint32_t encoded_length = 0;
  uint32_t length = 0;
  uint32_t raw_location = 0;
  uint32_t physical_lbn = 0;
  uint16_t partition_reference = 0;
  bool chain_link = false;
};

struct AllocationChain {
  uint8_t allocation_descriptor_kind = 0;
  uint32_t file_entry_lbn = 0;
  std::vector<AllocationExtent> extents;
};

struct VatHeaderInfo {
  uint32_t icb_lbn = 0;
  uint16_t header_length = 0;
  uint16_t implementation_use_length = 0;
  std::string logical_volume_identifier;
  uint32_t previous_vat = kSparingFreeSlot;
  uint32_t file_count = 0;
  uint32_t directory_count = 0;
  uint16_t minimum_read_revision = 0;
  uint16_t minimum_write_revision = 0;
  uint16_t maximum_write_revision = 0;
  std::size_t entry_offset = 0;
  std::vector<uint32_t> entries;
  uint32_t backing_partition_start = 0;
};

class VatMapping {
 public:
  VatMapping() = default;
  VatMapping(VatHeaderInfo header, uint32_t backing_partition_start);

  const VatHeaderInfo& header() const noexcept { return header_; }
  std::size_t size() const noexcept { return header_.entries.size(); }
  uint32_t rawEntry(std::size_t virtual_lbn) const;
  uint32_t resolve(std::size_t virtual_lbn) const;

 private:
  VatHeaderInfo header_;
  uint32_t backing_partition_start_ = 0;
};

struct SparingEntry {
  uint32_t original_location = 0;
  uint32_t mapped_location = 0;
};

struct SparingTableInfo {
  uint32_t location_lbn = 0;
  DescriptorTag tag;
  EntityId identifier;
  uint16_t reallocation_table_length = 0;
  uint32_t sequence_number = 0;
  std::vector<SparingEntry> entries;
  bool valid = false;
  std::string error;
};

enum class SpareSlotState { Normal, AvailableSlot, DamagedSlot };

SpareSlotState classifySpareLocation(uint32_t location) noexcept;

enum class SparingResolution {
  Passthrough,
  Remapped,
  DamagedSpare,
  FreeSlot,
  Unavailable
};

struct SparingTranslation {
  SparingResolution resolution = SparingResolution::Passthrough;
  uint32_t partition_lbn = 0;
  uint32_t packet_lbn = 0;
  uint32_t intra_packet_offset = 0;
  uint32_t physical_lbn = 0;
  uint32_t mapped_base = 0;
  uint32_t table_lbn = 0;
};

class UdfReader {
 public:
  UdfReader(std::shared_ptr<IImage> image, ParseOptions options = {});

  const VolumeLayout& parseVolume();
  const VolumeLayout& layout() const noexcept { return layout_; }
  const ParseOptions& options() const noexcept { return options_; }

  std::vector<uint8_t> readSector(uint32_t lbn) const;
  std::vector<uint8_t> readBytes(uint64_t offset, std::size_t length) const;
  TagCheckResult checkSectorTag(uint32_t lbn) const;

  const PartitionDescriptor* findPartition(uint16_t partition_number) const;
  const PartitionMap* findMap(PartitionMapKind kind) const;

  AllocationChain parseAllocationChain(uint32_t file_entry_lbn,
                                      uint32_t partition_base = 0) const;
  std::vector<uint8_t> readChainPayload(const AllocationChain& chain) const;

  VatMapping findLatestVat(uint32_t scan_sectors = 0) const;
  std::vector<SparingTableInfo> loadSparingTables(const PartitionMap& map) const;
  SparingTranslation translateSparable(const PartitionMap& map,
                                       const PartitionDescriptor& partition,
                                       uint32_t partition_lbn) const;

 private:
  std::vector<uint8_t> readSectorIfPresent(uint32_t lbn, bool* present) const;
  void parseVolumeDescriptorSequence(uint32_t start_lbn, uint32_t length_bytes);
  void parsePartitionMapTable(LogicalVolumeDescriptor& lvd,
                              const uint8_t* sector, std::size_t sector_size);
  AllocationChain parseFileEntrySector(const uint8_t* sector,
                                        uint32_t entry_lbn,
                                        uint32_t partition_base) const;
  void parseAllocationDescriptorArray(const uint8_t* data, std::size_t length,
                                       uint8_t descriptor_kind,
                                       uint32_t partition_base,
                                       uint32_t entry_lbn,
                                       AllocationChain& chain,
                                       int depth) const;
  VatMapping parseVatData(const std::vector<uint8_t>& data, uint32_t icb_lbn,
                          uint32_t backing_partition_start) const;

  std::shared_ptr<IImage> image_;
  ParseOptions options_;
  VolumeLayout layout_;
  bool parsed_ = false;
};

}  // namespace udf_archive
