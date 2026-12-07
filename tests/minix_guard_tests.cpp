#include "minix_guard/minix_guard.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using minix_guard::ErrorCode;
using minix_guard::Inspection;

constexpr std::uint32_t kBlockSize = 1024;
constexpr std::uint32_t kBlockCount = 40;
constexpr std::uint32_t kInodeCount = 32;
constexpr std::uint32_t kImapBlock = 2;
constexpr std::uint32_t kZmapBlock = 3;
constexpr std::uint32_t kInodeTableBlock = 4;
constexpr std::uint32_t kFirstDataZone = 6;
constexpr std::uint32_t kRootZone = 6;
constexpr std::uint32_t kFileZone = 7;
constexpr std::uint16_t kDirectoryMode = 0x41ED;
constexpr std::uint16_t kRegularMode = 0x81ED;

class ImageBuilder {
 public:
  ImageBuilder() : bytes_(kBlockCount * kBlockSize, 0) {
    put32(1024 + 0, kInodeCount);
    put16(1024 + 6, 1);
    put16(1024 + 8, 1);
    put16(1024 + 10, kFirstDataZone);
    put16(1024 + 12, 0);
    put32(1024 + 14, 0x7FFFFFFF);
    put16(1024 + 18, minix_guard::kMinix3Magic);
    put16(1024 + 22, kBlockSize);
    put8(1024 + 24, 3);
  }

  std::vector<std::uint8_t>& bytes() { return bytes_; }
  const std::vector<std::uint8_t>& bytes() const { return bytes_; }

  void put8(std::uint64_t offset, std::uint8_t value) {
    bytes_.at(static_cast<std::size_t>(offset)) = value;
  }

  void put16(std::uint64_t offset, std::uint16_t value) {
    put8(offset, static_cast<std::uint8_t>(value & 0xFF));
    put8(offset + 1, static_cast<std::uint8_t>((value >> 8U) & 0xFF));
  }

  void put32(std::uint64_t offset, std::uint32_t value) {
    for (std::uint32_t index = 0; index < 4; ++index) {
      put8(offset + index,
           static_cast<std::uint8_t>((value >> (index * 8U)) & 0xFF));
    }
  }

  std::uint64_t inodeOffset(std::uint32_t inodeNumber) const {
    return kInodeTableBlock * kBlockSize +
           static_cast<std::uint64_t>(inodeNumber - 1) * 64;
  }

  void setInode(std::uint32_t inodeNumber, std::uint16_t mode,
                std::uint32_t size,
                const std::array<std::uint32_t, 10>& zones) {
    const std::uint64_t offset = inodeOffset(inodeNumber);
    for (std::uint64_t index = 0; index < 64; ++index) {
      put8(offset + index, 0);
    }
    put16(offset + 0, mode);
    put16(offset + 2, 1);
    put32(offset + 8, size);
    for (std::uint32_t index = 0; index < zones.size(); ++index) {
      put32(offset + 24 + index * 4U, zones[index]);
    }
  }

  void markInode(std::uint32_t inodeNumber) {
    const std::uint64_t byte =
        kImapBlock * kBlockSize + inodeNumber / 8U;
    bytes_.at(static_cast<std::size_t>(byte)) |= static_cast<std::uint8_t>(
        std::uint8_t{1} << (inodeNumber % 8U));
  }

  void markZone(std::uint32_t zone) {
    const std::uint64_t byte = kZmapBlock * kBlockSize + zone / 8U;
    bytes_.at(static_cast<std::size_t>(byte)) |= static_cast<std::uint8_t>(
        std::uint8_t{1} << (zone % 8U));
  }

  void setDirectoryEntry(std::uint32_t zone, std::uint32_t entryIndex,
                         std::uint32_t inodeNumber, const std::string& name) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(zone) * kBlockSize +
        static_cast<std::uint64_t>(entryIndex) * 64;
    put32(offset, inodeNumber);
    for (std::uint32_t index = 0; index < 60; ++index) {
      put8(offset + 4 + index, 0);
    }
    const std::size_t count = std::min<std::size_t>(name.size(), 60);
    for (std::size_t index = 0; index < count; ++index) {
      put8(offset + 4 + index, static_cast<std::uint8_t>(name[index]));
    }
  }

  void setRawDirectoryName(std::uint32_t zone, std::uint32_t entryIndex,
                           std::uint32_t inodeNumber, char fill) {
    const std::uint64_t offset =
        static_cast<std::uint64_t>(zone) * kBlockSize +
        static_cast<std::uint64_t>(entryIndex) * 64;
    put32(offset, inodeNumber);
    for (std::uint32_t index = 0; index < 60; ++index) {
      put8(offset + 4 + index, static_cast<std::uint8_t>(fill));
    }
  }

 private:
  std::vector<std::uint8_t> bytes_;
};

std::array<std::uint32_t, 10> zones(std::initializer_list<std::pair<std::uint32_t,
                                                                   std::uint32_t>>
                                        values) {
  std::array<std::uint32_t, 10> result{};
  for (const auto& value : values) {
    result[value.first] = value.second;
  }
  return result;
}

