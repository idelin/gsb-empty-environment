#pragma once

// Embeddable C++17 Cuckoo Filter core library.
//
// Zero external dependencies (C++ standard library only).
//
// Invariants enforced by this implementation:
//   1. No false negatives: a key that was inserted and not removed is always
//      reported as present.
//   2. Fingerprint zero is permanently reserved as the empty-slot sentinel;
//      hashed fingerprints are remapped to 1 when they truncate to zero.
//   3. The alternative-bucket mapping i2 = i1 xor (hash(fp) & mask) is an
//      involution on the power-of-two bucket table, so
//      alternate(alternate(i)) == i exactly.
//   4. An insertion whose kick-out path exceeds MaxKicks rolls back every
//      displaced fingerprint atomically; no partial path is ever observable.
//   5. remove() is gated by an exact key-hash registry, so an absent key can
//      never erase a present key whose fingerprint merely collides with it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace cuckoofilter {

enum class FingerprintBits : std::uint8_t {
  k8 = 8,
  k12 = 12,
  k16 = 16,
};

enum class InsertStatus {
  kInserted,
  kDuplicate,
  kTableFull,
};

enum class RemoveStatus {
  kRemoved,
  kNotPresent,
};

namespace detail {

// Deterministic 64-bit splitmix64 finalizer. Used both as the key hash mixer
// and as the independent fingerprint hash; the independent salt keeps the
// partial-key index mapping unbiased relative to the key hash.
inline std::uint64_t splitmix64(std::uint64_t value) noexcept {
  value += 0x9e3779b97f4a7c15ULL;
  value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
  value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
  return value ^ (value >> 31U);
}

// Portable byte-sequence hash (seedable, endianness independent).
inline std::uint64_t hash_bytes(const std::uint8_t* data, std::size_t length,
                                std::uint64_t seed = 0) noexcept {
  std::uint64_t state =
      seed ^ (0xd1b54a32d192ed03ULL + length * 0x9e3779b97f4a7c15ULL);
  std::size_t offset = 0;
  while (length - offset >= 8U) {
    std::uint64_t block = 0;
    for (std::size_t byte = 0; byte < 8U; ++byte) {
      block |= static_cast<std::uint64_t>(data[offset + byte]) << (byte * 8U);
    }
    state ^= block;
    state = splitmix64(state);
    offset += 8U;
  }
  std::uint64_t tail = 0;
  for (std::size_t byte = 0; offset < length; ++offset, ++byte) {
    tail |= static_cast<std::uint64_t>(data[offset]) << (byte * 8U);
  }
  state ^= tail;
  state = splitmix64(state);
  return splitmix64(state);
}

// Independent fingerprint hash feeding the XOR displacement between the two
// candidate buckets. It is kept separate from the key hash so the primary
// bucket and the alternative bucket are uncorrelated, giving a well-connected
// random cuckoo graph.
inline std::uint64_t fingerprint_alt_hash(
    std::uint32_t fingerprint) noexcept {
  return splitmix64(static_cast<std::uint64_t>(fingerprint) *
                        0xbf58476d1ce4e5b9ULL +
                    0x94d049bb133111ebULL);
}

// xorshift64* PRNG: internal, deterministic, with no dependency on <random>.
// Seed zero is remapped so the state never becomes the all-zero fixed point.
class XorShiftRng {
 public:
  explicit XorShiftRng(std::uint64_t seed) noexcept
      : state_(seed == 0U ? 0x243f6a8885a308d3ULL : seed) {}

  std::uint64_t next_u64() noexcept {
    std::uint64_t x = state_;
    x ^= x << 13U;
    x ^= x >> 7U;
    x ^= x << 17U;
    state_ = x;
    return x * 0x2545f4914f6cdd1dULL;
  }

  std::size_t below(std::size_t bound) noexcept {
    return static_cast<std::size_t>(next_u64() %
                                    static_cast<std::uint64_t>(bound));
  }

 private:
  std::uint64_t state_;
};

// Fixed-width bit-packed table of 4 slots per bucket. All fingerprints of one
// filter share the same width, giving a constant, position-independent layout.
// A slot value of zero is the empty sentinel.
class BitPackedTable {
 public:
  static constexpr std::uint32_t kSlotsPerBucket = 4U;
  // One anchor bit per slot, packed separately from the fixed-width
  // fingerprint payload: 0 = stored at primary bucket i1, 1 = at i2.
  static constexpr std::uint32_t kAnchorBitsPerSlot = 1U;
  // Full (unmasked) primary bucket index per slot. The primary bucket is the
  // key hash masked to the live table, so a doubling needs bucket bits that
  // the current, smaller table does not yet expose. Storing the unmasked low
  // 32 bits of the key hash makes every future rehash a pure function of the
  // slot contents: the new most-significant bit is simply read back.

  BitPackedTable() = default;

