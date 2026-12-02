#include "firmware_verifier/firmware_verifier.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace fwverify;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void reportCheckFailure(const char* expression, const char* file, int line) {
  ++g_failure_count;
  std::cerr << "[FAIL] " << file << ":" << line << " CHECK(" << expression
            << ")\n";
}

#define EXPECT_TRUE(expression)                                              \
  do {                                                                        \
    ++g_check_count;                                                          \
    if (!(expression)) {                                                      \
      reportCheckFailure(#expression, __FILE__, __LINE__);                   \
    }                                                                         \
  } while (0)

#define EXPECT_FALSE(expression)                                             \
  do {                                                                        \
    ++g_check_count;                                                          \
    if ((expression)) {                                                       \
      reportCheckFailure(#expression, __FILE__, __LINE__);                   \
    }                                                                         \
  } while (0)

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected,
                const char* actual_expression,
                const char* expected_expression, const char* file, int line) {
  ++g_check_count;
  if (!(actual == expected)) {
    ++g_failure_count;
    std::cerr << "[FAIL] " << file << ":" << line << " EXPECT_EQ("
              << actual_expression << ", " << expected_expression << ")\n";
  }
}

#define EXPECT_EQ(actual, expected)                                          \
  checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

std::string hexDigest(const Sha256Digest& digest) {
  static const char digits[] = "0123456789abcdef";
  std::string result;
  result.resize(digest.size() * 2);
  for (std::size_t i = 0; i < digest.size(); ++i) {
    result[i * 2] = digits[digest[i] >> 4];
    result[i * 2 + 1] = digits[digest[i] & 0x0F];
  }
  return result;
}

constexpr std::uint32_t SHA256_K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

struct Sha256Hasher {
  std::uint32_t state[8] = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U,
                            0xa54ff53aU, 0x510e527fU, 0x9b05688cU,
                            0x1f83d9abU, 0x5be0cd19U};
  std::uint64_t total_length = 0;
  std::uint8_t buffer[64] = {};
  std::size_t buffer_length = 0;

  static std::uint32_t rotateRight(std::uint32_t value,
                                  std::uint32_t bits) {
    return (value >> bits) | (value << (32U - bits));
  }

  void transform(const std::uint8_t* block) {
    std::uint32_t words[64] = {};
    for (std::uint32_t i = 0; i < 16; ++i) {
      words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                 (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                 (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                 static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (std::uint32_t i = 16; i < 64; ++i) {
      const std::uint32_t sigma0 =
          rotateRight(words[i - 15], 7) ^ rotateRight(words[i - 15], 18) ^
          (words[i - 15] >> 3);
      const std::uint32_t sigma1 =
          rotateRight(words[i - 2], 17) ^ rotateRight(words[i - 2], 19) ^
          (words[i - 2] >> 10);
      words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
    }

    std::uint32_t a = state[0];
    std::uint32_t b = state[1];
    std::uint32_t c = state[2];
    std::uint32_t d = state[3];
    std::uint32_t e = state[4];
    std::uint32_t f = state[5];
    std::uint32_t g = state[6];
    std::uint32_t h = state[7];

    for (std::uint32_t i = 0; i < 64; ++i) {
      const std::uint32_t big_sigma1 =
          rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
      const std::uint32_t choose = (e & f) ^ ((~e) & g);
      const std::uint32_t temporary1 =
          h + big_sigma1 + choose + SHA256_K[i] + words[i];
      const std::uint32_t big_sigma0 =
          rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
      const std::uint32_t majority =
          (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temporary2 = big_sigma0 + majority;

      h = g;
      g = f;
      f = e;
      e = d + temporary1;
      d = c;
      c = b;
      b = a;
      a = temporary1 + temporary2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
  }

  void update(const std::uint8_t* data, std::size_t length) {
    total_length += length;
    if (buffer_length != 0) {
      const std::size_t take =
          std::min(length, sizeof(buffer) - buffer_length);
      std::memcpy(buffer + buffer_length, data, take);
      buffer_length += take;
      data += take;
      length -= take;
      if (buffer_length == sizeof(buffer)) {
        transform(buffer);
        buffer_length = 0;
      }
    }
    while (length >= sizeof(buffer)) {
      transform(data);
      data += sizeof(buffer);
      length -= sizeof(buffer);
    }
    if (length != 0) {
      std::memcpy(buffer, data, length);
      buffer_length = length;
    }
  }

  Sha256Digest finalize() {
    const std::uint64_t bit_length = total_length * 8U;
    buffer[buffer_length++] = 0x80U;
    if (buffer_length > 56) {
      while (buffer_length < sizeof(buffer)) {
        buffer[buffer_length++] = 0;
      }
      transform(buffer);
      buffer_length = 0;
    }
    while (buffer_length < 56) {
      buffer[buffer_length++] = 0;
    }
    for (int i = 7; i >= 0; --i) {
      buffer[buffer_length++] =
          static_cast<std::uint8_t>(bit_length >> (8 * i));
    }
    transform(buffer);

    Sha256Digest digest{};
    for (std::uint32_t i = 0; i < 8; ++i) {
      digest[i * 4] = static_cast<std::uint8_t>(state[i] >> 24);
      digest[i * 4 + 1] = static_cast<std::uint8_t>(state[i] >> 16);
      digest[i * 4 + 2] = static_cast<std::uint8_t>(state[i] >> 8);
      digest[i * 4 + 3] = static_cast<std::uint8_t>(state[i]);
    }
    return digest;
  }
};

Sha256Digest sha256Bytes(const std::uint8_t* data, std::size_t length) {
  Sha256Hasher hasher;
  hasher.update(data, length);
  return hasher.finalize();
}

bool sha256Callback(const std::uint8_t* data, std::size_t length,
                     Sha256Digest& digest) {
  if (data == nullptr && length != 0) {
    return false;
  }
  digest = sha256Bytes(data, length);
  return true;
}

void putU32(std::vector<std::uint8_t>& image, std::size_t offset,
            std::uint32_t value) {
  image[offset] = static_cast<std::uint8_t>(value);
  image[offset + 1] = static_cast<std::uint8_t>(value >> 8);
  image[offset + 2] = static_cast<std::uint8_t>(value >> 16);
  image[offset + 3] = static_cast<std::uint8_t>(value >> 24);
}

void writeMagic(std::vector<std::uint8_t>& image, std::size_t offset,
                const std::array<char, 4>& magic) {
  std::memcpy(image.data() + offset, magic.data(), magic.size());
}

void writeFixedName(std::vector<std::uint8_t>& image, std::size_t offset,
                    std::size_t field_size, const std::string& name) {
  const std::size_t count = std::min(name.size(), field_size);
  std::memcpy(image.data() + offset, name.data(), count);
}

void sealChecksum(std::vector<std::uint8_t>& image,
                  std::size_t header_offset) {
  image[header_offset + 10] = 0;
  const std::uint8_t residue = arithmeticChecksumResidue(
      image.data() + header_offset, FPT_HEADER_SIZE);
  image[header_offset + 10] = static_cast<std::uint8_t>(0U - residue);
}

std::vector<std::uint8_t> makePattern(const std::string& seed,
                                      std::uint32_t length) {
  std::vector<std::uint8_t> payload(length);
  for (std::uint32_t i = 0; i < length; ++i) {
    payload[i] = static_cast<std::uint8_t>(
        (i * 37U + static_cast<unsigned char>(seed[0]) * 13U +
         seed.size() * 7U) &
        0xFFU);
  }
  return payload;
}

struct BuiltModule {
  std::string name;
  std::size_t cpd_entry_offset;
  std::size_t payload_offset;
  std::size_t record_offset;
  std::uint32_t length;
};

struct BuiltImage {
  std::vector<std::uint8_t> image;
  std::size_t fpt_offset = 0;
  std::size_t fpt_entries_offset = 0;
  std::size_t code_offset = 0;
  std::size_t cpd_offset = 0;
  std::size_t cpd_entries_offset = 0;
  std::size_t mn2_offset = 0;
  std::vector<BuiltModule> executable_modules;
  std::vector<std::size_t> record_offsets;
};

BuiltImage buildLegalImage(std::size_t fpt_offset = 0) {
  constexpr std::size_t IMAGE_SIZE = 0x3000;
  constexpr std::size_t CODE_BASE = 0x1000;

  BuiltImage built;
  built.image.assign(IMAGE_SIZE, 0);
  built.fpt_offset = fpt_offset;
  built.code_offset = CODE_BASE;
  built.cpd_offset = CODE_BASE;
  built.cpd_entries_offset = CODE_BASE + CPD_HEADER_SIZE;
  built.mn2_offset = CODE_BASE + 0x500;

  struct PartitionSpec {
    std::string name;
    std::uint32_t offset;
    std::uint32_t length;
    std::uint32_t type_flags;
  };
  const std::vector<PartitionSpec> partitions = {
      {"CODE", 0x1000, 0x1000, FPT_PARTITION_CODE},
      {"BOOT", 0x2000, 0x0800, FPT_FLAG_READ_ONLY | 0x02U},
      {"DATA", 0x2800, 0x0400, 0x03U},
  };

  writeMagic(built.image, fpt_offset, FPT_MAGIC);
  putU32(built.image, fpt_offset + 4,
         static_cast<std::uint32_t>(partitions.size()));
  built.image[fpt_offset + 8] = FPT_HEADER_VERSION;
  built.image[fpt_offset + 9] = static_cast<std::uint8_t>(FPT_HEADER_SIZE);
  built.image[fpt_offset + 10] = 0;
  built.fpt_entries_offset = fpt_offset + FPT_HEADER_SIZE;

  for (std::size_t i = 0; i < partitions.size(); ++i) {
    const PartitionSpec& partition = partitions[i];
    const std::size_t entry =
        built.fpt_entries_offset + i * FPT_ENTRY_SIZE;
    writeFixedName(built.image, entry, 4, partition.name);
    putU32(built.image, entry + 4, partition.offset);
    putU32(built.image, entry + 8, partition.length);
    putU32(built.image, entry + 12, partition.type_flags);
  }
  sealChecksum(built.image, fpt_offset);

  for (std::uint32_t i = 0; i < 0x0800; ++i) {
    built.image[0x2000 + i] =
        static_cast<std::uint8_t>(0xA0U + (i & 0x3FU));
  }
  for (std::uint32_t i = 0; i < 0x0400; ++i) {
    built.image[0x2800 + i] =
        static_cast<std::uint8_t>(0x5AU + (i & 0x1FU));
  }

  struct CpdSpec {
    std::string name;
    std::uint32_t relative_offset;
    std::uint32_t length;
    std::uint32_t compression_flags;
    CpdEntryRole role;
    std::vector<std::uint8_t> payload;
  };
  const std::vector<CpdSpec> cpd_entries = {
      {"KERNEL", 0x0200, 0x0080, 0x00, CpdEntryRole::Executable,
       makePattern("KERNEL", 0x80)},
      {"ROMP", 0x0300, 0x0040, 0x01, CpdEntryRole::Executable,
       makePattern("ROMP", 0x40)},
      {"BUP", 0x0400, 0x0060, 0x7F, CpdEntryRole::Executable,
       makePattern("BUP", 0x60)},
      {"$MN2", 0x0500,
       static_cast<std::uint32_t>(MN2_HEADER_SIZE +
                                  3 * MN2_HASH_RECORD_SIZE),
       0x00, CpdEntryRole::Manifest, {}},
  };

  writeMagic(built.image, built.cpd_offset, CPD_MAGIC);
  putU32(built.image, built.cpd_offset + 4,
         static_cast<std::uint32_t>(cpd_entries.size()));
  built.image[built.cpd_offset + 8] = CPD_HEADER_VERSION;
  built.image[built.cpd_offset + 9] =
      static_cast<std::uint8_t>(CPD_HEADER_SIZE);
  built.image[built.cpd_offset + 10] = 0;
  sealChecksum(built.image, built.cpd_offset);

  for (std::size_t i = 0; i < cpd_entries.size(); ++i) {
    const CpdSpec& spec = cpd_entries[i];
    const std::size_t entry =
        built.cpd_entries_offset + i * CPD_ENTRY_SIZE;
    writeFixedName(built.image, entry, MN2_RECORD_NAME_SIZE, spec.name);
    const std::uint32_t offset_flags =
        spec.relative_offset |
        (spec.compression_flags << CPD_COMPRESSION_FLAG_SHIFT);
    putU32(built.image, entry + 12, offset_flags);
    putU32(built.image, entry + 16, spec.length);
    putU32(built.image, entry + 20,
           static_cast<std::uint32_t>(spec.role));

    if (spec.role == CpdEntryRole::Executable) {
      const std::size_t payload_offset =
          CODE_BASE + spec.relative_offset;
      std::memcpy(built.image.data() + payload_offset,
                  spec.payload.data(), spec.payload.size());
      built.executable_modules.push_back(
          BuiltModule{spec.name, entry, payload_offset, 0, spec.length});
    }
  }

  writeMagic(built.image, built.mn2_offset, MN2_MAGIC);
  putU32(built.image, built.mn2_offset + 4, MN2_MANIFEST_VERSION);
  putU32(built.image, built.mn2_offset + 8, 3);
  putU32(built.image, built.mn2_offset + 12, MN2_HEADER_SIZE);
  putU32(built.image, built.mn2_offset + 16, MN2_HASH_RECORD_SIZE);
  putU32(built.image, built.mn2_offset + 20,
         3U * MN2_HASH_RECORD_SIZE);

  const std::size_t record_base = built.mn2_offset + MN2_HEADER_SIZE;
  for (std::size_t i = 0; i < built.executable_modules.size(); ++i) {
    BuiltModule& module = built.executable_modules[i];
    const CpdSpec& spec = cpd_entries[i];
    const std::size_t record_offset =
        record_base + i * MN2_HASH_RECORD_SIZE;
    module.record_offset = record_offset;
    built.record_offsets.push_back(record_offset);

    writeFixedName(built.image, record_offset, MN2_RECORD_NAME_SIZE,
                   module.name);
    putU32(built.image, record_offset + 12, MN2_HASH_RECORD_SIZE);
    const Sha256Digest digest =
        sha256Bytes(spec.payload.data(), spec.payload.size());
    std::memcpy(built.image.data() + record_offset + 16, digest.data(),
                digest.size());
  }

  return built;
}

void printIssues(const VerificationReport& report) {
  for (const std::string& message : report.issue_messages()) {
    std::cerr << "    issue: " << message << '\n';
  }
}

void testSha256KnownVectors() {
  const std::string abc = "abc";
  const Sha256Digest abc_digest =
      sha256Bytes(reinterpret_cast<const std::uint8_t*>(abc.data()),
                   abc.size());
  EXPECT_EQ(hexDigest(abc_digest),
            std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177"
                        "a9cb410ff61f20015ad"));

  const Sha256Digest empty_digest =
      sha256Bytes(nullptr, 0);
  EXPECT_EQ(hexDigest(empty_digest),
            std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934"
                        "ca495991b7852b855"));
}

void testLegalNestedImageAtOffsetZero() {
  BuiltImage built = buildLegalImage(0x00);
  int callback_calls = 0;
  Sha256Callback counting_callback =
      [&](const std::uint8_t* data, std::size_t size,
          Sha256Digest& digest) {
        ++callback_calls;
        return sha256Callback(data, size, digest);
      };

  VerificationReport report = verifyImage(built.image, counting_callback);
  if (!report.valid) {
    std::cerr << "Legal offset-0 image failed:\n";
    printIssues(report);
  }
  EXPECT_TRUE(report.valid);
  EXPECT_EQ(callback_calls, 3);
  EXPECT_EQ(report.fpt_offset, 0U);
  EXPECT_EQ(report.partitions.size(), 3U);
  EXPECT_EQ(report.code_partitions.size(), 1U);
  if (!report.valid || report.code_partitions.empty()) {
    return;
  }

  const CodePartitionReport& code = report.code_partitions[0];
  EXPECT_TRUE(code.cpd_present);
  EXPECT_EQ(code.cpd.entry_count, 4U);
  EXPECT_EQ(code.modules.size(), 4U);
  EXPECT_TRUE(code.manifest_present);
  EXPECT_EQ(code.manifest.record_count, 3U);
  EXPECT_EQ(code.manifest.records.size(), 3U);
  EXPECT_TRUE(code.manifest.structurally_valid);

  const CpdModuleInfo& kernel = code.modules[0];
  EXPECT_EQ(kernel.name, std::string("KERNEL"));
  EXPECT_EQ(kernel.relative_offset, 0x0200U);
  EXPECT_EQ(kernel.compression_flags, 0U);
  EXPECT_EQ(kernel.length, 0x0080U);
  EXPECT_EQ(kernel.absolute_offset, 0x1200ULL);
  EXPECT_TRUE(kernel.range_within_partition);

  const CpdModuleInfo& romp = code.modules[1];
  EXPECT_EQ(romp.compression_flags, 1U);
  EXPECT_EQ(romp.raw_offset_flags, (1U << 25) | 0x0300U);
  const CpdModuleInfo& bup = code.modules[2];
  EXPECT_EQ(bup.compression_flags, 0x7FU);
  EXPECT_EQ(bup.raw_offset_flags, (0x7FU << 25) | 0x0400U);

  EXPECT_EQ(report.issues.size(), 0U);
}

void testLegalNestedImageAtOffsetSixteen() {
  BuiltImage built = buildLegalImage(0x10);
  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.valid) {
    std::cerr << "Legal offset-0x10 image failed:\n";
    printIssues(report);
  }
  EXPECT_TRUE(report.valid);
  EXPECT_EQ(report.fpt_offset, 0x10U);
  EXPECT_EQ(report.partitions.size(), 3U);
  EXPECT_EQ(report.code_partitions.size(), 1U);
  EXPECT_TRUE(report.code_partitions[0].manifest.structurally_valid);
}

void testFptChecksumDeviationRejected() {
  BuiltImage built = buildLegalImage(0);
  built.image[built.fpt_offset + 10] ^= 0xFFU;

  VerificationReport report = verifyImage(built.image, sha256Callback);
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::FptChecksumMismatch));
  EXPECT_FALSE(report.has_issue(IssueCode::FptPartitionOverlap));
  EXPECT_EQ(report.issues.size(), 1U);
}

