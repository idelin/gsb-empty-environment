#pragma once

// Test-only synthetic APK builder. It produces byte-exact ZIP + APK Signing
// Block structures following the APK Signature Scheme v2/v3 wire grammar used
// by apkguard, plus helpers for the attack scenarios exercised by the tests.

#include "apkguard/apkguard.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace apkguard_test {

using namespace apkguard;

inline std::vector<uint8_t> textBytes(const std::string& text) {
  return std::vector<uint8_t>(text.data(), text.data() + text.size());
}

inline std::vector<uint8_t> sha256Bytes(const uint8_t* data, size_t size) {
  auto digest = Sha256::hash(data, size);
  return std::vector<uint8_t>(digest.begin(), digest.end());
}

inline std::vector<uint8_t> sha256Bytes(const std::vector<uint8_t>& data) {
  return sha256Bytes(data.data(), data.size());
}

// Test signing convention: the "signature" is SHA-256(signedData || credential).
// The injected test verifier below reproduces the same check using the
// embedded public key / previous-level certificate as the credential.
inline std::vector<uint8_t> mockSign(const std::vector<uint8_t>& signedData,
                                     const std::vector<uint8_t>& credential) {
  Sha256 hasher;
  hasher.update(signedData);
  hasher.update(credential);
  const auto digest = hasher.digest();
  return std::vector<uint8_t>(digest.begin(), digest.end());
}

inline bool mockSignatureVerifier(const VerifyContext& context) {
  if (context.signatureSize != Sha256::kDigestSize) return false;
  Sha256 hasher;
  hasher.update(context.signedData, context.signedDataSize);
  hasher.update(context.credential, context.credentialSize);
  const auto expected = hasher.digest();
  return constantTimeEquals(expected.data(), context.signature,
                            Sha256::kDigestSize);
}

inline void writeLeU32Local(uint8_t* pointer, uint32_t value) {
  pointer[0] = static_cast<uint8_t>(value & 0xffu);
  pointer[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
  pointer[2] = static_cast<uint8_t>((value >> 16) & 0xffu);
  pointer[3] = static_cast<uint8_t>((value >> 24) & 0xffu);
}

inline void writeLeU64Local(uint8_t* pointer, uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    pointer[i] =
        static_cast<uint8_t>((value >> (8 * i)) & 0xffULL);
  }
}

inline uint64_t readLeU64Local(const uint8_t* pointer) {
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<uint64_t>(pointer[i]) << (8 * i);
  }
  return value;
}

struct MockKey {
  std::vector<uint8_t> publicBlob;  // stands in for SubjectPublicKeyInfo DER
  std::vector<uint8_t> certificate;  // stands in for X.509 DER
};

inline MockKey makeMockKey(const std::string& label) {
  return MockKey{textBytes("SPKI-" + label), textBytes("CERT-" + label)};
}

struct EntrySpec {
  std::string name;
  std::vector<uint8_t> content;
  uint16_t method = 0;
  uint16_t flags = 0;
  std::vector<uint8_t> extra;
};

inline EntrySpec makeEntry(std::string name, std::vector<uint8_t> content) {
  return EntrySpec{std::move(name), std::move(content), 0, 0, {}};
}

struct RotationSpec {
  std::vector<std::pair<uint32_t, uint32_t>> sdkRanges;
  std::vector<MockKey> keys;
  bool corruptLinkSignature = false;
};

struct BuildConfig {
  std::vector<EntrySpec> entries;

  bool includeV2 = true;
  bool includeV3 = true;
  bool strippingProtectionInV2 = true;  // 0xbeeff00d = highest scheme (3)

  // When non-empty, a stored META-INF/CERT.SF entry carrying this value in
  // X-Android-APK-Signed is added.
  std::string sfDeclaration;

  std::vector<uint8_t> eocdComment;

  uint32_t signatureAlgorithm = kSigAlgRsaPkcs1WithSha256;  // 0x0103
  MockKey v2Key = makeMockKey("V2-KEY");
  MockKey v3Key = makeMockKey("V3-CURRENT-KEY");

