// SPDX-License-Identifier: MIT
//
// Implementation of the strict AVB 2.0 VBMeta audit library.
// Layout references: external/avb libavb/avb_vbmeta_image.h and
// libavb/avb_descriptor.h (big-endian, packed on-disk structures).

#include "avb_audit/avb_audit.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace avb_audit {

const char* ErrorCodeName(AuditError error) {
  switch (error) {
    case AuditError::Ok:
      return "Ok";
    case AuditError::NullData:
      return "NullData";
    case AuditError::ImageTooShort:
      return "ImageTooShort";
    case AuditError::BadMagic:
      return "BadMagic";
    case AuditError::UnsupportedVersion:
      return "UnsupportedVersion";
    case AuditError::BlockSizeNotAligned:
      return "BlockSizeNotAligned";
    case AuditError::BlockSizeOverflow:
      return "BlockSizeOverflow";
    case AuditError::BadAlgorithmType:
      return "BadAlgorithmType";
    case AuditError::BadFlags:
      return "BadFlags";
    case AuditError::HeaderFieldOutOfBounds:
      return "HeaderFieldOutOfBounds";
    case AuditError::AuthBlockInconsistent:
      return "AuthBlockInconsistent";
    case AuditError::DescriptorRegionOutOfBounds:
      return "DescriptorRegionOutOfBounds";
    case AuditError::DescriptorTruncated:
      return "DescriptorTruncated";
    case AuditError::UnknownDescriptorTag:
      return "UnknownDescriptorTag";
    case AuditError::MalformedDescriptor:
      return "MalformedDescriptor";
    case AuditError::DescriptorPaddingInvalid:
      return "DescriptorPaddingInvalid";
    case AuditError::HashDescriptorInvalid:
      return "HashDescriptorInvalid";
    case AuditError::HashtreeBounds:
      return "HashtreeBounds";
    case AuditError::ChainKeyMismatch:
      return "ChainKeyMismatch";
    case AuditError::ChainImageUnavailable:
      return "ChainImageUnavailable";
    case AuditError::ChainCycleDetected:
      return "ChainCycleDetected";
    case AuditError::ChainDepthExceeded:
      return "ChainDepthExceeded";
    case AuditError::RollbackLocationInvalid:
      return "RollbackLocationInvalid";
    case AuditError::DuplicateRollbackLocation:
      return "DuplicateRollbackLocation";
    case AuditError::RollbackIndexTooLow:
      return "RollbackIndexTooLow";
    case AuditError::LockedVerificationDisabled:
      return "LockedVerificationDisabled";
    case AuditError::LockedHashtreeDisabled:
      return "LockedHashtreeDisabled";
    case AuditError::SignatureVerifierMissing:
      return "SignatureVerifierMissing";
    case AuditError::SignatureVerificationFailed:
      return "SignatureVerificationFailed";
    case AuditError::RootKeyMismatch:
      return "RootKeyMismatch";
    case AuditError::CallbackError:
      return "CallbackError";
  }
  return "UnknownError";
}

namespace {

// Fixed on-disk offsets inside the 256-byte header.
constexpr size_t kOffMagic = 0;
constexpr size_t kOffMajor = 4;
constexpr size_t kOffMinor = 8;
constexpr size_t kOffAuthBlockSize = 12;
constexpr size_t kOffAuxBlockSize = 20;
constexpr size_t kOffAlgorithm = 28;
constexpr size_t kOffHashOffset = 32;
constexpr size_t kOffHashSize = 40;
constexpr size_t kOffSignatureOffset = 48;
constexpr size_t kOffSignatureSize = 56;
constexpr size_t kOffPublicKeyOffset = 64;
constexpr size_t kOffPublicKeySize = 72;
constexpr size_t kOffPkMetadataOffset = 80;
constexpr size_t kOffPkMetadataSize = 88;
constexpr size_t kOffDescriptorsOffset = 96;
constexpr size_t kOffDescriptorsSize = 104;
constexpr size_t kOffRollbackIndex = 112;
constexpr size_t kOffFlags = 120;
constexpr size_t kOffRollbackLocation = 124;
constexpr size_t kOffReleaseString = 128;
constexpr size_t kOffReserved = 176;

constexpr size_t kNameFieldSize = 32;
constexpr size_t kAlgFieldSize = 64;
constexpr size_t kReleaseStringFieldSize = 48;
constexpr size_t kReservedFieldSize = 80;

// Lock the on-disk AvbVBMetaImageHeader layout (all integers big-endian,
// packed) against the AVB 2.0 specification.
static_assert(kVbMetaHeaderSize == 256, "AVB header must be 256 bytes");
static_assert(kOffMagic == 0, "magic starts at offset 0");
static_assert(kOffMajor == 4 && kOffMinor == 8, "version fields");
static_assert(kOffAuthBlockSize == 12 && kOffAuxBlockSize == 20,
              "block size fields");
static_assert(kOffAlgorithm == 28, "algorithm_type offset");
static_assert(kOffHashOffset == 32 && kOffHashSize == 40, "hash fields");
static_assert(kOffSignatureOffset == 48 && kOffSignatureSize == 56,
              "signature fields");
static_assert(kOffPublicKeyOffset == 64 && kOffPublicKeySize == 72,
              "public key fields");
static_assert(kOffPkMetadataOffset == 80 && kOffPkMetadataSize == 88,
              "public key metadata fields");
static_assert(kOffDescriptorsOffset == 96 && kOffDescriptorsSize == 104,
              "descriptor fields");
static_assert(kOffRollbackIndex == 112, "rollback_index offset");
static_assert(kOffFlags == 120 && kOffRollbackLocation == 124,
              "flags/location offsets");
static_assert(kOffReleaseString == 128 && kReleaseStringFieldSize == 48,
              "release string offset/size");
static_assert(kOffReserved == 176 && kReservedFieldSize == 80,
              "reserved area ends at byte 256");

uint32_t BeLoad32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

uint64_t BeLoad64(const uint8_t* p) {
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i) {
    value = (value << 8) | p[i];
  }
  return value;
}

bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t* result) {
  if (a > std::numeric_limits<uint64_t>::max() - b) {
    return false;
  }
  *result = a + b;
  return true;
}

bool ToSize(uint64_t value, size_t* out) {
  if (value > std::numeric_limits<size_t>::max()) {
    return false;
  }
  *out = static_cast<size_t>(value);
  return true;
}

bool ConstantTimeEqual(const uint8_t* a, size_t a_size,
                       const uint8_t* b, size_t b_size) {
  if (a_size != b_size) {
    return false;
  }
  uint8_t diff = 0;
  for (size_t i = 0; i < a_size; ++i) {
    diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

bool ValidAlgorithm(AlgorithmType algorithm) {
  switch (algorithm) {
    case AlgorithmType::None:
    case AlgorithmType::Sha256Rsa2048:
    case AlgorithmType::Sha256Rsa4096:
    case AlgorithmType::Sha512Rsa2048:
    case AlgorithmType::Sha512Rsa4096:
      return true;
  }
  return false;
}

size_t ExpectedDigestSize(AlgorithmType algorithm) {
  switch (algorithm) {
    case AlgorithmType::Sha256Rsa2048:
    case AlgorithmType::Sha256Rsa4096:
      return 32;
    case AlgorithmType::Sha512Rsa2048:
    case AlgorithmType::Sha512Rsa4096:
      return 64;
    case AlgorithmType::None:
      return 0;
  }
  return 0;
}

bool IsPrintableAscii(const std::string& text) {
  for (char c : text) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (uc < 0x20 || uc > 0x7e) {
      return false;
    }
  }
  return true;
}

bool IsPartitionName(const std::string& name) {
  if (name.empty() || name.size() > kNameFieldSize) {
    return false;
  }
  for (char c : name) {
    const unsigned char uc = static_cast<unsigned char>(c);
    const bool ok = std::isalnum(uc) != 0 || c == '_' || c == '-' ||
                    c == '.' || c == '/';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool HashAlgDigestSize(const std::string& alg, size_t* digest_size) {
  if (alg == "sha1") {
    *digest_size = 20;
    return true;
  }
  if (alg == "sha256") {
    *digest_size = 32;
    return true;
  }
  if (alg == "sha512") {
    *digest_size = 64;
    return true;
  }
  return false;
}

// Bounded big-endian reader over one descriptor or fixed field block.
class BeReader {
 public:
  BeReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  bool ok() const { return ok_; }
  size_t position() const { return position_; }
  size_t remaining() const { return size_ - position_; }

  const uint8_t* Take(size_t length) {
    if (!ok_ || length > remaining()) {
      ok_ = false;
      return nullptr;
    }
    const uint8_t* result = data_ + position_;
    position_ += length;
    return result;
  }

  uint8_t ReadU8() {
    const uint8_t* p = Take(1);
    return p == nullptr ? 0 : *p;
  }

  uint32_t ReadU32() {
    const uint8_t* p = Take(4);
    return p == nullptr ? 0 : BeLoad32(p);
  }

  uint64_t ReadU64() {
    const uint8_t* p = Take(8);
    return p == nullptr ? 0 : BeLoad64(p);
  }

  ByteSpan ReadSpan(size_t length) {
    const uint8_t* p = Take(length);
    return p == nullptr ? ByteSpan{} : ByteSpan{p, length};
  }

  ByteSpan ReadLengthPrefixedSpan(uint64_t length) {
    size_t checked = 0;
    if (!ToSize(length, &checked)) {
      ok_ = false;
      return ByteSpan{};
    }
    return ReadSpan(checked);
  }

  // Reads a fixed-width NUL-padded string field. Strict padding requires
  // every byte after the first NUL to be zero.
  bool ReadFixedString(size_t field_size, std::string* out,
                       bool allow_empty, bool partition_name_charset) {
    const uint8_t* raw = Take(field_size);
    if (raw == nullptr) {
      return false;
    }
    size_t nul = field_size;
    for (size_t i = 0; i < field_size; ++i) {
      if (raw[i] == 0) {
        nul = i;
        break;
      }
    }
    if (nul == field_size) {
      ok_ = false;
      return false;
    }
    for (size_t i = nul + 1; i < field_size; ++i) {
      if (raw[i] != 0) {
        ok_ = false;
        return false;
      }
    }
    out->assign(reinterpret_cast<const char*>(raw), nul);
    if (out->empty() && !allow_empty) {
      ok_ = false;
      return false;
    }
    if (partition_name_charset) {
      if (!IsPartitionName(*out)) {
        ok_ = false;
        return false;
      }
    } else if (!IsPrintableAscii(*out)) {
      ok_ = false;
      return false;
    }
    return true;
  }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t position_ = 0;
  bool ok_ = true;
};

struct AuthSpans {
  ByteSpan hash;
  ByteSpan signature;
  ByteSpan public_key;
  ByteSpan public_key_metadata;
};

struct AuditContext {
  const AuditOptions& options;
  AuditReport& report;
  std::set<uint32_t> used_locations;
  std::vector<std::string> active_partitions;
  std::vector<std::string> path;
  std::vector<std::string> traversed_path;
  std::vector<std::vector<uint8_t>> owned_images;
};

bool Fail(AuditContext& ctx, AuditError code, std::string message) {
  ctx.report.ok = false;
  ctx.report.error = code;
  ctx.report.error_message = std::move(message);
  return false;
}

bool ParseHeader(const uint8_t* data, size_t size, HeaderInfo& header,
                 AuditError& error, std::string& message) {
  if (size < kVbMetaHeaderSize) {
    error = AuditError::ImageTooShort;
    message = "VBMeta header is smaller than 256 bytes";
    return false;
  }

  if (std::memcmp(data + kOffMagic, "AVB0", 4) != 0) {
    error = AuditError::BadMagic;
    message = "VBMeta magic mismatch: expected 'AVB0'";
    return false;
  }
  header.magic.assign(reinterpret_cast<const char*>(data + kOffMagic), 4);

  header.required_major = BeLoad32(data + kOffMajor);
  header.required_minor = BeLoad32(data + kOffMinor);
  if (header.required_major != kAvbRequiredMajor) {
    error = AuditError::UnsupportedVersion;
    message = "unsupported required_libavb_version_major=" +
              std::to_string(header.required_major) +
              " (expected 1)";
    return false;
  }
  if (header.required_minor > kAvbRequiredMinor) {
    error = AuditError::UnsupportedVersion;
    message = "required_libavb_version_minor=" +
              std::to_string(header.required_minor) +
              " is newer than supported AVB 2.0 minor 0";
    return false;
  }

  header.auth_block_size = BeLoad64(data + kOffAuthBlockSize);
  header.aux_block_size = BeLoad64(data + kOffAuxBlockSize);
  if (header.auth_block_size % kBlockAlignment != 0 ||
      header.aux_block_size % kBlockAlignment != 0) {
    error = AuditError::BlockSizeNotAligned;
    message = "authentication/auxiliary block sizes must be 64-byte aligned";
    return false;
  }

  uint64_t blocks_total = 0;
  if (!CheckedAddU64(header.auth_block_size, header.aux_block_size,
                     &blocks_total)) {
    error = AuditError::BlockSizeOverflow;
    message = "authentication_data_block_size + auxiliary_data_block_size "
              "overflows uint64";
    return false;
  }
  uint64_t image_required = 0;
  if (!CheckedAddU64(blocks_total, kVbMetaHeaderSize, &image_required)) {
    error = AuditError::BlockSizeOverflow;
    message = "header + block sizes overflows uint64";
    return false;
  }
  if (image_required > size) {
    error = AuditError::ImageTooShort;
    message = "byte stream length " + std::to_string(size) +
              " is smaller than declared VBMeta extent " +
              std::to_string(image_required);
    return false;
  }

  header.algorithm = static_cast<AlgorithmType>(BeLoad32(data + kOffAlgorithm));
  if (!ValidAlgorithm(header.algorithm)) {
    error = AuditError::BadAlgorithmType;
    message = "unknown algorithm_type=" +
              std::to_string(static_cast<uint32_t>(header.algorithm));
    return false;
  }

  header.hash_offset = BeLoad64(data + kOffHashOffset);
  header.hash_size = BeLoad64(data + kOffHashSize);
  header.signature_offset = BeLoad64(data + kOffSignatureOffset);
  header.signature_size = BeLoad64(data + kOffSignatureSize);
  header.public_key_offset = BeLoad64(data + kOffPublicKeyOffset);
  header.public_key_size = BeLoad64(data + kOffPublicKeySize);
  header.public_key_metadata_offset = BeLoad64(data + kOffPkMetadataOffset);
  header.public_key_metadata_size = BeLoad64(data + kOffPkMetadataSize);
  header.descriptors_offset = BeLoad64(data + kOffDescriptorsOffset);
  header.descriptors_size = BeLoad64(data + kOffDescriptorsSize);
  header.rollback_index = BeLoad64(data + kOffRollbackIndex);
  header.flags = BeLoad32(data + kOffFlags);
  header.rollback_location = BeLoad32(data + kOffRollbackLocation);

  constexpr uint32_t kKnownFlagBits =
      static_cast<uint32_t>(VbMetaFlag::VerificationDisabled) |
      static_cast<uint32_t>(VbMetaFlag::HashtreeDisabled);
  if ((header.flags & ~kKnownFlagBits) != 0) {
    error = AuditError::BadFlags;
    message = "VBMeta flags contain unknown bits: 0x" +
              [&] {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%x", header.flags);
                return std::string(buf);
              }();
    return false;
  }

  BeReader string_reader(data + kOffReleaseString, kReleaseStringFieldSize);
  if (!string_reader.ReadFixedString(kReleaseStringFieldSize,
                                     &header.release_string,
                                     /*allow_empty=*/true,
                                     /*partition_name_charset=*/false) ||
      !string_reader.ok()) {
    error = AuditError::HeaderFieldOutOfBounds;
    message = "release_string must be NUL-terminated with zero padding";
    return false;
  }

  for (size_t i = 0; i < kReservedFieldSize; ++i) {
    if (data[kOffReserved + i] != 0) {
      error = AuditError::HeaderFieldOutOfBounds;
      message = "header reserved area (bytes 176..255) must be zero";
      return false;
    }
  }
  return true;
}

bool CheckAuthRegion(uint64_t offset, uint64_t length, size_t auth_size,
                     const uint8_t* auth_block, const char* name,
                     ByteSpan* span, AuditError& error,
                     std::string& message) {
  uint64_t end = 0;
  if (!CheckedAddU64(offset, length, &end)) {
    error = AuditError::HeaderFieldOutOfBounds;
    message = std::string(name) + " offset+size overflows uint64";
    return false;
  }
  if (end > auth_size) {
    error = AuditError::HeaderFieldOutOfBounds;
    message = std::string(name) +
              " region [offset=" + std::to_string(offset) +
              ", size=" + std::to_string(length) +
              ") escapes authentication block of " +
              std::to_string(auth_size) + " bytes";
    return false;
  }
  size_t offset_size = 0;
  if (!ToSize(offset, &offset_size)) {
    error = AuditError::HeaderFieldOutOfBounds;
    message = std::string(name) + " offset too large";
    return false;
  }
  *span = ByteSpan{auth_block + offset_size, static_cast<size_t>(length)};
  return true;
}

bool IntervalsOverlap(const ByteSpan& a, uint64_t a_offset,
                      const ByteSpan& b, uint64_t b_offset) {
  if (a.size == 0 || b.size == 0) {
    return false;
  }
  const uint64_t a_end = a_offset + static_cast<uint64_t>(a.size);
  const uint64_t b_end = b_offset + static_cast<uint64_t>(b.size);
  return a_offset < b_end && b_offset < a_end;
}

bool ParseAuthBlock(const HeaderInfo& header, const uint8_t* auth_block,
                    size_t auth_size, bool strict_padding,
                    AuthSpans* spans, AuditError& error,
                    std::string& message) {
  if (header.algorithm == AlgorithmType::None) {
    if (header.auth_block_size != 0 || header.hash_offset != 0 ||
        header.hash_size != 0 || header.signature_offset != 0 ||
        header.signature_size != 0 || header.public_key_offset != 0 ||
        header.public_key_size != 0 || header.public_key_metadata_offset != 0 ||
        header.public_key_metadata_size != 0) {
      error = AuditError::AuthBlockInconsistent;
      message = "algorithm_type=NONE requires an empty authentication block "
                "and zero auth offsets/sizes";
      return false;
    }
    return true;
  }

  const size_t digest_size = ExpectedDigestSize(header.algorithm);
  if (header.hash_size != digest_size) {
    error = AuditError::AuthBlockInconsistent;
    message = "hash_size=" + std::to_string(header.hash_size) +
              " does not match digest size " + std::to_string(digest_size) +
              " for algorithm_type=" +
              std::to_string(static_cast<uint32_t>(header.algorithm));
    return false;
  }
  if (header.signature_size == 0 || header.public_key_size == 0) {
    error = AuditError::AuthBlockInconsistent;
    message = "signed VBMeta requires non-empty signature and public key";
    return false;
  }

  if (!CheckAuthRegion(header.hash_offset, header.hash_size,
                       auth_size, auth_block, "hash", &spans->hash, error,
                       message) ||
      !CheckAuthRegion(header.signature_offset, header.signature_size,
                       auth_size, auth_block, "signature", &spans->signature,
                       error, message) ||
      !CheckAuthRegion(header.public_key_offset,
                       header.public_key_size, auth_size, auth_block,
                       "public_key", &spans->public_key, error, message) ||
      !CheckAuthRegion(header.public_key_metadata_offset,
                       header.public_key_metadata_size, auth_size,
                       auth_block, "public_key_metadata",
                       &spans->public_key_metadata, error, message)) {
    return false;
  }

  if (IntervalsOverlap(spans->hash, header.hash_offset, spans->signature,
                       header.signature_offset) ||
      IntervalsOverlap(spans->hash, header.hash_offset, spans->public_key,
                       header.public_key_offset) ||
      IntervalsOverlap(spans->signature, header.signature_offset,
                       spans->public_key, header.public_key_offset) ||
      IntervalsOverlap(spans->public_key, header.public_key_offset,
                       spans->public_key_metadata,
                       header.public_key_metadata_offset)) {
    error = AuditError::AuthBlockInconsistent;
    message = "authentication regions overlap";
    return false;
  }

  if (strict_padding) {
    auto covered = [&](size_t offset) {
      const auto contains = [offset](uint64_t region_offset,
                                     const ByteSpan& span) {
        if (span.size == 0) {
          return false;
        }
        const uint64_t end = region_offset + static_cast<uint64_t>(span.size);
        return static_cast<uint64_t>(offset) >= region_offset &&
               static_cast<uint64_t>(offset) < end;
      };
      return contains(header.hash_offset, spans->hash) ||
             contains(header.signature_offset, spans->signature) ||
             contains(header.public_key_offset, spans->public_key) ||
             contains(header.public_key_metadata_offset,
                      spans->public_key_metadata);
    };
    for (size_t i = 0; i < auth_size; ++i) {
      if (auth_block[i] != 0 && !covered(i)) {
        error = AuditError::AuthBlockInconsistent;
        message = "non-zero byte at authentication block offset " +
                  std::to_string(i) +
                  " lies outside declared authentication regions";
        return false;
      }
    }
  }
  return true;
}

bool ParseChainDescriptor(BeReader& reader, DescriptorInfo& info,
                          AuditError& error, std::string& message) {
  info.tag = DescriptorTag::ChainPartition;
  info.chain.rollback_location = reader.ReadU32();
  if (!reader.ReadFixedString(kNameFieldSize, &info.chain.partition_name,
                              /*allow_empty=*/false,
                              /*partition_name_charset=*/true) ||
      !reader.ok()) {
    error = AuditError::MalformedDescriptor;
    message = "chain partition descriptor has invalid partition name";
    return false;
  }
  const uint64_t key_length = reader.ReadU64();
  const ByteSpan key = reader.ReadLengthPrefixedSpan(key_length);
  if (!reader.ok() || key.data == nullptr) {
    error = AuditError::MalformedDescriptor;
    message = "chain partition descriptor public_key exceeds descriptor";
    return false;
  }
  info.chain.public_key.assign(key.data, key.data + key.size);
  if (reader.remaining() != 0) {
    error = AuditError::MalformedDescriptor;
    message = "chain partition descriptor has " +
              std::to_string(reader.remaining()) +
              " trailing byte(s) after public key";
    return false;
  }
  if (info.chain.public_key.empty()) {
    error = AuditError::MalformedDescriptor;
    message = "chain partition descriptor public key is empty";
    return false;
  }
  return true;
}

bool ParseHashDescriptor(BeReader& reader, DescriptorInfo& info,
                        AuditError& error, std::string& message) {
  info.tag = DescriptorTag::Hash;
  info.hash.image_size = reader.ReadU64();
  if (!reader.ReadFixedString(kAlgFieldSize, &info.hash.hash_alg,
                              /*allow_empty=*/false,
                              /*partition_name_charset=*/false) ||
      !reader.ok()) {
    error = AuditError::MalformedDescriptor;
    message = "hash descriptor has invalid hash algorithm name";
    return false;
  }
  if (!reader.ReadFixedString(kNameFieldSize, &info.hash.partition_name,
                               /*allow_empty=*/false,
                               /*partition_name_charset=*/true) ||
      !reader.ok()) {
    error = AuditError::MalformedDescriptor;
    message = "hash descriptor has invalid partition name";
    return false;
  }
  const uint64_t salt_length = reader.ReadU64();
  const ByteSpan salt = reader.ReadLengthPrefixedSpan(salt_length);
  if (!reader.ok() || salt.data == nullptr) {
    error = AuditError::HashDescriptorInvalid;
    message = "hash descriptor salt length " + std::to_string(salt_length) +
              " exceeds descriptor bounds";
    return false;
  }
  info.hash.salt.assign(salt.data, salt.data + salt.size);
  const uint64_t digest_length = reader.ReadU64();
  const ByteSpan digest = reader.ReadLengthPrefixedSpan(digest_length);
  if (!reader.ok() || digest.data == nullptr) {
    error = AuditError::HashDescriptorInvalid;
    message = "hash descriptor digest length " +
              std::to_string(digest_length) + " exceeds descriptor bounds";
    return false;
  }
  info.hash.digest.assign(digest.data, digest.data + digest.size);
  if (reader.remaining() != 0) {
    error = AuditError::MalformedDescriptor;
    message = "hash descriptor has " + std::to_string(reader.remaining()) +
              " trailing byte(s) after digest";
    return false;
  }
  size_t expected_digest = 0;
  if (!HashAlgDigestSize(info.hash.hash_alg, &expected_digest) ||
      info.hash.digest.size() != expected_digest) {
    error = AuditError::HashDescriptorInvalid;
    message = "hash descriptor digest length " +
              std::to_string(info.hash.digest.size()) +
              " does not match hash algorithm '" + info.hash.hash_alg +
              "' (expected " + std::to_string(expected_digest) + ")";
    return false;
  }
  return true;
}

bool ParseHashtreeDescriptor(BeReader& reader, DescriptorInfo& info,
                             AuditError& error, std::string& message) {
  info.tag = DescriptorTag::Hashtree;
  info.hashtree.dm_verity_version = reader.ReadU32();
  if (info.hashtree.dm_verity_version > 1) {
    error = AuditError::MalformedDescriptor;
    message = "hashtree descriptor dm_verity_version=" +
              std::to_string(info.hashtree.dm_verity_version) +
              " is unsupported";
    return false;
  }
  info.hashtree.image_size = reader.ReadU64();
  info.hashtree.tree_offset = reader.ReadU64();
  info.hashtree.tree_size = reader.ReadU64();
  uint64_t tree_end = 0;
  if (!CheckedAddU64(info.hashtree.tree_offset, info.hashtree.tree_size,
                     &tree_end)) {
    error = AuditError::HashtreeBounds;
    message = "hashtree tree_offset + tree_size overflows uint64";
    return false;
  }
  if (!reader.ReadFixedString(kAlgFieldSize, &info.hashtree.hash_alg,
                              /*allow_empty=*/false,
                              /*partition_name_charset=*/false) ||
      !reader.ok()) {
    error = AuditError::MalformedDescriptor;
    message = "hashtree descriptor has invalid hash algorithm name";
    return false;
  }
  if (!reader.ReadFixedString(kNameFieldSize,
                              &info.hashtree.partition_name,
                              /*allow_empty=*/false,
                              /*partition_name_charset=*/true) ||
      !reader.ok()) {
    error = AuditError::MalformedDescriptor;
    message = "hashtree descriptor has invalid partition name";
    return false;
  }
  const uint64_t salt_length = reader.ReadU64();
  const ByteSpan salt = reader.ReadLengthPrefixedSpan(salt_length);
  if (!reader.ok() || salt.data == nullptr) {
    error = AuditError::HashtreeBounds;
    message = "hashtree salt length " + std::to_string(salt_length) +
              " escapes descriptor bounds";
    return false;
  }
  info.hashtree.salt.assign(salt.data, salt.data + salt.size);
  const uint64_t root_digest_length = reader.ReadU64();
  const ByteSpan root_digest =
      reader.ReadLengthPrefixedSpan(root_digest_length);
  if (!reader.ok() || root_digest.data == nullptr) {
    error = AuditError::HashtreeBounds;
    message = "hashtree root digest length " +
              std::to_string(root_digest_length) +
              " escapes descriptor bounds";
    return false;
  }
  info.hashtree.root_digest.assign(root_digest.data,
                                   root_digest.data + root_digest.size);
  info.hashtree.flags = reader.ReadU64();
  if (!reader.ok()) {
    error = AuditError::HashtreeBounds;
    message = "hashtree descriptor truncated before trailing flags";
    return false;
  }
  if (reader.remaining() != 0) {
    error = AuditError::MalformedDescriptor;
    message = "hashtree descriptor has " +
              std::to_string(reader.remaining()) +
              " trailing byte(s) after flags";
    return false;
  }
  size_t expected_digest = 0;
  if (!HashAlgDigestSize(info.hashtree.hash_alg, &expected_digest) ||
      info.hashtree.root_digest.size() != expected_digest) {
    error = AuditError::HashtreeBounds;
    message = "hashtree root digest length " +
              std::to_string(info.hashtree.root_digest.size()) +
              " is out of range for hash algorithm '" +
              info.hashtree.hash_alg + "' (expected " +
              std::to_string(expected_digest) + ")";
    return false;
  }
  return true;
}

bool ParsePropertyDescriptor(BeReader& reader, DescriptorInfo& info,
                             AuditError& error, std::string& message) {
  info.tag = DescriptorTag::Property;
  const uint64_t key_length = reader.ReadU64();
  const ByteSpan key = reader.ReadLengthPrefixedSpan(key_length);
  if (!reader.ok() || key.data == nullptr || key.size == 0) {
    error = AuditError::MalformedDescriptor;
    message = "property descriptor key exceeds descriptor or is empty";
    return false;
  }
  info.property.key.assign(reinterpret_cast<const char*>(key.data), key.size);
  if (!IsPrintableAscii(info.property.key)) {
    error = AuditError::MalformedDescriptor;
    message = "property descriptor key is not printable ASCII";
    return false;
  }
  const uint64_t value_length = reader.ReadU64();
  const ByteSpan value = reader.ReadLengthPrefixedSpan(value_length);
  if (!reader.ok() || value.data == nullptr) {
    error = AuditError::MalformedDescriptor;
    message = "property descriptor value exceeds descriptor bounds";
    return false;
  }
  info.property.value.assign(value.data, value.data + value.size);
  if (reader.remaining() != 0) {
    error = AuditError::MalformedDescriptor;
    message = "property descriptor has trailing byte(s) after value";
    return false;
  }
  return true;
}

bool ParseCmdlineDescriptor(BeReader& reader, DescriptorInfo& info,
                           AuditError& error, std::string& message) {
  info.tag = DescriptorTag::KernelCmdline;
  info.cmdline.flags = reader.ReadU32();
  const uint64_t cmdline_length = reader.ReadU64();
  const ByteSpan cmdline = reader.ReadLengthPrefixedSpan(cmdline_length);
  if (!reader.ok() || cmdline.data == nullptr) {
    error = AuditError::MalformedDescriptor;
    message = "kernel cmdline descriptor length exceeds descriptor";
    return false;
  }
  info.cmdline.cmdline.assign(reinterpret_cast<const char*>(cmdline.data),
                             cmdline.size);
  if (!IsPrintableAscii(info.cmdline.cmdline)) {
    error = AuditError::MalformedDescriptor;
    message = "kernel cmdline descriptor contains non-printable bytes";
    return false;
  }
  if (reader.remaining() != 0) {
    error = AuditError::MalformedDescriptor;
    message = "kernel cmdline descriptor has trailing byte(s)";
    return false;
  }
  return true;
}

bool ParseDescriptors(const HeaderInfo& header, const uint8_t* aux_block,
                      size_t aux_size, bool strict_padding,
                      std::vector<DescriptorInfo>& descriptors,
                      AuditError& error, std::string& message) {
  uint64_t region_end_u64 = 0;
  if (!CheckedAddU64(header.descriptors_offset, header.descriptors_size,
                     &region_end_u64)) {
    error = AuditError::DescriptorRegionOutOfBounds;
    message = "descriptors_offset + descriptors_size overflows uint64";
    return false;
  }
  if (region_end_u64 > aux_size) {
    error = AuditError::DescriptorRegionOutOfBounds;
    message = "descriptor region [" + std::to_string(header.descriptors_offset) +
              ", " + std::to_string(region_end_u64) +
              ") escapes auxiliary block of " + std::to_string(aux_size) +
              " bytes";
    return false;
  }
  size_t region_start = 0;
  size_t region_end = 0;
  if (!ToSize(header.descriptors_offset, &region_start) ||
      !ToSize(region_end_u64, &region_end)) {
    error = AuditError::DescriptorRegionOutOfBounds;
    message = "descriptor region offsets do not fit size_t";
    return false;
  }

  if (strict_padding) {
    for (size_t i = 0; i < aux_size; ++i) {
      const bool inside_region = i >= region_start && i < region_end;
      if (!inside_region && aux_block[i] != 0) {
        error = AuditError::DescriptorPaddingInvalid;
        message = "non-zero padding byte at auxiliary block offset " +
                  std::to_string(i) +
                  " outside descriptor region (malformed trailing padding)";
        return false;
      }
    }
  }

  size_t position = region_start;
  while (position < region_end) {
    const size_t remaining_region = region_end - position;
    if (remaining_region < 16) {
      error = AuditError::DescriptorTruncated;
      message = "descriptor common header (16 bytes) truncated at aux offset " +
                std::to_string(position);
      return false;
    }
    const uint8_t* descriptor_start = aux_block + position;
    const uint64_t num_bytes_following = BeLoad64(descriptor_start);
    const uint64_t tag = BeLoad64(descriptor_start + 8);

    uint64_t descriptor_total_u64 = 0;
    if (!CheckedAddU64(num_bytes_following, 8, &descriptor_total_u64)) {
      error = AuditError::MalformedDescriptor;
      message = "descriptor num_bytes_following overflows at aux offset " +
                std::to_string(position);
      return false;
    }
    size_t descriptor_total = 0;
    if (!ToSize(descriptor_total_u64, &descriptor_total) ||
        descriptor_total > remaining_region) {
      error = AuditError::DescriptorTruncated;
      message = "descriptor tag=" + std::to_string(tag) +
                " declares " + std::to_string(descriptor_total_u64) +
                " bytes but only " + std::to_string(remaining_region) +
                " remain in descriptor region";
      return false;
    }

    if (tag > static_cast<uint64_t>(DescriptorTag::KernelCmdline)) {
      error = AuditError::UnknownDescriptorTag;
      message = "unsupported descriptor tag " + std::to_string(tag) +
                " at aux offset " + std::to_string(position);
      return false;
    }

    DescriptorInfo info;
    info.offset_in_aux = position;
    info.total_size = descriptor_total;
    BeReader reader(descriptor_start, descriptor_total);
    reader.ReadU64();  // num_bytes_following
    reader.ReadU64();  // tag

    bool parsed = false;
    switch (static_cast<DescriptorTag>(tag)) {
      case DescriptorTag::ChainPartition:
        parsed = ParseChainDescriptor(reader, info, error, message);
        break;
      case DescriptorTag::Hash:
        parsed = ParseHashDescriptor(reader, info, error, message);
        break;
      case DescriptorTag::Hashtree:
        parsed = ParseHashtreeDescriptor(reader, info, error, message);
        break;
      case DescriptorTag::Property:
        parsed = ParsePropertyDescriptor(reader, info, error, message);
        break;
      case DescriptorTag::KernelCmdline:
        parsed = ParseCmdlineDescriptor(reader, info, error, message);
        break;
    }
    if (!parsed) {
      return false;
    }
    if (!reader.ok()) {
      error = AuditError::MalformedDescriptor;
      message = "descriptor tag=" + std::to_string(tag) +
                " reader detected an out-of-bounds field";
      return false;
    }

    descriptors.push_back(std::move(info));
    position += descriptor_total;
  }

  if (position != region_end) {
    error = AuditError::DescriptorTruncated;
    message = "descriptor walk did not consume the declared descriptor region";
    return false;
  }
  return true;
}

bool ValidateRollbackLocation(uint32_t location) {
  return location >= kMinRollbackLocation &&
         location <= kMaxRollbackLocation;
}

bool VerifyLevel(AuditContext& ctx, const uint8_t* image, size_t image_size,
                 uint32_t depth, const std::string& node_name,
                 uint32_t edge_location, bool has_edge_location,
                 const uint8_t* expected_key, size_t expected_key_size);

bool VerifyChainEdges(AuditContext& ctx,
                      const std::vector<DescriptorInfo>& descriptors,
                      uint32_t depth) {
  for (const DescriptorInfo& descriptor : descriptors) {
    if (descriptor.tag != DescriptorTag::ChainPartition) {
      continue;
    }
    const ChainDescriptorInfo& chain = descriptor.chain;

    if (!ValidateRollbackLocation(chain.rollback_location)) {
      return Fail(ctx, AuditError::RollbackLocationInvalid,
                  "chain partition '" + chain.partition_name +
                  "' rollback_index_location=" +
                  std::to_string(chain.rollback_location) +
                  " is outside audit policy range [1, 31]");
    }
    if (!ctx.used_locations.insert(chain.rollback_location).second) {
      return Fail(ctx, AuditError::DuplicateRollbackLocation,
                  "rollback_index_location " +
                      std::to_string(chain.rollback_location) +
                      " is occupied by another VBMeta level/chain edge");
    }
    if (std::find(ctx.active_partitions.begin(), ctx.active_partitions.end(),
                  chain.partition_name) != ctx.active_partitions.end()) {
      return Fail(ctx, AuditError::ChainCycleDetected,
                  "chain partition cycle detected at '" +
                      chain.partition_name + "' (path: " +
                      [&] {
                        std::string joined;
                        for (size_t i = 0; i < ctx.path.size(); ++i) {
                          if (i) joined += " -> ";
                          joined += ctx.path[i];
                        }
                        return joined;
                      }() + ")");
    }
    if (depth + 1 > ctx.options.max_chain_depth) {
      return Fail(ctx, AuditError::ChainDepthExceeded,
                  "chain nesting depth " + std::to_string(depth + 1) +
                      " exceeds configured maximum " +
                      std::to_string(ctx.options.max_chain_depth));
    }
    if (!ctx.options.load_chain_image) {
      return Fail(ctx, AuditError::ChainImageUnavailable,
                  "no ChainImageLoader callback configured for chain '" +
                      chain.partition_name + "'");
    }

    std::vector<uint8_t> child_image;
    bool loaded = false;
    try {
      loaded = ctx.options.load_chain_image(chain.partition_name,
                                            &child_image);
    } catch (const std::exception& ex) {
      return Fail(ctx, AuditError::CallbackError,
                  std::string("chain image loader threw: ") + ex.what());
    } catch (...) {
      return Fail(ctx, AuditError::CallbackError,
                  "chain image loader threw an unknown exception");
    }
    if (!loaded || child_image.empty()) {
      return Fail(ctx, AuditError::ChainImageUnavailable,
                  "chain image for partition '" + chain.partition_name +
                      "' could not be loaded");
    }

    ctx.owned_images.push_back(std::move(child_image));
    const std::vector<uint8_t>& owned = ctx.owned_images.back();
    ctx.active_partitions.push_back(chain.partition_name);
    ctx.path.push_back(chain.partition_name);
    ctx.traversed_path.push_back(chain.partition_name);

    const bool child_ok = VerifyLevel(
        ctx, owned.data(), owned.size(), depth + 1, chain.partition_name,
        chain.rollback_location, /*has_edge_location=*/true,
        chain.public_key.data(), chain.public_key.size());

    if (!child_ok) {
      return false;
    }
    ctx.path.pop_back();
    ctx.active_partitions.pop_back();
  }
  return true;
}

bool VerifyLevel(AuditContext& ctx, const uint8_t* image, size_t image_size,
                 uint32_t depth, const std::string& node_name,
                 uint32_t edge_location, bool has_edge_location,
                 const uint8_t* expected_key, size_t expected_key_size) {
  const AuditOptions& options = ctx.options;

  HeaderInfo header;
  AuditError parse_error = AuditError::Ok;
  std::string parse_message;
  if (!ParseHeader(image, image_size, header, parse_error, parse_message)) {
    return Fail(ctx, parse_error, parse_message);
  }

  LevelReport level;
  level.partition_name = node_name;
  level.depth = depth;
  level.header = header;

  if (options.boot_state == BootState::Locked) {
    if ((header.flags &
         static_cast<uint32_t>(VbMetaFlag::VerificationDisabled)) != 0) {
      return Fail(ctx, AuditError::LockedVerificationDisabled,
                  "LOCKED boot state rejects VBMeta with "
                  "VERIFICATION_DISABLED flag (partition '" + node_name +
                  "')");
    }
    if ((header.flags &
         static_cast<uint32_t>(VbMetaFlag::HashtreeDisabled)) != 0) {
      return Fail(ctx, AuditError::LockedHashtreeDisabled,
                  "LOCKED boot state rejects VBMeta with HASHTREE_DISABLED "
                  "flag (partition '" + node_name + "')");
    }
  }

  size_t auth_size = 0;
  size_t aux_size = 0;
  if (!ToSize(header.auth_block_size, &auth_size) ||
      !ToSize(header.aux_block_size, &aux_size)) {
    return Fail(ctx, AuditError::HeaderFieldOutOfBounds,
                "block size does not fit size_t");
  }
  const uint8_t* auth_block = image + kVbMetaHeaderSize;
  const uint8_t* aux_block = auth_block + auth_size;

  AuthSpans auth;
  AuditError auth_error = AuditError::Ok;
  std::string auth_message;
  if (!ParseAuthBlock(header, auth_block, auth_size,
                       options.enforce_strict_padding, &auth, auth_error,
                       auth_message)) {
    return Fail(ctx, auth_error, auth_message);
  }

  if (has_edge_location && expected_key != nullptr &&
      expected_key_size > 0) {
    if (auth.public_key.size != expected_key_size ||
        !ConstantTimeEqual(auth.public_key.data, auth.public_key.size,
                           expected_key, expected_key_size)) {
      return Fail(ctx, AuditError::ChainKeyMismatch,
                  "public key of chained partition '" + node_name +
                      "' does not exactly match the key declared by the "
                      "parent chain descriptor");
    }
  } else if (!has_edge_location && options.expected_root_key != nullptr &&
             options.expected_root_key_size > 0 &&
             header.algorithm != AlgorithmType::None) {
    if (auth.public_key.size != options.expected_root_key_size ||
        !ConstantTimeEqual(auth.public_key.data, auth.public_key.size,
                           options.expected_root_key,
                           options.expected_root_key_size)) {
      return Fail(ctx, AuditError::RootKeyMismatch,
                  "root VBMeta public key does not match pinned root key");
    }
  }

  if (header.algorithm != AlgorithmType::None) {
    if (!options.verify_signature) {
      return Fail(ctx, AuditError::SignatureVerifierMissing,
                  "VBMeta is signed (algorithm_type=" +
                      std::to_string(
                          static_cast<uint32_t>(header.algorithm)) +
                      ") but no signature verification callback was injected");
    }
    // The AVB signed message is the 256-byte header logically concatenated
    // with the auxiliary block. On disk the authentication block sits
    // between them, so assemble the canonical contiguous byte range here.
    std::vector<uint8_t> signed_bytes(kVbMetaHeaderSize + aux_size);
    std::memcpy(signed_bytes.data(), image, kVbMetaHeaderSize);
    std::memcpy(signed_bytes.data() + kVbMetaHeaderSize, aux_block, aux_size);

    SignatureRequest request;
    request.algorithm = header.algorithm;
    request.public_key = auth.public_key;
    request.hash = auth.hash;
    request.signature = auth.signature;
    request.signed_data = ByteSpan{signed_bytes.data(), signed_bytes.size()};

    bool verified = false;
    try {
      verified = options.verify_signature(request);
    } catch (const std::exception& ex) {
      return Fail(ctx, AuditError::CallbackError,
                  std::string("signature callback threw: ") + ex.what());
    } catch (...) {
      return Fail(ctx, AuditError::CallbackError,
                  "signature callback threw an unknown exception");
    }
    if (!verified) {
      return Fail(ctx, AuditError::SignatureVerificationFailed,
                  "injected signature verification callback rejected the "
                  "authentication block for '" + node_name + "'");
    }
  }

  uint32_t slot_location = has_edge_location ? edge_location
                                             : header.rollback_location;
  if (!ValidateRollbackLocation(slot_location)) {
    return Fail(ctx, AuditError::RollbackLocationInvalid,
                "rollback_index_location=" +
                    std::to_string(slot_location) +
                    " for '" + node_name +
                    "' is outside audit policy range [1, 31]");
  }
  if (has_edge_location) {
    if (header.rollback_location != edge_location) {
      return Fail(ctx, AuditError::RollbackLocationInvalid,
                  "chained VBMeta '" + node_name +
                      "' header rollback_index_location=" +
                      std::to_string(header.rollback_location) +
                      " must equal chain descriptor location " +
                      std::to_string(edge_location));
    }
  } else if (!ctx.used_locations.insert(slot_location).second) {
    return Fail(ctx, AuditError::DuplicateRollbackLocation,
                "root rollback_index_location " +
                    std::to_string(slot_location) +
                    " is duplicated");
  }

  uint64_t stored_index = 0;
  bool slot_present = false;
  if (options.read_rollback_index) {
    uint64_t value = 0;
    try {
      slot_present = options.read_rollback_index(slot_location, &value);
    } catch (const std::exception& ex) {
      return Fail(ctx, AuditError::CallbackError,
                  std::string("rollback reader threw: ") + ex.what());
    } catch (...) {
      return Fail(ctx, AuditError::CallbackError,
                  "rollback reader threw an unknown exception");
    }
    if (slot_present) {
      stored_index = value;
    }
  }
  level.stored_rollback_index = stored_index;
  level.rollback_slot_present = slot_present;

  if (header.rollback_index < stored_index) {
    return Fail(ctx, AuditError::RollbackIndexTooLow,
                "rollback_index " + std::to_string(header.rollback_index) +
                    " for slot " + std::to_string(slot_location) +
                    " is below tamper-resistant monotonic value " +
                    std::to_string(stored_index) + " (partition '" +
                    node_name + "')");
  }

  std::vector<DescriptorInfo> descriptors;
  AuditError descriptor_error = AuditError::Ok;
  std::string descriptor_message;
  if (!ParseDescriptors(header, aux_block, aux_size,
                        options.enforce_strict_padding, descriptors,
                        descriptor_error, descriptor_message)) {
    return Fail(ctx, descriptor_error, descriptor_message);
  }

  // Keep a stack-local copy for chain traversal: recursive VerifyLevel
  // calls append to report.levels and may reallocate its backing array.
  level.descriptors = descriptors;
  ctx.report.levels.push_back(std::move(level));

  if (!VerifyChainEdges(ctx, descriptors, depth)) {
    return false;
  }
  return true;
}

}  // namespace

AuditReport AuditVbMeta(const uint8_t* data, size_t size,
                        const AuditOptions& options) {
  AuditReport report;
  if (data == nullptr || size == 0) {
    report.ok = false;
    report.error = AuditError::NullData;
    report.error_message = "VBMeta image data is null or empty";
    return report;
  }

  AuditContext ctx{options, report, {}, {}, {}, {}, {}};
  const std::string root_name =
      options.root_partition_name.empty() ? "vbmeta"
                                          : options.root_partition_name;
  ctx.active_partitions.push_back(root_name);
  ctx.path.push_back(root_name);
  ctx.traversed_path.push_back(root_name);

  const bool ok = VerifyLevel(ctx, data, size, /*depth=*/0, root_name,
                              /*edge_location=*/0,
                              /*has_edge_location=*/false,
                              /*expected_key=*/nullptr,
                              /*expected_key_size=*/0);

  report.chain_path = ctx.traversed_path;
  report.used_rollback_locations.assign(ctx.used_locations.begin(),
                                        ctx.used_locations.end());
  report.ok = ok;
  if (ok) {
    report.error = AuditError::Ok;
    report.error_message.clear();
  }
  return report;
}

AuditReport AuditVbMeta(const std::vector<uint8_t>& image,
                        const AuditOptions& options) {
  return AuditVbMeta(image.empty() ? nullptr : image.data(), image.size(),
                     options);
}

}  // namespace avb_audit
