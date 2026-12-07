#include "minix_guard/minix_guard.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace minix_guard {

namespace {

constexpr std::uint32_t kDirectZones = 7;
constexpr std::uint32_t kInodeZoneCount = 10;
constexpr std::uint64_t kSuperblockSize = 28;
constexpr std::uint64_t kPointerInspectionBudget = 50'000'000ULL;
constexpr std::uint16_t kModeTypeMask = 0xF000;
constexpr std::uint16_t kModeDirectory = 0x4000;
constexpr std::uint16_t kModeRegular = 0x8000;
constexpr std::uint16_t kModeSymlink = 0xA000;
constexpr std::uint32_t kRootInode = 1;

bool checkedAdd(std::uint64_t left, std::uint64_t right,
                std::uint64_t& result) {
  if (right > std::numeric_limits<std::uint64_t>::max() - left) {
    return false;
  }
  result = left + right;
  return true;
}

bool checkedMultiply(std::uint64_t left, std::uint64_t right,
                     std::uint64_t& result) {
  if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left) {
    return false;
  }
  result = left * right;
  return true;
}

std::uint16_t readLe16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(data[0]) |
      (static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t readLe32(const std::uint8_t* data) {
  return static_cast<std::uint32_t>(data[0]) |
         (static_cast<std::uint32_t>(data[1]) << 8U) |
         (static_cast<std::uint32_t>(data[2]) << 16U) |
         (static_cast<std::uint32_t>(data[3]) << 24U);
}

bool isPowerOfTwo(std::uint64_t value) {
  return value != 0 && (value & (value - 1)) == 0;
}

bool intervalsOverlap(std::uint64_t firstBegin, std::uint64_t firstEnd,
                      std::uint64_t secondBegin, std::uint64_t secondEnd) {
  return firstBegin < secondEnd && secondBegin < firstEnd;
}

std::uint64_t ceilDivide(std::uint64_t value, std::uint64_t divisor) {
  return value / divisor + (value % divisor != 0);
}

std::string blockMessage(const char* what, std::uint32_t block,
                         std::uint32_t firstInode, std::uint32_t secondInode) {
  std::string message = std::string(what) + " " + std::to_string(block);
  if (firstInode != 0) {
    message += " is used by inode " + std::to_string(firstInode);
    if (secondInode != 0) {
      message += " and inode " + std::to_string(secondInode);
    }
  }
  return message;
}

}  // namespace

namespace {

struct Geometry {
  std::uint64_t blockSize = 0;
  std::uint64_t zoneSize = 0;
  std::uint64_t totalBlocks = 0;
  std::uint64_t totalZones = 0;
  std::uint64_t imapBegin = 0;
  std::uint64_t imapEnd = 0;
  std::uint64_t zmapBegin = 0;
  std::uint64_t zmapEnd = 0;
  std::uint64_t inodeTableBegin = 0;
  std::uint64_t inodeTableEnd = 0;
  std::uint64_t dataBegin = 0;
  std::uint64_t dataEnd = 0;
  std::uint32_t inodeCount = 0;
  std::uint32_t firstDataZone = 0;
};

class Detector {
 public:
  Detector(const std::uint8_t* image, std::size_t size)
      : image_(image), size_(static_cast<std::uint64_t>(size)) {}

  Inspection run() {
    if (image_ == nullptr && size_ != 0) {
      add(ErrorCode::ImageReadError, "image pointer is null", 0);
      return std::move(result_);
    }
    if (!parseAndValidateSuperblock()) {
      return std::move(result_);
    }
    if (!collectActiveInodes()) {
      return std::move(result_);
    }
    auditInodes();
    detectDirectoryCycles();
    return std::move(result_);
  }

 private:
  struct Inode {
    std::uint32_t number = 0;
    std::uint16_t mode = 0;
    std::uint32_t size = 0;
    std::array<std::uint32_t, kInodeZoneCount> zones{};
    std::uint64_t tableOffset = 0;
  };

  struct BlockOwner {
    std::uint32_t inode = 0;
    bool indirect = false;
    std::uint16_t level = 0;
  };

  void add(ErrorCode code, std::string message, std::uint64_t imageOffset,
           std::uint32_t inode = 0, std::uint32_t block = 0) {
    const auto key =
        std::make_tuple(static_cast<std::uint16_t>(code), imageOffset, inode,
                        block, message);
    if (!findingKeys_.insert(key).second) {
      return;
    }
    result_.findings.push_back(
        Finding{code, std::move(message), imageOffset, inode, block});
  }

