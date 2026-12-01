#pragma once

#include <cstddef>
#include <utility>
#include <vector>

namespace extsort::detail {

// K-way selection tree used both for replacement selection and for merge
// passes. It is implemented as a tournament tree over a complete binary
// heap (the array-based sibling of a Knuth loser tree): every internal node
// records the slot that wins its subtree, so the root always holds the
// overall minimum. A leaf update replays the root path in O(log K), exactly
// like a loser-tree adjust, giving the same external-sorting complexity and
// I/O behavior as a pointer-based loser tree while keeping the indexing
// arithmetic trivially verifiable.
//
// Slots are numbered [0, n). The comparator reports a slot as infinite when
// it currently holds no usable record (a frozen replacement-selection
// entry or an exhausted merge run); infinite slots always lose.
//
// Cmp must provide:
//   bool less(std::size_t a, std::size_t b)  // total order on real slots
//   bool is_inf(std::size_t slot)
template <class Cmp>
class LoserTree {
public:
    LoserTree(std::size_t n, Cmp cmp)
        : n_(n), cmp_(std::move(cmp)) {
        capacity_ = 1;
        while (capacity_ < n_) capacity_ <<= 1;
        nodes_.assign(2 * capacity_, n_);
        for (std::size_t i = 0; i < n_; ++i) nodes_[capacity_ + i] = i;
        for (std::size_t p = capacity_ - 1; p >= 1; --p) {
            nodes_[p] = select(nodes_[2 * p], nodes_[2 * p + 1]);
            if (p == 1) break;
        }
    }

    // Replays every leaf; call after several slots change status at once
    // (e.g. when frozen replacement-selection entries thaw for a new run).
    void rebuild() {
        for (std::size_t i = 0; i < capacity_; ++i)
            nodes_[capacity_ + i] = i < n_ ? i : n_;
        for (std::size_t p = capacity_ - 1; p >= 1; --p) {
            nodes_[p] = select(nodes_[2 * p], nodes_[2 * p + 1]);
            if (p == 1) break;
        }
    }

    // Replays the root path after slot `q`'s record or infinity status
    // changed.
    void adjust(std::size_t q) {
        std::size_t p = capacity_ + q;
        nodes_[p] = cmp_.is_inf(q) ? n_ : q;
        for (p /= 2; p >= 1; p /= 2) {
            nodes_[p] = select(nodes_[2 * p], nodes_[2 * p + 1]);
            if (p == 1) break;
        }
    }

    std::size_t winner() const noexcept { return nodes_[1]; }
    std::size_t inf_slot() const noexcept { return n_; }

private:
    // Returns the slot with the smaller key; any infinite slot loses.
    std::size_t select(std::size_t a, std::size_t b) const {
        // The sentinel n_ must be short-circuited before touching the
        // comparator, whose is_inf only indexes real slots [0, n).
        const bool a_inf = (a == n_) ? true : cmp_.is_inf(a);
        const bool b_inf = (b == n_) ? true : cmp_.is_inf(b);
        if (a_inf) return b_inf ? n_ : b;
        if (b_inf) return a;
        return cmp_.less(a, b) ? a : b;
    }

    std::size_t n_;
    std::size_t capacity_;
    Cmp cmp_;
    std::vector<std::size_t> nodes_;
};

} // namespace extsort::detail
