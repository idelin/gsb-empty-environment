#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace vbtree {

constexpr std::uint32_t kMaxPageSize = 65536u;

enum class PageType : std::uint8_t {
    InteriorIndex = 0x02,
    InteriorTable = 0x05,
    LeafIndex = 0x0a,
    LeafTable = 0x0d,
};

std::uint32_t pageHeaderSize(PageType type) noexcept;
bool isLeaf(PageType type) noexcept;
bool isInterior(PageType type) noexcept;
bool isTablePage(PageType type) noexcept;
bool isIndexPage(PageType type) noexcept;

class PageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class PageCorruption : public PageError {
public:
    using PageError::PageError;
};

class PageCapacityError : public PageError {
public:
    using PageError::PageError;
};

inline std::uint16_t readBe16(const std::uint8_t* ptr) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(ptr[0]) << 8) |
        static_cast<std::uint16_t>(ptr[1]));
}

inline void writeBe16(std::uint8_t* ptr, std::uint16_t value) noexcept {
    ptr[0] = static_cast<std::uint8_t>(value >> 8);
    ptr[1] = static_cast<std::uint8_t>(value & 0xffu);
}

inline std::uint32_t readBe32(const std::uint8_t* ptr) noexcept {
    return (static_cast<std::uint32_t>(ptr[0]) << 24) |
           (static_cast<std::uint32_t>(ptr[1]) << 16) |
           (static_cast<std::uint32_t>(ptr[2]) << 8) |
           static_cast<std::uint32_t>(ptr[3]);
}

inline void writeBe32(std::uint8_t* ptr, std::uint32_t value) noexcept {
    ptr[0] = static_cast<std::uint8_t>(value >> 24);
    ptr[1] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    ptr[2] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    ptr[3] = static_cast<std::uint8_t>(value & 0xffu);
}

struct PageConfig {
    std::uint32_t pageSize = 4096;
    std::uint32_t usableSize = 0;
    std::uint32_t headerOffset = 0;
    PageType type = PageType::LeafTable;

    std::uint32_t resolvedUsableSize() const noexcept {
        return usableSize == 0 ? pageSize : usableSize;
    }
    std::uint32_t resolvedHeaderSize() const noexcept {
        return pageHeaderSize(type);
    }
};

struct PageHeader {
    PageType type = PageType::LeafTable;
    std::uint16_t firstFreeblock = 0;
    std::uint16_t cellCount = 0;
    std::uint32_t cellContentStart = 0;
    std::uint8_t fragmentedFreeBytes = 0;
    std::uint32_t rightChildPage = 0;
    std::uint32_t headerOffset = 0;
    std::uint32_t headerSize = 8;
};

PageHeader readPageHeader(const std::uint8_t* page,
                          std::uint32_t usableSize,
                          std::uint32_t headerOffset = 0);

void writePageHeader(std::uint8_t* page,
                     std::uint32_t usableSize,
                     const PageHeader& header);

struct Freeblock {
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
};

std::vector<Freeblock> readFreeblockChain(
    const std::uint8_t* page,
    std::uint32_t usableSize,
    std::uint32_t headerOffset = 0);

struct PageStats {
    std::uint32_t headerOffset = 0;
    std::uint32_t headerSize = 0;
    std::uint32_t pointerArrayOffset = 0;
    std::uint32_t pointerArrayBytes = 0;
    std::uint32_t pointerArrayEnd = 0;
    std::uint32_t cellContentStart = 0;
    std::uint32_t cellCount = 0;
    std::uint32_t unallocatedBytes = 0;
    std::uint32_t freeblockBytes = 0;
    std::uint32_t fragmentedFreeBytes = 0;
    std::uint32_t totalFreeBytes = 0;
    std::uint32_t largestFreeblock = 0;
};

struct InsertResult {
    std::uint32_t cellOffset = 0;
    bool defragmented = false;
    bool usedFreeblock = false;
};

struct DefragmentResult {
    std::uint32_t movedCellCount = 0;
    std::uint32_t reclaimedBytes = 0;
    std::uint32_t fragmentedBytesRemoved = 0;
};

class BTreePage {
public:
    // Creates an empty, initialized page.
    explicit BTreePage(const PageConfig& config);

    // Opens an existing page image. Cell sizes are required for removing cells,
    // defragmenting, and full integrity checks. They are not stored in the page
    // image because cell size is owned by the higher-level cell format.
    BTreePage(std::vector<std::uint8_t> page,
              const PageConfig& config,
              std::vector<std::uint32_t> cellSizes = {});

    const PageConfig& config() const noexcept { return config_; }
    std::uint32_t pageSize() const noexcept { return config_.pageSize; }
    std::uint32_t usableSize() const noexcept {
        return config_.resolvedUsableSize();
    }
    PageType type() const noexcept { return config_.type; }

    const PageHeader& header() const noexcept { return header_; }
    const std::vector<std::uint8_t>& data() const noexcept { return bytes_; }
    const std::vector<std::uint32_t>& cellSizes() const noexcept {
        return cellSizes_;
    }

    std::uint32_t cellCount() const noexcept { return header_.cellCount; }
    bool empty() const noexcept { return header_.cellCount == 0; }
    std::uint32_t pointerArrayOffset() const noexcept;
    std::uint32_t pointerArrayEnd() const noexcept;

    std::uint32_t cellOffset(std::size_t index) const;
    bool hasCellSize(std::size_t index) const noexcept;
    std::uint32_t cellSize(std::size_t index) const;
    std::uint32_t cellSize(std::size_t index, std::uint32_t size) const;
    std::vector<std::uint8_t> cellBytes(std::size_t index) const;
    std::vector<std::uint8_t> cellBytes(std::size_t index,
                                        std::uint32_t size) const;

    std::vector<Freeblock> freeblocks() const;
    PageStats stats() const;

    bool canInsert(std::uint32_t cellSize) const;
    InsertResult insertCell(std::size_t index,
                            const std::uint8_t* cell,
                            std::uint32_t cellSize);
    InsertResult insertCell(std::size_t index,
                            const std::vector<std::uint8_t>& cell);

    void eraseCell(std::size_t index);
    void eraseCell(std::size_t index, std::uint32_t cellSize);

    DefragmentResult defragment();

    // Validates the pointer array, freeblock ordering/coalescing, ranges and,
    // when all cell sizes are known, exact fragmentation accounting.
    bool validate(std::string* error = nullptr) const;

private:
    void initializeEmpty();
    void loadAndValidate();
    void writeHeader();
    void writeContentStart(std::uint32_t offset);
    void insertPointer(std::size_t index, std::uint32_t offset);
    void removePointer(std::size_t index);
    std::uint32_t allocateFromFreeblock(std::vector<Freeblock>& blocks,
                                        std::size_t blockIndex,
                                        std::uint32_t cellSize,
                                        bool* fragmented);
    void writeFreeblocks(std::vector<Freeblock>& blocks);
    void freeRegion(std::uint32_t offset, std::uint32_t size);
    std::vector<std::uint8_t> bytes_;
    PageConfig config_;
    PageHeader header_;
    std::vector<std::uint32_t> cellSizes_;
};

}  // namespace vbtree
