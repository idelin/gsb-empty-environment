#include "apk_signature_verifier.h"

#include "sha256.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

int g_failures = 0;

#define CHECK(condition)                                                     \
  do {                                                                       \
    if (!(condition)) {                                                      \
      std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: "         \
                << #condition << "\n";                                       \
      ++g_failures;                                                          \
    }                                                                        \
  } while (false)

void PutU16(Bytes& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value));
  out.push_back(static_cast<std::uint8_t>(value >> 8U));
}

void PutU32(Bytes& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value));
  out.push_back(static_cast<std::uint8_t>(value >> 8U));
  out.push_back(static_cast<std::uint8_t>(value >> 16U));
  out.push_back(static_cast<std::uint8_t>(value >> 24U));
}

void PutU64(Bytes& out, std::uint64_t value) {
  for (std::size_t i = 0; i < 8; ++i) {
    out.push_back(static_cast<std::uint8_t>(value >> (i * 8U)));
  }
}

void Append(Bytes& out, const Bytes& bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void AppendString(Bytes& out, const std::string& text) {
  out.insert(out.end(), text.begin(), text.end());
}

std::uint16_t ReadU16(const Bytes& bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(bytes[offset]) |
      static_cast<std::uint16_t>(
          static_cast<std::uint16_t>(bytes[offset + 1]) << 8U));
}

std::uint32_t ReadU32(const Bytes& bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
}

std::uint64_t ReadU64(const Bytes& bytes, std::size_t offset) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(bytes[offset + i]) << (i * 8U);
  }
  return value;
}

void SetU32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
  for (std::size_t i = 0; i < 4; ++i) {
    bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8U));
  }
}

void SetU64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
  for (std::size_t i = 0; i < 8; ++i) {
    bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8U));
  }
}

Bytes LengthPrefixed(const Bytes& value) {
  Bytes out;
  PutU32(out, static_cast<std::uint32_t>(value.size()));
  Append(out, value);
  return out;
}

std::array<std::uint8_t, 32> ChunkDigest(const std::uint8_t* data,
                                         std::size_t size) {
  apkguard::detail::Sha256 sha;
  const std::uint8_t prefix = 0xa5U;
  sha.Update(&prefix, 1);
  const std::array<std::uint8_t, 4> length = {
      static_cast<std::uint8_t>(size),
      static_cast<std::uint8_t>(size >> 8U),
      static_cast<std::uint8_t>(size >> 16U),
      static_cast<std::uint8_t>(size >> 24U)};
  sha.Update(length.data(), length.size());
  sha.Update(data, size);
  return sha.Finish();
}

void HashSection(const std::uint8_t* data, std::size_t size,
                 apkguard::detail::Sha256& top) {
  constexpr std::size_t kChunkSize = 1048576U;
  std::size_t offset = 0;
  while (offset < size) {
    const std::size_t chunk_size = std::min(kChunkSize, size - offset);
    const std::array<std::uint8_t, 32> digest =
        ChunkDigest(data + offset, chunk_size);
    top.Update(digest.data(), digest.size());
    offset += chunk_size;
  }
}

std::array<std::uint8_t, 32> ComputeApkContentDigest(
    const Bytes& local_entries, const Bytes& central_directory,
    Bytes section4) {
  constexpr std::size_t kChunkSize = 1048576U;
  const std::size_t total_chunks =
      (local_entries.size() / kChunkSize +
       (local_entries.size() % kChunkSize == 0 ? 0U : 1U)) +
      (central_directory.size() / kChunkSize +
       (central_directory.size() % kChunkSize == 0 ? 0U : 1U)) +
      (section4.size() / kChunkSize +
       (section4.size() % kChunkSize == 0 ? 0U : 1U));

  apkguard::detail::Sha256 top;
  const std::uint8_t prefix = 0x5aU;
  top.Update(&prefix, 1);
  const std::array<std::uint8_t, 4> count = {
      static_cast<std::uint8_t>(total_chunks),
      static_cast<std::uint8_t>(total_chunks >> 8U),
      static_cast<std::uint8_t>(total_chunks >> 16U),
      static_cast<std::uint8_t>(total_chunks >> 24U)};
  top.Update(count.data(), count.size());
  HashSection(local_entries.data(), local_entries.size(), top);
  HashSection(central_directory.data(), central_directory.size(), top);
  HashSection(section4.data(), section4.size(), top);
  return top.Finish();
}

