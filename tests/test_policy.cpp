#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "s3boot_guard/S3BootScript.hpp"

#include <cstdint>
#include <vector>

using namespace s3bs;
using namespace s3bs_test;

namespace {

// Patch the EntryPoint field of record index `recordIndex` in a built table.
void PatchDispatchEntry(std::vector<std::uint8_t>& table,
                        const ScriptBuilder& builder, std::size_t recordIndex,
                        std::uint64_t newEntry) {
  const std::size_t recordOffset =
      builder.GetLayout().record_offsets[recordIndex];
  LeWriteU64(table.data() + recordOffset + 2, newEntry);
}

}  // namespace

S3BS_TEST(policy_good_script_passes_all_checks) {
  ScriptBuilder builder;
  builder.Information("platform-init")
      .IoWriteValue(Width::Uint8, 0x0080, 0x00)
      .MemWriteArray(Width::Uint32, 0x00100000, {0x00000001U, 0x00000002U})
      .MemReadWrite(Width::Uint8, 0x00100100, 0x01, 0xFF)
      .PciWriteValue(0, 0, 0, 0x0040, Width::Uint32, 0x00000000U)
      .MemPoll(Width::Uint8, 0x00100200, 0x01, 0xFF, 0, 2)
      .Dispatch(0x00010000)
      .Dispatch2(0x00010010, 0x1234);
  const std::vector<std::uint8_t> table = builder.Build();

  SandboxBus bus;
  bus.MemStoreBytes(0x00100200, std::vector<std::uint8_t>{0x01});

  const Policy policy = MakeBasePolicy();
  const VerificationReport report = VerifyTable(table, policy);
  if (!report.valid) {
    S3BS_CHECK(false);
  }
  S3BS_CHECK_EQ(report.issues.size(), 0U);

  const ReplayResult replay = ReplayTable(report, policy, bus);
  S3BS_CHECK(replay.completed);
  S3BS_CHECK_EQ(replay.dispatch_calls.size(), 2U);
}

S3BS_TEST(policy_tampered_dispatch_target_blocked) {
  ScriptBuilder builder;
  builder.MemWriteValue(Width::Uint32, 0x00100000, 0x12345678)
      .Dispatch(0x00010000)
      .Dispatch2(0x00010010, 0xABCD);
  std::vector<std::uint8_t> table = builder.Build();
  const Policy policy = MakeBasePolicy();

  // Baseline is accepted.
  S3BS_CHECK(VerifyTable(table, policy).valid);

  // Tamper DISPATCH (record index 1) to a non-whitelisted entry.
  std::vector<std::uint8_t> evil = table;
  PatchDispatchEntry(evil, builder, 1, 0x00020000);
  VerificationReport report = VerifyTable(evil, policy);
  S3BS_CHECK(!report.valid);
  const Issue* issue = report.Find(IssueCode::DispatchNotWhitelisted);
  S3BS_CHECK(issue != nullptr);
  S3BS_CHECK_EQ(issue->offset,
                builder.GetLayout().record_offsets[1] + 2);
  S3BS_CHECK(issue->message.find("0x20000") != std::string::npos);

  // Tamper DISPATCH_2 (record index 2) to an address that is close but
  // not an exact whitelist match.
  std::vector<std::uint8_t> evil2 = table;
  PatchDispatchEntry(evil2, builder, 2, 0x00010011);
  VerificationReport report2 = VerifyTable(evil2, policy);
  S3BS_CHECK(report2.Has(IssueCode::DispatchNotWhitelisted));

  // An empty whitelist fails closed for every dispatch.
  Policy strict = MakeBasePolicy();
  strict.allowed_dispatch_entries.clear();
  S3BS_CHECK(VerifyTable(table, strict).Has(IssueCode::DispatchNotWhitelisted));
}

