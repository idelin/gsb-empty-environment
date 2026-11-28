#include "jbd2/journal.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

template <typename A, typename B>
void check_equal(const A& actual, const B& expected, const char* actual_text,
                 const char* expected_text, const char* file, int line) {
  if (!(actual == expected)) {
    std::cerr << file << ":" << line << ": CHECK_EQ failed: " << actual_text
              << " == " << expected_text << " (" << actual << " vs "
              << expected << ")\n";
    ++g_failures;
  }
}

#define CHECK_TRUE(expression)                                                \
  do {                                                                        \
    if (!(expression)) {                                                      \
      std::cerr << __FILE__ << ":" << __LINE__                                \
                << ": CHECK_TRUE failed: " #expression "\n";                  \
      ++g_failures;                                                           \
    }                                                                         \
  } while (false)

#define CHECK_EQ(actual, expected) \
  check_equal((actual), (expected), #actual, #expected, __FILE__, __LINE__)

std::uint32_t get_u32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8u) |
         (static_cast<std::uint32_t>(p[2]) << 16u) |
         (static_cast<std::uint32_t>(p[3]) << 24u);
}

void put_u32(std::vector<std::uint8_t>& block, std::size_t offset,
             std::uint32_t value) {
  block[offset] = static_cast<std::uint8_t>(value & 0xFFu);
  block[offset + 1u] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
  block[offset + 2u] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
  block[offset + 3u] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

void put_u64(std::vector<std::uint8_t>& block, std::size_t offset,
             std::uint64_t value) {
  put_u32(block, offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
  put_u32(block, offset + 4u, static_cast<std::uint32_t>(value >> 32u));
}

void reseal_header(std::vector<std::uint8_t>& block) {
  put_u32(block, 12u, 0u);
  put_u32(block, 12u, jbd2::crc32c(block.data(), block.size()));
}

std::vector<std::uint8_t> make_data(std::size_t block_size,
                                    std::uint32_t seed, bool starts_with_magic) {
  std::vector<std::uint8_t> data(block_size, 0u);
  for (std::size_t i = 0u; i < block_size; ++i) {
    data[i] = static_cast<std::uint8_t>(
        (seed * 37u + static_cast<std::uint32_t>(i) * 11u + 3u) & 0xFFu);
  }
  if (starts_with_magic) {
    put_u32(data, 0u, jbd2::kJournalMagic);
  }
  return data;
}

jbd2::LogBlock make_log_block(std::uint64_t target,
                              const std::vector<std::uint8_t>& data) {
  jbd2::LogBlock block;
  block.block = target;
  block.data = data;
  return block;
}

void test_crc32c() {
  const std::string check = "123456789";
  CHECK_EQ(jbd2::crc32c(check.data(), check.size()), 0xE3069283u);

  const std::string first = "1234";
  const std::string second = "56789";
  const std::uint32_t partial =
      jbd2::crc32c(first.data(), first.size(), 0u);
  CHECK_EQ(jbd2::crc32c(second.data(), second.size(), partial), 0xE3069283u);
}

void test_magic_escape_and_idempotence() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(16u, block_size);
  jbd2::MemoryBlockDevice data(16u, block_size);
  jbd2::Journal::format(journal);

  const std::vector<std::uint8_t> payload = make_data(block_size, 7u, true);
  jbd2::Journal writer(journal, data);
  const jbd2::TransactionId tid =
      writer.commit({make_log_block(5u, payload)});
  CHECK_EQ(tid, 1u);

  // One transaction is descriptor (1), data (2), commit (3).
  const std::vector<std::uint8_t> raw_data = journal.block(2u);
  CHECK_EQ(raw_data.size(), static_cast<std::size_t>(block_size));
  CHECK_EQ(get_u32(raw_data.data()), 0u);
  CHECK_EQ(get_u32(raw_data.data() + 4u), get_u32(payload.data() + 4u));

  const std::vector<std::uint8_t> descriptor = journal.block(1u);
  CHECK_EQ(get_u32(descriptor.data() + 28u),
           jbd2::JBD2_FLAG_ESCAPE | jbd2::JBD2_FLAG_LAST_TAG);

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport first = recovery.recover();
  CHECK_TRUE(first.ok);
  CHECK_EQ(first.last_commit, 1u);
  CHECK_EQ(first.replayed_blocks, static_cast<std::uint64_t>(1u));
  CHECK_TRUE(data.block(5u) == payload);

  const std::vector<std::uint8_t> once = data.snapshot();
  const jbd2::RecoveryReport second = recovery.recover();
  CHECK_TRUE(second.ok);
  CHECK_EQ(second.last_commit, 1u);
  CHECK_TRUE(data.snapshot() == once);
}

void test_revoke_protects_newer_nonjournal_data() {
  constexpr std::uint32_t block_size = 256u;
  constexpr std::uint64_t directory_block = 9u;
  jbd2::MemoryBlockDevice journal(32u, block_size);
  jbd2::MemoryBlockDevice data(32u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  const std::vector<std::uint8_t> old_directory =
      make_data(block_size, 11u, false);
  const std::vector<std::uint8_t> deletion_metadata =
      make_data(block_size, 12u, false);
  writer.commit({make_log_block(directory_block, old_directory)});
  writer.commit({make_log_block(13u, deletion_metadata)}, {directory_block});

  // The block has already been reallocated to a non-journaled file write.
  const std::vector<std::uint8_t> file_data =
      make_data(block_size, 13u, false);
  CHECK_TRUE(data.set_block(directory_block, file_data));

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport scan = recovery.scan_only();
  CHECK_TRUE(scan.ok);
  CHECK_EQ(scan.last_commit, 2u);
  CHECK_EQ(scan.revoked_blocks, static_cast<std::uint64_t>(1u));
  CHECK_TRUE(data.block(directory_block) == file_data);

  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_EQ(report.last_commit, 2u);
  CHECK_EQ(report.skipped_revoked_blocks, static_cast<std::uint64_t>(1u));
  CHECK_TRUE(data.block(directory_block) == file_data);
  CHECK_TRUE(data.block(13u) == deletion_metadata);

  const std::vector<std::uint8_t> after_first = data.snapshot();
  const jbd2::RecoveryReport again = recovery.recover();
  CHECK_TRUE(again.ok);
  CHECK_TRUE(data.snapshot() == after_first);
}

void test_reallocation_after_revoke_is_replayed() {
  constexpr std::uint32_t block_size = 256u;
  constexpr std::uint64_t reused_block = 4u;
  jbd2::MemoryBlockDevice journal(32u, block_size);
  jbd2::MemoryBlockDevice data(32u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  const std::vector<std::uint8_t> old_directory =
      make_data(block_size, 21u, false);
  const std::vector<std::uint8_t> deletion =
      make_data(block_size, 22u, false);
  const std::vector<std::uint8_t> replacement =
      make_data(block_size, 23u, true);

  writer.commit({make_log_block(reused_block, old_directory)});
  writer.commit({make_log_block(10u, deletion)}, {reused_block});
  writer.commit({make_log_block(reused_block, replacement)});

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_EQ(report.last_commit, 3u);
  CHECK_EQ(report.skipped_revoked_blocks, static_cast<std::uint64_t>(1u));
  CHECK_EQ(report.replayed_blocks, static_cast<std::uint64_t>(2u));
  CHECK_TRUE(data.block(reused_block) == replacement);
}

std::vector<std::uint8_t> make_partial_descriptor(
    std::uint32_t block_size, jbd2::TransactionId tid,
    jbd2::BlockNumber target) {
  std::vector<std::uint8_t> descriptor(block_size, 0u);
  put_u32(descriptor, 0u, jbd2::kJournalMagic);
  put_u32(descriptor, 4u, jbd2::JBD2_DESCRIPTOR_BLOCK);
  put_u32(descriptor, 8u, tid);
  put_u64(descriptor, 16u, target);
  put_u32(descriptor, 24u, 0xDEADBEEFu);
  put_u32(descriptor, 28u, jbd2::JBD2_FLAG_LAST_TAG);
  reseal_header(descriptor);
  return descriptor;
}

void test_ring_wrap_and_torn_tail() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(12u, block_size);
  jbd2::MemoryBlockDevice data(32u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  const std::vector<std::uint8_t> d1 = make_data(block_size, 31u, false);
  const std::vector<std::uint8_t> d2 = make_data(block_size, 32u, false);
  const std::vector<std::uint8_t> d3 = make_data(block_size, 33u, false);
  const std::vector<std::uint8_t> d4 = make_data(block_size, 34u, false);

  const jbd2::TransactionId t1 =
      writer.commit({make_log_block(1u, d1)});
  const jbd2::TransactionId t2 =
      writer.commit({make_log_block(2u, d2)});
  const jbd2::TransactionId t3 =
      writer.commit({make_log_block(3u, d3)});
  CHECK_EQ(t2, t1 + 1u);
  CHECK_EQ(t3, t2 + 1u);

  CHECK_TRUE(writer.checkpoint_through(t1));
  const jbd2::TransactionId t4 =
      writer.commit({make_log_block(4u, d4)});
  CHECK_EQ(t4, t3 + 1u);
  CHECK_EQ(writer.head_block(), 2u);
  CHECK_EQ(writer.start_block(), 4u);

  // Emit a valid descriptor with no data/commit at the head.  This models a
  // power loss after the first journal block of a transaction reached disk.
  const std::vector<std::uint8_t> torn =
      make_partial_descriptor(block_size, writer.next_transaction_id(), 20u);
  CHECK_TRUE(journal.set_block(writer.head_block(), torn));

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_TRUE(report.truncated);
  CHECK_EQ(report.last_commit, t4);
  CHECK_TRUE(data.block(1u) == d1);
  CHECK_TRUE(data.block(2u) == d2);
  CHECK_TRUE(data.block(3u) == d3);
  CHECK_TRUE(data.block(4u) == d4);
  CHECK_TRUE(data.block(20u) == std::vector<std::uint8_t>(block_size, 0u));
}

void test_crc_corruption_stops_replay() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(16u, block_size);
  jbd2::MemoryBlockDevice data(16u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  const std::vector<std::uint8_t> good = make_data(block_size, 41u, false);
  const std::vector<std::uint8_t> bad = make_data(block_size, 42u, false);
  const jbd2::TransactionId t1 =
      writer.commit({make_log_block(1u, good)});
  writer.commit({make_log_block(2u, bad)});

  // T2 is descriptor(4), data(5), commit(6).
  const std::uint8_t damaged = 0xA5u;
  CHECK_TRUE(journal.poke(5u, 100u, &damaged, 1u));

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_TRUE(report.truncated);
  CHECK_EQ(report.last_commit, t1);
  CHECK_TRUE(data.block(1u) == good);
  CHECK_TRUE(data.block(2u) == std::vector<std::uint8_t>(block_size, 0u));
}

void test_sequence_gap_stops_scan() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(16u, block_size);
  jbd2::MemoryBlockDevice data(16u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  const std::vector<std::uint8_t> first = make_data(block_size, 51u, false);
  const std::vector<std::uint8_t> second = make_data(block_size, 52u, false);
  const jbd2::TransactionId t1 =
      writer.commit({make_log_block(1u, first)});
  writer.commit({make_log_block(2u, second)});

  std::vector<std::uint8_t> descriptor = journal.block(4u);
  put_u32(descriptor, 8u, 99u);
  reseal_header(descriptor);
  CHECK_TRUE(journal.set_block(4u, descriptor));

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_TRUE(report.truncated);
  CHECK_EQ(report.last_commit, t1);
  CHECK_TRUE(report.stop_reason.find("gap") != std::string::npos);
  CHECK_TRUE(data.block(1u) == first);
  CHECK_TRUE(data.block(2u) == std::vector<std::uint8_t>(block_size, 0u));
}

void test_magic_mismatch_and_missing_commit() {
  constexpr std::uint32_t block_size = 256u;

  {
    jbd2::MemoryBlockDevice journal(16u, block_size);
    jbd2::MemoryBlockDevice data(16u, block_size);
    jbd2::Journal::format(journal);
    jbd2::Journal writer(journal, data);
    const std::vector<std::uint8_t> first = make_data(block_size, 61u, false);
    const std::vector<std::uint8_t> second = make_data(block_size, 62u, false);
    const jbd2::TransactionId t1 =
        writer.commit({make_log_block(1u, first)});
    writer.commit({make_log_block(2u, second)});

    std::vector<std::uint8_t> descriptor = journal.block(4u);
    put_u32(descriptor, 0u, 0xDEADBEEFu);
    CHECK_TRUE(journal.set_block(4u, descriptor));

    jbd2::Recovery recovery(journal, data);
    const jbd2::RecoveryReport report = recovery.recover();
    CHECK_TRUE(report.ok);
    CHECK_TRUE(report.truncated);
    CHECK_EQ(report.last_commit, t1);
    CHECK_TRUE(data.block(2u) == std::vector<std::uint8_t>(block_size, 0u));
  }

  {
    jbd2::MemoryBlockDevice journal(16u, block_size);
    jbd2::MemoryBlockDevice data(16u, block_size);
    jbd2::Journal::format(journal);
    jbd2::Journal writer(journal, data);
    const std::vector<std::uint8_t> first = make_data(block_size, 63u, false);
    const std::vector<std::uint8_t> second = make_data(block_size, 64u, false);
    const jbd2::TransactionId t1 =
        writer.commit({make_log_block(1u, first)});
    writer.commit({make_log_block(2u, second)});

    const std::vector<std::uint8_t> zero(block_size, 0u);
    CHECK_TRUE(journal.set_block(6u, zero));

    jbd2::Recovery recovery(journal, data);
    const jbd2::RecoveryReport report = recovery.recover();
    CHECK_TRUE(report.ok);
    CHECK_TRUE(report.truncated);
    CHECK_EQ(report.last_commit, t1);
    CHECK_TRUE(data.block(1u) == first);
    CHECK_TRUE(data.block(2u) == std::vector<std::uint8_t>(block_size, 0u));
  }
}

void test_checkpoint_moves_start() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(16u, block_size);
  jbd2::MemoryBlockDevice data(16u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  const std::vector<std::uint8_t> first = make_data(block_size, 71u, false);
  const std::vector<std::uint8_t> second = make_data(block_size, 72u, false);
  const jbd2::TransactionId t1 =
      writer.commit({make_log_block(1u, first)});
  writer.commit({make_log_block(2u, second)});

  CHECK_TRUE(writer.checkpoint_through(t1));
  CHECK_EQ(writer.start_block(), 4u);
  CHECK_EQ(writer.start_sequence(), t1 + 1u);
  CHECK_TRUE(data.block(1u) == first);
  CHECK_TRUE(data.block(2u) == std::vector<std::uint8_t>(block_size, 0u));

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_EQ(report.first_sequence, t1 + 1u);
  CHECK_EQ(report.last_commit, t1 + 1u);
  CHECK_EQ(report.committed_transactions, 1u);
  CHECK_TRUE(data.block(2u) == second);

  writer.checkpoint();
  CHECK_EQ(writer.start_block(), 0u);
  CHECK_EQ(writer.start_sequence(), t1 + 2u);
}

void test_multi_descriptor_and_revoke_blocks() {
  constexpr std::uint32_t block_size = 128u;
  constexpr std::uint32_t entries = 20u;
  jbd2::MemoryBlockDevice journal(64u, block_size);
  jbd2::MemoryBlockDevice data(64u, block_size);
  jbd2::Journal::format(journal);
  jbd2::Journal writer(journal, data);

  std::vector<jbd2::LogBlock> blocks;
  std::vector<std::uint64_t> revokes;
  std::vector<std::vector<std::uint8_t>> expected;
  blocks.reserve(entries);
  revokes.reserve(entries);
  expected.reserve(entries);
  for (std::uint32_t i = 0u; i < entries; ++i) {
    expected.push_back(make_data(block_size, 100u + i, (i % 3u) == 0u));
    blocks.push_back(make_log_block(static_cast<std::uint64_t>(i) + 1u,
                                    expected.back()));
    revokes.push_back(static_cast<std::uint64_t>(i) + 101u);
  }

  const jbd2::TransactionId tid = writer.commit(blocks, revokes);
  CHECK_EQ(tid, 1u);

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport scan = recovery.scan_only();
  CHECK_TRUE(scan.ok);
  CHECK_EQ(scan.last_commit, 1u);
  CHECK_EQ(scan.revoked_blocks, static_cast<std::uint64_t>(entries));

  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_EQ(report.last_commit, 1u);
  for (std::uint32_t i = 0u; i < entries; ++i) {
    CHECK_TRUE(data.block(static_cast<std::uint64_t>(i) + 1u) == expected[i]);
  }
}

void test_auto_checkpoint_reclaims_ring() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(8u, block_size);
  jbd2::MemoryBlockDevice data(16u, block_size);
  jbd2::Journal::format(journal);
  jbd2::JournalConfig config;
  config.auto_checkpoint = true;
  jbd2::Journal writer(journal, data, config);

  for (std::uint32_t i = 1u; i <= 6u; ++i) {
    const std::vector<std::uint8_t> payload =
        make_data(block_size, 200u + i, (i % 2u) == 0u);
    const jbd2::TransactionId tid =
        writer.commit({make_log_block(1u, payload)});
    CHECK_EQ(tid, i);
  }

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_TRUE(data.block(1u) == make_data(block_size, 206u, true));
  CHECK_TRUE(report.last_commit <= 6u);
}

void test_writer_resumes_at_torn_transaction_start() {
  constexpr std::uint32_t block_size = 256u;
  jbd2::MemoryBlockDevice journal(16u, block_size);
  jbd2::MemoryBlockDevice data(16u, block_size);
  jbd2::Journal::format(journal);

  const std::vector<std::uint8_t> first = make_data(block_size, 81u, false);
  const std::vector<std::uint8_t> discarded = make_data(block_size, 82u, false);
  {
    jbd2::Journal writer(journal, data);
    const jbd2::TransactionId t1 =
        writer.commit({make_log_block(1u, first)});
    writer.commit({make_log_block(2u, discarded)});
    CHECK_EQ(t1, 1u);
  }

  // Damage the data block of T2.  A fresh writer must restart at T2's
  // descriptor (block 4), not in the middle of T2 at block 5.
  const std::uint8_t damaged = 0x5Au;
  CHECK_TRUE(journal.poke(5u, 60u, &damaged, 1u));

  const std::vector<std::uint8_t> replacement =
      make_data(block_size, 83u, true);
  {
    jbd2::Journal writer(journal, data);
    CHECK_EQ(writer.next_transaction_id(), 2u);
    CHECK_EQ(writer.head_block(), 4u);
    const jbd2::TransactionId tid =
        writer.commit({make_log_block(3u, replacement)});
    CHECK_EQ(tid, 2u);
  }

  jbd2::Recovery recovery(journal, data);
  const jbd2::RecoveryReport report = recovery.recover();
  CHECK_TRUE(report.ok);
  CHECK_EQ(report.last_commit, 2u);
  CHECK_TRUE(!report.truncated);
  CHECK_TRUE(data.block(1u) == first);
  CHECK_TRUE(data.block(3u) == replacement);
  CHECK_TRUE(data.block(2u) == std::vector<std::uint8_t>(block_size, 0u));
}

void run_test(const char* name, void (*test)()) {
  try {
    test();
  } catch (const std::exception& error) {
    std::cerr << name << ": unexpected exception: " << error.what() << "\n";
    ++g_failures;
  } catch (...) {
    std::cerr << name << ": unexpected non-standard exception\n";
    ++g_failures;
  }
}

}  // namespace

int main() {
  run_test("crc32c", test_crc32c);
  run_test("magic_escape_and_idempotence", test_magic_escape_and_idempotence);
  run_test("revoke_protects_newer_nonjournal_data",
           test_revoke_protects_newer_nonjournal_data);
  run_test("reallocation_after_revoke_is_replayed",
           test_reallocation_after_revoke_is_replayed);
  run_test("ring_wrap_and_torn_tail", test_ring_wrap_and_torn_tail);
  run_test("crc_corruption_stops_replay", test_crc_corruption_stops_replay);
  run_test("sequence_gap_stops_scan", test_sequence_gap_stops_scan);
  run_test("magic_mismatch_and_missing_commit",
           test_magic_mismatch_and_missing_commit);
  run_test("checkpoint_moves_start", test_checkpoint_moves_start);
  run_test("multi_descriptor_and_revoke_blocks",
           test_multi_descriptor_and_revoke_blocks);
  run_test("auto_checkpoint_reclaims_ring", test_auto_checkpoint_reclaims_ring);
  run_test("writer_resumes_at_torn_transaction_start",
           test_writer_resumes_at_torn_transaction_start);

  if (g_failures != 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all journal tests passed\n";
  return 0;
}
