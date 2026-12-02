#include "test_framework.hpp"

#include "s3boot_guard/S3BootScript.hpp"

#include <array>
#include <string>
#include <vector>

using namespace s3bs;

namespace {

std::vector<std::uint8_t> Bytes(const std::string& s) {
  return std::vector<std::uint8_t>(s.begin(), s.end());
}

bool HexEquals(const Sha256Digest& digest, const char* expectedHex) {
  return Sha256::ToHex(digest) == expectedHex;
}

}  // namespace

S3BS_TEST(sha256_known_vectors) {
  S3BS_CHECK(HexEquals(Sha256::Hash(Bytes("")),
                        "e3b0c44298fc1c149afbf4c8996fb924"
                        "27ae41e4649b934ca495991b7852b855"));
  S3BS_CHECK(HexEquals(Sha256::Hash(Bytes("abc")),
                        "ba7816bf8f01cfea414140de5dae2223"
                        "b00361a396177a9cb410ff61f20015ad"));
  S3BS_CHECK(HexEquals(
      Sha256::Hash(Bytes("abcdbcdecdefdefgefghfghighijhijkijkljklm"
                          "klmnlmnomnopnopq")),
      "248d6a61d20638b8e5c026930c3e6039a33ce459"
      "64ff2167f6ecedd419db06c1"));

  // Two-block message (>55 bytes) exercises padding across blocks.
  const std::string longMessage(100, 'a');
  S3BS_CHECK(HexEquals(Sha256::Hash(Bytes(longMessage)),
                        "2816597888e4a0d3a36b82b83316ab32"
                        "680eb8f00f8cd3b904d681246d285a0e"));
}

S3BS_TEST(sha256_streaming_matches_one_shot) {
  const std::string message =
      "S3BootScriptGuard integrity digest streaming test payload";
  Sha256 hasher;
  hasher.Update(Bytes(message).data(), 7);
  hasher.Update(reinterpret_cast<const std::uint8_t*>(message.data() + 7),
                message.size() - 7);
  const Sha256Digest streamed = hasher.Final();
  const Sha256Digest oneshot = Sha256::Hash(Bytes(message));
  S3BS_CHECK(Sha256::ConstantTimeEqual(streamed, oneshot));
}

S3BS_TEST(sha256_hex_parse_and_constant_time) {
  const std::string hex =
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  Sha256Digest parsed{};
  S3BS_CHECK(Sha256::FromHex(hex, parsed));
  S3BS_CHECK(Sha256::ConstantTimeEqual(parsed, Sha256::Hash(Bytes("abc"))));
  S3BS_CHECK(!Sha256::FromHex("not-a-hash", parsed));
  S3BS_CHECK(!Sha256::FromHex("zz7816bf8f01cfea414140de5dae2223b00"
                              "361a396177a9cb410ff61f20015ad",
                              parsed));

  Sha256Digest other = parsed;
  other[0] ^= 0x01;
  S3BS_CHECK(!Sha256::ConstantTimeEqual(parsed, other));
}

S3BS_TEST(locked_hash_match_and_mismatch) {
  ScriptBuilder builder;
  builder.Information("locked-table")
      .MemWriteValue(Width::Uint32, 0x100000, 0x12345678)
      .Dispatch(0x20000);
  const std::vector<std::uint8_t> table = builder.Build();
  const Sha256Digest goodDigest = Sha256::Hash(table);

  Policy policy;
  policy.protected_buffer_limit = 4096;
  policy.memory_allow_ranges.push_back(MemoryRange{0x100000, 0x101000, "scratch"});
  policy.allowed_dispatch_entries.push_back(0x20000);
  policy.SetLockedSha256Hex(Sha256::ToHex(goodDigest));

  VerificationReport good = VerifyTable(table, policy);
  S3BS_CHECK(good.valid);
  S3BS_CHECK(!good.Has(IssueCode::DigestMismatch));

  // Tamper a data byte inside the MEM_WRITE operand (non-security field).
  std::vector<std::uint8_t> tampered = table;
  const std::size_t memRecordOffset = builder.GetLayout().record_offsets[1];
  tampered[memRecordOffset + 15] ^= 0xFF;
  VerificationReport bad = VerifyTable(tampered, policy);
  S3BS_CHECK(!bad.valid);
  S3BS_CHECK(bad.Has(IssueCode::DigestMismatch));
}