  bool parseAndValidateSuperblock() {
    if (size_ < kSuperblockOffset + kSuperblockSize) {
      add(ErrorCode::ImageTooSmall,
          "image is too small for the Minix3 superblock at offset 1024",
          kSuperblockOffset);
      return false;
    }

    const std::uint8_t* raw = image_ + kSuperblockOffset;
    Minix3Superblock super;
    super.inodes = readLe32(raw);
    super.imapBlocks = readLe16(raw + 6);
    super.zmapBlocks = readLe16(raw + 8);
    super.firstDataZone = readLe16(raw + 10);
    super.logZoneSize = readLe16(raw + 12);
    super.maxFileSize = readLe32(raw + 14);
    super.magic = readLe16(raw + 18);
    super.blockSize = readLe16(raw + 22);
    super.diskVersion = raw[24];
    result_.superblock = super;

    if (super.magic != kMinix3Magic) {
      add(ErrorCode::BadMagic,
          "superblock magic is not Minix3 0x4D5A", kSuperblockOffset + 18);
      return false;
    }
    if (super.blockSize < 1024 || !isPowerOfTwo(super.blockSize)) {
      add(ErrorCode::InvalidBlockSize,
          "superblock block size must be a power of two and at least 1024",
          kSuperblockOffset + 22);
      return false;
    }
    if (super.logZoneSize > 31) {
      add(ErrorCode::InvalidZoneGeometry,
          "superblock log zone size is too large", kSuperblockOffset + 12);
      return false;
    }
    if (super.inodes == 0) {
      add(ErrorCode::InvalidInodeCount,
          "superblock declares no inodes", kSuperblockOffset);
      return false;
    }
    if (super.imapBlocks == 0) {
      add(ErrorCode::InvalidBitmapBlockCount,
          "inode bitmap has no blocks", kSuperblockOffset + 6);
      return false;
    }
    if (super.zmapBlocks == 0) {
      add(ErrorCode::InvalidBitmapBlockCount,
          "zone bitmap has no blocks", kSuperblockOffset + 8);
      return false;
    }
    if (super.firstDataZone == 0) {
      add(ErrorCode::InvalidFirstDataZone,
          "first data zone is zero", kSuperblockOffset + 10);
      return false;
    }

    Geometry geometry;
    geometry.blockSize = super.blockSize;
    geometry.inodeCount = super.inodes;
    geometry.firstDataZone = super.firstDataZone;
    geometry.totalBlocks = size_ / geometry.blockSize;
    result_.totalBlocks = geometry.totalBlocks;

    std::uint64_t zoneSize = 0;
    if (!checkedMultiply(geometry.blockSize,
                         std::uint64_t{1} << super.logZoneSize, zoneSize)) {
      add(ErrorCode::GeometryOverflow, "zone size multiplication overflow",
          kSuperblockOffset + 12);
      return false;
    }
    geometry.zoneSize = zoneSize;
    geometry.totalZones = size_ / geometry.zoneSize;
    result_.totalZones = geometry.totalZones;

    std::uint64_t imapBytes = 0;
    std::uint64_t zmapBytes = 0;
    std::uint64_t inodeBytes = 0;
    std::uint64_t inodeBlocks = 0;
    std::uint64_t inodeTableBytes = 0;
    if (!checkedMultiply(super.imapBlocks, geometry.blockSize, imapBytes) ||
        !checkedMultiply(super.zmapBlocks, geometry.blockSize, zmapBytes) ||
        !checkedMultiply(super.inodes, kInodeSize, inodeBytes)) {
      add(ErrorCode::GeometryOverflow,
          "superblock geometry multiplication overflow",
          kSuperblockOffset);
      return false;
    }
    inodeBlocks = ceilDivide(inodeBytes, geometry.blockSize);
    if (!checkedMultiply(inodeBlocks, geometry.blockSize, inodeTableBytes)) {
      add(ErrorCode::GeometryOverflow,
          "inode table byte size multiplication overflow",
          kSuperblockOffset);
      return false;
    }
    if (!checkedMultiply(std::uint64_t{2}, geometry.blockSize,
                         geometry.imapBegin) ||
        !checkedAdd(geometry.imapBegin, imapBytes, geometry.imapEnd)) {
      add(ErrorCode::GeometryOverflow,
          "inode or zone bitmap offset overflow", kSuperblockOffset);
      return false;
    }
    geometry.zmapBegin = geometry.imapEnd;
    if (!checkedAdd(geometry.zmapBegin, zmapBytes, geometry.zmapEnd)) {
      add(ErrorCode::GeometryOverflow,
          "zone bitmap offset overflow", kSuperblockOffset);
      return false;
    }
    geometry.inodeTableBegin = geometry.zmapEnd;
    if (!checkedAdd(geometry.inodeTableBegin, inodeTableBytes,
                    geometry.inodeTableEnd)) {
      add(ErrorCode::GeometryOverflow,
          "inode table offset overflow", kSuperblockOffset);
      return false;
    }
    if (!checkedMultiply(super.firstDataZone, geometry.zoneSize,
                         geometry.dataBegin)) {
      add(ErrorCode::GeometryOverflow,
          "first data zone byte offset overflow", kSuperblockOffset + 10);
      return false;
    }
    if (!checkedMultiply(geometry.totalZones, geometry.zoneSize,
                         geometry.dataEnd)) {
      add(ErrorCode::GeometryOverflow,
          "data region byte extent overflow", kSuperblockOffset);
      return false;
    }

    if (geometry.imapBegin < kSuperblockOffset + kSuperblockSize ||
        geometry.imapEnd > size_) {
      add(ErrorCode::MetadataOutOfBounds,
          "inode bitmap lies outside the image or overlaps the superblock",
          geometry.imapBegin);
    }
    if (geometry.zmapEnd > size_) {
      add(ErrorCode::MetadataOutOfBounds,
          "zone bitmap lies outside the image", geometry.zmapBegin);
    }
    if (geometry.inodeTableEnd > size_) {
      add(ErrorCode::InodeTableOutOfBounds,
          "inode table lies outside the image", geometry.inodeTableBegin);
    }
    if (geometry.dataBegin >= size_ || geometry.dataEnd > size_ ||
        geometry.totalZones <= super.firstDataZone) {
      add(ErrorCode::DataRegionOutOfBounds,
          "data region lies outside the image or has no zones",
          geometry.dataBegin);
    }
    if (geometry.dataBegin < geometry.inodeTableEnd) {
      add(ErrorCode::MetadataOverlap,
          "first data byte " + std::to_string(geometry.dataBegin) +
              " overlaps inode bitmap, zone bitmap, or inode table ending at " +
              std::to_string(geometry.inodeTableEnd),
          geometry.dataBegin);
    }
    if (intervalsOverlap(geometry.imapBegin, geometry.imapEnd,
                         geometry.zmapBegin, geometry.zmapEnd) ||
        intervalsOverlap(geometry.imapBegin, geometry.imapEnd,
                         geometry.inodeTableBegin, geometry.inodeTableEnd) ||
        intervalsOverlap(geometry.zmapBegin, geometry.zmapEnd,
                         geometry.inodeTableBegin, geometry.inodeTableEnd)) {
      add(ErrorCode::MetadataOverlap,
          "filesystem metadata byte ranges overlap", geometry.imapBegin);
    }

    const std::uint64_t imapBits =
        (geometry.imapEnd - geometry.imapBegin) * 8U;
    if (imapBits < static_cast<std::uint64_t>(super.inodes) + 1U) {
      add(ErrorCode::InodeBitmapTooSmall,
          "inode bitmap does not cover all inode numbers",
          geometry.imapBegin);
    }
    const std::uint64_t zmapBits =
        (geometry.zmapEnd - geometry.zmapBegin) * 8U;
    if (zmapBits < geometry.totalZones) {
      add(ErrorCode::ZoneBitmapTooSmall,
          "zone bitmap does not cover all zones", geometry.zmapBegin);
    }

    if (!result_.findings.empty()) {
      return false;
    }

    geometry_ = geometry;
    return true;
  }

