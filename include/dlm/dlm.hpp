#pragma once

// Embeddable DLM (Distributed Lock Manager) lock-resource state machine,
// modelling the VMS/Linux DLM semantics used by OCFS2/GFS2 control planes.
//
//  - 6 lock modes (NL/CR/CW/PR/PW/EX) with the classic 6x6 compatibility
//    matrix.
//  - Three queues per resource: Granted, Converting (in-place up/downgrade
//    requests, strictly prioritized over new requests) and Waiting.
//  - BAST (blocking AST) callbacks pushed to every granted holder that
//    blocks a pending request, carrying the highest demanded mode.
//  - 32/64-byte Lock Value Block (LVB) written back only when a PW/EX
//    holder downgrades or unlocks; LVB_INVALID propagation on node crash.
//  - Deterministic conversion-deadlock detection (EDEADLK).

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace dlm {

// Lock modes ordered by increasing exclusivity; the ordinal doubles as the
// "demand level" used to pick the highest mode for BAST delivery.
enum class LockMode : std::uint8_t {
  NL = 0,  // null
  CR = 1,  // concurrent read
  CW = 2,  // concurrent write
  PR = 3,  // protected read
  PW = 4,  // protected write
  EX = 5,  // exclusive
};

const char* to_string(LockMode mode) noexcept;

// VMS/Linux DLM 6x6 compatibility matrix: may a lock already held in
// `granted` coexist with a new request for `requested`?
bool compatible(LockMode granted, LockMode requested) noexcept;

enum class LockStatus : std::uint8_t {
  Granted = 0,  // request completed (synchronously or via completion AST)
  Queued = 1,   // parked on the Converting/Waiting queue
  Deadlock = 2, // EDEADLK: conversion cycle detected, original mode kept
};

enum class QueueState : std::uint8_t {
  Granted = 0,
  Converting = 1,
  Waiting = 2,
};

constexpr std::size_t kLvbSize32 = 32;
constexpr std::size_t kLvbSize64 = 64;
constexpr std::size_t kMaxLvbSize = kLvbSize64;

// Lock Value Block snapshot of a resource. valid == false means
// LVB_INVALID: the last PW/EX holder crashed, callers must re-read the
// metadata from disk instead of trusting the cached value.
struct Lvb {
  std::array<std::uint8_t, kMaxLvbSize> data{};
  std::size_t size = 0;  // configured size (32 or 64 bytes)
  bool valid = false;
};

class Lock;
class LockResource;

// Blocking AST: delivered to a granted holder that blocks a pending
// request; `demanded` is the highest mode currently demanded of it.
using BastCallback = std::function<void(Lock& holder, LockMode demanded)>;
// Completion AST: fired when a queued request is finally granted.
using CompletionCallback = std::function<void(Lock& lock, LockStatus status)>;

class LockResource {
 public:
  const std::string& name() const noexcept { return name_; }
  const Lvb& lvb() const noexcept { return lvb_; }
  std::size_t granted_count() const noexcept { return granted_.size(); }
  std::size_t converting_count() const noexcept { return converting_.size(); }
  std::size_t waiting_count() const noexcept { return waiting_.size(); }

  LockResource(const LockResource&) = delete;
  LockResource& operator=(const LockResource&) = delete;

 private:
  friend class Dlm;
  LockResource(std::string name, std::size_t lvb_size);

  std::string name_;
  Lvb lvb_;
  std::list<Lock*> granted_;     // holds mode now (incl. converting locks)
  std::list<Lock*> converting_;  // subset of granted_ with pending upgrade
  std::list<Lock*> waiting_;     // brand-new requests, not yet granted
};

class Lock {
 public:
  std::uint64_t id() const noexcept { return id_; }
  std::uint32_t node() const noexcept { return node_; }
  LockMode granted_mode() const noexcept { return granted_; }
  LockMode requested_mode() const noexcept { return requested_; }
  QueueState queue_state() const noexcept { return queue_; }
  LockResource& resource() const noexcept { return *res_; }

  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;

 private:
  friend class Dlm;
  Lock(std::uint64_t id, std::uint32_t node, LockResource& res)
      : id_(id), node_(node), res_(&res) {}

  std::uint64_t id_;
  std::uint32_t node_;
  LockResource* res_;
  LockMode granted_ = LockMode::NL;
  LockMode requested_ = LockMode::NL;
  QueueState queue_ = QueueState::Granted;
  LockMode bast_level_ = LockMode::NL;  // highest BAST already delivered
  std::vector<std::uint8_t> staged_lvb_;
  std::list<Lock*>::iterator granted_it_{};
  std::list<Lock*>::iterator queue_it_{};
};

class Dlm {
 public:
  // lvb_size must be kLvbSize32 or kLvbSize64.
  explicit Dlm(std::size_t lvb_size = kLvbSize64);

  LockResource& resource(const std::string& name);

  // New lock request. Granted immediately when compatible with the Granted
  // set and every queued request ahead of it, otherwise parked on Waiting.
  Lock& lock(std::uint32_t node, LockResource& res, LockMode mode);

  // In-place mode conversion. Downgrades complete synchronously; upgrades
  // either complete synchronously, park on the Converting queue (Queued),
  // or lose a conversion-cycle race (Deadlock, original mode retained).
  LockStatus convert(Lock& l, LockMode target);

  void unlock(Lock& l);

  // Crash semantics: every lock of the node vanishes without LVB
  // write-back; resources where it held PW/EX get LVB_INVALID.
  void node_failure(std::uint32_t node);

  // Stage the value this node will publish when it releases PW/EX.
  void stage_lvb(Lock& l, const std::uint8_t* data, std::size_t len);
  void stage_lvb(Lock& l, const std::vector<std::uint8_t>& data) {
    stage_lvb(l, data.data(), data.size());
  }

  void set_bast_callback(BastCallback cb) { bast_cb_ = std::move(cb); }
  void set_completion_callback(CompletionCallback cb) {
    completion_cb_ = std::move(cb);
  }

 private:
  bool grantable_new(const LockResource& res, const Lock* self,
                     LockMode mode) const;
  bool grantable_convert(const LockResource& res, const Lock& self,
                         LockMode mode) const;
  void grant_new(Lock& l, LockMode mode);
  void detach(Lock& l);
  void process_queues(LockResource& res);
  void deliver_basts(LockResource& res, Lock& requester, LockMode mode);
  void write_back_lvb(Lock& l);

  std::size_t lvb_size_;
  std::uint64_t next_lock_id_ = 1;
  std::unordered_map<std::string, std::unique_ptr<LockResource>> resources_;
  std::unordered_map<std::uint64_t, std::unique_ptr<Lock>> locks_;
  BastCallback bast_cb_;
  CompletionCallback completion_cb_;
};

}  // namespace dlm
