#include "vbtree/page.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <sstream>
#include <utility>

namespace vbtree {
namespace {

constexpr std::uint32_t kHeaderType = 0;
constexpr std::uint32_t kHeaderFirstFreeblock = 1;
constexpr std::uint32_t kHeaderCellCount = 3;
constexpr std::uint32_t kHeaderContentStart = 5;
constexpr std::uint32_t kHeaderFragmented = 7;
constexpr std::uint32_t kHeaderRightChild = 8;

PageType parsePageType(std::uint8_t value) {
    switch (value) {
    case 0x02:
        return PageType::InteriorIndex;
    case 0x05:
        return PageType::InteriorTable;
    case 0x0a:
        return PageType::LeafIndex;
    case 0x0d:
        return PageType::LeafTable;
    default:
        throw PageCorruption("invalid B-tree page type");
    }
}

std::uint16_t encodeContentStart(std::uint32_t offset,
                                 std::uint32_t usableSize) {
    if (offset == 65536u) {
        if (usableSize != 65536u) {
            throw PageError("65536 content start requires a 65536-byte page");
        }
        return 0;
    }
    if (offset > 65535u) {
        throw PageError("cell content offset does not fit in two bytes");
    }
    return static_cast<std::uint16_t>(offset);
}

std::uint32_t decodeContentStart(std::uint16_t raw,
                                 std::uint32_t usableSize) {
    if (raw == 0) {
        if (usableSize != 65536u) {
            throw PageCorruption(
                "zero cell-content offset is only valid for a 65536-byte page");
        }
        return 65536u;
    }
    return raw;
}

void validateConfig(const PageConfig& config) {
    if (config.pageSize == 0 || config.pageSize > kMaxPageSize) {
        throw PageError("page size must be in [1, 65536]");
    }
    const std::uint32_t usable = config.resolvedUsableSize();
    if (usable > config.pageSize) {
        throw PageError("usable size exceeds page size");
    }
    const std::uint32_t headerEnd =
        config.headerOffset + config.resolvedHeaderSize();
    if (headerEnd > usable) {
        throw PageError("B-tree header does not fit in usable page area");
    }
    if (config.headerOffset > config.pageSize) {
        throw PageError("header offset exceeds page size");
    }
    switch (config.type) {
    case PageType::InteriorIndex:
    case PageType::InteriorTable:
    case PageType::LeafIndex:
    case PageType::LeafTable:
        break;
    default:
        throw PageError("unknown B-tree page type");
    }
}

std::string rangeMessage(const char* what, std::uint32_t offset,
                         std::uint32_t size, std::uint32_t limit) {
    std::ostringstream out;
    out << what << " [" << offset << ", " << offset + size
        << ") is outside usable page [0, " << limit << ")";
    return out.str();
}

std::uint32_t sumFreeblocks(const std::vector<Freeblock>& blocks,
                            std::uint32_t* largest) {
    std::uint32_t total = 0;
    std::uint32_t maxSize = 0;
    for (const auto& block : blocks) {
        total += block.size;
        maxSize = std::max(maxSize, block.size);
    }
    if (largest != nullptr) {
        *largest = maxSize;
    }
    return total;
}

}  // namespace

std::uint32_t pageHeaderSize(PageType type) noexcept {
    switch (type) {
    case PageType::InteriorIndex:
    case PageType::InteriorTable:
        return 12;
    case PageType::LeafIndex:
    case PageType::LeafTable:
        return 8;
    default:
        return 0;
    }
}

bool isLeaf(PageType type) noexcept {
    return type == PageType::LeafIndex || type == PageType::LeafTable;
}

bool isInterior(PageType type) noexcept {
    return type == PageType::InteriorIndex || type == PageType::InteriorTable;
}

bool isTablePage(PageType type) noexcept {
    return type == PageType::InteriorTable || type == PageType::LeafTable;
}

bool isIndexPage(PageType type) noexcept {
    return type == PageType::InteriorIndex || type == PageType::LeafIndex;
}

PageHeader readPageHeader(const std::uint8_t* page,
                          std::uint32_t usableSize,
                          std::uint32_t headerOffset) {
    if (page == nullptr) {
        throw PageCorruption("null page image");
    }
    if (usableSize == 0 || usableSize > kMaxPageSize) {
        throw PageCorruption("invalid usable page size");
    }
    if (headerOffset > usableSize ||
        static_cast<std::uint64_t>(headerOffset) + 8u >
            static_cast<std::uint64_t>(usableSize)) {
        throw PageCorruption("B-tree header lies outside usable page");
    }

    PageHeader header;
    header.headerOffset = headerOffset;
    header.type = parsePageType(page[headerOffset + kHeaderType]);
    header.headerSize = pageHeaderSize(header.type);
    const std::uint32_t headerEnd = headerOffset + header.headerSize;
    if (headerEnd > usableSize) {
        throw PageCorruption("B-tree header lies outside usable page");
    }

    header.firstFreeblock = readBe16(page + headerOffset + kHeaderFirstFreeblock);
    header.cellCount = readBe16(page + headerOffset + kHeaderCellCount);
    header.cellContentStart = decodeContentStart(
        readBe16(page + headerOffset + kHeaderContentStart), usableSize);
    header.fragmentedFreeBytes =
        page[headerOffset + kHeaderFragmented];
    if (isInterior(header.type)) {
        header.rightChildPage =
            readBe32(page + headerOffset + kHeaderRightChild);
    }

    const std::uint64_t pointerEnd =
        static_cast<std::uint64_t>(headerEnd) +
        static_cast<std::uint64_t>(header.cellCount) * 2u;
    if (pointerEnd > usableSize) {
        throw PageCorruption("cell pointer array extends past usable page");
    }
    if (header.cellContentStart < headerEnd) {
        throw PageCorruption("cell content area overlaps the B-tree header");
    }
    if (pointerEnd > header.cellContentStart) {
        throw PageCorruption("cell pointer array overlaps cell content");
    }
    if (header.firstFreeblock != 0 &&
        header.firstFreeblock >= usableSize) {
        throw PageCorruption("first freeblock lies outside usable page");
    }
    return header;
}

void writePageHeader(std::uint8_t* page,
                     std::uint32_t usableSize,
                     const PageHeader& header) {
    if (page == nullptr) {
        throw PageError("null page image");
    }
    const std::uint32_t headerEnd = header.headerOffset + header.headerSize;
    if (header.headerSize != pageHeaderSize(header.type)) {
        throw PageError("header size does not match page type");
    }
    if (headerEnd > usableSize || header.cellContentStart > usableSize) {
        throw PageError("page header fields exceed usable page");
    }
    if (header.cellContentStart < headerEnd) {
        throw PageError("cell content area overlaps B-tree header");
    }
    if (header.firstFreeblock >= usableSize &&
        header.firstFreeblock != 0) {
        throw PageError("first freeblock exceeds usable page");
    }
    std::uint64_t pointerEnd =
        static_cast<std::uint64_t>(headerEnd) +
        static_cast<std::uint64_t>(header.cellCount) * 2u;
    if (pointerEnd > header.cellContentStart) {
        throw PageError("cell pointer array overlaps cell content");
    }

    page[header.headerOffset + kHeaderType] =
        static_cast<std::uint8_t>(header.type);
    writeBe16(page + header.headerOffset + kHeaderFirstFreeblock,
              header.firstFreeblock);
    writeBe16(page + header.headerOffset + kHeaderCellCount,
              header.cellCount);
    writeBe16(page + header.headerOffset + kHeaderContentStart,
              encodeContentStart(header.cellContentStart, usableSize));
    page[header.headerOffset + kHeaderFragmented] =
        header.fragmentedFreeBytes;
    if (isInterior(header.type)) {
        writeBe32(page + header.headerOffset + kHeaderRightChild,
                  header.rightChildPage);
    }
}

std::vector<Freeblock> readFreeblockChain(const std::uint8_t* page,
                                          std::uint32_t usableSize,
                                          std::uint32_t headerOffset) {
    PageHeader header = readPageHeader(page, usableSize, headerOffset);
    std::vector<Freeblock> blocks;
    std::uint32_t offset = header.firstFreeblock;
    std::uint32_t previousEnd = 0;
    while (offset != 0) {
        if (offset < header.cellContentStart || offset >= usableSize) {
            throw PageCorruption("freeblock lies outside cell content area");
        }
        if (offset < previousEnd) {
            throw PageCorruption("freeblocks overlap or are not ordered");
        }
        if (offset == previousEnd && !blocks.empty()) {
            throw PageCorruption("adjacent freeblocks were not coalesced");
        }
        if (static_cast<std::uint64_t>(offset) + 4u >
            static_cast<std::uint64_t>(usableSize)) {
            throw PageCorruption("freeblock header is truncated");
        }
        const std::uint16_t next = readBe16(page + offset);
        const std::uint16_t size = readBe16(page + offset + 2);
        if (size < 4) {
            throw PageCorruption("freeblock is smaller than its header");
        }
        if (static_cast<std::uint64_t>(offset) + size >
            static_cast<std::uint64_t>(usableSize)) {
            throw PageCorruption("freeblock extends past usable page");
        }
        if (next != 0 && next <= offset) {
            throw PageCorruption("freeblock chain is not offset ordered");
        }
        blocks.push_back(Freeblock{offset, size});
        previousEnd = offset + size;
        offset = next;
    }
    return blocks;
}

BTreePage::BTreePage(const PageConfig& config)
    : bytes_(), config_(config), header_(), cellSizes_() {
    validateConfig(config_);
    bytes_.assign(config_.pageSize, 0u);
    initializeEmpty();
}

BTreePage::BTreePage(std::vector<std::uint8_t> page,
                     const PageConfig& config,
                     std::vector<std::uint32_t> cellSizes)
    : bytes_(std::move(page)),
      config_(config),
      header_(),
      cellSizes_(std::move(cellSizes)) {
    validateConfig(config_);
    if (bytes_.size() != config_.pageSize) {
        throw PageError("page image size must equal configured page size");
    }
    loadAndValidate();
}

void BTreePage::initializeEmpty() {
    std::fill(bytes_.begin(), bytes_.end(), 0u);
    header_.type = config_.type;
    header_.firstFreeblock = 0;
    header_.cellCount = 0;
    header_.cellContentStart = usableSize();
    header_.fragmentedFreeBytes = 0;
    header_.rightChildPage = 0;
    header_.headerOffset = config_.headerOffset;
    header_.headerSize = config_.resolvedHeaderSize();
    cellSizes_.clear();
    writeHeader();
}

void BTreePage::loadAndValidate() {
    header_ = readPageHeader(bytes_.data(), usableSize(),
                             config_.headerOffset);
    if (header_.type != config_.type) {
        throw PageCorruption("configured page type differs from page image");
    }
    if (!cellSizes_.empty()) {
        if (cellSizes_.size() != header_.cellCount) {
            throw PageError("cell size count does not match page cell count");
        }
        for (std::size_t i = 0; i < cellSizes_.size(); ++i) {
            if (cellSizes_[i] == 0) {
                throw PageError("known cell size must be positive");
            }
        }
    } else {
        cellSizes_.assign(header_.cellCount, 0u);
    }

    std::string error;
    if (!validate(&error)) {
        throw PageCorruption(error.empty() ? "invalid B-tree page" : error);
    }
}

void BTreePage::writeHeader() {
    writePageHeader(bytes_.data(), usableSize(), header_);
}

void BTreePage::writeContentStart(std::uint32_t offset) {
    if (offset > usableSize()) {
        throw PageError("cell content start exceeds usable page");
    }
    header_.cellContentStart = offset;
    const std::uint16_t encoded = encodeContentStart(offset, usableSize());
    writeBe16(bytes_.data() + header_.headerOffset + kHeaderContentStart,
              encoded);
}

std::uint32_t BTreePage::pointerArrayOffset() const noexcept {
    return header_.headerOffset + header_.headerSize;
}

std::uint32_t BTreePage::pointerArrayEnd() const noexcept {
    return pointerArrayOffset() +
           static_cast<std::uint32_t>(header_.cellCount) * 2u;
}

std::uint32_t BTreePage::cellOffset(std::size_t index) const {
    if (index >= header_.cellCount) {
        throw PageError("cell index is out of range");
    }
    const std::uint16_t offset =
        readBe16(bytes_.data() + pointerArrayOffset() +
                 static_cast<std::uint32_t>(index) * 2u);
    if (offset == 0 || offset >= usableSize()) {
        throw PageCorruption("cell pointer is outside usable page");
    }
    return offset;
}

bool BTreePage::hasCellSize(std::size_t index) const noexcept {
    return index < cellSizes_.size() && cellSizes_[index] != 0;
}

std::uint32_t BTreePage::cellSize(std::size_t index) const {
    if (!hasCellSize(index)) {
        throw PageError("cell size is not known for this page image");
    }
    return cellSizes_[index];
}

std::uint32_t BTreePage::cellSize(std::size_t index,
                                  std::uint32_t size) const {
    if (index >= header_.cellCount) {
        throw PageError("cell index is out of range");
    }
    if (size == 0) {
        throw PageError("cell size must be positive");
    }
    if (hasCellSize(index) && cellSizes_[index] != size) {
        throw PageCorruption("explicit cell size conflicts with page metadata");
    }
    return size;
}

std::vector<std::uint8_t> BTreePage::cellBytes(std::size_t index) const {
    return cellBytes(index, cellSize(index));
}

std::vector<std::uint8_t> BTreePage::cellBytes(std::size_t index,
                                               std::uint32_t size) const {
    if (size == 0) {
        throw PageError("cell size must be positive");
    }
    const std::uint32_t offset = cellOffset(index);
    if (offset < header_.cellContentStart) {
        throw PageCorruption("cell starts before cell content area");
    }
    if (static_cast<std::uint64_t>(offset) + size >
        static_cast<std::uint64_t>(usableSize())) {
        throw PageCorruption(rangeMessage("cell", offset, size, usableSize()));
    }
    return std::vector<std::uint8_t>(
        bytes_.begin() + static_cast<std::ptrdiff_t>(offset),
        bytes_.begin() + static_cast<std::ptrdiff_t>(offset + size));
}

std::vector<Freeblock> BTreePage::freeblocks() const {
    return readFreeblockChain(bytes_.data(), usableSize(),
                               header_.headerOffset);
}

PageStats BTreePage::stats() const {
    PageStats out;
    out.headerOffset = header_.headerOffset;
    out.headerSize = header_.headerSize;
    out.pointerArrayOffset = pointerArrayOffset();
    out.pointerArrayBytes = header_.cellCount * 2u;
    out.pointerArrayEnd = pointerArrayEnd();
    out.cellContentStart = header_.cellContentStart;
    out.cellCount = header_.cellCount;
    if (out.pointerArrayEnd > out.cellContentStart) {
        throw PageCorruption("pointer array overlaps cell content");
    }
    out.unallocatedBytes = out.cellContentStart - out.pointerArrayEnd;
    const auto blocks = freeblocks();
    std::uint32_t largest = 0;
    out.freeblockBytes = sumFreeblocks(blocks, &largest);
    out.largestFreeblock = largest;
    out.fragmentedFreeBytes = header_.fragmentedFreeBytes;
    std::uint64_t total = static_cast<std::uint64_t>(out.unallocatedBytes) +
                          out.freeblockBytes + out.fragmentedFreeBytes;
    if (total > usableSize()) {
        throw PageCorruption("free space accounting exceeds usable page");
    }
    out.totalFreeBytes = static_cast<std::uint32_t>(total);
    return out;
}

bool BTreePage::canInsert(std::uint32_t cellSizeValue) const {
    if (cellSizeValue == 0) {
        return false;
    }
    try {
        const PageStats current = stats();
        return static_cast<std::uint64_t>(cellSizeValue) + 2u <=
               current.totalFreeBytes;
    } catch (const PageError&) {
        return false;
    }
}

InsertResult BTreePage::insertCell(std::size_t index,
                                   const std::uint8_t* cell,
                                   std::uint32_t cellSizeValue) {
    if (cell == nullptr) {
        throw PageError("null cell image");
    }
    if (index > header_.cellCount) {
        throw PageError("cell insertion index is out of range");
    }
    if (cellSizeValue == 0 || cellSizeValue > usableSize()) {
        throw PageCapacityError("cell size cannot fit in this page");
    }

    const std::vector<std::uint8_t> source(
        cell, cell + static_cast<std::ptrdiff_t>(cellSizeValue));
    InsertResult result;
    const std::size_t required =
        static_cast<std::size_t>(cellSizeValue) + 2u;

    for (;;) {
        PageStats current = stats();
        if (required > current.totalFreeBytes) {
            throw PageCapacityError("insufficient free space for cell and pointer");
        }

        const std::uint32_t ptrEnd = pointerArrayEnd();
        const std::uint32_t contentStart = header_.cellContentStart;
        if (ptrEnd > contentStart) {
            throw PageCorruption("pointer array overlaps cell content");
        }
        const std::uint32_t gap = contentStart - ptrEnd;
        std::vector<Freeblock> blocks = freeblocks();
        std::size_t fitting = blocks.size();
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            if (blocks[i].size >= cellSizeValue) {
                fitting = i;
                break;
            }
        }

        if (gap >= 2u && fitting != blocks.size()) {
            const std::uint32_t remainder =
                blocks[fitting].size - cellSizeValue;
            if (remainder < 4u &&
                static_cast<std::uint32_t>(header_.fragmentedFreeBytes) +
                        remainder >
                    255u) {
                defragment();
                result.defragmented = true;
                continue;
            }

            bool fragmented = false;
            const std::uint32_t cellOffset = allocateFromFreeblock(
                blocks, fitting, cellSizeValue, &fragmented);
            std::memcpy(bytes_.data() + cellOffset, source.data(),
                        source.size());
            insertPointer(index, cellOffset);
            cellSizes_[index] = cellSizeValue;
            result.usedFreeblock = true;
            if (fragmented) {
                header_.fragmentedFreeBytes = static_cast<std::uint8_t>(
                    header_.fragmentedFreeBytes + remainder);
            }
            writeHeader();
            result.cellOffset = cellOffset;
            return result;
        }

        const std::uint64_t newPointerEnd =
            static_cast<std::uint64_t>(ptrEnd) + 2u;
        if (gap >= 2u &&
            newPointerEnd + cellSizeValue <= contentStart) {
            const std::uint32_t newContentStart =
                contentStart - cellSizeValue;
            std::memcpy(bytes_.data() + newContentStart, source.data(),
                        source.size());
            insertPointer(index, newContentStart);
            cellSizes_[index] = cellSizeValue;
            writeContentStart(newContentStart);
            writeHeader();
            result.cellOffset = newContentStart;
            return result;
        }

        if (current.totalFreeBytes >= required) {
            defragment();
            result.defragmented = true;
            continue;
        }
        throw PageCapacityError("no contiguous space for cell");
    }
}

