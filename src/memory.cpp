#include "smmuv3/verifier.h"

#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <utility>

namespace smmuv3 {
namespace {

constexpr u64 kPageSize = 4096U;

using Page = std::array<u8, kPageSize>;

[[nodiscard]] bool range_fits(u64 address, u64 size) noexcept {
    if (size == 0U) {
        return true;
    }
    return address <= (std::numeric_limits<u64>::max() - (size - 1U));
}

}  // namespace

struct SparseMemory::Impl {
    std::map<u64, Page> pages;
};

SparseMemory::SparseMemory() : impl_(std::make_unique<Impl>()) {}

SparseMemory::SparseMemory(u64 base, u64 size)
    : impl_(std::make_unique<Impl>()) {
    static_cast<void>(map(base, size));
}

SparseMemory::~SparseMemory() = default;

SparseMemory::SparseMemory(SparseMemory&&) noexcept = default;

SparseMemory& SparseMemory::operator=(SparseMemory&&) noexcept = default;

bool SparseMemory::map(u64 base, u64 size) {
    if (!range_fits(base, size)) {
        return false;
    }
    const u64 first_page = base & ~(kPageSize - 1U);
    const u64 end = base + size;
    for (u64 page = first_page; page < end; page += kPageSize) {
        impl_->pages.try_emplace(page);
        if (page > (std::numeric_limits<u64>::max() - kPageSize)) {
            break;
        }
    }
    return true;
}

bool SparseMemory::write(u64 address, const void* source, std::size_t size) {
    if (source == nullptr || !range_fits(address, static_cast<u64>(size))) {
        return false;
    }
    if (size == 0U) {
        return true;
    }

    const auto* bytes = static_cast<const u8*>(source);
    std::size_t remaining = size;
    u64 cursor = address;
    while (remaining != 0U) {
        const u64 page_base = cursor & ~(kPageSize - 1U);
        const u64 offset = cursor - page_base;
        const std::size_t available =
            static_cast<std::size_t>(kPageSize - offset);
        const std::size_t chunk = (remaining < available) ? remaining : available;

        auto iterator = impl_->pages.find(page_base);
        if (iterator == impl_->pages.end()) {
            return false;
        }
        std::memcpy(iterator->second.data() + static_cast<std::size_t>(offset),
                    bytes, chunk);
        bytes += chunk;
        remaining -= chunk;
        cursor += static_cast<u64>(chunk);
    }
    return true;
}

bool SparseMemory::fill(u64 address, u64 size, u8 value) {
    if (!range_fits(address, size)) {
        return false;
    }
    u64 remaining = size;
    u64 cursor = address;
    while (remaining != 0U) {
        const u64 page_base = cursor & ~(kPageSize - 1U);
        const u64 offset = cursor - page_base;
        const u64 available = kPageSize - offset;
        const u64 chunk = (remaining < available) ? remaining : available;

        auto iterator = impl_->pages.find(page_base);
        if (iterator == impl_->pages.end()) {
            return false;
        }
        std::memset(iterator->second.data() + static_cast<std::size_t>(offset),
                    static_cast<int>(value), static_cast<std::size_t>(chunk));
        remaining -= chunk;
        cursor += chunk;
    }
    return true;
}

bool SparseMemory::is_mapped(u64 address, std::size_t size) const {
    if (!range_fits(address, static_cast<u64>(size))) {
        return false;
    }
    if (size == 0U) {
        return true;
    }
    std::size_t remaining = size;
    u64 cursor = address;
    while (remaining != 0U) {
        const u64 page_base = cursor & ~(kPageSize - 1U);
        const std::size_t offset =
            static_cast<std::size_t>(cursor - page_base);
        const std::size_t available =
            static_cast<std::size_t>(kPageSize) - offset;
        if (impl_->pages.find(page_base) == impl_->pages.end()) {
            return false;
        }
        const std::size_t chunk = (remaining < available) ? remaining : available;
        remaining -= chunk;
        cursor += static_cast<u64>(chunk);
    }
    return true;
}

bool SparseMemory::read(u64 address, void* destination,
                        std::size_t size) const {
    if (destination == nullptr || !range_fits(address, static_cast<u64>(size))) {
        return false;
    }
    if (size == 0U) {
        return true;
    }

    auto* bytes = static_cast<u8*>(destination);
    std::size_t remaining = size;
    u64 cursor = address;
    while (remaining != 0U) {
        const u64 page_base = cursor & ~(kPageSize - 1U);
        const u64 offset = cursor - page_base;
        const std::size_t available =
            static_cast<std::size_t>(kPageSize - offset);
        const std::size_t chunk = (remaining < available) ? remaining : available;

        auto iterator = impl_->pages.find(page_base);
        if (iterator == impl_->pages.end()) {
            return false;
        }
        std::memcpy(bytes,
                    iterator->second.data() + static_cast<std::size_t>(offset),
                    chunk);
        bytes += chunk;
        remaining -= chunk;
        cursor += static_cast<u64>(chunk);
    }
    return true;
}

}  // namespace smmuv3
