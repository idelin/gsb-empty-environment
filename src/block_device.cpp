#include "jbd2/journal.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace jbd2 {

MemoryBlockDevice::MemoryBlockDevice(std::uint64_t block_count,
                                     std::uint32_t block_size,
                                     std::uint8_t fill)
    : block_size_(block_size),
      block_count_(block_count),
      storage_() {
  if (block_size_ == 0u) {
    throw std::invalid_argument("block size must be nonzero");
  }
  if (block_count_ == 0u) {
    throw std::invalid_argument("block count must be nonzero");
  }
  const std::uint64_t bytes =
      block_count_ * static_cast<std::uint64_t>(block_size_);
  if (bytes > static_cast<std::uint64_t>(
                  std::numeric_limits<std::size_t>::max())) {
    throw std::length_error("memory block device is too large");
  }
  storage_.assign(static_cast<std::size_t>(bytes), fill);
}

std::uint32_t MemoryBlockDevice::block_size() const noexcept {
  return block_size_;
}

std::uint64_t MemoryBlockDevice::block_count() const noexcept {
  return block_count_;
}

bool MemoryBlockDevice::read_block(std::uint64_t block, std::uint8_t* out) {
  if (block >= block_count_ || out == nullptr) {
    return false;
  }
  const std::size_t offset =
      static_cast<std::size_t>(block) * static_cast<std::size_t>(block_size_);
  std::copy_n(storage_.begin() + static_cast<std::ptrdiff_t>(offset),
              static_cast<std::ptrdiff_t>(block_size_), out);
  return true;
}

bool MemoryBlockDevice::write_block(std::uint64_t block,
                                    const std::uint8_t* in) {
  if (block >= block_count_ || in == nullptr) {
    return false;
  }
  const std::size_t offset =
      static_cast<std::size_t>(block) * static_cast<std::size_t>(block_size_);
  std::copy_n(in, static_cast<std::ptrdiff_t>(block_size_),
              storage_.begin() + static_cast<std::ptrdiff_t>(offset));
  return true;
}

bool MemoryBlockDevice::flush() {
  return true;
}

std::vector<std::uint8_t> MemoryBlockDevice::snapshot() const {
  return storage_;
}

bool MemoryBlockDevice::restore(const std::vector<std::uint8_t>& image) {
  if (image.size() != storage_.size()) {
    return false;
  }
  storage_ = image;
  return true;
}

std::vector<std::uint8_t> MemoryBlockDevice::block(std::uint64_t block) const {
  if (block >= block_count_) {
    return {};
  }
  const std::size_t offset =
      static_cast<std::size_t>(block) * static_cast<std::size_t>(block_size_);
  return std::vector<std::uint8_t>(
      storage_.begin() + static_cast<std::ptrdiff_t>(offset),
      storage_.begin() +
          static_cast<std::ptrdiff_t>(offset + block_size_));
}

bool MemoryBlockDevice::set_block(
    std::uint64_t block, const std::vector<std::uint8_t>& contents) {
  if (block >= block_count_ || contents.size() != block_size_) {
    return false;
  }
  return write_block(block, contents.data());
}

bool MemoryBlockDevice::poke(std::uint64_t block, std::size_t offset,
                             const void* data, std::size_t length) {
  if (block >= block_count_ || data == nullptr ||
      offset > block_size_ || length > block_size_ - offset) {
    return false;
  }
  const std::size_t base =
      static_cast<std::size_t>(block) * static_cast<std::size_t>(block_size_);
  const auto* source = static_cast<const std::uint8_t*>(data);
  std::copy_n(source, static_cast<std::ptrdiff_t>(length),
              storage_.begin() + static_cast<std::ptrdiff_t>(base + offset));
  return true;
}

}  // namespace jbd2