InsertResult BTreePage::insertCell(
    std::size_t index, const std::vector<std::uint8_t>& cell) {
    if (cell.empty()) {
        throw PageError("cell image must not be empty");
    }
    return insertCell(index, cell.data(),
                      static_cast<std::uint32_t>(cell.size()));
}

void BTreePage::insertPointer(std::size_t index, std::uint32_t offset) {
    if (index > header_.cellCount) {
        throw PageError("cell pointer insertion index is out of range");
    }
    if (offset == 0 || offset >= usableSize()) {
        throw PageCorruption("new cell offset is outside usable page");
    }
    if (offset > 65535u) {
        throw PageError("cell offset cannot be encoded in two bytes");
    }
    const std::uint32_t base = pointerArrayOffset();
    const std::uint32_t oldEnd = pointerArrayEnd();
    const std::uint32_t shiftBytes =
        static_cast<std::uint32_t>(header_.cellCount - index) * 2u;
    if (static_cast<std::uint64_t>(oldEnd) + 2u >
        static_cast<std::uint64_t>(header_.cellContentStart)) {
        throw PageCorruption("cell pointer array would overlap cell content");
    }
    if (shiftBytes != 0) {
        std::memmove(bytes_.data() + base +
                         static_cast<std::uint32_t>(index + 1) * 2u,
                     bytes_.data() + base +
                         static_cast<std::uint32_t>(index) * 2u,
                     shiftBytes);
    }
    writeBe16(bytes_.data() + base +
                  static_cast<std::uint32_t>(index) * 2u,
              static_cast<std::uint16_t>(offset));
    ++header_.cellCount;
    cellSizes_.insert(cellSizes_.begin() + static_cast<std::ptrdiff_t>(index),
                      static_cast<std::uint32_t>(0));
}

