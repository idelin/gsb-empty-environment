#ifndef SURF_BIT_VECTOR_HPP
#define SURF_BIT_VECTOR_HPP

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace surf {

// A compact bit vector with O(1) rank and O(log n) select queries.
//
// rank1(pos) returns the number of one bits in [0, pos).  rank0(pos) is the
// number of zero bits in [0, pos).  select1(rank) / select0(rank) return the
// position of the rank-th (zero based) one / zero bit.
class BitVector {
 public:
  static constexpr std::uint64_t kNoPosition = ~static_cast<std::uint64_t>(0);

  BitVector() = default;
  explicit BitVector(std::uint64_t size) { reset(size); }

  void reset(std::uint64_t size) {
    size_ = size;
    const std::uint64_t word_count = (size + 63U) / 64U;
    words_.assign(static_cast<std::size_t>(word_count), 0U);
    rank_prefix_.assign(static_cast<std::size_t>(word_count) + 1U, 0U);
    built_ = false;
  }

  void resize(std::uint64_t size, bool value = false) {
    if (size > size_) {
      const std::uint64_t new_words = (size + 63U) / 64U;
      words_.resize(static_cast<std::size_t>(new_words), 0U);
      if (value && size > size_) {
        for (std::uint64_t pos = size_; pos < size; ++pos) {
          setUnchecked(pos, true);
        }
      }
    }
    size_ = size;
    const std::uint64_t word_count = (size + 63U) / 64U;
    words_.resize(static_cast<std::size_t>(word_count), 0U);
    rank_prefix_.assign(static_cast<std::size_t>(word_count) + 1U, 0U);
    built_ = false;
  }

  std::uint64_t size() const { return size_; }

  void set(std::uint64_t pos, bool value = true) {
    if (pos >= size_) {
      throw std::out_of_range("BitVector::set position out of range");
    }
    setUnchecked(pos, value);
    built_ = false;
  }

  bool get(std::uint64_t pos) const {
    if (pos >= size_) {
      throw std::out_of_range("BitVector::get position out of range");
    }
    const std::uint64_t word = pos / 64U;
    const std::uint64_t bit = pos % 64U;
    return ((words_[static_cast<std::size_t>(word)] >> bit) & 1U) != 0U;
  }

  bool operator[](std::uint64_t pos) const { return get(pos); }

  void push_back(bool value) {
    const std::uint64_t new_size = size_ + 1U;
    if ((new_size + 63U) / 64U > words_.size()) {
      words_.push_back(0U);
      rank_prefix_.resize(words_.size() + 1U, 0U);
    }
    size_ = new_size;
    if (value) {
      setUnchecked(size_ - 1U, true);
    }
    built_ = false;
  }

  void build() { buildRanks(); }

  void buildRanks() const {
    rank_prefix_.assign(words_.size() + 1U, 0U);
    std::uint64_t running = 0U;
    for (std::size_t i = 0; i < words_.size(); ++i) {
      rank_prefix_[i] = static_cast<std::uint32_t>(running);
      running += popcount(words_[i]);
    }
    rank_prefix_[words_.size()] = static_cast<std::uint32_t>(running);
    built_ = true;
  }

  std::uint64_t count1s() const {
    ensureBuilt();
    return rank_prefix_.back();
  }

  std::uint64_t rank1(std::uint64_t pos) const {
    ensureBuilt();
    if (pos > size_) {
      pos = size_;
    }
    if (pos == 0U) {
      return 0U;
    }
    const std::uint64_t word = pos / 64U;
    const std::uint64_t bit = pos % 64U;
    std::uint64_t result = rank_prefix_[static_cast<std::size_t>(word)];
    if (bit != 0U) {
      const std::uint64_t mask =
          (static_cast<std::uint64_t>(1U) << bit) - static_cast<std::uint64_t>(1U);
      result += popcount(
          words_[static_cast<std::size_t>(word)] & mask);
    }
    return result;
  }

  std::uint64_t rank0(std::uint64_t pos) const {
    if (pos > size_) {
      pos = size_;
    }
    return pos - rank1(pos);
  }

  std::uint64_t select1(std::uint64_t rank) const {
    ensureBuilt();
    if (rank >= count1s()) {
      return kNoPosition;
    }
    const std::uint64_t target = rank + 1U;
    const auto it = std::lower_bound(
        rank_prefix_.begin() + 1, rank_prefix_.end(),
        static_cast<std::uint32_t>(target));
    const std::uint64_t word =
        static_cast<std::uint64_t>(it - rank_prefix_.begin()) - 1U;
    const std::uint64_t remaining = rank - rank_prefix_[static_cast<std::size_t>(word)];
    const std::uint64_t selected =
        selectInWord(words_[static_cast<std::size_t>(word)], remaining);
    return word * 64U + selected;
  }

  std::uint64_t select0(std::uint64_t rank) const {
    ensureBuilt();
    if (rank >= rank0(size_)) {
      return kNoPosition;
    }
    // Find the first word whose zero-prefix count (including its own zeros)
    // is greater than rank.
    std::uint64_t low = 0U;
    std::uint64_t high = words_.size();
    while (low < high) {
      const std::uint64_t mid = low + (high - low) / 2U;
      const std::uint64_t zeros =
          (mid + 1U) * 64U - rank_prefix_[static_cast<std::size_t>(mid + 1U)];
      if (zeros <= rank) {
        low = mid + 1U;
      } else {
        high = mid;
      }
    }
    const std::uint64_t word = low;
    const std::uint64_t zeros_before =
        word * 64U - rank_prefix_[static_cast<std::size_t>(word)];
    const std::uint64_t remaining = rank - zeros_before;
    const std::uint64_t selected =
        selectInWord(~words_[static_cast<std::size_t>(word)], remaining);
    return word * 64U + selected;
  }

  const std::vector<std::uint64_t>& words() const { return words_; }

 private:
  static std::uint64_t popcount(std::uint64_t value) {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<std::uint64_t>(__builtin_popcountll(value));
#else
    std::uint64_t count = 0U;
    while (value != 0U) {
      value &= value - 1U;
      ++count;
    }
    return count;
#endif
  }

  static std::uint64_t selectInWord(std::uint64_t word, std::uint64_t rank) {
#if defined(__GNUC__) || defined(__clang__)
    while (rank != 0U) {
      word &= word - 1U;
      --rank;
    }
    return static_cast<std::uint64_t>(__builtin_ctzll(word));
#else
    for (std::uint64_t bit = 0U; bit < 64U; ++bit) {
      if ((word & (static_cast<std::uint64_t>(1U) << bit)) != 0U) {
        if (rank == 0U) {
          return bit;
        }
        --rank;
      }
    }
    return 0U;
#endif
  }

  void setUnchecked(std::uint64_t pos, bool value) {
    const std::uint64_t word = pos / 64U;
    const std::uint64_t bit = pos % 64U;
    const std::uint64_t mask = static_cast<std::uint64_t>(1U) << bit;
    std::uint64_t& target = words_[static_cast<std::size_t>(word)];
    if (value) {
      target |= mask;
    } else {
      target &= ~mask;
    }
  }

  void ensureBuilt() const {
    if (!built_) {
      buildRanks();
    }
  }

  std::vector<std::uint64_t> words_;
  mutable std::vector<std::uint32_t> rank_prefix_;
  std::uint64_t size_ = 0U;
  mutable bool built_ = false;
};

}  // namespace surf

#endif  // SURF_BIT_VECTOR_HPP
