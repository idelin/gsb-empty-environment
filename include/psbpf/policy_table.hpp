#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "psbpf/epoch.hpp"
#include "psbpf/hash_map.hpp"
#include "psbpf/lpm_trie.hpp"
#include "psbpf/types.hpp"

namespace psbpf {

// One immutable policy generation: a per-CPU exact-match hash family plus
// IPv4/IPv6 LPM tries and an optional default decision.
class PolicyBank {
 public:
  PolicyBank(unsigned cpu_count, std::size_t hash_expected_entries)
      : cpu_count_(cpu_count),
        exact_(cpu_count, hash_expected_entries),
        lpm_v4_(IpFamily::V4),
        lpm_v6_(IpFamily::V6) {}

  unsigned cpu_count() const noexcept { return cpu_count_; }

  void clear() noexcept {
    exact_.clear();
    lpm_v4_.clear();
    lpm_v6_.clear();
    has_default_ = false;
    default_decision_ = PolicyDecision{};
  }

  bool add_cidr(const Cidr& prefix, PolicyDecision decision) {
    if (prefix.network.is_v4()) return lpm_v4_.insert(prefix, decision);
    if (prefix.network.is_v6()) return lpm_v6_.insert(prefix, decision);
    return false;
  }

  bool remove_cidr(const Cidr& prefix) noexcept {
    if (prefix.network.is_v4()) return lpm_v4_.erase(prefix);
    if (prefix.network.is_v6()) return lpm_v6_.erase(prefix);
    return false;
  }

  bool add_exact(unsigned cpu, const FlowKey& key, PolicyDecision decision) {
    return exact_.upsert(cpu, key, decision);
  }

  void set_default(PolicyDecision decision) noexcept {
    has_default_ = true;
    default_decision_ = decision;
  }

  void clear_default() noexcept {
    has_default_ = false;
    default_decision_ = PolicyDecision{};
  }

  const PolicyDecision* match_cidr(const IpAddr& address) const noexcept {
    if (address.is_v4()) return lpm_v4_.longest_match(address);
    if (address.is_v6()) return lpm_v6_.longest_match(address);
    return nullptr;
  }

  const PolicyDecision* match_exact(unsigned cpu, const FlowKey& key) const noexcept {
    return exact_.lookup(cpu, key);
  }

  // Exact per-CPU match overrides the longest CIDR match, which in turn
  // overrides the bank default. Returns nullopt when no rule matches.
  std::optional<PolicyDecision> decide(unsigned cpu, const FlowKey& key,
                                       const IpAddr& destination) const {
    if (const PolicyDecision* exact = exact_.lookup(cpu, key)) return *exact;
    if (const PolicyDecision* cidr = match_cidr(destination)) return *cidr;
    if (has_default_) return default_decision_;
    return std::nullopt;
  }

  std::size_t cidr_rule_count() const noexcept {
    return lpm_v4_.size() + lpm_v6_.size();
  }

  std::size_t exact_rule_count() const noexcept { return exact_.total_size(); }

  const LpmTrie<PolicyDecision>& lpm_v4() const noexcept { return lpm_v4_; }
  const LpmTrie<PolicyDecision>& lpm_v6() const noexcept { return lpm_v6_; }
  const PerCpuHashMap<FlowKey, PolicyDecision>& exact() const noexcept {
    return exact_;
  }

 private:
  unsigned cpu_count_;
  PerCpuHashMap<FlowKey, PolicyDecision> exact_;
  LpmTrie<PolicyDecision> lpm_v4_;
  LpmTrie<PolicyDecision> lpm_v6_;
  bool has_default_ = false;
  PolicyDecision default_decision_{};
};

// Double-buffered atomic generation policy table.
//
// Two physical Epoch slots alternate between Active and Staging. A batch is
// applied to the Staging bank while the Active epoch stays published and
// fully visible. Commit performs one seq_cst atomic pointer exchange that
// publishes the prepared epoch; the previous epoch is then recycled only
// after RcuDomain reports every reader slot quiescent.
class PolicyTable {
  struct Epoch;  // defined below; readers only hold pointers

 public:
  explicit PolicyTable(unsigned cpu_count = 4, std::size_t hash_expected = 256)
      : epochs_{std::make_unique<Epoch>(0, cpu_count, hash_expected),
                std::make_unique<Epoch>(0, cpu_count, hash_expected)} {
    active_.store(epochs_[0].get(), std::memory_order_seq_cst);
  }

  PolicyTable(const PolicyTable&) = delete;
  PolicyTable& operator=(const PolicyTable&) = delete;

  unsigned register_reader() noexcept { return rcu_.register_reader(); }
  RcuDomain& rcu() noexcept { return rcu_; }
  unsigned cpu_count() const noexcept { return epochs_[0]->bank.cpu_count(); }

  // RAII read critical section. The guard loads the active epoch exactly
  // once and pins that generation for its lifetime.
  class ReadGuard {
   public:
    ReadGuard(PolicyTable& table, unsigned reader_slot) noexcept
        : table_(&table), slot_(reader_slot), active_(true) {
      table_->rcu_.enter(slot_);
      epoch_ = table_->active_.load(std::memory_order_seq_cst);
    }

    ~ReadGuard() { release(); }

    ReadGuard(const ReadGuard&) = delete;
    ReadGuard& operator=(const ReadGuard&) = delete;

    ReadGuard(ReadGuard&& other) noexcept
        : table_(other.table_), slot_(other.slot_), epoch_(other.epoch_),
          active_(other.active_) {
      other.active_ = false;
    }

