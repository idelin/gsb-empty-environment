#include <cstdio>
#include <sstream>

#include "test_helpers.h"

namespace rar5guard::test {
namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* expr, const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("FAIL %s:%d: %s\n", file, line, expr);
  }
}

#define CHECK(cond) Check((cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                        \
  do {                                                                    \
    ++g_checks;                                                           \
    auto actual_value = (actual);                                         \
    auto expected_value = (expected);                                     \
    if (!(actual_value == expected_value)) {                              \
      ++g_failures;                                                       \
      std::printf("FAIL %s:%d: %s == %s (got %d want %d)\n", __FILE__,    \
                  __LINE__, #actual, #expected,                           \
                  static_cast<int>(actual_value),                         \
                  static_cast<int>(expected_value));                      \
    }                                                                     \
  } while (0)

using rar5guard::Audit;
using rar5guard::AuditPolicy;
using rar5guard::AuditStatus;

FileSpec StoredSpec(const std::string& name, const std::string& payload) {
  FileSpec spec;
  spec.name = name;
  Bytes data(payload.begin(), payload.end());
  spec.unpacked_size = data.size();
  spec.data = data;
  spec.data_crc = Crc32(data.data(), data.size());
  return spec;
}

Bytes ArchiveWithFiles(const std::vector<FileSpec>& specs) {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  AppendMainBlock(archive);
  for (const FileSpec& spec : specs) {
    AppendFileBlock(archive, spec);
  }
  AppendEndBlock(archive);
  return archive;
}

void TestCrc32KnownVector() {
  const std::string input = "123456789";
  const auto data = reinterpret_cast<const std::uint8_t*>(input.data());
  CHECK_EQ(Crc32(data, input.size()), 0xCBF43926U);
}

void TestVintEncodingRoundTrip() {
  // Each canonical encoding must use the minimum number of bytes.
  struct Case {
    std::uint64_t value;
    std::size_t length;
  };
  const Case cases[] = {
      {0ULL, 1},          {1ULL, 1},          {127ULL, 1},
      {128ULL, 2},        {16383ULL, 2},      {16384ULL, 3},
      {2097151ULL, 3},    {2097152ULL, 4},
      {0x7FFFFFFFFFFFFFFFULL, 9},
  };
  for (const Case& test_case : cases) {
    const Bytes encoded = VintBytes(test_case.value);
    CHECK_EQ(encoded.size(), test_case.length);
    CHECK((encoded.back() & 0x80U) == 0);
    for (std::size_t i = 0; i + 1 < encoded.size(); ++i) {
      CHECK((encoded[i] & 0x80U) != 0);
    }
  }
}

void TestValidArchiveAndStoredCrc() {
  const Bytes archive = ValidArchive();
  const auto report = Audit(archive);
  CHECK_EQ(report.status, AuditStatus::kOk);
  CHECK_EQ(report.entries.size(), 1U);
  CHECK(report.entries[0].name == "hello.txt");
  CHECK(report.entries[0].stored);
  CHECK_EQ(report.block_count, 3U);
}

void TestStreamApi() {
  const Bytes archive = ValidArchive();
  std::istringstream stream(std::string(
      reinterpret_cast<const char*>(archive.data()), archive.size()),
      std::ios::binary);
  const auto report = Audit(stream);
  CHECK_EQ(report.status, AuditStatus::kOk);
  CHECK_EQ(report.entries.size(), 1U);
}

void TestBadSignature() {
  Bytes archive = ValidArchive();
  archive[0] ^= 0xFFU;
  CHECK_EQ(Audit(archive).status, AuditStatus::kBadSignature);
}

void TestTruncatedSignature() {
  Bytes archive = ValidArchive();
  archive.resize(4);
  CHECK_EQ(Audit(archive).status, AuditStatus::kTruncated);
}

void TestHeaderCrcTamper() {
  Bytes archive = ValidArchive();
  // Flip a byte inside the Main header (after 4-byte CRC + CRC field).
  archive[12] ^= 0x01U;
  CHECK_EQ(Audit(archive).status, AuditStatus::kHeaderCrcMismatch);
}

void TestMissingEndOfArchive() {
  // Build sig + main + one complete file block with no EndOfArchive block.
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  AppendMainBlock(archive);
  AppendFileBlock(archive, StoredSpec("only.txt", "data"));
  CHECK_EQ(Audit(archive).status, AuditStatus::kMissingEndOfArchive);
}