void BTreePage::removePointer(std::size_t index) {
    if (index >= header_.cellCount) {
        throw PageError("cell removal index is out of range");
    }
    const std::uint32_t base = pointerArrayOffset();
    const std::uint32_t shiftBytes =
        static_cast<std::uint32_t>(header_.cellCount - index - 1) * 2u;
    if (shiftBytes != 0) {
        std::memmove(bytes_.data() + base +
                         static_cast<std::uint32_t>(index) * 2u,
                     bytes_.data() + base +
                         static_cast<std::uint32_t>(index + 1) * 2u,
                     shiftBytes);
    }
    --header_.cellCount;
    cellSizes_.erase(cellSizes_.begin() +
                     static_cast<std::ptrdiff_t>(index));
}

std::uint32_t BTreePage::allocateFromFreeblock(
    std::vector<Freeblock>& blocks,
    std::size_t blockIndex,
    std::uint32_t cellSizeValue,
    bool* fragmented) {
    if (blockIndex >= blocks.size()) {
        throw PageError("freeblock index is out of range");
    }
    Freeblock& block = blocks[blockIndex];
    if (block.size < cellSizeValue) {
        throw PageCorruption("selected freeblock is too small");
    }
    const std::uint32_t cellOffset = block.offset;
    const std::uint32_t remainder = block.size - cellSizeValue;
    *fragmented = remainder < 4u;
    if (remainder >= 4u) {
        block.offset += cellSizeValue;
        block.size = remainder;
    } else {
        blocks.erase(blocks.begin() +
                     static_cast<std::ptrdiff_t>(blockIndex));
    }
    writeFreeblocks(blocks);
    return cellOffset;
}

