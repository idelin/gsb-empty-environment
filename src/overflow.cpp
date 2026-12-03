#include "vbtree/overflow.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace vbtree {

MemoryPageStore::MemoryPageStore(std::uint32_t pageSize,
                                 std::uint32_t usableSize)
    : pageSize_(pageSize),
      usableSize_(usableSize == 0 ? pageSize : usableSize),
      pages_(1),
      allocated_(1, 0u) {
    if (pageSize_ == 0 || pageSize_ > kMaxPageSize) {
        throw PageError("page store size must be in [1, 65536]");
    }
    if (usableSize_ > pageSize_ || usableSize_ < 5) {
        throw PageError("page store usable size must be in [5, page size]");
    }
}

std::uint32_t MemoryPageStore::allocatePage() {
    std::uint32_t pageNumber = 0;
    if (!freeList_.empty()) {
        pageNumber = freeList_.back();
        freeList_.pop_back();
    } else {
        if (nextPage_ == 0 ||
            nextPage_ == std::numeric_limits<std::uint32_t>::max()) {
            throw OverflowError("page number space exhausted");
        }
        pageNumber = nextPage_++;
        if (pages_.size() <= pageNumber) {
            pages_.resize(static_cast<std::size_t>(pageNumber) + 1u);
        }
        allocated_.resize(pages_.size(), 0u);
    }

    if (pageNumber == 0 || pageNumber >= pages_.size()) {
        throw OverflowError("allocator produced an invalid page number");
    }
    pages_[pageNumber].assign(pageSize_, 0u);
    if (!allocated_[pageNumber]) {
        ++allocatedCount_;
    }
    allocated_[pageNumber] = 1u;
    return pageNumber;
}

void MemoryPageStore::freePage(std::uint32_t pageNumber) {
    requireAllocated(pageNumber);
    std::fill(pages_[pageNumber].begin(), pages_[pageNumber].end(), 0u);
    allocated_[pageNumber] = 0u;
    --allocatedCount_;
    freeList_.push_back(pageNumber);
}

std::uint8_t* MemoryPageStore::pageData(std::uint32_t pageNumber) {
    requireAllocated(pageNumber);
    return pages_[pageNumber].data();
}

const std::uint8_t* MemoryPageStore::pageData(
    std::uint32_t pageNumber) const {
    requireAllocated(pageNumber);
    return pages_[pageNumber].data();
}

bool MemoryPageStore::isAllocated(std::uint32_t pageNumber) const {
    return pageNumber != 0 && pageNumber < pages_.size() &&
           allocated_[pageNumber] != 0;
}

std::size_t MemoryPageStore::allocatedPageCount() const {
    return allocatedCount_;
}

void MemoryPageStore::requireAllocated(std::uint32_t pageNumber) const {
    if (pageNumber == 0 || pageNumber >= pages_.size() ||
        allocated_[pageNumber] == 0) {
        throw OverflowError("page number is not allocated");
    }
}

OverflowWriteResult OverflowChain::write(PageStore& store,
                                         const std::uint8_t* data,
                                         std::size_t size) {
    if (size == 0) {
        if (data == nullptr) {
            return OverflowWriteResult{};
        }
        return OverflowWriteResult{};
    }
    if (data == nullptr) {
        throw OverflowError("null overflow payload");
    }
    const std::uint32_t capacity = store.usableSize();
    if (capacity < 5) {
        throw OverflowError("overflow page has no payload capacity");
    }
    const std::size_t dataCapacity = capacity - 4u;
    const std::size_t pagesNeeded =
        size / dataCapacity + (size % dataCapacity != 0 ? 1u : 0u);
    if (pagesNeeded > std::numeric_limits<std::uint32_t>::max()) {
        throw OverflowError("overflow chain is too long");
    }

    std::vector<std::uint32_t> pages;
    pages.reserve(pagesNeeded);
    try {
        for (std::size_t i = 0; i < pagesNeeded; ++i) {
            const std::uint32_t pageNumber = store.allocatePage();
            if (pageNumber == 0) {
                throw OverflowError("allocator returned page zero");
            }
            pages.push_back(pageNumber);
        }
    } catch (...) {
        for (std::uint32_t pageNumber : pages) {
            try {
                store.freePage(pageNumber);
            } catch (...) {
            }
        }
        throw;
    }

    try {
        std::size_t consumed = 0;
        for (std::size_t i = 0; i < pages.size(); ++i) {
            std::uint8_t* page = store.pageData(pages[i]);
            if (page == nullptr) {
                throw OverflowError("page store returned a null page image");
            }
            std::fill(page, page + store.pageSize(), 0u);
            const std::uint32_t next =
                i + 1 < pages.size() ? pages[i + 1] : 0u;
            writeBe32(page, next);
            const std::size_t chunk =
                std::min(dataCapacity, size - consumed);
            if (chunk != 0) {
                std::memcpy(page + 4, data + consumed, chunk);
                consumed += chunk;
            }
        }
        if (consumed != size) {
            throw OverflowError("overflow write did not consume all bytes");
        }
    } catch (...) {
        for (std::uint32_t pageNumber : pages) {
            try {
                store.freePage(pageNumber);
            } catch (...) {
            }
        }
        throw;
    }

    OverflowWriteResult result;
    result.firstPage = pages.front();
    result.pageCount = static_cast<std::uint32_t>(pages.size());
    return result;
}

