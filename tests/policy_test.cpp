#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include <psbpf/psbpf.hpp>

#include "test_util.hpp"

using namespace psbpf;
using namespace psbpf_test;

namespace {

void test_flat_hash_map() {
  FlatHashMap<uint32_t, uint64_t> map(16);
  for (uint32_t i = 0; i < 1000U; ++i) {
    PSBPF_CHECK(map.upsert(i, static_cast<uint64_t>(i) * 7ULL));
  }
  PSBPF_CHECK_EQ(map.size(), 1000U);
  for (uint32_t i = 0; i < 1000U; ++i) {
    const uint64_t* value = map.find(i);
    PSBPF_CHECK(value != nullptr);
    if (value != nullptr) PSBPF_CHECK_EQ(*value, static_cast<uint64_t>(i) * 7ULL);
  }

  PSBPF_CHECK(!map.upsert(5U, 42ULL));  // update existing
  PSBPF_CHECK_EQ(*map.find(5U), 42ULL);

  PSBPF_CHECK(map.erase(7U));
  PSBPF_CHECK(map.find(7U) == nullptr);
  PSBPF_CHECK_EQ(map.size(), 999U);
  PSBPF_CHECK(!map.erase(7U));

  // Force several rehash rounds and tombstone reuse.
  for (uint32_t i = 1000U; i < 4000U; ++i) map.upsert(i, static_cast<uint64_t>(i));
  PSBPF_CHECK_EQ(map.size(), 3999U);
  for (uint32_t i = 0; i < 4000U; ++i) {
    if (i == 7U) {
      PSBPF_CHECK(map.find(i) == nullptr);  // erased earlier
    } else {
      PSBPF_CHECK(map.find(i) != nullptr);
    }
  }

  map.clear();
  PSBPF_CHECK_EQ(map.size(), 0U);
  PSBPF_CHECK(map.find(1U) == nullptr);
}

void test_per_cpu_hash_sharding() {
  PerCpuHashMap<FlowKey, PolicyDecision, FlowKeyHash> per_cpu(4, 64);
  const FlowKey key0 = FlowKey::tcp_v4("10.0.0.1", 1234, "10.0.0.2", 80);
  const FlowKey key1 = FlowKey::tcp_v4("10.0.0.1", 1234, "10.0.0.3", 80);
  PSBPF_CHECK(key0 != key1);
  PSBPF_CHECK(FlowKeyHash{}(key0) == FlowKeyHash{}(key0));

  PSBPF_CHECK(per_cpu.upsert(0U, key0, PolicyDecision::allow(11)));
  PSBPF_CHECK(per_cpu.upsert(1U, key1, PolicyDecision::deny(22)));

  const PolicyDecision* on_cpu0 = per_cpu.lookup(0U, key0);
  PSBPF_CHECK(on_cpu0 != nullptr);
  if (on_cpu0 != nullptr) PSBPF_CHECK_EQ(on_cpu0->rule_id, 11ULL);
  PSBPF_CHECK(per_cpu.lookup(0U, key1) == nullptr);  // shard isolation
  const PolicyDecision* on_cpu1 = per_cpu.lookup(1U, key1);
  PSBPF_CHECK(on_cpu1 != nullptr);
  if (on_cpu1 != nullptr) PSBPF_CHECK(on_cpu1->action == PolicyAction::Deny);
  PSBPF_CHECK(per_cpu.lookup(2U, key0) == nullptr);
  PSBPF_CHECK(!per_cpu.upsert(99U, key0, PolicyDecision::allow(1)));
  PSBPF_CHECK_EQ(per_cpu.total_size(), 2U);
  PSBPF_CHECK(per_cpu.map_info().type == BpfMapType::PerCpuHash);
}

void test_batch_invisible_before_commit() {
  PolicyTable table(4, 64);
  const unsigned reader = table.register_reader();
  PSBPF_CHECK(reader != RcuDomain::kInvalidSlot);

  {
    PolicyTable::ReadGuard guard = table.read(reader);
    PSBPF_CHECK_EQ(guard.epoch_id(), 0ULL);
  }

  PolicyTable::Batch batch = table.begin_batch();
  const std::optional<Cidr> cidr = Cidr::parse("10.0.0.0/8");
  PSBPF_CHECK(cidr.has_value());
  PSBPF_CHECK(batch.add_cidr(*cidr, PolicyDecision::deny(42)));
  const FlowKey flow = FlowKey::tcp_v4("192.168.1.1", 1000, "192.168.1.2", 80);
  PSBPF_CHECK(batch.add_exact(0U, flow, PolicyDecision::allow(7)));

  // Staging writes must be completely invisible to active readers.
  {
    PolicyTable::ReadGuard guard = table.read(reader);
    PSBPF_CHECK_EQ(guard.epoch_id(), 0ULL);
    const IpAddr probe = *parse_ipv4("10.1.2.3");
    PSBPF_CHECK(guard.bank().match_cidr(probe) == nullptr);
    PSBPF_CHECK(guard.bank().match_exact(0U, flow) == nullptr);
  }

  const uint64_t new_id = batch.commit();
  PSBPF_CHECK_EQ(new_id, 1ULL);
  PSBPF_CHECK_EQ(table.active_epoch_id(), 1ULL);
  PSBPF_CHECK_EQ(table.switch_count(), 1ULL);
  PSBPF_CHECK_EQ(table.reclaimed_count(), 1ULL);  // epoch 0 recycled

  {
    PolicyTable::ReadGuard guard = table.read(reader);
    PSBPF_CHECK_EQ(guard.epoch_id(), 1ULL);
    const IpAddr probe = *parse_ipv4("10.1.2.3");
    const PolicyDecision* cidr_decision = guard.bank().match_cidr(probe);
    PSBPF_CHECK(cidr_decision != nullptr);
    if (cidr_decision != nullptr) PSBPF_CHECK_EQ(cidr_decision->rule_id, 42ULL);
    const PolicyDecision* exact_decision = guard.bank().match_exact(0U, flow);
    PSBPF_CHECK(exact_decision != nullptr);
    if (exact_decision != nullptr) PSBPF_CHECK_EQ(exact_decision->rule_id, 7ULL);
  }
}

void test_old_generation_reclaimed_after_reader_exit() {
  PolicyTable table(2, 64);
  const unsigned pinned_slot = table.register_reader();
  const unsigned fresh_slot = table.register_reader();
  PSBPF_CHECK(pinned_slot != RcuDomain::kInvalidSlot);
  PSBPF_CHECK(fresh_slot != RcuDomain::kInvalidSlot);

  table.update_batch([](PolicyBank& bank) {
    const Cidr cidr = *Cidr::parse("10.0.0.0/8");
    bank.add_cidr(cidr, PolicyDecision::allow(1));
  });
  PSBPF_CHECK_EQ(table.active_epoch_id(), 1ULL);
  PSBPF_CHECK_EQ(table.reclaimed_count(), 1ULL);

  const IpAddr probe = *parse_ipv4("10.20.30.40");

  // Pin generation 1 inside a long-lived reader critical section.
  std::unique_ptr<PolicyTable::ReadGuard> pinned =
      std::make_unique<PolicyTable::ReadGuard>(table, pinned_slot);
  PSBPF_CHECK_EQ(pinned->epoch_id(), 1ULL);
  PSBPF_CHECK_EQ(pinned->bank().match_cidr(probe)->rule_id, 1ULL);

  std::atomic<bool> committer_done{false};
  std::thread committer([&] {
    table.update_batch([](PolicyBank& bank) {
      const Cidr cidr = *Cidr::parse("10.0.0.0/8");
      bank.add_cidr(cidr, PolicyDecision::deny(2));
    });
    committer_done.store(true, std::memory_order_release);
  });

  const auto wait_until = [](std::atomic<bool>& flag, bool value,
                            std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (flag.load(std::memory_order_acquire) != value &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return flag.load(std::memory_order_acquire) == value;
  };

  // Wait until the atomic switch for generation 2 has been published.
  const auto switch_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (table.switch_count() < 2ULL &&
         std::chrono::steady_clock::now() < switch_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  PSBPF_CHECK_EQ(table.switch_count(), 2ULL);
  std::this_thread::sleep_for(std::chrono::milliseconds(80));

  // The pinned reader prevents recycling of generation 1.
  PSBPF_CHECK_EQ(table.reclaimed_count(), 1ULL);
  PSBPF_CHECK(!committer_done.load(std::memory_order_acquire));

  // New readers immediately see generation 2: the switch is a single atomic
  // publication and takes effect for all new critical sections.
  {
    PolicyTable::ReadGuard fresh(table, fresh_slot);
    PSBPF_CHECK_EQ(fresh.epoch_id(), 2ULL);
    const PolicyDecision* decision = fresh.bank().match_cidr(probe);
    PSBPF_CHECK(decision != nullptr);
    if (decision != nullptr) PSBPF_CHECK_EQ(decision->rule_id, 2ULL);
  }

  // The pinned guard still observes the old generation.
  PSBPF_CHECK_EQ(pinned->bank().match_cidr(probe)->rule_id, 1ULL);

  // Exiting the old critical section completes the grace period.
  pinned.reset();
  PSBPF_CHECK(wait_until(committer_done, true, std::chrono::seconds(10)));
  committer.join();
  PSBPF_CHECK_EQ(table.reclaimed_count(), 2ULL);

  // The active generation remains readable after the old bank is recycled.
  {
    PolicyTable::ReadGuard guard(table, pinned_slot);
    PSBPF_CHECK_EQ(guard.epoch_id(), 2ULL);
    PSBPF_CHECK_EQ(guard.bank().match_cidr(probe)->rule_id, 2ULL);
  }
}

void test_switch_callbacks_and_default_decision() {
  PolicyTable table(2, 64);
  std::atomic<uint64_t> switch_events{0};
  std::atomic<uint64_t> reclaim_events{0};
  std::atomic<uint64_t> last_reclaimed{999};
  table.set_on_switch([&](uint64_t) {
    switch_events.fetch_add(1, std::memory_order_relaxed);
  });
  table.set_on_reclaim([&](uint64_t id) {
    reclaim_events.fetch_add(1, std::memory_order_relaxed);
    last_reclaimed.store(id, std::memory_order_relaxed);
  });

  table.update_batch([](PolicyBank& bank) {
    bank.set_default(PolicyDecision::allow(1));
  });
  table.update_batch([](PolicyBank& bank) {
    bank.set_default(PolicyDecision::deny(2));
  });

  PSBPF_CHECK_EQ(switch_events.load(), 2ULL);
  PSBPF_CHECK_EQ(reclaim_events.load(), 2ULL);
  PSBPF_CHECK_EQ(last_reclaimed.load(), 1ULL);

  const unsigned reader = table.register_reader();
  PolicyTable::ReadGuard guard = table.read(reader);
  const FlowKey flow = FlowKey::v4(0x08080808U, 0x01010101U, 1234, 80, 6);
  const IpAddr destination = *parse_ipv4("8.8.8.8");
  const std::optional<PolicyDecision> decision = guard.bank().decide(0U, flow, destination);
  PSBPF_CHECK(decision.has_value());
  if (decision.has_value()) {
    PSBPF_CHECK(decision->action == PolicyAction::Deny);
    PSBPF_CHECK_EQ(decision->rule_id, 2ULL);
  }
}

void test_concurrent_switch_atomicity() {
  constexpr unsigned kReaders = 6;
  constexpr uint64_t kGenerations = 80;
  PolicyTable table(kReaders + 2U, 128);
  std::vector<unsigned> slots(kReaders);
  for (unsigned& slot : slots) slot = table.register_reader();

  std::atomic<unsigned> violations{0};
  std::atomic<uint64_t> query_count{0};
  std::atomic<bool> stop{false};

  auto marker_address = [](uint64_t generation) noexcept {
    IpAddr address{};
    address.family = IpFamily::V4;
    address.bytes[0] = 10;
    address.bytes[1] = static_cast<uint8_t>(generation & 0xFFU);
    address.bytes[2] = 0;
    address.bytes[3] = 7;
    return address;
  };

  std::thread writer([&] {
    for (uint64_t generation = 1; generation <= kGenerations; ++generation) {
      table.update_batch([&](PolicyBank& bank) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "10.%llu.0.0/16",
                      static_cast<unsigned long long>(generation));
        const std::optional<Cidr> cidr = Cidr::parse(buffer);
        PSBPF_CHECK(cidr.has_value());
        bank.add_cidr(*cidr, PolicyDecision::allow(generation,
                                                   static_cast<uint32_t>(generation)));
        const FlowKey flow = FlowKey::v4(0x0A000001U, 0x0A000002U,
                                          static_cast<uint16_t>(1000U + generation),
                                          80, 6);
        bank.add_exact(static_cast<unsigned>(generation % table.cpu_count()),
                       flow, PolicyDecision::rate_limit(generation));
      });
    }
    stop.store(true, std::memory_order_release);
  });

  std::vector<std::thread> readers;
  readers.reserve(kReaders);
  for (unsigned reader_index = 0; reader_index < kReaders; ++reader_index) {
    readers.emplace_back([&, reader_index] {
      const unsigned slot = slots[reader_index];
      while (!stop.load(std::memory_order_acquire)) {
        PolicyTable::ReadGuard guard = table.read(slot);
        const uint64_t epoch = guard.epoch_id();
        query_count.fetch_add(1, std::memory_order_relaxed);
        if (epoch == 0) continue;
        const IpAddr probe = marker_address(epoch);
        const PolicyDecision* decision = guard.bank().match_cidr(probe);
        // A guard pins one epoch; every lookup inside it must agree with the
        // epoch identity. A mixed-generation read would violate this.
        if (decision == nullptr || decision->rule_id != epoch) {
          violations.fetch_add(1, std::memory_order_relaxed);
        }
        // A second lookup through the same guard must be stable.
        const PolicyDecision* again = guard.bank().match_cidr(probe);
        if (again == nullptr || again->rule_id != epoch) {
          violations.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }

  writer.join();
  for (std::thread& reader : readers) reader.join();

  PSBPF_CHECK_EQ(violations.load(std::memory_order_relaxed), 0U);
  PSBPF_CHECK(query_count.load(std::memory_order_relaxed) > 1000ULL);
  PSBPF_CHECK_EQ(table.active_epoch_id(), kGenerations);
  PSBPF_CHECK_EQ(table.switch_count(), kGenerations);
  PSBPF_CHECK_EQ(table.reclaimed_count(), kGenerations);

  PolicyTable::ReadGuard final_guard = table.read(slots[0]);
  const PolicyDecision* final_decision =
      final_guard.bank().match_cidr(marker_address(kGenerations));
  PSBPF_CHECK(final_decision != nullptr);
  if (final_decision != nullptr) {
    PSBPF_CHECK_EQ(final_decision->rule_id, kGenerations);
    PSBPF_CHECK(final_decision->action == PolicyAction::Allow);
  }
}

}  // namespace

PSBPF_TEST_MAIN(
    "policy-table",
    {"flat-hash-map", test_flat_hash_map},
    {"per-cpu-hash-sharding", test_per_cpu_hash_sharding},
    {"batch-invisible-before-commit", test_batch_invisible_before_commit},
    {"old-generation-reclaimed-after-reader-exit",
     test_old_generation_reclaimed_after_reader_exit},
    {"switch-callbacks-and-default", test_switch_callbacks_and_default_decision},
    {"concurrent-switch-atomicity", test_concurrent_switch_atomicity})