void BTreePage::writeFreeblocks(std::vector<Freeblock>& blocks) {
    std::uint32_t previousEnd = 0;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const Freeblock& block = blocks[i];
        if (block.offset == 0 || block.offset >= usableSize() ||
            block.size < 4u ||
            static_cast<std::uint64_t>(block.offset) + block.size >
                static_cast<std::uint64_t>(usableSize())) {
            throw PageCorruption("invalid freeblock generated");
        }
        if (i != 0 && block.offset <= previousEnd) {
            throw PageCorruption("freeblocks overlap or were not coalesced");
        }
        previousEnd = block.offset + block.size;
    }

    header_.firstFreeblock =
        blocks.empty()
            ? 0
            : static_cast<std::uint16_t>(blocks.front().offset);
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const std::uint16_t next =
            i + 1 < blocks.size()
                ? static_cast<std::uint16_t>(blocks[i + 1].offset)
                : static_cast<std::uint16_t>(0);
        writeBe16(bytes_.data() + blocks[i].offset, next);
        writeBe16(bytes_.data() + blocks[i].offset + 2,
                  static_cast<std::uint16_t>(blocks[i].size));
    }
}

void BTreePage::eraseCell(std::size_t index) {
    if (!hasCellSize(index)) {
        throw PageError("cell size is not known for this page image");
    }
    eraseCell(index, cellSizes_[index]);
}