  uint32_t v3MinSdk = 24;
  uint32_t v3MaxSdk = 34;
  RotationSpec rotation;  // empty => no Proof-of-Rotation attribute

  bool corruptMainSignature = false;
  // Appends two identical unknown ID-value pairs to the signing block.
  bool addDuplicateUnknownBlock = false;
};

// Independent reference of the APK chunked Merkle construction (per-section
// 1 MiB chunking, 0xa5 chunk prefix / 0x5a top prefix). Kept separate from
// the library implementation for cross-validation in tests.
inline std::array<uint8_t, Sha256::kDigestSize> referenceContentMerkle(
    const std::vector<uint8_t>& section1,
    const std::vector<uint8_t>& section3,
    const std::vector<uint8_t>& section4) {
  std::vector<std::array<uint8_t, Sha256::kDigestSize>> chunkDigests;
  const std::vector<const std::vector<uint8_t>*> sections = {&section1,
                                                              &section3,
                                                              &section4};
  for (const std::vector<uint8_t>* section : sections) {
    size_t offset = 0;
    while (offset < section->size()) {
      const size_t chunkLength =
          std::min(kMerkleChunkSize, section->size() - offset);
      Sha256 chunkHasher;
      const uint8_t prefixByte = 0xa5;
      chunkHasher.update(&prefixByte, 1);
      uint8_t lengthPrefix[4];
      const uint32_t lengthValue = static_cast<uint32_t>(chunkLength);
      lengthPrefix[0] = static_cast<uint8_t>(lengthValue & 0xffu);
      lengthPrefix[1] = static_cast<uint8_t>((lengthValue >> 8) & 0xffu);
      lengthPrefix[2] = static_cast<uint8_t>((lengthValue >> 16) & 0xffu);
      lengthPrefix[3] = static_cast<uint8_t>((lengthValue >> 24) & 0xffu);
      chunkHasher.update(lengthPrefix, 4);
      chunkHasher.update(section->data() + offset, chunkLength);
      chunkDigests.push_back(chunkHasher.digest());
      offset += chunkLength;
    }
  }

  Sha256 topHasher;
  const uint8_t topPrefix = 0x5a;
  topHasher.update(&topPrefix, 1);
  const uint32_t count = static_cast<uint32_t>(chunkDigests.size());
  uint8_t countPrefix[4];
  countPrefix[0] = static_cast<uint8_t>(count & 0xffu);
  countPrefix[1] = static_cast<uint8_t>((count >> 8) & 0xffu);
  countPrefix[2] = static_cast<uint8_t>((count >> 16) & 0xffu);
  countPrefix[3] = static_cast<uint8_t>((count >> 24) & 0xffu);
  topHasher.update(countPrefix, 4);
  for (const auto& digest : chunkDigests) {
    topHasher.update(digest.data(), digest.size());
  }
  return topHasher.digest();
}

inline std::vector<uint8_t> encodeDigestRecord(uint32_t algorithmId,
                                                const std::vector<uint8_t>& digest) {
  ByteWriter writer;
  writer.writeU32(algorithmId);
  writer.writeLengthPrefixedU32(digest);
  return writer.take();
}

inline std::vector<uint8_t> encodeSignedDataV2(
    const std::vector<DigestRecord>& digests,
    const std::vector<std::vector<uint8_t>>& certificates,
    const std::vector<SignerAttribute>& attributes) {
  ByteWriter writer;

  ByteWriter digestSequence;
  for (const DigestRecord& record : digests) {
    digestSequence.writeBytes(
        encodeDigestRecord(record.algorithmId, record.digest));
  }
  writer.writeLengthPrefixedU32(digestSequence.buffer());

  ByteWriter certificateSequence;
  for (const auto& certificate : certificates) {
    certificateSequence.writeLengthPrefixedU32(certificate);
  }
  writer.writeLengthPrefixedU32(certificateSequence.buffer());

  ByteWriter attributeSequence;
  for (const SignerAttribute& attribute : attributes) {
    attributeSequence.writeU32(attribute.id);
    attributeSequence.writeLengthPrefixedU32(attribute.value);
  }
  writer.writeLengthPrefixedU32(attributeSequence.buffer());
  return writer.take();
}

