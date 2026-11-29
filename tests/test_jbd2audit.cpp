#include <cstring>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

#include "jbd2audit/jbd2audit.hpp"
#include "journal_builder.hpp"

using jbd2audit::AuditConfig;
using jbd2audit::AuditStatus;
using jbd2audit::Crc32C;
using jbd2audit::kFeatureIncompat64Bit;
using jbd2audit::kFeatureIncompatChecksumV3;
using jbd2audit::testutil::BuildTag;
using jbd2audit::testutil::BuildTransaction;
using jbd2audit::testutil::JournalBuilder;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& name) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL: " << name << "\n";
  } else {
    std::cout << "ok  - " << name << "\n";
  }
}

AuditConfig BaseConfig() {
  AuditConfig config;
  config.fs_block_count = 10000;
  config.journal_start_block = 8000;
  config.journal_blocks = 32;
  config.extra_protected_blocks = {1, 2};
  config.reject_uncommitted = true;
  return config;
}

// A valid three-transaction log mixing revokes, ESCAPE, DELETED and
// foreign-UUID tags.
JournalBuilder ValidLog() {
  JournalBuilder builder(/*maxlen=*/40, /*first=*/3, /*start=*/4,
                         /*first_sequence=*/100);
  BuildTransaction txn1;
  txn1.revokes = {500};
  txn1.tags = {{100}, {200}, {300}};
  builder.AddTransaction(txn1);

  BuildTransaction txn2;
  txn2.tags = {{100},
               {400, /*escape=*/true},
               {500, false, /*deleted=*/true},
               {600, false, false, /*same_uuid=*/false}};
  builder.AddTransaction(txn2);

  BuildTransaction txn3;
  txn3.tags = {{700}};
  builder.AddTransaction(txn3);
  return builder;
}

void TestCrc32CKnownVector() {
  const std::string input = "123456789";
  std::vector<uint8_t> bytes(input.begin(), input.end());
  // Standard Castagnoli check value is 0xE3069283 after a final XOR; JBD2
  // stores the raw running value, i.e. 0x1CF96D7C.
  Check(Crc32C(bytes) == 0x1CF96D7CU,
        "crc32c Castagnoli raw (JBD2 style, no final XOR) known vector");
  Check(Crc32C(0U, nullptr, 0) == 0U, "crc32c empty/null is identity");
}

void TestValidJournal() {
  JournalBuilder builder = ValidLog();
  const std::vector<uint8_t> image = builder.Build();
  const auto report = jbd2audit::AuditJournal(image, BaseConfig());
  Check(report.status == AuditStatus::kOk,
        std::string("valid multi-transaction ring accepted: ") +
            jbd2audit::ToString(report.status) + " " + report.error.message);
  Check(report.transactions.size() == 3, "three transactions parsed");
  Check(report.blocksize == 1024 && report.maxlen == 40 && report.first == 3 &&
            report.start == 4,
        "superblock geometry echoed");
  Check(report.feature_incompat ==
            (kFeatureIncompat64Bit | kFeatureIncompatChecksumV3),
        "CSUM_V3 + 64BIT features recorded");
  Check(report.transactions[0].revoke_blocks.size() == 1 &&
            report.transactions[0].revoke_blocks[0] == 500,
        "revoke block parsed");
  Check(report.transactions[1].tags.size() == 4,
        "escape/deleted/foreign-uuid tags parsed");
  Check(report.transactions[1].tags[1].escape &&
            report.transactions[1].tags[2].deleted &&
            !report.transactions[1].tags[3].same_uuid,
        "tag flags decoded");
}

void TestRingWraparound() {
  // 40 payload blocks + descriptor + commit must wrap through maxlen back
  // onto blocks [first, start) before the transaction completes.
  JournalBuilder builder(48, 3, 4, 100);
  BuildTransaction txn;
  for (int i = 0; i < 40; ++i) {
    txn.tags.push_back(BuildTag{100 + static_cast<uint64_t>(i)});
  }
  builder.AddTransaction(txn);
  const std::vector<uint8_t> image = builder.Build();
  const auto report = jbd2audit::AuditJournal(image, BaseConfig());
  Check(report.status == AuditStatus::kOk,
        std::string("ring wraparound transaction accepted: ") +
            report.error.message);
  Check(report.transactions.size() == 1 &&
            report.transactions[0].tags.size() == 40,
        "all 40 tags recovered across ring wraparound");
}