void BTreePage::eraseCell(std::size_t index,
                          std::uint32_t cellSizeValue) {
    if (index >= header_.cellCount) {
        throw PageError("cell removal index is out of range");
    }
    cellSizeValue = cellSize(index, cellSizeValue);

    if (cellSizeValue < 4u &&
        static_cast<std::uint32_t>(header_.fragmentedFreeBytes) +
                cellSizeValue >
            255u) {
        defragment();
    }

    std::uint32_t offset = cellOffset(index);
    if (offset < header_.cellContentStart ||
        static_cast<std::uint64_t>(offset) + cellSizeValue >
            static_cast<std::uint64_t>(usableSize())) {
        throw PageCorruption("cell removal range is outside content area");
    }

    const auto blocks = freeblocks();
    for (const auto& block : blocks) {
        const bool overlap =
            static_cast<std::uint64_t>(offset) <
                static_cast<std::uint64_t>(block.offset) + block.size &&
            static_cast<std::uint64_t>(block.offset) <
                static_cast<std::uint64_t>(offset) + cellSizeValue;
        if (overlap) {
            throw PageCorruption("cell overlaps an existing freeblock");
        }
    }

    removePointer(index);
    freeRegion(offset, cellSizeValue);
    writeHeader();
}

void BTreePage::freeRegion(std::uint32_t offset, std::uint32_t size) {
    if (size == 0 ||
        static_cast<std::uint64_t>(offset) + size >
            static_cast<std::uint64_t>(usableSize())) {
        throw PageCorruption("invalid region passed to freeblock manager");
    }
    std::uint32_t start = offset;
    std::uint32_t end = offset + size;
    std::vector<Freeblock> blocks = freeblocks();
    std::vector<Freeblock> kept;
    kept.reserve(blocks.size() + 1);
    bool merged = false;
    for (const auto& block : blocks) {
        const std::uint32_t blockEnd = block.offset + block.size;
        if (blockEnd == start) {
            start = block.offset;
            merged = true;
        } else if (block.offset == end) {
            end = blockEnd;
            merged = true;
        } else {
            kept.push_back(block);
        }
    }

    const std::uint32_t combinedSize = end - start;
    if (merged || combinedSize >= 4u) {
        kept.push_back(Freeblock{start, combinedSize});
        std::sort(kept.begin(), kept.end(),
                  [](const Freeblock& lhs, const Freeblock& rhs) {
                      return lhs.offset < rhs.offset;
                  });
        writeFreeblocks(kept);
    } else {
        header_.fragmentedFreeBytes = static_cast<std::uint8_t>(
            header_.fragmentedFreeBytes + combinedSize);
    }
}