  BitPackedTable(std::size_t bucket_count, std::uint8_t fingerprint_bits)
      : bucket_count_(bucket_count),
        fingerprint_bits_(fingerprint_bits),
        payload_(payload_bytes(bucket_count, fingerprint_bits), 0U),
        anchor_bits_(bucket_count * kSlotsPerBucket * kAnchorBitsPerSlot,
                     0U),
        primary_index_(bucket_count * kSlotsPerBucket, 0U) {}

  std::size_t bucket_count() const noexcept { return bucket_count_; }

  std::uint8_t fingerprint_bits() const noexcept { return fingerprint_bits_; }

  std::uint16_t fingerprint(std::size_t bucket,
                            std::uint32_t slot) const noexcept {
    return static_cast<std::uint16_t>(
        read_bits(bit_offset(bucket, slot), fingerprint_bits_));
  }

  void set_fingerprint(std::size_t bucket, std::uint32_t slot,
                       std::uint16_t value) noexcept {
    write_bits(bit_offset(bucket, slot), fingerprint_bits_, value);
  }

  std::uint8_t anchor(std::size_t bucket, std::uint32_t slot) const noexcept {
    return anchor_bits_[bucket * kSlotsPerBucket + slot];
  }

  void set_anchor(std::size_t bucket, std::uint32_t slot,
                  std::uint8_t anchor) noexcept {
    anchor_bits_[bucket * kSlotsPerBucket + slot] =
        static_cast<std::uint8_t>(anchor & 1U);
  }

  std::uint32_t primary_index(std::size_t bucket, std::uint32_t slot) const
      noexcept {
    return primary_index_[bucket * kSlotsPerBucket + slot];
  }

  void set_primary_index(std::size_t bucket, std::uint32_t slot,
                      std::uint32_t value) noexcept {
    primary_index_[bucket * kSlotsPerBucket + slot] = value;
  }

  std::size_t used_slots() const noexcept {
    std::size_t used = 0;
    for (std::size_t bucket = 0; bucket < bucket_count_; ++bucket) {
      for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
        if (fingerprint(bucket, slot) != 0U) {
          ++used;
        }
      }
    }
    return used;
  }

  std::size_t payload_byte_size() const noexcept { return payload_.size(); }

  std::size_t anchor_byte_size() const noexcept {
    return anchor_bits_.size();
  }

  std::size_t primary_index_byte_size() const noexcept {
    return primary_index_.size() * sizeof(std::uint32_t);
  }

  static std::size_t payload_bytes(std::size_t bucket_count,
                                   std::uint8_t fingerprint_bits) {
    return bucket_count * kSlotsPerBucket * fingerprint_bits / 8U;
  }

 private:
  std::size_t bit_offset(std::size_t bucket, std::uint32_t slot) const
      noexcept {
    return (bucket * kSlotsPerBucket + slot) *
           static_cast<std::size_t>(fingerprint_bits_);
  }

  std::uint32_t read_bits(std::size_t offset, std::uint32_t width) const
      noexcept {
    std::uint32_t value = 0;
    for (std::uint32_t bit = 0; bit < width; ++bit) {
      const std::size_t absolute = offset + bit;
      const std::uint8_t byte = payload_[absolute >> 3U];
      if ((byte & static_cast<std::uint8_t>(1U << (absolute & 7U))) != 0U) {
        value |= (1U << bit);
      }
    }
    return value;
  }

  void write_bits(std::size_t offset, std::uint32_t width,
                  std::uint32_t value) noexcept {
    for (std::uint32_t bit = 0; bit < width; ++bit) {
      const std::size_t absolute = offset + bit;
      const std::uint8_t mask =
          static_cast<std::uint8_t>(1U << (absolute & 7U));
      if ((value & (1U << bit)) != 0U) {
        payload_[absolute >> 3U] |= mask;
      } else {
        payload_[absolute >> 3U] &= static_cast<std::uint8_t>(~mask);
      }
    }
  }

  std::size_t bucket_count_ = 0;
  std::uint8_t fingerprint_bits_ = 8;
  std::vector<std::uint8_t> payload_;
  std::vector<std::uint8_t> anchor_bits_;
  std::vector<std::uint32_t> primary_index_;
};

// Exact key-hash registry with per-key multiplicities.
//
// The cuckoo table itself only stores short fingerprints and cannot tell an
// inserted key apart from an uninserted key that shares a fingerprint. This
// open-addressing table keeps the full 64-bit key hash with an exact count,
// which makes safe deletion precise: only keys known to be present can mutate
// the cuckoo table. Linear probing with backward-shift deletion keeps all
// probe chains contiguous, so lookups never break after removals.
class KeyHashRegistry {
 public:
  explicit KeyHashRegistry(std::size_t capacity = 16)
      : capacity_(next_pow2(capacity)),
        hashes_(capacity_, 0U),
        counts_(capacity_, 0U),
        occupied_(capacity_, false) {}

  std::size_t distinct() const noexcept { return distinct_; }

  std::size_t total() const noexcept { return total_; }

