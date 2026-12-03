#pragma once

#include "vbtree/overflow.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace vbtree {

struct PayloadLayout {
    std::size_t payloadSize = 0;
    std::size_t minLocal = 0;
    std::size_t maxLocal = 0;
    std::size_t localSize = 0;
    std::size_t overflowSize = 0;
    std::uint32_t overflowPageCount = 0;

    bool hasOverflow() const noexcept { return overflowSize != 0; }
};

PayloadLayout calculatePayloadLayout(std::size_t payloadSize,
                                     std::size_t usableSize,
                                     PageType pageType);

std::size_t varintLength(std::uint64_t value) noexcept;
std::vector<std::uint8_t> encodeVarint(std::uint64_t value);
std::uint64_t decodeVarint(const std::uint8_t* data,
                           std::size_t available,
                           std::size_t* consumed = nullptr);

struct TableLeafCellInfo {
    std::size_t payloadSize = 0;
    std::int64_t rowid = 0;
    std::size_t prefixSize = 0;
    std::size_t localPayloadOffset = 0;
    std::size_t localPayloadSize = 0;
    std::size_t overflowPointerOffset = 0;
    std::uint32_t firstOverflowPage = 0;
    PayloadLayout layout;
};

TableLeafCellInfo inspectTableLeafCell(const std::uint8_t* cell,
                                       std::size_t cellSize,
                                       std::size_t usableSize);

std::size_t tableLeafCellSize(std::size_t payloadSize,
                              std::int64_t rowid,
                              std::size_t usableSize);

struct LeafRecord {
    std::int64_t rowid = 0;
    std::vector<std::uint8_t> payload;
};

struct LeafInsertResult {
    InsertResult pageResult;
    PayloadLayout payloadLayout;
    std::uint32_t firstOverflowPage = 0;
    std::uint32_t overflowPageCount = 0;
    std::size_t cellSize = 0;
};

class LeafTablePage {
public:
    // The page store must outlive this object when overflow cells are used.
    LeafTablePage(const PageConfig& config, PageStore* store);

    LeafTablePage(std::vector<std::uint8_t> page,
                  const PageConfig& config,
                  PageStore* store,
                  std::vector<std::uint32_t> cellSizes = {});

    const BTreePage& page() const noexcept { return page_; }
    BTreePage& page() noexcept { return page_; }
    const PageHeader& header() const noexcept { return page_.header(); }
    PageStore* store() const noexcept { return store_; }

    std::size_t cellCount() const noexcept { return page_.cellCount(); }
    bool empty() const noexcept { return page_.empty(); }

    bool canInsertPayload(std::size_t payloadSize,
                          std::int64_t rowid = 0) const;

    LeafInsertResult insert(std::size_t index,
                            std::int64_t rowid,
                            const std::uint8_t* payload,
                            std::size_t payloadSize);
    LeafInsertResult insert(std::size_t index,
                            std::int64_t rowid,
                            const std::vector<std::uint8_t>& payload);

    LeafRecord record(std::size_t index) const;
    void erase(std::size_t index);

    DefragmentResult defragment() { return page_.defragment(); }
    PageStats stats() const { return page_.stats(); }

    // Structural page validation plus overflow-chain length validation.
    bool validate(std::string* error = nullptr) const;

private:
    TableLeafCellInfo inspect(std::size_t index) const;

    BTreePage page_;
    PageStore* store_;
};

}  // namespace vbtree
