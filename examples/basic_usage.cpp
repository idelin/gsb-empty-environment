// basic_usage.cpp - End-to-end demonstration of the S3BootScriptGuard
// verify + sandbox replay API.  Builds a representative S3 resume script,
// installs the host security policy with a locked SHA-256, verifies and
// replays it, then shows a tampered dispatch being rejected.

#include "s3boot_guard/S3BootScript.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

using namespace s3bs;

namespace {

Policy BuildHostPolicy(const Sha256Digest& lockedDigest) {
  Policy policy;
  policy.protected_buffer_limit = 1 << 16;  // 64 KiB protected buffer.

  // Authorized MMIO window for memory-controller reconfiguration.
  policy.memory_allow_ranges.push_back(
      MemoryRange{0x00100000ULL, 0x00101000ULL, "mrc-config-window"});
  // Firmware read-only region + chipset security latch MMIO.
  policy.memory_deny_ranges.push_back(
      MemoryRange{0xFED1F000ULL, 0xFED1F100ULL, "chipset-lock-mmio"});
  policy.memory_deny_ranges.push_back(
      MemoryRange{0xFF000000ULL, 0x100000000ULL, "flash-readonly"});

  // Restricted PCI config lock registers on B0:D31:F0.
  policy.pci_blacklist.push_back(PciBlockRule::RegisterRange(
      0, 31, 0, 0xA0, 0xA8, "chipset-lock-register"));

  // Exactly the two signed/firmware-approved dispatch entry points.
  policy.allowed_dispatch_entries.push_back(0x00010000ULL);
  policy.allowed_dispatch_entries.push_back(0x00010010ULL);

  policy.has_locked_hash = true;
  policy.locked_sha256 = lockedDigest;
  return policy;
}

std::vector<std::uint8_t> BuildLegitimateScript() {
  ScriptBuilder builder;
  builder.Information("S3 resume: memory controller + chipset reinit")
      .IoWriteValue(Width::Uint8, 0x0080, 0x00)  // POST checkpoint.
      .MemWriteArray(Width::Uint32, 0x00100000,
                     {0x00000001U, 0x00000002U})
      .MemReadWrite(Width::Uint8, 0x00100100, 0x01, 0xFF)
      .PciWriteValue(0, 0, 0, 0x0040, Width::Uint32, 0x80000000U)
      .MemPoll(Width::Uint8, 0x00100200, 0x01, 0xFF, 0, 5)
      .Dispatch(0x00010000)
      .Dispatch2(0x00010010, 0xCAFEBABE);
  return builder.Build();
}

int Run() {
  std::vector<std::uint8_t> script = BuildLegitimateScript();
  const Sha256Digest locked = Sha256::Hash(script);
  std::cout << "Locked table SHA-256: " << Sha256::ToHex(locked) << '\n';

  Policy policy = BuildHostPolicy(locked);
  VerificationReport report = VerifyTable(script, policy);
  std::cout << "Preflight: " << (report.valid ? "PASS" : "FAIL") << '\n';
  if (!report.valid) {
    std::cerr << report.Summary() << '\n';
    return 1;
  }
  std::cout << "Decoded " << report.table.records.size()
            << " records; terminator at offset "
            << report.table.terminator_offset << '\n';

  SandboxBus bus;
  bus.MemStoreBytes(0x00100200, std::vector<std::uint8_t>{0x01});
  ReplayOptions options;
  options.dispatch_handler = [](std::uint64_t entry, std::uint64_t context) {
    std::cout << "  [sandbox] approved DISPATCH entry=0x" << std::hex << entry
              << " context=0x" << context << std::dec << '\n';
    return true;  // A real host would call the guarded entry trampoline.
  };
  ReplayResult replay = ReplayTable(report, policy, bus, options);
  if (!replay.completed) {
    std::cerr << "Replay failed: " << replay.runtime_message << '\n';
    return 2;
  }
  std::cout << "Replay: COMPLETED (" << replay.executed_records
            << " records, " << replay.dispatch_calls.size()
            << " dispatch calls)\n";
  std::cout << "  MMIO 0x100000 = 0x" << std::hex
            << bus.MemPeek32(0x00100000) << '\n';
  std::cout << "  PCI  B0:D0:F0 reg 0x40 = 0x"
            << bus.PciPeek32(0, 0, 0, 0x0040) << std::dec << '\n';

  // Attack: retarget the first DISPATCH record to an attacker address and
  // re-lock nothing (the host hash no longer matches either).
  std::vector<std::uint8_t> attack = script;
  // The DISPATCH record is the second-to-last record; locate its entry via
  // a fresh builder layout is unnecessary here: scan for the 0x08 opcode
  // followed by length 10.
  for (std::size_t i = kHeaderSize; i + 10 <= attack.size(); ++i) {
    if (attack[i] == static_cast<std::uint8_t>(Opcode::Dispatch) &&
        attack[i + 1] == kDispatchRecordSize) {
      LeWriteU64(attack.data() + i + 2, 0x00020000ULL);
      break;
    }
  }
  VerificationReport attackReport = VerifyTable(attack, policy);
  std::cout << "Tampered dispatch preflight: "
            << (attackReport.valid ? "PASS (unexpected)" : "BLOCKED") << '\n';
  if (attackReport.valid ||
      !attackReport.Has(IssueCode::DispatchNotWhitelisted) ||
      !attackReport.Has(IssueCode::DigestMismatch)) {
    std::cerr << "Attack scenario was not blocked as expected\n";
    return 3;
  }
  std::cout << "  Blocked codes: DispatchNotWhitelisted + DigestMismatch\n";

  // A latch-write attack is blocked before any bus effect.
  ScriptBuilder latchAttack;
  latchAttack.MemWriteValue(Width::Uint32, 0xFED1F040, 0x00000001U);
  SandboxBus attackBus;
  ReplayResult latchResult =
      VerifyAndReplay(latchAttack.Build(), policy, attackBus);
  if (!latchResult.policy_blocked ||
      latchResult.block_issue.code != IssueCode::WriteToProtectedMemory ||
      attackBus.MemPeek32(0xFED1F040) != 0) {
    std::cerr << "Latch attack was not blocked cleanly\n";
    return 4;
  }
  std::cout << "Latch MMIO write blocked with no bus side effect\n";

  std::cout << "Example OK\n";
  return 0;
}

}  // namespace

int main() {
  try {
    return Run();
  } catch (const std::exception& ex) {
    std::cerr << "Example threw: " << ex.what() << '\n';
    return 5;
  }
}