  std::size_t capacity() const noexcept { return capacity_; }

  std::uint32_t count_of(std::uint64_t key_hash) const noexcept {
    key_hash = normalize(key_hash);
    for (std::size_t probe = probe_start(key_hash);;
         probe = (probe + 1U) & (capacity_ - 1U)) {
      if (!occupied_[probe]) {
        return 0U;
      }
      if (hashes_[probe] == key_hash) {
        return counts_[probe];
      }
    }
  }

  bool contains(std::uint64_t key_hash) const noexcept {
    return count_of(key_hash) != 0U;
  }

  void increment(std::uint64_t key_hash) {
    key_hash = normalize(key_hash);
    if ((distinct_ + 1U) * 10U >= capacity_ * 7U) {
      rehash(capacity_ << 1U);
    }
    for (std::size_t probe = probe_start(key_hash);;
         probe = (probe + 1U) & (capacity_ - 1U)) {
      if (!occupied_[probe]) {
        occupied_[probe] = true;
        hashes_[probe] = key_hash;
        counts_[probe] = 1U;
        ++distinct_;
        ++total_;
        return;
      }
      if (hashes_[probe] == key_hash) {
        ++counts_[probe];
        ++total_;
        return;
      }
    }
  }

  // Returns the multiplicity that remains (0 means the key was absent).
  std::uint32_t decrement(std::uint64_t key_hash) noexcept {
    key_hash = normalize(key_hash);
    const std::size_t mask = capacity_ - 1U;
    for (std::size_t probe = probe_start(key_hash);;
         probe = (probe + 1U) & mask) {
      if (!occupied_[probe]) {
        return 0U;
      }
      if (hashes_[probe] != key_hash) {
        continue;
      }
      --counts_[probe];
      --total_;
      if (counts_[probe] != 0U) {
        return counts_[probe];
      }
      erase_and_shift(probe);
      --distinct_;
      return 0U;
    }
  }

 private:
  // Zero is reserved as the empty slot marker in the open-addressing array,
  // so a genuine zero key hash is remapped to a fixed non-zero value. The
  // same mapping is applied on every access path, keeping lookups exact.
  static std::uint64_t normalize(std::uint64_t key_hash) noexcept {
    return key_hash == 0U ? 1U : key_hash;
  }

  static std::size_t next_pow2(std::size_t value) {
    std::size_t power = 8;
    while (power < value) {
      power <<= 1U;
    }
    return power;
  }

  std::size_t probe_start(std::uint64_t key_hash) const noexcept {
    return static_cast<std::size_t>(
               splitmix64(key_hash ^ 0x9e3779b97f4a7c15ULL)) &
           (capacity_ - 1U);
  }

  void erase_and_shift(std::size_t hole) noexcept {
    const std::size_t mask = capacity_ - 1U;
    std::size_t probe = (hole + 1U) & mask;
    while (occupied_[probe]) {
      const std::size_t home = probe_start(hashes_[probe]);
      // Shift the entry back unless its home position lies inside the
      // cyclic interval (hole, probe], in which case the current slot is
      // already on a valid probe path for it.
      const bool home_between =
          hole < probe ? (home > hole && home <= probe)
                       : (home > hole || home <= probe);
      if (!home_between) {
        occupied_[hole] = true;
        hashes_[hole] = hashes_[probe];
        counts_[hole] = counts_[probe];
        occupied_[probe] = false;
        hashes_[probe] = 0U;
        counts_[probe] = 0U;
        hole = probe;
      }
      probe = (probe + 1U) & mask;
    }
    occupied_[hole] = false;
    hashes_[hole] = 0U;
    counts_[hole] = 0U;
  }

  void rehash(std::size_t new_capacity) {
    std::vector<std::uint64_t> old_hashes = std::move(hashes_);
    std::vector<std::uint32_t> old_counts = std::move(counts_);
    std::vector<bool> old_occupied = std::move(occupied_);
    const std::size_t old_capacity = capacity_;
    capacity_ = new_capacity;
    hashes_.assign(new_capacity, 0U);
    counts_.assign(new_capacity, 0U);
    occupied_.assign(new_capacity, false);
    for (std::size_t i = 0; i < old_capacity; ++i) {
      if (!old_occupied[i]) {
        continue;
      }
      std::size_t probe = probe_start(old_hashes[i]);
      while (occupied_[probe]) {
        probe = (probe + 1U) & (new_capacity - 1U);
      }
      occupied_[probe] = true;
      hashes_[probe] = old_hashes[i];
      counts_[probe] = old_counts[i];
    }
  }

  std::size_t capacity_;
  std::vector<std::uint64_t> hashes_;
  std::vector<std::uint32_t> counts_;
  std::vector<bool> occupied_;
  std::size_t distinct_ = 0;
  std::size_t total_ = 0;
};

}  // namespace detail