void TestDescriptorChaining() {
  JournalBuilder builder(90, 3, 4, 100);
  BuildTransaction txn;
  for (int i = 0; i < 70; ++i) {
    txn.tags.push_back(BuildTag{300 + static_cast<uint64_t>(i)});
  }
  builder.AddTransaction(txn);
  const std::vector<uint8_t> image = builder.Build();
  const auto report = jbd2audit::AuditJournal(image, BaseConfig());
  Check(report.status == AuditStatus::kOk,
        std::string("chained descriptor blocks accepted: ") +
            report.error.message);
  Check(report.transactions[0].tags.size() == 70,
        "70 tags parsed across descriptor chain");
}

void TestSuperblockMagicTamper() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  JournalBuilder::PutBe32(image, 0, 0, 0xDEADBEEFU);
  const auto report = jbd2audit::AuditJournal(image, BaseConfig());
  Check(report.status == AuditStatus::kBadMagic,
        "superblock magic tamper rejected");
}

void TestSuperblockTypeTamper() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  JournalBuilder::PutBe32(image, 0, 4, 1);
  const auto report = jbd2audit::AuditJournal(image, BaseConfig());
  Check(report.status == AuditStatus::kBadSuperblockType,
        "superblock blocktype tamper rejected");
}

void TestSuperblockCrcTamper() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  JournalBuilder::FlipByte(image, 0, 0x60);
  const auto r1 = jbd2audit::AuditJournal(image, BaseConfig());
  Check(r1.status == AuditStatus::kSuperblockChecksumMismatch,
        "superblock content tamper detected by CRC32C");

  std::vector<uint8_t> image2 = builder.Build();
  JournalBuilder::FlipByte(image2, 0, 0x1A2);
  const auto r2 = jbd2audit::AuditJournal(image2, BaseConfig());
  Check(r2.status == AuditStatus::kSuperblockChecksumMismatch,
        "forged superblock checksum rejected");
}

void TestBadGeometry() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  JournalBuilder::PutBe32(image, 0, 0x0C, 3000);  // Not a power of two.
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kBadBlockSize,
        "non-power-of-two blocksize rejected");

  std::vector<uint8_t> image2 = builder.Build();
  JournalBuilder::PutBe32(image2, 0, 0x0C, 512);
  Check(jbd2audit::AuditJournal(image2, BaseConfig()).status ==
            AuditStatus::kBadBlockSize,
        "blocksize below 1024 rejected");

  std::vector<uint8_t> image3 = builder.Build();
  JournalBuilder::PutBe32(image3, 0, 0x10, 9999);
  Check(jbd2audit::AuditJournal(image3, BaseConfig()).status ==
            AuditStatus::kBadMaxLen,
        "s_maxlen beyond image rejected");

  std::vector<uint8_t> image4 = builder.Build();
  JournalBuilder::PutBe32(image4, 0, 0x14, 0);
  Check(jbd2audit::AuditJournal(image4, BaseConfig()).status ==
            AuditStatus::kBadFirst,
        "s_first == 0 rejected");

  std::vector<uint8_t> image5 = builder.Build();
  JournalBuilder::PutBe32(image5, 0, 0x1C, 2);
  Check(jbd2audit::AuditJournal(image5, BaseConfig()).status ==
            AuditStatus::kBadStart,
        "s_start outside ring rejected");
}

void TestChecksumDowngrade() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  image[0x190] = 0;
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kChecksumDowngrade,
        "CSUM_V3 downgrade to checksum_type 0 rejected");

  std::vector<uint8_t> image2 = builder.Build(kFeatureIncompatChecksumV3);
  Check(jbd2audit::AuditJournal(image2, BaseConfig()).status ==
            AuditStatus::kChecksumDowngrade,
        "CSUM_V3 without 64BIT rejected");

  std::vector<uint8_t> image3 = builder.Build();
  JournalBuilder::PutBe32(image3, 0, 0x28, 0x80U);
  Check(jbd2audit::AuditJournal(image3, BaseConfig()).status ==
            AuditStatus::kUnsupportedFeatures,
        "unknown incompat feature rejected");
}