void testPartialPartitionOverlapRejected() {
  BuiltImage built = buildLegalImage(0);
  const std::size_t boot_entry =
      built.fpt_entries_offset + 1 * FPT_ENTRY_SIZE;

  putU32(built.image, boot_entry + 4, 0x1F80U);
  putU32(built.image, boot_entry + 8, 0x0100U);

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::FptPartitionOverlap)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::FptPartitionOverlap));
  EXPECT_FALSE(report.has_issue(IssueCode::FptChecksumMismatch));
}

void testCpd25BitOffsetOutOfBoundsRejected() {
  BuiltImage built = buildLegalImage(0);
  const std::size_t kernel_entry =
      built.executable_modules[0].cpd_entry_offset;
  const std::uint32_t bad_raw =
      (CPD_COMPRESSION_FLAG_MASK << CPD_COMPRESSION_FLAG_SHIFT) |
      0x001F0000U;
  putU32(built.image, kernel_entry + 12, bad_raw);

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::CpdModuleOutOfPartition)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::CpdModuleOutOfPartition));
  EXPECT_FALSE(report.has_issue(IssueCode::CpdChecksumMismatch));
  EXPECT_TRUE(report.issue_messages().size() >= 1);
}

void testManifestHashMismatchRejected() {
  BuiltImage built = buildLegalImage(0);
  built.image[built.executable_modules[0].payload_offset] ^= 0x01U;

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::Mn2HashMismatch)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::Mn2HashMismatch));
  EXPECT_FALSE(report.has_issue(IssueCode::Mn2RecordLengthInvalid));
}