Bytes BuildDigestSequence(const std::array<std::uint8_t, 32>& digest) {
  Bytes digest_record;
  PutU32(digest_record, 0x0103U);
  const Bytes digest_bytes(digest.begin(), digest.end());
  Append(digest_record, LengthPrefixed(digest_bytes));

  Bytes sequence;
  Append(sequence, LengthPrefixed(digest_record));
  return sequence;
}

Bytes BuildCertificatesSequence() {
  const Bytes certificate = {0x30U, 0x03U, 0x02U, 0x01U, 0x01U};
  Bytes sequence;
  Append(sequence, LengthPrefixed(certificate));
  return sequence;
}

Bytes BuildAdditionalAttributes(bool include_stripping_marker) {
  Bytes sequence;
  if (include_stripping_marker) {
    Bytes attribute;
    PutU32(attribute, 0x3ba06f8cU);
    PutU32(attribute, 3U);
    Append(sequence, LengthPrefixed(attribute));
  }
  return sequence;
}

Bytes BuildSignaturesSequence() {
  const Bytes signature = {0x01U, 0x02U, 0x03U, 0x04U, 0x05U};
  Bytes record;
  PutU32(record, 0x0103U);
  Append(record, LengthPrefixed(signature));

  Bytes sequence;
  Append(sequence, LengthPrefixed(record));
  return sequence;
}

Bytes BuildV2SignedData(const std::array<std::uint8_t, 32>& digest,
                        bool include_stripping_marker) {
  Bytes signed_data;
  Append(signed_data, LengthPrefixed(BuildDigestSequence(digest)));
  Append(signed_data, LengthPrefixed(BuildCertificatesSequence()));
  Append(signed_data,
         LengthPrefixed(BuildAdditionalAttributes(include_stripping_marker)));
  return signed_data;
}

Bytes BuildV3SignedData(const std::array<std::uint8_t, 32>& digest,
                        bool include_stripping_marker) {
  Bytes signed_data;
  Append(signed_data, LengthPrefixed(BuildDigestSequence(digest)));
  Append(signed_data, LengthPrefixed(BuildCertificatesSequence()));
  PutU32(signed_data, 24U);
  PutU32(signed_data, 10000U);
  Append(signed_data,
         LengthPrefixed(BuildAdditionalAttributes(include_stripping_marker)));
  return signed_data;
}

Bytes BuildPublicKey() {
  return Bytes{0x30U, 0x03U, 0x02U, 0x01U, 0x03U};
}

Bytes BuildV2Signer(const std::array<std::uint8_t, 32>& digest,
                    bool include_stripping_marker) {
  const Bytes signed_data =
      BuildV2SignedData(digest, include_stripping_marker);
  const Bytes signatures = BuildSignaturesSequence();
  const Bytes public_key = BuildPublicKey();

  Bytes signer;
  Append(signer, LengthPrefixed(signed_data));
  Append(signer, LengthPrefixed(signatures));
  Append(signer, LengthPrefixed(public_key));
  return signer;
}

Bytes BuildV3Signer(const std::array<std::uint8_t, 32>& digest,
                    bool include_stripping_marker) {
  const Bytes signed_data =
      BuildV3SignedData(digest, include_stripping_marker);
  const Bytes signatures = BuildSignaturesSequence();
  const Bytes public_key = BuildPublicKey();

  Bytes signer;
  Append(signer, LengthPrefixed(signed_data));
  PutU32(signer, 24U);
  PutU32(signer, 10000U);
  Append(signer, LengthPrefixed(signatures));
  Append(signer, LengthPrefixed(public_key));
  return signer;
}

