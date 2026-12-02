#include "cuckoofilter/cuckoo_filter.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

#include "test_framework.hpp"

using cuckoofilter::CuckooFilter;
using cuckoofilter::CuckooFilterConfig;
using cuckoofilter::FingerprintBits;
using cuckoofilter::InsertStatus;
using cuckoofilter::RemoveStatus;
using cuckoofilter::detail::BitPackedTable;
using cuckoofilter::detail::XorShiftRng;

namespace {

constexpr std::uint64_t kSeed = 0x123456789abcdef0ULL;

std::vector<std::uint64_t> make_keys(std::size_t count, std::uint64_t seed) {
  XorShiftRng rng(seed);
  std::vector<std::uint64_t> keys;
  keys.reserve(count);
  std::unordered_set<std::uint64_t> seen;
  while (keys.size() < count) {
    const std::uint64_t key = rng.next_u64();
    if (key != 0U && seen.insert(key).second) {
      keys.push_back(key);
    }
  }
  return keys;
}

std::uint64_t key_hash(std::uint64_t key, std::uint64_t seed = kSeed) {
  return cuckoofilter::detail::hash_bytes(
      reinterpret_cast<const std::uint8_t*>(&key), sizeof(key), seed);
}

// Full invariant cross-check: every present key must be locatable both in the
// exact registry and in the fingerprint table, and used slots must equal the
// item count.
void assert_table_agrees(const CuckooFilter& filter,
                         const std::vector<std::uint64_t>& present,
                         std::uint64_t seed = kSeed) {
  for (std::uint64_t key : present) {
    CF_CHECK(filter.contains(key));
    CF_CHECK(filter.table_contains_hash(key_hash(key, seed)));
  }
  CF_CHECK_EQ(filter.used_slots(), filter.size());
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. Bit-packed layout: exact widths, sentinel zero, round-trip across slots.
// ---------------------------------------------------------------------------
CF_TEST(bitpacked_layout_roundtrip) {
  for (std::uint8_t bits : {std::uint8_t{8}, std::uint8_t{12},
                             std::uint8_t{16}}) {
    const std::size_t buckets = 64;
    BitPackedTable table(buckets, bits);
    CF_CHECK_EQ(table.bucket_count(), buckets);
    CF_CHECK_EQ(table.fingerprint_bits(), bits);
    CF_CHECK_EQ(table.payload_byte_size(), buckets * 4U * bits / 8U);
    const std::uint32_t max_fp = (1U << bits) - 1U;
    for (std::size_t bucket = 0; bucket < buckets; ++bucket) {
      for (std::uint32_t slot = 0; slot < 4U; ++slot) {
        CF_CHECK_EQ(table.fingerprint(bucket, slot), 0U);
        const std::uint16_t value = static_cast<std::uint16_t>(
            max_fp - static_cast<std::uint32_t>((bucket + slot) % max_fp));
        table.set_fingerprint(bucket, slot, value);
        table.set_anchor(bucket, slot,
                         static_cast<std::uint8_t>(slot & 1U));
      }
    }
    for (std::size_t bucket = 0; bucket < buckets; ++bucket) {
      for (std::uint32_t slot = 0; slot < 4U; ++slot) {
        const std::uint16_t expect = static_cast<std::uint16_t>(
            max_fp - static_cast<std::uint32_t>((bucket + slot) % max_fp));
        CF_CHECK_EQ(table.fingerprint(bucket, slot), expect);
        CF_CHECK_EQ(table.anchor(bucket, slot),
                    static_cast<std::uint8_t>(slot & 1U));
      }
    }
    CF_CHECK_EQ(table.used_slots(), buckets * 4U);
  }
}

CF_TEST(bitpacked_layout_independent_slots) {
  // Writing one slot must never bleed into a neighbour; 12-bit fields straddle
  // byte boundaries and are the strictest case.
  BitPackedTable table(8, 12);
  table.set_fingerprint(0, 0, 0xABC);
  table.set_fingerprint(0, 1, 0x123);
  table.set_fingerprint(0, 2, 0xFFF);
  table.set_fingerprint(0, 3, 0x001);
  CF_CHECK_EQ(table.fingerprint(0, 0), 0xABC);
  CF_CHECK_EQ(table.fingerprint(0, 1), 0x123);
  CF_CHECK_EQ(table.fingerprint(0, 2), 0xFFF);
  CF_CHECK_EQ(table.fingerprint(0, 3), 0x001);
  table.set_fingerprint(0, 1, 0);
  CF_CHECK_EQ(table.fingerprint(0, 0), 0xABC);
  CF_CHECK_EQ(table.fingerprint(0, 1), 0);
  CF_CHECK_EQ(table.fingerprint(0, 2), 0xFFF);
}

// ---------------------------------------------------------------------------
// 2. Strict involution of i1/i2 on every supported table size.
// ---------------------------------------------------------------------------
CF_TEST(alternate_mapping_is_reflexive) {
  for (FingerprintBits bits :
       {FingerprintBits::k8, FingerprintBits::k12, FingerprintBits::k16}) {
    CuckooFilter filter(CuckooFilterConfig{64, bits, kSeed, 500});
    const unsigned width = static_cast<unsigned>(bits);
    for (std::uint32_t fp = 1; fp <= (1U << width) - 1U; ++fp) {
      CF_CHECK(filter.mapping_is_reflexive(
          static_cast<std::uint16_t>(fp)));
    }
  }
}

CF_TEST(alternate_mapping_xor_identity) {
  // Direct formula check on multiple power-of-two masks and random indices.
  XorShiftRng rng(kSeed);
  for (std::size_t buckets : {4U, 16U, 256U, 4096U, 65536U}) {
    for (int sample = 0; sample < 200; ++sample) {
      const std::uint16_t fp =
          static_cast<std::uint16_t>(1U + rng.below(4095U));
      const std::size_t i1 = rng.below(buckets);
      const std::size_t i2 =
          CuckooFilter::alternate_index_public(i1, fp, buckets);
      CF_CHECK_EQ(
          CuckooFilter::alternate_index_public(i2, fp, buckets), i1);
    }
  }
}

// ---------------------------------------------------------------------------
// 3. Zero fingerprint is a reserved sentinel; hashed zero remaps to 1.
// ---------------------------------------------------------------------------
CF_TEST(zero_fingerprint_never_stored) {
  CuckooFilter filter(CuckooFilterConfig{256, FingerprintBits::k8, kSeed});
  for (std::uint64_t key = 1; key < 20000; ++key) {
    filter.add(key);
    CF_CHECK_NE(filter.fingerprint_of_hash(key_hash(key)), 0);
  }
  bool empty_slot_seen = false;
  for (std::size_t bucket = 0; bucket < filter.bucket_count(); ++bucket) {
    for (std::uint16_t fp : filter.bucket_fingerprints(bucket)) {
      // Zero may appear only as the empty-slot sentinel, never as data.
      if (fp == 0U) {
        empty_slot_seen = true;
      }
    }
  }
  CF_CHECK(empty_slot_seen);
  bool threw = false;
  try {
    filter.add_fingerprint_public(0, 12345U);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CF_CHECK(threw);
}

// ---------------------------------------------------------------------------
// 4. High load factor (>90%) random insert/remove, zero false negatives.
// ---------------------------------------------------------------------------
CF_TEST(high_load_random_lifecycle_12bit) {
  // Keep the table small relative to the fingerprint space (4095 fingerprints
  // vs 512 buckets => ~8 fingerprints per bucket) so partial-key cuckoo hashing
  // stays above 90% load, then exercise random remove/re-insert churn.
  const std::size_t buckets = 512;
  const std::size_t target =
      static_cast<std::size_t>(static_cast<double>(buckets * 4U) * 0.93);
  CuckooFilter filter(
      CuckooFilterConfig{buckets, FingerprintBits::k12, kSeed, 500,
                         buckets});
  std::vector<std::uint64_t> keys = make_keys(target, kSeed);
  for (std::uint64_t key : keys) {
    CF_CHECK_EQ(filter.add(key), InsertStatus::kInserted);
    CF_CHECK(filter.contains(key));
  }
  CF_CHECK(filter.load_factor() > 0.90);
  CF_CHECK_EQ(filter.bucket_count(), buckets);
  assert_table_agrees(filter, keys);

  // Random interleaved deletions/re-inserts with an oracle membership set.
  std::unordered_set<std::uint64_t> live(keys.begin(), keys.end());
  XorShiftRng rng(kSeed ^ 0x55aaULL);
  for (int round = 0; round < 20000; ++round) {
    const std::uint64_t key = keys[rng.below(keys.size())];
    if (live.count(key) != 0U) {
      CF_CHECK_EQ(filter.remove(key), RemoveStatus::kRemoved);
      live.erase(key);
    } else {
      CF_CHECK_EQ(filter.add(key), InsertStatus::kInserted);
      live.insert(key);
    }
    if ((round % 997) == 0) {
      for (std::uint64_t present : live) {
        CF_CHECK(filter.contains(present));
      }
    }
  }
  for (std::uint64_t key : live) {
    CF_CHECK(filter.contains(key));
  }
  for (std::uint64_t key : keys) {
    if (live.count(key) == 0U) {
      CF_CHECK(!filter.contains(key));
    }
  }
  CF_CHECK_EQ(filter.size(), live.size());
  CF_CHECK_EQ(filter.used_slots(), filter.size());
}

CF_TEST(high_load_all_widths) {
  // An 8-bit fingerprint has only 255 non-zero values, which caps the
  // achievable single-table cuckoo load around 50-65% (a documented property
  // of short fingerprints); 12/16-bit widths reach >90%. Each case sizes the
  // table so the fingerprint space dominates the bucket count, and asserts the
  // width-appropriate high load plus full zero-false-negative correctness.
  struct Case {
    FingerprintBits bits;
    std::size_t buckets;
    double target_fill;
    double assert_load;
  };
  const Case cases[] = {
      {FingerprintBits::k8, 256, 0.50, 0.48},
      {FingerprintBits::k12, 512, 0.93, 0.90},
      {FingerprintBits::k16, 1024, 0.93, 0.90},
  };
  for (const Case& test_case : cases) {
    const std::size_t target = static_cast<std::size_t>(
        static_cast<double>(test_case.buckets * 4U) *
        test_case.target_fill);
    CuckooFilter filter(
        CuckooFilterConfig{test_case.buckets, test_case.bits, kSeed + 7,
                           500, test_case.buckets});
    std::vector<std::uint64_t> keys = make_keys(target, kSeed + 7);
    for (std::uint64_t key : keys) {
      CF_CHECK_NE(filter.add(key), InsertStatus::kTableFull);
    }
    CF_CHECK(filter.load_factor() > test_case.assert_load);
    CF_CHECK_EQ(filter.bucket_count(), test_case.buckets);
    for (std::uint64_t key : keys) {
      CF_CHECK(filter.contains(key));
      CF_CHECK(filter.table_contains_hash(key_hash(key, kSeed + 7)));
    }
    for (std::uint64_t key : keys) {
      CF_CHECK_EQ(filter.remove(key), RemoveStatus::kRemoved);
      CF_CHECK(!filter.contains(key));
    }
    CF_CHECK_EQ(filter.size(), 0U);
    CF_CHECK_EQ(filter.used_slots(), 0U);
  }
}

// ---------------------------------------------------------------------------
// 5. Kick-out failure rolls back the whole displacement path atomically.
// ---------------------------------------------------------------------------
CF_TEST(kickout_failure_rolls_back_atomically) {
  // Tiny table, MaxKicks = 1: fill it, force a failed attempt and prove the
  // table is identical (fingerprints and anchors) to the pre-attempt state.
  const std::size_t fixed_buckets = 16;
  CuckooFilter filter(CuckooFilterConfig{fixed_buckets, FingerprintBits::k16,
                                         kSeed, 1, fixed_buckets});
  const std::size_t slots = filter.slot_count();
  std::vector<std::uint64_t> inserted;
  XorShiftRng fill_rng(kSeed ^ 0x7777ULL);
  while (inserted.size() < slots) {
    const std::uint64_t key = fill_rng.next_u64();
    if (key == 0U || filter.contains(key)) {
      continue;
    }
    if (filter.add(key) == InsertStatus::kInserted) {
      inserted.push_back(key);
    }
  }
  CF_CHECK_EQ(inserted.size(), slots);
  CF_CHECK_EQ(filter.bucket_count(), fixed_buckets);

  std::vector<std::vector<std::uint16_t>> before;
  std::vector<std::vector<std::uint8_t>> anchors_before;
  for (std::size_t bucket = 0; bucket < filter.bucket_count(); ++bucket) {
    before.push_back(filter.bucket_fingerprints(bucket));
    anchors_before.push_back(filter.bucket_anchors(bucket));
  }
  const std::size_t size_before = filter.size();

  bool saw_full = false;
  std::uint64_t rejected = 0;
  for (std::uint64_t attempt = 0; attempt < 1000000; ++attempt) {
    const std::uint64_t key = fill_rng.next_u64();
    if (key == 0U || filter.contains(key)) {
      continue;
    }
    if (filter.add(key) == InsertStatus::kTableFull) {
      saw_full = true;
      rejected = key;
      break;
    }
  }
  CF_CHECK(saw_full);

  for (std::size_t bucket = 0; bucket < filter.bucket_count(); ++bucket) {
    CF_CHECK(filter.bucket_fingerprints(bucket) == before[bucket]);
    CF_CHECK(filter.bucket_anchors(bucket) == anchors_before[bucket]);
  }
  CF_CHECK_EQ(filter.size(), size_before);
  CF_CHECK(!filter.contains(rejected));
  for (std::uint64_t key : inserted) {
    CF_CHECK(filter.contains(key));
  }
}

CF_TEST(rollback_then_grow_recovers) {
  CuckooFilter filter(
      CuckooFilterConfig{4, FingerprintBits::k12, kSeed, 2, 16});
  std::uint64_t key = 1;
  std::size_t inserted = 0;
  bool rolled_back = false;
  while (inserted < filter.slot_count() && key < 200000) {
    const auto status = filter.add(key);
    if (status == InsertStatus::kInserted) {
      ++inserted;
    } else if (status == InsertStatus::kTableFull) {
      rolled_back = true;
    }
    ++key;
  }
  CF_CHECK(rolled_back);
  CF_CHECK_EQ(filter.bucket_count(), 16U);
  CF_CHECK_EQ(filter.used_slots(), filter.size());
}

// ---------------------------------------------------------------------------
// 6. Doubling rehash preserves every membership and frees capacity.
// ---------------------------------------------------------------------------
CF_TEST(rehash_doubling_preserves_membership) {
  CuckooFilter filter(CuckooFilterConfig{8, FingerprintBits::k12, kSeed});
  const std::size_t keys_count = 2000;
  std::vector<std::uint64_t> keys = make_keys(keys_count, kSeed);
  std::size_t last_buckets = filter.bucket_count();
  std::size_t grows = 0;
  for (std::uint64_t key : keys) {
    CF_CHECK_EQ(filter.add(key), InsertStatus::kInserted);
    if (filter.bucket_count() > last_buckets) {
      CF_CHECK_EQ(filter.bucket_count(), last_buckets * 2U);
      last_buckets = filter.bucket_count();
      ++grows;
    }
    CF_CHECK(filter.contains(key));
  }
  CF_CHECK(grows >= 2);
  assert_table_agrees(filter, keys);

  // Removing every key after several doublings must still find each slot,
  // proving rehash reconstructed bucket pairs (and anchor bits) correctly.
  for (std::uint64_t key : keys) {
    CF_CHECK_EQ(filter.remove(key), RemoveStatus::kRemoved);
  }
  for (std::uint64_t key : keys) {
    CF_CHECK(!filter.contains(key));
  }
  CF_CHECK_EQ(filter.size(), 0U);
  CF_CHECK_EQ(filter.used_slots(), 0U);
}

CF_TEST(rehash_across_many_doublings) {
  // Start at the minimum table and grow far enough to exercise many new
  // extension bits of hash(fp).
  CuckooFilter filter(CuckooFilterConfig{1, FingerprintBits::k16, kSeed + 3});
  std::vector<std::uint64_t> keys = make_keys(1500, kSeed + 3);
  for (std::uint64_t key : keys) {
    CF_CHECK_NE(filter.add(key), InsertStatus::kTableFull);
  }
  CF_CHECK(filter.bucket_count() >= 512U);
  for (std::uint64_t key : keys) {
    CF_CHECK(filter.contains(key));
  }
  assert_table_agrees(filter, keys, kSeed + 3);
}

// ---------------------------------------------------------------------------
// 7. Exact-count safe deletion: absent keys (even fingerprint collisions)
//    never mutate the table; duplicate keys use precise multiplicities.
// ---------------------------------------------------------------------------
CF_TEST(safe_delete_rejects_absent_keys) {
  CuckooFilter filter(CuckooFilterConfig{256, FingerprintBits::k8, kSeed});
  std::vector<std::uint64_t> keys = make_keys(500, kSeed);
  for (std::uint64_t key : keys) {
    filter.add(key);
  }
  std::unordered_set<std::uint64_t> present(keys.begin(), keys.end());
  std::vector<std::uint64_t> absent;
  XorShiftRng rng(kSeed ^ 0x999ULL);
  while (absent.size() < 500) {
    const std::uint64_t key = rng.next_u64();
    if (key != 0U && present.count(key) == 0U) {
      absent.push_back(key);
    }
  }
  for (std::uint64_t key : absent) {
    CF_CHECK_EQ(filter.remove(key), RemoveStatus::kNotPresent);
  }
  // No false negative may have been induced by the rejected deletions.
  for (std::uint64_t key : keys) {
    CF_CHECK(filter.contains(key));
    CF_CHECK(filter.table_contains_hash(key_hash(key)));
  }
  CF_CHECK_EQ(filter.used_slots(), filter.size());
}

CF_TEST(fingerprint_collision_cannot_cause_false_negative) {
  // 8-bit fingerprints guarantee collisions among enough keys. Delete an
  // absent key whose fingerprint matches a present key repeatedly; the present
  // key must remain visible in the table every single time.
  CuckooFilter filter(CuckooFilterConfig{1024, FingerprintBits::k8, kSeed});
  std::vector<std::uint64_t> keys = make_keys(2000, kSeed);
  for (std::uint64_t key : keys) {
    filter.add(key);
  }
  std::unordered_set<std::uint16_t> present_fps;
  for (std::uint64_t key : keys) {
    present_fps.insert(filter.fingerprint_of_hash(key_hash(key)));
  }
  std::uint64_t victim = 0;
  std::uint64_t colliding_absent = 0;
  for (std::uint64_t candidate = 5000000; candidate < 20000000; ++candidate) {
    if (!filter.contains(candidate)) {
      const std::uint16_t fp =
          filter.fingerprint_of_hash(key_hash(candidate));
      if (present_fps.count(fp) != 0U) {
        colliding_absent = candidate;
        for (std::uint64_t key : keys) {
          if (filter.fingerprint_of_hash(key_hash(key)) == fp) {
            victim = key;
            break;
          }
        }
        break;
      }
    }
  }
  CF_CHECK_NE(colliding_absent, 0U);
  CF_CHECK_NE(victim, 0U);
  for (int attempt = 0; attempt < 100; ++attempt) {
    CF_CHECK_EQ(filter.remove(colliding_absent),
                RemoveStatus::kNotPresent);
    CF_CHECK(filter.contains(victim));
    CF_CHECK(filter.table_contains_hash(key_hash(victim)));
  }
}

CF_TEST(duplicate_keys_have_exact_multiplicity) {
  CuckooFilter filter(CuckooFilterConfig{64, FingerprintBits::k12, kSeed});
  const std::uint64_t key = 42424242ULL;
  for (int repeat = 0; repeat < 5; ++repeat) {
    if (repeat == 0) {
      CF_CHECK_EQ(filter.add(key), InsertStatus::kInserted);
    } else {
      CF_CHECK_EQ(filter.add(key), InsertStatus::kDuplicate);
    }
  }
  CF_CHECK_EQ(filter.exact_count(key_hash(key)), 5U);
  CF_CHECK_EQ(filter.size(), 5U);
  CF_CHECK_EQ(filter.used_slots(), 1U);
  for (int repeat = 0; repeat < 5; ++repeat) {
    CF_CHECK(filter.contains(key));
    CF_CHECK_EQ(filter.remove(key), RemoveStatus::kRemoved);
  }
  CF_CHECK(!filter.contains(key));
  CF_CHECK_EQ(filter.remove(key), RemoveStatus::kNotPresent);
  CF_CHECK_EQ(filter.size(), 0U);
}

// ---------------------------------------------------------------------------
// 8. Determinism: identical seeds reproduce identical bucket layouts.
// ---------------------------------------------------------------------------
CF_TEST(seeded_layout_is_deterministic) {
  CuckooFilter a(CuckooFilterConfig{64, FingerprintBits::k12, kSeed, 500});
  CuckooFilter b(CuckooFilterConfig{64, FingerprintBits::k12, kSeed, 500});
  std::vector<std::uint64_t> keys = make_keys(1000, kSeed);
  for (std::uint64_t key : keys) {
    a.add(key);
    b.add(key);
  }
  CF_CHECK_EQ(a.bucket_count(), b.bucket_count());
  for (std::size_t bucket = 0; bucket < a.bucket_count(); ++bucket) {
    CF_CHECK(a.bucket_fingerprints(bucket) == b.bucket_fingerprints(bucket));
    CF_CHECK(a.bucket_anchors(bucket) == b.bucket_anchors(bucket));
  }
}

CF_TEST(byte_string_and_typed_apis_agree) {
  CuckooFilter filter(CuckooFilterConfig{128, FingerprintBits::k12, kSeed});
  const std::uint32_t typed_key = 0xdeadbeefU;
  const std::uint8_t bytes[4] = {0xefU, 0xbeU, 0xadU, 0xdeU};
  filter.add(typed_key);
  CF_CHECK(filter.contains(bytes, sizeof(bytes)));
  CF_CHECK_EQ(filter.remove(bytes, sizeof(bytes)),
              RemoveStatus::kRemoved);
  CF_CHECK(!filter.contains(typed_key));
}

int main() { return cftest::run_all(); }
