#include "leanstore/background_maintenance.hpp"
#include "leanstore/multiway_tree.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

#define CHECK(condition)                                                         \
  do {                                                                           \
    if (!(condition)) {                                                         \
      std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ":"       \
                << __LINE__ << '\n';                                             \
      return 1;                                                                 \
    }                                                                            \
  } while (0)

#define CHECK_MSG(condition, message)                                            \
  do {                                                                           \
    if (!(condition)) {                                                         \
      std::cerr << "CHECK failed: " #condition " (" << (message) << ") at "     \
                << __FILE__ << ":" << __LINE__ << '\n';                           \
      return 1;                                                                 \
    }                                                                            \
  } while (0)

#define CHECK_EQ(actual, expected)                                               \
  do {                                                                           \
    auto check_actual_ = (actual);                                               \
    auto check_expected_ = (expected);                                           \
    if (!(check_actual_ == check_expected_)) {                                  \
      std::cerr << "CHECK_EQ failed: " #actual " != " #expected " at "           \
                << __FILE__ << ":" << __LINE__ << '\n';                           \
      return 1;                                                                 \
    }                                                                            \
  } while (0)

#define CHECK_GT(actual, expected)                                              \
  do {                                                                           \
    auto check_actual_ = (actual);                                               \
    auto check_expected_ = (expected);                                           \
    if (!(check_actual_ > check_expected_)) {                                   \
      std::cerr << "CHECK_GT failed: " #actual " > " #expected " at "           \
                << __FILE__ << ":" << __LINE__ << '\n';                           \
      return 1;                                                                 \
    }                                                                            \
  } while (0)

template <class Tree>
int checkAllKeys(Tree& tree, std::uint64_t key_count, std::uint64_t value_base) {
  for (std::uint64_t key = 0; key < key_count; ++key) {
    auto value = tree.lookup(key);
    CHECK(value.has_value());
    CHECK_EQ(*value, value_base + key);
  }
  return 0;
}

int testTaggedPointerLayout() {
  using namespace leanstore;

  static_assert(sizeof(TaggedPointer) == sizeof(std::uint64_t));
  static_assert(sizeof(SwizzleSlot) == sizeof(std::atomic<std::uint64_t>));

  const TaggedPointer pid = TaggedPointer::fromPid(0x1234ULL);
  CHECK(pid.isPid());
  CHECK(!pid.isSwizzled());
  CHECK_EQ(pid.pid(), PageId{0x1234ULL});
  CHECK_EQ(pid.bits(), kPidTagBit | PageId{0x1234ULL});

  PageFrame frame;
  const TaggedPointer swizzled = TaggedPointer::fromFrame(&frame);
  CHECK(swizzled.isSwizzled());
  CHECK(!swizzled.isPid());
  CHECK_EQ(swizzled.bits() & kPidTagBit, std::uint64_t{0});
  CHECK_EQ(swizzled.frame(), &frame);
  CHECK_EQ(swizzled.constFrame(), &frame);

  SwizzleSlot slot(PageId{42});
  CHECK(slot.tagged().isPid());
  CHECK_EQ(slot.tagged().pid(), PageId{42});
  CHECK(slot.swizzlePidToFrame(PageId{42}, frame));
  CHECK(slot.tagged().isSwizzled());
  CHECK_EQ(slot.tagged().frame(), &frame);
  CHECK(slot.unswizzleFrameToPid(frame, PageId{88}));
  CHECK(slot.tagged().isPid());
  CHECK_EQ(slot.tagged().pid(), PageId{88});

  return 0;
}