  bool bitmapBit(const std::uint8_t* bitmap, std::uint64_t bit) const {
    return (bitmap[bit / 8U] & (std::uint8_t{1} << (bit % 8U))) != 0;
  }

  bool collectActiveInodes() {
    const std::uint8_t* imap = image_ + geometry_.imapBegin;
    inodes_.clear();
    for (std::uint64_t number = 1;
         number <= static_cast<std::uint64_t>(geometry_.inodeCount);
         ++number) {
      if (!bitmapBit(imap, number)) {
        continue;
      }
      std::uint64_t tableOffset = 0;
      if (!checkedMultiply(number - 1, kInodeSize, tableOffset) ||
          !checkedAdd(geometry_.inodeTableBegin, tableOffset, tableOffset) ||
          tableOffset + kInodeSize > size_) {
        add(ErrorCode::InodeSlotOutOfBounds,
            "active inode " + std::to_string(number) +
                " has no in-image inode table slot",
            tableOffset, static_cast<std::uint32_t>(number));
        continue;
      }
      const std::uint8_t* raw = image_ + tableOffset;
      Inode inode;
      inode.number = static_cast<std::uint32_t>(number);
      inode.mode = readLe16(raw);
      inode.size = readLe32(raw + 8);
      inode.tableOffset = tableOffset;
      for (std::uint32_t index = 0; index < kInodeZoneCount; ++index) {
        inode.zones[index] = readLe32(raw + 24 + index * 4U);
      }
      inodes_.emplace(inode.number, inode);
    }
    return true;
  }

  static std::uint16_t inodeType(std::uint16_t mode) {
    return static_cast<std::uint16_t>(mode & kModeTypeMask);
  }

  bool shouldTraverse(const Inode& inode) const {
    const std::uint16_t type = inodeType(inode.mode);
    return type == kModeDirectory || type == kModeRegular ||
           type == kModeSymlink;
  }