void TestDescriptorTailTamper() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  const uint32_t desc = builder.DescriptorBlockOf(0);
  JournalBuilder::FlipByte(image, desc, 100);
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kDescriptorTailMismatch,
        "descriptor block tamper detected via tail CRC32C");
}

void TestDataBlockCrcTamper() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  JournalBuilder::FlipByte(image, builder.DataBlockOf(0, 0), 50);
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kTagChecksumMismatch,
        "data block tamper detected via tag t_checksum");

  std::vector<uint8_t> image2 = builder.Build();
  JournalBuilder::FlipByte(image2, builder.DataBlockOf(1, 0), 77);
  Check(jbd2audit::AuditJournal(image2, BaseConfig()).status ==
            AuditStatus::kTagChecksumMismatch,
        "ESCAPE payload tamper detected via tag t_checksum");
}

void TestCommitCrcTamper() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  const uint32_t commit = builder.CommitBlockOf(0);
  JournalBuilder::FlipByte(image, commit, 20);
  const auto r1 = jbd2audit::AuditJournal(image, BaseConfig());
  Check(r1.status == AuditStatus::kCommitTailMismatch ||
            r1.status == AuditStatus::kCommitChecksumMismatch,
        "commit body tamper rejected");

  std::vector<uint8_t> image2 = builder.Build();
  JournalBuilder::PutBe32(image2, commit, 12, 0x12345678U);
  Check(jbd2audit::AuditJournal(image2, BaseConfig()).status ==
            AuditStatus::kCommitChecksumMismatch,
        "forged commit transaction checksum rejected");

  BuildTransaction bad_time;
  bad_time.tags = {{150}};
  bad_time.bad_commit_time = true;
  JournalBuilder b2(24, 3, 4, 100);
  b2.AddTransaction(bad_time);
  Check(jbd2audit::AuditJournal(b2.Build(), BaseConfig()).status ==
            AuditStatus::kCommitTimeInvalid,
        "illegal commit timestamp rejected");
}

void TestTargetOutOfBounds() {
  JournalBuilder builder(24, 3, 4, 100);
  BuildTransaction txn;
  txn.tags = {{999999}};
  builder.AddTransaction(txn);
  Check(jbd2audit::AuditJournal(builder.Build(), BaseConfig()).status ==
            AuditStatus::kTargetOutOfBounds,
        "out-of-bounds target block rejected");
}

void TestProtectedBlockZero() {
  JournalBuilder builder(24, 3, 4, 100);
  BuildTransaction txn;
  txn.tags = {{0}};
  builder.AddTransaction(txn);
  Check(jbd2audit::AuditJournal(builder.Build(), BaseConfig()).status ==
            AuditStatus::kProtectedBlockWrite,
        "replay targeting block 0 rejected");

  JournalBuilder builder2(24, 3, 4, 100);
  BuildTransaction txn2;
  txn2.tags = {{2}};  // Listed in extra_protected_blocks.
  builder2.AddTransaction(txn2);
  Check(jbd2audit::AuditJournal(builder2.Build(), BaseConfig()).status ==
            AuditStatus::kProtectedBlockWrite,
        "replay targeting extra protected block rejected");
}

void TestJournalSelfReference() {
  JournalBuilder builder(24, 3, 4, 100);
  BuildTransaction txn;
  txn.tags = {{8005}};  // Inside journal region [8000, 8032).
  builder.AddTransaction(txn);
  Check(jbd2audit::AuditJournal(builder.Build(), BaseConfig()).status ==
            AuditStatus::kJournalSelfReference,
        "journal self-reference target rejected");
}

void TestRevokeCountRange() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  const uint32_t revoke = builder.RevokeBlockOf(0);
  JournalBuilder::PutBe32(image, revoke, 12, 18);  // Not 8-byte aligned.
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kRevokeCountRange,
        "misaligned r_count rejected");

  std::vector<uint8_t> image2 = builder.Build();
  JournalBuilder::PutBe32(image2, revoke, 12, 8);  // Below 16.
  Check(jbd2audit::AuditJournal(image2, BaseConfig()).status ==
            AuditStatus::kRevokeCountRange,
        "r_count below header size rejected");

  std::vector<uint8_t> image3 = builder.Build();
  JournalBuilder::PutBe32(image3, revoke, 12, 1024);  // Above blocksize-4.
  Check(jbd2audit::AuditJournal(image3, BaseConfig()).status ==
            AuditStatus::kRevokeCountRange,
        "r_count beyond block rejected");

  std::vector<uint8_t> image4 = builder.Build();
  JournalBuilder::FlipByte(image4, revoke, 40);  // Corrupt revoke body/tail.
  Check(jbd2audit::AuditJournal(image4, BaseConfig()).status ==
            AuditStatus::kRevokeTailMismatch,
        "revoke block tail CRC32C tamper rejected");
}

