#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "s3boot_guard/S3BootScript.hpp"

#include <cstdint>
#include <vector>

using namespace s3bs;
using namespace s3bs_test;

namespace {

// Bus whose poll register becomes ready after two reads.
class ReadyAfterTwoReadsBus : public SandboxBus {
 public:
  int pollReads = 0;
  std::uint64_t ReadMemory(std::uint64_t address, Width width) override {
    if (address == 0x00100400ULL) {
      ++pollReads;
      return pollReads >= 2 ? 0x01ULL : 0x00ULL;
    }
    return SandboxBus::ReadMemory(address, width);
  }
};

}  // namespace

S3BS_TEST(replay_happy_multi_opcode_script) {
  ScriptBuilder builder;
  builder.Information("S3-resume-multi-opcode")
      .IoWriteValue(Width::Uint8, 0x0080, 0x7F)
      .MemWriteArray(Width::Uint32, 0x00100000,
                     {0xDEADBEEFU, 0xCAFEBABEU})
      .MemReadWrite(Width::Uint8, 0x00100100, /*data=*/0x01, /*mask=*/0xFF)
      .MemReadWrite(Width::Uint8, 0x00100101, /*data=*/0x00, /*mask=*/0xF0)
      .PciWriteValue(0, 0, 0, 0x0040, Width::Uint32, 0x12345678U)
      .PciReadWrite(0, 0, 0, 0x0004, Width::Uint16, /*data=*/0x0001,
                    /*mask=*/0xFFFF)
      .MemPoll(Width::Uint8, 0x00100200, /*value=*/0x01, /*mask=*/0xFF,
               /*delay=*/0, /*loops=*/5)
      .Dispatch(0x00010000)
      .Dispatch2(0x00010010, 0x00000000DEADBEEFULL);

  std::vector<std::uint8_t> table = builder.Build();
  const Policy policy = MakeBasePolicy();
  const VerificationReport report = VerifyTable(table, policy);
  if (!report.valid) {
    S3BS_CHECK(false);
  }
  S3BS_CHECK_EQ(report.issues.size(), 0U);

  SandboxBus bus;
  bus.MemStoreBytes(0x00100101, std::vector<std::uint8_t>{0xA5});
  bus.MemStoreBytes(0x00100200, std::vector<std::uint8_t>{0x01});

  int handlerCalls = 0;
  std::uint64_t lastEntry = 0;
  std::uint64_t lastContext = 0;
  ReplayOptions options;
  options.dispatch_handler = [&](std::uint64_t entry, std::uint64_t context) {
    ++handlerCalls;
    lastEntry = entry;
    lastContext = context;
    return true;
  };

  const ReplayResult result = ReplayTable(report, policy, bus, options);
  if (!result.completed) {
    S3BS_CHECK(false);
  }
  S3BS_CHECK(!result.policy_blocked);
  S3BS_CHECK_EQ(result.runtime_status, IssueCode::Ok);
  S3BS_CHECK_EQ(result.executed_records, 10U);
  S3BS_CHECK_EQ(result.steps.size(), 10U);
  for (const ReplayStep& step : result.steps) {
    S3BS_CHECK_EQ(step.status, IssueCode::Ok);
  }

  // Memory effects.
  S3BS_CHECK_EQ(bus.MemPeek32(0x00100000), 0xDEADBEEFU);
  S3BS_CHECK_EQ(bus.MemPeek32(0x00100004), 0xCAFEBABEU);
  // RMW polarity: (old & mask) | data.
  S3BS_CHECK_EQ(bus.MemPeek8(0x00100100), 0x01U);  // (0x00 & FF) | 01
  S3BS_CHECK_EQ(bus.MemPeek8(0x00100101), 0xA0U);  // (0xA5 & F0) | 00
  // I/O effect.
  S3BS_CHECK_EQ(bus.IoPeek8(0x0080), 0x7FU);
  // PCI effects.
  S3BS_CHECK_EQ(bus.PciPeek32(0, 0, 0, 0x0040), 0x12345678U);
  S3BS_CHECK_EQ(bus.PciPeek32(0, 0, 0, 0x0004), 0x00000001U);
  // Poll target untouched by the poll itself.
  S3BS_CHECK_EQ(bus.MemPeek8(0x00100200), 0x01U);

  // Dispatch callbacks with exact whitelisted targets.
  S3BS_CHECK_EQ(result.dispatch_calls.size(), 2U);
  S3BS_CHECK_EQ(result.dispatch_calls[0].entry_point, 0x00010000ULL);
  S3BS_CHECK_EQ(result.dispatch_calls[0].context, 0ULL);
  S3BS_CHECK_EQ(result.dispatch_calls[1].entry_point, 0x00010010ULL);
  S3BS_CHECK_EQ(result.dispatch_calls[1].context, 0xDEADBEEFULL);
  S3BS_CHECK_EQ(handlerCalls, 2);
  S3BS_CHECK_EQ(lastEntry, 0x00010010ULL);
  S3BS_CHECK_EQ(lastContext, 0xDEADBEEFULL);

  // The access trace recorded width-level bus operations.
  bool sawMemoryWrite = false;
  bool sawPciWrite = false;
  bool sawIoWrite = false;
  for (const SandboxBus::Access& access : bus.trace) {
    if (access.kind == SandboxBus::Access::Kind::MemoryWrite) sawMemoryWrite = true;
    if (access.kind == SandboxBus::Access::Kind::PciWrite) sawPciWrite = true;
    if (access.kind == SandboxBus::Access::Kind::IoWrite) sawIoWrite = true;
  }
  S3BS_CHECK(sawMemoryWrite && sawPciWrite && sawIoWrite);
}

