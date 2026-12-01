#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "psbpf/bpf_map.hpp"
#include "psbpf/types.hpp"

namespace psbpf {

// Open-addressing flat hash table with linear probing and tombstones.
// The table is a plain mutable container used while building a staging
// bank; published banks are treated as immutable by concurrent readers.
template <typename Key, typename Value, typename Hash = DefaultHash<Key>>
class FlatHashMap {
 public:
  explicit FlatHashMap(std::size_t expected_entries = 16) {
    std::size_t capacity = 64;
    while (capacity < expected_entries * 2U) capacity <<= 1;
    slots_.resize(capacity);
    mask_ = capacity - 1U;
  }

  FlatHashMap(const FlatHashMap&) = delete;
  FlatHashMap& operator=(const FlatHashMap&) = delete;
  FlatHashMap(FlatHashMap&&) noexcept = default;
  FlatHashMap& operator=(FlatHashMap&&) noexcept = default;

  // Inserts or replaces the value for key. Returns true when a new key
  // was inserted, false when an existing key was updated.
  bool upsert(const Key& key, const Value& value) {
    maybe_rehash();
    const std::size_t index = locate_for_insert(key);
    Slot& slot = slots_[index];
    if (slot.state == kUsed && slot.key == key) {
      slot.value = value;
      return false;
    }
    if (slot.state == kTombstone) ++tombstones_;
    slot.key = key;
    slot.value = value;
    slot.state = kUsed;
    ++used_;
    return true;
  }

  Value* find(const Key& key) noexcept {
    const std::size_t index = locate_existing(key);
    if (index == kNotFound) return nullptr;
    return &slots_[index].value;
  }

  const Value* find(const Key& key) const noexcept {
    const std::size_t index = locate_existing(key);
    if (index == kNotFound) return nullptr;
    return &slots_[index].value;
  }

  bool erase(const Key& key) noexcept {
    const std::size_t index = locate_existing(key);
    if (index == kNotFound) return false;
    slots_[index].state = kTombstone;
    --used_;
    ++tombstones_;
    return true;
  }

  void clear() noexcept {
    for (Slot& slot : slots_) slot.state = kEmpty;
    used_ = 0;
    tombstones_ = 0;
  }

  std::size_t size() const noexcept { return used_; }
  std::size_t capacity() const noexcept { return slots_.size(); }

  template <typename Fn>
  void for_each(Fn&& fn) const {
    for (const Slot& slot : slots_) {
      if (slot.state == kUsed) fn(slot.key, slot.value);
    }
  }

 private:
  static constexpr uint8_t kEmpty = 0;
  static constexpr uint8_t kUsed = 1;
  static constexpr uint8_t kTombstone = 2;
  static constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);

  struct Slot {
    Key key{};
    Value value{};
    uint8_t state = kEmpty;
  };

  std::vector<Slot> slots_;
  std::size_t mask_ = 0;
  std::size_t used_ = 0;
  std::size_t tombstones_ = 0;
  Hash hash_{};

  std::size_t probe(const Key& key) const noexcept {
    return hash_(key) & mask_;
  }

  std::size_t locate_existing(const Key& key) const noexcept {
    std::size_t index = probe(key);
    while (slots_[index].state != kEmpty) {
      if (slots_[index].state == kUsed && slots_[index].key == key) {
        return index;
      }
      index = (index + 1U) & mask_;
    }
    return kNotFound;
  }

  // Returns the slot where key should be written: an existing matching
  // slot, a reusable tombstone, or an empty slot.
  std::size_t locate_for_insert(const Key& key) noexcept {
    std::size_t index = probe(key);
    std::size_t first_tombstone = kNotFound;
    while (slots_[index].state != kEmpty) {
      if (slots_[index].state == kUsed && slots_[index].key == key) {
        return index;
      }
      if (slots_[index].state == kTombstone && first_tombstone == kNotFound) {
        first_tombstone = index;
      }
      index = (index + 1U) & mask_;
    }
    return first_tombstone != kNotFound ? first_tombstone : index;
  }

  void maybe_rehash() {
    const std::size_t occupied = used_ + tombstones_;
    if ((occupied + 1U) * 10U <= slots_.size() * 7U) return;
    rehash(slots_.size() * 2U);
  }

  void rehash(std::size_t new_capacity) {
    std::vector<Slot> new_slots(new_capacity);
    const std::size_t new_mask = new_capacity - 1U;
    for (Slot& old : slots_) {
      if (old.state != kUsed) continue;
      std::size_t index = hash_(old.key) & new_mask;
      while (new_slots[index].state != kEmpty) {
        index = (index + 1U) & new_mask;
      }
      new_slots[index] = std::move(old);
      new_slots[index].state = kUsed;
    }
    slots_.swap(new_slots);
    mask_ = new_mask;
    tombstones_ = 0;
  }
};

// User-space simulation of BPF_MAP_TYPE_PERCPU_HASH: one independent flat
// hash shard per simulated CPU core. Lookups are directed at the core that
// performs the query, mirroring per-cpu map semantics.
template <typename Key, typename Value, typename Hash = DefaultHash<Key>>
class PerCpuHashMap {
 public:
  PerCpuHashMap(unsigned cpu_count, std::size_t shard_expected_entries = 256) {
    shards_.reserve(cpu_count);
    for (unsigned cpu = 0; cpu < cpu_count; ++cpu) {
      shards_.emplace_back(shard_expected_entries);
    }
  }

  PerCpuHashMap(const PerCpuHashMap&) = delete;
  PerCpuHashMap& operator=(const PerCpuHashMap&) = delete;
  PerCpuHashMap(PerCpuHashMap&&) noexcept = default;
  PerCpuHashMap& operator=(PerCpuHashMap&&) noexcept = default;

  unsigned cpu_count() const noexcept {
    return static_cast<unsigned>(shards_.size());
  }

  bool upsert(unsigned cpu, const Key& key, const Value& value) {
    if (cpu >= shards_.size()) return false;
    shards_[cpu].upsert(key, value);
    return true;
  }

  const Value* lookup(unsigned cpu, const Key& key) const noexcept {
    if (cpu >= shards_.size()) return nullptr;
    return shards_[cpu].find(key);
  }

  bool erase(unsigned cpu, const Key& key) noexcept {
    if (cpu >= shards_.size()) return false;
    return shards_[cpu].erase(key);
  }

  void clear() noexcept {
    for (auto& shard : shards_) shard.clear();
  }

  std::size_t total_size() const noexcept {
    std::size_t total = 0;
    for (const auto& shard : shards_) total += shard.size();
    return total;
  }

  FlatHashMap<Key, Value, Hash>& shard(unsigned cpu) { return shards_[cpu]; }
  const FlatHashMap<Key, Value, Hash>& shard(unsigned cpu) const {
    return shards_[cpu];
  }

  BpfMapInfo map_info() const {
    BpfMapInfo info;
    info.type = BpfMapType::PerCpuHash;
    info.key_size = static_cast<uint32_t>(sizeof(Key));
    info.value_size = static_cast<uint32_t>(sizeof(Value));
    info.max_entries = static_cast<uint32_t>(total_size());
    return info;
  }

 private:
  std::vector<FlatHashMap<Key, Value, Hash>> shards_;
};

}  // namespace psbpf