Bytes BuildSchemeBlock(const std::array<std::uint8_t, 32>& digest,
                       bool is_v3, bool include_stripping_marker) {
  const Bytes signer =
      is_v3 ? BuildV3Signer(digest, include_stripping_marker)
            : BuildV2Signer(digest, include_stripping_marker);
  Bytes signers;
  Append(signers, LengthPrefixed(signer));
  return LengthPrefixed(signers);
}

struct BuildOptions {
  std::size_t payload_size = 96;
  bool use_data_descriptors = false;
  bool include_v2 = true;
  bool include_v3 = true;
  bool v2_stripping_marker = true;
  bool duplicate_v2 = false;
  bool duplicate_v3 = false;
  bool corrupt_leading_size = false;
  bool corrupt_digest = false;
};

void AddSigningPair(Bytes& pairs, std::uint32_t id, const Bytes& value) {
  PutU64(pairs, static_cast<std::uint64_t>(value.size()) + 4U);
  PutU32(pairs, id);
  Append(pairs, value);
}

Bytes BuildSigningBlock(const std::array<std::uint8_t, 32>& digest,
                        const BuildOptions& options) {
  Bytes pairs;
  if (options.include_v2) {
    const Bytes v2 =
        BuildSchemeBlock(digest, false, options.v2_stripping_marker);
    AddSigningPair(pairs, 0x7109871aU, v2);
    if (options.duplicate_v2) {
      AddSigningPair(pairs, 0x7109871aU, v2);
    }
  }
  if (options.include_v3) {
    const Bytes v3 = BuildSchemeBlock(digest, true, false);
    AddSigningPair(pairs, 0xf05368c0U, v3);
    if (options.duplicate_v3) {
      AddSigningPair(pairs, 0xf05368c0U, v3);
    }
  }

  const std::uint64_t block_size =
      static_cast<std::uint64_t>(pairs.size()) + 24U;
  Bytes block;
  PutU64(block, block_size);
  Append(block, pairs);
  PutU64(block, block_size);
  AppendString(block, "APK Sig Block 42");
  return block;
}

struct LocalEntry {
  std::string name;
  Bytes data;
  std::uint32_t offset = 0;
};

Bytes BuildLocalEntries(std::vector<LocalEntry>& entries,
                        bool use_data_descriptors) {
  Bytes local;
  for (LocalEntry& entry : entries) {
    entry.offset = static_cast<std::uint32_t>(local.size());
    PutU32(local, 0x04034b50U);
    PutU16(local, 20U);
    PutU16(local, use_data_descriptors ? 8U : 0U);
    PutU16(local, 0U);
    PutU16(local, 0U);
    PutU16(local, 0U);
    PutU32(local, 0U);
    PutU32(local, use_data_descriptors
                      ? 0U
                      : static_cast<std::uint32_t>(entry.data.size()));
    PutU32(local, use_data_descriptors
                      ? 0U
                      : static_cast<std::uint32_t>(entry.data.size()));
    PutU16(local, static_cast<std::uint16_t>(entry.name.size()));
    PutU16(local, 0U);
    AppendString(local, entry.name);
    Append(local, entry.data);
    if (use_data_descriptors) {
      PutU32(local, 0x08074b50U);
      PutU32(local, 0U);
      PutU32(local, static_cast<std::uint32_t>(entry.data.size()));
      PutU32(local, static_cast<std::uint32_t>(entry.data.size()));
    }
  }
  return local;
}