void TestRevokedTargetOutOfBounds() {
  JournalBuilder builder(24, 3, 4, 100);
  BuildTransaction txn;
  txn.revokes = {444444};
  txn.tags = {{120}};
  builder.AddTransaction(txn);
  Check(jbd2audit::AuditJournal(builder.Build(), BaseConfig()).status ==
            AuditStatus::kRevokedTargetOutOfBounds,
        "out-of-bounds revoked block number rejected");
}

void TestUnknownTagFlag() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  const uint32_t desc = builder.DescriptorBlockOf(0);
  // First tag flags live at descriptor offset 12+4 (header + t_blocknr).
  JournalBuilder::PutBe32(image, desc, 16, 0x0010U);  // Undefined flag bit.
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kUnknownTagFlag,
        "unknown descriptor tag flag bit rejected");
}

void TestMultiBlockRevokeChain() {
  // 130 revoked blocks force two revoke blocks (125 entries per 1 KiB block).
  JournalBuilder builder(60, 3, 4, 100);
  BuildTransaction txn;
  for (int i = 0; i < 130; ++i) {
    txn.revokes.push_back(600 + static_cast<uint64_t>(i));
  }
  txn.tags = {{777}};
  builder.AddTransaction(txn);
  const auto report = jbd2audit::AuditJournal(builder.Build(), BaseConfig());
  Check(report.status == AuditStatus::kOk,
        std::string("multi-block revoke chain accepted: ") +
            report.error.message);
  Check(report.transactions[0].revoke_blocks.size() == 130,
        "all 130 revoked block numbers recovered across revoke blocks");
  Check(builder.RevokeBlockOf(0, 1) != builder.RevokeBlockOf(0, 0),
        "revoke chain occupies two journal blocks");
}

void TestSequenceJump() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  const uint32_t second_txn = builder.BlockOfTransaction(1);
  JournalBuilder::PutBe32(image, second_txn, 8, 777);  // Forge sequence.
  const auto report = jbd2audit::AuditJournal(image, BaseConfig());
  Check(report.status == AuditStatus::kSequenceJump,
        "transaction sequence jump/replay rejected");
}

void TestSequenceWraparound() {
  // First sequence near the 32-bit boundary: wrap to 0 then 1 must be
  // accepted as a legitimate increment rather than a jump.
  JournalBuilder builder(20, 3, 4, 0xFFFFFFFEU);
  BuildTransaction t1;
  t1.tags = {{110}};
  builder.AddTransaction(t1);
  BuildTransaction t2;
  t2.tags = {{120}};
  builder.AddTransaction(t2);
  BuildTransaction t3;
  t3.tags = {{130}};
  builder.AddTransaction(t3);
  const auto report = jbd2audit::AuditJournal(builder.Build(), BaseConfig());
  Check(report.status == AuditStatus::kOk,
        std::string("32-bit sequence wraparound accepted: ") +
            report.error.message);
  Check(report.transactions.size() == 3 &&
            report.transactions[0].sequence == 0xFFFFFFFEU &&
            report.transactions[1].sequence == 0xFFFFFFFFU &&
            report.transactions[2].sequence == 0U,
        "wrapped sequence numbers recorded");
}