ImageBuilder validImage() {
  ImageBuilder image;
  image.setInode(1, kDirectoryMode, 3 * 64,
                 zones({{0, kRootZone}}));
  image.setInode(2, kRegularMode, kBlockSize,
                 zones({{0, kFileZone}}));
  image.setDirectoryEntry(kRootZone, 0, 1, ".");
  image.setDirectoryEntry(kRootZone, 1, 1, "..");
  image.setDirectoryEntry(kRootZone, 2, 2, "file");
  image.markInode(1);
  image.markInode(2);
  image.markZone(kRootZone);
  image.markZone(kFileZone);
  return image;
}

int failures = 0;
int tests = 0;

void expectClean(const std::string& name, const ImageBuilder& image) {
  ++tests;
  const Inspection result = minix_guard::inspect(image.bytes());
  if (!result.accepted()) {
    ++failures;
    std::cerr << "FAIL " << name << ": expected acceptance, got "
              << result.summary() << '\n';
  }
}

void expectFinding(const std::string& name, const ImageBuilder& image,
                   ErrorCode code) {
  ++tests;
  const Inspection result = minix_guard::inspect(image.bytes());
  if (result.accepted() || !result.contains(code)) {
    ++failures;
    std::cerr << "FAIL " << name << ": expected "
              << minix_guard::toString(code) << ", got " << result.summary()
              << '\n';
    for (const auto& finding : result.findings) {
      std::cerr << "  " << minix_guard::toString(finding.code) << ": "
                << finding.message << '\n';
    }
  }
}

void testValidImages() {
  expectClean("valid-directory-and-file", validImage());

  auto indirect = validImage();
  indirect.setInode(2, kRegularMode, 8 * kBlockSize,
                    zones({{0, 7}, {7, 8}}));
  indirect.setDirectoryEntry(kRootZone, 2, 2, "file");
  indirect.put32(8 * kBlockSize, 9);
  indirect.markZone(8);
  indirect.markZone(9);
  expectClean("valid-single-indirect", indirect);

  auto triple = validImage();
  const std::uint32_t logicalBlocks = 7 + 256 + 256 * 256 + 1;
  triple.setInode(2, kRegularMode, logicalBlocks * kBlockSize,
                  zones({{9, 8}}));
  triple.setDirectoryEntry(kRootZone, 2, 2, "sparse");
  triple.put32(8 * kBlockSize, 9);
  triple.put32(9 * kBlockSize, 10);
  triple.put32(10 * kBlockSize, 7);
  triple.markZone(8);
  triple.markZone(9);
  triple.markZone(10);
  expectClean("valid-triple-indirect-sparse", triple);

  auto nested = validImage();
  nested.setInode(2, kDirectoryMode, 3 * 64, zones({{0, 7}}));
  nested.setDirectoryEntry(kRootZone, 2, 2, "sub");
  nested.put32(nested.inodeOffset(1) + 8, 3 * 64);
  nested.setDirectoryEntry(7, 0, 2, ".");
  nested.setDirectoryEntry(7, 1, 1, "..");
  nested.markZone(7);
  expectClean("valid-nested-directory", nested);
}

void testSuperblockAndGeometry() {
  auto image = validImage();
  image.put16(1024 + 18, 0x1234);
  expectFinding("bad-magic", image, ErrorCode::BadMagic);

  image = validImage();
  image.put16(1024 + 22, 1000);
  expectFinding("non-power-of-two-block-size", image, ErrorCode::InvalidBlockSize);

  image = validImage();
  image.put16(1024 + 12, 32);
  expectFinding("invalid-zone-shift", image, ErrorCode::InvalidZoneGeometry);

  image = validImage();
  image.put32(1024 + 0, 0);
  expectFinding("zero-inode-count", image, ErrorCode::InvalidInodeCount);

  image = validImage();
  image.put16(1024 + 6, 0);
  expectFinding("empty-inode-bitmap", image, ErrorCode::InvalidBitmapBlockCount);

  image = validImage();
  image.put16(1024 + 10, 5);
  expectFinding("metadata-data-overlap", image, ErrorCode::MetadataOverlap);

  image = validImage();
  image.put16(1024 + 10, 50);
  expectFinding("data-region-outside-image", image,
                ErrorCode::DataRegionOutOfBounds);

  image = validImage();
  image.put32(1024 + 0, 60000);
  expectFinding("inode-table-outside-image", image,
                ErrorCode::InodeTableOutOfBounds);

  std::vector<std::uint8_t> tiny(1024, 0);
  ++tests;
  const Inspection tinyResult = minix_guard::inspect(tiny);
  if (!tinyResult.contains(ErrorCode::ImageTooSmall)) {
    ++failures;
    std::cerr << "FAIL tiny-image: expected ImageTooSmall\n";
  }
}

