#include "exfat/bitmap.hpp"

#include <algorithm>

namespace exfat {

AllocationBitmap::AllocationBitmap(std::uint32_t cluster_count)
    : cluster_count_(cluster_count), allocated_count_(0u) {
    const std::uint64_t byte_count =
        (static_cast<std::uint64_t>(cluster_count_) + 7u) / 8u;
    bits_.assign(static_cast<std::size_t>(byte_count), 0u);
    seal_padding();
}

Result<AllocationBitmap> AllocationBitmap::from_bytes(
    std::uint32_t cluster_count,
    const std::vector<std::uint8_t>& bytes) {
    AllocationBitmap bitmap(cluster_count);
    const std::size_t required = bitmap.bits_.size();
    if (bytes.size() < required) {
        return Error::InvalidArgument;
    }
    for (std::size_t i = 0; i < required; ++i) {
        bitmap.bits_[i] = bytes[i];
    }
    bitmap.seal_padding();
    bitmap.allocated_count_ = 0u;
    const std::size_t valid =
        static_cast<std::size_t>(bitmap.cluster_count_);
    for (std::size_t i = 0; i < valid; ++i) {
        if (bitmap.get_bit(i)) {
            ++bitmap.allocated_count_;
        }
    }
    return bitmap;
}

bool AllocationBitmap::valid_cluster(std::uint32_t cluster) const noexcept {
    return cluster >= kFirstCluster &&
           static_cast<std::uint64_t>(cluster) <=
               static_cast<std::uint64_t>(cluster_count_) +
                   static_cast<std::uint64_t>(kFirstCluster) - 1u;
}

std::size_t AllocationBitmap::bit_index(std::uint32_t cluster) const noexcept {
    return static_cast<std::size_t>(cluster - kFirstCluster);
}

bool AllocationBitmap::get_bit(std::size_t index) const noexcept {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(1u << (index & 7u));
    return (bits_[index >> 3u] & mask) != 0u;
}

void AllocationBitmap::set_bit(std::size_t index) noexcept {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(1u << (index & 7u));
    bits_[index >> 3u] = static_cast<std::uint8_t>(bits_[index >> 3u] | mask);
}

void AllocationBitmap::clear_bit(std::size_t index) noexcept {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(~(1u << (index & 7u)));
    bits_[index >> 3u] = static_cast<std::uint8_t>(bits_[index >> 3u] & mask);
}

void AllocationBitmap::seal_padding() noexcept {
    if (bits_.empty()) {
        return;
    }
    const std::size_t total_bits = bits_.size() * 8u;
    const std::size_t valid = static_cast<std::size_t>(cluster_count_);
    for (std::size_t i = valid; i < total_bits; ++i) {
        set_bit(i);
    }
}

bool AllocationBitmap::is_allocated(std::uint32_t cluster) const noexcept {
    if (!valid_cluster(cluster)) {
        return false;
    }
    return get_bit(bit_index(cluster));
}

bool AllocationBitmap::is_free(std::uint32_t cluster) const noexcept {
    return valid_cluster(cluster) && !is_allocated(cluster);
}

bool AllocationBitmap::is_range_free(std::uint32_t first,
                                     std::uint32_t count) const noexcept {
    if (count == 0u) {
        return true;
    }
    if (!valid_cluster(first)) {
        return false;
    }
    const std::uint64_t end =
        static_cast<std::uint64_t>(first) +
        static_cast<std::uint64_t>(count) - 1u;
    if (end > static_cast<std::uint64_t>(last_cluster())) {
        return false;
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (is_allocated(first + i)) {
            return false;
        }
    }
    return true;
}

Result<ClusterRun> AllocationBitmap::find_free_run(std::uint32_t count,
                                                   std::uint32_t hint) const {
    if (count == 0u || count > cluster_count_) {
        return Error::OutOfSpace;
    }
    const std::uint32_t last = last_cluster();
    if (hint < kFirstCluster || hint > last) {
        hint = kFirstCluster;
    }

    // First fit at/after the hint, then candidate starts before the hint.
    // A wrapped candidate may legitimately extend beyond the hint boundary.
    for (std::uint32_t pass = 0u; pass < 2u; ++pass) {
        std::uint32_t start = hint;
        std::uint32_t limit = last;
        if (pass == 1u) {
            if (hint == kFirstCluster) {
                break;
            }
            start = kFirstCluster;
            limit = static_cast<std::uint32_t>(hint - 1u);
        }
        for (std::uint64_t candidate = static_cast<std::uint64_t>(start);
             candidate <= static_cast<std::uint64_t>(limit); ++candidate) {
            const std::uint64_t end =
                candidate + static_cast<std::uint64_t>(count) - 1u;
            if (end > static_cast<std::uint64_t>(last)) {
                break;
            }
            bool free = true;
            for (std::uint32_t offset = 0u; offset < count; ++offset) {
                const std::uint32_t cluster = static_cast<std::uint32_t>(
                    candidate + static_cast<std::uint64_t>(offset));
                if (is_allocated(cluster)) {
                    free = false;
                    break;
                }
            }
            if (free) {
                return ClusterRun{static_cast<std::uint32_t>(candidate), count};
            }
        }
    }
    return Error::OutOfSpace;
}

Error AllocationBitmap::allocate_at(std::uint32_t first,
                                    std::uint32_t count) {
    if (count == 0u) {
        return Error::None;
    }
    if (!is_range_free(first, count)) {
        return Error::OutOfSpace;
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
        set_bit(bit_index(first + i));
    }
    allocated_count_ += count;
    return Error::None;
}

Error AllocationBitmap::allocate_run(std::uint32_t count,
                                     std::uint32_t hint,
                                     ClusterRun* out) {
    if (out == nullptr) {
        return Error::InvalidArgument;
    }
    Result<ClusterRun> found = find_free_run(count, hint);
    if (!found) {
        return found.error();
    }
    const ClusterRun run = found.value();
    const Error error = allocate_at(run.first, run.count);
    if (error != Error::None) {
        return error;
    }
    *out = run;
    return Error::None;
}

Error AllocationBitmap::free_at(std::uint32_t first, std::uint32_t count) {
    if (count == 0u) {
        return Error::None;
    }
    if (!valid_cluster(first)) {
        return Error::InvalidArgument;
    }
    const std::uint64_t end =
        static_cast<std::uint64_t>(first) +
        static_cast<std::uint64_t>(count) - 1u;
    if (end > static_cast<std::uint64_t>(last_cluster())) {
        return Error::InvalidArgument;
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (!is_allocated(first + i)) {
            return Error::BitmapCorrupt;
        }
    }
    for (std::uint32_t i = 0u; i < count; ++i) {
        clear_bit(bit_index(first + i));
    }
    allocated_count_ -= count;
    return Error::None;
}

std::vector<std::uint8_t> AllocationBitmap::to_bytes() const {
    std::vector<std::uint8_t> copy = bits_;
    return copy;
}

} // namespace exfat
