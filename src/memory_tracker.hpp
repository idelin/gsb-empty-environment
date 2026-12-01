#pragma once

#include <cstddef>
#include "extsort/record.hpp"

namespace extsort::detail {

// Fixed bookkeeping charged for every occupied run/merge frame on top of
// the raw key/value payload (Record object plus allocator metadata).
inline constexpr std::size_t kFrameOverhead = 64;

inline std::size_t record_footprint(const Record& r) noexcept {
    return r.key.size() + r.value.size() + kFrameOverhead;
}

// Tracks engine-owned memory so the sorter can enforce the hard budget and
// report the observed high-water mark.
class MemoryTracker {
public:
    void note_alloc(std::size_t bytes) noexcept {
        current_ += bytes;
        if (current_ > peak_) peak_ = current_;
    }

    void note_free(std::size_t bytes) noexcept {
        current_ -= (bytes <= current_ ? bytes : current_);
    }

    // I/O page buffers are opened and closed in groups during a merge pass.
    // These helpers keep their full capacity in the same accounting pool as
    // the record frames so one hard budget covers both.
    void retain_pages(std::size_t bytes) noexcept { note_alloc(bytes); }
    void release_pages(std::size_t bytes) noexcept { note_free(bytes); }

    std::size_t current() const noexcept { return current_; }
    std::size_t peak() const noexcept { return peak_; }

private:
    std::size_t current_ = 0;
    std::size_t peak_ = 0;
};

} // namespace extsort::detail