void testBlockPointerSafety() {
  auto image = validImage();
  image.put32(image.inodeOffset(2) + 24, kBlockCount);
  expectFinding("direct-block-out-of-range", image, ErrorCode::BlockOutOfRange);

  image = validImage();
  image.setInode(2, kRegularMode, 8 * kBlockSize,
                 zones({{0, 7}, {7, 40}}));
  expectFinding("indirect-table-out-of-range", image,
                ErrorCode::IndirectBlockOutOfRange);

  image = validImage();
  image.setInode(2, kRegularMode, 8 * kBlockSize,
                 zones({{0, 7}, {7, 8}}));
  image.put32(8 * kBlockSize, 40);
  expectFinding("indirect-data-block-out-of-range", image,
                ErrorCode::BlockOutOfRange);

  image = validImage();
  image.setInode(2, kRegularMode, 8 * kBlockSize,
                 zones({{0, 7}, {7, 8}}));
  image.put32(8 * kBlockSize, 8);
  expectFinding("indirect-self-reference", image,
                ErrorCode::IndirectBlockSelfReference);

  image = validImage();
  image.setInode(2, kRegularMode, (7 + 256 + 1) * kBlockSize,
                 zones({{8, 8}}));
  image.put32(8 * kBlockSize, 9);
  image.put32(9 * kBlockSize, 8);
  expectFinding("indirect-mutual-cycle", image, ErrorCode::IndirectBlockCycle);
}

void testAliases() {
  auto image = validImage();
  image.setInode(3, kRegularMode, kBlockSize,
                 zones({{0, kFileZone}}));
  image.markInode(3);
  image.setDirectoryEntry(kRootZone, 3, 3, "shared");
  image.put32(image.inodeOffset(1) + 8, 4 * 64);
  expectFinding("shared-data-block", image, ErrorCode::DataBlockAlias);

  image = validImage();
  image.setInode(2, kRegularMode, 8 * kBlockSize,
                 zones({{7, 8}}));
  image.setInode(3, kRegularMode, 8 * kBlockSize,
                 zones({{7, 8}}));
  image.markInode(3);
  image.setDirectoryEntry(kRootZone, 3, 3, "shared-table");
  image.put32(image.inodeOffset(1) + 8, 4 * 64);
  expectFinding("shared-indirect-table", image,
                ErrorCode::IndirectBlockAlias);
}

void testDirectories() {
  auto image = validImage();
  image.setInode(2, kDirectoryMode, 3 * 64,
                 zones({{0, 7}}));
  image.setDirectoryEntry(7, 0, 2, ".");
  image.setDirectoryEntry(7, 1, 1, "..");
  image.setDirectoryEntry(7, 2, 1, "root");
  image.setDirectoryEntry(kRootZone, 2, 2, "sub");
  image.put32(image.inodeOffset(1) + 8, 3 * 64);
  expectFinding("directory-loop", image, ErrorCode::DirectoryLoop);

  image = validImage();
  image.setDirectoryEntry(kRootZone, 0, 2, ".");
  expectFinding("bad-dot", image, ErrorCode::DirectoryDotInvalid);

  image = validImage();
  image.setDirectoryEntry(kRootZone, 1, 2, "..");
  expectFinding("bad-dotdot", image, ErrorCode::DirectoryDotDotInvalid);

  image = validImage();
  image.setRawDirectoryName(kRootZone, 2, 2, 'A');
  expectFinding("unterminated-name", image,
                ErrorCode::DirectoryNameUnterminated);

  image = validImage();
  image.setDirectoryEntry(kRootZone, 2, 2, "../escape");
  expectFinding("path-traversal-name", image,
                ErrorCode::DirectoryPathTraversal);

  image = validImage();
  image.setDirectoryEntry(kRootZone, 3, 3, "missing");
  image.put32(image.inodeOffset(1) + 8, 4 * 64);
  expectFinding("directory-inode-inactive", image,
                ErrorCode::DirectoryInodeInactive);

  image = validImage();
  image.setDirectoryEntry(kRootZone, 3, 100, "bad-inode");
  image.put32(image.inodeOffset(1) + 8, 4 * 64);
  expectFinding("directory-inode-out-of-range", image,
                ErrorCode::DirectoryInodeOutOfRange);

  image = validImage();
  image.setInode(2, kDirectoryMode, 3 * 64, zones({{0, 7}}));
  image.setInode(3, kDirectoryMode, 2 * 64, zones({{0, 8}}));
  image.markInode(3);
  image.setDirectoryEntry(kRootZone, 2, 2, "sub");
  image.setDirectoryEntry(kRootZone, 3, 3, "other");
  image.put32(image.inodeOffset(1) + 8, 4 * 64);
  image.setDirectoryEntry(7, 0, 2, ".");
  image.setDirectoryEntry(7, 1, 3, "..");
  image.setDirectoryEntry(8, 0, 3, ".");
  image.setDirectoryEntry(8, 1, 1, "..");
  image.markZone(7);
  image.markZone(8);
  expectFinding("wrong-parent-dotdot", image, ErrorCode::DirectoryDotDotInvalid);
}

}  // namespace

int main() {
  testValidImages();
  testSuperblockAndGeometry();
  testBlockPointerSafety();
  testAliases();
  testDirectories();

  if (failures != 0) {
    std::cerr << failures << " of " << tests << " checks failed\n";
    return 1;
  }
  std::cout << "passed " << tests << " checks\n";
  return 0;
}