Bytes BuildCentralDirectory(const std::vector<LocalEntry>& entries,
                            bool use_data_descriptors) {
  Bytes cd;
  for (const LocalEntry& entry : entries) {
    PutU32(cd, 0x02014b50U);
    PutU16(cd, 20U);
    PutU16(cd, 20U);
    PutU16(cd, use_data_descriptors ? 8U : 0U);
    PutU16(cd, 0U);
    PutU16(cd, 0U);
    PutU16(cd, 0U);
    PutU32(cd, 0U);
    PutU32(cd, static_cast<std::uint32_t>(entry.data.size()));
    PutU32(cd, static_cast<std::uint32_t>(entry.data.size()));
    PutU16(cd, static_cast<std::uint16_t>(entry.name.size()));
    PutU16(cd, 0U);
    PutU16(cd, 0U);
    PutU16(cd, 0U);
    PutU16(cd, 0U);
    PutU32(cd, 0U);
    PutU32(cd, entry.offset);
    AppendString(cd, entry.name);
  }
  return cd;
}

Bytes BuildEocd(std::uint16_t entry_count, std::uint32_t cd_size,
                std::uint32_t cd_offset) {
  Bytes eocd;
  PutU32(eocd, 0x06054b50U);
  PutU16(eocd, 0U);
  PutU16(eocd, 0U);
  PutU16(eocd, entry_count);
  PutU16(eocd, entry_count);
  PutU32(eocd, cd_size);
  PutU32(eocd, cd_offset);
  PutU16(eocd, 0U);
  return eocd;
}

Bytes BuildApk(const BuildOptions& options) {
  std::vector<LocalEntry> entries;
  entries.push_back(
      LocalEntry{"classes.dex", Bytes(options.payload_size, 0x41U), 0U});
  entries.push_back(
      LocalEntry{"resources.arsc", Bytes{0x10U, 0x20U, 0x30U, 0x40U}, 0U});

  const Bytes local =
      BuildLocalEntries(entries, options.use_data_descriptors);
  const std::array<std::uint8_t, 32> zero_digest{};
  const Bytes placeholder_block = BuildSigningBlock(zero_digest, options);
  const std::uint32_t signing_block_offset =
      static_cast<std::uint32_t>(local.size());
  const std::uint32_t cd_offset = static_cast<std::uint32_t>(
      local.size() + placeholder_block.size());
  const Bytes cd =
      BuildCentralDirectory(entries, options.use_data_descriptors);
  const Bytes eocd =
      BuildEocd(static_cast<std::uint16_t>(entries.size()),
                static_cast<std::uint32_t>(cd.size()), cd_offset);

  Bytes eocd_for_digest = eocd;
  SetU32(eocd_for_digest, 16U, signing_block_offset);
  std::array<std::uint8_t, 32> digest =
      ComputeApkContentDigest(local, cd, eocd_for_digest);
  if (options.corrupt_digest) {
    digest[0] = static_cast<std::uint8_t>(digest[0] ^ 0x01U);
  }

  const Bytes signing_block = BuildSigningBlock(digest, options);
  Bytes apk;
  Append(apk, local);
  Append(apk, signing_block);
  Append(apk, cd);
  Append(apk, eocd);

  if (options.corrupt_leading_size) {
    SetU64(apk, static_cast<std::size_t>(signing_block_offset),
           ReadU64(apk, static_cast<std::size_t>(signing_block_offset)) + 1U);
  }
  return apk;
}

std::size_t FindEocdOffset(const Bytes& apk) {
  for (std::size_t offset = apk.size() - 22U;; --offset) {
    if (ReadU32(apk, offset) == 0x06054b50U) {
      return offset;
    }
    if (offset == 0) {
      return apk.size();
    }
  }
}

Bytes AddJanusPrefix(const Bytes& apk, const std::string& prefix) {
  const std::size_t eocd_offset = FindEocdOffset(apk);
  const std::uint32_t old_cd_offset = ReadU32(apk, eocd_offset + 16U);
  const std::uint32_t shift = static_cast<std::uint32_t>(prefix.size());
  Bytes modified = apk;
  std::size_t cursor = old_cd_offset;
  while (cursor < eocd_offset) {
    CHECK(ReadU32(modified, cursor) == 0x02014b50U);
    const std::uint16_t name_length = ReadU16(modified, cursor + 28U);
    const std::uint16_t extra_length = ReadU16(modified, cursor + 30U);
    const std::uint16_t comment_length = ReadU16(modified, cursor + 32U);
    SetU32(modified, cursor + 42U, ReadU32(modified, cursor + 42U) + shift);
    cursor += 46U + static_cast<std::size_t>(name_length) +
              static_cast<std::size_t>(extra_length) +
              static_cast<std::size_t>(comment_length);
  }
  CHECK(cursor == eocd_offset);
  SetU32(modified, eocd_offset + 16U, old_cd_offset + shift);

  Bytes prefixed(prefix.begin(), prefix.end());
  Append(prefixed, modified);
  return prefixed;
}

