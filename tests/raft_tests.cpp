#include "raft/raft.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& message) {
  throw std::runtime_error(message);
}

void require(bool condition, const std::string& message) {
  if (!condition) {
    fail(message);
  }
}

std::vector<std::uint8_t> bytes_of(const std::string& text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::string string_of(const std::vector<std::uint8_t>& bytes) {
  return std::string(bytes.begin(), bytes.end());
}

std::uint64_t next_random(std::uint64_t& state) {
  state ^= state << 13U;
  state ^= state >> 7U;
  state ^= state << 17U;
  if (state == 0) {
    state = 0x9e3779b97f4a7c15ULL;
  }
  return state;
}

struct AppliedRecord {
  raft::Term term = 0;
  raft::EntryType type = raft::EntryType::Normal;
  std::vector<std::uint8_t> payload;
  raft::Membership membership;
};

struct NetworkOptions {
  std::uint32_t loss_percent = 0;
  std::uint32_t duplicate_percent = 0;
  std::uint64_t min_delay = 1;
  std::uint64_t max_delay = 4;
};

class Simulator {
 public:
  Simulator(std::vector<raft::NodeId> node_ids,
            raft::Membership initial_membership, raft::Options options,
            NetworkOptions network, std::uint64_t seed)
      : node_ids_(std::move(node_ids)),
        initial_membership_(std::move(initial_membership)),
        options_(options),
        network_(network),
        rng_(seed == 0 ? 0x123456789abcdefULL : seed) {
    for (raft::NodeId id : node_ids_) {
      Runtime runtime;
      runtime.id = id;
      runtime.alive = true;
      runtime.generation = 1;
      runtime.node = std::make_unique<raft::RaftNode>(
          id, initial_membership_, options_);
      runtimes_.push_back(std::move(runtime));
    }
  }

  void step(std::uint64_t count = 1) {
    for (std::uint64_t iteration = 0; iteration < count; ++iteration) {
      tick_ += 1U;
      for (Runtime& runtime : runtimes_) {
        if (!runtime.alive || runtime.node == nullptr) {
          continue;
        }
        raft::StepResult result = runtime.node->Tick();
        ingest(runtime, std::move(result));
      }
      deliver_due();
      check_invariants();
    }
  }

  void run_until(const std::function<bool()>& predicate,
                 std::uint64_t maximum_ticks, const std::string& description) {
    for (std::uint64_t i = 0; i < maximum_ticks; ++i) {
      if (predicate()) {
        return;
      }
      step();
    }
    if (!predicate()) {
      fail("timeout waiting for " + description);
    }
  }

  raft::NodeId wait_for_leader(std::uint64_t maximum_ticks) {
    raft::NodeId found = 0;
    run_until(
        [&]() {
          found = current_leader();
          return found != 0;
        },
        maximum_ticks, "leader election");
    return found;
  }

  raft::NodeId current_leader() const {
    raft::NodeId candidate = 0;
    raft::Term best_term = 0;
    for (const Runtime& runtime : runtimes_) {
      if (!runtime.alive || runtime.node == nullptr) {
        continue;
      }
      if (runtime.node->role() == raft::Role::Leader) {
        if (candidate == 0 || runtime.node->term() > best_term) {
          candidate = runtime.id;
          best_term = runtime.node->term();
        }
      }
    }
    return candidate;
  }

  raft::RaftNode& node(raft::NodeId id) {
    Runtime& runtime = find(id);
    require(runtime.alive && runtime.node != nullptr,
            "node is not running");
    return *runtime.node;
  }

  const raft::RaftNode& node(raft::NodeId id) const {
    const Runtime& runtime = find(id);
    require(runtime.alive && runtime.node != nullptr,
            "node is not running");
    return *runtime.node;
  }

  bool alive(raft::NodeId id) const { return find(id).alive; }

  void crash(raft::NodeId id) {
    Runtime& runtime = find(id);
    runtime.alive = false;
    runtime.node.reset();
  }

  void restart(raft::NodeId id) {
    Runtime& runtime = find(id);
    runtime.generation += 1U;
    runtime.alive = true;
    runtime.node = std::make_unique<raft::RaftNode>(
        id, initial_membership_, options_, runtime.persisted);
  }

  void set_partition(const std::vector<std::vector<raft::NodeId>>& groups) {
    blocked_.clear();
    for (std::size_t left = 0; left < groups.size(); ++left) {
      for (std::size_t right = left + 1U; right < groups.size(); ++right) {
        for (raft::NodeId first : groups[left]) {
          for (raft::NodeId second : groups[right]) {
            blocked_.insert(pair_key(first, second));
            blocked_.insert(pair_key(second, first));
          }
        }
      }
    }
  }

  void connect_all() { blocked_.clear(); }

  bool connected(raft::NodeId first, raft::NodeId second) const {
    return blocked_.count(pair_key(first, second)) == 0U;
  }

  void propose(raft::NodeId leader, const std::string& command) {
    raft::ProposalResult proposal =
        node(leader).Propose(bytes_of(command));
    require(proposal.accepted, "proposal rejected: " + proposal.error);
    Runtime& runtime = find(leader);
    ingest(runtime, std::move(proposal.step));
  }

  raft::ProposalResult propose_config(
      raft::NodeId leader, const std::vector<raft::NodeId>& voters) {
    raft::Config config;
    config.voters = voters;
    raft::ProposalResult proposal =
        node(leader).ProposeConfigChange(config);
    if (proposal.accepted) {
      Runtime& runtime = find(leader);
      ingest(runtime, std::move(proposal.step));
    }
    return proposal;
  }

  void create_snapshot(raft::NodeId id,
                       const std::vector<std::uint8_t>& data) {
    raft::StepResult result = node(id).CreateSnapshot(data);
    Runtime& runtime = find(id);
    ingest(runtime, std::move(result));
  }

  void issue_read(raft::NodeId id, std::uint64_t read_id) {
    raft::StepResult result = node(id).Read(read_id);
    Runtime& runtime = find(id);
    ingest(runtime, std::move(result));
  }

  void advance_apply(raft::NodeId id, raft::Index index) {
    raft::StepResult result = node(id).AdvanceApply(index);
    Runtime& runtime = find(id);
    for (raft::ReadResult& read : result.reads) {
      runtime.read_results.push_back(std::move(read));
    }
  }

  std::optional<raft::ReadResult> read_result(raft::NodeId id,
                                              std::uint64_t read_id) const {
    const Runtime& runtime = find(id);
    for (const raft::ReadResult& read : runtime.read_results) {
      if (read.id == read_id) {
        return read;
      }
    }
    return std::nullopt;
  }

  std::uint64_t snapshot_chunk_count() const {
    return snapshot_chunk_count_;
  }

  std::uint64_t tick() const { return tick_; }
  void set_auto_apply(bool enabled) { auto_apply_ = enabled; }

  const std::map<raft::Index, AppliedRecord>& applied(
      raft::NodeId id) const {
    return find(id).applied_by_index;
  }

 private:
  struct Runtime {
    raft::NodeId id = 0;
    bool alive = false;
    std::uint64_t generation = 0;
    std::unique_ptr<raft::RaftNode> node;
    raft::PersistentState persisted;
    std::map<raft::Index, AppliedRecord> applied_by_index;
    std::vector<raft::ReadResult> read_results;
  };

  struct Packet {
    std::uint64_t due = 0;
    std::uint64_t sequence = 0;
    raft::NodeId from = 0;
    raft::NodeId to = 0;
    std::uint64_t target_generation = 0;
    raft::Message message;
  };

  struct PacketOrder {
    bool operator()(const Packet& left, const Packet& right) const {
      if (left.due != right.due) {
        return left.due > right.due;
      }
      return left.sequence > right.sequence;
    }
  };

  static std::pair<raft::NodeId, raft::NodeId> pair_key(
      raft::NodeId first, raft::NodeId second) {
    return std::make_pair(first, second);
  }

  Runtime& find(raft::NodeId id) {
    for (Runtime& runtime : runtimes_) {
      if (runtime.id == id) {
        return runtime;
      }
    }
    fail("unknown node");
  }

  const Runtime& find(raft::NodeId id) const {
    for (const Runtime& runtime : runtimes_) {
      if (runtime.id == id) {
        return runtime;
      }
    }
    fail("unknown node");
  }

  bool probability(std::uint32_t percent) {
    return next_random(rng_) % 100U < percent;
  }

  void ingest(Runtime& runtime, raft::StepResult result) {
    for (const raft::PersistOp& operation : result.persist) {
      apply_persist(runtime.persisted, operation);
    }
    for (const raft::AppliedEntry& applied : result.applied) {
      AppliedRecord record;
      record.term = applied.term;
      record.type = applied.type;
      record.payload = applied.payload;
      record.membership = applied.membership;
      runtime.applied_by_index[applied.index] = record;
    }
    for (raft::ReadResult& read : result.reads) {
      runtime.read_results.push_back(std::move(read));
    }
    if (runtime.alive && runtime.node != nullptr) {
      for (raft::Message& message : result.messages) {
        schedule(runtime, std::move(message));
      }
      if (auto_apply_) {
        raft::StepResult apply_result =
            runtime.node->AdvanceApply(runtime.node->commit_index());
        for (raft::ReadResult& read : apply_result.reads) {
          runtime.read_results.push_back(std::move(read));
        }
      }
    }
  }

  static void apply_persist(raft::PersistentState& state,
                            const raft::PersistOp& operation) {
    switch (operation.kind) {
      case raft::PersistKind::HardState:
        state.hard_state = operation.hard_state;
        break;
      case raft::PersistKind::AppendLog:
        for (const raft::LogEntry& entry : operation.entries) {
          state.log.push_back(entry);
        }
        std::sort(state.log.begin(), state.log.end(),
                  [](const raft::LogEntry& left,
                     const raft::LogEntry& right) {
                    return left.index < right.index;
                  });
        break;
      case raft::PersistKind::TruncateLog:
        state.log.erase(
            std::remove_if(state.log.begin(), state.log.end(),
                           [&](const raft::LogEntry& entry) {
                             return entry.index >= operation.index;
                           }),
            state.log.end());
        break;
      case raft::PersistKind::SaveSnapshot:
        state.snapshot = operation.snapshot;
        break;
      case raft::PersistKind::ResetLog:
        state.log.erase(
            std::remove_if(state.log.begin(), state.log.end(),
                           [&](const raft::LogEntry& entry) {
                             return entry.index <= operation.index;
                           }),
            state.log.end());
        break;
    }
  }

  void schedule(Runtime& runtime, raft::Message message) {
    if (probability(network_.loss_percent)) {
      return;
    }
    std::uint64_t span =
        network_.max_delay - network_.min_delay + 1U;
    std::uint64_t delay =
        network_.min_delay + next_random(rng_) % span;
    enqueue(runtime, message, delay);
    if (probability(network_.duplicate_percent)) {
      std::uint64_t duplicate_delay =
          network_.min_delay + next_random(rng_) % span;
      enqueue(runtime, message, duplicate_delay);
    }
  }

  void enqueue(Runtime& runtime, const raft::Message& message,
               std::uint64_t delay) {
    const Runtime& target = find(message.to);
    Packet packet;
    packet.due = tick_ + delay;
    packet.sequence = rng_counter_;
    rng_counter_ += 1U;
    packet.from = runtime.id;
    packet.to = message.to;
    packet.target_generation = target.generation;
    packet.message = message;
    queue_.push(std::move(packet));
  }

  void deliver_due() {
    while (!queue_.empty() && queue_.top().due <= tick_) {
      Packet packet = queue_.top();
      queue_.pop();
      Runtime& target = find(packet.to);
      if (!target.alive || target.node == nullptr ||
          target.generation != packet.target_generation ||
          !connected(packet.from, packet.to)) {
        continue;
      }
      if (packet.message.type == raft::MessageType::InstallSnapshot) {
        snapshot_chunk_count_ += 1U;
      }
      raft::StepResult result = target.node->Receive(packet.message);
      ingest(target, std::move(result));
    }
  }

  static std::optional<raft::Term> term_at(const Runtime& runtime,
                                           raft::Index index) {
    const raft::RaftNode& node = *runtime.node;
    if (index <= node.snapshot().last_included_index) {
      if (index == node.snapshot().last_included_index) {
        return node.snapshot().last_included_term;
      }
      return std::nullopt;
    }
    const std::vector<raft::LogEntry>& log = node.log_entries();
    const raft::Index first = node.snapshot().last_included_index + 1U;
    const std::uint64_t offset = index - first;
    if (offset >= static_cast<std::uint64_t>(log.size())) {
      return std::nullopt;
    }
    return log.at(static_cast<std::size_t>(offset)).term;
  }

  void check_invariants() {
    for (const Runtime& runtime : runtimes_) {
      if (!runtime.alive || runtime.node == nullptr) {
        continue;
      }
      if (runtime.node->role() == raft::Role::Leader) {
        raft::Term term = runtime.node->term();
        auto iterator = leader_by_term_.find(term);
        if (iterator != leader_by_term_.end() &&
            iterator->second != runtime.id) {
          fail("Election Safety violated: two leaders in one term");
        }
        leader_by_term_[term] = runtime.id;
      }
    }

    for (std::size_t left = 0; left < runtimes_.size(); ++left) {
      for (std::size_t right = left + 1U; right < runtimes_.size();
           ++right) {
        const Runtime& first = runtimes_[left];
        const Runtime& second = runtimes_[right];
        if (!first.alive || !second.alive || first.node == nullptr ||
            second.node == nullptr) {
          continue;
        }
        raft::Index start = std::max(
            first.node->snapshot().last_included_index,
            second.node->snapshot().last_included_index);
        start = std::max(start, static_cast<raft::Index>(1));
        raft::Index end =
            std::min(first.node->last_index(), second.node->last_index());
        const raft::Index committed_prefix =
            std::min(first.node->commit_index(),
                     second.node->commit_index());
        for (raft::Index index = start; index <= end; ++index) {
          auto first_term = term_at(first, index);
          auto second_term = term_at(second, index);
          if (!first_term.has_value() || !second_term.has_value()) {
            continue;
          }
          if (index <= committed_prefix && *first_term != *second_term) {
            fail("committed logs diverge at index " +
                 std::to_string(index));
          }
          if (*first_term == *second_term && index > start) {
            auto previous_first = term_at(first, index - 1U);
            auto previous_second = term_at(second, index - 1U);
            if (previous_first.has_value() &&
                previous_second.has_value() &&
                *previous_first != *previous_second) {
              fail("Log Matching violated at index " +
                   std::to_string(index));
            }
          }
        }
      }
    }

    std::map<raft::Index, AppliedRecord> first_applied;
    for (const Runtime& runtime : runtimes_) {
      for (const auto& item : runtime.applied_by_index) {
        auto iterator = first_applied.find(item.first);
        if (iterator == first_applied.end()) {
          first_applied[item.first] = item.second;
          continue;
        }
        if (iterator->second.term != item.second.term ||
            iterator->second.type != item.second.type ||
            iterator->second.payload != item.second.payload) {
          fail("State Machine Safety violated at index " +
               std::to_string(item.first));
        }
      }
    }
  }

  std::vector<raft::NodeId> node_ids_;
  raft::Membership initial_membership_;
  raft::Options options_;
  NetworkOptions network_;
  std::uint64_t rng_ = 1;
  std::uint64_t tick_ = 0;
  std::uint64_t rng_counter_ = 1;
  std::vector<Runtime> runtimes_;
  std::set<std::pair<raft::NodeId, raft::NodeId>> blocked_;
  std::priority_queue<Packet, std::vector<Packet>, PacketOrder> queue_;
  std::map<raft::Term, raft::NodeId> leader_by_term_;
  bool auto_apply_ = true;
  std::uint64_t snapshot_chunk_count_ = 0;
};

raft::Options fast_options(std::uint64_t seed) {
  raft::Options options;
  options.heartbeat_interval = 5;
  options.election_timeout_min = 15;
  options.election_timeout_max = 30;
  options.snapshot_chunk_size = 8;
  options.random_seed = seed;
  return options;
}

raft::Membership membership(std::vector<raft::NodeId> voters) {
  raft::Config config;
  config.voters = std::move(voters);
  return raft::Membership::simple(std::move(config));
}

std::vector<raft::NodeId> other_nodes(raft::NodeId skipped) {
  std::vector<raft::NodeId> result;
  for (raft::NodeId id : {1U, 2U, 3U}) {
    if (id != skipped) {
      result.push_back(id);
    }
  }
  return result;
}

void test_election_replication_and_readindex() {
  Simulator sim({1, 2, 3}, membership({1, 2, 3}), fast_options(10),
                NetworkOptions{}, 1);
  raft::NodeId leader = sim.wait_for_leader(200);
  require(leader != 0, "no leader elected");

  sim.propose(leader, "alpha");
  sim.propose(leader, "beta");
  sim.propose(leader, "gamma");
  sim.run_until(
      [&]() {
        raft::NodeId current = sim.current_leader();
        return current == leader && sim.node(leader).commit_index() >= 3 &&
               sim.node(1).commit_index() >= 3 &&
               sim.node(2).commit_index() >= 3 &&
               sim.node(3).commit_index() >= 3;
      },
      100, "three command commits");

  for (raft::NodeId id : {1U, 2U, 3U}) {
    require(sim.applied(id).count(3) != 0U, "entry was not applied");
    require(string_of(sim.applied(id).at(3).payload) == "gamma",
            "wrong applied command");
  }

  sim.issue_read(leader, 700);
  sim.run_until(
      [&]() {
        auto result = sim.read_result(leader, 700);
        return result.has_value() && result->success;
      },
      30, "linearizable read");
  auto read = sim.read_result(leader, 700);
  require(read.has_value() && read->index >= 3U,
          "read index did not cover committed entries");

  sim.set_partition({{leader}, other_nodes(leader)});
  sim.step(5);
  sim.issue_read(leader, 701);
  sim.step(40);
  auto isolated_read = sim.read_result(leader, 701);
  require(!isolated_read.has_value() || !isolated_read->success,
          "leader confirmed a read without a quorum");

  sim.connect_all();
  sim.run_until(
      [&]() {
        return sim.current_leader() != 0;
      },
      80, "leader after healing");
  sim.step(20);
  raft::NodeId healed_leader = sim.current_leader();
  if (healed_leader != leader) {
    auto result = sim.read_result(leader, 701);
    require(result.has_value() && !result->success,
            "removed leader did not fail its pending read");
    sim.issue_read(healed_leader, 702);
    sim.run_until(
        [&]() {
          auto read_result = sim.read_result(healed_leader, 702);
          return read_result.has_value() && read_result->success;
        },
        60, "read on healed leader");
  } else {
    sim.run_until(
        [&]() {
          auto result = sim.read_result(leader, 701);
          return result.has_value() && result->success;
        },
        40, "read after healing");
  }
}

void test_single_node_cluster() {
  Simulator sim({1}, membership({1}), fast_options(12),
                NetworkOptions{}, 11);
  raft::NodeId leader = sim.wait_for_leader(100);
  sim.propose(leader, "solo");
  sim.run_until(
      [&]() {
        return sim.node(leader).commit_index() == 1U;
      },
      20, "single-node commit");
  require(sim.applied(1).count(1) != 0U,
          "single-node command was not applied");
  sim.issue_read(leader, 1);
  require(sim.read_result(leader, 1).has_value(),
          "single-node read did not complete");

  sim.create_snapshot(leader, bytes_of("single-snapshot"));
  require(sim.node(leader).snapshot().last_included_index == 1U,
          "single-node snapshot was not created");
  sim.propose(leader, "solo-2");
  sim.run_until(
      [&]() {
        return sim.node(leader).commit_index() == 2U;
      },
      20, "single-node commit after snapshot");
}

void test_read_waits_for_apply_index() {
  Simulator sim({1, 2, 3}, membership({1, 2, 3}), fast_options(15),
                NetworkOptions{}, 1);
  raft::NodeId leader = sim.wait_for_leader(200);
  sim.set_auto_apply(false);
  sim.propose(leader, "await-apply");
  raft::Index committed = sim.node(leader).last_index();
  sim.run_until(
      [&]() {
        return sim.node(leader).commit_index() >= committed;
      },
      100, "commit without application");
  sim.issue_read(leader, 800);
  sim.step(40);
  auto before_apply = sim.read_result(leader, 800);
  require(!before_apply.has_value() || !before_apply->success,
          "read completed before applyIndex caught up");
  sim.advance_apply(leader, committed);
  auto after_apply = sim.read_result(leader, 800);
  require(after_apply.has_value() && after_apply->success,
          "read did not complete after applyIndex advanced");
  require(after_apply->index == committed,
          "read index differs from the captured commit index");
}

void test_prevote_prevents_term_inflation() {
  Simulator sim({1, 2, 3}, membership({1, 2, 3}), fast_options(20),
                NetworkOptions{}, 2);
  raft::NodeId leader = sim.wait_for_leader(200);
  raft::Term initial_term = sim.node(leader).term();
  require(initial_term > 0U, "leader has an invalid term");

  raft::NodeId isolated = leader == 1 ? 2U : 1U;
  std::vector<std::vector<raft::NodeId>> groups(2);
  groups[0].push_back(isolated);
  for (raft::NodeId id : {1U, 2U, 3U}) {
    if (id != isolated) {
      groups[1].push_back(id);
    }
  }
  sim.set_partition(groups);
  sim.step(200);
  require(sim.node(isolated).term() <= initial_term,
          "pre-vote allowed a partitioned node to inflate its term");

  sim.connect_all();
  sim.step(50);
  require(sim.current_leader() != 0,
          "cluster lost its leader after healing");
  require(sim.node(isolated).term() <= initial_term + 1U,
          "healing caused unnecessary term inflation");
}

void test_conflict_fast_backoff() {
  Simulator sim({1, 2, 3}, membership({1, 2, 3}), fast_options(30),
                NetworkOptions{}, 3);
  raft::NodeId old_leader = sim.wait_for_leader(200);
  sim.propose(old_leader, "base");
  sim.run_until(
      [&]() {
        return sim.node(old_leader).commit_index() >= 1U &&
               sim.node(1).commit_index() >= 1U &&
               sim.node(2).commit_index() >= 1U &&
               sim.node(3).commit_index() >= 1U;
      },
      100, "base commit");

  std::vector<raft::NodeId> majority;
  for (raft::NodeId id : {1U, 2U, 3U}) {
    if (id != old_leader) {
      majority.push_back(id);
    }
  }
  sim.set_partition({{old_leader}, majority});
  sim.step(8);
  sim.propose(old_leader, "stale");
  raft::Index stale_index = sim.node(old_leader).last_index();
  raft::Term stale_term = sim.node(old_leader).term();

  raft::NodeId new_leader = 0;
  sim.run_until(
      [&]() {
        new_leader = sim.current_leader();
        return new_leader != 0 && new_leader != old_leader &&
               sim.node(new_leader).term() > stale_term;
      },
      200, "new leader in majority partition");
  sim.propose(new_leader, "replacement");
  raft::Index replacement_index = sim.node(new_leader).last_index();
  require(replacement_index == stale_index,
          "test did not create a same-index conflict");
  sim.run_until(
      [&]() {
        raft::NodeId current = sim.current_leader();
        return current == new_leader &&
               sim.node(new_leader).commit_index() >= replacement_index;
      },
      100, "replacement commit");

  sim.connect_all();
  sim.run_until(
      [&]() {
        return sim.node(old_leader).commit_index() >= replacement_index &&
               sim.node(old_leader).last_index() >= replacement_index;
      },
      200, "old leader catch-up");
  require(string_of(sim.applied(old_leader).at(replacement_index).payload) ==
              "replacement",
          "conflicting stale entry was not rolled back");
  require(sim.node(old_leader).term() > stale_term,
          "old leader failed to step down after observing a higher term");
}

void test_conflict_hint_generation() {
  raft::Options options = fast_options(35);
  raft::Membership config = membership({1, 2, 3});
  raft::PersistentState persisted;
  persisted.hard_state.term = 1;
  raft::LogEntry first;
  first.index = 1;
  first.term = 1;
  raft::LogEntry second;
  second.index = 2;
  second.term = 2;
  raft::LogEntry third;
  third.index = 3;
  third.term = 2;
  persisted.log = {first, second, third};
  raft::RaftNode follower(2, config, options, persisted);

  raft::Message append;
  append.type = raft::MessageType::AppendEntries;
  append.from = 1;
  append.to = 2;
  append.term = 3;
  append.prev_log_index = 3;
  append.prev_log_term = 4;
  raft::StepResult result = follower.Receive(append);
  require(result.messages.size() == 1U,
          "follower did not answer a conflicting append");
  const raft::Message& response = result.messages.front();
  require(response.type == raft::MessageType::AppendEntriesResponse &&
              !response.success,
          "conflicting append was accepted");
  require(response.conflict_term == 2U && response.conflict_index == 2U,
          "wrong ConflictTerm/ConflictIndex pair");

  append.prev_log_index = 8;
  append.prev_log_term = 4;
  result = follower.Receive(append);
  require(result.messages.size() == 1U,
          "follower did not answer an append beyond its log");
  require(!result.messages.front().success &&
              result.messages.front().conflict_term == 0U &&
              result.messages.front().conflict_index == 4U,
          "wrong conflict index for a short log");
}

void test_snapshot_install_discards_suffix() {
  raft::Options options = fast_options(36);
  raft::Membership config = membership({1, 2, 3});
  raft::PersistentState persisted;
  persisted.hard_state.term = 1;
  for (raft::Index index = 1; index <= 8; ++index) {
    raft::LogEntry entry;
    entry.index = index;
    entry.term = 1;
    persisted.log.push_back(entry);
  }
  raft::RaftNode follower(2, config, options, persisted);

  raft::Message install;
  install.type = raft::MessageType::InstallSnapshot;
  install.from = 1;
  install.to = 2;
  install.term = 2;
  install.snapshot_index = 5;
  install.snapshot_term = 2;
  install.snapshot_membership = config;
  install.offset = 0;
  install.total_size = 0;
  raft::StepResult result = follower.Receive(install);
  require(result.messages.size() == 1U &&
              result.messages.front().success,
          "empty chunked snapshot was not accepted");
  require(follower.snapshot().last_included_index == 5U,
          "snapshot index was not adopted");
  require(follower.last_index() == 5U &&
              follower.log_entries().empty(),
          "post-snapshot log suffix survived installation");
  bool saw_save = false;
  bool saw_prefix_reset = false;
  bool saw_suffix_truncate = false;
  for (const raft::PersistOp& operation : result.persist) {
    if (operation.kind == raft::PersistKind::SaveSnapshot) {
      saw_save = true;
    }
    if (operation.kind == raft::PersistKind::ResetLog &&
        operation.index == 5U) {
      saw_prefix_reset = true;
    }
    if (operation.kind == raft::PersistKind::TruncateLog &&
        operation.index == 6U) {
      saw_suffix_truncate = true;
    }
  }
  require(saw_save && saw_prefix_reset && saw_suffix_truncate,
          "snapshot install did not emit complete persistence work");
}

void test_snapshot_behind_commit_is_ignored() {
  raft::Options options = fast_options(37);
  raft::Membership config = membership({1, 2, 3});
  raft::PersistentState persisted;
  persisted.hard_state.term = 1;
  persisted.hard_state.commit_index = 5;
  for (raft::Index index = 1; index <= 8; ++index) {
    raft::LogEntry entry;
    entry.index = index;
    entry.term = 1;
    persisted.log.push_back(entry);
  }
  raft::RaftNode follower(2, config, options, persisted);

  raft::Message install;
  install.type = raft::MessageType::InstallSnapshot;
  install.from = 1;
  install.to = 2;
  install.term = 2;
  install.snapshot_index = 3;
  install.snapshot_term = 2;
  install.snapshot_membership = config;
  install.offset = 0;
  install.total_size = 0;
  raft::StepResult result = follower.Receive(install);
  require(result.messages.size() == 1U &&
              result.messages.front().success,
          "stale snapshot was rejected instead of acknowledged");
  require(follower.snapshot().last_included_index == 0U,
          "stale snapshot replaced newer committed state");
  require(follower.last_index() == 8U &&
              follower.commit_index() == 5U,
          "stale snapshot destroyed the follower's committed log");
}

void test_snapshot_stream_install() {
  Simulator sim({1, 2, 3}, membership({1, 2, 3}), fast_options(40),
                NetworkOptions{}, 4);
  raft::NodeId leader = sim.wait_for_leader(200);
  for (int i = 0; i < 20; ++i) {
    sim.propose(leader, "pre-" + std::to_string(i));
  }
  sim.run_until(
      [&]() {
        return sim.node(leader).commit_index() >=
               sim.node(leader).last_index();
      },
      200, "pre-snapshot commits");

  raft::NodeId lagging = leader == 1 ? 2U : 1U;
  std::vector<raft::NodeId> others;
  for (raft::NodeId id : {1U, 2U, 3U}) {
    if (id != lagging) {
      others.push_back(id);
    }
  }
  sim.set_partition({{lagging}, others});
  sim.step(20);
  for (int i = 0; i < 30; ++i) {
    sim.propose(leader, "post-" + std::to_string(i));
  }
  sim.run_until(
      [&]() {
        return sim.node(leader).commit_index() >=
               sim.node(leader).last_index();
      },
      200, "post-partition commits");

  std::vector<std::uint8_t> snapshot_data;
  for (int i = 0; i < 101; ++i) {
    snapshot_data.push_back(static_cast<std::uint8_t>(i % 251));
  }
  sim.create_snapshot(leader, snapshot_data);
  raft::Index snapshot_index = sim.node(leader).snapshot().last_included_index;
  require(snapshot_index > 0U, "snapshot was not created");

  sim.connect_all();
  sim.run_until(
      [&]() {
        return sim.node(lagging).snapshot().last_included_index >=
               snapshot_index;
      },
      300, "streamed snapshot install");
  require(sim.snapshot_chunk_count() >= 10U,
          "snapshot was not streamed in multiple chunks");
  require(sim.node(lagging).snapshot().data.size() == 101U,
          "snapshot data was not installed intact");
  require(sim.node(lagging).commit_index() >= snapshot_index,
          "snapshot index did not advance commit");
  for (const raft::LogEntry& entry : sim.node(lagging).log_entries()) {
    require(entry.index > snapshot_index,
            "snapshot installation did not truncate old log entries");
  }

  sim.propose(leader, "after-snapshot");
  raft::Index final_index = sim.node(leader).last_index();
  sim.run_until(
      [&]() {
        return sim.node(lagging).last_index() >= final_index &&
               sim.node(lagging).commit_index() >= final_index;
      },
      200, "post-snapshot replication");

  sim.crash(lagging);
  sim.restart(lagging);
  require(sim.node(lagging).snapshot().last_included_index >= snapshot_index,
          "restart did not restore the persisted snapshot");
  require(sim.node(lagging).snapshot().data.size() == 101U,
          "restart lost snapshot payload");
  sim.propose(leader, "after-restart");
  raft::Index restart_index = sim.node(leader).last_index();
  sim.run_until(
      [&]() {
        return sim.node(lagging).commit_index() >= restart_index;
      },
      200, "replication after restart");
}

void test_joint_quorum_and_leader_removal() {
  Simulator sim({1, 2, 3, 4, 5}, membership({1, 2, 3}),
                fast_options(50), NetworkOptions{}, 5);
  raft::NodeId leader = sim.wait_for_leader(200);
  std::vector<raft::NodeId> target = {3U, 4U, 5U};
  if (leader == 3) {
    target = {1U, 4U, 5U};
  }

  raft::ProposalResult change = sim.propose_config(leader, target);
  require(change.accepted, "joint configuration proposal failed");
  raft::Index joint_index = change.index;
  require(sim.node(leader).has_pending_config_change(),
          "joint configuration should be pending");
  raft::ProposalResult second =
      sim.propose_config(leader, {1U, 2U, 3U, 4U});
  require(!second.accepted,
          "a second configuration change was accepted while one was pending");

  std::vector<std::vector<raft::NodeId>> isolated;
  for (raft::NodeId id : {1U, 2U, 3U, 4U, 5U}) {
    isolated.push_back({id});
  }
  sim.set_partition(isolated);
  sim.step(30);
  require(sim.node(leader).commit_index() < joint_index,
          "joint configuration committed without any quorum");

  raft::NodeId old_peer = leader == 2 ? 1U : 2U;
  if (std::find(target.begin(), target.end(), old_peer) != target.end()) {
    old_peer = leader == 1 ? 2U : 3U;
  }
  sim.set_partition({{leader, old_peer}, {target.at(0), target.at(1)},
                     {target.at(2)}});
  sim.step(80);
  require(sim.node(leader).commit_index() < joint_index,
          "joint configuration ignored the new-configuration majority");

  sim.set_partition({{leader, old_peer, target.at(0), target.at(1)},
                     {target.at(2)}});
  raft::NodeId new_leader = 0;
  sim.run_until(
      [&]() {
        new_leader = sim.current_leader();
        return new_leader != 0 && new_leader != leader &&
               sim.node(new_leader).committed_config().normalized_equal(
                   membership(target));
      },
      250, "C_new commit and leader replacement");
  require(new_leader != leader, "removed leader did not step down");
  require(sim.node(leader).role() == raft::Role::Follower,
          "removed leader retained the leader role");
  sim.propose(new_leader, "after-membership");
  raft::Index final_index = sim.node(new_leader).last_index();
  sim.run_until(
      [&]() {
        return sim.node(target.at(0)).commit_index() >= final_index &&
               sim.node(target.at(1)).commit_index() >= final_index;
      },
      200, "commit after membership replacement");
}

void test_joint_election_requires_both_majorities() {
  raft::Membership joint =
      raft::Membership::joint(raft::Config{{1U, 2U, 3U}},
                              raft::Config{{3U, 4U, 5U}});
  Simulator sim({1, 2, 3, 4, 5}, joint, fast_options(55),
                NetworkOptions{}, 7);

  sim.set_partition({{1U, 2U}, {3U, 4U, 5U}});
  sim.step(180);
  require(sim.current_leader() == 0,
          "joint election succeeded with only one side's majority");

  sim.set_partition({{1U, 2U, 4U, 5U}, {3U}});
  raft::NodeId leader = sim.wait_for_leader(250);
  require(leader != 0, "joint election failed with both majorities");
  sim.run_until(
      [&]() {
        raft::NodeId current = sim.current_leader();
        return current != 0 &&
               sim.node(current).committed_config().normalized_equal(
                   membership({3U, 4U, 5U}));
      },
      150, "joint transition completion");
  require(sim.current_leader() != leader,
          "leader outside C_new did not step down");
}

void test_deterministic_randomized_run() {
  auto run = [](std::uint64_t seed) {
    Simulator sim({1, 2, 3, 4, 5}, membership({1, 2, 3}),
                  fast_options(70), NetworkOptions{7, 4, 1, 5}, seed);
    std::uint64_t partition_state = seed * 17U + 3U;
    for (int round = 0; round < 500; ++round) {
      if (round % 45 == 0) {
        std::vector<std::vector<raft::NodeId>> groups(3);
        for (raft::NodeId id : {1U, 2U, 3U, 4U, 5U}) {
          std::size_t group = static_cast<std::size_t>(
              next_random(partition_state) % 3U);
          groups[group].push_back(id);
        }
        sim.set_partition(groups);
      }
      if (round % 120 == 60) {
        raft::NodeId victim = static_cast<raft::NodeId>(
            next_random(partition_state) % 3U + 1U);
        if (sim.alive(victim)) {
          sim.crash(victim);
        } else {
          sim.restart(victim);
        }
      }
      if (round % 30 == 0) {
        raft::NodeId leader = sim.current_leader();
        if (leader != 0) {
          sim.propose(leader, "det-" + std::to_string(round));
        }
      }
      sim.step();
    }
    sim.connect_all();
    sim.step(200);
    std::uint64_t digest = 0;
    for (raft::NodeId id : {1U, 2U, 3U}) {
      const auto& applied = sim.applied(id);
      for (const auto& item : applied) {
        if (item.second.type != raft::EntryType::Normal) {
          continue;
        }
        for (std::uint8_t byte : item.second.payload) {
          digest = digest * 131U + static_cast<std::uint64_t>(byte);
        }
        digest = digest * 131U + item.first;
      }
    }
    return digest;
  };
  const std::uint64_t first = run(0x123456789ULL);
  const std::uint64_t second = run(0x123456789ULL);
  require(first == second,
          "identical simulation seeds produced different histories");
}

void test_restart_and_chaos() {
  Simulator sim({1, 2, 3, 4, 5}, membership({1, 2, 3}),
                fast_options(60), NetworkOptions{8, 5, 1, 6}, 6);
  std::uint64_t random_state = 0xabcdef12345ULL;
  int simulated_commands = 0;
  for (int round = 0; round < 1200; ++round) {
    if (round % 40 == 0) {
      std::vector<std::vector<raft::NodeId>> groups(3);
      for (raft::NodeId id : {1U, 2U, 3U, 4U, 5U}) {
        std::size_t group = static_cast<std::size_t>(
            next_random(random_state) % 3U);
        groups[group].push_back(id);
      }
      sim.set_partition(groups);
    }
    if (round % 150 == 100) {
      raft::NodeId victim =
          static_cast<raft::NodeId>(next_random(random_state) % 5U + 1U);
      if (sim.alive(victim)) {
        sim.crash(victim);
      } else {
        sim.restart(victim);
      }
    }
    if (round % 25 == 0) {
      raft::NodeId leader = sim.current_leader();
      if (leader != 0) {
        sim.propose(leader, "chaos-" + std::to_string(round));
        simulated_commands += 1;
      }
    }
    sim.step();
  }

  sim.connect_all();
  for (raft::NodeId id : {1U, 2U, 3U}) {
    if (!sim.alive(id)) {
      sim.restart(id);
    }
  }
  sim.run_until(
      [&]() {
        return sim.current_leader() != 0;
      },
      500, "leader after chaos");
  raft::NodeId leader = sim.current_leader();
  sim.propose(leader, "final-after-chaos");
  raft::Index final_index = sim.node(leader).last_index();
  sim.run_until(
      [&]() {
        raft::NodeId current = sim.current_leader();
        return current == leader &&
               sim.node(leader).commit_index() >= final_index;
      },
      300, "final chaos commit");
  require(sim.node(leader).last_index() >= final_index,
          "chaos cluster did not make progress");
  require(sim.applied(leader).size() >=
              static_cast<std::size_t>(simulated_commands / 2),
          "too few commands survived the chaos run");
}

void run_test(const std::string& name,
              const std::function<void()>& test) {
  std::cout << "[ RUN      ] " << name << "\n";
  test();
  std::cout << "[       OK ] " << name << "\n";
}

}  // namespace

int main() {
  try {
    run_test("election replication and read index",
             test_election_replication_and_readindex);
    run_test("single-node cluster", test_single_node_cluster);
    run_test("read waits for apply index",
             test_read_waits_for_apply_index);
    run_test("pre-vote term inflation", test_prevote_prevents_term_inflation);
    run_test("conflict fast backoff", test_conflict_fast_backoff);
    run_test("conflict hint generation", test_conflict_hint_generation);
    run_test("snapshot install suffix truncation",
             test_snapshot_install_discards_suffix);
    run_test("snapshot behind commit ignored",
             test_snapshot_behind_commit_is_ignored);
    run_test("chunked snapshot install", test_snapshot_stream_install);
    run_test("joint quorum and removal", test_joint_quorum_and_leader_removal);
    run_test("joint election quorums",
             test_joint_election_requires_both_majorities);
    run_test("deterministic randomized simulation",
             test_deterministic_randomized_run);
    run_test("restart and chaos", test_restart_and_chaos);
  } catch (const std::exception& error) {
    std::cerr << "[  FAILED  ] " << error.what() << "\n";
    return 1;
  }
  std::cout << "[  PASSED  ] all raft tests\n";
  return 0;
}