  std::uint64_t pointerCapacity() const {
    const std::uint64_t entries = geometry_.blockSize / 4U;
    std::uint64_t entriesSquared = 0;
    std::uint64_t entriesCubed = 0;
    if (!checkedMultiply(entries, entries, entriesSquared) ||
        !checkedMultiply(entriesSquared, entries, entriesCubed)) {
      return std::numeric_limits<std::uint64_t>::max();
    }
    if (entriesCubed >
        std::numeric_limits<std::uint64_t>::max() - entriesSquared - entries -
            kDirectZones) {
      return std::numeric_limits<std::uint64_t>::max();
    }
    return kDirectZones + entries + entriesSquared + entriesCubed;
  }

  void auditInodes() {
    for (const auto& entry : inodes_) {
      const Inode& inode = entry.second;
      if (!shouldTraverse(inode)) {
        continue;
      }
      auditInode(inode);
      if (resourceLimitHit_) {
        return;
      }
    }
  }

  void auditInode(const Inode& inode) {
    const bool directory = inodeType(inode.mode) == kModeDirectory;
    if (directory) {
      directoryDotSeen_.emplace(inode.number, false);
      directoryDotDotSeen_.emplace(inode.number, false);
      directoryEdges_.emplace(inode.number, std::set<std::uint32_t>{});
    }

    if (result_.superblock->maxFileSize != 0 &&
        inode.size > result_.superblock->maxFileSize) {
      add(ErrorCode::InvalidInodeSize,
          "inode size exceeds the superblock maximum file size",
          inode.tableOffset, inode.number);
    }

    const std::uint64_t neededZones =
        inode.size == 0
            ? 0
            : static_cast<std::uint64_t>(inode.size) / geometry_.zoneSize +
                  (static_cast<std::uint64_t>(inode.size) %
                       geometry_.zoneSize !=
                   0);
    const std::uint64_t capacity = pointerCapacity();
    std::uint64_t traversableZones = neededZones;
    if (neededZones > capacity) {
      add(ErrorCode::InvalidInodeSize,
          "inode size requires more zones than its pointer hierarchy can "
          "address",
          inode.tableOffset, inode.number);
      traversableZones = capacity;
    }

    if (directory) {
      if ((static_cast<std::uint64_t>(inode.size) % kDirectoryEntrySize) != 0) {
        add(ErrorCode::DirectorySizeMisaligned,
            "directory size is not a multiple of the 64-byte entry size",
            inode.tableOffset, inode.number);
      }
      if (static_cast<std::uint64_t>(inode.size) > size_) {
        add(ErrorCode::DirectoryTooLarge,
            "directory size exceeds the disk image size",
            inode.tableOffset, inode.number);
        return;
      }
    }

    const std::uint64_t directLimit =
        std::min<std::uint64_t>(kDirectZones, traversableZones);
    for (std::uint64_t index = 0; index < directLimit; ++index) {
      walkDataBlock(inode.zones[static_cast<std::size_t>(index)], inode,
                    static_cast<std::uint32_t>(index), 0, directory);
      if (resourceLimitHit_) {
        return;
      }
    }

    std::uint64_t remaining = traversableZones - directLimit;
    const std::uint64_t entries = geometry_.blockSize / 4U;

    std::uint64_t covered = std::min(remaining, entries);
    if (covered != 0 && inode.zones[7] != 0) {
      walkIndirect(inode.zones[7], 1, inode, covered,
                   static_cast<std::uint32_t>(kDirectZones), 0, directory);
      if (resourceLimitHit_) {
        return;
      }
    }
    remaining -= covered;

    std::uint64_t square = 0;
    if (!checkedMultiply(entries, entries, square)) {
      square = std::numeric_limits<std::uint64_t>::max();
    }
    covered = std::min(remaining, square);
    if (covered != 0 && inode.zones[8] != 0) {
      walkIndirect(
          inode.zones[8], 2, inode, covered,
          static_cast<std::uint32_t>(kDirectZones + entries), 0, directory);
      if (resourceLimitHit_) {
        return;
      }
    }
    remaining -= covered;

    std::uint64_t cube = 0;
    if (!checkedMultiply(square, entries, cube)) {
      cube = std::numeric_limits<std::uint64_t>::max();
    }
    covered = std::min(remaining, cube);
    if (covered != 0 && inode.zones[9] != 0) {
      walkIndirect(inode.zones[9], 3, inode, covered,
                   static_cast<std::uint32_t>(kDirectZones + entries + square),
                   0, directory);
    }
  }

