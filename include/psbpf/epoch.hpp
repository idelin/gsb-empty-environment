#pragma once

#include <atomic>
#include <cstdint>
#include <new>
#include <thread>

namespace psbpf {

// Quiescent-state read-side domain backing the double-buffered policy
// table. Each reader thread registers one slot and raises its in-critical
// flag before loading the active epoch pointer; it lowers the flag when
// leaving the critical section. A committer that has published a new epoch
// waits until every registered slot is observed quiescent before recycling
// the retired generation.
//
// The enter-before-pointer-load ordering is the key safety property: any
// reader that can still dereference the retired pointer necessarily raised
// its flag before its pointer load, which is sequenced before the atomic
// swap that retired the generation.
class RcuDomain {
 public:
  static constexpr unsigned kMaxReaderSlots = 256;

  RcuDomain() {
    for (auto& flag : reader_flags_) {
      flag.store(0U, std::memory_order_relaxed);
    }
  }

  RcuDomain(const RcuDomain&) = delete;
  RcuDomain& operator=(const RcuDomain&) = delete;

  // Allocates a reader slot. Returns the slot index (0..kMaxReaderSlots-1).
  // Returns kInvalidSlot when the slot table is exhausted.
  unsigned register_reader() noexcept {
    const unsigned slot = next_slot_.fetch_add(1U, std::memory_order_seq_cst);
    if (slot >= kMaxReaderSlots) {
      next_slot_.store(kMaxReaderSlots, std::memory_order_seq_cst);
      return kInvalidSlot;
    }
    reader_flags_[slot].store(0U, std::memory_order_seq_cst);
    return slot;
  }

  void enter(unsigned slot) noexcept {
    if (slot >= kMaxReaderSlots) return;
    reader_flags_[slot].store(1U, std::memory_order_seq_cst);
  }

  void leave(unsigned slot) noexcept {
    if (slot >= kMaxReaderSlots) return;
    reader_flags_[slot].store(0U, std::memory_order_seq_cst);
  }

  bool in_critical_section(unsigned slot) const noexcept {
    if (slot >= kMaxReaderSlots) return false;
    return reader_flags_[slot].load(std::memory_order_seq_cst) != 0U;
  }

  unsigned registered_readers() const noexcept {
    return next_slot_.load(std::memory_order_seq_cst);
  }

  // Blocks until every registered reader slot is outside a critical
  // section. Readers only hold the section for a bounded lookup, so this
  // is a short grace wait in practice.
  void wait_for_quiescence() noexcept {
    const unsigned slots = next_slot_.load(std::memory_order_seq_cst);
    for (unsigned slot = 0; slot < slots; ++slot) {
      unsigned spins = 0;
      while (reader_flags_[slot].load(std::memory_order_seq_cst) != 0U) {
        if ((++spins & 0xFFU) == 0U) {
          std::this_thread::yield();
        }
      }
    }
  }

  static constexpr unsigned kInvalidSlot = 0xFFFFFFFFU;

 private:
  alignas(64) std::atomic<unsigned> reader_flags_[kMaxReaderSlots];
  std::atomic<unsigned> next_slot_{0};
};

}  // namespace psbpf