int testCoolingRevivalAndParentInvariant() {
  using namespace leanstore;
  using Tree = tree::MultiwayTree<4>;

  SimulatedDisk disk;
  BufferPoolConfig config;
  config.frame_count = 8;
  config.low_free_watermark = 2;
  config.cool_batch = 4;
  BufferPool pool(disk, config);

  constexpr std::uint64_t key_count = 12;
  constexpr std::uint64_t value_base = 1000;
  Tree tree(disk, pool, key_count, value_base);

  CHECK_EQ(checkAllKeys(tree, key_count, value_base), 0);

  PageFrame* target = tree.leafFrameForTesting(3);
  CHECK(target != nullptr);
  CHECK(target->isHot());
  CHECK_EQ(target->swizzled_children.load(), std::uint32_t{0});

  CHECK(pool.coolPage(*target));
  CHECK(target->isCool());
  CHECK_EQ(pool.coolingQueueSize(), std::size_t{1});

  SwizzleSlot* target_slot = target->parent_slot;
  CHECK(target_slot != nullptr);
  const std::uint64_t slot_bits_before_hit = target_slot->load();
  CHECK(TaggedPointer(slot_bits_before_hit).isSwizzled());
  CHECK_EQ(TaggedPointer(slot_bits_before_hit).frame(), target);

  PageFrame* root = target->parent_frame;
  CHECK(root != nullptr);
  CHECK_EQ(root->swizzled_children.load(), std::uint32_t{4});

  const auto revived_value = tree.lookup(3);
  CHECK(revived_value.has_value());
  CHECK_EQ(*revived_value, value_base + 3);

  CHECK(target->isHot());
  CHECK_EQ(pool.coolingQueueSize(), std::size_t{0});
  CHECK_EQ(pool.stats().cool_promotions, std::uint64_t{1});
  CHECK_EQ(target_slot->load(), slot_bits_before_hit);

  std::string error;
  CHECK_MSG(tree.verifyEdges(&error), error.c_str());

  // The root is a parent with four swizzled child slots and must not cool.
  CHECK(!pool.coolPage(*root));
  CHECK(root->isHot());

  const std::uint64_t leaf_keys[] = {0, 3, 6, 9};
  for (std::uint64_t key : leaf_keys) {
    PageFrame* leaf = tree.leafFrameForTesting(key);
    CHECK(leaf != nullptr);
    CHECK(pool.coolPage(*leaf));
    CHECK(pool.evictCoolingHead());
    CHECK(leaf->isEvicted());
    CHECK_EQ(leaf->pid, kInvalidPageId);
  }

  CHECK_EQ(root->swizzled_children.load(), std::uint32_t{0});
  CHECK(pool.coolPage(*root));
  CHECK(root->isCool());
  CHECK(pool.evictCoolingHead());

  CHECK(tree.rootSlot().tagged().isPid());
  CHECK_EQ(tree.rootSlot().tagged().pid(), tree.rootPid());
  CHECK_EQ(pool.freeFrames(), config.frame_count);

  CHECK_EQ(checkAllKeys(tree, key_count, value_base), 0);
  CHECK_MSG(tree.verifyEdges(&error), error.c_str());
  CHECK_MSG(pool.checkReversePointers(&error), error.c_str());
  return 0;
}

int testDirtyPageFlushedLosslessly() {
  using namespace leanstore;
  using Tree = tree::MultiwayTree<4>;

  SimulatedDisk disk;
  BufferPoolConfig config;
  config.frame_count = 12;
  config.low_free_watermark = 2;
  config.cool_batch = 2;
  BufferPool pool(disk, config);

  constexpr std::uint64_t key_count = 16;
  constexpr std::uint64_t value_base = 5000;
  Tree tree(disk, pool, key_count, value_base);
  CHECK_EQ(checkAllKeys(tree, key_count, value_base), 0);

  constexpr std::uint64_t changed_key = 7;
  constexpr std::uint64_t changed_value = 0xABCDEF012345678ULL;
  CHECK(tree.update(changed_key, changed_value));

  PageFrame* leaf = tree.leafFrameForTesting(changed_key);
  CHECK(leaf != nullptr);
  CHECK(leaf->dirty);
  const PageId leaf_pid = leaf->pid;

  CHECK(pool.coolPage(*leaf));
  CHECK(pool.evictCoolingHead());
  CHECK(leaf->isEvicted());
  CHECK_EQ(pool.stats().dirty_flushes, std::uint64_t{1});

  std::array<std::byte, kPageSize> disk_image{};
  CHECK(disk.readPage(leaf_pid, disk_image));
  Tree::PageImage persisted{};
  std::memcpy(&persisted, disk_image.data(), sizeof(persisted));

  bool found_changed_key = false;
  for (std::uint32_t index = 0; index < persisted.key_count; ++index) {
    if (persisted.keys[index] == changed_key) {
      CHECK_EQ(persisted.values[index], changed_value);
      found_changed_key = true;
    }
  }
  CHECK(found_changed_key);
  CHECK_GT(disk.writeCount(), std::uint64_t{0});

  const auto reloaded_value = tree.lookup(changed_key);
  CHECK(reloaded_value.has_value());
  CHECK_EQ(*reloaded_value, changed_value);

  for (std::uint64_t key = 0; key < key_count; ++key) {
    const auto value = tree.lookup(key);
    CHECK(value.has_value());
    if (key == changed_key) {
      CHECK_EQ(*value, changed_value);
    } else {
      CHECK_EQ(*value, value_base + key);
    }
  }

  std::string error;
  CHECK_MSG(tree.verifyEdges(&error), error.c_str());
  return 0;
}