  bool validateDataBlock(std::uint32_t block, const Inode& inode,
                         bool indirectTableContext,
                         std::uint64_t pointerOffset) {
    if (block < geometry_.firstDataZone || block >= geometry_.totalZones) {
      const ErrorCode code = indirectTableContext
                                 ? ErrorCode::IndirectBlockOutOfRange
                                 : ErrorCode::BlockOutOfRange;
      add(code,
          "block " + std::to_string(block) + " is outside the data zone range [" +
              std::to_string(geometry_.firstDataZone) + ", " +
              std::to_string(geometry_.totalZones) + ")",
          pointerOffset, inode.number, block);
      return false;
    }
    std::uint64_t byteOffset = 0;
    if (!checkedMultiply(block, geometry_.zoneSize, byteOffset) ||
        byteOffset >= size_ || geometry_.zoneSize > size_ - byteOffset) {
      add(indirectTableContext ? ErrorCode::IndirectBlockOutOfRange
                               : ErrorCode::BlockOutOfRange,
          "block " + std::to_string(block) +
              " has no complete backing bytes in the image",
          pointerOffset, inode.number, block);
      return false;
    }
    return true;
  }

  void walkDataBlock(std::uint32_t block, const Inode& inode,
                     std::uint32_t logicalZone, std::uint32_t currentTable,
                     bool directory) {
    if (block == 0) {
      return;
    }
    if (indirectPath_.count(block) != 0) {
      add(block == currentTable ? ErrorCode::IndirectBlockSelfReference
                                : ErrorCode::IndirectBlockCycle,
          "data pointer " + std::to_string(block) +
              " refers back to an indirect block table",
          inode.tableOffset + 24U, inode.number, block);
      return;
    }
    const std::uint64_t pointerOffset =
        currentTable == 0 ? inode.tableOffset + 24U + 4U * logicalZone
                          : indirectTableOffset_ +
                                4U * (logicalZone % (geometry_.blockSize / 4U));
    if (!validateDataBlock(block, inode, false, pointerOffset)) {
      return;
    }

    auto owner = blockOwners_.find(block);
    if (owner != blockOwners_.end()) {
      if (owner->second.indirect) {
        add(ErrorCode::BlockRoleAlias,
            blockMessage("block", block, owner->second.inode, inode.number) +
                " as both a data block and an indirect table",
            pointerOffset, inode.number, block);
      } else {
        add(ErrorCode::DataBlockAlias,
            blockMessage("data block", block, owner->second.inode,
                         inode.number),
            pointerOffset, inode.number, block);
      }
      return;
    }
    blockOwners_.emplace(
        block, BlockOwner{inode.number, false, 0});

    if (directory) {
      scanDirectoryBlock(inode, block, logicalZone);
    }
  }

  void walkIndirect(std::uint32_t block, std::uint16_t level,
                    const Inode& inode, std::uint64_t neededZones,
                    std::uint32_t logicalStart, std::uint32_t parentTable,
                    bool directory) {
    if (neededZones == 0 || resourceLimitHit_) {
      return;
    }
    if (indirectPath_.count(block) != 0) {
      add(block == parentTable ? ErrorCode::IndirectBlockSelfReference
                               : ErrorCode::IndirectBlockCycle,
          "indirect block " + std::to_string(block) +
              " closes an indirect-block cycle",
          inode.tableOffset, inode.number, block);
      return;
    }
    if (!validateDataBlock(block, inode, true, inode.tableOffset)) {
      return;
    }

    auto owner = blockOwners_.find(block);
    if (owner != blockOwners_.end()) {
      if (owner->second.indirect) {
        add(ErrorCode::IndirectBlockAlias,
            blockMessage("indirect block", block, owner->second.inode,
                         inode.number),
            inode.tableOffset, inode.number, block);
      } else {
        add(ErrorCode::BlockRoleAlias,
            blockMessage("block", block, owner->second.inode, inode.number) +
                " as both a data block and an indirect table",
            inode.tableOffset, inode.number, block);
      }
      return;
    }
    blockOwners_.emplace(block, BlockOwner{inode.number, true, level});

    const std::uint64_t tableBytes = geometry_.blockSize;
    std::uint64_t tableOffset = 0;
    if (!checkedMultiply(block, geometry_.zoneSize, tableOffset) ||
        tableOffset >= size_ || tableBytes > size_ - tableOffset) {
      add(ErrorCode::IndirectBlockOutOfRange,
          "indirect block " + std::to_string(block) +
              " has no complete table in the image",
          inode.tableOffset, inode.number, block);
      return;
    }

    const std::uint64_t entries = geometry_.blockSize / 4U;
    std::uint64_t childCapacity = 1;
    for (std::uint16_t depth = 1; depth < level; ++depth) {
      if (!checkedMultiply(childCapacity, entries, childCapacity)) {
        childCapacity = std::numeric_limits<std::uint64_t>::max();
        break;
      }
    }
    const std::uint64_t entriesToInspect =
        std::min(entries, ceilDivide(neededZones, childCapacity));

    indirectPath_.insert(block);
    std::uint64_t remaining = neededZones;
    for (std::uint64_t index = 0; index < entriesToInspect; ++index) {
      ++inspectedPointers_;
      if (inspectedPointers_ > kPointerInspectionBudget) {
        add(ErrorCode::ResourceLimitExceeded,
            "indirect pointer traversal exceeded the inspection budget",
            inode.tableOffset, inode.number, block);
        resourceLimitHit_ = true;
        break;
      }
      const std::uint64_t childNeeded = std::min(remaining, childCapacity);
      const std::uint8_t* slot = image_ + tableOffset + index * 4U;
      const std::uint32_t child = readLe32(slot);
      const std::uint64_t logicalZone =
          logicalStart + index * childCapacity;
      if (child != 0) {
        indirectTableOffset_ = tableOffset;
        if (level == 1) {
          walkDataBlock(child, inode, static_cast<std::uint32_t>(logicalZone),
                        block, directory);
        } else {
          walkIndirect(child, static_cast<std::uint16_t>(level - 1), inode,
                       childNeeded, static_cast<std::uint32_t>(logicalZone),
                       block, directory);
        }
        if (resourceLimitHit_) {
          break;
        }
      }
      remaining -= childNeeded;
      if (remaining == 0) {
        break;
      }
    }
    indirectPath_.erase(block);
  }