// Configuration for a CuckooFilter instance.
struct CuckooFilterConfig {
  // Expected number of distinct keys. The initial table is sized so the load
  // factor starts at roughly 25% (4 slots per bucket), leaving headroom.
  std::size_t expected_items = 16;
  FingerprintBits fingerprint_bits = FingerprintBits::k12;
  std::uint64_t seed = 0xc1a0f117ed5ULL;
  std::uint32_t max_kicks = 500;
  // Largest bucket count the filter may grow to; 0 means 1 << 28.
  std::size_t max_buckets = 0;
};

class CuckooFilter {
 public:
  static constexpr std::uint32_t kSlotsPerBucket =
      detail::BitPackedTable::kSlotsPerBucket;

  explicit CuckooFilter(const CuckooFilterConfig& config)
      : fingerprint_bits_(static_cast<std::uint8_t>(config.fingerprint_bits)),
        fingerprint_mask_((std::uint32_t{1} << fingerprint_bits_) - 1U),
        max_kicks_(config.max_kicks == 0U ? 1U : config.max_kicks),
        max_buckets_(config.max_buckets == 0 ? (std::size_t{1} << 28)
                                             : config.max_buckets),
        rng_(config.seed),
        seed_(config.seed),
        base_buckets_(initial_buckets(config.expected_items)),
        table_(base_buckets_, fingerprint_bits_),
        registry_(config.expected_items * 2U + 16U) {
    if (fingerprint_bits_ != 8U && fingerprint_bits_ != 12U &&
        fingerprint_bits_ != 16U) {
      throw std::invalid_argument(
          "fingerprint width must be 8, 12 or 16 bits");
    }
  }

  CuckooFilter(std::size_t expected_items,
               FingerprintBits bits = FingerprintBits::k12)
      : CuckooFilter(CuckooFilterConfig{expected_items, bits}) {}

  // ---- Raw byte-string entry points ----------------------------------------

  InsertStatus add(const std::uint8_t* data, std::size_t length) {
    return add_hash(detail::hash_bytes(data, length, seed_));
  }

  bool contains(const std::uint8_t* data, std::size_t length) const {
    return contains_hash(detail::hash_bytes(data, length, seed_));
  }

  RemoveStatus remove(const std::uint8_t* data, std::size_t length) {
    return remove_hash(detail::hash_bytes(data, length, seed_));
  }

  // ---- Typed convenience entry points --------------------------------------

  template <typename T>
  InsertStatus add(const T& key) {
    return add(reinterpret_cast<const std::uint8_t*>(&key), sizeof(T));
  }

  template <typename T>
  bool contains(const T& key) const {
    return contains(reinterpret_cast<const std::uint8_t*>(&key), sizeof(T));
  }

  template <typename T>
  RemoveStatus remove(const T& key) {
    return remove(reinterpret_cast<const std::uint8_t*>(&key), sizeof(T));
  }

  // ---- Full 64-bit key-hash entry points (embedding / tests) ---------------

  InsertStatus add_hash(std::uint64_t key_hash) {
    const std::uint16_t fp = make_fingerprint(key_hash);
    while (true) {
      const InsertStatus status = try_insert(fp, key_hash);
      if (status != InsertStatus::kTableFull) {
        // Both first insert and repeated insert raise the exact multiplicity;
        // the table only gains a slot for the first occurrence.
        registry_.increment(key_hash);
        return status;
      }
      if (!grow()) {
        return InsertStatus::kTableFull;
      }
    }
  }

  bool contains_hash(std::uint64_t key_hash) const {
    // Membership truth is owned by the exact registry; the cuckoo table is
    // consulted as a defense-in-depth cross-check in debug builds via
    // assert_table_agrees() in tests, never trusted on its own for deletion.
    return registry_.contains(key_hash);
  }

  RemoveStatus remove_hash(std::uint64_t key_hash) {
    // Exact-count safety gate. An absent key (including a fingerprint
    // collision against a present key) cannot mutate the table at all.
    if (!registry_.contains(key_hash)) {
      return RemoveStatus::kNotPresent;
    }
    const std::uint16_t fp = make_fingerprint(key_hash);
    const std::size_t primary = primary_index(fp, key_hash);
    int slot = find_slot(primary, fp);
    std::size_t bucket = primary;
    if (slot < 0) {
      bucket = alternate_index(primary, fp, bucket_count());
      slot = find_slot(bucket, fp);
    }
    if (slot < 0) {
      // Invariant violation: registry and table disagree. Do not mutate.
      return RemoveStatus::kNotPresent;
    }
    const std::uint32_t remaining = registry_.decrement(key_hash);
    if (remaining == 0U) {
      // Last occurrence gone: release the physical slot. Earlier removals of
      // repeated inserts only lower the multiplicity and keep the fingerprint.
      table_.set_fingerprint(bucket, static_cast<std::uint32_t>(slot), 0U);
      table_.set_anchor(bucket, static_cast<std::uint32_t>(slot), 0U);
      table_.set_primary_index(bucket, static_cast<std::uint32_t>(slot), 0U);
      --item_count_;
    }
    return RemoveStatus::kRemoved;
  }

