#include "dlm/dlm.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace dlm {

namespace {

bool more_exclusive(LockMode a, LockMode b) noexcept {
  return static_cast<std::uint8_t>(a) > static_cast<std::uint8_t>(b);
}

bool is_write_mode(LockMode m) noexcept {
  return m == LockMode::PW || m == LockMode::EX;
}

}  // namespace

const char* to_string(LockMode mode) noexcept {
  switch (mode) {
    case LockMode::NL:
      return "NL";
    case LockMode::CR:
      return "CR";
    case LockMode::CW:
      return "CW";
    case LockMode::PR:
      return "PR";
    case LockMode::PW:
      return "PW";
    case LockMode::EX:
      return "EX";
  }
  return "?";
}

bool compatible(LockMode granted, LockMode requested) noexcept {
  if (granted == LockMode::NL || requested == LockMode::NL) {
    return true;
  }
  switch (granted) {
    case LockMode::CR:
      return requested == LockMode::CR || requested == LockMode::CW ||
             requested == LockMode::PR;
    case LockMode::CW:
      return requested == LockMode::CR || requested == LockMode::CW;
    case LockMode::PR:
      return requested == LockMode::CR || requested == LockMode::PR;
    case LockMode::PW:
    case LockMode::EX:
      return false;
    case LockMode::NL:
      return true;  // unreachable, handled above
  }
  return false;
}

LockResource::LockResource(std::string name, std::size_t lvb_size)
    : name_(std::move(name)) {
  lvb_.size = lvb_size;
  lvb_.valid = false;
}

Dlm::Dlm(std::size_t lvb_size) : lvb_size_(lvb_size) {
  if (lvb_size != kLvbSize32 && lvb_size != kLvbSize64) {
    throw std::invalid_argument("LVB size must be 32 or 64 bytes");
  }
}

LockResource& Dlm::resource(const std::string& name) {
  auto it = resources_.find(name);
  if (it != resources_.end()) {
    return *it->second;
  }
  auto res = std::unique_ptr<LockResource>(new LockResource(name, lvb_size_));
  LockResource& ref = *res;
  resources_.emplace(name, std::move(res));
  return ref;
}

bool Dlm::grantable_new(const LockResource& res, const Lock* self,
                        LockMode mode) const {
  for (const Lock* g : res.granted_) {
    if (g != self && !compatible(g->granted_, mode)) {
      return false;
    }
  }
  // Queued requests ahead of a new one must not be starved: the new mode
  // has to be compatible with everything already parked.
  for (const Lock* c : res.converting_) {
    if (c != self && !compatible(c->requested_, mode)) {
      return false;
    }
  }
  for (const Lock* w : res.waiting_) {
    if (w == self) {
      break;  // only requests parked ahead of `self` count
    }
    if (!compatible(w->requested_, mode)) {
      return false;
    }
  }
  return true;
}

bool Dlm::grantable_convert(const LockResource& res, const Lock& self,
                            LockMode mode) const {
  for (const Lock* g : res.granted_) {
    if (g != &self && !compatible(g->granted_, mode)) {
      return false;
    }
  }
  // Converting requests ahead of this one keep their priority.
  for (const Lock* c : res.converting_) {
    if (c != &self && !compatible(c->requested_, mode)) {
      return false;
    }
  }
  return true;
}

void Dlm::grant_new(Lock& l, LockMode mode) {
  LockResource& res = *l.res_;
  l.granted_ = mode;
  l.queue_ = QueueState::Granted;
  l.bast_level_ = LockMode::NL;
  res.granted_.push_back(&l);
  l.granted_it_ = std::prev(res.granted_.end());
}

Lock& Dlm::lock(std::uint32_t node, LockResource& res, LockMode mode) {
  auto owned = std::unique_ptr<Lock>(new Lock(next_lock_id_++, node, res));
  Lock& l = *owned;
  locks_.emplace(l.id_, std::move(owned));
  if (grantable_new(res, &l, mode)) {
    grant_new(l, mode);
  } else {
    l.requested_ = mode;
    l.queue_ = QueueState::Waiting;
    res.waiting_.push_back(&l);
    l.queue_it_ = std::prev(res.waiting_.end());
    deliver_basts(res, l, mode);
  }
  return l;
}

LockStatus Dlm::convert(Lock& l, LockMode target) {
  LockResource& res = *l.res_;
  if (l.queue_ != QueueState::Granted) {
    return LockStatus::Queued;  // a request is already pending on this lock
  }
  if (target == l.granted_) {
    return LockStatus::Granted;
  }

  if (!more_exclusive(target, l.granted_)) {
    // Downgrade: always granted in place. Releasing PW/EX publishes the
    // staged LVB to the resource master.
    const LockMode old = l.granted_;
    l.granted_ = target;
    l.bast_level_ = LockMode::NL;
    if (is_write_mode(old)) {
      write_back_lvb(l);
    }
    process_queues(res);
    return LockStatus::Granted;
  }

  // Conversion-deadlock detection: if a granted blocker is itself parked on
  // the Converting queue waiting for a mode that conflicts with the mode we
  // still hold, the two upgrades form a cycle. The later requester loses
  // deterministically (arrival order) and keeps its original mode.
  for (const Lock* g : res.granted_) {
    if (g != &l && g->queue_ == QueueState::Converting &&
        !compatible(g->granted_, target) &&
        !compatible(l.granted_, g->requested_)) {
      return LockStatus::Deadlock;
    }
  }

  if (grantable_convert(res, l, target)) {
    l.granted_ = target;
    l.bast_level_ = LockMode::NL;
    process_queues(res);
    return LockStatus::Granted;
  }

  l.requested_ = target;
  l.queue_ = QueueState::Converting;
  res.converting_.push_back(&l);
  l.queue_it_ = std::prev(res.converting_.end());
  deliver_basts(res, l, target);
  return LockStatus::Queued;
}