  bool directoryTargetIsValid(std::uint32_t inodeNumber,
                              const Inode** target) const {
    auto found = inodes_.find(inodeNumber);
    if (found == inodes_.end()) {
      return false;
    }
    *target = &found->second;
    return true;
  }

  void scanDirectoryBlock(const Inode& directory, std::uint32_t block,
                          std::uint32_t logicalZone) {
    const std::uint64_t fileOffset =
        static_cast<std::uint64_t>(logicalZone) * geometry_.zoneSize;
    if (fileOffset >= directory.size) {
      return;
    }
    const std::uint64_t bytesInZone =
        std::min(geometry_.zoneSize,
                 static_cast<std::uint64_t>(directory.size) - fileOffset);
    std::uint64_t physicalOffset = 0;
    if (!checkedMultiply(block, geometry_.zoneSize, physicalOffset)) {
      return;
    }

    for (std::uint64_t local = 0;
         local + kDirectoryEntrySize <= bytesInZone;
         local += kDirectoryEntrySize) {
      const std::uint64_t entryIndex =
          (fileOffset + local) / kDirectoryEntrySize;
      const std::uint8_t* entry = image_ + physicalOffset + local;
      const std::uint32_t targetInode = readLe32(entry);
      if (targetInode == 0) {
        continue;
      }
      const char* rawName = reinterpret_cast<const char*>(entry + 4);
      std::size_t nameLength = 0;
      while (nameLength < 60 && rawName[nameLength] != '\0') {
        ++nameLength;
      }
      if (nameLength == 60) {
        add(ErrorCode::DirectoryNameUnterminated,
            "directory entry name is not NUL-terminated within 60 bytes",
            physicalOffset + local + 4, directory.number, block);
      }
      const std::string name(rawName, nameLength);
      if (name.empty()) {
        add(ErrorCode::DirectoryNameEmpty,
            "directory entry has an empty name", physicalOffset + local + 4,
            directory.number, block);
      }

      if (!name.empty() &&
          (name.find('/') != std::string::npos ||
           name.find('\\') != std::string::npos ||
           (name == ".." && entryIndex != 1))) {
        add(ErrorCode::DirectoryPathTraversal,
            "directory entry name '" + name +
                "' can escape path confinement",
            physicalOffset + local + 4, directory.number, block);
      }

      const Inode* target = nullptr;
      bool targetActive = false;
      if (targetInode > geometry_.inodeCount) {
        add(ErrorCode::DirectoryInodeOutOfRange,
            "directory entry references inode " +
                std::to_string(targetInode) +
                " beyond the superblock inode count",
            physicalOffset + local, directory.number, block);
      } else if (!directoryTargetIsValid(targetInode, &target)) {
        add(ErrorCode::DirectoryInodeInactive,
            "directory entry references inactive inode " +
                std::to_string(targetInode),
            physicalOffset + local, directory.number, block);
      } else {
        targetActive = true;
      }

      const auto targetIsDirectory =
          [&]() {
            return targetActive &&
                   inodeType(target->mode) == kModeDirectory;
          };

      if (name == ".") {
        if (entryIndex != 0) {
          add(ErrorCode::DirectoryDotInvalid,
              "'.' entry is not the first directory entry",
              physicalOffset + local, directory.number, block);
        } else if (targetInode != directory.number || !targetIsDirectory()) {
          add(ErrorCode::DirectoryDotInvalid,
              "'.' entry does not reference its containing directory",
              physicalOffset + local, directory.number, block);
        } else {
          directoryDotSeen_[directory.number] = true;
        }
      } else if (entryIndex == 0) {
        add(ErrorCode::DirectoryDotInvalid,
            "directory does not begin with a valid '.' entry",
            physicalOffset + local, directory.number, block);
      }

      if (name == "..") {
        if (entryIndex != 1) {
          add(ErrorCode::DirectoryDotDotInvalid,
              "'..' entry is not the second directory entry",
              physicalOffset + local, directory.number, block);
        } else if (!targetIsDirectory() ||
                   (directory.number == kRootInode && targetInode != kRootInode) ||
                   (directory.number != kRootInode &&
                    targetInode == directory.number)) {
          add(ErrorCode::DirectoryDotDotInvalid,
              "'..' entry does not reference a valid parent directory",
              physicalOffset + local, directory.number, block);
        } else {
          directoryDotDotSeen_[directory.number] = true;
          directoryParents_[directory.number] = targetInode;
        }
      } else if (entryIndex == 1) {
        add(ErrorCode::DirectoryDotDotInvalid,
            "directory does not contain '..' as its second entry",
            physicalOffset + local, directory.number, block);
      }

      if (name != "." && name != ".." && targetIsDirectory()) {
        directoryEdges_[directory.number].insert(targetInode);
      }
    }
  }