int testHighEvictionWorkload() {
  using namespace leanstore;
  using Tree = tree::MultiwayTree<8>;

  SimulatedDisk disk;
  BufferPoolConfig config;
  config.frame_count = 24;
  config.low_free_watermark = 6;
  config.cool_batch = 3;
  BufferPool pool(disk, config);

  constexpr std::uint64_t key_count = 512;
  constexpr std::uint64_t value_base = 10000;
  Tree tree(disk, pool, key_count, value_base);

  std::vector<std::uint64_t> expected(key_count);
  for (std::uint64_t key = 0; key < key_count; ++key) {
    expected[static_cast<std::size_t>(key)] = value_base + key;
  }

  const PagePredicate leaf_predicate = [](const PageFrame& frame) {
    return Tree::isLeafFrame(frame);
  };
  Random rng(20261205ULL);
  pool.setCoolingPredicate(leaf_predicate);

  constexpr std::uint64_t operations = 3000;
  std::uint64_t updates = 0;
  for (std::uint64_t operation = 0; operation < operations; ++operation) {
    const MaintenanceResult maintenance =
        pool.maintenanceCycle(rng, leaf_predicate, 3, 1);
    (void)maintenance;

    const std::size_t key_index = rng.nextIndex(static_cast<std::size_t>(key_count));
    if ((rng.nextU64() & 1ULL) == 0) {
      const auto value = tree.lookup(static_cast<std::uint64_t>(key_index));
      CHECK(value.has_value());
      CHECK_EQ(*value, expected[key_index]);
    } else {
      const std::uint64_t new_value =
          0x9E3779B97F4A7C15ULL ^
          (operation * 0x9E3779B1ULL) ^
          static_cast<std::uint64_t>(key_index);
      CHECK(tree.update(static_cast<std::uint64_t>(key_index), new_value));
      expected[key_index] = new_value;
      ++updates;
    }
  }
  CHECK(updates > 0);

  for (std::uint64_t key = 0; key < key_count; ++key) {
    const auto value = tree.lookup(key);
    CHECK(value.has_value());
    CHECK_EQ(*value, expected[static_cast<std::size_t>(key)]);
  }

  std::string error;
  CHECK_MSG(tree.verifyEdges(&error), error.c_str());

  const std::size_t drained = pool.evictCoolingQueue();
  CHECK(drained > 0 || pool.stats().pages_evicted > 0);
  CHECK_MSG(pool.checkReversePointers(&error), error.c_str());
  CHECK_MSG(tree.verifyEdges(&error), error.c_str());

  for (std::uint64_t key = 0; key < key_count; key += 37) {
    const auto value = tree.lookup(key);
    CHECK(value.has_value());
    CHECK_EQ(*value, expected[static_cast<std::size_t>(key)]);
  }

  const PoolStats stats = pool.stats();
  std::cout << "high-eviction stats: misses=" << stats.pid_misses
            << " swizzles=" << stats.swizzles
            << " cooled=" << stats.pages_cooled
            << " evicted=" << stats.pages_evicted
            << " promotions=" << stats.cool_promotions
            << " flushes=" << stats.dirty_flushes << '\n';
  CHECK(stats.pages_evicted > 50);
  CHECK(stats.pid_misses > 100);
  return 0;
}

