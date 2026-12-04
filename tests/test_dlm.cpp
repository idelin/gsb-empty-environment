#include "dlm/dlm.hpp"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

using dlm::Lock;
using dlm::LockMode;
using dlm::LockStatus;
using dlm::QueueState;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                               \
  do {                                                            \
    ++g_checks;                                                   \
    if (!(cond)) {                                                \
      ++g_failures;                                               \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                             \
  } while (0)

const LockMode kModes[6] = {LockMode::NL, LockMode::CR, LockMode::CW,
                            LockMode::PR, LockMode::PW, LockMode::EX};

// VMS/Linux DLM matrix, rows = granted mode, cols = requested mode.
const bool kExpected[6][6] = {
    /* NL */ {true, true, true, true, true, true},
    /* CR */ {true, true, true, true, false, false},
    /* CW */ {true, true, true, false, false, false},
    /* PR */ {true, true, false, true, false, false},
    /* PW */ {true, false, false, false, false, false},
    /* EX */ {true, false, false, false, false, false},
};

std::vector<std::uint8_t> make_payload(unsigned int seed, std::size_t n) {
  std::vector<std::uint8_t> v(n);
  for (std::size_t i = 0; i < n; ++i) {
    v[i] = static_cast<std::uint8_t>((seed + i) & 0xFFu);
  }
  return v;
}

struct BastEvent {
  std::uint64_t lock_id;
  LockMode demanded;
};

// 1) Full 6x6 compatibility matrix, both as a pure function and as
//    observable grant/queue behaviour of the state machine.
void test_matrix() {
  for (std::size_t g = 0; g < 6; ++g) {
    for (std::size_t r = 0; r < 6; ++r) {
      CHECK(dlm::compatible(kModes[g], kModes[r]) == kExpected[g][r]);
    }
  }
  for (std::size_t g = 0; g < 6; ++g) {
    for (std::size_t r = 0; r < 6; ++r) {
      dlm::Dlm d;
      dlm::LockResource& res = d.resource("inode");
      Lock& a = d.lock(1, res, kModes[g]);
      CHECK(a.queue_state() == QueueState::Granted);
      Lock& b = d.lock(2, res, kModes[r]);
      if (kExpected[g][r]) {
        CHECK(b.queue_state() == QueueState::Granted);
        CHECK(b.granted_mode() == kModes[r]);
      } else {
        CHECK(b.queue_state() == QueueState::Waiting);
        // Releasing the blocker must grant the queued request in order.
        d.unlock(a);
        CHECK(b.queue_state() == QueueState::Granted);
      }
    }
  }
}

// 2) Multi-node BAST cascade: EX holder is asked down by a PW waiter, the
//    freshly granted PW holder is in turn asked down by a PR waiter, and
//    the LVB follows each PW/EX release.
void test_bast_cascade() {
  dlm::Dlm d(dlm::kLvbSize64);
  dlm::LockResource& res = d.resource("meta");
  std::vector<BastEvent> basts;
  d.set_bast_callback([&](Lock& h, LockMode m) {
    basts.push_back({h.id(), m});
  });

  Lock& a = d.lock(1, res, LockMode::EX);
  const std::vector<std::uint8_t> payload_a = make_payload(0x10, 64);
  d.stage_lvb(a, payload_a);

  Lock& b = d.lock(2, res, LockMode::PW);
  CHECK(b.queue_state() == QueueState::Waiting);
  CHECK(basts.size() == 1);
  CHECK(basts[0].lock_id == a.id() && basts[0].demanded == LockMode::PW);

  // A second, weaker request must not re-BAST the same holder: the BAST
  // already carries the highest demanded mode (PW > PR).
  Lock& c = d.lock(3, res, LockMode::PR);
  CHECK(c.queue_state() == QueueState::Waiting);
  CHECK(basts.size() == 1);

  // A downgrades EX -> NL: LVB is written back, B (PW) is granted, and the
  // cascade immediately pushes a fresh BAST onto the new blocker B.
  CHECK(d.convert(a, LockMode::NL) == LockStatus::Granted);
  CHECK(res.lvb().valid);
  CHECK(std::memcmp(res.lvb().data.data(), payload_a.data(), 64) == 0);
  CHECK(b.queue_state() == QueueState::Granted);
  CHECK(b.granted_mode() == LockMode::PW);
  CHECK(c.queue_state() == QueueState::Waiting);
  CHECK(basts.size() == 2);
  CHECK(basts[1].lock_id == b.id() && basts[1].demanded == LockMode::PR);

  // B downgrades PW -> PR: its LVB overwrites the resource value and the
  // now-compatible PR waiter is granted.
  const std::vector<std::uint8_t> payload_b = make_payload(0x80, 64);
  d.stage_lvb(b, payload_b);
  CHECK(d.convert(b, LockMode::PR) == LockStatus::Granted);
  CHECK(res.lvb().valid);
  CHECK(std::memcmp(res.lvb().data.data(), payload_b.data(), 64) == 0);
  CHECK(c.queue_state() == QueueState::Granted);
  CHECK(c.granted_mode() == LockMode::PR);
}

// 3) Dual PR -> EX upgrade: the later conversion loses the cycle with
//    EDEADLK and keeps PR; once it steps down, the winner is granted EX.
void test_conversion_deadlock() {
  dlm::Dlm d;
  dlm::LockResource& res = d.resource("inode");
  int completions = 0;
  d.set_completion_callback([&](Lock&, LockStatus s) {
    if (s == LockStatus::Granted) {
      ++completions;
    }
  });

  Lock& a = d.lock(1, res, LockMode::PR);
  Lock& b = d.lock(2, res, LockMode::PR);

  CHECK(d.convert(a, LockMode::EX) == LockStatus::Queued);
  CHECK(a.queue_state() == QueueState::Converting);

  CHECK(d.convert(b, LockMode::EX) == LockStatus::Deadlock);
  CHECK(b.queue_state() == QueueState::Granted);
  CHECK(b.granted_mode() == LockMode::PR);  // original mode retained

  CHECK(d.convert(b, LockMode::NL) == LockStatus::Granted);
  CHECK(a.queue_state() == QueueState::Granted);
  CHECK(a.granted_mode() == LockMode::EX);
  CHECK(completions == 1);
}

// 4) Crash of a PW/EX holder invalidates the LVB; crash of a read-mode
//    holder does not. Normal PW/EX release publishes the staged value.
void test_lvb_crash_and_writeback() {
  dlm::Dlm d(dlm::kLvbSize64);
  dlm::LockResource& res = d.resource("meta");

  Lock& a = d.lock(1, res, LockMode::EX);
  d.stage_lvb(a, make_payload(0x20, 64));
  d.node_failure(1);        // crashed while holding EX: staged value lost
  CHECK(!res.lvb().valid);  // LVB_INVALID

  Lock& b = d.lock(2, res, LockMode::PR);
  CHECK(b.queue_state() == QueueState::Granted);
  CHECK(!res.lvb().valid);  // next acquirer must re-read from disk
  d.unlock(b);

  // Clean PW release writes the staged LVB back.
  Lock& c = d.lock(3, res, LockMode::PW);
  const std::vector<std::uint8_t> payload_c = make_payload(0x30, 64);
  d.stage_lvb(c, payload_c);
  CHECK(d.convert(c, LockMode::PR) == LockStatus::Granted);
  CHECK(res.lvb().valid);
  CHECK(std::memcmp(res.lvb().data.data(), payload_c.data(), 64) == 0);

  // Crash of a CR holder leaves the valid LVB untouched.
  Lock& e = d.lock(4, res, LockMode::CR);
  CHECK(e.queue_state() == QueueState::Granted);
  d.node_failure(4);
  CHECK(res.lvb().valid);

  // Crash of a PW holder invalidates it again.
  d.unlock(c);
  Lock& f = d.lock(5, res, LockMode::PW);
  d.stage_lvb(f, make_payload(0x40, 64));
  d.node_failure(5);
  CHECK(!res.lvb().valid);
}

// 5) The Converting queue is drained strictly before the Waiting queue.
void test_converting_priority() {
  dlm::Dlm d;
  dlm::LockResource& res = d.resource("inode");

  Lock& a = d.lock(1, res, LockMode::PR);
  Lock& b = d.lock(2, res, LockMode::PR);
  Lock& c = d.lock(3, res, LockMode::EX);  // parked on Waiting
  CHECK(c.queue_state() == QueueState::Waiting);

  CHECK(d.convert(a, LockMode::EX) == LockStatus::Queued);  // Converting
  CHECK(d.convert(b, LockMode::NL) == LockStatus::Granted);

  // A's conversion outranks C's earlier new-lock request.
  CHECK(a.granted_mode() == LockMode::EX);
  CHECK(c.queue_state() == QueueState::Waiting);

  d.unlock(a);
  CHECK(c.queue_state() == QueueState::Granted);
  CHECK(c.granted_mode() == LockMode::EX);
}

// 6) 32-byte LVB resources, oversize staging rejection, and no write-back
//    from non-write modes.
void test_lvb_sizes_and_staging_rules() {
  dlm::Dlm d32(dlm::kLvbSize32);
  dlm::LockResource& r32 = d32.resource("r32");
  CHECK(r32.lvb().size == dlm::kLvbSize32);

  Lock& a = d32.lock(1, r32, LockMode::EX);
  const std::vector<std::uint8_t> p32 = make_payload(0x50, 32);
  d32.stage_lvb(a, p32);
  CHECK(d32.convert(a, LockMode::NL) == LockStatus::Granted);
  CHECK(r32.lvb().valid);
  CHECK(std::memcmp(r32.lvb().data.data(), p32.data(), 32) == 0);

  Lock& b = d32.lock(2, r32, LockMode::PR);
  bool threw = false;
  try {
    d32.stage_lvb(b, make_payload(0, 33));
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);

  bool bad_size_threw = false;
  try {
    dlm::Dlm bad(48);
  } catch (const std::invalid_argument&) {
    bad_size_threw = true;
  }
  CHECK(bad_size_threw);

  // Downgrading/unlocking from PR must not publish the staged LVB.
  dlm::Dlm d;
  dlm::LockResource& res = d.resource("r");
  Lock& x = d.lock(1, res, LockMode::PR);
  d.stage_lvb(x, make_payload(0x60, 64));
  CHECK(d.convert(x, LockMode::CR) == LockStatus::Granted);
  CHECK(!res.lvb().valid);
  d.unlock(x);
  CHECK(!res.lvb().valid);
}

// 7) Cancelling a still-waiting request and basic queue bookkeeping.
void test_unlock_waiting() {
  dlm::Dlm d;
  dlm::LockResource& res = d.resource("inode");
  Lock& a = d.lock(1, res, LockMode::EX);
  Lock& b = d.lock(2, res, LockMode::PR);
  CHECK(res.waiting_count() == 1);
  d.unlock(b);
  CHECK(res.waiting_count() == 0);
  d.unlock(a);
  CHECK(res.granted_count() == 0);
}

}  // namespace

int main() {
  test_matrix();
  test_bast_cascade();
  test_conversion_deadlock();
  test_lvb_crash_and_writeback();
  test_converting_priority();
  test_lvb_sizes_and_staging_rules();
  test_unlock_waiting();

  if (g_failures == 0) {
    std::printf("ALL TESTS PASSED (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("%d of %d checks FAILED\n", g_failures, g_checks);
  return 1;
}