  void detectDirectoryCycles() {
    for (const auto& item : directoryDotSeen_) {
      if (!item.second) {
        auto found = inodes_.find(item.first);
        add(ErrorCode::DirectoryDotInvalid,
            "directory is missing a valid '.' entry",
            found == inodes_.end() ? 0 : found->second.tableOffset, item.first);
      }
    }
    for (const auto& item : directoryDotDotSeen_) {
      if (!item.second) {
        auto found = inodes_.find(item.first);
        add(ErrorCode::DirectoryDotDotInvalid,
            "directory is missing a valid '..' entry",
            found == inodes_.end() ? 0 : found->second.tableOffset, item.first);
      }
    }
    for (const auto& item : directoryParents_) {
      if (item.first == kRootInode) {
        continue;
      }
      const auto parentEdges = directoryEdges_.find(item.second);
      if (parentEdges == directoryEdges_.end() ||
          parentEdges->second.count(item.first) == 0) {
        auto found = inodes_.find(item.first);
        add(ErrorCode::DirectoryDotDotInvalid,
            "'..' inode " + std::to_string(item.second) +
                " does not contain directory inode " +
                std::to_string(item.first),
            found == inodes_.end() ? 0 : found->second.tableOffset, item.first);
      }
    }

    std::map<std::uint32_t, int> color;
    for (const auto& item : directoryEdges_) {
      color[item.first] = 0;
    }

    using EdgeIterator = std::set<std::uint32_t>::const_iterator;
    struct Frame {
      std::uint32_t node;
      EdgeIterator next;
      EdgeIterator end;
    };
    std::vector<std::uint32_t> path;
    std::vector<Frame> frames;

    for (const auto& start : color) {
      if (start.second != 0) {
        continue;
      }
      color[start.first] = 1;
      path.push_back(start.first);
      auto edges = directoryEdges_.find(start.first);
      frames.push_back(
          Frame{start.first, edges->second.cbegin(), edges->second.cend()});

      while (!frames.empty()) {
        Frame& frame = frames.back();
        if (frame.next == frame.end) {
          color[frame.node] = 2;
          path.pop_back();
          frames.pop_back();
          continue;
        }
        const std::uint32_t child = *frame.next;
        ++frame.next;
        if (color[child] == 0) {
          color[child] = 1;
          path.push_back(child);
          auto childEdges = directoryEdges_.find(child);
          frames.push_back(
              Frame{child, childEdges->second.cbegin(), childEdges->second.cend()});
        } else if (color[child] == 1) {
          const auto cycleStart =
              std::find(path.begin(), path.end(), child);
          std::string cycle;
          for (auto item = cycleStart; item != path.end(); ++item) {
            cycle += std::to_string(*item) + " -> ";
          }
          cycle += std::to_string(child);
          add(ErrorCode::DirectoryLoop,
              "directory graph contains a cycle: " + cycle,
              inodes_.at(frame.node).tableOffset, frame.node);
        }
      }
    }
  }

  Inspection result_;
  const std::uint8_t* image_ = nullptr;
  std::uint64_t size_ = 0;
  Geometry geometry_;
  std::set<std::tuple<std::uint16_t, std::uint64_t, std::uint32_t,
                      std::uint32_t, std::string>>
      findingKeys_;
  std::map<std::uint32_t, Inode> inodes_;
  std::unordered_map<std::uint32_t, BlockOwner> blockOwners_;
  std::set<std::uint32_t> indirectPath_;
  std::map<std::uint32_t, std::set<std::uint32_t>> directoryEdges_;
  std::map<std::uint32_t, bool> directoryDotSeen_;
  std::map<std::uint32_t, bool> directoryDotDotSeen_;
  std::map<std::uint32_t, std::uint32_t> directoryParents_;
  std::uint64_t inspectedPointers_ = 0;
  std::uint64_t indirectTableOffset_ = 0;
  bool resourceLimitHit_ = false;
};

}  // namespace

