#pragma once

#include <cstdint>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace raft {

using NodeId = std::uint64_t;
using Term = std::uint64_t;
using Index = std::uint64_t;

enum class Role : std::uint8_t {
  Follower,
  PreCandidate,
  Candidate,
  Leader,
};

enum class EntryType : std::uint8_t {
  Normal,
  Config,
};

enum class MessageType : std::uint8_t {
  PreVote,
  PreVoteResponse,
  RequestVote,
  RequestVoteResponse,
  AppendEntries,
  AppendEntriesResponse,
  InstallSnapshot,
  InstallSnapshotResponse,
  TimeoutNow,
};

enum class PersistKind : std::uint8_t {
  HardState,
  AppendLog,
  TruncateLog,
  SaveSnapshot,
  ResetLog,
};

struct Config {
  std::vector<NodeId> voters;

  bool contains(NodeId id) const;
  std::size_t majority() const;
  bool empty() const;
  bool normalized_equal(const Config& other) const;
};

struct Membership {
  Config old_config;
  std::optional<Config> new_config;

  static Membership simple(Config voters);
  static Membership joint(Config old_voters, Config new_voters);

  bool is_joint() const;
  bool contains(NodeId id) const;
  bool empty() const;
  const Config& target() const;
  std::vector<NodeId> all_voters() const;
  bool normalized_equal(const Membership& other) const;
};

struct LogEntry {
  Index index = 0;
  Term term = 0;
  EntryType type = EntryType::Normal;
  std::vector<std::uint8_t> payload;
  Membership membership;
};

struct Snapshot {
  Index last_included_index = 0;
  Term last_included_term = 0;
  std::vector<std::uint8_t> data;
  Membership membership;
};

struct HardState {
  Term term = 0;
  std::optional<NodeId> voted_for;
  Index commit_index = 0;
};

struct PersistentState {
  HardState hard_state;
  Snapshot snapshot;
  std::vector<LogEntry> log;
};

struct Options {
  std::uint64_t heartbeat_interval = 10;
  std::uint64_t election_timeout_min = 30;
  std::uint64_t election_timeout_max = 60;
  std::uint64_t snapshot_chunk_size = 1024;
  std::uint64_t max_append_entries = 64;
  std::uint64_t random_seed = 1;
  bool pre_vote = true;
};

struct Message {
  MessageType type = MessageType::AppendEntries;
  NodeId from = 0;
  NodeId to = 0;
  Term term = 0;
  Term vote_term = 0;
  Index prev_log_index = 0;
  Term prev_log_term = 0;
  Index leader_commit = 0;
  std::vector<LogEntry> entries;
  bool success = false;
  Index match_index = 0;
  Term conflict_term = 0;
  Index conflict_index = 0;
  Index snapshot_index = 0;
  Term snapshot_term = 0;
  Membership snapshot_membership;
  std::uint64_t offset = 0;
  std::uint64_t total_size = 0;
  std::uint64_t next_offset = 0;
  std::vector<std::uint8_t> snapshot_data;
  std::uint64_t read_round = 0;
};

struct PersistOp {
  PersistKind kind = PersistKind::HardState;
  HardState hard_state;
  Index index = 0;
  std::vector<LogEntry> entries;
  Snapshot snapshot;
};

struct AppliedEntry {
  Index index = 0;
  Term term = 0;
  EntryType type = EntryType::Normal;
  std::vector<std::uint8_t> payload;
  Membership membership;
};

struct ReadResult {
  std::uint64_t id = 0;
  bool success = false;
  Index index = 0;
  std::string error;
};

struct StepResult {
  std::vector<Message> messages;
  std::vector<PersistOp> persist;
  std::vector<AppliedEntry> applied;
  std::vector<ReadResult> reads;
};

struct ProposalResult {
  bool accepted = false;
  Index index = 0;
  std::string error;
  StepResult step;
};

class RaftNode {
 public:
  RaftNode(NodeId id, Membership initial_membership, Options options,
           PersistentState persisted = {});

  NodeId id() const { return id_; }
  Role role() const { return role_; }
  Term term() const { return term_; }
  Index commit_index() const { return commit_index_; }
  Index last_applied() const { return last_applied_; }
  Index last_index() const;
  NodeId leader_id() const { return leader_id_; }
  bool is_voter() const { return active_config().contains(id_); }
  const Membership& committed_config() const { return committed_config_; }
  Membership active_config() const;
  const Snapshot& snapshot() const { return snapshot_; }
  const std::vector<LogEntry>& log_entries() const { return entries_; }
  bool has_pending_config_change() const;
  Index pending_config_index() const;
  Index peer_next_index(NodeId id) const;
  Index peer_match_index(NodeId id) const;
  PersistentState persistent_state() const;