inline std::vector<uint8_t> encodeSignedDataV3(
    const std::vector<DigestRecord>& digests,
    const std::vector<std::vector<uint8_t>>& certificates,
    uint32_t minSdk, uint32_t maxSdk,
    const std::vector<SignerAttribute>& attributes) {
  ByteWriter writer;

  ByteWriter digestSequence;
  for (const DigestRecord& record : digests) {
    digestSequence.writeBytes(
        encodeDigestRecord(record.algorithmId, record.digest));
  }
  writer.writeLengthPrefixedU32(digestSequence.buffer());

  ByteWriter certificateSequence;
  for (const auto& certificate : certificates) {
    certificateSequence.writeLengthPrefixedU32(certificate);
  }
  writer.writeLengthPrefixedU32(certificateSequence.buffer());

  writer.writeU32(minSdk);
  writer.writeU32(maxSdk);

  ByteWriter attributeSequence;
  for (const SignerAttribute& attribute : attributes) {
    attributeSequence.writeU32(attribute.id);
    attributeSequence.writeLengthPrefixedU32(attribute.value);
  }
  writer.writeLengthPrefixedU32(attributeSequence.buffer());
  return writer.take();
}

inline std::vector<uint8_t> encodeSignatureRecord(
    uint32_t algorithmId, const std::vector<uint8_t>& signature) {
  ByteWriter writer;
  writer.writeU32(algorithmId);
  writer.writeLengthPrefixedU32(signature);
  return writer.take();
}

inline std::vector<uint8_t> encodeSignerV2(
    const std::vector<uint8_t>& signedData,
    const std::vector<SignatureRecord>& signatures,
    const std::vector<uint8_t>& publicKey) {
  ByteWriter writer;
  writer.writeLengthPrefixedU32(signedData);

  ByteWriter signatureSequence;
  for (const SignatureRecord& record : signatures) {
    signatureSequence.writeBytes(
        encodeSignatureRecord(record.algorithmId, record.signature));
  }
  writer.writeLengthPrefixedU32(signatureSequence.buffer());
  writer.writeLengthPrefixedU32(publicKey);
  return writer.take();
}

inline std::vector<uint8_t> encodeSignerV3(
    const std::vector<uint8_t>& signedData,
    const std::vector<SignatureRecord>& signatures,
    const std::vector<uint8_t>& publicKey,
    uint32_t minSdk, uint32_t maxSdk) {
  ByteWriter writer;
  writer.writeLengthPrefixedU32(signedData);
  writer.writeU32(minSdk);
  writer.writeU32(maxSdk);

  ByteWriter signatureSequence;
  for (const SignatureRecord& record : signatures) {
    signatureSequence.writeBytes(
        encodeSignatureRecord(record.algorithmId, record.signature));
  }
  writer.writeLengthPrefixedU32(signatureSequence.buffer());
  writer.writeLengthPrefixedU32(publicKey);
  return writer.take();
}

inline std::vector<uint8_t> encodeSchemeValue(const std::vector<uint8_t>& signer) {
  ByteWriter signerSequence;
  signerSequence.writeLengthPrefixedU32(signer);
  ByteWriter value;
  value.writeLengthPrefixedU32(signerSequence.buffer());
  return value.take();
}

inline std::vector<uint8_t> encodeTopLevelPair(
    uint32_t blockId, const std::vector<uint8_t>& value) {
  ByteWriter pair;
  pair.writeU64(static_cast<uint64_t>(4u + value.size()));
  pair.writeU32(blockId);
  pair.writeBytes(value);
  return pair.take();
}