DefragmentResult BTreePage::defragment() {
    for (std::size_t i = 0; i < header_.cellCount; ++i) {
        if (!hasCellSize(i)) {
            throw PageError(
                "all cell sizes must be known before defragmentation");
        }
    }

    std::vector<std::vector<std::uint8_t>> copies;
    copies.reserve(header_.cellCount);
    std::uint32_t totalCellBytes = 0;
    for (std::size_t i = 0; i < header_.cellCount; ++i) {
        const std::uint32_t size = cellSizes_[i];
        const std::uint32_t offset = cellOffset(i);
        if (offset < header_.cellContentStart ||
            static_cast<std::uint64_t>(offset) + size >
                static_cast<std::uint64_t>(usableSize())) {
            throw PageCorruption("cell range is invalid before defragmentation");
        }
        copies.push_back(cellBytes(i, size));
        totalCellBytes += size;
    }

    const PageStats before = stats();
    const std::uint32_t newPointerEnd = pointerArrayEnd();
    if (static_cast<std::uint64_t>(newPointerEnd) + totalCellBytes >
        static_cast<std::uint64_t>(usableSize())) {
        throw PageCorruption("cells cannot be compacted into usable page");
    }
    const std::uint32_t newContentStart = usableSize() - totalCellBytes;

    std::fill(bytes_.begin() + static_cast<std::ptrdiff_t>(newPointerEnd),
              bytes_.begin() + static_cast<std::ptrdiff_t>(usableSize()), 0u);

    std::uint32_t offset = newContentStart;
    const std::uint32_t pointerBase = pointerArrayOffset();
    for (std::size_t i = 0; i < copies.size(); ++i) {
        std::memcpy(bytes_.data() + offset, copies[i].data(),
                    copies[i].size());
        writeBe16(bytes_.data() + pointerBase +
                      static_cast<std::uint32_t>(i) * 2u,
                  static_cast<std::uint16_t>(offset));
        offset += static_cast<std::uint32_t>(copies[i].size());
    }
    header_.firstFreeblock = 0;
    header_.fragmentedFreeBytes = 0;
    writeContentStart(newContentStart);
    writeHeader();

    DefragmentResult result;
    result.movedCellCount = header_.cellCount;
    result.reclaimedBytes =
        before.freeblockBytes + before.fragmentedFreeBytes;
    result.fragmentedBytesRemoved = before.fragmentedFreeBytes;
    return result;
}

