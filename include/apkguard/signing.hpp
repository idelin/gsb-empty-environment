#pragma once

#include "apkguard/issue.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace apkguard {

constexpr uint32_t kV2BlockId = 0x7109871au;
constexpr uint32_t kV3BlockId = 0xf05368c0u;
constexpr uint32_t kProofOfRotationAttrId = 0x3ba06f8cu;
constexpr uint32_t kStrippingProtectionAttrId = 0xbeeff00du;

constexpr size_t kSigningBlockMagicSize = 16;
constexpr size_t kSigningBlockFooterSize = 24;  // uint64 trailing size + magic
constexpr uint64_t kSigningBlockMinSizeField = 24;  // S >= 8 (trailer) + 16 magic

constexpr const char* kSigningBlockMagicText = "APK Sig Block 42";

// Signature algorithm IDs from the APK Signature Scheme specification. The
// library parses and exposes these IDs; the actual asymmetric verification is
// performed by the caller-injected callback.
constexpr uint32_t kSigAlgRsaPssWithSha256 = 0x0101u;
constexpr uint32_t kSigAlgRsaPssWithSha512 = 0x0102u;
constexpr uint32_t kSigAlgRsaPkcs1WithSha256 = 0x0103u;
constexpr uint32_t kSigAlgRsaPkcs1WithSha512 = 0x0104u;
constexpr uint32_t kSigAlgEcdsaWithSha256 = 0x0201u;
constexpr uint32_t kSigAlgEcdsaWithSha512 = 0x0202u;
constexpr uint32_t kSigAlgDsaWithSha256 = 0x0301u;

struct DigestRecord {
  uint32_t algorithmId = 0;
  std::vector<uint8_t> digest;
};

struct SignatureRecord {
  uint32_t algorithmId = 0;
  std::vector<uint8_t> signature;
};

struct SignerAttribute {
  uint32_t id = 0;
  std::vector<uint8_t> value;
};

// Parsed `signed_data` (v2 grammar; v3 adds min/max SDK). `raw` is the exact
// signed_data payload bytes that signatures are computed over.
struct SignedData {
  std::vector<DigestRecord> digests;
  std::vector<std::vector<uint8_t>> certificates;
  std::vector<SignerAttribute> attributes;

  bool hasSdkRange = false;
  uint32_t minSdk = 0;
  uint32_t maxSdk = 0;

  std::vector<uint8_t> raw;
};

// One node of the v3 Proof-of-Rotation lineage (attribute 0x3ba06f8c).
struct RotationLevel {
  std::vector<uint8_t> signedDataRaw;  // exact link signed-data payload
  SignedData signedData;               // parsed with the v3 signed-data grammar
  bool signedDataParsed = false;
  std::vector<uint8_t> certificate;    // this level's X.509 cert (opaque DER)
  uint32_t signatureAlgorithmId = 0;    // alg used by the previous level cert
  uint32_t flags = 0;
  std::vector<uint8_t> signature;       // link signature over signedDataRaw
  bool linkVerified = false;
};

struct ProofOfRotation {
  bool present = false;
  std::vector<RotationLevel> levels;
};

struct Signer {
  SignedData signedData;
  std::vector<SignatureRecord> signatures;
  std::vector<uint8_t> publicKey;  // SubjectPublicKeyInfo DER

  bool isV3 = false;
  bool hasOuterSdkRange = false;
  uint32_t outerMinSdk = 0;
  uint32_t outerMaxSdk = 0;

  bool signatureVerified = false;
  std::vector<uint32_t> acceptedSignatureAlgorithms;
};

struct SchemeBlock {
  uint32_t id = 0;
  size_t pairLengthFieldOffset = 0;  // file offset of the uint64 pair length
  size_t pairValueOffset = 0;        // file offset of the value bytes
  std::vector<uint8_t> value;
  std::vector<Signer> signers;
  bool parsed = false;
};

struct SigningBlock {
  bool present = false;
  size_t startOffset = 0;  // leading uint64 size field
  size_t endOffset = 0;    // == Central Directory offset (byte after magic)
  uint64_t leadingSize = 0;
  uint64_t trailingSize = 0;

  std::vector<SchemeBlock> pairs;
  std::vector<size_t> v2PairIndices;
  std::vector<size_t> v3PairIndices;
};

// Locates the APK Signing Block immediately before the Central Directory at
// `cdOffset`, validates the two size fields and the tail magic, rejects
// overflow/duplicate IDs, and parses the v2/v3 scheme values.
bool parseApkSigningBlock(const uint8_t* data, size_t size, size_t cdOffset,
                          SigningBlock& block, IssueList& issues);

// Parses a v2 (0x7109871a) or v3 (0xf05368c0) block value into signers.
bool parseSchemeBlockValue(uint32_t blockId, const uint8_t* value,
                           size_t valueSize, SchemeBlock& block,
                           IssueList& issues);

// Parses the Proof-of-Rotation attribute value (ID 0x3ba06f8c).
bool parseProofOfRotation(const std::vector<uint8_t>& attributeValue,
                           ProofOfRotation& por, IssueList& issues);

const SignerAttribute* findAttribute(const SignedData& signedData,
                                      uint32_t id);

// Decodes the stripping-protection attribute (0xbeeff00d) value, a little-endian
// uint32 carrying the highest signature scheme ID present at signing time.
bool decodeStrippingProtection(const SignerAttribute& attribute,
                               uint32_t& highestScheme);

// True for signature algorithm IDs whose content digest is the SHA-256
// chunked Merkle construction implemented by this library.
bool isSha256ChunkedSignatureAlgorithm(uint32_t algorithmId);

}  // namespace apkguard