bool Inspection::contains(ErrorCode code) const noexcept {
  return std::any_of(findings.begin(), findings.end(),
                     [code](const Finding& finding) {
                       return finding.code == code;
                     });
}

std::string Inspection::summary() const {
  if (accepted()) {
    return "accepted: Minix3 image passed static metadata checks";
  }
  std::string result =
      "rejected: " + std::to_string(findings.size()) + " finding(s)";
  if (!findings.empty()) {
    result += "; first " + std::string(toString(findings.front().code)) + ": " +
              findings.front().message;
  }
  return result;
}

Inspection inspect(const std::uint8_t* image, std::size_t size) {
  return Detector(image, size).run();
}

Inspection inspect(const std::vector<std::uint8_t>& image) {
  return inspect(image.data(), image.size());
}

Inspection inspectFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    Inspection result;
    result.findings.push_back(Finding{ErrorCode::ImageReadError,
                                      "cannot open image file: " + path, 0, 0,
                                      0});
    return result;
  }
  std::vector<std::uint8_t> image{std::istreambuf_iterator<char>(input),
                                  std::istreambuf_iterator<char>()};
  if (!input.eof() && input.fail()) {
    Inspection result;
    result.findings.push_back(
        Finding{ErrorCode::ImageReadError,
                "failed while reading image file: " + path, 0, 0, 0});
    return result;
  }
  return inspect(image);
}

const char* toString(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::ImageReadError:
      return "ImageReadError";
    case ErrorCode::ImageTooSmall:
      return "ImageTooSmall";
    case ErrorCode::SuperblockOutOfBounds:
      return "SuperblockOutOfBounds";
    case ErrorCode::BadMagic:
      return "BadMagic";
    case ErrorCode::InvalidBlockSize:
      return "InvalidBlockSize";
    case ErrorCode::InvalidZoneGeometry:
      return "InvalidZoneGeometry";
    case ErrorCode::GeometryOverflow:
      return "GeometryOverflow";
    case ErrorCode::InvalidInodeCount:
      return "InvalidInodeCount";
    case ErrorCode::InvalidBitmapBlockCount:
      return "InvalidBitmapBlockCount";
    case ErrorCode::InvalidFirstDataZone:
      return "InvalidFirstDataZone";
    case ErrorCode::MetadataOutOfBounds:
      return "MetadataOutOfBounds";
    case ErrorCode::MetadataOverlap:
      return "MetadataOverlap";
    case ErrorCode::InodeBitmapTooSmall:
      return "InodeBitmapTooSmall";
    case ErrorCode::ZoneBitmapTooSmall:
      return "ZoneBitmapTooSmall";
    case ErrorCode::InodeTableOutOfBounds:
      return "InodeTableOutOfBounds";
    case ErrorCode::DataRegionOutOfBounds:
      return "DataRegionOutOfBounds";
    case ErrorCode::InvalidInodeSize:
      return "InvalidInodeSize";
    case ErrorCode::InodeSlotOutOfBounds:
      return "InodeSlotOutOfBounds";
    case ErrorCode::BlockOutOfRange:
      return "BlockOutOfRange";
    case ErrorCode::IndirectBlockOutOfRange:
      return "IndirectBlockOutOfRange";
    case ErrorCode::IndirectBlockSelfReference:
      return "IndirectBlockSelfReference";
    case ErrorCode::IndirectBlockCycle:
      return "IndirectBlockCycle";
    case ErrorCode::IndirectBlockAlias:
      return "IndirectBlockAlias";
    case ErrorCode::DataBlockAlias:
      return "DataBlockAlias";
    case ErrorCode::BlockRoleAlias:
      return "BlockRoleAlias";
    case ErrorCode::DirectorySizeMisaligned:
      return "DirectorySizeMisaligned";
    case ErrorCode::DirectoryTooLarge:
      return "DirectoryTooLarge";
    case ErrorCode::DirectoryEntryTruncated:
      return "DirectoryEntryTruncated";
    case ErrorCode::DirectoryInodeOutOfRange:
      return "DirectoryInodeOutOfRange";
    case ErrorCode::DirectoryInodeInactive:
      return "DirectoryInodeInactive";
    case ErrorCode::DirectoryNameUnterminated:
      return "DirectoryNameUnterminated";
    case ErrorCode::DirectoryNameEmpty:
      return "DirectoryNameEmpty";
    case ErrorCode::DirectoryPathTraversal:
      return "DirectoryPathTraversal";
    case ErrorCode::DirectoryDotInvalid:
      return "DirectoryDotInvalid";
    case ErrorCode::DirectoryDotDotInvalid:
      return "DirectoryDotDotInvalid";
    case ErrorCode::DirectoryLoop:
      return "DirectoryLoop";
    case ErrorCode::ResourceLimitExceeded:
      return "ResourceLimitExceeded";
  }
  return "UnknownError";
}

}  // namespace minix_guard
