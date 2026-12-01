#include "apkguard/signing.hpp"

#include "apkguard/byteio.hpp"

#include <cstring>
#include <string>
#include <unordered_set>

namespace apkguard {

namespace {

std::string hex8(uint32_t value) {
  static const char kHexDigits[] = "0123456789abcdef";
  std::string result(8, '0');
  for (int i = 0; i < 8; ++i) {
    result[static_cast<size_t>(7 - i)] =
        kHexDigits[(value >> (4 * i)) & 0x0fu];
  }
  return result;
}

const uint8_t kMagicBytes[kSigningBlockMagicSize] = {
    'A', 'P', 'K', ' ', 'S', 'i', 'g', ' ',
    'B', 'l', 'o', 'c', 'k', ' ', '4', '2'};

// Parses the payload of a `signed_data` structure. The reader is bounded to
// the exact signed_data byte range (the caller consumed its length prefix).
bool parseSignedDataPayload(ByteReader& reader, bool isV3, SignedData& signedData,
                            IssueList& issues, const std::string& context) {
  const char* malformedCode =
      isV3 ? IssueCode::kMalformedV3Block : IssueCode::kMalformedV2Block;

  ByteView digestsSequence;
  if (!reader.readLengthPrefixedU32(digestsSequence)) {
    issues.emplace_back(malformedCode, context + ": truncated digests sequence",
                        Severity::kError);
    return false;
  }
  ByteReader digests(digestsSequence.data(), digestsSequence.size());
  while (digests.remaining() > 0) {
    uint32_t algorithmId = 0;
    ByteView digest;
    if (!digests.readU32(algorithmId) ||
        !digests.readLengthPrefixedU32(digest)) {
      issues.emplace_back(malformedCode, context +
                                             ": malformed digest record",
                          Severity::kError);
      return false;
    }
    DigestRecord record;
    record.algorithmId = algorithmId;
    record.digest.assign(digest.data(), digest.data() + digest.size());
    signedData.digests.push_back(std::move(record));
  }
  if (!digests.ok()) {
    issues.emplace_back(malformedCode, context + ": bad digests sequence",
                        Severity::kError);
    return false;
  }

  ByteView certificatesSequence;
  if (!reader.readLengthPrefixedU32(certificatesSequence)) {
    issues.emplace_back(malformedCode,
                        context + ": truncated certificates sequence",
                        Severity::kError);
    return false;
  }
  ByteReader certificates(certificatesSequence.data(),
                          certificatesSequence.size());
  while (certificates.remaining() > 0) {
    ByteView certificate;
    if (!certificates.readLengthPrefixedU32(certificate)) {
      issues.emplace_back(malformedCode,
                          context + ": malformed certificate record",
                          Severity::kError);
      return false;
    }
    signedData.certificates.emplace_back(certificate.data(),
                                         certificate.data() +
                                             certificate.size());
  }
  if (!certificates.ok()) {
    issues.emplace_back(malformedCode, context + ": bad certificates sequence",
                        Severity::kError);
    return false;
  }

  if (isV3) {
    if (!reader.readU32(signedData.minSdk) ||
        !reader.readU32(signedData.maxSdk)) {
      issues.emplace_back(malformedCode,
                          context + ": truncated minSDK/maxSDK fields",
                          Severity::kError);
      return false;
    }
    signedData.hasSdkRange = true;
    if (signedData.minSdk > signedData.maxSdk) {
      issues.emplace_back(IssueCode::kV3SdkRangeInvalid,
                         context + ": signed minSDK exceeds maxSDK",
                         Severity::kError);
    }
  }

  ByteView attributesSequence;
  if (!reader.readLengthPrefixedU32(attributesSequence)) {
    issues.emplace_back(malformedCode,
                        context + ": truncated additional attributes sequence",
                        Severity::kError);
    return false;
  }
  ByteReader attributes(attributesSequence.data(), attributesSequence.size());
  std::unordered_set<uint32_t> seenAttributeIds;
  while (attributes.remaining() > 0) {
    uint32_t attributeId = 0;
    ByteView value;
    if (!attributes.readU32(attributeId) ||
        !attributes.readLengthPrefixedU32(value)) {
      issues.emplace_back(malformedCode,
                          context + ": malformed additional attribute record",
                          Severity::kError);
      return false;
    }
    if (!seenAttributeIds.insert(attributeId).second) {
      issues.emplace_back(IssueCode::kDuplicateAttributeId,
                         context + ": duplicate additional attribute ID 0x" +
                             hex8(attributeId),
                         Severity::kError);
      return false;
    }
    SignerAttribute attribute;
    attribute.id = attributeId;
    attribute.value.assign(value.data(), value.data() + value.size());
    signedData.attributes.push_back(std::move(attribute));
  }
  if (!attributes.ok()) {
    issues.emplace_back(malformedCode,
                        context + ": bad additional attributes sequence",
                        Severity::kError);
    return false;
  }

  if (reader.remaining() != 0 || !reader.ok()) {
    issues.emplace_back(malformedCode,
                        context + ": trailing bytes after signed data",
                        Severity::kError);
    return false;
  }
  return true;
}

bool parseSigner(ByteReader& signerReader, bool isV3, Signer& signer,
                IssueList& issues, uint32_t blockId) {
  const std::string context =
      isV3 ? "v3 signer (block 0xf05368c0)"
           : "v2 signer (block 0x7109871a)";

  ByteView signedDataView;
  if (!signerReader.readLengthPrefixedU32(signedDataView)) {
    issues.emplace_back(isV3 ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                        context + ": missing signed_data", Severity::kError);
    return false;
  }
  signer.signedData.raw.assign(signedDataView.data(),
                               signedDataView.data() + signedDataView.size());
  ByteReader signedDataReader(signedDataView.data(), signedDataView.size());
  if (!parseSignedDataPayload(signedDataReader, isV3, signer.signedData, issues,
                              context)) {
    return false;
  }

  if (isV3) {
    if (!signerReader.readU32(signer.outerMinSdk) ||
        !signerReader.readU32(signer.outerMaxSdk)) {
      issues.emplace_back(IssueCode::kMalformedV3Block,
                          context + ": missing outer minSDK/maxSDK copies",
                          Severity::kError);
      return false;
    }
    signer.hasOuterSdkRange = true;
    if (signer.outerMinSdk != signer.signedData.minSdk ||
        signer.outerMaxSdk != signer.signedData.maxSdk) {
      issues.emplace_back(
          IssueCode::kV3SdkRangeMismatch,
          context +
              ": unsigned outer minSDK/maxSDK does not match the signed "
              "copies",
          Severity::kError, 0,
          "outer=[" + std::to_string(signer.outerMinSdk) + "," +
              std::to_string(signer.outerMaxSdk) + "] signed=[" +
              std::to_string(signer.signedData.minSdk) + "," +
              std::to_string(signer.signedData.maxSdk) + "]");
    }
  }

  ByteView signaturesSequence;
  if (!signerReader.readLengthPrefixedU32(signaturesSequence)) {
    issues.emplace_back(isV3 ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                        context + ": missing signatures sequence",
                        Severity::kError);
    return false;
  }
  ByteReader signatures(signaturesSequence.data(), signaturesSequence.size());
  while (signatures.remaining() > 0) {
    uint32_t algorithmId = 0;
    ByteView signature;
    if (!signatures.readU32(algorithmId) ||
        !signatures.readLengthPrefixedU32(signature)) {
      issues.emplace_back(isV3 ? IssueCode::kMalformedV3Block
                               : IssueCode::kMalformedV2Block,
                          context + ": malformed signature record",
                          Severity::kError);
      return false;
    }
    SignatureRecord record;
    record.algorithmId = algorithmId;
    record.signature.assign(signature.data(), signature.data() +
                                                  signature.size());
    signer.signatures.push_back(std::move(record));
  }
  if (!signatures.ok()) {
    issues.emplace_back(isV3 ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                        context + ": bad signatures sequence", Severity::kError);
    return false;
  }

  if (!signerReader.readLengthPrefixedU32(signer.publicKey)) {
    issues.emplace_back(isV3 ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                        context + ": missing public key", Severity::kError);
    return false;
  }

  if (signerReader.remaining() != 0 || !signerReader.ok()) {
    issues.emplace_back(isV3 ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                        context + ": trailing bytes after signer",
                        Severity::kError);
    return false;
  }

  signer.isV3 = isV3;
  (void)blockId;
  return true;
}

}  // namespace

const SignerAttribute* findAttribute(const SignedData& signedData,
                                    uint32_t id) {
  for (const SignerAttribute& attribute : signedData.attributes) {
    if (attribute.id == id) return &attribute;
  }
  return nullptr;
}

bool decodeStrippingProtection(const SignerAttribute& attribute,
                               uint32_t& highestScheme) {
  if (attribute.value.size() < 4) return false;
  highestScheme = readLeU32(attribute.value.data());
  return true;
}

bool isSha256ChunkedSignatureAlgorithm(uint32_t algorithmId) {
  switch (algorithmId) {
    case kSigAlgRsaPssWithSha256:
    case kSigAlgRsaPkcs1WithSha256:
    case kSigAlgEcdsaWithSha256:
    case kSigAlgDsaWithSha256:
      return true;
    default:
      return false;
  }
}

bool parseSchemeBlockValue(uint32_t blockId, const uint8_t* value,
                           size_t valueSize, SchemeBlock& block,
                           IssueList& issues) {
  block.id = blockId;
  if (value == nullptr || valueSize == 0) {
    issues.emplace_back(blockId == kV3BlockId
                             ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                         "scheme block value is empty", Severity::kError);
    return false;
  }
  block.value.assign(value, value + valueSize);

  ByteReader valueReader(value, valueSize);
  ByteView signersSequence;
  if (!valueReader.readLengthPrefixedU32(signersSequence)) {
    issues.emplace_back(blockId == kV3BlockId
                             ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                         "missing signers sequence length prefix",
                         Severity::kError);
    return false;
  }

  ByteReader sequenceReader(signersSequence.data(), signersSequence.size());
  while (sequenceReader.remaining() > 0) {
    ByteView signerView;
    if (!sequenceReader.readLengthPrefixedU32(signerView)) {
      issues.emplace_back(blockId == kV3BlockId
                               ? IssueCode::kMalformedV3Block
                               : IssueCode::kMalformedV2Block,
                           "malformed length-prefixed signer",
                           Severity::kError);
      return false;
    }
    Signer signer;
    signer.isV3 = (blockId == kV3BlockId);
    ByteReader signerReader(signerView.data(), signerView.size());
    if (!parseSigner(signerReader, signer.isV3, signer, issues, blockId)) {
      return false;
    }
    block.signers.push_back(std::move(signer));
  }

  if (!sequenceReader.ok() || valueReader.remaining() != 0) {
    issues.emplace_back(blockId == kV3BlockId
                             ? IssueCode::kMalformedV3Block
                             : IssueCode::kMalformedV2Block,
                         "trailing bytes or bad framing in scheme block",
                         Severity::kError);
    return false;
  }

  block.parsed = true;
  return true;
}

bool parseApkSigningBlock(const uint8_t* data, size_t size, size_t cdOffset,
                          SigningBlock& block, IssueList& issues) {
  block = SigningBlock{};

  if (data == nullptr || cdOffset > size || cdOffset < kSigningBlockFooterSize) {
    issues.emplace_back(IssueCode::kSigningBlockMagicMissing,
                        "Central Directory offset is outside the APK or too "
                        "close to the start for an APK Signing Block",
                        Severity::kWarning, cdOffset);
    return false;
  }

  const size_t magicOffset = cdOffset - kSigningBlockMagicSize;
  if (std::memcmp(data + magicOffset, kMagicBytes,
                  kSigningBlockMagicSize) != 0) {
    issues.emplace_back(IssueCode::kSigningBlockMagicMissing,
                        "APK Sig Block 42 magic not found immediately before "
                        "the Central Directory",
                        Severity::kWarning, magicOffset);
    return false;
  }

  const size_t trailerSizeOffset = cdOffset - kSigningBlockFooterSize;
  ByteReader trailerReader(data + trailerSizeOffset, sizeof(uint64_t));
  uint64_t trailingSize = 0;
  if (!trailerReader.readU64(trailingSize)) {
    issues.emplace_back(IssueCode::kSigningBlockTruncated,
                        "cannot read trailing block size", Severity::kError,
                        trailerSizeOffset);
    return false;
  }
  block.trailingSize = trailingSize;
  block.endOffset = cdOffset;

  if (trailingSize < kSigningBlockMinSizeField) {
    issues.emplace_back(IssueCode::kSigningBlockTruncated,
                        "APK Signing Block size field is smaller than the "
                        "minimum legal block",
                        Severity::kError, trailerSizeOffset,
                        "size=" + std::to_string(trailingSize));
    return false;
  }
  if (trailingSize > UINT64_MAX - 8ULL) {
    issues.emplace_back(IssueCode::kSigningBlockSizeOverflow,
                        "APK Signing Block size + 8 overflows uint64",
                        Severity::kError, trailerSizeOffset);
    return false;
  }

  const uint64_t totalBlockSize = trailingSize + 8ULL;
  if (totalBlockSize > static_cast<uint64_t>(cdOffset) ||
      totalBlockSize > static_cast<uint64_t>(size)) {
    issues.emplace_back(IssueCode::kSigningBlockSizeOverflow,
                        "APK Signing Block size extends before file start or "
                        "past EOF",
                        Severity::kError, trailerSizeOffset,
                        "declaredTotal=" + std::to_string(totalBlockSize) +
                            " cdOffset=" + std::to_string(cdOffset));
    return false;
  }

  const size_t startOffset =
      cdOffset - static_cast<size_t>(totalBlockSize);
  block.startOffset = startOffset;

  ByteReader headerReader(data + startOffset, sizeof(uint64_t));
  uint64_t leadingSize = 0;
  if (!headerReader.readU64(leadingSize)) {
    issues.emplace_back(IssueCode::kSigningBlockTruncated,
                        "cannot read leading block size", Severity::kError,
                        startOffset);
    return false;
  }
  block.leadingSize = leadingSize;

  if (leadingSize != trailingSize) {
    issues.emplace_back(IssueCode::kSigningBlockSizeMismatch,
                        "leading and trailing APK Signing Block size fields "
                        "differ",
                        Severity::kError, startOffset,
                        "leading=" + std::to_string(leadingSize) +
                            " trailing=" + std::to_string(trailingSize));
    return false;
  }

  const size_t pairsStart = startOffset + sizeof(uint64_t);
  const size_t pairsEnd = trailerSizeOffset;
  if (pairsEnd < pairsStart) {
    issues.emplace_back(IssueCode::kSigningBlockTruncated,
                        "malformed APK Signing Block pair region",
                        Severity::kError, startOffset);
    return false;
  }

  ByteReader pairReader(data + pairsStart, pairsEnd - pairsStart);
  std::unordered_set<uint32_t> seenBlockIds;
  while (pairReader.remaining() > 0) {
    const size_t pairLengthFieldOffset = pairsStart + pairReader.tell();
    uint64_t pairLength = 0;
    if (!pairReader.readU64(pairLength)) {
      issues.emplace_back(IssueCode::kSigningBlockTruncated,
                          "truncated ID-value pair length", Severity::kError,
                          pairLengthFieldOffset);
      return false;
    }
    if (pairLength < 4 ||
        pairLength > static_cast<uint64_t>(pairReader.remaining())) {
      issues.emplace_back(IssueCode::kSigningBlockSizeOverflow,
                          "ID-value pair length is invalid or overflows the "
                          "block pair region",
                          Severity::kError, pairLengthFieldOffset,
                          "pairLength=" + std::to_string(pairLength) +
                              " remaining=" +
                              std::to_string(pairReader.remaining()));
      return false;
    }

    uint32_t blockId = 0;
    if (!pairReader.readU32(blockId)) {
      issues.emplace_back(IssueCode::kSigningBlockTruncated,
                          "truncated pair ID", Severity::kError,
                          pairLengthFieldOffset + 8);
      return false;
    }
    const size_t valueLength = static_cast<size_t>(pairLength - 4ULL);
    const size_t valueOffset = pairsStart + pairReader.tell();
    const uint8_t* valuePointer = nullptr;
    if (!pairReader.readBytes(valueLength, valuePointer)) {
      issues.emplace_back(IssueCode::kSigningBlockTruncated,
                          "truncated pair value", Severity::kError,
                          valueOffset);
      return false;
    }

    if (!seenBlockIds.insert(blockId).second) {
      issues.emplace_back(IssueCode::kDuplicateSigningBlockId,
                          "duplicate APK Signing Block ID 0x" +
                              hex8(blockId) +
                              " (critical scheme blocks must appear once)",
                          Severity::kError, pairLengthFieldOffset);
      return false;
    }

    SchemeBlock pair;
    pair.id = blockId;
    pair.pairLengthFieldOffset = pairLengthFieldOffset;
    pair.pairValueOffset = valueOffset;
    pair.value.assign(valuePointer, valuePointer + valueLength);
    block.pairs.push_back(std::move(pair));
  }

  if (!pairReader.ok()) {
    issues.emplace_back(IssueCode::kSigningBlockTruncated,
                        "error while walking ID-value pairs", Severity::kError,
                        pairsStart);
    return false;
  }

  block.present = true;

  for (size_t index = 0; index < block.pairs.size(); ++index) {
    SchemeBlock& pair = block.pairs[index];
    if (pair.id == kV2BlockId || pair.id == kV3BlockId) {
      const bool parsed = parseSchemeBlockValue(
          pair.id, pair.value.data(), pair.value.size(), pair, issues);
      pair.parsed = parsed;
      if (pair.id == kV2BlockId) {
        block.v2PairIndices.push_back(index);
      } else {
        block.v3PairIndices.push_back(index);
      }
    }
  }

  return true;
}

bool parseProofOfRotation(const std::vector<uint8_t>& attributeValue,
                          ProofOfRotation& por, IssueList& issues) {
  por = ProofOfRotation{};
  por.present = true;

  ByteReader valueReader(attributeValue.data(), attributeValue.size());
  ByteView sequenceView;
  if (!valueReader.readLengthPrefixedU32(sequenceView)) {
    issues.emplace_back(IssueCode::kPorMalformed,
                        "Proof-of-Rotation value lacks a length-prefixed level "
                        "sequence",
                        Severity::kError);
    return false;
  }

  ByteReader sequenceReader(sequenceView.data(), sequenceView.size());
  size_t levelIndex = 0;
  while (sequenceReader.remaining() > 0) {
    ByteView levelView;
    if (!sequenceReader.readLengthPrefixedU32(levelView)) {
      issues.emplace_back(IssueCode::kPorMalformed,
                          "Proof-of-Rotation level " +
                              std::to_string(levelIndex) +
                              " has a bad length prefix",
                          Severity::kError);
      return false;
    }

    ByteReader levelReader(levelView.data(), levelView.size());
    RotationLevel level;

    ByteView signedDataView;
    ByteView certificateView;
    ByteView signatureView;
    if (!levelReader.readLengthPrefixedU32(signedDataView) ||
        !levelReader.readLengthPrefixedU32(certificateView) ||
        !levelReader.readU32(level.signatureAlgorithmId) ||
        !levelReader.readU32(level.flags) ||
        !levelReader.readLengthPrefixedU32(signatureView)) {
      issues.emplace_back(IssueCode::kPorMalformed,
                          "Proof-of-Rotation level " +
                              std::to_string(levelIndex) +
                              " is truncated or has invalid fields",
                          Severity::kError);
      return false;
    }
    if (levelReader.remaining() != 0 || !levelReader.ok()) {
      issues.emplace_back(IssueCode::kPorMalformed,
                          "Proof-of-Rotation level " +
                              std::to_string(levelIndex) +
                              " has trailing bytes",
                          Severity::kError);
      return false;
    }

    level.signedDataRaw.assign(signedDataView.data(),
                               signedDataView.data() +
                                   signedDataView.size());
    level.certificate.assign(certificateView.data(),
                             certificateView.data() + certificateView.size());
    level.signature.assign(signatureView.data(),
                           signatureView.data() + signatureView.size());

    if (!level.signedDataRaw.empty()) {
      ByteReader signedDataReader(level.signedDataRaw.data(),
                                  level.signedDataRaw.size());
      if (parseSignedDataPayload(signedDataReader, true, level.signedData,
                                 issues,
                                 "POR level " + std::to_string(levelIndex))) {
        level.signedDataParsed = true;
      }
    }

    por.levels.push_back(std::move(level));
    ++levelIndex;
  }

  if (por.levels.empty()) {
    issues.emplace_back(IssueCode::kPorMalformed,
                        "Proof-of-Rotation contains no levels",
                        Severity::kError);
    return false;
  }
  return true;
}

}  // namespace apkguard