S3BS_TEST(replay_verify_and_replay_convenience_blocks_evil_table) {
  ScriptBuilder builder;
  builder.MemWriteValue(Width::Uint32, 0x00100000, 0x11111111U)
      .Dispatch(0x00020000);  // Not whitelisted.
  std::vector<std::uint8_t> table = builder.Build();
  const Policy policy = MakeBasePolicy();

  SandboxBus bus;
  ReplayResult result = VerifyAndReplay(table, policy, bus);
  S3BS_CHECK(result.policy_blocked);
  S3BS_CHECK_EQ(result.runtime_status, IssueCode::ReportNotVerified);
  S3BS_CHECK(result.block_issue.code == IssueCode::DispatchNotWhitelisted ||
            result.block_issue.code == IssueCode::WriteToUnauthorizedMemory);
  // Nothing executed because preflight failed.
  S3BS_CHECK_EQ(result.executed_records, 0U);
  S3BS_CHECK_EQ(result.dispatch_calls.size(), 0U);
  S3BS_CHECK_EQ(bus.MemPeek32(0x00100000), 0U);
}

S3BS_TEST(replay_rechecks_policy_even_for_valid_report) {
  ScriptBuilder builder;
  builder.MemWriteValue(Width::Uint32, 0x00100000, 0x22222222U)
      .Dispatch(0x00010000);
  const std::vector<std::uint8_t> table = builder.Build();

  // Verify under a permissive policy that accepts the dispatch.
  Policy permissive;
  permissive.protected_buffer_limit = 8192;
  permissive.allowed_dispatch_entries.push_back(0x00010000);
  VerificationReport report = VerifyTable(table, permissive);
  S3BS_CHECK(report.valid);

  // Replay under the strict host policy whose dispatch whitelist contains
  // only 0x10010, so the 0x10000 entry is rejected at replay time.
  Policy strict = MakeBasePolicy();
  strict.allowed_dispatch_entries.clear();
  strict.allowed_dispatch_entries.push_back(0x00010010ULL);
  SandboxBus bus;
  ReplayResult result = ReplayTable(report, strict, bus);
  S3BS_CHECK(result.policy_blocked);
  S3BS_CHECK_EQ(result.block_issue.code, IssueCode::DispatchNotWhitelisted);
  S3BS_CHECK_EQ(result.dispatch_calls.size(), 0U);
  // The earlier memory record was already replayed before the dispatch.
  S3BS_CHECK_EQ(bus.MemPeek32(0x00100000), 0x22222222U);
  S3BS_CHECK_EQ(result.executed_records, 1U);
}

