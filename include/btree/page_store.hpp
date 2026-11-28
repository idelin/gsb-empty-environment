#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

namespace btree {

using PageId = std::uint32_t;

inline constexpr std::size_t kPageSize = 4096;
using PageBuffer = std::array<std::uint8_t, kPageSize>;

class PageStore {
public:
    static constexpr std::size_t kPageSize = btree::kPageSize;

    virtual ~PageStore() = default;

    virtual void readPage(PageId page_id, PageBuffer& page) const = 0;
    virtual void writePage(PageId page_id, const PageBuffer& page) = 0;
    virtual std::uint32_t pageCount() const = 0;
    virtual void sync() {}
};

class MemoryPageStore final : public PageStore {
public:
    MemoryPageStore() = default;

    void readPage(PageId page_id, PageBuffer& page) const override;
    void writePage(PageId page_id, const PageBuffer& page) override;
    std::uint32_t pageCount() const override;

    void clear();
    bool hasPage(PageId page_id) const;

private:
    std::map<PageId, PageBuffer> pages_;
};

class FilePageStore final : public PageStore {
public:
    explicit FilePageStore(std::string path, bool truncate = false);
    ~FilePageStore() override;

    FilePageStore(const FilePageStore&) = delete;
    FilePageStore& operator=(const FilePageStore&) = delete;

    void readPage(PageId page_id, PageBuffer& page) const override;
    void writePage(PageId page_id, const PageBuffer& page) override;
    std::uint32_t pageCount() const override;
    void sync() override;

private:
    std::string path_;
    mutable std::fstream file_;
    mutable std::mutex mutex_;
    std::uint32_t page_count_ = 0;
};

}  // namespace btree
