#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "s3boot_guard/S3BootScript.hpp"

#include <cstdint>
#include <random>
#include <vector>

using namespace s3bs;
using namespace s3bs_test;

namespace {

std::vector<std::uint8_t> RandomBuffer(std::mt19937& rng, std::size_t maxSize) {
  std::uniform_int_distribution<std::size_t> sizeDist(0, maxSize);
  std::uniform_int_distribution<unsigned> byteDist(0, 255);
  std::vector<std::uint8_t> buffer(sizeDist(rng));
  for (std::uint8_t& byte : buffer) {
    byte = static_cast<std::uint8_t>(byteDist(rng));
  }
  return buffer;
}

}  // namespace

S3BS_TEST(fuzz_random_buffers_never_crash) {
  std::mt19937 rng(0x53334253u);
  const Policy policy = MakeBasePolicy();

  for (int iteration = 0; iteration < 3000; ++iteration) {
    std::vector<std::uint8_t> buffer = RandomBuffer(rng, 160);

    // Decode + verify must be total over untrusted input.
    DecodeResult decoded;
    VerificationReport report;
    try {
      decoded = DecodeTable(buffer);
      report = VerifyTable(buffer, policy);
    } catch (const std::exception& ex) {
      S3BS_CHECK(false);
    }
    (void)decoded;
    S3BS_CHECK(report.issues.size() <= buffer.size() + 64);
  }
}

S3BS_TEST(fuzz_mutated_valid_tables_are_rejected_or_accepted_safely) {
  std::mt19937 rng(0xC0FFEEu);

  ScriptBuilder builder;
  builder.Information("fuzz-seed-script")
      .IoWriteValue(Width::Uint16, 0x0080, 0x1234)
      .MemWriteArray(Width::Uint32, 0x00100000,
                     {0x01020304U, 0x05060708U})
      .MemReadWrite(Width::Uint8, 0x00100100, 0x5A, 0xFF)
      .PciWriteValue(0, 0, 0, 0x0040, Width::Uint32, 0xAAAAAAAAU)
      .MemPoll(Width::Uint8, 0x00100200, 0x01, 0xFF, 0, 3)
      .Dispatch(0x00010000)
      .Dispatch2(0x00010010, 0x42);
  const std::vector<std::uint8_t> seed = builder.Build();
  const Policy policy = MakeBasePolicy();

  for (int iteration = 0; iteration < 2000; ++iteration) {
    std::vector<std::uint8_t> mutated = seed;
    const int mutations = 1 + static_cast<int>(rng() % 4);
    for (int m = 0; m < mutations; ++m) {
      const std::size_t pos = rng() % mutated.size();
      mutated[pos] = static_cast<std::uint8_t>(rng() & 0xFFu);
    }

    VerificationReport report;
    try {
      report = VerifyTable(mutated, policy);
    } catch (...) {
      S3BS_CHECK(false);
    }

    // Replay with verification gate closed must never touch the bus.
    SandboxBus bus;
    ReplayResult gated = VerifyAndReplay(mutated, policy, bus);
    if (!report.valid) {
      S3BS_CHECK(gated.policy_blocked ||
                 gated.runtime_status == IssueCode::ReportNotVerified);
    }
  }
}

S3BS_TEST(fuzz_replay_structurally_decoded_records_bounded) {
  std::mt19937 rng(0xBADF00Du);

  // Permissive policy so structurally decodable records reach execution;
  // iteration caps in ReplayOptions keep polling bounded.
  Policy permissive;
  permissive.protected_buffer_limit = UINT64_MAX;
  permissive.max_poll_loop_times = UINT64_MAX;
  permissive.max_poll_total_timeout_us = UINT64_MAX;
  permissive.allowed_dispatch_entries.push_back(0);
  // The builder/decoder produce real addresses; random records rarely decode
  // fully, but exercise the replay defensive paths when they do.
  for (int iteration = 0; iteration < 1000; ++iteration) {
    std::vector<std::uint8_t> buffer = RandomBuffer(rng, 200);
    DecodeResult decoded = DecodeTable(buffer);
    VerificationReport report;
    report.table = std::move(decoded.table);
    report.issues = std::move(decoded.issues);
    report.valid = decoded.ok;

    SandboxBus bus;
    ReplayOptions options;
    options.require_verified = false;
    options.max_poll_iterations = 8;
    try {
      ReplayResult result = ReplayTable(report, permissive, bus, options);
      (void)result;
    } catch (...) {
      S3BS_CHECK(false);
    }
  }
}
