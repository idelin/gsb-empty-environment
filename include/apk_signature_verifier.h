#ifndef APKGUARD_APK_SIGNATURE_VERIFIER_H_
#define APKGUARD_APK_SIGNATURE_VERIFIER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace apkguard {

enum class VerificationError {
  kNone = 0,
  kInvalidInput,
  kInputTooSmall,
  kEocdNotFound,
  kEocdTrailingData,
  kEocdAmbiguous,
  kZip64NotAllowed,
  kInvalidEocd,
  kInvalidCentralDirectory,
  kCentralDirectoryGap,
  kLocalHeaderMismatch,
  kJanusHeaderDetected,
  kSigningBlockMissing,
  kSigningBlockSizeMismatch,
  kSigningBlockOutOfBounds,
  kMalformedSigningBlock,
  kDuplicateSignatureBlockId,
  kMalformedSignature,
  kUnsupportedDigestAlgorithm,
  kDigestMismatch,
  kV3StrippingAttributeMissing,
  kV3SignatureStripped,
};

struct VerificationResult {
  VerificationError error = VerificationError::kNone;
  std::string message;
  std::array<std::uint8_t, 32> content_digest{};
  std::uint64_t signing_block_offset = 0;
  std::uint64_t central_directory_offset = 0;
  std::uint64_t eocd_offset = 0;
  std::size_t signer_count = 0;
  bool has_v2_signature = false;
  bool has_v3_signature = false;

  bool ok() const noexcept { return error == VerificationError::kNone; }
  explicit operator bool() const noexcept { return ok(); }
};

// Verifies ZIP layout, the APK Signing Block, and the APK Signature Scheme
// v2/v3 content digests and signer structures. The input is not modified.
VerificationResult VerifyApkSignatureV2V3(const std::uint8_t* data,
                                          std::size_t size);

inline VerificationResult VerifyApkSignatureV2V3(
    const std::vector<std::uint8_t>& apk) {
  return VerifyApkSignatureV2V3(apk.data(), apk.size());
}

const char* VerificationErrorName(VerificationError error) noexcept;

}  // namespace apkguard

#endif  // APKGUARD_APK_SIGNATURE_VERIFIER_H_