S3BS_TEST(policy_mem_write_to_latch_and_unauthorized_ranges_blocked) {
  const Policy policy = MakeBasePolicy();

  // MEM_WRITE targeting the PCH security latch MMIO block.
  {
    ScriptBuilder builder;
    builder.MemWriteValue(Width::Uint32, 0xFED1F040, 0x00000001U);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(!report.valid);
    S3BS_CHECK(report.Has(IssueCode::WriteToProtectedMemory));
  }
  // MEM_WRITE targeting firmware flash read-only region.
  {
    ScriptBuilder builder;
    builder.MemWriteValue(Width::Uint8, 0xFFF00000ULL, 0x00);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::WriteToProtectedMemory));
  }
  // MEM_WRITE to an address outside the authorized window and not on a
  // deny list is still rejected as unauthorized.
  {
    ScriptBuilder builder;
    builder.MemWriteValue(Width::Uint32, 0x00200000, 0xFFFFFFFFU);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::WriteToUnauthorizedMemory));
    S3BS_CHECK(!report.Has(IssueCode::WriteToProtectedMemory));
  }
  // Read-modify-write against the latch is a write and must be blocked too.
  {
    ScriptBuilder builder;
    builder.MemReadWrite(Width::Uint8, 0xFED1F044, 0xFF, 0xFF);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::WriteToProtectedMemory));
  }
  // A write fully inside the authorized window is allowed.
  {
    ScriptBuilder builder;
    builder.MemWriteArray(Width::Uint64, 0x00100080, {0x0102030405060708ULL});
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.valid);
  }
}

S3BS_TEST(policy_pci_config_blacklist_blocks_latch_registers) {
  const Policy policy = MakeBasePolicy();

  // PCI_CONFIG_WRITE to the blacklisted chipset lock register range.
  {
    ScriptBuilder builder;
    builder.PciWriteValue(0, 31, 0, 0x00A0, Width::Uint32, 0x00000001U);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(!report.valid);
    const Issue* issue = report.Find(IssueCode::PciRegisterBlocked);
    S3BS_CHECK(issue != nullptr);
    S3BS_CHECK(issue->message.find("pch-chipset-lock-register") !=
               std::string::npos);
  }
  // Exact blacklisted BIOS lock register.
  {
    ScriptBuilder builder;
    builder.PciWriteValue(0, 31, 0, 0x00D0, Width::Uint8, 0x01);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PciRegisterBlocked));
  }
  // PCI_CONFIG_READ_WRITE into the blacklisted span.
  {
    ScriptBuilder builder;
    builder.PciReadWrite(0, 31, 0, 0x00A4, Width::Uint16, 0x0001, 0xFFFF);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PciRegisterBlocked));
  }
  // A non-blacklisted PCI config write on the same device is permitted.
  {
    ScriptBuilder builder;
    builder.PciWriteValue(0, 31, 0, 0x0040, Width::Uint32, 0x00000000U);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.valid);
  }
  // A blacklist rule with function wildcard matches any function.
  {
    Policy wildcard = policy;
    wildcard.pci_blacklist.push_back(
        PciBlockRule::AnyFunctionRegister(0, 2, 0x0100, 0x0104, "wild"));
    ScriptBuilder builder;
    builder.PciWriteValue(0, 2, 7, 0x0102, Width::Uint16, 0xFFFF);
    S3BS_CHECK(VerifyTable(builder.Build(), wildcard)
                   .Has(IssueCode::PciRegisterBlocked));
  }
}

S3BS_TEST(policy_io_deny_ranges_enforced) {
  const Policy policy = MakeBasePolicy();
  // Writing the x86 reset port inside the denied PCI-config/reset window.
  {
    ScriptBuilder builder;
    builder.IoWriteValue(Width::Uint8, 0x0CF9, 0x06);
    S3BS_CHECK(VerifyTable(builder.Build(), policy)
                   .Has(IssueCode::WriteToDeniedIoPort));
  }
  // Ordinary POST-code port is allowed (no IO allow-list configured).
  {
    ScriptBuilder builder;
    builder.IoWriteValue(Width::Uint8, 0x0080, 0x42);
    S3BS_CHECK(VerifyTable(builder.Build(), policy).valid);
  }
}