void TestDataTruncation() {
  // Declare a DataSize larger than the bytes actually appended, so the data
  // area overruns the end of the stream before the End block is reached.
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  AppendMainBlock(archive);
  FileSpec spec = StoredSpec("cut.txt", "short");
  spec.declared_data_size = 64;  // Advertise more data than is appended.
  AppendFileBlock(archive, spec);
  AppendEndBlock(archive);
  CHECK_EQ(Audit(archive).status, AuditStatus::kDataSizeOverflow);
}

void RunCoreTests() {
  TestCrc32KnownVector();
  TestVintEncodingRoundTrip();
  TestValidArchiveAndStoredCrc();
  TestStreamApi();
  TestBadSignature();
  TestTruncatedSignature();
  TestHeaderCrcTamper();
  TestMissingEndOfArchive();
  TestDataTruncation();
}

Bytes BlockWithRawHeader(const Bytes& raw_header) {
  Bytes region = VintBytes(raw_header.size());
  region.insert(region.end(), raw_header.begin(), raw_header.end());
  Bytes block;
  PutU32Le(block, Crc32(region.data(), region.size()));
  block.insert(block.end(), region.begin(), region.end());
  return block;
}

void TestVintTooLong() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  // Malformed HeaderType VINT (11 bytes) sits at a valid header offset.
  Bytes raw = LongVint11();
  PutVint(raw, 0U);
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  CHECK_EQ(Audit(archive).status, AuditStatus::kVintTooLong);
}

void TestVintOverflow() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  Bytes raw = OverflowVint10();
  PutVint(raw, 0U);
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  CHECK_EQ(Audit(archive).status, AuditStatus::kVintOverflow);
}

void TestVintTruncated() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  // Valid CRC over (HeaderSize VINT + a truncated HeaderType continuation
  // byte); the HeaderType VINT promises another byte that is missing.
  Bytes region = VintBytes(1U);
  region.push_back(0x80U);
  PutU32Le(archive, Crc32(region.data(), region.size()));
  archive.insert(archive.end(), region.begin(), region.end());
  CHECK_EQ(Audit(archive).status, AuditStatus::kVintTruncated);
}

void TestVintNotCanonical() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  Bytes raw = NonCanonicalVint();
  PutVint(raw, 0U);
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  CHECK_EQ(Audit(archive).status, AuditStatus::kVintNotCanonical);
}

void TestPathTraversal() {
  const auto report = Audit(
      ArchiveWithFiles({StoredSpec("../evil.txt", "x")}));
  CHECK_EQ(report.status, AuditStatus::kPathTraversal);
}

void TestAbsolutePath() {
  CHECK_EQ(Audit(ArchiveWithFiles({StoredSpec("/etc/passwd", "x")}))
               .status,
           AuditStatus::kAbsolutePath);
  CHECK_EQ(Audit(ArchiveWithFiles({StoredSpec("C:\\evil", "x")}))
               .status,
           AuditStatus::kAbsolutePath);
}

void TestAdsInjection() {
  const auto report =
      Audit(ArchiveWithFiles({StoredSpec("doc.pdf:evil.exe", "x")}));
  CHECK_EQ(report.status, AuditStatus::kAdsInjection);
}

void TestControlCharacter() {
  std::string name("a\0b.txt", 6);
  const auto report =
      Audit(ArchiveWithFiles({StoredSpec(name, "x")}));
  CHECK_EQ(report.status, AuditStatus::kIllegalControlChar);
}

void TestAmbiguousTrailingSpaceDot() {
  // "report.pdf" and "report.pdf " normalize to the same Windows path.
  const auto space = Audit(ArchiveWithFiles(
      {StoredSpec("report.pdf", "a"), StoredSpec("report.pdf ", "b")}));
  CHECK_EQ(space.status, AuditStatus::kAmbiguousName);

  const auto dot = Audit(ArchiveWithFiles(
      {StoredSpec("report.pdf", "a"), StoredSpec("report.pdf.", "b")}));
  CHECK_EQ(dot.status, AuditStatus::kAmbiguousName);

  // Case-only difference also collapses to the same canonical key.
  const auto cas = Audit(ArchiveWithFiles(
      {StoredSpec("Report.PDF", "a"), StoredSpec("report.pdf", "b")}));
  CHECK_EQ(cas.status, AuditStatus::kAmbiguousName);
}

void TestBombRatio() {
  FileSpec spec;
  spec.name = "bomb.bin";
  spec.unpacked_size = 10000;
  spec.data = Bytes(10, 0x41U);
  spec.data_crc = Crc32(spec.data.data(), spec.data.size());
  AuditPolicy policy;
  policy.max_compression_ratio = 100;
  const auto report = Audit(ArchiveWithFiles({spec}), policy);
  CHECK_EQ(report.status, AuditStatus::kBombRatioExceeded);
}

