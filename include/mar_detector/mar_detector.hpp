#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace mar_detector {

inline constexpr char kMarMagic[4] = {'M', 'A', 'R', '1'};
inline constexpr std::uint32_t kMarMagicU32 = 0x4D415231U;
inline constexpr std::size_t kMarHeaderSize = 16;
inline constexpr std::uint32_t kProductInfoBlockId = 1;

// The conventional MAR signature algorithm identifier for RSA PKCS#1 v1.5.
// The deployment should replace/extend this allow-list through DetectionOptions.
inline constexpr std::uint32_t kAlgorithmIdRsaPkcs1Sha256 = 1;

enum class Severity : std::uint8_t {
  Info,
  Warning,
  Critical,
};

enum class FindingCode : std::uint16_t {
  Unknown = 0,
  InvalidMagic,
  HeaderTruncated,
  DeclaredSizeMismatch,
  IndexOffsetOutOfBounds,
  IndexHeaderTruncated,
  IndexLengthTruncated,
  IndexRangeOverflow,
  IndexBlockTrailingBytes,
  SignatureCountTruncated,
  SignatureCountZero,
  SignatureEntryTruncated,
  SignatureLengthInvalid,
  SignaturePayloadOutOfBounds,
  SignatureAlgorithmUnauthorized,
  SignatureVerifierMissing,
  SignatureVerificationFailed,
  SignatureVerifierError,
  AdditionalCountTruncated,
  AdditionalHeaderTruncated,
  AdditionalSectionLengthUnderflow,
  AdditionalSectionTruncated,
  ProductTlvMalformed,
  ItemHeaderTruncated,
  ItemPathNotTerminated,
  ItemRangeOverflow,
  ItemRangeOutOfBounds,
  DataRangeOverlap,
  DataRangeOverlapsHeader,
  DataRangeOverlapsSignatureBlock,
  DataRangeOverlapsAdditionalSections,
  DataRangeOverlapsIndexBlock,
  PathEmpty,
  PathAbsolute,
  PathTraversal,
  PathEmbeddedNul,
  DuplicateNormalizedPath,
};

const char* severityName(Severity severity);
const char* findingCodeName(FindingCode code);

struct Finding {
  Severity severity = Severity::Critical;
  FindingCode code = FindingCode::Unknown;
  std::string message;
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  std::string path;
  std::string related_path;
  std::uint64_t related_offset = 0;
  std::uint64_t related_length = 0;
  std::map<std::string, std::string> details;
};

struct MarTlvRecord {
  std::uint32_t tag = 0;
  std::uint32_t length = 0;
  std::vector<std::uint8_t> value;
  std::uint64_t offset = 0;
};

struct MarAdditionalSection {
  std::uint32_t length = 0;
  std::uint32_t type = 0;
  std::uint64_t offset = 0;
  std::uint64_t payload_offset = 0;
  std::uint64_t end = 0;
  std::vector<std::uint8_t> payload;
  std::vector<MarTlvRecord> tlvs;
  std::string channel;
  std::string product_version;
  bool tlv_encoded = false;
  bool legacy_string_encoded = false;
};

struct MarSignature {
  std::uint32_t algorithm_id = 0;
  std::uint32_t length = 0;
  std::vector<std::uint8_t> signature;
  std::uint64_t entry_offset = 0;
  std::uint64_t algorithm_offset = 0;
  std::uint64_t length_offset = 0;
  std::uint64_t payload_offset = 0;
  std::uint64_t end_offset = 0;
  bool authorized = false;
  bool verified = false;
  std::string verifier_error;
};

struct MarEntry {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  std::uint32_t flags = 0;
  std::string path;
  std::string normalized_path;
  std::uint64_t entry_offset = 0;
  std::uint64_t offset_field_offset = 0;
  std::uint64_t length_field_offset = 0;
  std::uint64_t flags_field_offset = 0;
  std::uint64_t path_offset = 0;
  std::uint64_t path_terminator_offset = 0;
  bool path_valid = false;
};

struct MarArchive {
  std::array<std::uint8_t, 4> magic{};
  std::uint64_t input_size = 0;
  std::uint32_t index_offset = 0;
  std::uint64_t declared_file_size = 0;
  std::uint32_t signature_count = 0;
  std::uint64_t signature_block_start = kMarHeaderSize;
  std::uint64_t signature_block_end = kMarHeaderSize;
  std::uint32_t additional_section_count = 0;
  std::uint64_t additional_block_start = kMarHeaderSize;
  std::uint64_t additional_block_end = kMarHeaderSize;
  std::uint32_t index_length = 0;
  std::uint64_t index_header_offset = 0;
  std::uint64_t index_body_offset = 0;
  std::uint64_t index_block_end = 0;
  std::vector<MarSignature> signatures;
  std::vector<MarAdditionalSection> additional_sections;
  std::vector<MarEntry> entries;
  std::vector<std::uint8_t> canonical_signed_stream;
  bool header_parsed = false;
  bool signature_block_parsed = false;
  bool additional_block_parsed = false;
  bool index_parsed = false;
  bool canonical_stream_built = false;
};

// The callback owns all cryptographic verification. The canonical stream is the
// MAR bytes covered by the signature with every raw signature payload removed.
using MarSignatureVerifier =
    std::function<bool(const MarSignature& signature,
                      const std::vector<std::uint8_t>& canonical_signed_stream)>;

struct DetectionOptions {
  // Algorithm identifiers accepted by this gateway deployment.
  std::set<std::uint32_t> allowed_algorithm_ids = {kAlgorithmIdRsaPkcs1Sha256};
  MarSignatureVerifier signature_verifier;
  bool verify_signatures = true;
  // When true and verify_signatures is enabled, a missing callback is a finding.
  bool require_signature_verifier = true;
  // Also treat paths differing only by ASCII case as normalized collisions.
  bool detect_case_insensitive_path_collisions = false;
};

struct DetectionReport {
  std::vector<Finding> findings;
  MarArchive archive;
  bool signature_verification_performed = false;
  std::size_t verified_signature_count = 0;

  bool hasCriticalFinding() const;
  bool hasCode(FindingCode code) const;
  const Finding* findCode(FindingCode code) const;
  bool isClean() const { return findings.empty(); }
  std::string toJson() const;
};

DetectionReport detectMar(const std::vector<std::uint8_t>& bytes,
                          const DetectionOptions& options = {});

DetectionReport detectMar(const std::uint8_t* bytes, std::size_t size,
                          const DetectionOptions& options = {});

// Builds the same canonical stream used by detectMar. Useful for signers and
// tests that need to produce an injected verification tag.
bool buildCanonicalSignedStream(const std::vector<std::uint8_t>& mar,
                                std::vector<std::uint8_t>& canonical_stream,
                                std::string* error = nullptr);

// Validates a MAR entry path and returns a lexical normalized relative path.
bool validateMarPath(const std::string& path, std::string* normalized_path,
                     FindingCode* code = nullptr);

bool checkedAddU64(std::uint64_t left, std::uint64_t right,
                   std::uint64_t* result);

std::string reportToJson(const DetectionReport& report);

}  // namespace mar_detector