void TestRevokeSemantics() {
  // T1 writes block 900; T2 revokes 900 and writes 901/902; T3 writes 900
  // again after the revoke and overwrites 901.  Effective replay must keep
  // the newest surviving writes and drop the revoked stale one.
  JournalBuilder builder(60, 3, 4, 100);
  BuildTransaction t1;
  t1.tags = {{900}, {901}};
  builder.AddTransaction(t1);
  BuildTransaction t2;
  t2.revokes = {900};
  t2.tags = {{901}, {902}};
  builder.AddTransaction(t2);
  BuildTransaction t3;
  t3.tags = {{900}, {901}};
  builder.AddTransaction(t3);

  const auto report = jbd2audit::AuditJournal(builder.Build(), BaseConfig());
  Check(report.status == AuditStatus::kOk, "revoke-semantics log accepted");
  bool has_900 = false;
  bool has_902 = false;
  uint32_t seq_901 = 0;
  for (const auto& entry : report.effective_replay) {
    has_900 = has_900 || entry.target_block == 900;
    has_902 = has_902 || entry.target_block == 902;
    if (entry.target_block == 901) {
      seq_901 = entry.sequence;
    }
  }
  Check(has_900 && has_902,
        "post-revoke rewrite of 900 and independent 902 survive");
  Check(seq_901 == 102, "newest transaction wins conflicting target 901");

  bool stale_revoked = false;
  for (uint64_t target : report.revoked_targets) {
    stale_revoked = stale_revoked || target == 900;
  }
  Check(stale_revoked, "stale T1 write of revoked 900 suppressed");
}

void TestUncommittedTransaction() {
  JournalBuilder builder(24, 3, 4, 100);
  BuildTransaction txn;
  txn.tags = {{210}};
  txn.skip_commit = true;
  builder.AddTransaction(txn);

  AuditConfig strict = BaseConfig();
  strict.reject_uncommitted = true;
  const auto r1 = jbd2audit::AuditJournal(builder.Build(), strict);
  Check(r1.status == AuditStatus::kUncommittedTransaction,
        "truncated transaction without commit block rejected in strict mode");

  AuditConfig lenient = BaseConfig();
  lenient.reject_uncommitted = false;
  const auto r2 = jbd2audit::AuditJournal(builder.Build(), lenient);
  Check(r2.status == AuditStatus::kOk &&
            !r2.uncommitted_transactions.empty() &&
            r2.effective_replay.empty(),
        "lenient mode records truncation and excludes it from replay");
}

void TestTruncatedImage() {
  JournalBuilder builder = ValidLog();
  std::vector<uint8_t> image = builder.Build();
  image.resize(2048);  // Only superblock + one block.
  Check(jbd2audit::AuditJournal(image, BaseConfig()).status ==
            AuditStatus::kBadMaxLen,
        "image shorter than s_maxlen geometry rejected");
}

}  // namespace

int main() {
  const struct Case {
    const char* name;
    void (*fn)();
  } cases[] = {
      {"crc", TestCrc32CKnownVector},
      {"valid", TestValidJournal},
      {"wrap", TestRingWraparound},
      {"chain", TestDescriptorChaining},
      {"sbmagic", TestSuperblockMagicTamper},
      {"sbtype", TestSuperblockTypeTamper},
      {"sbcrc", TestSuperblockCrcTamper},
      {"geometry", TestBadGeometry},
      {"downgrade", TestChecksumDowngrade},
      {"desctail", TestDescriptorTailTamper},
      {"datacrc", TestDataBlockCrcTamper},
      {"commit", TestCommitCrcTamper},
      {"oob", TestTargetOutOfBounds},
      {"protect", TestProtectedBlockZero},
      {"selfref", TestJournalSelfReference},
      {"revokecount", TestRevokeCountRange},
      {"revokeoob", TestRevokedTargetOutOfBounds},
      {"tagflag", TestUnknownTagFlag},
      {"revokechain", TestMultiBlockRevokeChain},
      {"seqjump", TestSequenceJump},
      {"seqwrap", TestSequenceWraparound},
      {"revokesem", TestRevokeSemantics},
      {"truncated", TestUncommittedTransaction},
      {"shortimage", TestTruncatedImage},
  };
  for (const auto& test_case : cases) {
    try {
      test_case.fn();
    } catch (const std::exception& ex) {
      ++g_failures;
      std::cerr << "FAIL: " << test_case.name
                << " threw: " << ex.what() << "\n";
    }
  }

  std::cout << "\n" << (g_checks - g_failures) << "/" << g_checks
            << " checks passed\n";
  if (g_failures != 0) {
    std::cerr << g_failures << " CHECK(S) FAILED\n";
    return 1;
  }
  std::cout << "ALL TESTS PASSED\n";
  return 0;
}