void TestBombTotal() {
  FileSpec spec = StoredSpec("big.bin", "abc");
  spec.unpacked_size = 4096;
  AuditPolicy policy;
  policy.max_total_unpacked_bytes = 1024;
  const auto report = Audit(ArchiveWithFiles({spec}), policy);
  CHECK_EQ(report.status, AuditStatus::kBombTotalExceeded);
}

void TestStoredDataCrcMismatch() {
  FileSpec spec = StoredSpec("ok.txt", "payload");
  spec.data_crc ^= 0xDEADBEEFU;
  const auto report = Audit(ArchiveWithFiles({spec}));
  CHECK_EQ(report.status, AuditStatus::kDataCrcMismatch);
}

void RunAttackTests() {
  TestVintTooLong();
  TestVintOverflow();
  TestVintTruncated();
  TestVintNotCanonical();
  TestPathTraversal();
  TestAbsolutePath();
  TestAdsInjection();
  TestControlCharacter();
  TestAmbiguousTrailingSpaceDot();
  TestBombRatio();
  TestBombTotal();
  TestStoredDataCrcMismatch();
}

FileSpec LinkSpec(const std::string& name, std::uint64_t redir_type,
                  std::uint64_t flags, const std::string& target) {
  FileSpec spec;
  spec.name = name;
  spec.file_flags = 0x01U;  // Directory-capable link entry, no data CRC.
  spec.set_crc_field = false;
  spec.extra = RedirRecord(redir_type, flags, target);
  return spec;
}

void TestRedirEscapeParent() {
  const auto report = Audit(ArchiveWithFiles(
      {LinkSpec("link", 1, 0x03, "../../etc/passwd")}));
  CHECK_EQ(report.status, AuditStatus::kRedirEscape);
}

void TestRedirAbsolutePath() {
  const auto unix_link = Audit(ArchiveWithFiles(
      {LinkSpec("link", 1, 0x03, "/etc/passwd")}));
  CHECK_EQ(unix_link.status, AuditStatus::kAbsolutePath);

  const auto drive_link = Audit(ArchiveWithFiles(
      {LinkSpec("link", 2, 0x03, "C:\\Windows")}));
  CHECK_EQ(drive_link.status, AuditStatus::kAbsolutePath);
}

void TestJunctionEscape() {
  const auto report = Audit(ArchiveWithFiles(
      {LinkSpec("junction", 3, 0x03, "..\\..\\outside")}));
  CHECK_EQ(report.status, AuditStatus::kRedirEscape);
}

void TestWriteThroughSymlinkEscape() {
  // A safe-looking symlink followed by a write that resolves outside root.
  const FileSpec link = LinkSpec("docs", 1, 0x03, "..");
  const FileSpec write = StoredSpec("docs/inside.txt", "x");
  const auto report = Audit(ArchiveWithFiles({link, write}));
  CHECK_EQ(report.status, AuditStatus::kRedirEscape);
}

void TestSymlinkCycleRejected() {
  const FileSpec a = LinkSpec("a", 1, 0x03, "b");
  const FileSpec b = LinkSpec("b", 1, 0x03, "a");
  const FileSpec write = StoredSpec("a/x.txt", "x");
  const auto report = Audit(ArchiveWithFiles({a, b, write}));
  CHECK_EQ(report.status, AuditStatus::kRedirEscape);
}

void TestSafeInternalRedirAccepted() {
  const FileSpec link = LinkSpec("alias", 1, 0x03, "target/dir");
  const FileSpec target = StoredSpec("target/dir/file.txt", "x");
  const auto report = Audit(ArchiveWithFiles({link, target}));
  CHECK_EQ(report.status, AuditStatus::kOk);
  CHECK_EQ(report.entries.size(), 2U);
  CHECK_EQ(report.entries[0].redir, rar5guard::RedirKind::kUnixSymlink);
}

void TestRedirMalformed() {
  // REDIR with an unknown redir type.
  Bytes payload;
  PutVint(payload, 99U);
  PutVint(payload, 0x03U);
  PutVint(payload, 1U);
  payload.push_back(static_cast<std::uint8_t>('x'));
  FileSpec spec = LinkSpec("link", 1, 0x03, "target");
  spec.extra = ExtraRecord(0x05, payload);
  const auto report = Audit(ArchiveWithFiles({spec}));
  CHECK_EQ(report.status, AuditStatus::kRedirMalformed);
}

