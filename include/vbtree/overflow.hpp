#pragma once

#include "vbtree/page.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vbtree {

class PageStore {
public:
    virtual ~PageStore() = default;

    virtual std::uint32_t pageSize() const = 0;
    virtual std::uint32_t usableSize() const = 0;
    virtual std::uint32_t allocatePage() = 0;
    virtual void freePage(std::uint32_t pageNumber) = 0;
    virtual std::uint8_t* pageData(std::uint32_t pageNumber) = 0;
    virtual const std::uint8_t* pageData(
        std::uint32_t pageNumber) const = 0;
    virtual bool isAllocated(std::uint32_t pageNumber) const = 0;
    virtual std::size_t allocatedPageCount() const = 0;
};

class MemoryPageStore : public PageStore {
public:
    explicit MemoryPageStore(std::uint32_t pageSize,
                             std::uint32_t usableSize = 0);

    std::uint32_t pageSize() const noexcept override { return pageSize_; }
    std::uint32_t usableSize() const noexcept override { return usableSize_; }
    std::uint32_t allocatePage() override;
    void freePage(std::uint32_t pageNumber) override;
    std::uint8_t* pageData(std::uint32_t pageNumber) override;
    const std::uint8_t* pageData(std::uint32_t pageNumber) const override;
    bool isAllocated(std::uint32_t pageNumber) const override;
    std::size_t allocatedPageCount() const override;

    std::size_t totalPageSlots() const noexcept {
        return pages_.empty() ? 0 : pages_.size() - 1;
    }
    std::size_t reusablePageCount() const noexcept {
        return freeList_.size();
    }

private:
    void requireAllocated(std::uint32_t pageNumber) const;

    std::uint32_t pageSize_;
    std::uint32_t usableSize_;
    std::vector<std::vector<std::uint8_t>> pages_;
    std::vector<std::uint8_t> allocated_;
    std::vector<std::uint32_t> freeList_;
    std::uint32_t nextPage_ = 1;
    std::size_t allocatedCount_ = 0;
};

class OverflowError : public PageError {
public:
    using PageError::PageError;
};

struct OverflowWriteResult {
    std::uint32_t firstPage = 0;
    std::uint32_t pageCount = 0;
};

struct OverflowChainInfo {
    std::uint32_t firstPage = 0;
    std::uint32_t pageCount = 0;
    std::uint32_t dataCapacityPerPage = 0;
    std::uint64_t totalDataCapacity = 0;
    std::vector<std::uint32_t> pages;
};

class OverflowChain {
public:
    static OverflowWriteResult write(PageStore& store,
                                     const std::uint8_t* data,
                                     std::size_t size);
    static OverflowWriteResult write(PageStore& store,
                                     const std::vector<std::uint8_t>& data);

    static std::vector<std::uint8_t> read(PageStore& store,
                                          std::uint32_t firstPage,
                                          std::size_t payloadSize);

    // Traverses and validates the complete chain before freeing any page, so a
    // corrupt chain cannot cause a partial release.
    static std::uint32_t release(PageStore& store,
                                 std::uint32_t firstPage);

    static OverflowChainInfo inspect(PageStore& store,
                                     std::uint32_t firstPage);
};

}  // namespace vbtree