void testUnlistedOrphanExecutableRejected() {
  BuiltImage built = buildLegalImage(0);
  const std::size_t extra_entry =
      built.cpd_entries_offset + 4 * CPD_ENTRY_SIZE;
  writeFixedName(built.image, extra_entry, MN2_RECORD_NAME_SIZE, "EVIL");
  putU32(built.image, extra_entry + 12, 0x0700U);
  putU32(built.image, extra_entry + 16, 32U);
  putU32(built.image, extra_entry + 20,
         static_cast<std::uint32_t>(CpdEntryRole::Executable));

  const std::size_t evil_payload = 0x1000 + 0x0700;
  for (std::size_t i = 0; i < 32; ++i) {
    built.image[evil_payload + i] = static_cast<std::uint8_t>(i + 0x40);
  }

  putU32(built.image, built.cpd_offset + 4, 5U);
  sealChecksum(built.image, built.cpd_offset);

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::Mn2UnlistedExecutable)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::Mn2UnlistedExecutable));
}

void testDuplicateCpdModuleNameRejected() {
  BuiltImage built = buildLegalImage(0);
  const std::size_t romp_entry =
      built.executable_modules[1].cpd_entry_offset;
  writeFixedName(built.image, romp_entry, MN2_RECORD_NAME_SIZE, "KERNEL");

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::CpdDuplicateModuleName)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::CpdDuplicateModuleName));
}

