#pragma once

#include "s3boot_guard/Sha256.hpp"
#include "s3boot_guard/WireFormat.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace s3bs {

// A half-open physical address interval [base, limit).
struct MemoryRange {
  std::uint64_t base = 0;
  std::uint64_t limit = 0;  // Exclusive end; must be >= base.
  std::string name;

  MemoryRange() = default;
  MemoryRange(std::uint64_t baseIn, std::uint64_t limitIn, std::string nameIn = {})
      : base(baseIn), limit(limitIn), name(std::move(nameIn)) {}

  bool Valid() const noexcept { return limit >= base; }

  // True if [addr, addr + length) is fully contained in this range.
  bool Contains(std::uint64_t addr, std::size_t length) const noexcept {
    std::uint64_t end = 0;
    if (!SpanEnd(addr, length, &end)) {
      return false;
    }
    return addr >= base && end <= limit;
  }

  // True if [addr, addr + length) overlaps this range at all.
  bool Overlaps(std::uint64_t addr, std::size_t length) const noexcept {
    std::uint64_t end = 0;
    if (!SpanEnd(addr, length, &end)) {
      return true;  // Overflowing span is treated as overlapping/unsafe.
    }
    return addr < limit && base < end;
  }

  static bool SpanEnd(std::uint64_t addr, std::size_t length,
                      std::uint64_t* end) noexcept {
    const std::uint64_t len64 = static_cast<std::uint64_t>(length);
    if (len64 > UINT64_MAX - addr) {
      return false;
    }
    *end = addr + len64;
    return true;
  }
};

// A PCI configuration-space blacklist rule.  Register intervals are
// half-open [register_start, register_end) over the full config offset.
// Wildcards allow matching any bus/device/function.
struct PciBlockRule {
  std::uint8_t bus = 0;
  std::uint8_t device = 0;
  std::uint8_t function = 0;
  std::uint16_t register_start = 0;
  std::uint16_t register_end = 0;  // Exclusive.
  bool bus_wildcard = false;
  bool device_wildcard = false;
  bool function_wildcard = false;
  std::string name;

  PciBlockRule() = default;

  static PciBlockRule ExactRegister(std::uint8_t busIn, std::uint8_t deviceIn,
                                    std::uint8_t functionIn, std::uint16_t reg,
                                    std::string nameIn = {}) {
    PciBlockRule rule;
    rule.bus = busIn;
    rule.device = deviceIn;
    rule.function = functionIn;
    rule.register_start = reg;
    rule.register_end = static_cast<std::uint16_t>(reg + 1);
    rule.name = std::move(nameIn);
    return rule;
  }

  static PciBlockRule RegisterRange(std::uint8_t busIn, std::uint8_t deviceIn,
                                    std::uint8_t functionIn,
                                    std::uint16_t begin, std::uint16_t end,
                                    std::string nameIn = {}) {
    PciBlockRule rule;
    rule.bus = busIn;
    rule.device = deviceIn;
    rule.function = functionIn;
    rule.register_start = begin;
    rule.register_end = end;
    rule.name = std::move(nameIn);
    return rule;
  }

  static PciBlockRule AnyFunctionRegister(std::uint8_t busIn,
                                          std::uint8_t deviceIn,
                                          std::uint16_t begin,
                                          std::uint16_t end,
                                          std::string nameIn = {}) {
    PciBlockRule rule =
        RegisterRange(busIn, deviceIn, 0, begin, end, std::move(nameIn));
    rule.function_wildcard = true;
    return rule;
  }

  bool MatchesBdf(std::uint8_t busIn, std::uint8_t deviceIn,
                 std::uint8_t functionIn) const noexcept {
    return (bus_wildcard || bus == busIn) &&
           (device_wildcard || device == deviceIn) &&
           (function_wildcard || function == functionIn);
  }