void Dlm::unlock(Lock& l) {
  LockResource& res = *l.res_;
  if (l.queue_ != QueueState::Waiting && is_write_mode(l.granted_)) {
    write_back_lvb(l);
  }
  detach(l);
  locks_.erase(l.id_);
  process_queues(res);
}

void Dlm::node_failure(std::uint32_t node) {
  std::vector<Lock*> doomed;
  for (const auto& entry : locks_) {
    if (entry.second->node_ == node) {
      doomed.push_back(entry.second.get());
    }
  }
  std::vector<LockResource*> affected;
  for (Lock* l : doomed) {
    LockResource& res = *l->res_;
    if (l->queue_ != QueueState::Waiting && is_write_mode(l->granted_)) {
      // Dirty LVB died with the node: invalidate so the next acquirer
      // re-reads metadata from disk.
      res.lvb_.valid = false;
    }
    detach(*l);
    locks_.erase(l->id_);
    if (std::find(affected.begin(), affected.end(), &res) == affected.end()) {
      affected.push_back(&res);
    }
  }
  for (LockResource* res : affected) {
    process_queues(*res);
  }
}

void Dlm::stage_lvb(Lock& l, const std::uint8_t* data, std::size_t len) {
  if (len > l.res_->lvb_.size) {
    throw std::invalid_argument("staged LVB exceeds resource LVB size");
  }
  l.staged_lvb_.assign(data, data + len);
}

void Dlm::detach(Lock& l) {
  LockResource& res = *l.res_;
  switch (l.queue_) {
    case QueueState::Granted:
      res.granted_.erase(l.granted_it_);
      break;
    case QueueState::Converting:
      res.granted_.erase(l.granted_it_);
      res.converting_.erase(l.queue_it_);
      break;
    case QueueState::Waiting:
      res.waiting_.erase(l.queue_it_);
      break;
  }
  l.queue_ = QueueState::Granted;
  l.requested_ = LockMode::NL;
}

void Dlm::process_queues(LockResource& res) {
  std::vector<Lock*> completed;

  // Converting queue first: in-place conversions outrank new requests.
  while (!res.converting_.empty()) {
    Lock* c = res.converting_.front();
    if (!grantable_convert(res, *c, c->requested_)) {
      break;
    }
    res.converting_.pop_front();
    c->granted_ = c->requested_;
    c->requested_ = LockMode::NL;
    c->queue_ = QueueState::Granted;
    c->bast_level_ = LockMode::NL;
    completed.push_back(c);
  }

  // Then the Waiting queue, strictly FIFO.
  while (!res.waiting_.empty()) {
    Lock* w = res.waiting_.front();
    const LockMode mode = w->requested_;
    if (!grantable_new(res, w, mode)) {
      break;
    }
    res.waiting_.pop_front();
    w->requested_ = LockMode::NL;
    grant_new(*w, mode);
    completed.push_back(w);
  }

  if (completion_cb_) {
    for (Lock* l : completed) {
      completion_cb_(*l, LockStatus::Granted);
    }
  }

  // Grants may have installed new blockers for whatever is still parked
  // (e.g. a cascade): push fresh BASTs to the holders now in the way.
  if (!res.converting_.empty()) {
    Lock* head = res.converting_.front();
    deliver_basts(res, *head, head->requested_);
  }
  if (!res.waiting_.empty()) {
    Lock* head = res.waiting_.front();
    deliver_basts(res, *head, head->requested_);
  }
}

void Dlm::deliver_basts(LockResource& res, Lock& requester, LockMode mode) {
  std::vector<Lock*> targets;
  for (Lock* g : res.granted_) {
    if (g == &requester || compatible(g->granted_, mode)) {
      continue;
    }
    // Only notify when the demanded mode exceeds what this holder has
    // already been asked to satisfy: the BAST carries the highest demand.
    if (more_exclusive(mode, g->bast_level_)) {
      g->bast_level_ = mode;
      targets.push_back(g);
    }
  }
  if (bast_cb_) {
    for (Lock* t : targets) {
      bast_cb_(*t, mode);
    }
  }
}

void Dlm::write_back_lvb(Lock& l) {
  if (l.staged_lvb_.empty()) {
    return;
  }
  LockResource& res = *l.res_;
  res.lvb_.data.fill(0);
  std::copy(l.staged_lvb_.begin(), l.staged_lvb_.end(), res.lvb_.data.begin());
  res.lvb_.valid = true;
}

}  // namespace dlm
