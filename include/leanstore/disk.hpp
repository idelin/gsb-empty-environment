#pragma once

#include "leanstore/types.hpp"

#include <array>
#include <cstring>
#include <mutex>
#include <vector>

namespace leanstore {

// In-memory replacement for a storage device. Pid 0 is reserved as an invalid
// sentinel; allocated page ids start at one.
class SimulatedDisk {
  mutable std::mutex mutex_;
  std::vector<std::array<std::byte, kPageSize>> pages_;
  mutable std::uint64_t read_count_ = 0;
  std::uint64_t write_count_ = 0;

public:
  SimulatedDisk() { pages_.emplace_back(); }

  PageId allocatePage() {
    std::lock_guard<std::mutex> guard(mutex_);
    pages_.emplace_back();
    return static_cast<PageId>(pages_.size() - 1);
  }

  bool read(PageId pid, void* destination, std::size_t size) const {
    std::lock_guard<std::mutex> guard(mutex_);
    if (pid == kInvalidPageId || pid >= pages_.size() || size > kPageSize) {
      return false;
    }
    std::memcpy(destination, pages_[static_cast<std::size_t>(pid)].data(), size);
    ++read_count_;
    return true;
  }

  bool write(PageId pid, const void* source, std::size_t size) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (pid == kInvalidPageId || pid >= pages_.size() || size > kPageSize) {
      return false;
    }
    std::memcpy(pages_[static_cast<std::size_t>(pid)].data(), source, size);
    ++write_count_;
    return true;
  }

  bool readPage(PageId pid, std::array<std::byte, kPageSize>& image) const {
    return read(pid, image.data(), image.size());
  }

  std::uint64_t readCount() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return read_count_;
  }

  std::uint64_t writeCount() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return write_count_;
  }

  std::size_t pageCount() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return pages_.size();
  }
};

}  // namespace leanstore