  // True if the accessed register span [reg, reg + length) overlaps the
  // blocked register interval.
  bool MatchesAccess(std::uint8_t busIn, std::uint8_t deviceIn,
                     std::uint8_t functionIn, std::uint64_t reg,
                     std::size_t length) const noexcept {
    if (!MatchesBdf(busIn, deviceIn, functionIn)) {
      return false;
    }
    const std::uint64_t begin = static_cast<std::uint64_t>(register_start);
    const std::uint64_t end = static_cast<std::uint64_t>(register_end);
    std::uint64_t accessEnd = 0;
    if (!MemoryRange::SpanEnd(reg, length, &accessEnd)) {
      return true;
    }
    return reg < end && begin < accessEnd;
  }
};

enum class HashScope {
  // SHA-256 over the whole EFI_BOOT_SCRIPT_TABLE_HEADER + records, i.e.
  // the first Policy::locked_table_length ... actually over the declared
  // TableLength bytes of the supplied buffer.
  WholeTable,
  // SHA-256 over the opcode stream only: from byte 8 (first record)
  // through and including the 0xFF terminator.
  OpcodeStream,
};

// Host-injected security policy.  The verification engine is fail-closed:
// every list/limit below is enforced even when defaults are used.
struct Policy {
  // Maximum allowed value of the header TableLength, i.e. the capacity of
  // the protected buffer the host placed the script in.  0 disables this
  // extra cap (the supplied buffer size is still enforced).
  std::uint64_t protected_buffer_limit = 0;

  // Memory intervals that must never be written by the script: firmware
  // read-only regions, security latch MMIO blocks, fuse/lock registers.
  std::vector<MemoryRange> memory_deny_ranges;

  // Optional allow-list of memory intervals a script may write.  When
  // non-empty, every MEM_WRITE / MEM_READ_WRITE span must be fully
  // contained in at least one range; writes anywhere else are rejected as
  // "unauthorized memory range".  When empty only the deny list is enforced.
  std::vector<MemoryRange> memory_allow_ranges;

  // I/O port intervals denied to IO_WRITE / IO_READ_WRITE.  Ports are
  // 16-bit; spans crossing 0x10000 are rejected by the sandbox/replay.
  std::vector<MemoryRange> io_deny_ranges;

  // Optional I/O port allow-list (same semantics as memory allow ranges).
  std::vector<MemoryRange> io_allow_ranges;

  // Restricted PCI configuration register blacklist (lock/latch/config
  // protection registers etc.).
  std::vector<PciBlockRule> pci_blacklist;

  // Exact legal DISPATCH / DISPATCH_2 entry points.  A target must match an
  // entry exactly; an empty list blocks every dispatch.
  std::vector<std::uint64_t> allowed_dispatch_entries;

  // MEM_POLL safeguards.
  bool enforce_poll_alignment = true;
  std::uint64_t max_poll_delay_us = 1'000'000;        // per-iteration delay cap
  std::uint64_t max_poll_total_timeout_us = 10'000'000;  // delay * LoopTimes cap
  std::uint64_t max_poll_loop_times = 1'000'000;      // iteration count cap

  // When true (default), bytes between the 0xFF terminator and TableLength
  // end are a structural error (hidden payload / tail smuggling).
  bool reject_trailing_after_terminator = true;

  // Boot-time locked integrity hash.  When has_locked_hash is true the
  // recomputed digest over hash_scope must equal locked_sha256.
  bool has_locked_hash = false;
  Sha256Digest locked_sha256{};
  HashScope hash_scope = HashScope::WholeTable;

  bool IsDispatchAllowed(std::uint64_t entry) const noexcept {
    for (std::uint64_t allowed : allowed_dispatch_entries) {
      if (allowed == entry) {
        return true;
      }
    }
    return false;
  }

  // Convenience: install a locked hash from a hex string.
  bool SetLockedSha256Hex(std::string_view hex) {
    Sha256Digest digest{};
    if (!Sha256::FromHex(hex, digest)) {
      return false;
    }
    locked_sha256 = digest;
    has_locked_hash = true;
    return true;
  }
};

}  // namespace s3bs
