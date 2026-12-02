#pragma once

#include "s3boot_guard/Verifier.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace s3bs {

// Abstract execution bus.  A real firmware host implements this against
// MMIO/IO/PCI accessors (or a guarded hypervisor page); the library ships
// SandboxBus as a deterministic in-process model for testing and for
// offline sandbox replay.
class IExecutionBus {
 public:
  virtual ~IExecutionBus() = default;

  virtual std::uint64_t ReadMemory(std::uint64_t address, Width width) = 0;
  virtual void WriteMemory(std::uint64_t address, Width width,
                          std::uint64_t value) = 0;

  virtual std::uint64_t ReadIo(std::uint16_t port, Width width) = 0;
  virtual void WriteIo(std::uint16_t port, Width width,
                       std::uint64_t value) = 0;

  virtual std::uint64_t ReadPciConfig(std::uint8_t bus, std::uint8_t device,
                                     std::uint8_t function,
                                     std::uint16_t reg, Width width) = 0;
  virtual void WritePciConfig(std::uint8_t bus, std::uint8_t device,
                             std::uint8_t function, std::uint16_t reg,
                             Width width, std::uint64_t value) = 0;
};

// Deterministic software bus: sparse byte-addressed memory, a 64 KiB I/O
// space and sparse PCI configuration space.  All width accesses are
// assembled little-endian from byte storage.
class SandboxBus : public IExecutionBus {
 public:
  struct Access {
    enum class Kind { MemoryRead, MemoryWrite, IoRead, IoWrite,
                      PciRead, PciWrite } kind;
    std::uint64_t address = 0;  // Memory/IO address or packed PCI address.
    Width width = Width::Uint8;
    std::uint64_t value = 0;
  };

  std::vector<Access> trace;
  bool record_trace = true;

  std::uint64_t ReadMemory(std::uint64_t address, Width width) override;
  void WriteMemory(std::uint64_t address, Width width,
                   std::uint64_t value) override;
  std::uint64_t ReadIo(std::uint16_t port, Width width) override;
  void WriteIo(std::uint16_t port, Width width,
               std::uint64_t value) override;
  std::uint64_t ReadPciConfig(std::uint8_t bus, std::uint8_t device,
                             std::uint8_t function, std::uint16_t reg,
                             Width width) override;
  void WritePciConfig(std::uint8_t bus, std::uint8_t device,
                     std::uint8_t function, std::uint16_t reg,
                     Width width, std::uint64_t value) override;

  // Test/host helpers for preloading and asserting modeled state.
  void MemLoad(std::uint64_t address, const std::uint8_t* bytes,
               std::size_t length);
  void MemStoreBytes(std::uint64_t address, const std::vector<std::uint8_t>& bytes);
  std::uint8_t MemPeek8(std::uint64_t address) const;
  std::uint32_t MemPeek32(std::uint64_t address) const;
  std::uint64_t MemPeek64(std::uint64_t address) const;

  std::uint8_t IoPeek8(std::uint16_t port) const;
  std::uint32_t IoPeek32(std::uint16_t port) const;

  std::uint8_t PciPeek8(std::uint8_t bus, std::uint8_t device,
                        std::uint8_t function, std::uint16_t reg) const;
  std::uint32_t PciPeek32(std::uint8_t bus, std::uint8_t device,
                          std::uint8_t function, std::uint16_t reg) const;

  void ClearTrace() { trace.clear(); }

 private:
  std::unordered_map<std::uint64_t, std::uint8_t> memory_;
  std::array<std::uint8_t, 0x10000> io_{};
  std::unordered_map<std::uint32_t, std::uint8_t> pci_;

  static std::uint32_t PciKey(std::uint8_t bus, std::uint8_t device,
                              std::uint8_t function, std::uint16_t reg) noexcept {
    return (static_cast<std::uint32_t>(bus) << 24) |
           (static_cast<std::uint32_t>(device) << 19) |
           (static_cast<std::uint32_t>(function) << 16) |
           static_cast<std::uint32_t>(reg);
  }
};

struct DispatchCall {
  std::size_t record_index = 0;
  std::uint64_t entry_point = 0;
  std::uint64_t context = 0;
};

struct ReplayStep {
  std::size_t record_index = 0;
  std::uint8_t opcode = 0;
  IssueCode status = IssueCode::Ok;
  std::string detail;
};

struct ReplayOptions {
  // Refuse to replay a report whose verification did not pass.
  bool require_verified = true;

  // Safety cap on iterations of a single MEM_POLL during sandbox replay
  // (independent of the policy budget; keeps adversarial loops bounded).
  std::uint64_t max_poll_iterations = 1'000'000;

  // Invoked for every whitelisted DISPATCH/DISPATCH_2 target.  The host
  // may route to a simulated entry or a guarded native trampoline.  Return
  // false to abort replay with ReplayDispatchHandlerFailed.
  using DispatchHandler =
      std::function<bool(std::uint64_t entryPoint, std::uint64_t context)>;
  DispatchHandler dispatch_handler;

  // Optional observer for each poll iteration (e.g. to model a register
  // that becomes ready after N reads).  Return true to force readiness.
  using PollObserver =
      std::function<bool(const Record& poll, std::uint64_t currentValue,
                         std::uint64_t iteration)>;
  PollObserver poll_observer;
};

struct ReplayResult {
  bool completed = false;       // Walked every record to the terminator.
  bool policy_blocked = false; // A policy check refused an operation.
  Issue block_issue;           // The refusing issue (if policy_blocked).
  IssueCode runtime_status = IssueCode::Ok;  // Poll timeout / bus error etc.
  std::string runtime_message;
  std::size_t executed_records = 0;
  std::vector<ReplayStep> steps;
  std::vector<DispatchCall> dispatch_calls;
};

// Replay a verified (or structurally decoded) script against a bus.  The
// policy is re-evaluated for every record immediately before execution, so
// replay is safe even if the ParsedTable was produced outside VerifyTable.
ReplayResult ReplayTable(const VerificationReport& report,
                         const Policy& policy, IExecutionBus& bus,
                         ReplayOptions options = {});

// Verify then replay in one call.  If verification fails the script is not
// executed and the first issue is returned as the block reason.
ReplayResult VerifyAndReplay(const std::vector<std::uint8_t>& table,
                             const Policy& policy, IExecutionBus& bus,
                             ReplayOptions options = {});

}  // namespace s3bs
