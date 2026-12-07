#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace minix_guard {

inline constexpr std::uint16_t kMinix3Magic = 0x4D5A;
inline constexpr std::size_t kSuperblockOffset = 1024;
inline constexpr std::uint16_t kInodeSize = 64;
inline constexpr std::uint16_t kDirectoryEntrySize = 64;

enum class ErrorCode : std::uint16_t {
  ImageReadError,
  ImageTooSmall,
  SuperblockOutOfBounds,
  BadMagic,
  InvalidBlockSize,
  InvalidZoneGeometry,
  GeometryOverflow,
  InvalidInodeCount,
  InvalidBitmapBlockCount,
  InvalidFirstDataZone,
  MetadataOutOfBounds,
  MetadataOverlap,
  InodeBitmapTooSmall,
  ZoneBitmapTooSmall,
  InodeTableOutOfBounds,
  DataRegionOutOfBounds,
  InvalidInodeSize,
  InodeSlotOutOfBounds,
  BlockOutOfRange,
  IndirectBlockOutOfRange,
  IndirectBlockSelfReference,
  IndirectBlockCycle,
  IndirectBlockAlias,
  DataBlockAlias,
  BlockRoleAlias,
  DirectorySizeMisaligned,
  DirectoryTooLarge,
  DirectoryEntryTruncated,
  DirectoryInodeOutOfRange,
  DirectoryInodeInactive,
  DirectoryNameUnterminated,
  DirectoryNameEmpty,
  DirectoryPathTraversal,
  DirectoryDotInvalid,
  DirectoryDotDotInvalid,
  DirectoryLoop,
  ResourceLimitExceeded,
};

struct Minix3Superblock {
  std::uint32_t inodes = 0;
  std::uint16_t imapBlocks = 0;
  std::uint16_t zmapBlocks = 0;
  std::uint16_t firstDataZone = 0;
  std::uint16_t logZoneSize = 0;
  std::uint32_t maxFileSize = 0;
  std::uint16_t magic = 0;
  std::uint16_t blockSize = 0;
  std::uint8_t diskVersion = 0;
};

struct Finding {
  ErrorCode code = ErrorCode::ImageReadError;
  std::string message;
  std::uint64_t imageOffset = 0;
  std::uint32_t inode = 0;
  std::uint32_t block = 0;
};

struct Inspection {
  std::vector<Finding> findings;
  std::optional<Minix3Superblock> superblock;
  std::uint64_t totalBlocks = 0;
  std::uint64_t totalZones = 0;

  [[nodiscard]] bool accepted() const noexcept { return findings.empty(); }
  [[nodiscard]] bool contains(ErrorCode code) const noexcept;
  [[nodiscard]] std::string summary() const;
};

[[nodiscard]] Inspection inspect(const std::uint8_t* image, std::size_t size);
[[nodiscard]] Inspection inspect(const std::vector<std::uint8_t>& image);
[[nodiscard]] Inspection inspectFile(const std::string& path);
[[nodiscard]] const char* toString(ErrorCode code) noexcept;

}  // namespace minix_guard