void ExpectError(const std::string& name, const Bytes& apk,
                 apkguard::VerificationError expected) {
  const apkguard::VerificationResult result =
      apkguard::VerifyApkSignatureV2V3(apk);
  if (result.error != expected) {
    std::cerr << name << ": expected "
              << apkguard::VerificationErrorName(expected) << ", got "
              << apkguard::VerificationErrorName(result.error) << " ("
              << result.message << ")\n";
    ++g_failures;
  }
}

void TestSha256Vectors() {
  const std::string abc = "abc";
  const std::array<std::uint8_t, 32> abc_digest =
      apkguard::detail::Sha256Digest(
          reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size());
  const std::array<std::uint8_t, 32> expected_abc = {
      0xbaU, 0x78U, 0x16U, 0xbfU, 0x8fU, 0x01U, 0xcfU, 0xeaU,
      0x41U, 0x41U, 0x40U, 0xdeU, 0x5dU, 0xaeU, 0x22U, 0x23U,
      0xb0U, 0x03U, 0x61U, 0xa3U, 0x96U, 0x17U, 0x7aU, 0x9cU,
      0xb4U, 0x10U, 0xffU, 0x61U, 0xf2U, 0x00U, 0x15U, 0xadU};
  CHECK(abc_digest == expected_abc);

  const std::array<std::uint8_t, 32> empty_digest =
      apkguard::detail::Sha256Digest(nullptr, 0);
  const std::array<std::uint8_t, 32> expected_empty = {
      0xe3U, 0xb0U, 0xc4U, 0x42U, 0x98U, 0xfcU, 0x1cU, 0x14U,
      0x9aU, 0xfbU, 0xf4U, 0xc8U, 0x99U, 0x6fU, 0xb9U, 0x24U,
      0x27U, 0xaeU, 0x41U, 0xe4U, 0x64U, 0x9bU, 0x93U, 0x4cU,
      0xa4U, 0x95U, 0x99U, 0x1bU, 0x78U, 0x52U, 0xb8U, 0x55U};
  CHECK(empty_digest == expected_empty);

  const Bytes million_a(1000000U, static_cast<std::uint8_t>('a'));
  const std::array<std::uint8_t, 32> million_digest =
      apkguard::detail::Sha256Digest(million_a.data(), million_a.size());
  const std::array<std::uint8_t, 32> expected_million = {
      0xcdU, 0xc7U, 0x6eU, 0x5cU, 0x99U, 0x14U, 0xfbU, 0x92U,
      0x81U, 0xa1U, 0xc7U, 0xe2U, 0x84U, 0xd7U, 0x3eU, 0x67U,
      0xf1U, 0x80U, 0x9aU, 0x48U, 0xa4U, 0x97U, 0x20U, 0x0eU,
      0x04U, 0x6dU, 0x39U, 0xccU, 0xc7U, 0x11U, 0x2cU, 0xd0U};
  CHECK(million_digest == expected_million);
}

void TestValidV2V3() {
  const Bytes apk = BuildApk(BuildOptions{});
  const apkguard::VerificationResult result =
      apkguard::VerifyApkSignatureV2V3(apk);
  CHECK(result.ok());
  CHECK(result.has_v2_signature);
  CHECK(result.has_v3_signature);
  CHECK(result.signer_count == 2U);
  CHECK(result.signing_block_offset < result.central_directory_offset);
  CHECK(result.central_directory_offset < result.eocd_offset);
  const std::array<std::uint8_t, 32> zero_digest{};
  CHECK(result.content_digest != zero_digest);
}