// Builds the Proof-of-Rotation attribute value matching apkguard's parser:
// LP32(sequence of LP32(level)), each level =
//   LP32(levelSignedData) LP32(certificate) u32 algId u32 flags LP32(linkSig)
inline std::vector<uint8_t> encodeProofOfRotation(const RotationSpec& rotation,
                                                  uint32_t algorithmId) {
  ByteWriter levelSequence;
  for (size_t i = 0; i < rotation.sdkRanges.size(); ++i) {
    const uint32_t minSdk = rotation.sdkRanges[i].first;
    const uint32_t maxSdk = rotation.sdkRanges[i].second;
    const MockKey& key = rotation.keys[i];

    std::vector<DigestRecord> levelDigests;
    levelDigests.push_back(
        DigestRecord{algorithmId, sha256Bytes(key.certificate)});
    std::vector<std::vector<uint8_t>> levelCerts = {key.certificate};
    const std::vector<uint8_t> levelSignedData =
        encodeSignedDataV3(levelDigests, levelCerts, minSdk, maxSdk, {});

    std::vector<uint8_t> linkSignature;
    if (i > 0) {
      const std::vector<uint8_t>& previousCertificate =
          rotation.keys[i - 1].certificate;
      linkSignature = mockSign(levelSignedData, previousCertificate);
      if (rotation.corruptLinkSignature && i == 1 &&
          linkSignature.size() == Sha256::kDigestSize) {
        linkSignature[0] ^= 0xffu;
      }
    }

    ByteWriter level;
    level.writeLengthPrefixedU32(levelSignedData);
    level.writeLengthPrefixedU32(key.certificate);
    level.writeU32(algorithmId);
    level.writeU32(0);  // flags
    level.writeLengthPrefixedU32(linkSignature);

    levelSequence.writeLengthPrefixedU32(level.buffer());
  }

  ByteWriter porValue;
  porValue.writeLengthPrefixedU32(levelSequence.buffer());
  return porValue.take();
}

struct BuiltApk {
  std::vector<uint8_t> bytes;
  size_t signingBlockStart = 0;
  size_t cdOffset = 0;
  size_t eocdOffset = 0;
  uint32_t chunkCountForDigest = 0;
};

