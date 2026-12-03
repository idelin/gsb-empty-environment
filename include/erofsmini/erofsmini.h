#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace erofsmini {

// Logical cluster descriptor head type, modelled on EROFS extent heads.
//   HEAD1: first logical cluster packed in a physical cluster (pcluster);
//          clusterofs is the byte offset of its compressed payload.
//   HEAD2: second logical cluster packed in the tail of the same pcluster;
//          clusterofs points at its payload start inside the physical block.
//   PLAIN: uncompressed (raw) cluster, stored 1:1 in its own physical block;
//          clusterofs is always zero.
//   HOLE : sparse logical cluster backed by no physical storage; reads
//          return zeroes.
enum class HeadType : uint8_t {
    HEAD1 = 0,
    HEAD2 = 1,
    PLAIN = 2,
    HOLE = 3,
};

const char* headTypeName(HeadType t) noexcept;

// Engine configuration. Block size must be a power of two between 512 and
// 65536 inclusive (11-bit clusterofs width).
struct Options {
    uint32_t block_size = 4096;
    bool full_descriptors = false; // false = compact (8B), true = full (16B)
    bool enable_ztailpacking = true;
};

// Parsed logical-cluster descriptor.
struct Descriptor {
    HeadType head = HeadType::HOLE;
    bool inline_tail = false; // payload lives in the inode block (ztailpacking)
    uint16_t clusterofs = 0;  // byte offset inside the first physical block
    uint32_t blkaddr = 0;     // first physical block number
    uint32_t tail_len = 0;    // valid for the inline-tail descriptor
};

// Abstract block-addressable storage. All accesses are in whole blocks of the
// image block size; embedding backends only need to implement this interface.
class IDevice {
public:
    virtual ~IDevice() = default;
    virtual bool readBlock(uint32_t blkaddr, void* dst) = 0;
    virtual bool writeBlock(uint32_t blkaddr, const void* src) = 0;
    virtual uint32_t blockCount() const = 0;
    virtual uint32_t blockSize() const = 0;
};

// In-memory device used by the builder and by unit tests.
class MemoryDevice final : public IDevice {
public:
    explicit MemoryDevice(uint32_t block_size = 4096);
    bool readBlock(uint32_t blkaddr, void* dst) override;
    bool writeBlock(uint32_t blkaddr, const void* src) override;
    uint32_t blockCount() const override { return static_cast<uint32_t>(blocks_.size()); }
    uint32_t blockSize() const override { return block_size_; }
    const uint8_t* blockData(uint32_t blkaddr) const;

private:
    uint32_t block_size_;
    std::vector<std::vector<uint8_t>> blocks_;
};

// File-backed device for embedded deployment. read-write mode is used while
// building an image, read-only mode for serving it.
class FileDevice final : public IDevice {
public:
 FileDevice() = default;
    ~FileDevice() override;
    FileDevice(const FileDevice&) = delete;
    FileDevice& operator=(const FileDevice&) = delete;

    static std::unique_ptr<FileDevice> create(const std::string& path,
                                              uint32_t block_size);
    static std::unique_ptr<FileDevice> openReadOnly(const std::string& path);

    bool readBlock(uint32_t blkaddr, void* dst) override;
    bool writeBlock(uint32_t blkaddr, const void* src) override;
    uint32_t blockCount() const override { return block_count_; }
    uint32_t blockSize() const override { return block_size_; }

private:
    std::FILE* fp_ = nullptr;
    uint32_t block_size_ = 0;
    uint32_t block_count_ = 0;
};

// Physical layout of one logical cluster, produced by the builder and useful
// for tests that need to prove on-demand block access.
struct ClusterLayout {
    Descriptor desc;
    std::vector<uint32_t> physical_blocks; // ordered, includes continuation blocks
};

struct BuildResult {
    std::shared_ptr<MemoryDevice> device;
    std::vector<ClusterLayout> clusters;
    uint32_t inode_block = 0;
    uint32_t total_blocks = 0;
};

// Image builder: turns one logical file (with optional sparse holes) into a
// packed read-only image following fixed-sized-output compression rules.
class ImageBuilder {
public:
    explicit ImageBuilder(Options opts = {});
    ~ImageBuilder();
    ImageBuilder(const ImageBuilder&) = delete;
    ImageBuilder& operator=(const ImageBuilder&) = delete;

    // Append one full logical cluster. `all_zero` marks a sparse hole: the
    // builder emits a HOLE descriptor and allocates no physical storage.
    void addCluster(const uint8_t* data, bool all_zero = false);

    // Append the short trailing cluster (< block size). With ztailpacking the
    // bytes are inlined immediately after the inode header; otherwise a full
    // physical block is allocated and zero-padded.
    void addTail(const uint8_t* data, size_t len);

    // Materialize the image. Returns the device plus per-cluster layout.
    BuildResult build();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Random-read decoder engine over an existing image.
class ImageReader {
public:
    ImageReader() = default;

    // Open and validate the superblock/inode. The device must outlive reader.
    bool open(IDevice* dev, std::string* error = nullptr);

    uint64_t fileSize() const noexcept { return file_size_; }
    uint32_t blockSize() const noexcept { return block_size_; }
    bool usesFullDescriptors() const noexcept { return full_desc_; }
    bool hasInlineTail() const noexcept { return inline_tail_; }
    size_t clusterCount() const noexcept { return descs_.size(); }

    const Descriptor& descriptor(size_t index) const { return descs_.at(index); }

    // Decode exactly the requested window. Bytes at/after EOF are zero-filled;
    // hole clusters contribute zeroes without any physical I/O. Returns the
    // number of bytes actually covered by file data (<= len).
    size_t pread(uint64_t offset, void* dst, size_t len);

    // Whole-file convenience helper.
    std::vector<uint8_t> readAll();

private:
    bool decodeCluster(size_t index, uint64_t offset_in_cluster,
                       uint8_t* dst, size_t len, std::string* error);

    IDevice* dev_ = nullptr;
    uint32_t block_size_ = 0;
    uint64_t file_size_ = 0;
    bool full_desc_ = false;
    bool inline_tail_ = false;
    uint32_t extent_block_ = 0;
    uint32_t extent_count_ = 0;
    uint32_t inode_block_ = 0;
    std::vector<Descriptor> descs_;
    std::vector<uint8_t> inode_block_cache_;
};

} // namespace erofsmini