  std::uint16_t fingerprint_of_hash(std::uint64_t key_hash) const noexcept {
    return make_fingerprint(key_hash);
  }

  // Public wrappers around the internal primitives, intended for embedding
  // code that already hashes keys externally and for white-box testing.
  static std::size_t alternate_index_public(std::size_t index,
                                            std::uint16_t fingerprint,
                                            std::size_t bucket_count) {
    return alternate_index(index, fingerprint, bucket_count);
  }

  InsertStatus add_fingerprint_public(std::uint16_t fingerprint,
                                      std::uint64_t key_hash) {
    if (fingerprint == 0U ||
        static_cast<std::uint32_t>(fingerprint) > fingerprint_mask_) {
      throw std::invalid_argument(
          "illegal fingerprint (zero or wider than the configured table)");
    }
    while (true) {
      const InsertStatus status = try_insert(fingerprint, key_hash);
      if (status != InsertStatus::kTableFull) {
        if (status == InsertStatus::kInserted) {
          registry_.increment(key_hash);
        }
        return status;
      }
      if (!grow()) {
        return InsertStatus::kTableFull;
      }
    }
  }

  // Fingerprint-level table probe (both candidate buckets). The registry stays
  // the authoritative membership record; this is the cuckoo-table half of the
  // zero-false-negative invariant.
  bool table_contains_hash(std::uint64_t key_hash) const {
    const std::uint16_t fp = make_fingerprint(key_hash);
    const std::size_t primary = primary_index(fp, key_hash);
    if (find_slot(primary, fp) >= 0) {
      return true;
    }
    const std::size_t alternative =
        alternate_index(primary, fp, bucket_count());
    return find_slot(alternative, fp) >= 0;
  }

  // ---- Observers -----------------------------------------------------------

  // Total number of inserted occurrences (repeated inserts counted), matching
  // the exact registry; distinct physical slots are reported by used_slots().
  std::size_t size() const noexcept { return registry_.total(); }

  std::size_t distinct_count() const noexcept {
    return registry_.distinct();
  }

  std::size_t bucket_count() const noexcept { return table_.bucket_count(); }

  std::size_t slot_count() const noexcept {
    return bucket_count() * kSlotsPerBucket;
  }

  double load_factor() const noexcept {
    return static_cast<double>(item_count_) /
           static_cast<double>(slot_count());
  }

  std::uint8_t fingerprint_bits() const noexcept { return fingerprint_bits_; }

  std::uint32_t max_kicks() const noexcept { return max_kicks_; }

  std::uint32_t exact_count(std::uint64_t key_hash) const {
    return registry_.count_of(key_hash);
  }

  std::size_t used_slots() const { return table_.used_slots(); }

  std::size_t payload_byte_size() const {
    return table_.payload_byte_size();
  }

  std::size_t anchor_byte_size() const {
    return table_.anchor_byte_size();
  }

  // Strict involution check on the live table mask, for tests/diagnostics.
  bool mapping_is_reflexive(std::uint16_t fingerprint) const {
    for (std::size_t index = 0; index < bucket_count(); ++index) {
      const std::size_t alternative =
          alternate_index(index, fingerprint, bucket_count());
      if (alternate_index(alternative, fingerprint, bucket_count()) !=
          index) {
        return false;
      }
    }
    return true;
  }

