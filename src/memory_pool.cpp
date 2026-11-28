#include "vagg/memory_pool.h"

#include <cstdlib>
#include <sstream>

namespace vagg {

namespace {

std::string makeLimitMessage(size_t requested, size_t limit, size_t used) {
  std::ostringstream os;
  os << "MemoryPool hard limit exceeded: requested " << requested << " bytes, used "
     << used << " of " << limit << " bytes";
  return os.str();
}

}  // namespace

MemoryLimitExceeded::MemoryLimitExceeded(size_t requested, size_t limit, size_t used)
    : std::runtime_error(makeLimitMessage(requested, limit, used)),
      requested_(requested),
      limit_(limit),
      used_(used) {}

MemoryPool::MemoryPool(size_t hard_limit_bytes) : limit_(hard_limit_bytes) {}

void* MemoryPool::allocate(size_t bytes, size_t alignment) {
  if (bytes == 0) {
    return nullptr;
  }
  if (!canAllocate(bytes)) {
    throw MemoryLimitExceeded(bytes, limit_, used_);
  }
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    throw std::invalid_argument("MemoryPool alignment must be a non-zero power of two");
  }

  void* ptr = nullptr;
  if (alignment <= alignof(std::max_align_t)) {
    ptr = std::malloc(bytes);
    if (ptr == nullptr) {
      throw std::bad_alloc();
    }
  } else {
    ptr = ::operator new(bytes, std::align_val_t(alignment));
  }

  used_ += bytes;
  if (used_ > peak_) {
    peak_ = used_;
  }
  return ptr;
}

void MemoryPool::deallocate(void* ptr, size_t bytes, size_t alignment) noexcept {
  if (ptr == nullptr || bytes == 0) {
    return;
  }
  if (bytes <= used_) {
    used_ -= bytes;
  } else {
    used_ = 0;
  }
  if (alignment <= alignof(std::max_align_t)) {
    std::free(ptr);
  } else {
    ::operator delete(ptr, std::align_val_t(alignment));
  }
}

}  // namespace vagg