void testDuplicateMn2RecordNameRejected() {
  BuiltImage built = buildLegalImage(0);
  const std::size_t second_record = built.record_offsets[1];
  writeFixedName(built.image, second_record, MN2_RECORD_NAME_SIZE, "KERNEL");

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::Mn2DuplicateName)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::Mn2DuplicateName));
}

void testMetadataRecordLengthTamperingRejected() {
  BuiltImage built = buildLegalImage(0);
  const std::size_t second_record = built.record_offsets[1];
  putU32(built.image, second_record + 12, MN2_HASH_RECORD_SIZE + 16);

  VerificationReport report = verifyImage(built.image, sha256Callback);
  if (!report.has_issue(IssueCode::Mn2RecordLengthInvalid)) {
    printIssues(report);
  }
  EXPECT_FALSE(report.valid);
  EXPECT_TRUE(report.has_issue(IssueCode::Mn2RecordLengthInvalid));
  EXPECT_FALSE(report.has_issue(IssueCode::Mn2HashMismatch));
}

void testFptRangeWrapAndImageOverflowRejected() {
  BuiltImage wrapped = buildLegalImage(0);
  const std::size_t data_entry =
      wrapped.fpt_entries_offset + 2 * FPT_ENTRY_SIZE;
  putU32(wrapped.image, data_entry + 4, 0xFFFFFFF0U);
  putU32(wrapped.image, data_entry + 8, 0x00000020U);
  VerificationReport wrap_report =
      verifyImage(wrapped.image, sha256Callback);
  EXPECT_FALSE(wrap_report.valid);
  EXPECT_TRUE(wrap_report.has_issue(IssueCode::FptRangeWrap));

  BuiltImage overflow = buildLegalImage(0);
  const std::size_t boot_entry =
      overflow.fpt_entries_offset + 1 * FPT_ENTRY_SIZE;
  putU32(overflow.image, boot_entry + 4, 0x2F00U);
  putU32(overflow.image, boot_entry + 8, 0x0200U);
  VerificationReport overflow_report =
      verifyImage(overflow.image, sha256Callback);
  EXPECT_FALSE(overflow_report.valid);
  EXPECT_TRUE(overflow_report.has_issue(IssueCode::FptRangeOutOfImage));
}

