#include "btree/page_store.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace btree {

void MemoryPageStore::readPage(PageId page_id, PageBuffer& page) const {
    const auto it = pages_.find(page_id);
    if (it == pages_.end()) {
        page.fill(0);
        return;
    }
    page = it->second;
}

void MemoryPageStore::writePage(PageId page_id, const PageBuffer& page) {
    pages_[page_id] = page;
}

std::uint32_t MemoryPageStore::pageCount() const {
    if (pages_.empty()) {
        return 0;
    }
    return static_cast<std::uint32_t>(pages_.rbegin()->first + 1U);
}

void MemoryPageStore::clear() {
    pages_.clear();
}

bool MemoryPageStore::hasPage(PageId page_id) const {
    return pages_.find(page_id) != pages_.end();
}

namespace {

std::uint32_t filePageCount(const std::string& path) {
    std::ifstream probe(path, std::ios::binary | std::ios::ate);
    if (!probe) {
        return 0;
    }
    const std::streamoff end = probe.tellg();
    if (end < 0) {
        throw std::runtime_error("cannot determine database file size");
    }
    const auto bytes = static_cast<std::uint64_t>(end);
    if (bytes % static_cast<std::uint64_t>(kPageSize) != 0U) {
        throw std::runtime_error("database file size is not page aligned");
    }
    const std::uint64_t pages = bytes / static_cast<std::uint64_t>(kPageSize);
    if (pages > static_cast<std::uint64_t>(
                    std::numeric_limits<std::uint32_t>::max())) {
        throw std::runtime_error("database file is too large");
    }
    return static_cast<std::uint32_t>(pages);
}

}  // namespace

FilePageStore::FilePageStore(std::string path, bool truncate)
    : path_(std::move(path)) {
    if (truncate) {
        std::ofstream create(path_, std::ios::binary | std::ios::trunc);
        if (!create) {
            throw std::runtime_error("cannot create database file: " + path_);
        }
    } else {
        std::ifstream probe(path_, std::ios::binary);
        if (!probe) {
            std::ofstream create(path_, std::ios::binary);
            if (!create) {
                throw std::runtime_error("cannot create database file: " +
                                         path_);
            }
        }
    }

    page_count_ = filePageCount(path_);
    file_.open(path_, std::ios::in | std::ios::out | std::ios::binary);
    if (!file_) {
        throw std::runtime_error("cannot open database file: " + path_);
    }
}

FilePageStore::~FilePageStore() {
    if (file_) {
        file_.flush();
    }
}

void FilePageStore::readPage(PageId page_id, PageBuffer& page) const {
    std::lock_guard<std::mutex> lock(mutex_);
    page.fill(0);
    if (page_id >= page_count_) {
        return;
    }
    file_.clear();
    const auto offset = static_cast<std::streamoff>(page_id) *
                        static_cast<std::streamoff>(kPageSize);
    file_.seekg(offset, std::ios::beg);
    if (!file_) {
        throw std::runtime_error("cannot seek database file for read");
    }
    file_.read(reinterpret_cast<char*>(page.data()),
               static_cast<std::streamsize>(kPageSize));
    const std::streamsize got = file_.gcount();
    if (got < 0 || got > static_cast<std::streamsize>(kPageSize)) {
        throw std::runtime_error("invalid database read size");
    }
    if (got != static_cast<std::streamsize>(kPageSize)) {
        throw std::runtime_error("short read from database file");
    }
}

void FilePageStore::writePage(PageId page_id, const PageBuffer& page) {
    std::lock_guard<std::mutex> lock(mutex_);
    file_.clear();
    const auto offset = static_cast<std::streamoff>(page_id) *
                        static_cast<std::streamoff>(kPageSize);
    file_.seekp(offset, std::ios::beg);
    if (!file_) {
        throw std::runtime_error("cannot seek database file for write");
    }
    file_.write(reinterpret_cast<const char*>(page.data()),
                static_cast<std::streamsize>(kPageSize));
    if (!file_) {
        throw std::runtime_error("cannot write database page");
    }
    if (page_id >= page_count_) {
        if (page_id == std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("database page id overflow");
        }
        page_count_ = page_id + 1U;
    }
}

std::uint32_t FilePageStore::pageCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return page_count_;
}

void FilePageStore::sync() {
    std::lock_guard<std::mutex> lock(mutex_);
    file_.flush();
    if (!file_) {
        throw std::runtime_error("cannot flush database file");
    }
}

}  // namespace btree