void TestExtraAreaOutOfRange() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  AppendMainBlock(archive);

  // End block advertising an extra area larger than the header itself.
  Bytes header;
  PutVint(header, 5U);     // HeaderType = EndOfArchive.
  PutVint(header, 1U);     // HeaderFlags = extra area present.
  PutVint(header, 9999U);  // ExtraAreaSize beyond the header region.
  Bytes region = VintBytes(header.size());
  region.insert(region.end(), header.begin(), header.end());
  Bytes block;
  PutU32Le(block, Crc32(region.data(), region.size()));
  block.insert(block.end(), region.begin(), region.end());
  archive.insert(archive.end(), block.begin(), block.end());
  AppendEndBlock(archive);
  CHECK_EQ(Audit(archive).status, AuditStatus::kExtraAreaOutOfRange);
}

void TestExtraAreaMalformedTlv() {
  FileSpec spec = StoredSpec("f.txt", "x");
  // Claim a TLV larger than the extra area itself.
  Bytes broken;
  PutVint(broken, 0x05U);
  PutVint(broken, 100U);
  broken.push_back(0x01U);
  spec.extra = broken;
  const auto report = Audit(ArchiveWithFiles({spec}));
  CHECK_EQ(report.status, AuditStatus::kExtraAreaMalformed);
}

void TestHardLinkTargetInsideRoot() {
  const FileSpec link = LinkSpec("hard", 4, 0x03, "target/file.txt");
  const FileSpec target = StoredSpec("target/file.txt", "x");
  const auto report = Audit(ArchiveWithFiles({link, target}));
  CHECK_EQ(report.status, AuditStatus::kOk);
  CHECK_EQ(report.entries[0].redir, rar5guard::RedirKind::kHardLink);
}

void TestHardLinkEscape() {
  const FileSpec link = LinkSpec("hard", 4, 0x03, "../../outside.txt");
  const auto report = Audit(ArchiveWithFiles({link}));
  CHECK_EQ(report.status, AuditStatus::kRedirEscape);
}

void TestUnknownBlockType() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  Bytes raw;
  PutVint(raw, 99U);  // HeaderType outside 1..5.
  PutVint(raw, 0U);
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  AppendEndBlock(archive);
  CHECK_EQ(Audit(archive).status, AuditStatus::kUnknownBlockType);
}

void TestReservedHeaderFlags() {
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  Bytes raw;
  PutVint(raw, 5U);
  PutVint(raw, 0x80U);  // Undefined reserved flag bit.
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  AppendEndBlock(archive);
  CHECK_EQ(Audit(archive).status, AuditStatus::kBadHeaderFlags);
}

void TestVintTenthByteOverflow() {
  // A 10-byte VINT whose final byte keeps the continuation bit set demands
  // an 11th byte and must be rejected as too long.
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  Bytes raw = Bytes(9, 0x80U);
  raw.push_back(0x81U);  // Continuation bit set on the 10th byte.
  PutVint(raw, 0U);
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  CHECK_EQ(Audit(archive).status, AuditStatus::kVintTooLong);
}

void TestVintTenByteAccepted() {
  // A 10-byte HeaderType VINT decoding to 5 (End) exercises the final-byte
  // path without overflowing. The encoding is non-canonical for such a small
  // value, so the canonical policy is relaxed for this boundary test.
  Bytes archive(std::begin(kRar5Signature), std::end(kRar5Signature));
  Bytes raw;
  for (int i = 0; i < 9; ++i) {
    raw.push_back(i == 0 ? 0x85U : 0x80U);  // First carries value 5.
  }
  raw.push_back(0x00U);    // Tenth byte terminates with zero high data.
  PutVint(raw, 0U);        // HeaderFlags following the 10-byte HeaderType.
  const Bytes block = BlockWithRawHeader(raw);
  archive.insert(archive.end(), block.begin(), block.end());
  AuditPolicy policy;
  policy.require_canonical_vint = false;
  CHECK_EQ(Audit(archive, policy).status, AuditStatus::kOk);
}

void RunRedirTests() {
  TestRedirEscapeParent();
  TestRedirAbsolutePath();
  TestJunctionEscape();
  TestWriteThroughSymlinkEscape();
  TestSymlinkCycleRejected();
  TestSafeInternalRedirAccepted();
  TestRedirMalformed();
  TestExtraAreaOutOfRange();
  TestExtraAreaMalformedTlv();
  TestHardLinkTargetInsideRoot();
  TestHardLinkEscape();
  TestUnknownBlockType();
  TestReservedHeaderFlags();
  TestVintTenthByteOverflow();
  TestVintTenByteAccepted();
}

}  // namespace
}  // namespace rar5guard::test

int main() {
  using namespace rar5guard::test;
  RunCoreTests();
  RunAttackTests();
  RunRedirTests();
  std::printf("checks=%d failures=%d\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