void TestValidV3Only() {
  BuildOptions options;
  options.include_v2 = false;
  const Bytes apk = BuildApk(options);
  const apkguard::VerificationResult result =
      apkguard::VerifyApkSignatureV2V3(apk);
  CHECK(result.ok());
  CHECK(!result.has_v2_signature);
  CHECK(result.has_v3_signature);
  CHECK(result.signer_count == 1U);
}

void TestValidDataDescriptors() {
  BuildOptions options;
  options.use_data_descriptors = true;
  const Bytes apk = BuildApk(options);
  const apkguard::VerificationResult result =
      apkguard::VerifyApkSignatureV2V3(apk);
  CHECK(result.ok());
}

void TestLargeChunkBoundary() {
  BuildOptions options;
  options.payload_size = 1048576U + 4096U;
  const Bytes valid_apk = BuildApk(options);
  const apkguard::VerificationResult valid_result =
      apkguard::VerifyApkSignatureV2V3(valid_apk);
  CHECK(valid_result.ok());

  Bytes tampered = valid_apk;
  tampered[1048576U] = static_cast<std::uint8_t>(tampered[1048576U] ^ 0xffU);
  ExpectError("single-byte chunk mismatch", tampered,
              apkguard::VerificationError::kDigestMismatch);
}

void TestJanusPrefix() {
  const Bytes apk = BuildApk(BuildOptions{});
  const std::string dex_prefix("dex\n035\0", 8);
  const Bytes janus_apk = AddJanusPrefix(apk, dex_prefix);
  ExpectError("Janus DEX prefix", janus_apk,
              apkguard::VerificationError::kJanusHeaderDetected);
}

void TestEocdTrailingData() {
  Bytes apk = BuildApk(BuildOptions{});
  apk.push_back(0x7fU);
  ExpectError("EOCD trailing data", apk,
              apkguard::VerificationError::kEocdTrailingData);
}

void TestDuplicateEocd() {
  const Bytes apk = BuildApk(BuildOptions{});
  const std::size_t eocd_offset = FindEocdOffset(apk);
  Bytes duplicated = apk;
  const std::uint8_t* eocd_begin = apk.data() + eocd_offset;
  duplicated.insert(
      duplicated.begin() + static_cast<std::ptrdiff_t>(eocd_offset),
      eocd_begin, apk.data() + apk.size());
  ExpectError("duplicate EOCD", duplicated,
              apkguard::VerificationError::kEocdAmbiguous);
}

void TestSigningBlockSizeMismatch() {
  BuildOptions options;
  options.corrupt_leading_size = true;
  const Bytes apk = BuildApk(options);
  ExpectError("signing block size mismatch", apk,
              apkguard::VerificationError::kSigningBlockSizeMismatch);
}

void TestDuplicateV2Block() {
  BuildOptions options;
  options.duplicate_v2 = true;
  const Bytes apk = BuildApk(options);
  ExpectError("duplicate v2 ID", apk,
              apkguard::VerificationError::kDuplicateSignatureBlockId);
}

void TestDuplicateV3Block() {
  BuildOptions options;
  options.duplicate_v3 = true;
  const Bytes apk = BuildApk(options);
  ExpectError("duplicate v3 ID", apk,
              apkguard::VerificationError::kDuplicateSignatureBlockId);
}

void TestMissingV3StrippingAttribute() {
  BuildOptions options;
  options.v2_stripping_marker = false;
  const Bytes apk = BuildApk(options);
  ExpectError("missing v3 anti-stripping attribute", apk,
              apkguard::VerificationError::kV3StrippingAttributeMissing);
}

void TestV3SignatureStripped() {
  BuildOptions options;
  options.include_v3 = false;
  const Bytes apk = BuildApk(options);
  ExpectError("v3 signature stripped", apk,
              apkguard::VerificationError::kV3SignatureStripped);
}

