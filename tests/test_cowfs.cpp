#include <cowfs/cowfs.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void report_failure(const char* expression, const char* file, int line) {
  std::cerr << file << ":" << line << ": check failed: " << expression << "\n";
  ++failures;
}

#define CHECK(expression)                                                   \
  do {                                                                      \
    if (!(expression)) {                                                    \
      report_failure(#expression, __FILE__, __LINE__);                      \
    }                                                                       \
  } while (false)

#define REQUIRE(expression)                                                 \
  do {                                                                      \
    if (!(expression)) {                                                    \
      report_failure(#expression, __FILE__, __LINE__);                      \
      return;                                                               \
    }                                                                       \
  } while (false)

void write_u32_le(std::vector<uint8_t>& bytes, std::size_t offset,
                  uint32_t value) {
  for (uint32_t index = 0U; index < 4U; ++index) {
    bytes[offset + index] =
        static_cast<uint8_t>((value >> (index * 8U)) & 0xFFU);
  }
}

void write_u64_le(std::vector<uint8_t>& bytes, std::size_t offset,
                  uint64_t value) {
  for (uint32_t index = 0U; index < 8U; ++index) {
    bytes[offset + index] =
        static_cast<uint8_t>((value >> (index * 8U)) & 0xFFU);
  }
}

std::shared_ptr<cowfs::MemoryBlockDevice> make_device() {
  return std::make_shared<cowfs::MemoryBlockDevice>(4096U, 4096U);
}

void test_crc32c_and_node_codec() {
  const char* check = "123456789";
  CHECK(cowfs::crc32c(check, std::strlen(check)) == 0xE3069283U);

  cowfs::Node node;
  node.generation = 7U;
  node.level = 0U;
  node.items.push_back(cowfs::NodeItem{1U, 11U, 0U});
  node.items.push_back(cowfs::NodeItem{4U, 44U, 0U});
  node.items.push_back(cowfs::NodeItem{9U, 99U, 0U});

  auto serialized = node.serialize(4096U);
  REQUIRE(serialized.ok());
  auto decoded = cowfs::Node::deserialize(serialized.value(), 7U);
  REQUIRE(decoded.ok());
  CHECK(decoded.value().generation == 7U);
  CHECK(decoded.value().items.size() == 3U);
  CHECK(decoded.value().items[2].value == 99U);

  std::vector<uint8_t> bit_flipped = serialized.value();
  bit_flipped[100U] ^= 0x40U;
  auto crc_rejected = cowfs::Node::deserialize(bit_flipped, 7U);
  REQUIRE(!crc_rejected.ok());
  CHECK(crc_rejected.status().code == cowfs::Error::CORRUPT_BLOCK);

  std::vector<uint8_t> generation_changed = serialized.value();
  write_u64_le(generation_changed, 8U, 8U);
  write_u32_le(generation_changed, generation_changed.size() - 4U,
               cowfs::crc32c(generation_changed.data(),
                             generation_changed.size() - 4U));
  auto generation_rejected =
      cowfs::Node::deserialize(generation_changed, 7U);
  REQUIRE(!generation_rejected.ok());
  CHECK(generation_rejected.status().code == cowfs::Error::CORRUPT_BLOCK);
}

void test_btree_upsert_and_reopen() {
  auto device = make_device();
  auto created = cowfs::CowFilesystem::format(device);
  REQUIRE(created.ok());
  auto filesystem = std::move(created.value());

  std::map<uint64_t, uint64_t> expected;
  auto begun = filesystem->begin_transaction();
  REQUIRE(begun.ok());
  for (uint64_t index = 0U; index < 1200U; ++index) {
    const uint64_t key = (index * 733U) % 1200U;
    const uint64_t value = key * 17U + 3U;
    auto status = filesystem->put(key, value);
    REQUIRE(status.ok());
    expected[key] = value;
  }
  auto committed = filesystem->commit();
  REQUIRE(committed.ok());

  for (const auto& entry : expected) {
    auto value = filesystem->get(entry.first);
    REQUIRE(value.ok());
    CHECK(value.value() == entry.second);
  }

  const std::vector<cowfs::NodeItem> items = filesystem->items();
  REQUIRE(items.size() == expected.size());
  for (std::size_t index = 0U; index < items.size(); ++index) {
    CHECK(items[index].key == static_cast<uint64_t>(index));
    CHECK(items[index].value == items[index].key * 17U + 3U);
  }

  auto audit = filesystem->audit();
  REQUIRE(audit.ok());
  CHECK(audit.value().ok);

  auto reopened = cowfs::CowFilesystem::open(device);
  REQUIRE(reopened.ok());
  for (const auto& entry : expected) {
    auto value = reopened.value()->get(entry.first);
    REQUIRE(value.ok());
    CHECK(value.value() == entry.second);
  }
  auto reopened_audit = reopened.value()->audit();
  REQUIRE(reopened_audit.ok());
  CHECK(reopened_audit.value().ok);
}

void test_same_transaction_cow_reuse() {
  auto device = make_device();
  auto created = cowfs::CowFilesystem::format(device);
  REQUIRE(created.ok());
  auto filesystem = std::move(created.value());

  const uint64_t allocations_before = filesystem->stats().allocation_events;
  auto begun = filesystem->begin_transaction();
  REQUIRE(begun.ok());
  CHECK(begun.value() == 2U);
  REQUIRE(filesystem->put(10U, 100U).ok());
  const uint64_t allocations_after_first =
      filesystem->stats().allocation_events;
  CHECK(allocations_after_first == allocations_before + 1U);
  REQUIRE(filesystem->put(20U, 200U).ok());
  CHECK(filesystem->stats().allocation_events == allocations_after_first);
  CHECK(filesystem->stats().deferred_frees >= 1U);
  REQUIRE(filesystem->commit().ok());

  CHECK(filesystem->generation() == 2U);
  auto value = filesystem->get(20U);
  REQUIRE(value.ok());
  CHECK(value.value() == 200U);

  const uint64_t old_root = filesystem->root_id();
  auto second = filesystem->begin_transaction();
  REQUIRE(second.ok());
  REQUIRE(filesystem->put(10U, 101U).ok());
  REQUIRE(filesystem->put(30U, 300U).ok());
  REQUIRE(filesystem->commit().ok());
  CHECK(filesystem->root_id() != old_root);
  CHECK(filesystem->generation() == 3U);

  auto audit = filesystem->audit();
  REQUIRE(audit.ok());
  CHECK(audit.value().ok);
}

void test_snapshot_generations_and_refcounts() {
  auto device = make_device();
  auto created = cowfs::CowFilesystem::format(device);
  REQUIRE(created.ok());
  auto filesystem = std::move(created.value());

  auto begun = filesystem->begin_transaction();
  REQUIRE(begun.ok());
  for (uint64_t key = 0U; key < 240U; ++key) {
    REQUIRE(filesystem->put(key, key * 10U).ok());
  }
  REQUIRE(filesystem->commit().ok());

  std::map<uint64_t, uint64_t> snapshot_one_view;
  for (uint64_t key = 0U; key < 240U; ++key) {
    snapshot_one_view[key] = key * 10U;
  }

  const uint64_t allocations_before_snapshot =
      filesystem->stats().allocation_events;
  auto snapshot_one = filesystem->create_snapshot();
  REQUIRE(snapshot_one.ok());
  CHECK(filesystem->stats().allocation_events == allocations_before_snapshot);
  CHECK(filesystem->physical_refcount(filesystem->root_id()) == 2U);

  REQUIRE(filesystem->begin_transaction().ok());
  for (uint64_t key = 0U; key < 80U; ++key) {
    REQUIRE(filesystem->put(key, 1000U + key).ok());
  }
  REQUIRE(filesystem->commit().ok());
  for (const auto& entry : snapshot_one_view) {
    auto value = filesystem->get_snapshot(snapshot_one.value(), entry.first);
    REQUIRE(value.ok());
    CHECK(value.value() == entry.second);
  }

  std::map<uint64_t, uint64_t> current_view;
  auto snapshot_two = filesystem->create_snapshot();
  REQUIRE(snapshot_two.ok());
  CHECK(filesystem->physical_refcount(filesystem->root_id()) == 2U);
  for (uint64_t key = 0U; key < 240U; ++key) {
    auto value = filesystem->get_snapshot(snapshot_two.value(), key);
    REQUIRE(value.ok());
    current_view[key] = value.value();
  }

  REQUIRE(filesystem->begin_snapshot_transaction(snapshot_one.value()).ok());
  for (uint64_t key = 0U; key < 120U; ++key) {
    REQUIRE(filesystem->put(key, 5000U + key).ok());
  }
  REQUIRE(filesystem->commit().ok());
  for (uint64_t key = 0U; key < 240U; ++key) {
    auto old_value =
        filesystem->get_snapshot(snapshot_one.value(), key);
    REQUIRE(old_value.ok());
    const uint64_t expected =
        key < 120U ? 5000U + key : key * 10U;
    CHECK(old_value.value() == expected);

    auto current_snapshot =
        filesystem->get_snapshot(snapshot_two.value(), key);
    REQUIRE(current_snapshot.ok());
    CHECK(current_snapshot.value() == current_view[key]);
  }

  auto audit = filesystem->audit();
  REQUIRE(audit.ok());
  CHECK(audit.value().ok);
  CHECK(filesystem->stats().used_blocks + filesystem->stats().free_blocks ==
        filesystem->block_count());

  auto reopened = cowfs::CowFilesystem::open(device);
  REQUIRE(reopened.ok());
  for (uint64_t key = 0U; key < 240U; ++key) {
    auto old_value =
        reopened.value()->get_snapshot(snapshot_one.value(), key);
    REQUIRE(old_value.ok());
    const uint64_t expected =
        key < 120U ? 5000U + key : key * 10U;
    CHECK(old_value.value() == expected);
  }
  auto reopened_audit = reopened.value()->audit();
  REQUIRE(reopened_audit.ok());
  CHECK(reopened_audit.value().ok);

  REQUIRE(filesystem->drop_snapshot(snapshot_two.value()).ok());
  auto remaining = filesystem->get_snapshot(snapshot_one.value(), 0U);
  REQUIRE(remaining.ok());
  CHECK(remaining.value() == 5000U);
  auto after_drop_audit = filesystem->audit();
  REQUIRE(after_drop_audit.ok());
  CHECK(after_drop_audit.value().ok);
}

void test_bit_flip_and_generation_rejection() {
  {
    auto device = make_device();
    auto created = cowfs::CowFilesystem::format(device);
    REQUIRE(created.ok());
    auto filesystem = std::move(created.value());
    REQUIRE(filesystem->insert(42U, 4242U).ok());

    auto leaf = filesystem->leaf_block_for_key(42U);
    REQUIRE(leaf.ok());
    REQUIRE(device->flip_bit(leaf.value(), 200U * 8U + 3U).ok());
    auto value = filesystem->get(42U);
    REQUIRE(!value.ok());
    CHECK(value.status().code == cowfs::Error::CORRUPT_BLOCK);
  }

  {
    auto device = make_device();
    auto created = cowfs::CowFilesystem::format(device);
    REQUIRE(created.ok());
    auto filesystem = std::move(created.value());
    REQUIRE(filesystem->insert(9U, 90U).ok());

    auto leaf = filesystem->leaf_block_for_key(9U);
    REQUIRE(leaf.ok());
    auto raw = device->read_block(leaf.value());
    REQUIRE(raw.ok());
    auto decoded = cowfs::Node::deserialize(raw.value());
    REQUIRE(decoded.ok());
    cowfs::Node changed = std::move(decoded.value());
    changed.generation += 1000U;
    auto serialized = changed.serialize(4096U);
    REQUIRE(serialized.ok());
    REQUIRE(device->write_block(leaf.value(), serialized.value()).ok());

    auto value = filesystem->get(9U);
    REQUIRE(!value.ok());
    CHECK(value.status().code == cowfs::Error::CORRUPT_BLOCK);
  }
}

void test_power_loss_before_superblock() {
  auto device = make_device();
  auto created = cowfs::CowFilesystem::format(device);
  REQUIRE(created.ok());
  auto filesystem = std::move(created.value());
  REQUIRE(filesystem->insert(1U, 100U).ok());
  auto snapshot = filesystem->create_snapshot();
  REQUIRE(snapshot.ok());

  const auto baseline_stats = filesystem->stats();
  const uint64_t baseline_generation = filesystem->generation();

  auto begun = filesystem->begin_transaction();
  REQUIRE(begun.ok());
  for (uint64_t key = 0U; key < 300U; ++key) {
    REQUIRE(filesystem->put(key, 9000U + key).ok());
  }
  REQUIRE(filesystem->stats().pending_allocations > 0U);
  REQUIRE(filesystem->prepare().ok());
  CHECK(filesystem->transaction_prepared());

  auto recovered = cowfs::CowFilesystem::open(device);
  REQUIRE(recovered.ok());
  auto old_value = recovered.value()->get(1U);
  REQUIRE(old_value.ok());
  CHECK(old_value.value() == 100U);
  auto absent = recovered.value()->get(299U);
  CHECK(!absent.ok());
  CHECK(absent.status().code == cowfs::Error::NOT_FOUND);
  CHECK(recovered.value()->generation() == baseline_generation);
  CHECK(recovered.value()->stats().used_blocks == baseline_stats.used_blocks);
  CHECK(recovered.value()->stats().free_blocks == baseline_stats.free_blocks);
  auto old_snapshot =
      recovered.value()->get_snapshot(snapshot.value(), 1U);
  REQUIRE(old_snapshot.ok());
  CHECK(old_snapshot.value() == 100U);
  auto audit = recovered.value()->audit();
  REQUIRE(audit.ok());
  CHECK(audit.value().ok);
}

void test_erase_cow_and_snapshot_isolation() {
  auto device = make_device();
  auto created = cowfs::CowFilesystem::format(device);
  REQUIRE(created.ok());
  auto filesystem = std::move(created.value());

  REQUIRE(filesystem->begin_transaction().ok());
  for (uint64_t key = 0U; key < 600U; ++key) {
    REQUIRE(filesystem->put(key, key + 1000U).ok());
  }
  REQUIRE(filesystem->commit().ok());

  auto snapshot = filesystem->create_snapshot();
  REQUIRE(snapshot.ok());
  std::map<uint64_t, uint64_t> expected;
  for (uint64_t key = 0U; key < 600U; ++key) {
    expected[key] = key + 1000U;
  }

  REQUIRE(filesystem->begin_transaction().ok());
  for (uint64_t key = 0U; key < 600U; key += 3U) {
    REQUIRE(filesystem->erase(key).ok());
    expected.erase(key);
  }
  REQUIRE(filesystem->commit().ok());

  for (uint64_t key = 0U; key < 600U; ++key) {
    auto value = filesystem->get(key);
    if (expected.count(key) != 0U) {
      REQUIRE(value.ok());
      CHECK(value.value() == expected[key]);
    } else {
      CHECK(!value.ok());
      CHECK(value.status().code == cowfs::Error::NOT_FOUND);
      auto old_value = filesystem->get_snapshot(snapshot.value(), key);
      REQUIRE(old_value.ok());
      CHECK(old_value.value() == key + 1000U);
    }
  }
  auto audit = filesystem->audit();
  REQUIRE(audit.ok());
  CHECK(audit.value().ok);

  REQUIRE(filesystem->begin_transaction().ok());
  for (uint64_t key = 0U; key < 600U; ++key) {
    if (expected.count(key) != 0U) {
      REQUIRE(filesystem->erase(key).ok());
    }
  }
  REQUIRE(filesystem->commit().ok());
  CHECK(filesystem->items().empty());
  auto empty_audit = filesystem->audit();
  REQUIRE(empty_audit.ok());
  CHECK(empty_audit.value().ok);

  REQUIRE(filesystem->insert(77U, 7777U).ok());
  auto restored = filesystem->get(77U);
  REQUIRE(restored.ok());
  CHECK(restored.value() == 7777U);
}

void test_snapshot_ids_grow_beyond_live_limit() {
  auto device = make_device();
  auto created = cowfs::CowFilesystem::format(device);
  REQUIRE(created.ok());
  auto filesystem = std::move(created.value());
  REQUIRE(filesystem->insert(7U, 70U).ok());

  for (uint64_t iteration = 0U; iteration < 80U; ++iteration) {
    auto snapshot = filesystem->create_snapshot();
    REQUIRE(snapshot.ok());
    REQUIRE(filesystem->drop_snapshot(snapshot.value()).ok());
  }
  auto final_snapshot = filesystem->create_snapshot();
  REQUIRE(final_snapshot.ok());
  CHECK(final_snapshot.value() > 64U);

  auto reopened = cowfs::CowFilesystem::open(device);
  REQUIRE(reopened.ok());
  auto value = reopened.value()->get_snapshot(final_snapshot.value(), 7U);
  REQUIRE(value.ok());
  CHECK(value.value() == 70U);
  auto audit = reopened.value()->audit();
  REQUIRE(audit.ok());
  CHECK(audit.value().ok);
}

}  // namespace

int main() {
  test_crc32c_and_node_codec();
  test_btree_upsert_and_reopen();
  test_same_transaction_cow_reuse();
  test_snapshot_generations_and_refcounts();
  test_bit_flip_and_generation_rejection();
  test_power_loss_before_superblock();
  test_erase_cow_and_snapshot_isolation();
  test_snapshot_ids_grow_beyond_live_limit();

  if (failures != 0) {
    std::cerr << failures << " test check(s) failed\n";
    return 1;
  }
  std::cout << "all cowfs tests passed\n";
  return 0;
}