  StepResult Tick();
  StepResult Receive(Message message);
  StepResult Read(std::uint64_t read_id);
  StepResult CreateSnapshot(std::vector<std::uint8_t> data);
  StepResult AdvanceApply(Index up_to);

  ProposalResult Propose(std::vector<std::uint8_t> command);
  ProposalResult ProposeConfigChange(Config new_voters);

 private:
  struct Peer {
    Index next_index = 1;
    Index match_index = 0;
    bool snapshot_stream_active = false;
    Index snapshot_stream_index = 0;
    Term snapshot_stream_term = 0;
    std::uint64_t snapshot_offset = 0;
  };

  struct PendingRead {
    std::uint64_t id = 0;
    std::uint64_t round = 0;
    Index index = 0;
    bool confirmed = false;
    std::vector<NodeId> confirmations;
  };

  struct IncomingSnapshot {
    bool active = false;
    NodeId from = 0;
    Index index = 0;
    Term term = 0;
    std::uint64_t total_size = 0;
    Membership membership;
    std::vector<std::uint8_t> data;
  };

  NodeId id_;
  Options options_;
  Role role_ = Role::Follower;
  Term term_ = 0;
  NodeId leader_id_ = 0;
  std::optional<NodeId> voted_for_;
  Index commit_index_ = 0;
  Index last_applied_ = 0;
  Index dispatched_index_ = 0;
  Snapshot snapshot_;
  std::vector<LogEntry> entries_;
  Membership initial_membership_;
  Membership committed_config_;
  std::map<NodeId, Peer> peers_;
  std::set<NodeId> pre_votes_;
  std::set<NodeId> votes_;
  Term pre_vote_target_ = 0;
  std::map<std::uint64_t, PendingRead> pending_reads_;
  std::uint64_t next_read_round_ = 1;
  IncomingSnapshot incoming_snapshot_;
  std::uint64_t tick_ = 0;
  std::uint64_t election_deadline_ = 0;
  std::uint64_t heartbeat_elapsed_ = 0;
  std::uint64_t rng_state_ = 1;

  Index first_index() const;
  Term term_at(Index index) const;
  const LogEntry& entry_at(Index index) const;
  LogEntry& entry_at(Index index);
  void update_active_peers();
  void reset_election_timer();
  std::uint64_t random_timeout();
  std::uint64_t next_random();

  bool log_up_to_date(Index candidate_index, Term candidate_term) const;
  bool quorum_reached(const Membership& membership,
                      const std::set<NodeId>& supporters) const;
  bool quorum_reached_nodes(const Membership& membership,
                            const std::vector<NodeId>& supporters) const;
  Index quorum_commit_index(const Membership& membership) const;
  Index progress_for(NodeId id) const;

  void persist_hard_state(StepResult& result);
  void persist_append(const std::vector<LogEntry>& entries,
                      StepResult& result);
  void persist_truncate(Index index, StepResult& result);
  void add_message(StepResult& result, Message message);
  void step_down(Term new_term, StepResult& result, bool persist_term);
  void fail_reads(StepResult& result, const std::string& error);
  void resolve_reads(StepResult& result);
  void dispatch_committed(StepResult& result);
  void advance_commit(Index candidate, StepResult& result);
  void maybe_finalize_config(StepResult& result);
  void recompute_committed_config();

  void become_pre_candidate(StepResult& result);
  void become_candidate(StepResult& result);
  void become_leader(StepResult& result);
  void start_immediate_election(StepResult& result);
  void send_pre_votes(StepResult& result);
  void send_request_votes(StepResult& result);
  void send_append_entries(NodeId target, StepResult& result,
                          std::uint64_t read_round);
  void send_append_to_all(StepResult& result);
  void send_heartbeat_round(std::uint64_t read_round, StepResult& result);
  void send_snapshot_chunk(NodeId target, StepResult& result);
  void maybe_advance_snapshot_stream(NodeId target, StepResult& result,
                                     bool restart);

  void handle_pre_vote(const Message& message, StepResult& result);
  void handle_pre_vote_response(const Message& message, StepResult& result);
  void handle_request_vote(const Message& message, StepResult& result);
  void handle_request_vote_response(const Message& message,
                                    StepResult& result);
  void handle_append_entries(const Message& message, StepResult& result);
  void handle_append_entries_response(const Message& message,
                                      StepResult& result);
  void handle_install_snapshot(const Message& message, StepResult& result);
  void handle_install_snapshot_response(const Message& message,
                                        StepResult& result);
  void handle_timeout_now(const Message& message, StepResult& result);

  void append_local(LogEntry entry, StepResult& result);
  void append_config_entry(Membership membership, StepResult& result);
  void apply_snapshot(const Snapshot& snapshot, StepResult& result,
                      bool persist);
  void truncate_suffix(Index from, StepResult& result);
};

}  // namespace raft