S3BS_TEST(policy_mem_poll_alignment_and_timeout_limits) {
  Policy policy = MakeBasePolicy();

  // Misaligned Uint16 poll address.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint16, 0x00100201, 0x0001, 0xFFFF, 10, 3);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PollAlignmentViolation));
  }
  // Misaligned Uint64 poll address.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint64, 0x00100204, 0x00000001, 0xFFFFFFFFULL, 1, 1);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PollAlignmentViolation));
  }
  // Worst-case budget delay*LoopTimes exceeds the cap.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint32, 0x00100200, 0x01, 0xFFFFFFFF, 100000, 100000);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PollTimeoutExceeded));
  }
  // Per-delay cap exceeded.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint8, 0x00100200, 0x01, 0xFF, 2'000'000, 1);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PollTimeoutExceeded));
  }
  // Loop count cap exceeded.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint8, 0x00100200, 0x01, 0xFF, 0, 2'000'000);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PollLoopLimitExceeded));
  }
  // Overflowing delay*LoopTimes is rejected.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint8, 0x00100200, 0x01, 0xFF, UINT64_MAX,
                    UINT64_MAX);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.Has(IssueCode::PollTimeoutExceeded));
  }
  // Conservative but legal poll parameters pass.
  {
    ScriptBuilder builder;
    builder.MemPoll(Width::Uint16, 0x00100202, 0x0001, 0xFFFF, 100, 100);
    const VerificationReport report = VerifyTable(builder.Build(), policy);
    S3BS_CHECK(report.valid);
  }
}

S3BS_TEST(policy_table_length_cap_and_tail_switch) {
  Policy policy = MakeBasePolicy();
  policy.protected_buffer_limit = 64;

  ScriptBuilder big;
  for (int i = 0; i < 8; ++i) {
    big.Information("padding-note-xxxx");
  }
  S3BS_CHECK(VerifyTable(big.Build(), policy)
                 .Has(IssueCode::TableLengthExceedsPolicyLimit));

  ScriptBuilder tiny;
  tiny.Information("x");
  Policy tinyPolicy = MakeBasePolicy();
  tinyPolicy.protected_buffer_limit = 64;
  S3BS_CHECK(VerifyTable(tiny.Build(), tinyPolicy).valid);

  // Tail smuggling is rejected by default...
  std::vector<std::uint8_t> tailed = WrapTable({kTerminateOpcode, 0x00, 0x00});
  S3BS_CHECK(VerifyTable(tailed, MakeBasePolicy())
                 .Has(IssueCode::TrailingBytesAfterTerminator));
  // ...and can be explicitly downgraded by the host policy.
  Policy relaxedTail = MakeBasePolicy();
  relaxedTail.reject_trailing_after_terminator = false;
  VerificationReport relaxed = VerifyTable(tailed, relaxedTail);
  S3BS_CHECK(relaxed.valid);
}

S3BS_TEST(policy_opcode_stream_hash_scope) {
  ScriptBuilder builder;
  builder.Information("hash-scope")
      .MemWriteValue(Width::Uint8, 0x00100000, 0x5A)
      .Dispatch(0x00010000);
  const std::vector<std::uint8_t> table = builder.Build();

  Policy policy = MakeBasePolicy();
  VerificationReport pre = VerifyTable(table, policy);
  S3BS_CHECK(pre.valid);
  S3BS_CHECK(pre.digest_stream_computed);

  Policy lockedStream = policy;
  lockedStream.has_locked_hash = true;
  lockedStream.hash_scope = HashScope::OpcodeStream;
  lockedStream.locked_sha256 = pre.digest_stream;
  S3BS_CHECK(VerifyTable(table, lockedStream).valid);

  std::vector<std::uint8_t> tampered = table;
  tampered[builder.GetLayout().record_offsets[1] + 15] ^= 0x01;
  S3BS_CHECK(VerifyTable(tampered, lockedStream)
                 .Has(IssueCode::DigestMismatch));

  // Whole-table lock also works.
  Policy lockedWhole = policy;
  lockedWhole.SetLockedSha256Hex(Sha256::ToHex(Sha256::Hash(table)));
  S3BS_CHECK(VerifyTable(table, lockedWhole).valid);
}