void testMissingAndFailingShaCallbackRejected() {
  BuiltImage built = buildLegalImage(0);
  VerificationReport missing_callback = verifyImage(built.image);
  EXPECT_FALSE(missing_callback.valid);
  EXPECT_TRUE(
      missing_callback.has_issue(IssueCode::Sha256CallbackMissing));

  Sha256Callback failing_callback =
      [](const std::uint8_t*, std::size_t, Sha256Digest&) {
        return false;
      };
  VerificationReport failed_callback =
      verifyImage(built.image, failing_callback);
  EXPECT_FALSE(failed_callback.valid);
  EXPECT_TRUE(
      failed_callback.has_issue(IssueCode::Sha256CallbackFailed));
}

}  // namespace

int main() {
  struct TestCase {
    const char* name;
    void (*function)();
  };
  const TestCase test_cases[] = {
      {"sha256_known_vectors", testSha256KnownVectors},
      {"legal_nested_image_at_offset_zero",
       testLegalNestedImageAtOffsetZero},
      {"legal_nested_image_at_offset_sixteen",
       testLegalNestedImageAtOffsetSixteen},
      {"fpt_checksum_deviation_rejected",
       testFptChecksumDeviationRejected},
      {"partition_partial_overlap_rejected",
       testPartialPartitionOverlapRejected},
      {"cpd_25bit_offset_out_of_bounds_rejected",
       testCpd25BitOffsetOutOfBoundsRejected},
      {"manifest_hash_mismatch_rejected",
       testManifestHashMismatchRejected},
      {"unlisted_orphan_executable_rejected",
       testUnlistedOrphanExecutableRejected},
      {"duplicate_cpd_module_name_rejected",
       testDuplicateCpdModuleNameRejected},
      {"duplicate_mn2_record_name_rejected",
       testDuplicateMn2RecordNameRejected},
      {"metadata_record_length_tampering_rejected",
       testMetadataRecordLengthTamperingRejected},
      {"fpt_range_wrap_and_image_overflow_rejected",
       testFptRangeWrapAndImageOverflowRejected},
      {"missing_and_failing_sha_callback_rejected",
       testMissingAndFailingShaCallbackRejected},
  };

  for (const TestCase& test_case : test_cases) {
    std::cout << "[ RUN  ] " << test_case.name << '\n';
    test_case.function();
    std::cout << "[ DONE ] " << test_case.name << '\n';
  }

  std::cout << "firmware_verifier tests: " << g_check_count
            << " checks, " << g_failure_count << " failures\n";
  return g_failure_count == 0 ? 0 : 1;
}