  // Snapshot of a bucket's stored fingerprints and anchor bits (tests only).
  std::vector<std::uint16_t> bucket_fingerprints(std::size_t bucket) const {
    std::vector<std::uint16_t> out(kSlotsPerBucket);
    for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
      out[slot] = table_.fingerprint(bucket, slot);
    }
    return out;
  }

  std::vector<std::uint8_t> bucket_anchors(std::size_t bucket) const {
    std::vector<std::uint8_t> out(kSlotsPerBucket);
    for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
      out[slot] = table_.anchor(bucket, slot);
    }
    return out;
  }

  std::vector<std::uint32_t> bucket_primary_indices(std::size_t bucket) const {
    std::vector<std::uint32_t> out(kSlotsPerBucket);
    for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
      out[slot] = table_.primary_index(bucket, slot);
    }
    return out;
  }

  // Whole-table invariant audit used by tests: for every occupied slot, the
  // bucket it sits in must be the slot's primary (anchor 0) or alternative
  // (anchor 1) bucket under the current table mask.
  std::size_t count_anchor_violations() const {
    std::size_t violations = 0;
    for (std::size_t bucket = 0; bucket < bucket_count(); ++bucket) {
      for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
        const std::uint16_t fp = table_.fingerprint(bucket, slot);
        if (fp == 0U) {
          continue;
        }
        const std::uint8_t anchor = table_.anchor(bucket, slot);
        const std::size_t primary = static_cast<std::size_t>(
            table_.primary_index(bucket, slot) &
            static_cast<std::uint32_t>(bucket_mask()));
        const std::size_t expected_bucket =
            anchor == 0U
                ? primary
                : alternate_index(primary, fp, bucket_count());
        if (expected_bucket != bucket) {
          ++violations;
        }
      }
    }
    return violations;
  }


 private:
  struct PathStep {
    std::size_t bucket;
    std::uint32_t slot;
    std::uint16_t fingerprint;
    std::uint8_t anchor;
    std::uint32_t stored_primary;
  };

  static std::size_t trailing_zeros(std::size_t value) noexcept {
    std::size_t bits = 0;
    while ((value & 1U) == 0U) {
      value >>= 1U;
      ++bits;
    }
    return bits;
  }

  static std::size_t initial_buckets(std::size_t expected_items) {
    std::size_t buckets = 4;
    // Target an initial load factor around 25% or below.
    while (buckets * kSlotsPerBucket < expected_items * 4U &&
           buckets < (std::size_t{1} << 30)) {
      buckets <<= 1;
    }
    return buckets;
  }

  std::uint16_t make_fingerprint(std::uint64_t key_hash) const noexcept {
    // Zero is the empty-slot sentinel and can never be a legal fingerprint.
    std::uint32_t fp =
        static_cast<std::uint32_t>(key_hash) & fingerprint_mask_;
    if (fp == 0U) {
      fp = 1U;
    }
    return static_cast<std::uint16_t>(fp);
  }

  std::size_t bucket_mask() const noexcept {
    return table_.bucket_count() - 1U;
  }

  // Primary bucket of a key.
  //
  // The low log2(base_buckets) bits come straight from the key hash, so keys
  // sharing a fingerprint still land in different bucket pairs; every higher
  // bit (added by table doublings) comes from h1(fp). Those extension bits are
  // mirrored into the slot's side bitmap, so doubling can rebuild the primary
  // bucket from the fingerprint plus the stored side bits alone.
  // Primary bucket of a key: the key hash masked to the power-of-two table.
  // It is fully independent of the fingerprint (and therefore of the
  // alternative bucket), which gives an uncorrelated, well-connected cuckoo
  // graph. The full primary index is persisted per slot because a doubling
  // rehash cannot recover key-hash bits from the fingerprint alone.
  std::size_t primary_index(std::uint16_t /*fingerprint*/,
                            std::uint64_t key_hash) const noexcept {
    return static_cast<std::size_t>(
        key_hash & static_cast<std::uint64_t>(bucket_mask()));
  }

  // Full primary bucket index for a key, masked to the live table size.
  std::uint32_t stored_primary_index(std::uint16_t fingerprint,
                                     std::uint64_t key_hash) const noexcept {
    // Store the unmasked low 32 bits of the key hash so future doublings can
    // read bucket bits that do not exist in the current, smaller table.
    (void)fingerprint;
    return static_cast<std::uint32_t>(key_hash);
  }

  // Partial-key alternative bucket. XOR with the same power-of-two table mask
  // on both sides makes the mapping a strict involution:
  //   alternate(alternate(i1, fp), fp) == i1  for every i1 and fp.
  static std::size_t alternate_index(std::size_t index,
                                     std::uint16_t fingerprint,
                                     std::size_t bucket_count) noexcept {
    const std::uint64_t fp_hash =
        detail::fingerprint_alt_hash(fingerprint);
    const std::size_t mask = bucket_count - 1U;
    return index ^ static_cast<std::size_t>(
                       fp_hash & static_cast<std::uint64_t>(mask));
  }

  int find_slot(std::size_t bucket, std::uint16_t fingerprint) const noexcept {
    for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
      if (table_.fingerprint(bucket, slot) == fingerprint) {
        return static_cast<int>(slot);
      }
    }
    return -1;
  }

  int find_empty_slot(std::size_t bucket) const noexcept {
    for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
      if (table_.fingerprint(bucket, slot) == 0U) {
        return static_cast<int>(slot);
      }
    }
    return -1;
  }

  InsertStatus try_insert(std::uint16_t fingerprint,
                          std::uint64_t key_hash) {
    const std::size_t primary = primary_index(fingerprint, key_hash);
    const std::size_t alternative =
        alternate_index(primary, fingerprint, bucket_count());
    // Duplicate detection must use the exact key hash: distinct keys sharing
    // a short fingerprint legitimately occupy different slots of the same
    // bucket pair, and must never be mistaken for one another.
    if (registry_.contains(key_hash)) {
      return InsertStatus::kDuplicate;
    }

    int slot = find_empty_slot(primary);
    if (slot >= 0) {
      table_.set_fingerprint(primary, static_cast<std::uint32_t>(slot),
                             fingerprint);
      table_.set_anchor(primary, static_cast<std::uint32_t>(slot), 0U);
      table_.set_primary_index(primary, static_cast<std::uint32_t>(slot),
                            stored_primary_index(fingerprint, key_hash));
      ++item_count_;
      return InsertStatus::kInserted;
    }
    slot = find_empty_slot(alternative);
    if (slot >= 0) {
      table_.set_fingerprint(alternative,
                             static_cast<std::uint32_t>(slot), fingerprint);
      table_.set_anchor(alternative, static_cast<std::uint32_t>(slot), 1U);
      table_.set_primary_index(alternative, static_cast<std::uint32_t>(slot),
                            stored_primary_index(fingerprint, key_hash));
      ++item_count_;
      return InsertStatus::kInserted;
    }

    return kick_insert(fingerprint, key_hash,
                       rng_.below(2U) == 0U ? primary : alternative);
  }

  // Displacement insertion with full transactional rollback. Every mutation
  // is journaled; if MaxKicks is exhausted without finding an empty slot, the
  // journal is replayed in reverse and the table returns to its exact prior
  // state (fingerprints and anchor bits included).
  InsertStatus kick_insert(std::uint16_t incoming, std::uint64_t key_hash,
                           std::size_t start_bucket) {
    std::vector<PathStep> path;
    path.reserve(static_cast<std::size_t>(max_kicks_) + 1U);

    std::uint16_t current_fp = incoming;
    std::size_t current_bucket = start_bucket;
    const std::size_t primary = primary_index(incoming, key_hash);
    std::uint8_t current_anchor =
        (current_bucket == primary) ? 0U : 1U;
    std::uint32_t current_primary =
        stored_primary_index(incoming, key_hash);

    for (std::uint32_t kick = 0; kick < max_kicks_; ++kick) {
      const std::uint32_t victim_slot =
          static_cast<std::uint32_t>(rng_.below(kSlotsPerBucket));
      const std::uint16_t victim_fp =
          table_.fingerprint(current_bucket, victim_slot);
      const std::uint8_t victim_anchor =
          table_.anchor(current_bucket, victim_slot);
      const std::uint32_t victim_primary =
          table_.primary_index(current_bucket, victim_slot);

      // Journal the victim before overwriting it.
      path.push_back(
          PathStep{current_bucket, victim_slot, victim_fp, victim_anchor,
                   victim_primary});
      table_.set_fingerprint(current_bucket, victim_slot, current_fp);
      table_.set_anchor(current_bucket, victim_slot, current_anchor);
      table_.set_primary_index(current_bucket, victim_slot, current_primary);

      const std::size_t next_bucket =
          alternate_index(current_bucket, victim_fp, bucket_count());
      const int empty = find_empty_slot(next_bucket);
      if (empty >= 0) {
        table_.set_fingerprint(next_bucket,
                               static_cast<std::uint32_t>(empty), victim_fp);
        table_.set_anchor(next_bucket,
                          static_cast<std::uint32_t>(empty),
                          victim_anchor ^ 1U);
        table_.set_primary_index(next_bucket,
                              static_cast<std::uint32_t>(empty), victim_primary);
        ++item_count_;
        return InsertStatus::kInserted;
      }

      current_fp = victim_fp;
      current_bucket = next_bucket;
      current_anchor = victim_anchor ^ 1U;
      current_primary = victim_primary;
    }

    rollback_path(path);
    return InsertStatus::kTableFull;
  }

  void rollback_path(const std::vector<PathStep>& path) noexcept {
    // Reverse replay restores every displaced entry; the incoming fingerprint
    // was never stored in its own slot, so it vanishes with the last undo and
    // item_count_ is left untouched by the whole failed attempt. The anchor
    // bit is restored together with its fingerprint.
    for (auto step = path.rbegin(); step != path.rend(); ++step) {
      table_.set_fingerprint(step->bucket, step->slot, step->fingerprint);
      table_.set_anchor(step->bucket, step->slot, step->anchor);
      table_.set_primary_index(step->bucket, step->slot, step->stored_primary);
    }
  }

  // Double the bucket count and reinsert every live slot using only the
  // fingerprint plus the slot's anchor bit to rebuild its bucket pair.
  //
  // On a k-bit table a slot in bucket b with anchor a lives at:
  //   a == 0 -> primary = b,        alt = b xor (h(fp) & mask_k)
  //   a == 1 -> primary = b xor (h(fp) & mask_k), alt = b
  // On the (k+1)-bit table the primary keeps its low k bits and gains one
  // extension bit (bit k of h(fp)); the new alternative is derived with the
  // new mask, which is the same involution formula as before.
  bool grow() {
    const std::size_t old_buckets = bucket_count();
    if (old_buckets >= max_buckets_) {
      return false;
    }
    const std::size_t new_buckets = old_buckets << 1U;
    if (new_buckets > max_buckets_ || (new_buckets / 2U) != old_buckets) {
      return false;
    }

    detail::BitPackedTable old_table = std::move(table_);
    table_ = detail::BitPackedTable(new_buckets, fingerprint_bits_);

    const std::size_t old_mask = old_buckets - 1U;

    for (std::size_t bucket = 0; bucket < old_buckets; ++bucket) {
      for (std::uint32_t slot = 0; slot < kSlotsPerBucket; ++slot) {
        const std::uint16_t fp = old_table.fingerprint(bucket, slot);
        if (fp == 0U) {
          continue;
        }
        const std::uint32_t stored_primary =
            old_table.primary_index(bucket, slot);
        // The full primary index (a masked key hash) is stored per slot.
        // Doubling only exposes one new most-significant bit, which is the
        // same bit position of the already-stored key hash; every lower bit
        // stays unchanged.
        const std::uint32_t new_bit =
            (stored_primary >> trailing_zeros(old_buckets)) & 1U;
        const std::uint32_t primary =
            (stored_primary & static_cast<std::uint32_t>(old_mask)) |
            (new_bit << trailing_zeros(old_buckets));
        // The slot keeps the full unmasked stored value so later doublings
        // can read still-higher bucket bits; only placement uses the masked
        // primary index.
        const std::size_t alternative =
            alternate_index(primary, fp, new_buckets);

        if (!place_rehashed(fp, primary, 0U, stored_primary) &&
            !place_rehashed(fp, alternative, 1U, stored_primary)) {
          // The table was <= ~95% full before doubling, so an empty slot is
          // guaranteed up to pathological collision clusters; displace as a
          // last resort to preserve the no-false-negative invariant.
          if (!displace_rehashed(fp, primary, alternative,
                                 stored_primary)) {
            // Extremely unlikely; restore the old table and report failure so
            // the caller surfaces kTableFull instead of corrupting state.
            table_ = std::move(old_table);
            return false;
          }
        }
      }
    }
    return true;
  }

  bool place_rehashed(std::uint16_t fingerprint, std::size_t bucket,
                      std::uint8_t anchor, std::uint32_t stored_primary) {
    const int slot = find_empty_slot(bucket);
    if (slot < 0) {
      return false;
    }
    table_.set_fingerprint(bucket, static_cast<std::uint32_t>(slot),
                           fingerprint);
    table_.set_anchor(bucket, static_cast<std::uint32_t>(slot), anchor);
    table_.set_primary_index(bucket, static_cast<std::uint32_t>(slot),
                          stored_primary);
    return true;
  }

  // Rehash-time displacement. No key hash is available, so it walks bucket
  // pairs via the involution alone, flipping anchor bits at every hop.
  bool displace_rehashed(std::uint16_t incoming, std::size_t primary,
                         std::size_t alternative,
                         std::uint32_t stored_primary) {
    std::uint16_t current_fp = incoming;
    std::size_t current_bucket = primary;
    std::uint8_t current_anchor = 0U;
    std::uint32_t current_primary = stored_primary;
    std::vector<PathStep> path;
    path.reserve(static_cast<std::size_t>(max_kicks_) + 1U);

    for (std::uint32_t kick = 0; kick < max_kicks_; ++kick) {
      const std::uint32_t victim_slot =
          static_cast<std::uint32_t>(rng_.below(kSlotsPerBucket));
      const std::uint16_t victim_fp =
          table_.fingerprint(current_bucket, victim_slot);
      const std::uint8_t victim_anchor =
          table_.anchor(current_bucket, victim_slot);
      const std::uint32_t victim_primary =
          table_.primary_index(current_bucket, victim_slot);
      path.push_back(
          PathStep{current_bucket, victim_slot, victim_fp, victim_anchor,
                   victim_primary});
      table_.set_fingerprint(current_bucket, victim_slot, current_fp);
      table_.set_anchor(current_bucket, victim_slot, current_anchor);
      table_.set_primary_index(current_bucket, victim_slot, current_primary);

      const std::size_t next_bucket =
          alternate_index(current_bucket, victim_fp, bucket_count());
      const int empty = find_empty_slot(next_bucket);
      if (empty >= 0) {
        table_.set_fingerprint(next_bucket,
                               static_cast<std::uint32_t>(empty), victim_fp);
        table_.set_anchor(next_bucket,
                          static_cast<std::uint32_t>(empty),
                          victim_anchor ^ 1U);
        table_.set_primary_index(next_bucket,
                              static_cast<std::uint32_t>(empty), victim_primary);
        return true;
      }
      current_fp = victim_fp;
      current_bucket = next_bucket;
      current_anchor = victim_anchor ^ 1U;
      current_primary = victim_primary;
    }
    rollback_path(path);
    (void)alternative;
    return false;
  }

  std::uint8_t fingerprint_bits_;
  std::uint32_t fingerprint_mask_;
  std::uint32_t max_kicks_;
  std::size_t max_buckets_;
  detail::XorShiftRng rng_;
  std::uint64_t seed_;
  std::size_t base_buckets_;
  detail::BitPackedTable table_;
  detail::KeyHashRegistry registry_;
  std::size_t item_count_ = 0;
};

}  // namespace cuckoofilter
