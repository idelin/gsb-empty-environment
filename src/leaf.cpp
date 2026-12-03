#include "vbtree/leaf.hpp"

#include <limits>
#include <utility>

namespace vbtree {
namespace {

std::int64_t signedFromVarint(std::uint64_t value) noexcept {
    if (value < (std::uint64_t{1} << 63)) {
        return static_cast<std::int64_t>(value);
    }
    return -static_cast<std::int64_t>(~value) - 1;
}

std::size_t checkedPayloadSize(std::uint64_t value) {
    if (value > std::numeric_limits<std::size_t>::max()) {
        throw PageCorruption("payload size does not fit size_t");
    }
    return static_cast<std::size_t>(value);
}

void appendVarint(std::vector<std::uint8_t>& out, std::uint64_t value) {
    const auto encoded = encodeVarint(value);
    out.insert(out.end(), encoded.begin(), encoded.end());
}

}  // namespace

PayloadLayout calculatePayloadLayout(std::size_t payloadSize,
                                     std::size_t usableSize,
                                     PageType pageType) {
    if (usableSize < 12 || usableSize > kMaxPageSize) {
        throw PageError("usable page size is invalid for payload layout");
    }
    if (!isLeaf(pageType)) {
        throw PageError("payload layout requires a leaf page type");
    }

    const std::int64_t signedMinLocal =
        static_cast<std::int64_t>((usableSize - 12u) * 32u / 255u) - 23;
    if (signedMinLocal <= 0) {
        throw PageError("usable page is too small to derive minLocal");
    }
    const std::int64_t signedMaxLocal =
        pageType == PageType::LeafTable
            ? static_cast<std::int64_t>(usableSize) - 35
            : static_cast<std::int64_t>((usableSize - 12u) * 64u / 255u) -
                  23;
    if (signedMaxLocal <= 0) {
        throw PageError("usable page is too small to derive maxLocal");
    }
    const std::size_t minLocal = static_cast<std::size_t>(signedMinLocal);
    const std::size_t maxLocal = static_cast<std::size_t>(signedMaxLocal);
    if (minLocal > maxLocal) {
        throw PageError("page payload thresholds are inconsistent");
    }

    PayloadLayout layout;
    layout.payloadSize = payloadSize;
    layout.minLocal = minLocal;
    layout.maxLocal = maxLocal;
    if (payloadSize <= maxLocal) {
        layout.localSize = payloadSize;
        layout.overflowSize = 0;
        layout.overflowPageCount = 0;
        return layout;
    }
    if (usableSize <= 4) {
        throw PageError("usable page cannot hold overflow pages");
    }
    const std::size_t pagePayloadCapacity = usableSize - 4u;
    layout.localSize =
        minLocal + (payloadSize - minLocal) % pagePayloadCapacity;
    if (layout.localSize > maxLocal) {
        layout.localSize = minLocal;
    }
    layout.overflowSize = payloadSize - layout.localSize;
    const std::size_t pages =
        layout.overflowSize / pagePayloadCapacity +
        (layout.overflowSize % pagePayloadCapacity != 0 ? 1u : 0u);
    if (pages > std::numeric_limits<std::uint32_t>::max()) {
        throw PageError("payload requires too many overflow pages");
    }
    layout.overflowPageCount = static_cast<std::uint32_t>(pages);
    return layout;
}

std::size_t varintLength(std::uint64_t value) noexcept {
    if (value <= 0x7fu) {
        return 1;
    }
    if (value < (std::uint64_t{1} << 56)) {
        std::size_t bytes = 2;
        while (bytes < 8) {
            const std::uint64_t limit =
                std::uint64_t{1} << (7u * static_cast<unsigned>(bytes));
            if (value < limit) {
                break;
            }
            ++bytes;
        }
        return bytes;
    }
    return 9;
}

std::vector<std::uint8_t> encodeVarint(std::uint64_t value) {
    const std::size_t length = varintLength(value);
    std::vector<std::uint8_t> out;
    out.resize(length);
    if (length == 1) {
        out[0] = static_cast<std::uint8_t>(value);
        return out;
    }
    if (length == 9) {
        for (std::size_t i = 0; i < 8; ++i) {
            const unsigned shift =
                static_cast<unsigned>(57u - 7u * static_cast<unsigned>(i));
            out[i] = static_cast<std::uint8_t>(
                0x80u | ((value >> shift) & 0x7fu));
        }
        out[8] = static_cast<std::uint8_t>(value & 0xffu);
        return out;
    }
    for (std::size_t i = 0; i + 1 < length; ++i) {
        const unsigned shift =
            static_cast<unsigned>(7u * (length - 1u - i));
        out[i] = static_cast<std::uint8_t>(
            0x80u | ((value >> shift) & 0x7fu));
    }
    out[length - 1] = static_cast<std::uint8_t>(value & 0x7fu);
    return out;
}

std::uint64_t decodeVarint(const std::uint8_t* data,
                           std::size_t available,
                           std::size_t* consumed) {
    if (data == nullptr && available != 0) {
        throw PageCorruption("null varint buffer");
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 9; ++i) {
        if (i >= available) {
            throw PageCorruption("truncated varint");
        }
        const std::uint8_t byte = data[i];
        if (i == 8) {
            value = (value << 8) | byte;
            if (consumed != nullptr) {
                *consumed = 9;
            }
            return value;
        }
        value = (value << 7) | (byte & 0x7fu);
        if ((byte & 0x80u) == 0) {
            if (consumed != nullptr) {
                *consumed = i + 1;
            }
            return value;
        }
    }
    throw PageCorruption("varint is longer than nine bytes");
}

TableLeafCellInfo inspectTableLeafCell(const std::uint8_t* cell,
                                       std::size_t cellSize,
                                       std::size_t usableSize) {
    if (cell == nullptr || cellSize == 0) {
        throw PageCorruption("empty table leaf cell");
    }

    std::size_t consumed = 0;
    const std::uint64_t payloadSizeRaw =
        decodeVarint(cell, cellSize, &consumed);
    const std::size_t payloadSize = checkedPayloadSize(payloadSizeRaw);
    const std::size_t payloadVarintBytes = consumed;
    const std::uint64_t rowidRaw =
        decodeVarint(cell + consumed, cellSize - consumed, &consumed);
    const std::size_t prefixSize = payloadVarintBytes + consumed;

    TableLeafCellInfo info;
    info.payloadSize = payloadSize;
    info.rowid = signedFromVarint(rowidRaw);
    info.prefixSize = prefixSize;
    info.layout =
        calculatePayloadLayout(payloadSize, usableSize, PageType::LeafTable);
    info.localPayloadOffset = prefixSize;
    info.localPayloadSize = info.layout.localSize;

    const std::size_t suffixSize =
        info.layout.localSize + (info.layout.hasOverflow() ? 4u : 0u);
    if (prefixSize + suffixSize != cellSize) {
        throw PageCorruption("table leaf cell size does not match payload layout");
    }
    if (info.layout.hasOverflow()) {
        info.overflowPointerOffset = prefixSize + info.layout.localSize;
        info.firstOverflowPage =
            readBe32(cell + info.overflowPointerOffset);
        if (info.firstOverflowPage == 0) {
            throw PageCorruption("overflow cell has page-zero pointer");
        }
    }
    return info;
}

std::size_t tableLeafCellSize(std::size_t payloadSize,
                              std::int64_t rowid,
                              std::size_t usableSize) {
    const PayloadLayout layout =
        calculatePayloadLayout(payloadSize, usableSize, PageType::LeafTable);
    const std::uint64_t rowidRaw = static_cast<std::uint64_t>(rowid);
    return varintLength(payloadSize) + varintLength(rowidRaw) +
           layout.localSize + (layout.hasOverflow() ? 4u : 0u);
}

LeafTablePage::LeafTablePage(const PageConfig& config, PageStore* store)
    : page_(config), store_(store) {
    if (config.type != PageType::LeafTable) {
        throw PageError("LeafTablePage requires a table leaf page");
    }
}

LeafTablePage::LeafTablePage(std::vector<std::uint8_t> page,
                             const PageConfig& config,
                             PageStore* store,
                             std::vector<std::uint32_t> cellSizes)
    : page_(std::move(page), config, std::move(cellSizes)),
      store_(store) {
    if (config.type != PageType::LeafTable) {
        throw PageError("LeafTablePage requires a table leaf page");
    }
}

bool LeafTablePage::canInsertPayload(std::size_t payloadSize,
                                     std::int64_t rowid) const {
    const std::size_t cellSize =
        tableLeafCellSize(payloadSize, rowid, page_.usableSize());
    return cellSize <= std::numeric_limits<std::uint32_t>::max() &&
           page_.canInsert(static_cast<std::uint32_t>(cellSize));
}

LeafInsertResult LeafTablePage::insert(
    std::size_t index,
    std::int64_t rowid,
    const std::uint8_t* payload,
    std::size_t payloadSize) {
    if (payload == nullptr && payloadSize != 0) {
        throw PageError("null payload");
    }
    if (index > page_.cellCount()) {
        throw PageError("leaf insertion index is out of range");
    }

    const PayloadLayout layout = calculatePayloadLayout(
        payloadSize, page_.usableSize(), PageType::LeafTable);
    const std::size_t cellSize =
        tableLeafCellSize(payloadSize, rowid, page_.usableSize());
    if (cellSize > std::numeric_limits<std::uint32_t>::max()) {
        throw PageCapacityError("cell size exceeds page offset space");
    }
    if (!page_.canInsert(static_cast<std::uint32_t>(cellSize))) {
        throw PageCapacityError("leaf cell does not fit in page");
    }

    LeafInsertResult result;
    result.payloadLayout = layout;
    result.cellSize = cellSize;

    std::uint32_t firstOverflowPage = 0;
    if (layout.hasOverflow()) {
        if (store_ == nullptr) {
            throw PageError("overflow storage is required for this payload");
        }
        const OverflowWriteResult written = OverflowChain::write(
            *store_, payload + layout.localSize, layout.overflowSize);
        firstOverflowPage = written.firstPage;
        result.firstOverflowPage = written.firstPage;
        result.overflowPageCount = written.pageCount;
    }

    try {
        std::vector<std::uint8_t> cell;
        cell.reserve(cellSize);
        appendVarint(cell, payloadSize);
        appendVarint(cell, static_cast<std::uint64_t>(rowid));
        if (layout.localSize != 0) {
            cell.insert(
                cell.end(), payload,
                payload + static_cast<std::ptrdiff_t>(layout.localSize));
        }
        if (layout.hasOverflow()) {
            const std::size_t pointerOffset = cell.size();
            cell.resize(cell.size() + 4u, 0u);
            writeBe32(cell.data() + pointerOffset, firstOverflowPage);
        }
        if (cell.size() != cellSize) {
            throw PageError("constructed leaf cell has unexpected size");
        }
        result.pageResult =
            page_.insertCell(index, cell.data(),
                             static_cast<std::uint32_t>(cell.size()));
    } catch (...) {
        if (firstOverflowPage != 0) {
            try {
                OverflowChain::release(*store_, firstOverflowPage);
            } catch (...) {
            }
        }
        throw;
    }
    return result;
}

LeafInsertResult LeafTablePage::insert(
    std::size_t index,
    std::int64_t rowid,
    const std::vector<std::uint8_t>& payload) {
    return insert(index, rowid,
                  payload.empty() ? nullptr : payload.data(),
                  payload.size());
}

TableLeafCellInfo LeafTablePage::inspect(std::size_t index) const {
    const std::uint32_t cellSize = page_.cellSize(index);
    return inspectTableLeafCell(
        page_.data().data() + page_.cellOffset(index), cellSize,
        page_.usableSize());
}

LeafRecord LeafTablePage::record(std::size_t index) const {
    const TableLeafCellInfo info = inspect(index);
    const std::uint8_t* cell =
        page_.data().data() + page_.cellOffset(index);

    LeafRecord record;
    record.rowid = info.rowid;
    record.payload.reserve(info.payloadSize);
    if (info.localPayloadSize != 0) {
        record.payload.insert(
            record.payload.end(),
            cell + info.localPayloadOffset,
            cell + info.localPayloadOffset + info.localPayloadSize);
    }

    if (info.layout.hasOverflow()) {
        if (store_ == nullptr) {
            throw PageError("overflow storage is required to read this cell");
        }
        const std::vector<std::uint8_t> overflow = OverflowChain::read(
            *store_, info.firstOverflowPage, info.layout.overflowSize);
        record.payload.insert(record.payload.end(), overflow.begin(),
                              overflow.end());
    }
    if (record.payload.size() != info.payloadSize) {
        throw PageCorruption("record payload size differs from cell header");
    }
    return record;
}

void LeafTablePage::erase(std::size_t index) {
    const TableLeafCellInfo info = inspect(index);
    OverflowChainInfo chain;
    if (info.layout.hasOverflow()) {
        if (store_ == nullptr) {
            throw PageError("overflow storage is required to erase this cell");
        }
        chain = OverflowChain::inspect(*store_, info.firstOverflowPage);
        if (chain.pageCount != info.layout.overflowPageCount) {
            throw PageCorruption(
                "overflow chain length differs from payload layout");
        }
    }

    page_.eraseCell(index);
    if (info.layout.hasOverflow()) {
        for (std::uint32_t pageNumber : chain.pages) {
            store_->freePage(pageNumber);
        }
    }
}

bool LeafTablePage::validate(std::string* error) const {
    std::string pageError;
    if (!page_.validate(&pageError)) {
        if (error != nullptr) {
            *error = pageError;
        }
        return false;
    }
    try {
        for (std::size_t i = 0; i < page_.cellCount(); ++i) {
            const TableLeafCellInfo info = inspect(i);
            if (info.layout.hasOverflow()) {
                if (store_ == nullptr) {
                    throw PageCorruption(
                        "overflow cell has no backing page store");
                }
                const OverflowChainInfo chain =
                    OverflowChain::inspect(*store_, info.firstOverflowPage);
                if (chain.pageCount != info.layout.overflowPageCount) {
                    throw PageCorruption(
                        "overflow chain length differs from payload layout");
                }
            }
        }
        if (error != nullptr) {
            error->clear();
        }
        return true;
    } catch (const std::exception& ex) {
        if (error != nullptr) {
            *error = ex.what();
        }
        return false;
    }
}

}  // namespace vbtree