S3BS_TEST(replay_latch_memory_and_pci_writes_have_no_effect) {
  const Policy policy = MakeBasePolicy();

  // MEM_WRITE to the latch MMIO block.
  {
    ScriptBuilder builder;
    builder.MemWriteValue(Width::Uint32, 0xFED1F040, 0xFFFFFFFFU);
    SandboxBus bus;
    ReplayResult result = VerifyAndReplay(builder.Build(), policy, bus);
    S3BS_CHECK(result.policy_blocked);
    S3BS_CHECK_EQ(result.block_issue.code,
                  IssueCode::WriteToProtectedMemory);
    S3BS_CHECK_EQ(bus.MemPeek32(0xFED1F040), 0U);
  }
  // PCI_CONFIG_WRITE to the blacklisted lock register.
  {
    ScriptBuilder builder;
    builder.PciWriteValue(0, 31, 0, 0x00A0, Width::Uint32, 0xFFFFFFFFU);
    SandboxBus bus;
    ReplayResult result = VerifyAndReplay(builder.Build(), policy, bus);
    S3BS_CHECK(result.policy_blocked);
    S3BS_CHECK_EQ(result.block_issue.code, IssueCode::PciRegisterBlocked);
    S3BS_CHECK_EQ(bus.PciPeek32(0, 31, 0, 0x00A0), 0U);
  }
}

S3BS_TEST(replay_mem_poll_timeout_is_reported) {
  ScriptBuilder builder;
  builder.MemPoll(Width::Uint8, 0x00100300, /*value=*/0xFF, /*mask=*/0xFF,
                  /*delay=*/0, /*loops=*/4);
  const Policy policy = MakeBasePolicy();
  const VerificationReport report = VerifyTable(builder.Build(), policy);
  S3BS_CHECK(report.valid);

  SandboxBus bus;  // Poll target reads as 0x00 forever.
  ReplayResult result = ReplayTable(report, policy, bus);
  S3BS_CHECK(!result.completed);
  S3BS_CHECK(!result.policy_blocked);
  S3BS_CHECK_EQ(result.runtime_status, IssueCode::ReplayPollTimeout);
  S3BS_CHECK(!result.steps.empty());
  S3BS_CHECK_EQ(result.steps.back().status, IssueCode::ReplayPollTimeout);
}

S3BS_TEST(replay_mem_poll_becomes_ready_via_bus) {
  ScriptBuilder builder;
  builder.MemPoll(Width::Uint8, 0x00100400, /*value=*/0x01, /*mask=*/0xFF,
                  /*delay=*/0, /*loops=*/5);
  const Policy policy = MakeBasePolicy();
  const VerificationReport report = VerifyTable(builder.Build(), policy);
  S3BS_CHECK(report.valid);

  ReadyAfterTwoReadsBus bus;
  ReplayResult result = ReplayTable(report, policy, bus);
  S3BS_CHECK(result.completed);
  S3BS_CHECK_EQ(bus.pollReads, 2);
  S3BS_CHECK(result.steps.back().detail.find("ready after 2") !=
             std::string::npos);
}

S3BS_TEST(replay_dispatch_handler_failure_aborts) {
  ScriptBuilder builder;
  builder.Dispatch(0x00010000);
  const Policy policy = MakeBasePolicy();
  const VerificationReport report = VerifyTable(builder.Build(), policy);
  S3BS_CHECK(report.valid);

  SandboxBus bus;
  ReplayOptions options;
  options.dispatch_handler = [](std::uint64_t, std::uint64_t) {
    return false;  // Host simulator refuses the entry.
  };
  ReplayResult result = ReplayTable(report, policy, bus, options);
  S3BS_CHECK(!result.completed);
  S3BS_CHECK_EQ(result.runtime_status,
                IssueCode::ReplayDispatchHandlerFailed);
  S3BS_CHECK_EQ(result.dispatch_calls.size(), 1U);
}

S3BS_TEST(replay_empty_table_completes) {
  const std::vector<std::uint8_t> table = WrapTable({kTerminateOpcode});
  Policy policy = MakeBasePolicy();
  SandboxBus bus;
  ReplayResult result = VerifyAndReplay(table, policy, bus);
  S3BS_CHECK(result.completed);
  S3BS_CHECK_EQ(result.executed_records, 0U);
}
