#pragma once

#include "s3boot_guard/S3BootScript.hpp"

#include <cstdint>
#include <vector>

namespace s3bs_test {

using namespace s3bs;

// A realistic host policy for the fixture platform: an authorized MMIO
// configuration window, firmware/latch deny ranges, a PCI lock blacklist,
// a two-entry dispatch whitelist and bounded polling.
inline s3bs::Policy MakeBasePolicy() {
  Policy policy;
  policy.protected_buffer_limit = 8192;

  policy.memory_allow_ranges.push_back(
      MemoryRange{0x00100000ULL, 0x00101000ULL, "dram-controller-config-window"});
  policy.memory_deny_ranges.push_back(
      MemoryRange{0xFED1F000ULL, 0xFED1F100ULL, "pch-security-latch-mmio"});
  policy.memory_deny_ranges.push_back(
      MemoryRange{0xFF000000ULL, 0x100000000ULL, "firmware-flash-readonly"});

  policy.io_deny_ranges.push_back(
      MemoryRange{0x00CF8ULL, 0x00D00ULL, "pci-config-io-index-data"});

  policy.pci_blacklist.push_back(PciBlockRule::RegisterRange(
      0, 31, 0, 0xA0, 0xA8, "pch-chipset-lock-register"));
  policy.pci_blacklist.push_back(
      PciBlockRule::ExactRegister(0, 31, 0, 0xD0, "bios-lock-enable"));

  policy.allowed_dispatch_entries.push_back(0x00010000ULL);
  policy.allowed_dispatch_entries.push_back(0x00010010ULL);

  policy.max_poll_total_timeout_us = 10'000'000;
  return policy;
}

// Wrap a raw record body with a canonical 8-byte header.  The caller can
// override TableLength afterwards for truncation tests.
inline std::vector<std::uint8_t> WrapTable(const std::vector<std::uint8_t>& body,
                                           std::uint32_t tableLength = 0) {
  std::vector<std::uint8_t> table;
  table.reserve(kHeaderSize + body.size());
  table.push_back(kTableOpcode);
  table.push_back(kTableHeaderLength);
  std::uint8_t u16[2];
  LeWriteU16(u16, kTableVersion);
  table.insert(table.end(), u16, u16 + 2);
  std::uint8_t u32[4];
  LeWriteU32(u32, tableLength == 0 ? static_cast<std::uint32_t>(kHeaderSize + body.size())
                                   : tableLength);
  table.insert(table.end(), u32, u32 + 4);
  table.insert(table.end(), body.begin(), body.end());
  return table;
}

inline bool HasIssue(const std::vector<s3bs::Issue>& issues,
                     s3bs::IssueCode code) {
  for (const s3bs::Issue& issue : issues) {
    if (issue.code == code) {
      return true;
    }
  }
  return false;
}

inline const s3bs::Issue* FindIssue(const std::vector<s3bs::Issue>& issues,
                                    s3bs::IssueCode code) {
  for (const s3bs::Issue& issue : issues) {
    if (issue.code == code) {
      return &issue;
    }
  }
  return nullptr;
}

}  // namespace s3bs_test
