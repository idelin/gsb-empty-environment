#ifndef B6700_ARBITER_MEMORY_HPP
#define B6700_ARBITER_MEMORY_HPP

#include "word.hpp"

#include <vector>

namespace b6700 {

// Flat array of tagged 48-bit words. The tag plane lives next to (but never
// inside) the 48 data bits, mirroring the hardware's separate tag storage.
// All policy decisions live in TagArbiter; this class only provides storage
// and the two mutation channels (full tagged install vs data-bit write).
class TaggedMemory {
public:
  explicit TaggedMemory(uint32_t words = 1u << 16) : words_(words) {}

  uint32_t size() const noexcept { return static_cast<uint32_t>(words_.size()); }

  bool inBounds(uint32_t address) const noexcept {
    return address < words_.size();
  }

  bool rangeInBounds(uint32_t base, uint32_t count) const noexcept {
    if (count == 0) return true;
    if (base >= words_.size()) return false;
    return static_cast<uint64_t>(base) + count <= words_.size();
  }

  const TaggedWord& operator[](uint32_t address) const noexcept {
    return words_[address];
  }

  // Trusted channel: installs a complete word including its tag. Used by the
  // kernel/loader/hardware-microcode model (descriptor/PCW/MSCW placement).
  void install(uint32_t address, const TaggedWord& word) {
    words_[address] = word;
  }

  // Ordinary operand store channel: replaces only the 48 data bits and leaves
  // the hardware tag plane untouched.
  void writeDataBits(uint32_t address, uint64_t data48) {
    words_[address].data = data48 & kDataMask;
  }

  void fillData(uint32_t base, const std::vector<uint64_t>& values) {
    for (std::size_t i = 0; i < values.size(); ++i) {
      words_[base + static_cast<uint32_t>(i)].data = values[i] & kDataMask;
    }
  }

  struct Snapshot {
    std::vector<TaggedWord> words;
    bool operator==(const Snapshot& other) const noexcept {
      return words == other.words;
    }
  };

  Snapshot snapshot() const { return Snapshot{words_}; }
  void restore(const Snapshot& snapshot) { words_ = snapshot.words; }

  // Deterministic non-cryptographic fingerprint used by tests/diagnostics to
  // prove that rejected operations leave the whole word plane untouched.
  uint64_t fingerprint() const noexcept {
    uint64_t hash = 0x9e3779b97f4a7c15ULL;
    for (const TaggedWord& word : words_) {
      hash ^= word.data + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
      hash ^= static_cast<uint64_t>(word.tag) * 0xbf58476d1ce4e5b9ULL
              + (hash << 6) + (hash >> 2);
    }
    return hash;
  }

private:
  std::vector<TaggedWord> words_;
};

} // namespace b6700
#endif