inline BuiltApk buildApk(const BuildConfig& config) {
  BuildConfig cfg = config;
  BuiltApk result;

  std::vector<EntrySpec> entries = cfg.entries;
  if (!cfg.sfDeclaration.empty()) {
    EntrySpec sf;
    sf.name = "META-INF/CERT.SF";
    sf.method = 0;
    sf.content = textBytes(
        "Signature-Version: 1.0\r\n"
        "Created-By: apkguard-test-builder\r\n"
        "X-Android-APK-Signed: " +
        cfg.sfDeclaration +
        "\r\n\r\n"
        "Name: META-INF/MANIFEST.MF\r\n"
        "SHA-256-Digest: placeholder\r\n");
    entries.push_back(std::move(sf));
  }

  // Stage A: Local File Headers + entry data = protected section 1.
  ByteWriter lfhRegion;
  struct BuiltEntry {
    EntrySpec spec;
    uint32_t crc = 0;
    uint32_t size = 0;
    size_t lfhOffset = 0;
  };
  std::vector<BuiltEntry> builtEntries;

  for (const EntrySpec& entry : entries) {
    if (entry.method != 0) {
      // The test builder only emits stored entries; deflate is out of scope
      // for the structural audit (the library compares header fields only).
      return result;
    }
    BuiltEntry built;
    built.spec = entry;
    built.crc = Crc32::compute(entry.content);
    built.size = static_cast<uint32_t>(entry.content.size());
    built.lfhOffset = lfhRegion.size();

    ByteWriter lfh;
    lfh.writeU32(kLfhSignature);
    lfh.writeU16(20);  // version needed to extract
    lfh.writeU16(entry.flags);
    lfh.writeU16(entry.method);
    lfh.writeU16(0);    // mod time
    lfh.writeU16(0x0021);  // mod date (1980-01-01)
    lfh.writeU32(built.crc);
    lfh.writeU32(built.size);  // compressed size (stored)
    lfh.writeU32(built.size);  // uncompressed size
    lfh.writeU16(static_cast<uint16_t>(entry.name.size()));
    lfh.writeU16(static_cast<uint16_t>(entry.extra.size()));
    lfh.writeString(entry.name);
    lfh.writeBytes(entry.extra);
    lfh.writeBytes(entry.content);
    lfhRegion.writeBytes(lfh.buffer());

    builtEntries.push_back(std::move(built));
  }

  const size_t section1Size = lfhRegion.size();

  // Stage B: Central Directory = protected section 3.
  ByteWriter cdRegion;
  for (const BuiltEntry& entry : builtEntries) {
    ByteWriter cd;
    cd.writeU32(kCdSignature);
    cd.writeU16(20);  // version made by
    cd.writeU16(20);  // version needed
    cd.writeU16(entry.spec.flags);
    cd.writeU16(entry.spec.method);
    cd.writeU16(0);
    cd.writeU16(0x0021);
    cd.writeU32(entry.crc);
    cd.writeU32(entry.size);
    cd.writeU32(entry.size);
    cd.writeU16(static_cast<uint16_t>(entry.spec.name.size()));
    cd.writeU16(static_cast<uint16_t>(entry.spec.extra.size()));
    cd.writeU16(0);  // CD file comment length
    cd.writeU16(0);  // disk number start
    cd.writeU16(0);  // internal file attributes
    cd.writeU32(0);  // external file attributes
    cd.writeU32(static_cast<uint32_t>(entry.lfhOffset));
    cd.writeString(entry.spec.name);
    cd.writeBytes(entry.spec.extra);
    cdRegion.writeBytes(cd.buffer());
  }

  // Stage C: EOCD for digest purposes, with CD offset rewritten to the
  // signing-block start (== end of section 1), per the APK spec.
  ByteWriter eocdForDigest;
  eocdForDigest.writeU32(kEocdSignature);
  eocdForDigest.writeU16(0);
  eocdForDigest.writeU16(0);
  eocdForDigest.writeU16(static_cast<uint16_t>(builtEntries.size()));
  eocdForDigest.writeU16(static_cast<uint16_t>(builtEntries.size()));
  eocdForDigest.writeU32(static_cast<uint32_t>(cdRegion.size()));
  eocdForDigest.writeU32(static_cast<uint32_t>(section1Size));
  eocdForDigest.writeU16(static_cast<uint16_t>(cfg.eocdComment.size()));
  eocdForDigest.writeBytes(cfg.eocdComment);
  const std::vector<uint8_t> eocdDigestBytes = eocdForDigest.take();

  const std::array<uint8_t, Sha256::kDigestSize> merkleDigest =
      referenceContentMerkle(lfhRegion.buffer(), cdRegion.buffer(),
                             eocdDigestBytes);
  result.chunkCountForDigest = static_cast<uint32_t>(
      (lfhRegion.size() + kMerkleChunkSize - 1) / kMerkleChunkSize +
      (cdRegion.size() + kMerkleChunkSize - 1) / kMerkleChunkSize +
      (eocdDigestBytes.size() + kMerkleChunkSize - 1) / kMerkleChunkSize);

  const std::vector<DigestRecord> contentDigests = {
      DigestRecord{cfg.signatureAlgorithm,
                   std::vector<uint8_t>(merkleDigest.begin(),
                                        merkleDigest.end())}};

  // Stage D: v2 signer block.
  std::vector<uint8_t> v2Value;
  if (cfg.includeV2) {
    std::vector<SignerAttribute> v2Attributes;
    if (cfg.strippingProtectionInV2 && cfg.includeV3) {
      v2Attributes.push_back(
          SignerAttribute{kStrippingProtectionAttrId,
                          std::vector<uint8_t>{3, 0, 0, 0}});
    }
    const std::vector<uint8_t> v2SignedData = encodeSignedDataV2(
        contentDigests, {cfg.v2Key.certificate}, v2Attributes);
    std::vector<SignatureRecord> v2Signatures;
    std::vector<uint8_t> v2Signature =
        mockSign(v2SignedData, cfg.v2Key.publicBlob);
    if (cfg.corruptMainSignature) v2Signature[0] ^= 0xffu;
    v2Signatures.push_back(
        SignatureRecord{cfg.signatureAlgorithm, std::move(v2Signature)});
    const std::vector<uint8_t> v2Signer =
        encodeSignerV2(v2SignedData, v2Signatures, cfg.v2Key.publicBlob);
    v2Value = encodeSchemeValue(v2Signer);
  }

  // Stage E: v3 signer block (with optional Proof-of-Rotation).
  std::vector<uint8_t> v3Value;
  if (cfg.includeV3) {
    std::vector<SignerAttribute> v3Attributes;
    if (!cfg.rotation.sdkRanges.empty()) {
      const std::vector<uint8_t> porValue =
          encodeProofOfRotation(cfg.rotation, cfg.signatureAlgorithm);
      v3Attributes.push_back(
          SignerAttribute{kProofOfRotationAttrId, std::move(porValue)});
    }
    const std::vector<uint8_t> v3SignedData = encodeSignedDataV3(
        contentDigests, {cfg.v3Key.certificate}, cfg.v3MinSdk, cfg.v3MaxSdk,
        v3Attributes);
    std::vector<SignatureRecord> v3Signatures;
    std::vector<uint8_t> v3Signature =
        mockSign(v3SignedData, cfg.v3Key.publicBlob);
    if (cfg.corruptMainSignature) v3Signature[0] ^= 0xffu;
    v3Signatures.push_back(
        SignatureRecord{cfg.signatureAlgorithm, std::move(v3Signature)});
    const std::vector<uint8_t> v3Signer =
        encodeSignerV3(v3SignedData, v3Signatures, cfg.v3Key.publicBlob,
                       cfg.v3MinSdk, cfg.v3MaxSdk);
    v3Value = encodeSchemeValue(v3Signer);
  }

  // Stage F: APK Signing Block container (uint64 sizes + tail magic).
  ByteWriter pairsRegion;
  if (cfg.includeV2) {
    pairsRegion.writeBytes(encodeTopLevelPair(kV2BlockId, v2Value));
  }
  if (cfg.includeV3) {
    pairsRegion.writeBytes(encodeTopLevelPair(kV3BlockId, v3Value));
  }
  if (cfg.addDuplicateUnknownBlock) {
    const std::vector<uint8_t> unknownValue = textBytes("unknown-payload");
    pairsRegion.writeBytes(encodeTopLevelPair(0x5555aaaau, unknownValue));
    pairsRegion.writeBytes(encodeTopLevelPair(0x5555aaaau, unknownValue));
  }

  const uint64_t blockSizeField =
      static_cast<uint64_t>(pairsRegion.size()) + 8ULL +
      kSigningBlockMagicSize;  // pairs + trailing size + magic
  ByteWriter signingBlock;
  signingBlock.writeU64(blockSizeField);
  signingBlock.writeBytes(pairsRegion.buffer());
  signingBlock.writeU64(blockSizeField);
  signingBlock.writeBytes(reinterpret_cast<const uint8_t*>(
                              kSigningBlockMagicText),
                          kSigningBlockMagicSize);
  const std::vector<uint8_t> blockBytes = signingBlock.take();
  const size_t blockTotal = blockBytes.size();

  result.signingBlockStart = section1Size;
  result.cdOffset = section1Size + blockTotal;
  result.eocdOffset = result.cdOffset + cdRegion.size();

  // Stage G: final EOCD with the real (post-block) CD offset.
  std::vector<uint8_t> eocdFinal = eocdDigestBytes;
  writeLeU32Local(eocdFinal.data() + 16,
                  static_cast<uint32_t>(result.cdOffset));

  std::vector<uint8_t> apk;
  apk.reserve(lfhRegion.size() + blockBytes.size() + cdRegion.size() +
              eocdFinal.size());
  apk.insert(apk.end(), lfhRegion.buffer().begin(),
             lfhRegion.buffer().end());
  apk.insert(apk.end(), blockBytes.begin(), blockBytes.end());
  apk.insert(apk.end(), cdRegion.buffer().begin(), cdRegion.buffer().end());
  apk.insert(apk.end(), eocdFinal.begin(), eocdFinal.end());
  result.bytes = std::move(apk);
  return result;
}

