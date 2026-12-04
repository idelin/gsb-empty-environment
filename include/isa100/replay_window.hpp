#pragma once

#include "isa100/types.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <set>
#include <utility>

namespace isa100 {

// Sliding-window anti-replay tracker for one peer contract, keyed by the
// monotonic ASN (data link) or transport time counter. The bitmap covers the
// most recent `width` sequence numbers around the high-water mark.
class ReplayWindow {
public:
    enum class Decision { Accept, Duplicate, TooOld };

    explicit ReplayWindow(std::size_t width = 64)
        : width_(width == 0 ? 64 : (width > 64 ? 64 : width)) {}

    // Inspect a sequence number without mutating state.
    Decision check(std::uint64_t sequence) const;

    // Commit a sequence number previously reported as Accept.
    void commit(std::uint64_t sequence);

    // Check and commit in one step; returns false for replay / outside window.
    bool accept(std::uint64_t sequence);

    void reset(std::uint64_t base_sequence = 0);

    std::uint64_t high_water() const noexcept { return base_; }
    std::size_t width() const noexcept { return width_; }
    bool initialized() const noexcept { return initialized_; }

private:
    std::uint64_t mask() const noexcept {
        return width_ == 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << width_) - 1);
    }

    std::size_t width_;
    std::uint64_t bitmap_ = 0; // bit (base - seq) is set when accepted
    std::uint64_t base_ = 0;   // highest accepted sequence number
    bool initialized_ = false;
};

// Bounded cache of exact 13-byte nonce values already consumed by a peer.
// Catches nonce reuse even when the ASN window semantics differ (e.g. cross
// layer counter spaces or sender nonce misuse).
class NonceCache {
public:
    using Nonce = std::array<Byte, kNonceBytes>;

    explicit NonceCache(std::size_t capacity = 512)
        : capacity_(capacity == 0 ? 1 : capacity) {}

    bool seen(const Nonce& nonce) const;
    bool insert(const Nonce& nonce); // returns false when already present
    void clear();
    std::size_t size() const noexcept { return seen_.size(); }
    std::size_t capacity() const noexcept { return capacity_; }

private:
    std::size_t capacity_;
    std::set<Nonce> seen_;
    std::deque<Nonce> order_;
};

} // namespace isa100
