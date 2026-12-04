#ifndef PTAN_SPARSE_BITVECTOR_H
#define PTAN_SPARSE_BITVECTOR_H

#include <cstdint>
#include <map>
#include <vector>

namespace ptan {

// Sparse bitmap backed by a sorted map of word-index -> 64-bit word.
// Only words that contain at least one set bit occupy storage, so a
// points-to set that touches a few scattered object ids stays small.
// Iteration visits set bits in ascending id order, which makes the
// analysis deterministic and the differential oracle comparison exact.
class SparseBitVector {
public:
  static constexpr uint32_t kWordBits = 64U;

  SparseBitVector() = default;

  // Sets `bit`. Returns true iff the bit was not already set.
  bool set(uint32_t bit) {
    const uint32_t word_index = bit >> 6;
    const uint64_t mask = uint64_t{1} << (bit & 63U);
    auto it = words_.find(word_index);
    if (it == words_.end()) {
      words_.emplace(word_index, mask);
      return true;
    }
    if ((it->second & mask) != 0U) {
      return false;
    }
    it->second |= mask;
    return true;
  }

  // Clears `bit`. Returns true iff it was set.
  bool reset(uint32_t bit) {
    const uint32_t word_index = bit >> 6;
    const uint64_t mask = uint64_t{1} << (bit & 63U);
    auto it = words_.find(word_index);
    if (it == words_.end() || (it->second & mask) == 0U) {
      return false;
    }
    it->second &= ~mask;
    if (it->second == 0U) {
      words_.erase(it);
    }
    return true;
  }

  bool test(uint32_t bit) const {
    const uint32_t word_index = bit >> 6;
    const uint64_t mask = uint64_t{1} << (bit & 63U);
    auto it = words_.find(word_index);
    return it != words_.end() && (it->second & mask) != 0U;
  }

  bool empty() const { return words_.empty(); }

  // Number of set bits.
  std::size_t count() const {
    std::size_t total = 0;
    for (const auto &entry : words_) {
      total += static_cast<std::size_t>(__builtin_popcountll(entry.second));
    }
    return total;
  }

  // Replaces this set with `this | other`. Returns true iff new bits
  // were added.
  bool unionWith(const SparseBitVector &other) {
    bool changed = false;
    for (const auto &entry : other.words_) {
      const uint32_t word_index = entry.first;
      const uint64_t incoming = entry.second;
      auto it = words_.find(word_index);
      if (it == words_.end()) {
        words_.emplace(word_index, incoming);
        changed = true;
      } else {
        const uint64_t merged = it->second | incoming;
        if (merged != it->second) {
          it->second = merged;
          changed = true;
        }
      }
    }
    return changed;
  }

  // True iff the two sets share at least one bit.
  bool intersects(const SparseBitVector &other) const {
    const SparseBitVector *smaller = this;
    const SparseBitVector *larger = &other;
    if (words_.size() > other.words_.size()) {
      smaller = &other;
      larger = this;
    }
    for (const auto &entry : smaller->words_) {
      auto it = larger->words_.find(entry.first);
      if (it != larger->words_.end() && (it->second & entry.second) != 0U) {
        return true;
      }
    }
    return false;
  }

  bool equals(const SparseBitVector &other) const {
    return words_ == other.words_;
  }

  void clear() { words_.clear(); }

  // Invokes `visitor(uint32_t bit)` for every set bit in ascending order.
  template <typename Visitor>
  void forEachSetBit(Visitor &&visitor) const {
    for (const auto &entry : words_) {
      const uint32_t base = entry.first << 6;
      uint64_t word = entry.second;
      while (word != 0U) {
        const int offset = __builtin_ctzll(word);
        const uint32_t bit = base + static_cast<uint32_t>(offset);
        visitor(bit);
        word &= word - 1U;
      }
    }
  }

  std::vector<uint32_t> toVector() const {
    std::vector<uint32_t> result;
    result.reserve(count());
    forEachSetBit([&result](uint32_t bit) { result.push_back(bit); });
    return result;
  }

private:
  std::map<uint32_t, uint64_t> words_;
};

} // namespace ptan

#endif // PTAN_SPARSE_BITVECTOR_H