// Prepends a DEX-like prefix (Janus attack) without fixing ZIP offsets.
inline std::vector<uint8_t> prependDexPrefix(const std::vector<uint8_t>& apk,
                                             size_t prefixLength = 128) {
  std::vector<uint8_t> prefix(prefixLength, 0);
  const char dexMagic[8] = {'d', 'e', 'x', '\n', '0', '3', '5', '\0'};
  std::memcpy(prefix.data(), dexMagic, sizeof(dexMagic));
  for (size_t i = 8; i < prefixLength; ++i) {
    prefix[i] = static_cast<uint8_t>((i * 31u + 7u) & 0xffu);
  }
  std::vector<uint8_t> attacked;
  attacked.reserve(prefix.size() + apk.size());
  attacked.insert(attacked.end(), prefix.begin(), prefix.end());
  attacked.insert(attacked.end(), apk.begin(), apk.end());
  return attacked;
}

// Realistic v3-strip transform: removes the 0xf05368c0 pair from the signing
// block, fixes both uint64 size fields, shifts CD/EOCD and rewrites the EOCD
// CD offset. Returns the downgraded APK bytes.
inline std::vector<uint8_t> stripV3Pair(const std::vector<uint8_t>& apk) {
  IssueList issues;
  EocdRecord eocd;
  if (!locateEocd(apk.data(), apk.size(), eocd, issues)) return {};

  size_t cdOffset = eocd.cdOffset;
  if (cdOffset + kSigningBlockFooterSize > apk.size()) return {};
  const size_t magicOffset = cdOffset - kSigningBlockMagicSize;
  const uint8_t expectedMagic[16] = {'A', 'P', 'K', ' ', 'S', 'i', 'g', ' ',
                                     'B', 'l', 'o', 'c', 'k', ' ', '4', '2'};
  if (std::memcmp(apk.data() + magicOffset, expectedMagic, 16) != 0) {
    return {};
  }

  const size_t trailerSizeOffset = cdOffset - kSigningBlockFooterSize;
  uint64_t trailingSize = readLeU64Local(apk.data() + trailerSizeOffset);
  const uint64_t totalSize = trailingSize + 8ULL;
  const size_t blockStart = cdOffset - static_cast<size_t>(totalSize);
  uint64_t leadingSize = readLeU64Local(apk.data() + blockStart);
  if (leadingSize != trailingSize) return {};

  const size_t pairsStart = blockStart + 8;
  const size_t pairsEnd = trailerSizeOffset;
  size_t cursor = pairsStart;
  size_t v3PairStart = 0;
  size_t v3PairEnd = 0;
  while (cursor < pairsEnd) {
    const size_t lengthFieldOffset = cursor;
    uint64_t pairLength = readLeU64Local(apk.data() + cursor);
    cursor += 8;
    uint32_t id = readLeU32(apk.data() + cursor);
    cursor += 4;
    const size_t valueLength = static_cast<size_t>(pairLength - 4ULL);
    cursor += valueLength;
    if (id == kV3BlockId) {
      v3PairStart = lengthFieldOffset;
      v3PairEnd = cursor;
      break;
    }
  }
  if (v3PairStart == 0 || v3PairEnd == 0) return {};

  const size_t removedBytes = v3PairEnd - v3PairStart;
  const uint64_t newSize = trailingSize - static_cast<uint64_t>(removedBytes);
  const size_t newCdOffset = cdOffset - removedBytes;
  const size_t newEocdOffset = eocd.offset - removedBytes;

  std::vector<uint8_t> stripped;
  stripped.reserve(apk.size() - removedBytes);
  const std::ptrdiff_t startOffset = static_cast<std::ptrdiff_t>(v3PairStart);
  const std::ptrdiff_t endOffset = static_cast<std::ptrdiff_t>(v3PairEnd);
  stripped.insert(stripped.end(), apk.begin(), apk.begin() + startOffset);
  stripped.insert(stripped.end(), apk.begin() + endOffset, apk.end());

  // Patch the two block size fields in the shifted buffer. Block start is
  // unchanged because the removal happens inside the pair region.
  writeLeU64Local(stripped.data() + blockStart, newSize);
  const size_t newTrailerOffset = newCdOffset - kSigningBlockFooterSize;
  writeLeU64Local(stripped.data() + newTrailerOffset, newSize);
  // Rewrite EOCD CD offset field.
  writeLeU32Local(stripped.data() + newEocdOffset + 16,
                  static_cast<uint32_t>(newCdOffset));
  return stripped;
}

}  // namespace apkguard_test
