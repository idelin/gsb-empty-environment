#pragma once

#include "apkguard/byteio.hpp"
#include "apkguard/sha256.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace apkguard {

constexpr size_t kMerkleChunkSize = 1048576;  // 1 MiB, APK signature spec
constexpr uint8_t kChunkPrefixByte = 0xa5;
constexpr uint8_t kTopPrefixByte = 0x5a;

struct MerkleResult {
  std::array<uint8_t, Sha256::kDigestSize> digest{};
  uint32_t chunkCount = 0;

  bool matches(const std::vector<uint8_t>& other) const {
    return other.size() == digest.size() &&
           constantTimeEquals(digest.data(), other.data(), digest.size());
  }
};

// Computes the APK Signature Scheme v2/v3 chunked content digest.
//
// `sections` are the three integrity-protected byte ranges in order:
//   1. ZIP entry content (file start .. APK Signing Block start),
//   3. Central Directory (CD start .. EOCD start),
//   4. EOCD with its CD-offset field rewritten to the signing-block start.
//
// Each section is independently split into consecutive 1 MiB chunks (a
// section boundary always starts a new chunk; the final chunk of a section
// may be shorter). For every chunk c:
//   chunkDigest = SHA-256(0xa5 || uint32-LE(chunkLength) || chunkBytes)
// The top-level digest is:
//   SHA-256(0x5a || uint32-LE(totalChunkCount) || chunkDigest[0] || ...)
inline MerkleResult computeContentMerkle(
    const std::vector<ByteView>& sections) {
  MerkleResult result;
  std::vector<std::array<uint8_t, Sha256::kDigestSize>> chunkDigests;

  for (const ByteView& section : sections) {
    size_t offset = 0;
    while (offset < section.size()) {
      const size_t chunkLength =
          std::min(kMerkleChunkSize, section.size() - offset);
      const uint8_t* chunk = section.data() + offset;

      Sha256 chunkHasher;
      chunkHasher.update(&kChunkPrefixByte, 1);
      uint8_t lengthPrefix[4];
      const uint32_t lengthValue = static_cast<uint32_t>(chunkLength);
      lengthPrefix[0] = static_cast<uint8_t>(lengthValue & 0xffu);
      lengthPrefix[1] = static_cast<uint8_t>((lengthValue >> 8) & 0xffu);
      lengthPrefix[2] = static_cast<uint8_t>((lengthValue >> 16) & 0xffu);
      lengthPrefix[3] = static_cast<uint8_t>((lengthValue >> 24) & 0xffu);
      chunkHasher.update(lengthPrefix, sizeof(lengthPrefix));
      chunkHasher.update(chunk, chunkLength);
      chunkDigests.push_back(chunkHasher.digest());

      offset += chunkLength;
    }
  }

  result.chunkCount = static_cast<uint32_t>(chunkDigests.size());

  Sha256 topHasher;
  topHasher.update(&kTopPrefixByte, 1);
  uint8_t countPrefix[4];
  const uint32_t countValue = result.chunkCount;
  countPrefix[0] = static_cast<uint8_t>(countValue & 0xffu);
  countPrefix[1] = static_cast<uint8_t>((countValue >> 8) & 0xffu);
  countPrefix[2] = static_cast<uint8_t>((countValue >> 16) & 0xffu);
  countPrefix[3] = static_cast<uint8_t>((countValue >> 24) & 0xffu);
  topHasher.update(countPrefix, sizeof(countPrefix));
  for (const auto& chunkDigest : chunkDigests) {
    topHasher.update(chunkDigest.data(), chunkDigest.size());
  }
  result.digest = topHasher.digest();
  return result;
}

}  // namespace apkguard
