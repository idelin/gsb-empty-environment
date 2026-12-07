#include "mar_detector/mar_detector.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace mar_detector;

namespace {

using Bytes = std::vector<std::uint8_t>;

int g_check_count = 0;
int g_failure_count = 0;

void recordCheck(bool condition, const char* expression, const char* file,
                 int line) {
  ++g_check_count;
  if (!condition) {
    ++g_failure_count;
    std::cerr << "CHECK FAILED " << file << ':' << line << ": " << expression
              << '\n';
  }
}

#define CHECK(condition) \
  recordCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

void putU16(Bytes& output, std::uint16_t value) {
  output.push_back(static_cast<std::uint8_t>(value >> 8));
  output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void putU32(Bytes& output, std::uint32_t value) {
  output.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void putU64(Bytes& output, std::uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    output.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
  }
}

void patchU32(Bytes& output, std::size_t offset, std::uint32_t value) {
  output[offset] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
  output[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
  output[offset + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
  output[offset + 3] = static_cast<std::uint8_t>(value & 0xFFU);
}

void patchU64(Bytes& output, std::size_t offset, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    output[offset + i] =
        static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFFU);
  }
}

void appendBytes(Bytes& output, const std::string& value) {
  output.insert(output.end(), value.begin(), value.end());
}

void appendTlv16(Bytes& output, std::uint16_t tag, const std::string& value) {
  putU16(output, tag);
  putU16(output, static_cast<std::uint16_t>(value.size()));
  appendBytes(output, value);
}

std::uint64_t fnv1a64(const Bytes& data) {
  std::uint64_t hash = 0xcbf29ce484222325ULL;
  for (std::uint8_t byte : data) {
    hash ^= static_cast<std::uint64_t>(byte);
    hash *= 0x100000001b3ULL;
  }
  return hash;
}

Bytes fnvTag(const Bytes& stream) {
  Bytes tag;
  putU64(tag, fnv1a64(stream));
  return tag;
}

bool macSignatureVerifier(const MarSignature& signature,
                         const Bytes& canonical_stream) {
  const Bytes expected = fnvTag(canonical_stream);
  if (signature.signature.size() != expected.size()) {
    return false;
  }
  return std::equal(signature.signature.begin(), signature.signature.end(),
                     expected.begin());
}

struct FileSpec {
  std::string path;
  std::string content;
  std::uint32_t flags = 0100644;
};

struct EntryLayout {
  std::string path;
  std::size_t offset_field = 0;
  std::size_t length_field = 0;
  std::size_t flags_field = 0;
  std::size_t path_offset = 0;
  std::uint64_t dataOffset = 0;
  std::uint64_t length = 0;
};

struct BuiltMar {
  Bytes bytes;
  std::vector<EntryLayout> entries;
  std::size_t section_start = 0;
  std::size_t section_length_field = 0;
  std::size_t section_payload_offset = 0;
  std::size_t index_offset = 0;
  std::size_t index_length_field = 0;
  std::size_t sig_count_offset = 0;
  std::size_t sig_payload_offset = 0;
  std::size_t total_size = 0;
};

struct BuildConfig {
  std::uint32_t algorithm = kAlgorithmIdRsaPkcs1Sha256;
  std::uint32_t signature_count = 1;
  std::uint32_t signature_length = 8;
  bool mac_signature = false;
};

BuiltMar buildMar(const std::vector<FileSpec>& files, BuildConfig config) {
  BuiltMar result;
  Bytes& mar = result.bytes;
  mar.resize(kMarHeaderSize);
  std::copy(kMarMagic, kMarMagic + 4, mar.begin());

  result.sig_count_offset = mar.size();
  putU32(mar, config.signature_count);
  for (std::uint32_t signature_index = 0;
       signature_index < config.signature_count; ++signature_index) {
    putU32(mar, config.algorithm);
    putU32(mar, config.signature_length);
    result.sig_payload_offset = mar.size();
    mar.insert(mar.end(), config.signature_length, 0);
  }

  Bytes tlv;
  appendTlv16(tlv, 1, "gateway-channel");
  appendTlv16(tlv, 2, "2026.12.8");

  putU32(mar, 1);
  result.section_start = mar.size();
  result.section_length_field = mar.size();
  putU32(mar, static_cast<std::uint32_t>(8 + tlv.size()));
  putU32(mar, kProductInfoBlockId);
  result.section_payload_offset = mar.size();
  mar.insert(mar.end(), tlv.begin(), tlv.end());

  for (const FileSpec& file : files) {
    EntryLayout entry;
    entry.path = file.path;
    entry.dataOffset = mar.size();
    entry.length = file.content.size();
    appendBytes(mar, file.content);
    result.entries.push_back(entry);
  }

  Bytes index_body;
  for (std::size_t index = 0; index < files.size(); ++index) {
    EntryLayout& entry = result.entries[index];
    const FileSpec& file = files[index];

    entry.offset_field = index_body.size();
    putU32(index_body, static_cast<std::uint32_t>(entry.dataOffset));
    entry.length_field = index_body.size();
    putU32(index_body, static_cast<std::uint32_t>(entry.length));
    entry.flags_field = index_body.size();
    putU32(index_body, file.flags);
    entry.path_offset = index_body.size();
    appendBytes(index_body, file.path);
    index_body.push_back(0);
  }

  result.index_offset = mar.size();
  result.index_length_field = mar.size();
  putU32(mar, static_cast<std::uint32_t>(index_body.size()));
  const std::size_t index_body_start = mar.size();
  mar.insert(mar.end(), index_body.begin(), index_body.end());

  for (EntryLayout& entry : result.entries) {
    entry.offset_field += index_body_start;
    entry.length_field += index_body_start;
    entry.flags_field += index_body_start;
    entry.path_offset += index_body_start;
  }

  result.total_size = mar.size();
  patchU32(mar, 4, static_cast<std::uint32_t>(result.index_offset));
  patchU64(mar, 8, result.total_size);

  if (config.mac_signature) {
    Bytes canonical;
    std::string error;
    if (!buildCanonicalSignedStream(mar, canonical, &error)) {
      std::cerr << "test builder canonical stream failed: " << error << '\n';
      std::abort();
    }
    const Bytes tag = fnvTag(canonical);
    if (tag.size() != config.signature_length ||
        result.sig_payload_offset + tag.size() > mar.size()) {
      std::cerr << "test signature tag does not fit placeholder\n";
      std::abort();
    }
    std::copy(tag.begin(), tag.end(), mar.begin() + result.sig_payload_offset);
  }

  return result;
}

DetectionOptions structuralOptions() {
  DetectionOptions options;
  options.verify_signatures = false;
  return options;
}

DetectionOptions macOptions() {
  DetectionOptions options;
  options.allowed_algorithm_ids = {kAlgorithmIdRsaPkcs1Sha256};
  options.signature_verifier = macSignatureVerifier;
  return options;
}

void printReportIfFailed(const DetectionReport& report) {
  if (!report.isClean()) {
    std::cerr << report.toJson() << '\n';
  }
}

void testValidSignedArchive() {
  BuildConfig signed_config;
  signed_config.mac_signature = true;
  const BuiltMar archive = buildMar(
      {{"manifest.txt", "manifest contents"}, {"assets/app.bin", "binary-data"}},
      signed_config);

  const DetectionReport report = detectMar(archive.bytes, macOptions());
  printReportIfFailed(report);
  CHECK(report.isClean());
  CHECK(report.archive.canonical_stream_built);
  CHECK(report.verified_signature_count == 1U);
  CHECK(report.archive.signatures.size() == 1U);
  CHECK(report.archive.signatures[0].verified);
  CHECK(report.archive.canonical_signed_stream.size() ==
        archive.bytes.size() - 8U);
  CHECK(report.archive.additional_sections.size() == 1U);
  CHECK(report.archive.additional_sections[0].product_version == "2026.12.8");
  CHECK(report.archive.entries.size() == 2U);
  CHECK(report.toJson().find("\"safe\":true") != std::string::npos);
}

void testSignatureCoverageTamper() {
  BuildConfig signed_config;
  signed_config.mac_signature = true;
  BuiltMar archive =
      buildMar({{"payload.txt", "original-bytes"}}, signed_config);
  const DetectionReport valid = detectMar(archive.bytes, macOptions());
  CHECK(valid.isClean());
  const Bytes original_stream = valid.archive.canonical_signed_stream;

  Bytes tampered = archive.bytes;
  tampered[archive.entries[0].dataOffset] ^= 0x01U;

  const DetectionReport report = detectMar(tampered, macOptions());
  CHECK(report.hasCode(FindingCode::SignatureVerificationFailed));
  CHECK(!report.isClean());

  Bytes tampered_stream;
  CHECK(buildCanonicalSignedStream(tampered, tampered_stream));
  CHECK(tampered_stream != original_stream);
  CHECK(std::search(tampered_stream.begin(), tampered_stream.end(),
                    tampered.begin() + archive.entries[0].dataOffset,
                    tampered.begin() + archive.entries[0].dataOffset +
                        archive.entries[0].length) != tampered_stream.end());
}

void testSignaturePayloadExclusion() {
  BuildConfig signed_config;
  signed_config.mac_signature = true;
  const BuiltMar archive =
      buildMar({{"payload.txt", "original-bytes"}}, signed_config);
  const DetectionReport valid = detectMar(archive.bytes, macOptions());
  CHECK(valid.isClean());

  Bytes captured_stream;
  DetectionOptions capture_options;
  capture_options.signature_verifier =
      [&](const MarSignature&, const Bytes& stream) {
        captured_stream = stream;
        return true;
      };
  const DetectionReport captured = detectMar(archive.bytes, capture_options);
  CHECK(captured.isClean());
  CHECK(captured_stream == valid.archive.canonical_signed_stream);
  CHECK(captured_stream.size() == archive.bytes.size() - 8U);

  Bytes payload_tampered = archive.bytes;
  payload_tampered[archive.sig_payload_offset] ^= 0xFFU;
  Bytes second_stream;
  DetectionOptions second_options;
  second_options.signature_verifier =
      [&](const MarSignature&, const Bytes& stream) {
        second_stream = stream;
        return true;
      };
  const DetectionReport second = detectMar(payload_tampered, second_options);
  CHECK(second.isClean());
  CHECK(second_stream == captured_stream);
}

void testVerifierExceptionIsReported() {
  const BuiltMar archive = buildMar({{"a.txt", "a"}}, {});
  DetectionOptions options;
  options.signature_verifier = [](const MarSignature&, const Bytes&) -> bool {
    throw std::runtime_error("crypto backend unavailable");
  };
  const DetectionReport report = detectMar(archive.bytes, options);
  CHECK(report.hasCode(FindingCode::SignatureVerifierError));
}

void testEntryDataRangeOverlap() {
  BuiltMar archive = buildMar({{"a.txt", "AAAA"}, {"b.txt", "BBBBBB"}}, {});
  patchU32(archive.bytes, archive.entries[1].offset_field,
           static_cast<std::uint32_t>(archive.entries[0].dataOffset + 1));

  const DetectionReport report = detectMar(archive.bytes, structuralOptions());
  const Finding* overlap = report.findCode(FindingCode::DataRangeOverlap);
  CHECK(overlap != nullptr);
  CHECK(overlap != nullptr && overlap->path == "a.txt");
  CHECK(overlap != nullptr && overlap->related_path == "b.txt");
  CHECK(overlap != nullptr && overlap->message.find("b.txt") !=
                             std::string::npos);
  CHECK(report.toJson().find("DATA_RANGE_OVERLAP") != std::string::npos);
}

void testStructuralRangeOverlaps() {
  for (int kind = 0; kind < 4; ++kind) {
    BuiltMar archive = buildMar({{"data.bin", "01234567"}}, {});
    std::uint64_t overlap_offset = 0;
    std::uint32_t overlap_length = 8;
    FindingCode expected = FindingCode::Unknown;

    if (kind == 0) {
      overlap_offset = 0;
      overlap_length = 16;
      expected = FindingCode::DataRangeOverlapsHeader;
    } else if (kind == 1) {
      overlap_offset = 16;
      overlap_length = 4;
      expected = FindingCode::DataRangeOverlapsSignatureBlock;
    } else if (kind == 2) {
      overlap_offset = archive.section_start;
      overlap_length = 8;
      expected = FindingCode::DataRangeOverlapsAdditionalSections;
    } else {
      overlap_offset = archive.index_offset;
      overlap_length = 4;
      expected = FindingCode::DataRangeOverlapsIndexBlock;
    }

    patchU32(archive.bytes, archive.entries[0].offset_field,
             static_cast<std::uint32_t>(overlap_offset));
    patchU32(archive.bytes, archive.entries[0].length_field, overlap_length);

    const DetectionReport report = detectMar(archive.bytes, structuralOptions());
    CHECK(report.hasCode(expected));
  }
}

void testDeclaredSizeMismatch() {
  BuiltMar enlarged_declaration = buildMar({{"a.txt", "abc"}}, {});
  patchU64(enlarged_declaration.bytes, 8, enlarged_declaration.total_size + 1);
  const DetectionReport first =
      detectMar(enlarged_declaration.bytes, structuralOptions());
  CHECK(first.hasCode(FindingCode::DeclaredSizeMismatch));

  BuiltMar appended_bytes = buildMar({{"a.txt", "abc"}}, {});
  appended_bytes.bytes.push_back(0x90U);
  const DetectionReport second =
      detectMar(appended_bytes.bytes, structuralOptions());
  CHECK(second.hasCode(FindingCode::DeclaredSizeMismatch));
}

void testIndexAndItemRangeBounds() {
  BuiltMar bad_index_offset = buildMar({{"a.txt", "abc"}}, {});
  patchU32(bad_index_offset.bytes, 4, 0xFFFFFFFFU);
  const DetectionReport offset_report =
      detectMar(bad_index_offset.bytes, structuralOptions());
  CHECK(offset_report.hasCode(FindingCode::IndexOffsetOutOfBounds));

  BuiltMar bad_index_length = buildMar({{"a.txt", "abc"}}, {});
  patchU32(bad_index_length.bytes, bad_index_length.index_length_field,
           0xFFFFFFFFU);
  const DetectionReport length_report =
      detectMar(bad_index_length.bytes, structuralOptions());
  CHECK(length_report.hasCode(FindingCode::IndexLengthTruncated));

  BuiltMar wrapped_item = buildMar({{"a.txt", "abc"}}, {});
  patchU32(wrapped_item.bytes, wrapped_item.entries[0].offset_field,
           0xFFFFFFFFU);
  patchU32(wrapped_item.bytes, wrapped_item.entries[0].length_field,
           0xFFFFFFFFU);
  const DetectionReport item_report =
      detectMar(wrapped_item.bytes, structuralOptions());
  CHECK(item_report.hasCode(FindingCode::ItemRangeOutOfBounds));

  std::uint64_t result = 0;
  CHECK(!checkedAddU64(std::numeric_limits<std::uint64_t>::max(), 1, &result));
  CHECK(checkedAddU64(1, 2, &result) && result == 3U);
}

void testAdditionalSectionUnderflow() {
  BuiltMar archive = buildMar({{"a.txt", "abc"}}, {});
  patchU32(archive.bytes, archive.section_length_field, 4);
  const DetectionReport report = detectMar(archive.bytes, structuralOptions());
  CHECK(report.hasCode(FindingCode::AdditionalSectionLengthUnderflow));
}

void testSignaturePolicy() {
  BuildConfig zero_config;
  zero_config.signature_count = 0;
  const BuiltMar unsigned_archive = buildMar({{"a.txt", "abc"}}, zero_config);
  const DetectionReport unsigned_report =
      detectMar(unsigned_archive.bytes, structuralOptions());
  CHECK(unsigned_report.hasCode(FindingCode::SignatureCountZero));

  BuildConfig bad_algorithm_config;
  bad_algorithm_config.algorithm = 0xDEADBEEFU;
  const BuiltMar bad_algorithm =
      buildMar({{"a.txt", "abc"}}, bad_algorithm_config);
  DetectionOptions options = structuralOptions();
  options.allowed_algorithm_ids = {kAlgorithmIdRsaPkcs1Sha256};
  const DetectionReport algorithm_report =
      detectMar(bad_algorithm.bytes, options);
  CHECK(algorithm_report.hasCode(FindingCode::SignatureAlgorithmUnauthorized));
}

void expectPathCode(const std::vector<FileSpec>& files, FindingCode expected) {
  const BuiltMar archive = buildMar(files, {});
  const DetectionReport report = detectMar(archive.bytes, structuralOptions());
  CHECK(report.hasCode(expected));
}

void testPathSecurity() {
  expectPathCode({{"/etc/passwd", "x"}}, FindingCode::PathAbsolute);
  expectPathCode({{"../evil.sh", "x"}}, FindingCode::PathTraversal);
  expectPathCode({{"a/../../evil", "x"}}, FindingCode::PathTraversal);
  expectPathCode({{"..\\evil.exe", "x"}}, FindingCode::PathTraversal);
  expectPathCode({{"C:\\Windows\\system32\\evil.exe", "x"}},
                 FindingCode::PathAbsolute);

  const std::string embedded_nul =
      std::string("safe.txt\0../../evil", sizeof("safe.txt\0../../evil") - 1);
  std::string normalized;
  FindingCode code = FindingCode::Unknown;
  CHECK(!validateMarPath(embedded_nul, &normalized, &code));
  CHECK(code == FindingCode::PathEmbeddedNul);

  const BuiltMar smuggling_archive = buildMar({{embedded_nul, "x"}}, {});
  const DetectionReport smuggling_report =
      detectMar(smuggling_archive.bytes, structuralOptions());
  CHECK(smuggling_report.hasCode(FindingCode::PathEmbeddedNul));
  CHECK(smuggling_report.hasCode(FindingCode::PathTraversal));

  const BuiltMar duplicate_archive =
      buildMar({{"assets/./app.bin", "one"}, {"assets//app.bin", "two"}}, {});
  const DetectionReport duplicate_report =
      detectMar(duplicate_archive.bytes, structuralOptions());
  CHECK(duplicate_report.hasCode(FindingCode::DuplicateNormalizedPath));

  const BuiltMar safe_archive =
      buildMar({{"manifest.json", "{}"}, {"assets/img/logo.png", "PNG"}}, {});
  const DetectionReport safe_report =
      detectMar(safe_archive.bytes, structuralOptions());
  printReportIfFailed(safe_report);
  CHECK(safe_report.isClean());
}

void testJsonReportStructure() {
  const BuiltMar archive = buildMar({{"../evil", "x"}}, {});
  const DetectionReport report = detectMar(archive.bytes, structuralOptions());
  const std::string json = report.toJson();
  CHECK(json.find("\"code\":\"PATH_TRAVERSAL\"") != std::string::npos);
  CHECK(json.find("\"path\":\"../evil\"") != std::string::npos);
  CHECK(json.size() >= 2U);
  CHECK(json[json.size() - 1] == '}');
  CHECK(json[json.size() - 2] == '}');
}

}  // namespace

int main() {
  testValidSignedArchive();
  testSignatureCoverageTamper();
  testSignaturePayloadExclusion();
  testVerifierExceptionIsReported();
  testEntryDataRangeOverlap();
  testStructuralRangeOverlaps();
  testDeclaredSizeMismatch();
  testIndexAndItemRangeBounds();
  testAdditionalSectionUnderflow();
  testSignaturePolicy();
  testPathSecurity();
  testJsonReportStructure();

  std::cout << "mar_detector unit tests: " << g_check_count << " checks, "
            << g_failure_count << " failures\n";
  return g_failure_count == 0 ? 0 : 1;
}