bool BTreePage::validate(std::string* error) const {
    auto fail = [&](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    try {
        const PageHeader parsed =
            readPageHeader(bytes_.data(), usableSize(), config_.headerOffset);
        if (parsed.type != header_.type ||
            parsed.firstFreeblock != header_.firstFreeblock ||
            parsed.cellCount != header_.cellCount ||
            parsed.cellContentStart != header_.cellContentStart ||
            parsed.fragmentedFreeBytes != header_.fragmentedFreeBytes ||
            parsed.rightChildPage != header_.rightChildPage ||
            parsed.headerSize != header_.headerSize ||
            parsed.headerOffset != header_.headerOffset) {
            return fail("cached page header differs from page image");
        }

        if (pointerArrayEnd() > header_.cellContentStart) {
            return fail("cell pointer array overlaps cell content");
        }
        if (cellSizes_.size() != header_.cellCount &&
            !cellSizes_.empty()) {
            return fail("cell size vector length differs from cell count");
        }

        struct Interval {
            std::uint32_t begin;
            std::uint32_t end;
        };
        std::vector<Interval> intervals;
        std::vector<std::uint32_t> cellOffsets;
        bool allSizesKnown = header_.cellCount == 0;
        for (std::size_t i = 0; i < header_.cellCount; ++i) {
            const std::uint32_t offset = cellOffset(i);
            if (offset < header_.cellContentStart || offset >= usableSize()) {
                return fail("cell pointer lies outside cell content area");
            }
            cellOffsets.push_back(offset);
            if (hasCellSize(i)) {
                const std::uint32_t size = cellSizes_[i];
                if (size == 0 ||
                    static_cast<std::uint64_t>(offset) + size >
                        static_cast<std::uint64_t>(usableSize())) {
                    return fail("cell range exceeds usable page");
                }
                intervals.push_back(
                    Interval{offset, offset + size});
            } else {
                allSizesKnown = false;
            }
        }
        std::sort(cellOffsets.begin(), cellOffsets.end());
        if (std::adjacent_find(cellOffsets.begin(), cellOffsets.end()) !=
            cellOffsets.end()) {
            return fail("duplicate cell pointer");
        }

        const auto blocks =
            readFreeblockChain(bytes_.data(), usableSize(),
                               header_.headerOffset);
        if ((!blocks.empty() && blocks.front().offset == 0) ||
            (blocks.empty() && header_.firstFreeblock != 0) ||
            (!blocks.empty() &&
             header_.firstFreeblock != blocks.front().offset)) {
            return fail("freeblock chain head is inconsistent");
        }
        for (const auto& block : blocks) {
            intervals.push_back(
                Interval{block.offset, block.offset + block.size});
        }

        if (allSizesKnown) {
            std::sort(intervals.begin(), intervals.end(),
                      [](const Interval& lhs, const Interval& rhs) {
                          return lhs.begin < rhs.begin;
                      });
            std::uint64_t covered = 0;
            std::uint32_t previousEnd = 0;
            for (const auto& interval : intervals) {
                if (interval.begin < previousEnd) {
                    return fail("cells and freeblocks overlap");
                }
                if (interval.end > usableSize()) {
                    return fail("cell or freeblock exceeds usable page");
                }
                covered += interval.end - interval.begin;
                previousEnd = interval.end;
            }
            const std::uint64_t contentBytes =
                static_cast<std::uint64_t>(usableSize()) -
                header_.cellContentStart;
            if (covered > contentBytes) {
                return fail("occupied content exceeds cell content area");
            }
            const std::uint32_t fragmented =
                static_cast<std::uint32_t>(contentBytes - covered);
            if (fragmented != header_.fragmentedFreeBytes) {
                return fail(
                    "fragmented free byte count does not match page layout");
            }
        }
        if (error != nullptr) {
            error->clear();
        }
        return true;
    } catch (const std::exception& ex) {
        return fail(std::string("page validation exception: ") + ex.what());
    }
}

}  // namespace vbtree