void TestBadDeclaredDigest() {
  BuildOptions options;
  options.corrupt_digest = true;
  const Bytes apk = BuildApk(options);
  ExpectError("declared digest mismatch", apk,
              apkguard::VerificationError::kDigestMismatch);
}

void TestCentralDirectoryOffsetSpoof() {
  Bytes apk = BuildApk(BuildOptions{});
  const std::size_t eocd_offset = FindEocdOffset(apk);
  SetU32(apk, eocd_offset + 16U, ReadU32(apk, eocd_offset + 16U) + 1U);
  ExpectError("central directory offset spoof", apk,
              apkguard::VerificationError::kInvalidEocd);
}

void TestZip64Forgery() {
  Bytes apk = BuildApk(BuildOptions{});
  const std::size_t eocd_offset = FindEocdOffset(apk);
  SetU32(apk, eocd_offset + 16U, 0xffffffffU);
  ExpectError("ZIP64 forged EOCD", apk,
              apkguard::VerificationError::kZip64NotAllowed);
}

void TestSigningPairLengthOverflow() {
  Bytes apk = BuildApk(BuildOptions{});
  const apkguard::VerificationResult result =
      apkguard::VerifyApkSignatureV2V3(apk);
  CHECK(result.ok());
  SetU64(apk, static_cast<std::size_t>(result.signing_block_offset) + 8U,
         0xffffffffffffffffULL);
  ExpectError("signing block pair length overflow", apk,
              apkguard::VerificationError::kMalformedSigningBlock);
}

void TestLocalHeaderOffsetSpoof() {
  Bytes apk = BuildApk(BuildOptions{});
  const std::size_t eocd_offset = FindEocdOffset(apk);
  const std::uint32_t cd_offset = ReadU32(apk, eocd_offset + 16U);
  SetU32(apk, static_cast<std::size_t>(cd_offset) + 42U, 1U);
  ExpectError("local header offset spoof", apk,
              apkguard::VerificationError::kJanusHeaderDetected);
}

void TestMutationSmoke() {
  const Bytes baseline = BuildApk(BuildOptions{});
  std::uint64_t state = 0x9e3779b97f4a7c15ULL;
  for (std::size_t iteration = 0; iteration < 1000U; ++iteration) {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    const std::size_t index =
        static_cast<std::size_t>(state % baseline.size());
    Bytes mutated = baseline;
    mutated[index] = static_cast<std::uint8_t>(
        mutated[index] ^ static_cast<std::uint8_t>(state >> 32U));
    const apkguard::VerificationResult result =
        apkguard::VerifyApkSignatureV2V3(mutated);
    (void)result;
  }

  const std::size_t step = std::max<std::size_t>(1U, baseline.size() / 128U);
  for (std::size_t size = 0; size < baseline.size(); size += step) {
    const apkguard::VerificationResult result =
        apkguard::VerifyApkSignatureV2V3(baseline.data(), size);
    (void)result;
  }

  const apkguard::VerificationResult null_result =
      apkguard::VerifyApkSignatureV2V3(nullptr, 1U);
  CHECK(null_result.error == apkguard::VerificationError::kInvalidInput);
}

}  // namespace

int main() {
  TestSha256Vectors();
  TestValidV2V3();
  TestValidV3Only();
  TestValidDataDescriptors();
  TestLargeChunkBoundary();
  TestJanusPrefix();
  TestEocdTrailingData();
  TestDuplicateEocd();
  TestSigningBlockSizeMismatch();
  TestDuplicateV2Block();
  TestDuplicateV3Block();
  TestMissingV3StrippingAttribute();
  TestV3SignatureStripped();
  TestBadDeclaredDigest();
  TestCentralDirectoryOffsetSpoof();
  TestZip64Forgery();
  TestSigningPairLengthOverflow();
  TestLocalHeaderOffsetSpoof();
  TestMutationSmoke();

  if (g_failures != 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "all APK signature verifier tests passed\n";
  return 0;
}