    ReadGuard& operator=(ReadGuard&& other) noexcept {
      if (this != &other) {
        release();
        table_ = other.table_;
        slot_ = other.slot_;
        epoch_ = other.epoch_;
        active_ = other.active_;
        other.active_ = false;
      }
      return *this;
    }

    void release() noexcept {
      if (!active_) return;
      table_->rcu_.leave(slot_);
      active_ = false;
    }

    const PolicyBank& bank() const noexcept { return epoch_->bank; }
    uint64_t epoch_id() const noexcept { return epoch_ != nullptr ? epoch_->id : 0; }

   private:
    PolicyTable* table_;
    unsigned slot_;
    const Epoch* epoch_ = nullptr;
    bool active_;
  };

  ReadGuard read(unsigned reader_slot) noexcept { return ReadGuard(*this, reader_slot); }

  // A staged batch. The constructor takes the writer mutex for the batch
  // lifetime so concurrent batch builders cannot interleave.
  class Batch {
   public:
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;
    Batch(Batch&&) noexcept = default;
    Batch& operator=(Batch&&) noexcept = default;

    PolicyBank& bank() noexcept { return table_->epochs_[table_->staging_idx_]->bank; }

    bool add_cidr(const Cidr& prefix, PolicyDecision decision) {
      return bank().add_cidr(prefix, decision);
    }
    bool remove_cidr(const Cidr& prefix) noexcept { return bank().remove_cidr(prefix); }
    bool add_exact(unsigned cpu, const FlowKey& key, PolicyDecision decision) {
      return bank().add_exact(cpu, key, decision);
    }
    void set_default(PolicyDecision decision) noexcept { bank().set_default(decision); }

    // Atomically publishes the staged generation and recycles the previous
    // one after the read-side grace period. Returns the new epoch id.
    uint64_t commit() {
      if (committed_ || table_ == nullptr) return 0;
      PolicyTable& table = *table_;
      Epoch* new_epoch = table.epochs_[table.staging_idx_].get();
      Epoch* old_epoch = table.epochs_[table.active_idx_].get();

      const uint64_t new_id =
          table.next_id_.fetch_add(1U, std::memory_order_relaxed) + 1U;
      new_epoch->id = new_id;

      // The single atomic generation switch: all future reads observe the
      // complete new bank; no reader can observe a partially built bank.
      table.active_.store(new_epoch, std::memory_order_seq_cst);
      table.switches_.fetch_add(1U, std::memory_order_relaxed);
      if (table.on_switch_) table.on_switch_(new_id);

      // Wait for every core still inside a critical section on the old epoch.
      table.rcu_.wait_for_quiescence();

      const uint64_t retired_id = old_epoch->id;
      old_epoch->bank.clear();
      old_epoch->id = 0;
      table.reclaims_.fetch_add(1U, std::memory_order_relaxed);
      if (table.on_reclaim_) table.on_reclaim_(retired_id);

      std::swap(table.active_idx_, table.staging_idx_);
      committed_ = true;
      return new_id;
    }

    // Discards the staged batch without publishing. The staging bank is
    // cleared by the next begin_batch() anyway.
    void abort() noexcept { committed_ = true; }

    ~Batch() {
      if (!committed_ && table_ != nullptr) {
        // Leaving the staging bank dirty is safe: begin_batch() clears it.
      }
    }

   private:
    friend class PolicyTable;
    Batch() = default;

    PolicyTable* table_ = nullptr;
    std::unique_lock<std::mutex> writer_lock_;
    bool committed_ = false;
  };

  Batch begin_batch() {
    Batch batch;
    batch.table_ = this;
    batch.writer_lock_ = std::unique_lock<std::mutex>(write_mutex_);
    Epoch* staging = epochs_[staging_idx_].get();
    staging->bank.clear();
    staging->id = 0;
    return batch;
  }

  // Convenience: build a batch via fill(PolicyBank&) and commit it.
  template <typename FillFn>
  uint64_t update_batch(FillFn&& fill) {
    Batch batch = begin_batch();
    fill(batch.bank());
    return batch.commit();
  }

  uint64_t active_epoch_id() const noexcept {
    return active_.load(std::memory_order_seq_cst)->id;
  }
  uint64_t switch_count() const noexcept {
    return switches_.load(std::memory_order_relaxed);
  }
  uint64_t reclaimed_count() const noexcept {
    return reclaims_.load(std::memory_order_relaxed);
  }

  void set_on_switch(std::function<void(uint64_t)> callback) {
    on_switch_ = std::move(callback);
  }
  void set_on_reclaim(std::function<void(uint64_t)> callback) {
    on_reclaim_ = std::move(callback);
  }

 private:
  struct Epoch {
    uint64_t id;
    PolicyBank bank;
    Epoch(uint64_t epoch_id, unsigned cpu_count, std::size_t hash_expected)
        : id(epoch_id), bank(cpu_count, hash_expected) {}
  };

  RcuDomain rcu_;
  std::mutex write_mutex_;
  std::unique_ptr<Epoch> epochs_[2];
  std::atomic<Epoch*> active_{nullptr};
  unsigned active_idx_ = 0;
  unsigned staging_idx_ = 1;
  std::atomic<uint64_t> next_id_{0};
  std::atomic<uint64_t> switches_{0};
  std::atomic<uint64_t> reclaims_{0};
  std::function<void(uint64_t)> on_switch_;
  std::function<void(uint64_t)> on_reclaim_;
};

}  // namespace psbpf
