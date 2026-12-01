#include "raft/raft.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <stdexcept>
#include <utility>

namespace raft {
namespace {

Config normalized(Config config) {
  std::sort(config.voters.begin(), config.voters.end());
  config.voters.erase(
      std::unique(config.voters.begin(), config.voters.end()),
      config.voters.end());
  return config;
}

Message make_message(MessageType type, NodeId from, NodeId to, Term term) {
  Message message;
  message.type = type;
  message.from = from;
  message.to = to;
  message.term = term;
  return message;
}

}  // namespace

bool Config::contains(NodeId id) const {
  return std::find(voters.begin(), voters.end(), id) != voters.end();
}

std::size_t Config::majority() const {
  if (voters.empty()) {
    return 0;
  }
  return voters.size() / 2U + 1U;
}

bool Config::empty() const { return voters.empty(); }

bool Config::normalized_equal(const Config& other) const {
  return normalized(*this).voters == normalized(other).voters;
}

Membership Membership::simple(Config voters) {
  Membership membership;
  membership.old_config = normalized(std::move(voters));
  return membership;
}

Membership Membership::joint(Config old_voters, Config new_voters) {
  Membership membership;
  membership.old_config = normalized(std::move(old_voters));
  membership.new_config = normalized(std::move(new_voters));
  return membership;
}

bool Membership::is_joint() const { return new_config.has_value(); }

bool Membership::contains(NodeId id) const {
  if (old_config.contains(id)) {
    return true;
  }
  return new_config.has_value() && new_config->contains(id);
}

bool Membership::empty() const {
  return old_config.empty() ||
         (new_config.has_value() && new_config->empty());
}

const Config& Membership::target() const {
  return new_config.has_value() ? *new_config : old_config;
}

std::vector<NodeId> Membership::all_voters() const {
  std::vector<NodeId> result = old_config.voters;
  if (new_config.has_value()) {
    result.insert(result.end(), new_config->voters.begin(),
                  new_config->voters.end());
  }
  std::sort(result.begin(), result.end());
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

bool Membership::normalized_equal(const Membership& other) const {
  if (!old_config.normalized_equal(other.old_config)) {
    return false;
  }
  if (new_config.has_value() != other.new_config.has_value()) {
    return false;
  }
  return !new_config.has_value() ||
         new_config->normalized_equal(*other.new_config);
}

RaftNode::RaftNode(NodeId id, Membership initial_membership, Options options,
                   PersistentState persisted)
    : id_(id),
      options_(std::move(options)),
      snapshot_(std::move(persisted.snapshot)),
      initial_membership_() {
  if (!initial_membership.new_config.has_value()) {
    initial_membership_ = Membership::simple(initial_membership.old_config);
  } else {
    initial_membership_ =
        Membership::joint(initial_membership.old_config,
                          *initial_membership.new_config);
  }
  if (options_.election_timeout_max < options_.election_timeout_min) {
    throw std::invalid_argument("election_timeout_max must be >= min");
  }
  if (options_.heartbeat_interval == 0 ||
      options_.snapshot_chunk_size == 0 ||
      options_.max_append_entries == 0) {
    throw std::invalid_argument("timer and batch options must be non-zero");
  }
  if (snapshot_.membership.empty()) {
    snapshot_.membership = initial_membership_;
  }
  if (initial_membership_.empty() && !snapshot_.membership.empty()) {
    initial_membership_ = snapshot_.membership;
  }
  if (initial_membership_.empty()) {
    throw std::invalid_argument("initial membership must contain voters");
  }

  std::vector<LogEntry> restored = std::move(persisted.log);
  std::sort(restored.begin(), restored.end(),
            [](const LogEntry& left, const LogEntry& right) {
              return left.index < right.index;
            });
  restored.erase(
      std::unique(restored.begin(), restored.end(),
                  [](const LogEntry& left, const LogEntry& right) {
                    return left.index == right.index;
                  }),
      restored.end());
  Index expected = snapshot_.last_included_index + 1U;
  for (const LogEntry& entry : restored) {
    if (entry.index < expected) {
      continue;
    }
    if (entry.index != expected) {
      break;
    }
    entries_.push_back(entry);
    expected += 1U;
  }

  term_ = persisted.hard_state.term;
  voted_for_ = persisted.hard_state.voted_for;
  Index restored_last = snapshot_.last_included_index +
                        static_cast<Index>(entries_.size());
  commit_index_ = std::min(persisted.hard_state.commit_index, restored_last);
  if (commit_index_ < snapshot_.last_included_index) {
    commit_index_ = snapshot_.last_included_index;
  }
  last_applied_ = snapshot_.last_included_index;
  dispatched_index_ = snapshot_.last_included_index;
  committed_config_ = snapshot_.membership;
  recompute_committed_config();

  rng_state_ = (options_.random_seed == 0 ? 0x9e3779b97f4a7c15ULL
                                         : options_.random_seed) ^
               (id_ * 0x9e3779b97f4a7c15ULL);
  if (rng_state_ == 0) {
    rng_state_ = 0x9e3779b97f4a7c15ULL;
  }
  reset_election_timer();
  update_active_peers();
}

void RaftNode::recompute_committed_config() {
  Membership found = snapshot_.membership;
  bool config_found = false;
  for (const LogEntry& entry : entries_) {
    if (entry.index > commit_index_) {
      break;
    }
    if (entry.type == EntryType::Config) {
      found = entry.membership;
      config_found = true;
    }
  }
  if (!config_found && !snapshot_.membership.empty()) {
    found = snapshot_.membership;
  }
  committed_config_ = found;
}

Index RaftNode::last_index() const {
  return snapshot_.last_included_index +
         static_cast<Index>(entries_.size());
}

Index RaftNode::first_index() const {
  return snapshot_.last_included_index + 1U;
}

Term RaftNode::term_at(Index index) const {
  if (index == 0) {
    return 0;
  }
  if (index == snapshot_.last_included_index) {
    return snapshot_.last_included_term;
  }
  if (index < snapshot_.last_included_index || index > last_index()) {
    return 0;
  }
  return entry_at(index).term;
}

const LogEntry& RaftNode::entry_at(Index index) const {
  return entries_.at(static_cast<std::size_t>(
      index - snapshot_.last_included_index - 1U));
}

LogEntry& RaftNode::entry_at(Index index) {
  return entries_.at(static_cast<std::size_t>(
      index - snapshot_.last_included_index - 1U));
}

Membership RaftNode::active_config() const {
  for (auto iterator = entries_.rbegin(); iterator != entries_.rend();
       ++iterator) {
    if (iterator->type == EntryType::Config) {
      return iterator->membership;
    }
  }
  return snapshot_.membership;
}

bool RaftNode::has_pending_config_change() const {
  return pending_config_index() != 0;
}

Index RaftNode::pending_config_index() const {
  for (auto iterator = entries_.rbegin(); iterator != entries_.rend();
       ++iterator) {
    if (iterator->type == EntryType::Config) {
      if (iterator->index > commit_index_) {
        return iterator->index;
      }
      return 0;
    }
  }
  return 0;
}

Index RaftNode::peer_next_index(NodeId id) const {
  auto iterator = peers_.find(id);
  if (iterator == peers_.end()) {
    return first_index();
  }
  return iterator->second.next_index;
}

Index RaftNode::peer_match_index(NodeId id) const {
  auto iterator = peers_.find(id);
  if (iterator == peers_.end()) {
    return 0;
  }
  return iterator->second.match_index;
}

PersistentState RaftNode::persistent_state() const {
  PersistentState state;
  state.hard_state.term = term_;
  state.hard_state.voted_for = voted_for_;
  state.hard_state.commit_index = commit_index_;
  state.snapshot = snapshot_;
  state.log = entries_;
  return state;
}

void RaftNode::update_active_peers() {
  for (NodeId member : active_config().all_voters()) {
    if (member == id_) {
      continue;
    }
    peers_.try_emplace(member);
  }
}

void RaftNode::reset_election_timer() {
  election_deadline_ = tick_ + random_timeout();
}

std::uint64_t RaftNode::random_timeout() {
  std::uint64_t span =
      options_.election_timeout_max - options_.election_timeout_min + 1U;
  return options_.election_timeout_min + next_random() % span;
}

std::uint64_t RaftNode::next_random() {
  std::uint64_t value = rng_state_;
  value ^= value << 13U;
  value ^= value >> 7U;
  value ^= value << 17U;
  rng_state_ = value;
  if (rng_state_ == 0) {
    rng_state_ = 0x9e3779b97f4a7c15ULL;
  }
  return rng_state_;
}

bool RaftNode::log_up_to_date(Index candidate_index,
                              Term candidate_term) const {
  const Term local_term = term_at(last_index());
  if (candidate_term < local_term) {
    return false;
  }
  if (candidate_term > local_term) {
    return true;
  }
  return candidate_index >= last_index();
}

bool RaftNode::quorum_reached(
    const Membership& membership,
    const std::set<NodeId>& supporters) const {
  if (membership.old_config.empty()) {
    return false;
  }
  std::size_t old_count = 0;
  for (NodeId voter : membership.old_config.voters) {
    if (supporters.count(voter) != 0U) {
      old_count += 1U;
    }
  }
  if (old_count < membership.old_config.majority()) {
    return false;
  }
  if (!membership.new_config.has_value()) {
    return true;
  }
  std::size_t new_count = 0;
  for (NodeId voter : membership.new_config->voters) {
    if (supporters.count(voter) != 0U) {
      new_count += 1U;
    }
  }
  return new_count >= membership.new_config->majority();
}

bool RaftNode::quorum_reached_nodes(
    const Membership& membership,
    const std::vector<NodeId>& supporters) const {
  std::set<NodeId> unique_supporters(supporters.begin(), supporters.end());
  return quorum_reached(membership, unique_supporters);
}

Index RaftNode::progress_for(NodeId id) const {
  if (id == id_) {
    return last_index();
  }
  auto iterator = peers_.find(id);
  if (iterator == peers_.end()) {
    return 0;
  }
  return iterator->second.match_index;
}

Index RaftNode::quorum_commit_index(const Membership& membership) const {
  std::vector<Index> old_progress;
  old_progress.reserve(membership.old_config.voters.size());
  for (NodeId voter : membership.old_config.voters) {
    old_progress.push_back(progress_for(voter));
  }
  std::sort(old_progress.begin(), old_progress.end(),
            std::greater<Index>());
  if (old_progress.size() < membership.old_config.majority()) {
    return 0;
  }
  Index result =
      old_progress.at(membership.old_config.majority() - 1U);

  if (membership.new_config.has_value()) {
    std::vector<Index> new_progress;
    new_progress.reserve(membership.new_config->voters.size());
    for (NodeId voter : membership.new_config->voters) {
      new_progress.push_back(progress_for(voter));
    }
    std::sort(new_progress.begin(), new_progress.end(),
              std::greater<Index>());
    if (new_progress.size() < membership.new_config->majority()) {
      return 0;
    }
    result = std::min(
        result,
        new_progress.at(membership.new_config->majority() - 1U));
  }
  return result;
}

void RaftNode::persist_hard_state(StepResult& result) {
  PersistOp operation;
  operation.kind = PersistKind::HardState;
  operation.hard_state.term = term_;
  operation.hard_state.voted_for = voted_for_;
  operation.hard_state.commit_index = commit_index_;
  result.persist.push_back(std::move(operation));
}

void RaftNode::persist_append(const std::vector<LogEntry>& entries,
                              StepResult& result) {
  if (entries.empty()) {
    return;
  }
  PersistOp operation;
  operation.kind = PersistKind::AppendLog;
  operation.entries = entries;
  result.persist.push_back(std::move(operation));
}

void RaftNode::persist_truncate(Index index, StepResult& result) {
  PersistOp operation;
  operation.kind = PersistKind::TruncateLog;
  operation.index = index;
  result.persist.push_back(std::move(operation));
}

void RaftNode::add_message(StepResult& result, Message message) {
  result.messages.push_back(std::move(message));
}

void RaftNode::step_down(Term new_term, StepResult& result,
                         bool persist_term) {
  const bool term_changed = new_term > term_;
  if (term_changed) {
    term_ = new_term;
    voted_for_.reset();
  }
  const bool was_leader = role_ == Role::Leader;
  role_ = Role::Follower;
  leader_id_ = 0;
  pre_votes_.clear();
  votes_.clear();
  pre_vote_target_ = 0;
  heartbeat_elapsed_ = 0;
  reset_election_timer();
  if (term_changed && persist_term) {
    persist_hard_state(result);
  }
  if (was_leader) {
    fail_reads(result, "leader stepped down");
  }
}

void RaftNode::fail_reads(StepResult& result, const std::string& error) {
  for (const auto& item : pending_reads_) {
    ReadResult read;
    read.id = item.first;
    read.success = false;
    read.index = item.second.index;
    read.error = error;
    result.reads.push_back(std::move(read));
  }
  pending_reads_.clear();
}

void RaftNode::resolve_reads(StepResult& result) {
  for (auto iterator = pending_reads_.begin();
       iterator != pending_reads_.end();) {
    PendingRead& pending = iterator->second;
    if (pending.confirmed && last_applied_ >= pending.index) {
      ReadResult read;
      read.id = pending.id;
      read.success = true;
      read.index = pending.index;
      result.reads.push_back(std::move(read));
      iterator = pending_reads_.erase(iterator);
    } else {
      ++iterator;
    }
  }
}

void RaftNode::dispatch_committed(StepResult& result) {
  while (dispatched_index_ < commit_index_) {
    Index next = dispatched_index_ + 1U;
    if (next < first_index() || next > last_index()) {
      break;
    }
    const LogEntry& entry = entry_at(next);
    AppliedEntry applied;
    applied.index = entry.index;
    applied.term = entry.term;
    applied.type = entry.type;
    applied.payload = entry.payload;
    applied.membership = entry.membership;
    result.applied.push_back(std::move(applied));
    dispatched_index_ = next;
  }
}

void RaftNode::advance_commit(Index candidate, StepResult& result) {
  if (candidate <= commit_index_ || candidate > last_index()) {
    return;
  }
  if (role_ == Role::Leader && term_at(candidate) != term_) {
    return;
  }
  const Index previous_commit = commit_index_;
  bool leader_removed = false;
  for (Index index = previous_commit + 1U; index <= candidate; ++index) {
    const LogEntry& entry = entry_at(index);
    if (entry.type == EntryType::Config) {
      committed_config_ = entry.membership;
      if (!entry.membership.is_joint() &&
          !entry.membership.target().contains(id_)) {
        leader_removed = true;
      } else {
        leader_removed = false;
      }
    }
  }
  commit_index_ = candidate;
  persist_hard_state(result);
  dispatch_committed(result);

  if (role_ != Role::Leader) {
    return;
  }
  if (leader_removed) {
    NodeId transfer_target = 0;
    Index best_match = 0;
    for (NodeId voter : committed_config_.target().voters) {
      if (voter == id_) {
        continue;
      }
      const Index match = progress_for(voter);
      if (transfer_target == 0 || match > best_match) {
        transfer_target = voter;
        best_match = match;
      }
    }
    if (transfer_target != 0) {
      Message transfer =
          make_message(MessageType::TimeoutNow, id_, transfer_target, term_);
      add_message(result, std::move(transfer));
    }
    step_down(term_, result, false);
    return;
  }
  maybe_finalize_config(result);
}

void RaftNode::maybe_finalize_config(StepResult& result) {
  if (role_ != Role::Leader || !committed_config_.is_joint() ||
      has_pending_config_change()) {
    return;
  }
  append_config_entry(
      Membership::simple(*committed_config_.new_config), result);
}

void RaftNode::append_config_entry(Membership membership,
                                   StepResult& result) {
  if (membership.empty()) {
    return;
  }
  LogEntry entry;
  entry.index = last_index() + 1U;
  entry.term = term_;
  entry.type = EntryType::Config;
  entry.membership = std::move(membership);
  append_local(std::move(entry), result);
}

void RaftNode::append_local(LogEntry entry, StepResult& result) {
  entries_.push_back(entry);
  std::vector<LogEntry> persisted;
  persisted.push_back(std::move(entry));
  persist_append(persisted, result);
  update_active_peers();
  if (role_ == Role::Leader) {
    send_append_to_all(result);
    advance_commit(quorum_commit_index(active_config()), result);
  }
}

ProposalResult RaftNode::Propose(std::vector<std::uint8_t> command) {
  ProposalResult proposal;
  if (role_ != Role::Leader) {
    proposal.error = "not leader";
    return proposal;
  }
  LogEntry entry;
  entry.index = last_index() + 1U;
  entry.term = term_;
  entry.type = EntryType::Normal;
  entry.payload = std::move(command);
  proposal.index = entry.index;
  proposal.accepted = true;
  append_local(std::move(entry), proposal.step);
  return proposal;
}

ProposalResult RaftNode::ProposeConfigChange(Config new_voters) {
  ProposalResult proposal;
  if (role_ != Role::Leader) {
    proposal.error = "not leader";
    return proposal;
  }
  Config target = normalized(std::move(new_voters));
  if (target.empty()) {
    proposal.error = "new configuration has no voters";
    return proposal;
  }
  if (committed_config_.is_joint()) {
    proposal.error = "joint configuration still in progress";
    return proposal;
  }
  if (has_pending_config_change()) {
    proposal.error = "another configuration change is pending";
    return proposal;
  }
  if (target.normalized_equal(committed_config_.old_config)) {
    proposal.error = "new configuration is unchanged";
    return proposal;
  }

  Membership joint =
      Membership::joint(committed_config_.old_config, target);
  LogEntry entry;
  entry.index = last_index() + 1U;
  entry.term = term_;
  entry.type = EntryType::Config;
  entry.membership = joint;
  proposal.index = entry.index;
  proposal.accepted = true;
  append_local(std::move(entry), proposal.step);
  return proposal;
}

StepResult RaftNode::AdvanceApply(Index up_to) {
  StepResult result;
  Index target = std::min(up_to, dispatched_index_);
  if (target > last_applied_) {
    last_applied_ = target;
  }
  resolve_reads(result);
  return result;
}

StepResult RaftNode::Tick() {
  StepResult result;
  tick_ += 1U;
  dispatch_committed(result);
  if (role_ == Role::Leader) {
    advance_commit(quorum_commit_index(active_config()), result);
    heartbeat_elapsed_ += 1U;
    if (heartbeat_elapsed_ >= options_.heartbeat_interval) {
      heartbeat_elapsed_ = 0;
      send_append_to_all(result);
      for (const auto& item : pending_reads_) {
        if (!item.second.confirmed) {
          send_heartbeat_round(item.second.round, result);
        }
      }
    }
    return result;
  }
  if (tick_ < election_deadline_) {
    return result;
  }
  if (!active_config().contains(id_)) {
    reset_election_timer();
    return result;
  }
  if (role_ == Role::PreCandidate) {
    pre_votes_.clear();
    pre_votes_.insert(id_);
    pre_vote_target_ = term_ + 1U;
    reset_election_timer();
    send_pre_votes(result);
    if (quorum_reached(active_config(), pre_votes_)) {
      become_candidate(result);
    }
    return result;
  }
  if (role_ == Role::Candidate) {
    if (options_.pre_vote) {
      become_pre_candidate(result);
    } else {
      term_ += 1U;
      voted_for_ = id_;
      role_ = Role::Candidate;
      votes_.clear();
      votes_.insert(id_);
      reset_election_timer();
      persist_hard_state(result);
      send_request_votes(result);
    }
    return result;
  }
  if (options_.pre_vote) {
    become_pre_candidate(result);
  } else {
    start_immediate_election(result);
  }
  return result;
}

void RaftNode::become_pre_candidate(StepResult& result) {
  if (!active_config().contains(id_)) {
    reset_election_timer();
    return;
  }
  const bool was_leader = role_ == Role::Leader;
  role_ = Role::PreCandidate;
  leader_id_ = 0;
  pre_vote_target_ = term_ + 1U;
  pre_votes_.clear();
  pre_votes_.insert(id_);
  votes_.clear();
  heartbeat_elapsed_ = 0;
  reset_election_timer();
  if (was_leader) {
    fail_reads(result, "leader stepped down");
  }
  send_pre_votes(result);
  if (quorum_reached(active_config(), pre_votes_)) {
    become_candidate(result);
  }
}

void RaftNode::become_candidate(StepResult& result) {
  if (role_ != Role::PreCandidate) {
    start_immediate_election(result);
    return;
  }
  if (!active_config().contains(id_)) {
    role_ = Role::Follower;
    reset_election_timer();
    return;
  }
  if (pre_vote_target_ <= term_) {
    return;
  }
  term_ = pre_vote_target_;
  voted_for_ = id_;
  role_ = Role::Candidate;
  leader_id_ = 0;
  votes_.clear();
  votes_.insert(id_);
  pre_votes_.clear();
  pre_vote_target_ = 0;
  reset_election_timer();
  persist_hard_state(result);
  send_request_votes(result);
  if (quorum_reached(active_config(), votes_)) {
    become_leader(result);
  }
}

void RaftNode::start_immediate_election(StepResult& result) {
  if (!active_config().contains(id_)) {
    reset_election_timer();
    return;
  }
  term_ += 1U;
  voted_for_ = id_;
  role_ = Role::Candidate;
  leader_id_ = 0;
  votes_.clear();
  votes_.insert(id_);
  pre_votes_.clear();
  pre_vote_target_ = 0;
  reset_election_timer();
  persist_hard_state(result);
  send_request_votes(result);
  if (quorum_reached(active_config(), votes_)) {
    become_leader(result);
  }
}

void RaftNode::become_leader(StepResult& result) {
  if (role_ != Role::Candidate || !quorum_reached(active_config(), votes_)) {
    return;
  }
  role_ = Role::Leader;
  leader_id_ = id_;
  heartbeat_elapsed_ = 0;
  for (NodeId voter : active_config().all_voters()) {
    if (voter == id_) {
      continue;
    }
    Peer peer;
    peer.next_index = last_index() + 1U;
    peer.match_index = 0;
    peers_[voter] = peer;
  }
  send_append_to_all(result);
  if (commit_index_ < last_index()) {
    LogEntry noop;
    noop.index = last_index() + 1U;
    noop.term = term_;
    noop.type = EntryType::Normal;
    append_local(std::move(noop), result);
  }
  maybe_finalize_config(result);
}

void RaftNode::send_pre_votes(StepResult& result) {
  for (NodeId voter : active_config().all_voters()) {
    if (voter == id_) {
      continue;
    }
    Message message =
        make_message(MessageType::PreVote, id_, voter, pre_vote_target_);
    message.prev_log_index = last_index();
    message.prev_log_term = term_at(last_index());
    add_message(result, std::move(message));
  }
}

void RaftNode::send_request_votes(StepResult& result) {
  for (NodeId voter : active_config().all_voters()) {
    if (voter == id_) {
      continue;
    }
    Message message = make_message(MessageType::RequestVote, id_, voter, term_);
    message.vote_term = term_;
    message.prev_log_index = last_index();
    message.prev_log_term = term_at(last_index());
    add_message(result, std::move(message));
  }
}

void RaftNode::send_append_entries(NodeId target, StepResult& result,
                                   std::uint64_t read_round) {
  if (target == id_ || !active_config().contains(target)) {
    return;
  }
  auto iterator = peers_.find(target);
  if (iterator == peers_.end()) {
    peers_[target] = Peer{};
    iterator = peers_.find(target);
  }
  Peer& peer = iterator->second;
  if (peer.next_index < 1U) {
    peer.next_index = 1U;
  }
  if (peer.next_index > last_index() + 1U) {
    peer.next_index = last_index() + 1U;
  }
  if (peer.next_index <= snapshot_.last_included_index) {
    send_snapshot_chunk(target, result);
    return;
  }

  Message message =
      make_message(MessageType::AppendEntries, id_, target, term_);
  message.prev_log_index = peer.next_index - 1U;
  message.prev_log_term = term_at(message.prev_log_index);
  message.leader_commit = commit_index_;
  message.read_round = read_round;

  Index end = last_index() + 1U;
  const Index maximum =
      peer.next_index + options_.max_append_entries;
  if (maximum < end) {
    end = maximum;
  }
  for (Index index = peer.next_index; index < end; ++index) {
    message.entries.push_back(entry_at(index));
  }
  add_message(result, std::move(message));
}

void RaftNode::send_append_to_all(StepResult& result) {
  if (role_ != Role::Leader) {
    return;
  }
  update_active_peers();
  for (NodeId voter : active_config().all_voters()) {
    if (voter == id_) {
      continue;
    }
    send_append_entries(voter, result, 0);
  }
}

void RaftNode::send_heartbeat_round(std::uint64_t read_round,
                                    StepResult& result) {
  if (role_ != Role::Leader) {
    return;
  }
  for (NodeId voter : active_config().all_voters()) {
    if (voter == id_) {
      continue;
    }
    Message message =
        make_message(MessageType::AppendEntries, id_, voter, term_);
    message.prev_log_index = last_index();
    message.prev_log_term = term_at(last_index());
    message.leader_commit = commit_index_;
    message.read_round = read_round;
    add_message(result, std::move(message));
  }
}

void RaftNode::send_snapshot_chunk(NodeId target, StepResult& result) {
  if (target == id_ || snapshot_.last_included_index == 0) {
    return;
  }
  auto iterator = peers_.find(target);
  if (iterator == peers_.end()) {
    return;
  }
  Peer& peer = iterator->second;
  if (!peer.snapshot_stream_active ||
      peer.snapshot_stream_index != snapshot_.last_included_index ||
      peer.snapshot_stream_term != snapshot_.last_included_term) {
    peer.snapshot_stream_active = true;
    peer.snapshot_stream_index = snapshot_.last_included_index;
    peer.snapshot_stream_term = snapshot_.last_included_term;
    peer.snapshot_offset = 0;
  }

  const std::uint64_t total =
      static_cast<std::uint64_t>(snapshot_.data.size());
  if (peer.snapshot_offset > total) {
    peer.snapshot_offset = 0;
  }
  const std::uint64_t remaining = total - peer.snapshot_offset;
  const std::uint64_t chunk =
      std::min(options_.snapshot_chunk_size, remaining);

  Message message =
      make_message(MessageType::InstallSnapshot, id_, target, term_);
  message.snapshot_index = snapshot_.last_included_index;
  message.snapshot_term = snapshot_.last_included_term;
  message.snapshot_membership = snapshot_.membership;
  message.offset = peer.snapshot_offset;
  message.total_size = total;
  const std::size_t begin =
      static_cast<std::size_t>(peer.snapshot_offset);
  const std::size_t size = static_cast<std::size_t>(chunk);
  message.snapshot_data.assign(snapshot_.data.begin() +
                                   static_cast<std::ptrdiff_t>(begin),
                               snapshot_.data.begin() +
                                   static_cast<std::ptrdiff_t>(begin + size));
  add_message(result, std::move(message));
}

void RaftNode::maybe_advance_snapshot_stream(NodeId target,
                                             StepResult& result,
                                             bool restart) {
  auto iterator = peers_.find(target);
  if (iterator == peers_.end()) {
    return;
  }
  Peer& peer = iterator->second;
  if (restart) {
    peer.snapshot_offset = 0;
    peer.snapshot_stream_active = true;
    peer.snapshot_stream_index = snapshot_.last_included_index;
    peer.snapshot_stream_term = snapshot_.last_included_term;
  }
  const std::uint64_t total =
      static_cast<std::uint64_t>(snapshot_.data.size());
  if (peer.snapshot_offset >= total) {
    peer.snapshot_stream_active = false;
    if (peer.next_index <= snapshot_.last_included_index) {
      peer.next_index = snapshot_.last_included_index + 1U;
    }
    send_append_entries(target, result, 0);
    return;
  }
  send_snapshot_chunk(target, result);
}

void RaftNode::truncate_suffix(Index from, StepResult& result) {
  if (from > last_index()) {
    return;
  }
  if (from < first_index()) {
    return;
  }
  const std::size_t keep = static_cast<std::size_t>(
      from - snapshot_.last_included_index - 1U);
  entries_.resize(keep);
  persist_truncate(from, result);
}

void RaftNode::apply_snapshot(const Snapshot& snapshot, StepResult& result,
                              bool persist) {
  if (snapshot.last_included_index <= snapshot_.last_included_index) {
    return;
  }
  snapshot_ = snapshot;
  entries_.clear();
  commit_index_ = std::max(commit_index_, snapshot.last_included_index);
  last_applied_ = snapshot.last_included_index;
  dispatched_index_ = snapshot.last_included_index;
  committed_config_ = snapshot.membership;
  incoming_snapshot_ = IncomingSnapshot{};
  update_active_peers();
  if (persist) {
    PersistOp save;
    save.kind = PersistKind::SaveSnapshot;
    save.snapshot = snapshot;
    result.persist.push_back(std::move(save));
    PersistOp reset;
    reset.kind = PersistKind::ResetLog;
    reset.index = snapshot.last_included_index;
    result.persist.push_back(std::move(reset));
    PersistOp truncate;
    truncate.kind = PersistKind::TruncateLog;
    truncate.index = snapshot.last_included_index + 1U;
    result.persist.push_back(std::move(truncate));
    persist_hard_state(result);
  }
}

StepResult RaftNode::CreateSnapshot(std::vector<std::uint8_t> data) {
  StepResult result;
  if (last_applied_ <= snapshot_.last_included_index) {
    return result;
  }
  Snapshot snapshot;
  snapshot.last_included_index = last_applied_;
  snapshot.last_included_term = term_at(last_applied_);
  snapshot.data = std::move(data);
  Membership membership_at_applied = snapshot_.membership;
  for (const LogEntry& entry : entries_) {
    if (entry.index > last_applied_) {
      break;
    }
    if (entry.type == EntryType::Config) {
      membership_at_applied = entry.membership;
    }
  }
  snapshot.membership = membership_at_applied;

  const std::uint64_t keep_from = snapshot.last_included_index + 1U;
  if (keep_from <= last_index()) {
    const std::size_t remove_count = static_cast<std::size_t>(
        keep_from - snapshot_.last_included_index - 1U);
    entries_.erase(entries_.begin(),
                   entries_.begin() +
                       static_cast<std::ptrdiff_t>(remove_count));
  } else {
    entries_.clear();
  }
  snapshot_ = std::move(snapshot);

  PersistOp save;
  save.kind = PersistKind::SaveSnapshot;
  save.snapshot = snapshot_;
  result.persist.push_back(std::move(save));
  PersistOp reset;
  reset.kind = PersistKind::ResetLog;
  reset.index = snapshot_.last_included_index;
  result.persist.push_back(std::move(reset));
  return result;
}

StepResult RaftNode::Receive(Message message) {
  StepResult result;
  if (message.to != id_ || message.from == id_) {
    return result;
  }

  if (message.type != MessageType::PreVote &&
      message.term > term_) {
    step_down(message.term, result, true);
  }

  switch (message.type) {
    case MessageType::PreVote:
      handle_pre_vote(message, result);
      break;
    case MessageType::PreVoteResponse:
      handle_pre_vote_response(message, result);
      break;
    case MessageType::RequestVote:
      handle_request_vote(message, result);
      break;
    case MessageType::RequestVoteResponse:
      handle_request_vote_response(message, result);
      break;
    case MessageType::AppendEntries:
      handle_append_entries(message, result);
      break;
    case MessageType::AppendEntriesResponse:
      handle_append_entries_response(message, result);
      break;
    case MessageType::InstallSnapshot:
      handle_install_snapshot(message, result);
      break;
    case MessageType::InstallSnapshotResponse:
      handle_install_snapshot_response(message, result);
      break;
    case MessageType::TimeoutNow:
      handle_timeout_now(message, result);
      break;
  }
  return result;
}

void RaftNode::handle_pre_vote(const Message& message, StepResult& result) {
  Message response =
      make_message(MessageType::PreVoteResponse, id_, message.from, term_);
  response.vote_term = message.term;
  response.success = message.term > term_ && role_ != Role::Leader &&
                     active_config().contains(message.from) &&
                     log_up_to_date(message.prev_log_index,
                                    message.prev_log_term);
  add_message(result, std::move(response));
}

void RaftNode::handle_pre_vote_response(const Message& message,
                                        StepResult& result) {
  if (message.term > term_) {
    step_down(message.term, result, true);
  }
  if (role_ != Role::PreCandidate ||
      message.vote_term != pre_vote_target_ || !message.success) {
    return;
  }
  pre_votes_.insert(message.from);
  if (quorum_reached(active_config(), pre_votes_)) {
    become_candidate(result);
  }
}

void RaftNode::handle_request_vote(const Message& message,
                                   StepResult& result) {
  Message response =
      make_message(MessageType::RequestVoteResponse, id_, message.from,
                   term_);
  response.vote_term = message.term;
  if (message.term != term_ || message.term == 0) {
    add_message(result, std::move(response));
    return;
  }
  if (voted_for_.has_value() && *voted_for_ != message.from) {
    add_message(result, std::move(response));
    return;
  }
  if (role_ == Role::Leader || role_ == Role::Candidate) {
    add_message(result, std::move(response));
    return;
  }
  if (!active_config().contains(message.from) ||
      !log_up_to_date(message.prev_log_index, message.prev_log_term)) {
    add_message(result, std::move(response));
    return;
  }
  voted_for_ = message.from;
  response.success = true;
  persist_hard_state(result);
  reset_election_timer();
  add_message(result, std::move(response));
}

void RaftNode::handle_request_vote_response(const Message& message,
                                            StepResult& result) {
  if (message.term > term_) {
    step_down(message.term, result, true);
  }
  if (role_ != Role::Candidate || message.vote_term != term_ ||
      !message.success) {
    return;
  }
  votes_.insert(message.from);
  if (quorum_reached(active_config(), votes_)) {
    become_leader(result);
  }
}

void RaftNode::handle_append_entries(const Message& message,
                                     StepResult& result) {
  Message response =
      make_message(MessageType::AppendEntriesResponse, id_, message.from,
                   term_);
  response.read_round = message.read_round;
  if (message.term != term_ || role_ == Role::Leader) {
    add_message(result, std::move(response));
    return;
  }

  if (role_ != Role::Follower) {
    role_ = Role::Follower;
    votes_.clear();
    pre_votes_.clear();
    pre_vote_target_ = 0;
  }
  leader_id_ = message.from;
  reset_election_timer();
  heartbeat_elapsed_ = 0;

  if (message.prev_log_index < snapshot_.last_included_index) {
    response.conflict_term = 0;
    response.conflict_index = snapshot_.last_included_index + 1U;
    add_message(result, std::move(response));
    return;
  }
  if (message.prev_log_index > last_index()) {
    response.conflict_term = 0;
    response.conflict_index = last_index() + 1U;
    add_message(result, std::move(response));
    return;
  }
  if (term_at(message.prev_log_index) != message.prev_log_term) {
    Term conflict_term = term_at(message.prev_log_index);
    Index conflict_index = message.prev_log_index;
    if (message.prev_log_index == snapshot_.last_included_index) {
      response.conflict_term = conflict_term;
      response.conflict_index = conflict_index;
      add_message(result, std::move(response));
      return;
    }
    while (conflict_index > first_index() &&
           term_at(conflict_index - 1U) == conflict_term) {
      conflict_index -= 1U;
    }
    response.conflict_term = conflict_term;
    response.conflict_index = conflict_index;
    add_message(result, std::move(response));
    return;
  }

  std::vector<LogEntry> appended;
  Index acknowledged = message.prev_log_index;
  for (const LogEntry& incoming : message.entries) {
    if (incoming.index <= snapshot_.last_included_index) {
      continue;
    }
    if (incoming.index > last_index()) {
      if (incoming.index != last_index() + 1U) {
        response.success = false;
        response.conflict_term = 0;
        response.conflict_index = last_index() + 1U;
        add_message(result, std::move(response));
        return;
      }
      entries_.push_back(incoming);
      appended.push_back(incoming);
      acknowledged = incoming.index;
      continue;
    }
    if (entry_at(incoming.index).term != incoming.term) {
      truncate_suffix(incoming.index, result);
      entries_.push_back(incoming);
      appended.push_back(incoming);
      acknowledged = incoming.index;
      continue;
    }
    acknowledged = incoming.index;
  }
  if (!appended.empty()) {
    persist_append(appended, result);
  }

  Index new_commit = commit_index_;
  if (message.leader_commit > new_commit) {
    new_commit = std::min(message.leader_commit, last_index());
  }
  if (new_commit > commit_index_) {
    advance_commit(new_commit, result);
  }

  response.success = true;
  response.match_index = acknowledged;
  add_message(result, std::move(response));
}

void RaftNode::handle_append_entries_response(const Message& message,
                                              StepResult& result) {
  if (message.term > term_) {
    step_down(message.term, result, true);
  }
  if (role_ != Role::Leader || message.term != term_) {
    return;
  }

  if (message.read_round != 0) {
    PendingRead* pending = nullptr;
    for (auto& item : pending_reads_) {
      if (item.second.round == message.read_round) {
        pending = &item.second;
        break;
      }
    }
    if (pending != nullptr && active_config().contains(message.from)) {
      if (std::find(pending->confirmations.begin(),
                    pending->confirmations.end(),
                    message.from) ==
          pending->confirmations.end()) {
        pending->confirmations.push_back(message.from);
      }
      if (quorum_reached_nodes(active_config(),
                               pending->confirmations)) {
        pending->confirmed = true;
      }
      resolve_reads(result);
    }
  }

  auto iterator = peers_.find(message.from);
  if (iterator == peers_.end()) {
    return;
  }
  Peer& peer = iterator->second;

  if (message.success) {
    Index acknowledged = std::min(message.match_index, last_index());
    if (acknowledged > peer.match_index) {
      peer.match_index = acknowledged;
    }
    if (peer.match_index + 1U > peer.next_index) {
      peer.next_index = peer.match_index + 1U;
    }
    advance_commit(quorum_commit_index(active_config()), result);
    if (role_ == Role::Leader &&
        peer.next_index < snapshot_.last_included_index + 1U) {
      send_snapshot_chunk(message.from, result);
    } else if (role_ == Role::Leader && peer.next_index <= last_index()) {
      send_append_entries(message.from, result, 0);
    }
    return;
  }

  Index next = 0;
  if (message.conflict_term != 0) {
    for (auto entry = entries_.rbegin(); entry != entries_.rend();
         ++entry) {
      if (entry->term == message.conflict_term) {
        next = entry->index + 1U;
        break;
      }
      if (entry->term < message.conflict_term) {
        break;
      }
    }
  }
  if (next == 0) {
    next = message.conflict_index;
  }
  if (next < 1U) {
    next = 1U;
  }
  if (next > last_index() + 1U) {
    next = last_index() + 1U;
  }
  peer.next_index = next;
  send_append_entries(message.from, result, 0);
}

void RaftNode::handle_install_snapshot(const Message& message,
                                       StepResult& result) {
  Message response =
      make_message(MessageType::InstallSnapshotResponse, id_, message.from,
                   term_);
  response.snapshot_index = message.snapshot_index;
  response.match_index = snapshot_.last_included_index;
  response.total_size = message.total_size;
  if (message.term != term_ || role_ == Role::Leader ||
      message.snapshot_index == 0) {
    add_message(result, std::move(response));
    return;
  }

  if (role_ != Role::Follower) {
    role_ = Role::Follower;
    votes_.clear();
    pre_votes_.clear();
    pre_vote_target_ = 0;
  }
  leader_id_ = message.from;
  reset_election_timer();
  heartbeat_elapsed_ = 0;

  if (message.snapshot_index <= snapshot_.last_included_index) {
    response.success = true;
    response.next_offset = message.total_size;
    response.match_index = snapshot_.last_included_index;
    add_message(result, std::move(response));
    return;
  }
  if (message.snapshot_index <= commit_index_) {
    response.success = true;
    response.next_offset = message.total_size;
    response.match_index = message.snapshot_index;
    add_message(result, std::move(response));
    return;
  }
  if (message.offset > message.total_size ||
      message.snapshot_data.size() >
          static_cast<std::size_t>(message.total_size - message.offset)) {
    response.success = false;
    response.next_offset = static_cast<std::uint64_t>(
        incoming_snapshot_.data.size());
    add_message(result, std::move(response));
    return;
  }

  if (!incoming_snapshot_.active ||
      incoming_snapshot_.from != message.from ||
      incoming_snapshot_.index != message.snapshot_index ||
      incoming_snapshot_.term != message.snapshot_term ||
      incoming_snapshot_.total_size != message.total_size) {
    incoming_snapshot_.active = true;
    incoming_snapshot_.from = message.from;
    incoming_snapshot_.index = message.snapshot_index;
    incoming_snapshot_.term = message.snapshot_term;
    incoming_snapshot_.total_size = message.total_size;
    incoming_snapshot_.membership = message.snapshot_membership;
    incoming_snapshot_.data.clear();
  }

  const std::size_t offset = static_cast<std::size_t>(message.offset);
  if (offset > incoming_snapshot_.data.size()) {
    response.success = false;
    response.next_offset =
        static_cast<std::uint64_t>(incoming_snapshot_.data.size());
    add_message(result, std::move(response));
    return;
  }

  const std::size_t overlap =
      std::min(offset + message.snapshot_data.size(),
               incoming_snapshot_.data.size());
  bool prefix_matches = true;
  for (std::size_t i = offset; i < overlap; ++i) {
    if (incoming_snapshot_.data[i] !=
        message.snapshot_data[i - offset]) {
      prefix_matches = false;
      break;
    }
  }
  if (!prefix_matches) {
    incoming_snapshot_.data.clear();
    response.success = false;
    response.next_offset = 0;
    add_message(result, std::move(response));
    return;
  }
  if (offset + message.snapshot_data.size() >
      incoming_snapshot_.data.size()) {
    incoming_snapshot_.data.insert(
        incoming_snapshot_.data.end(),
        message.snapshot_data.begin() +
            static_cast<std::ptrdiff_t>(
                incoming_snapshot_.data.size() - offset),
        message.snapshot_data.end());
  }

  if (incoming_snapshot_.data.size() ==
      static_cast<std::size_t>(message.total_size)) {
    Snapshot complete;
    complete.last_included_index = message.snapshot_index;
    complete.last_included_term = message.snapshot_term;
    complete.data = std::move(incoming_snapshot_.data);
    complete.membership = incoming_snapshot_.membership;
    if (complete.membership.empty()) {
      complete.membership = active_config();
    }
    apply_snapshot(complete, result, true);
    response.success = true;
    response.next_offset = message.total_size;
    response.match_index = message.snapshot_index;
    add_message(result, std::move(response));
    return;
  }

  response.success = true;
  response.next_offset =
      static_cast<std::uint64_t>(incoming_snapshot_.data.size());
  add_message(result, std::move(response));
}

void RaftNode::handle_install_snapshot_response(const Message& message,
                                                StepResult& result) {
  if (message.term > term_) {
    step_down(message.term, result, true);
  }
  if (role_ != Role::Leader || message.term != term_) {
    return;
  }
  auto iterator = peers_.find(message.from);
  if (iterator == peers_.end()) {
    return;
  }
  Peer& peer = iterator->second;
  if (message.snapshot_index != snapshot_.last_included_index) {
    return;
  }
  if (message.success) {
    if (message.match_index > peer.match_index) {
      peer.match_index = message.match_index;
    }
    if (peer.next_index <= message.match_index) {
      peer.next_index = message.match_index + 1U;
    }
    peer.snapshot_offset = std::max(
        peer.snapshot_offset,
        std::min(message.next_offset,
                 static_cast<std::uint64_t>(snapshot_.data.size())));
    maybe_advance_snapshot_stream(message.from, result, false);
    return;
  }
  const std::uint64_t total =
      static_cast<std::uint64_t>(snapshot_.data.size());
  peer.snapshot_offset =
      std::min(message.next_offset, total);
  peer.snapshot_stream_active = true;
  peer.snapshot_stream_index = snapshot_.last_included_index;
  peer.snapshot_stream_term = snapshot_.last_included_term;
  maybe_advance_snapshot_stream(message.from, result, false);
}

void RaftNode::handle_timeout_now(const Message& message,
                                  StepResult& result) {
  if (message.term < term_ || role_ == Role::Leader ||
      !active_config().contains(id_)) {
    return;
  }
  start_immediate_election(result);
}

StepResult RaftNode::Read(std::uint64_t read_id) {
  StepResult result;
  if (role_ != Role::Leader) {
    ReadResult read;
    read.id = read_id;
    read.success = false;
    read.error = "not leader";
    result.reads.push_back(std::move(read));
    return result;
  }
  if (pending_reads_.count(read_id) != 0U) {
    ReadResult read;
    read.id = read_id;
    read.success = false;
    read.error = "duplicate read id";
    result.reads.push_back(std::move(read));
    return result;
  }
  PendingRead pending;
  pending.id = read_id;
  pending.round = next_read_round_;
  next_read_round_ += 1U;
  if (next_read_round_ == 0) {
    next_read_round_ = 1;
  }
  pending.index = commit_index_;
  pending.confirmations.push_back(id_);
  if (quorum_reached_nodes(active_config(), pending.confirmations)) {
    pending.confirmed = true;
  }
  pending_reads_[read_id] = pending;
  if (!pending.confirmed) {
    send_heartbeat_round(pending.round, result);
  }
  resolve_reads(result);
  return result;
}

}  // namespace raft
