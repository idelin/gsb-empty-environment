// SPDX-License-Identifier: MIT
// isorr: embeddable read-only ISO 9660 + Rock Ridge (SUSP/RRIP 1.12) library.
// Zero external dependencies; C++17.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace isorr {

inline constexpr uint16_t kBlockSize = 2048;
inline constexpr uint8_t kFlagHidden = 0x01;
inline constexpr uint8_t kFlagDirectory = 0x02;
inline constexpr uint8_t kFlagAssociated = 0x04;
inline constexpr uint8_t kFlagMultiExtent = 0x80;

enum class NodeType : uint8_t { File, Directory, Symlink };

struct Stat {
    NodeType type = NodeType::File;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t nlink = 1;
    uint64_t size = 0;
    uint32_t firstLba = 0;
    bool relocated = false;
    uint32_t clLba = 0;
    uint32_t plLba = 0;
};

struct DirEntry {
    std::string name;
    Stat stat;
};

struct ReaderStats {
    uint32_t ceEntriesFollowed = 0;
    uint32_t maxCeChainDepth = 0;
    uint32_t multiExtentMerges = 0;
    uint32_t suspSpSeen = 0;
};

// Abstract 2048-byte block device. Implementations must be thread-unsafe but
// reentrant across sequential calls; the library only performs aligned reads.
class BlockDevice {
public:
    virtual ~BlockDevice() = default;
    virtual uint32_t blockCount() const = 0;
    // Reads n contiguous blocks starting at lba. Returns false on OOB/IO error.
    virtual bool readBlocks(uint32_t lba, uint32_t n, uint8_t* dst) const = 0;
};

// In-memory image used by the generator and tests.
class MemoryImage final : public BlockDevice {
public:
    MemoryImage() = default;
    explicit MemoryImage(std::vector<uint8_t> data) : data_(std::move(data)) {}
    uint32_t blockCount() const override {
        return static_cast<uint32_t>(data_.size() / kBlockSize);
    }
    bool readBlocks(uint32_t lba, uint32_t n, uint8_t* dst) const override;
    uint8_t* mutableData() { return data_.data(); }
    const uint8_t* data() const { return data_.data(); }
    uint64_t sizeBytes() const { return data_.size(); }
    void resizeBlocks(uint32_t blocks) { data_.resize(static_cast<size_t>(blocks) * kBlockSize, 0); }
    std::vector<uint8_t>& storage() { return data_; }

private:
    std::vector<uint8_t> data_;
};

// Read-only file backed image (ifstream, no external libraries).
class FileImage final : public BlockDevice {
public:
    FileImage() = default;
    ~FileImage() override;
    FileImage(const FileImage&) = delete;
    FileImage& operator=(const FileImage&) = delete;
    static bool open(const std::string& path, std::unique_ptr<FileImage>& out, std::string& err);
    uint32_t blockCount() const override { return blocks_; }
    bool readBlocks(uint32_t lba, uint32_t n, uint8_t* dst) const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    uint32_t blocks_ = 0;
};

class Image {
public:
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    ~Image();

    static bool open(std::shared_ptr<BlockDevice> device,
                     std::unique_ptr<Image>& out, std::string& err);

    bool stat(const std::string& path, Stat& out) const;
    bool listDir(const std::string& path, std::vector<DirEntry>& out) const;
    bool readFile(const std::string& path, std::vector<uint8_t>& out) const;
    bool readFileRange(const std::string& path, uint64_t offset,
                       uint8_t* dst, uint32_t bytes, uint32_t& readBytes) const;
    bool readLink(const std::string& path, std::string& target) const;
    const ReaderStats& stats() const;
    const std::string& lastError() const;

private:
    Image();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// Image generator.
// ---------------------------------------------------------------------------

struct WriteNode {
    std::string name;
    NodeType type = NodeType::File;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    std::vector<uint8_t> content;      // File
    std::string symlinkTarget;         // Symlink
    std::vector<WriteNode> children;   // Directory
};

struct WriteOptions {
    std::string volumeId = "ISO9660";
    std::string systemId = "ISORR-LIB";
    // Maximum on-disk directory record length. Small values force CE areas.
    uint16_t maxRecordLen = 254;
    // Capacity of one CE continuation area, in blocks. Small values chain CEs.
    uint16_t maxCeAreaBlocks = 4;
    // Optional hard byte cap for one CE area (0 = derive from block count).
    // Used by tests to force multi-hop chains inside a single block.
    uint32_t maxCeAreaBytes = 0;
    // Split regular files into multi-extent records once they exceed this many
    // bytes (must be a positive multiple of 2048).
    uint32_t extentSplitBytes = 4u * kBlockSize;
};

struct WriteStats {
    uint32_t volumeBlocks = 0;
    uint32_t ceAreaCount = 0;
    std::vector<uint32_t> ceAreaLbas;
    uint32_t multiExtentFileCount = 0;
    uint32_t extentRecordCount = 0;
    uint32_t relocatedDirectoryCount = 0;
    std::vector<std::string> relocatedPaths;
    uint32_t rrMovedLba = 0;
};

bool writeImage(const WriteNode& root, const WriteOptions& options,
                MemoryImage& image, WriteStats& stats, std::string& err);

}  // namespace isorr