int testBackgroundMaintenanceThread() {
  using namespace leanstore;
  using Tree = tree::MultiwayTree<8>;

  SimulatedDisk disk;
  BufferPoolConfig config;
  config.frame_count = 18;
  config.low_free_watermark = 5;
  config.cool_batch = 3;
  BufferPool pool(disk, config);

  constexpr std::uint64_t key_count = 256;
  constexpr std::uint64_t value_base = 7000;
  Tree tree(disk, pool, key_count, value_base);

  std::vector<std::uint64_t> expected(key_count);
  for (std::uint64_t key = 0; key < key_count; ++key) {
    expected[static_cast<std::size_t>(key)] = value_base + key;
  }

  const PagePredicate leaf_predicate = [](const PageFrame& frame) {
    return Tree::isLeafFrame(frame);
  };
  pool.setCoolingPredicate(leaf_predicate);
  BackgroundMaintenance background(pool, leaf_predicate, 0x12345678ULL,
                                   std::chrono::milliseconds(1));
  background.start();
  CHECK(background.running());

  Random rng(0xABCDEFULL);
  for (std::uint64_t operation = 0; operation < 1000; ++operation) {
    const std::size_t key_index = rng.nextIndex(static_cast<std::size_t>(key_count));
    if ((rng.nextU64() & 1ULL) == 0) {
      const auto value = tree.lookup(static_cast<std::uint64_t>(key_index));
      CHECK(value.has_value());
      CHECK_EQ(*value, expected[key_index]);
    } else {
      const std::uint64_t new_value =
          value_base + operation * 37ULL + static_cast<std::uint64_t>(key_index);
      CHECK(tree.update(static_cast<std::uint64_t>(key_index), new_value));
      expected[key_index] = new_value;
    }
  }

  background.stop();
  CHECK(!background.running());

  for (std::uint64_t key = 0; key < key_count; ++key) {
    const auto value = tree.lookup(key);
    CHECK(value.has_value());
    CHECK_EQ(*value, expected[static_cast<std::size_t>(key)]);
  }

  std::string error;
  CHECK_MSG(tree.verifyEdges(&error), error.c_str());
  CHECK_MSG(pool.checkReversePointers(&error), error.c_str());
  CHECK(pool.stats().pages_evicted > 10);
  return 0;
}

}  // namespace

int main() {
  struct TestCase {
    const char* name;
    int (*function)();
  };

  const TestCase tests[] = {
      {"tagged-pointer-layout", testTaggedPointerLayout},
      {"cooling-revival-parent-invariant", testCoolingRevivalAndParentInvariant},
      {"dirty-page-flush-lossless", testDirtyPageFlushedLosslessly},
      {"high-eviction-multiway-workload", testHighEvictionWorkload},
      {"background-maintenance-thread", testBackgroundMaintenanceThread},
  };

  int failures = 0;
  for (const TestCase& test : tests) {
    std::cout << "[ RUN      ] " << test.name << '\n';
    int result = 0;
    try {
      result = test.function();
    } catch (const std::exception& exception) {
      std::cerr << "[ EXCEPTION ] " << test.name << ": " << exception.what()
                << '\n';
      result = 2;
    }
    if (result == 0) {
      std::cout << "[       OK ] " << test.name << '\n';
    } else {
      std::cerr << "[  FAILED  ] " << test.name << " (result=" << result
                << ")\n";
      ++failures;
    }
  }

  if (failures == 0) {
    std::cout << "All LeanStore pointer-swizzling tests passed\n";
    return 0;
  }
  std::cerr << failures << " test(s) failed\n";
  return 1;
}