OverflowWriteResult OverflowChain::write(
    PageStore& store, const std::vector<std::uint8_t>& data) {
    return write(store, data.empty() ? nullptr : data.data(), data.size());
}

OverflowChainInfo OverflowChain::inspect(PageStore& store,
                                         std::uint32_t firstPage) {
    OverflowChainInfo info;
    info.firstPage = firstPage;
    if (store.usableSize() < 5) {
        throw OverflowError("overflow page has no payload capacity");
    }
    info.dataCapacityPerPage = store.usableSize() - 4u;
    if (firstPage == 0) {
        return info;
    }

    std::unordered_set<std::uint32_t> visited;
    std::uint32_t current = firstPage;
    while (current != 0) {
        if (!visited.insert(current).second) {
            throw OverflowError("overflow chain contains a cycle");
        }
        const std::uint8_t* page = store.pageData(current);
        const std::uint32_t next = readBe32(page);
        info.pages.push_back(current);
        current = next;
    }
    info.pageCount = static_cast<std::uint32_t>(info.pages.size());
    info.totalDataCapacity =
        static_cast<std::uint64_t>(info.pageCount) *
        info.dataCapacityPerPage;
    return info;
}

std::vector<std::uint8_t> OverflowChain::read(PageStore& store,
                                              std::uint32_t firstPage,
                                              std::size_t payloadSize) {
    if (payloadSize == 0) {
        if (firstPage != 0) {
            throw OverflowError("unexpected overflow chain for empty payload");
        }
        return {};
    }
    if (firstPage == 0) {
        throw OverflowError("missing first overflow page");
    }
    if (store.usableSize() < 5) {
        throw OverflowError("overflow page has no payload capacity");
    }

    const std::size_t dataCapacity = store.usableSize() - 4u;
    const std::size_t pagesNeeded =
        payloadSize / dataCapacity +
        (payloadSize % dataCapacity != 0 ? 1u : 0u);
    const OverflowChainInfo info = inspect(store, firstPage);
    if (info.pageCount != pagesNeeded) {
        throw OverflowError("overflow chain length does not match payload size");
    }

    std::vector<std::uint8_t> result;
    result.reserve(payloadSize);
    std::size_t copied = 0;
    for (std::uint32_t pageNumber : info.pages) {
        const std::uint8_t* page = store.pageData(pageNumber);
        const std::size_t chunk = std::min(dataCapacity, payloadSize - copied);
        result.insert(result.end(), page + 4, page + 4 + chunk);
        copied += chunk;
    }
    if (copied != payloadSize) {
        throw OverflowError("overflow read did not produce the full payload");
    }
    return result;
}

std::uint32_t OverflowChain::release(PageStore& store,
                                     std::uint32_t firstPage) {
    if (firstPage == 0) {
        return 0;
    }
    const OverflowChainInfo info = inspect(store, firstPage);
    for (std::uint32_t pageNumber : info.pages) {
        store.freePage(pageNumber);
    }
    return info.pageCount;
}

}  // namespace vbtree
