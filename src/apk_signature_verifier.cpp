#include "apk_signature_verifier.h"

#include "sha256.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>

namespace apkguard {
namespace {

constexpr std::uint32_t kLocalFileHeaderSignature = 0x04034b50U;
constexpr std::uint32_t kCentralDirectorySignature = 0x02014b50U;
constexpr std::uint32_t kEocdSignature = 0x06054b50U;
constexpr std::uint32_t kZip64EocdLocatorSignature = 0x07064b50U;
constexpr std::uint32_t kDataDescriptorSignature = 0x08074b50U;

constexpr std::uint32_t kV2SignatureBlockId = 0x7109871aU;
constexpr std::uint32_t kV3SignatureBlockId = 0xf05368c0U;
constexpr std::uint32_t kV3RollbackProtectionAttributeId = 0x3ba06f8cU;

constexpr std::uint64_t kDigestChunkSize = 1048576U;
constexpr std::uint16_t kEocdHeaderSize = 22U;
constexpr std::size_t kMaxZipCommentSize = 65535U;
constexpr std::size_t kLocalFileHeaderSize = 30U;
constexpr std::size_t kCentralDirectoryHeaderSize = 46U;
constexpr std::array<std::uint8_t, 16> kApkSigningBlockMagic = {
    'A', 'P', 'K', ' ', 'S', 'i', 'g', ' ',
    'B', 'l', 'o', 'c', 'k', ' ', '4', '2'};

struct Slice {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
};

class Reader {
 public:
  Reader() = default;
  Reader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
  explicit Reader(Slice slice) : data_(slice.data), size_(slice.size) {}

  std::size_t remaining() const { return size_ - offset_; }

  bool ReadBytes(std::size_t size, Slice& out) {
    if (size > remaining()) {
      return false;
    }
    out.data = data_ + offset_;
    out.size = size;
    offset_ += size;
    return true;
  }

  bool ReadU16(std::uint16_t& value) {
    Slice bytes;
    if (!ReadBytes(2, bytes)) {
      return false;
    }
    value = static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes.data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes.data[1])
                                   << 8U));
    return true;
  }

  bool ReadU32(std::uint32_t& value) {
    Slice bytes;
    if (!ReadBytes(4, bytes)) {
      return false;
    }
    value = static_cast<std::uint32_t>(bytes.data[0]) |
            (static_cast<std::uint32_t>(bytes.data[1]) << 8U) |
            (static_cast<std::uint32_t>(bytes.data[2]) << 16U) |
            (static_cast<std::uint32_t>(bytes.data[3]) << 24U);
    return true;
  }

  bool ReadU64(std::uint64_t& value) {
    Slice bytes;
    if (!ReadBytes(8, bytes)) {
      return false;
    }
    value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      value |= static_cast<std::uint64_t>(bytes.data[i]) << (i * 8U);
    }
    return true;
  }

  bool ReadLengthPrefixed(Slice& out) {
    std::uint32_t length = 0;
    if (!ReadU32(length)) {
      return false;
    }
    return ReadBytes(static_cast<std::size_t>(length), out);
  }

 private:
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
  std::size_t offset_ = 0;
};

struct Audit {
  VerificationResult result;

  bool Fail(VerificationError error, const char* message) {
    if (result.error == VerificationError::kNone) {
      result.error = error;
      result.message = message;
    }
    return false;
  }
};

bool ReadU16At(Slice data, std::size_t offset, std::uint16_t& value) {
  if (offset > data.size || data.size - offset < 2) {
    return false;
  }
  value = static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(data.data[offset]) |
      static_cast<std::uint16_t>(
          static_cast<std::uint16_t>(data.data[offset + 1]) << 8U));
  return true;
}

bool ReadU32At(Slice data, std::size_t offset, std::uint32_t& value) {
  if (offset > data.size || data.size - offset < 4) {
    return false;
  }
  value = static_cast<std::uint32_t>(data.data[offset]) |
          (static_cast<std::uint32_t>(data.data[offset + 1]) << 8U) |
          (static_cast<std::uint32_t>(data.data[offset + 2]) << 16U) |
          (static_cast<std::uint32_t>(data.data[offset + 3]) << 24U);
  return true;
}

bool ReadU64At(Slice data, std::size_t offset, std::uint64_t& value) {
  if (offset > data.size || data.size - offset < 8) {
    return false;
  }
  value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(data.data[offset + i]) << (i * 8U);
  }
  return true;
}

Slice Subslice(Slice data, std::size_t offset, std::size_t size) {
  Slice out;
  if (offset <= data.size && size <= data.size - offset) {
    out.data = data.data + offset;
    out.size = size;
  }
  return out;
}

bool EqualBytes(Slice lhs, Slice rhs) {
  return lhs.size == rhs.size &&
         (lhs.size == 0 || std::memcmp(lhs.data, rhs.data, lhs.size) == 0);
}

struct EocdInfo {
  std::size_t offset = 0;
  std::uint32_t central_directory_offset = 0;
  std::uint32_t central_directory_size = 0;
  std::uint16_t entry_count = 0;
};

bool LocateEocd(Slice file, EocdInfo& eocd, Audit& audit) {
  if (file.size < kEocdHeaderSize) {
    return audit.Fail(VerificationError::kInputTooSmall,
                      "file is too small to contain a ZIP EOCD");
  }

  const std::size_t lower_bound =
      file.size > (static_cast<std::size_t>(kEocdHeaderSize) +
                   kMaxZipCommentSize)
          ? file.size -
                (static_cast<std::size_t>(kEocdHeaderSize) + kMaxZipCommentSize)
          : 0;
  const std::size_t highest_possible = file.size - kEocdHeaderSize;
  std::size_t signature_count = 0;
  std::size_t exact_count = 0;
  std::size_t exact_offset = 0;

  for (std::size_t i = lower_bound; i <= highest_possible; ++i) {
    std::uint32_t signature = 0;
    if (!ReadU32At(file, i, signature) ||
        signature != kEocdSignature) {
      continue;
    }
    ++signature_count;
    std::uint16_t comment_length = 0;
    if (!ReadU16At(file, i + 20U, comment_length)) {
      continue;
    }
    const std::size_t bytes_after_header =
        file.size - i - static_cast<std::size_t>(kEocdHeaderSize);
    if (static_cast<std::size_t>(comment_length) == bytes_after_header) {
      ++exact_count;
      exact_offset = i;
    }
  }

  if (signature_count > 1) {
    return audit.Fail(VerificationError::kEocdAmbiguous,
                      "multiple EOCD signatures create ambiguous ZIP offsets");
  }
  if (signature_count == 0) {
    return audit.Fail(VerificationError::kEocdNotFound,
                      "ZIP EOCD signature was not found");
  }
  if (exact_count != 1) {
    return audit.Fail(VerificationError::kEocdTrailingData,
                      "EOCD comment length does not end at end of file");
  }

  Reader reader(file.data + exact_offset, file.size - exact_offset);
  std::uint32_t signature = 0;
  std::uint16_t disk_number = 0;
  std::uint16_t central_directory_disk = 0;
  std::uint16_t entries_on_disk = 0;
  std::uint16_t entries_total = 0;
  std::uint32_t central_directory_size = 0;
  std::uint32_t central_directory_offset = 0;
  std::uint16_t comment_length = 0;
  if (!reader.ReadU32(signature) || signature != kEocdSignature ||
      !reader.ReadU16(disk_number) || !reader.ReadU16(central_directory_disk) ||
      !reader.ReadU16(entries_on_disk) || !reader.ReadU16(entries_total) ||
      !reader.ReadU32(central_directory_size) ||
      !reader.ReadU32(central_directory_offset) ||
      !reader.ReadU16(comment_length)) {
    return audit.Fail(VerificationError::kInvalidEocd,
                      "truncated ZIP EOCD");
  }

  const bool has_zip64_sentinel =
      disk_number == 0xffffU || central_directory_disk == 0xffffU ||
      entries_on_disk == 0xffffU || entries_total == 0xffffU ||
      central_directory_size == 0xffffffffU ||
      central_directory_offset == 0xffffffffU;
  std::uint32_t zip64_locator_signature = 0;
  const bool has_zip64_locator =
      exact_offset >= 20U &&
      ReadU32At(file, exact_offset - 20U, zip64_locator_signature) &&
      zip64_locator_signature == kZip64EocdLocatorSignature;
  if (has_zip64_sentinel || has_zip64_locator) {
    return audit.Fail(VerificationError::kZip64NotAllowed,
                      "ZIP64 structures are not allowed in an APK");
  }

  if (disk_number != 0 || central_directory_disk != 0 ||
      entries_on_disk != entries_total || entries_total == 0) {
    return audit.Fail(VerificationError::kInvalidEocd,
                      "EOCD describes an invalid or empty ZIP archive");
  }
  if (static_cast<std::size_t>(comment_length) !=
      file.size - exact_offset - static_cast<std::size_t>(kEocdHeaderSize)) {
    return audit.Fail(VerificationError::kEocdTrailingData,
                      "EOCD comment does not consume the file tail");
  }
  if (central_directory_offset > exact_offset ||
      central_directory_size != exact_offset - central_directory_offset) {
    return audit.Fail(
        VerificationError::kInvalidEocd,
        "central directory size/offset does not terminate at EOCD");
  }
  if (central_directory_size == 0) {
    return audit.Fail(VerificationError::kInvalidEocd,
                      "central directory is empty");
  }

  eocd.offset = exact_offset;
  eocd.central_directory_offset = central_directory_offset;
  eocd.central_directory_size = central_directory_size;
  eocd.entry_count = entries_total;
  return true;
}

struct CentralDirectoryEntry {
  Slice name;
  std::size_t local_header_offset = 0;
  std::uint32_t compressed_size = 0;
  std::uint32_t uncompressed_size = 0;
  std::uint32_t crc32 = 0;
  std::uint16_t flags = 0;
  std::uint16_t method = 0;
};

bool ParseCentralDirectory(Slice cd, std::uint16_t expected_entries,
                           std::vector<CentralDirectoryEntry>& entries,
                           Audit& audit) {
  Reader reader(cd);
  while (reader.remaining() != 0) {
    if (reader.remaining() < kCentralDirectoryHeaderSize) {
      return audit.Fail(VerificationError::kInvalidCentralDirectory,
                        "truncated central directory header");
    }

    std::uint32_t signature = 0;
    std::uint16_t version_made_by = 0;
    std::uint16_t version_needed = 0;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint16_t mod_time = 0;
    std::uint16_t mod_date = 0;
    std::uint32_t crc32 = 0;
    std::uint32_t compressed_size = 0;
    std::uint32_t uncompressed_size = 0;
    std::uint16_t name_length = 0;
    std::uint16_t extra_length = 0;
    std::uint16_t comment_length = 0;
    std::uint16_t disk_start = 0;
    std::uint16_t internal_attributes = 0;
    std::uint32_t external_attributes = 0;
    std::uint32_t local_offset = 0;
    if (!reader.ReadU32(signature) || signature != kCentralDirectorySignature ||
        !reader.ReadU16(version_made_by) || !reader.ReadU16(version_needed) ||
        !reader.ReadU16(flags) || !reader.ReadU16(method) ||
        !reader.ReadU16(mod_time) || !reader.ReadU16(mod_date) ||
        !reader.ReadU32(crc32) || !reader.ReadU32(compressed_size) ||
        !reader.ReadU32(uncompressed_size) || !reader.ReadU16(name_length) ||
        !reader.ReadU16(extra_length) || !reader.ReadU16(comment_length) ||
        !reader.ReadU16(disk_start) ||
        !reader.ReadU16(internal_attributes) ||
        !reader.ReadU32(external_attributes) ||
        !reader.ReadU32(local_offset)) {
      return audit.Fail(VerificationError::kInvalidCentralDirectory,
                        "malformed central directory entry");
    }
    (void)version_made_by;
    (void)version_needed;
    (void)mod_time;
    (void)mod_date;
    (void)internal_attributes;
    (void)external_attributes;

    if (compressed_size == 0xffffffffU ||
        uncompressed_size == 0xffffffffU || local_offset == 0xffffffffU ||
        disk_start == 0xffffU) {
      return audit.Fail(VerificationError::kZip64NotAllowed,
                        "ZIP64 central directory entry is not allowed");
    }
    if (disk_start != 0 || name_length == 0) {
      return audit.Fail(VerificationError::kInvalidCentralDirectory,
                        "invalid central directory entry metadata");
    }

    const std::size_t variable_size =
        static_cast<std::size_t>(name_length) +
        static_cast<std::size_t>(extra_length) +
        static_cast<std::size_t>(comment_length);
    Slice variable;
    if (!reader.ReadBytes(variable_size, variable)) {
      return audit.Fail(VerificationError::kInvalidCentralDirectory,
                        "central directory entry exceeds directory bounds");
    }

    CentralDirectoryEntry entry;
    entry.name = Subslice(variable, 0, name_length);
    entry.local_header_offset = static_cast<std::size_t>(local_offset);
    entry.compressed_size = compressed_size;
    entry.uncompressed_size = uncompressed_size;
    entry.crc32 = crc32;
    entry.flags = flags;
    entry.method = method;
    entries.push_back(entry);
  }

  if (entries.size() != static_cast<std::size_t>(expected_entries)) {
    return audit.Fail(VerificationError::kInvalidCentralDirectory,
                      "central directory entry count does not match EOCD");
  }
  return true;
}

bool ValidateLocalFiles(Slice file,
                        const std::vector<CentralDirectoryEntry>& entries,
                        std::size_t& local_entries_end, Audit& audit) {
  std::uint32_t first_signature = 0;
  if (!ReadU32At(file, 0, first_signature) ||
      first_signature != kLocalFileHeaderSignature) {
    return audit.Fail(
        VerificationError::kJanusHeaderDetected,
        "file does not begin with a ZIP Local File Header (Janus prefix)");
  }

  std::vector<CentralDirectoryEntry> ordered = entries;
  std::sort(ordered.begin(), ordered.end(),
            [](const CentralDirectoryEntry& lhs,
               const CentralDirectoryEntry& rhs) {
              return lhs.local_header_offset < rhs.local_header_offset;
            });

  std::size_t expected_offset = 0;
  for (std::size_t index = 0; index < ordered.size(); ++index) {
    const CentralDirectoryEntry& entry = ordered[index];
    if (entry.local_header_offset != expected_offset) {
      if (index == 0 && entry.local_header_offset != 0) {
        return audit.Fail(
            VerificationError::kJanusHeaderDetected,
            "first indexed Local File Header is not at file offset zero");
      }
      return audit.Fail(VerificationError::kCentralDirectoryGap,
                        "unindexed gap or overlap in Local File Headers");
    }
    if (entry.local_header_offset > file.size ||
        file.size - entry.local_header_offset < kLocalFileHeaderSize) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "Local File Header is outside the file");
    }

    Reader reader(file.data + entry.local_header_offset,
                  file.size - entry.local_header_offset);
    std::uint32_t signature = 0;
    std::uint16_t version_needed = 0;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint16_t mod_time = 0;
    std::uint16_t mod_date = 0;
    std::uint32_t crc32 = 0;
    std::uint32_t compressed_size = 0;
    std::uint32_t uncompressed_size = 0;
    std::uint16_t name_length = 0;
    std::uint16_t extra_length = 0;
    if (!reader.ReadU32(signature) || signature != kLocalFileHeaderSignature ||
        !reader.ReadU16(version_needed) || !reader.ReadU16(flags) ||
        !reader.ReadU16(method) || !reader.ReadU16(mod_time) ||
        !reader.ReadU16(mod_date) || !reader.ReadU32(crc32) ||
        !reader.ReadU32(compressed_size) ||
        !reader.ReadU32(uncompressed_size) || !reader.ReadU16(name_length) ||
        !reader.ReadU16(extra_length)) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "truncated Local File Header");
    }
    (void)version_needed;
    (void)mod_time;
    (void)mod_date;

    if (compressed_size == 0xffffffffU || uncompressed_size == 0xffffffffU) {
      return audit.Fail(VerificationError::kZip64NotAllowed,
                        "ZIP64 Local File Header is not allowed");
    }
    if (flags != entry.flags || method != entry.method) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "local and central directory flags/method disagree");
    }

    const std::size_t variable_size =
        static_cast<std::size_t>(name_length) +
        static_cast<std::size_t>(extra_length);
    Slice variable;
    if (!reader.ReadBytes(variable_size, variable)) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "Local File Header exceeds file bounds");
    }
    const Slice local_name = Subslice(variable, 0, name_length);
    if (!EqualBytes(local_name, entry.name)) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "local and central directory filenames disagree");
    }

    const bool uses_data_descriptor = (flags & 0x0008U) != 0;
    if (!uses_data_descriptor) {
      if (compressed_size != entry.compressed_size ||
          uncompressed_size != entry.uncompressed_size ||
          crc32 != entry.crc32) {
        return audit.Fail(
            VerificationError::kLocalHeaderMismatch,
            "local and central directory sizes/CRC disagree");
      }
    } else {
      if ((compressed_size != 0 && compressed_size != entry.compressed_size) ||
          (uncompressed_size != 0 &&
           uncompressed_size != entry.uncompressed_size) ||
          (crc32 != 0 && crc32 != entry.crc32)) {
        return audit.Fail(
            VerificationError::kLocalHeaderMismatch,
            "local header and data descriptor metadata disagree");
      }
    }

    const std::size_t data_offset =
        entry.local_header_offset + kLocalFileHeaderSize + variable_size;
    if (data_offset > file.size ||
        static_cast<std::size_t>(entry.compressed_size) >
            file.size - data_offset) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "file data exceeds ZIP archive bounds");
    }
    std::size_t entry_end =
        data_offset + static_cast<std::size_t>(entry.compressed_size);

    if (uses_data_descriptor) {
      if (entry_end > file.size || file.size - entry_end < 12U) {
        return audit.Fail(VerificationError::kLocalHeaderMismatch,
                          "missing ZIP data descriptor");
      }
      std::uint32_t descriptor_signature = 0;
      const bool has_descriptor_signature =
          ReadU32At(file, entry_end, descriptor_signature) &&
          descriptor_signature == kDataDescriptorSignature;
      const std::size_t descriptor_size = has_descriptor_signature ? 16U : 12U;
      if (entry_end > file.size || file.size - entry_end < descriptor_size) {
        return audit.Fail(VerificationError::kLocalHeaderMismatch,
                          "truncated ZIP data descriptor");
      }
      const std::size_t field_offset =
          entry_end + (has_descriptor_signature ? 4U : 0U);
      std::uint32_t descriptor_crc = 0;
      std::uint32_t descriptor_compressed = 0;
      std::uint32_t descriptor_uncompressed = 0;
      if (!ReadU32At(file, field_offset, descriptor_crc) ||
          !ReadU32At(file, field_offset + 4U, descriptor_compressed) ||
          !ReadU32At(file, field_offset + 8U, descriptor_uncompressed) ||
          descriptor_crc != entry.crc32 ||
          descriptor_compressed != entry.compressed_size ||
          descriptor_uncompressed != entry.uncompressed_size) {
        return audit.Fail(VerificationError::kLocalHeaderMismatch,
                          "ZIP data descriptor disagrees with ZIP directory");
      }
      entry_end += descriptor_size;
    }

    if (entry_end > file.size) {
      return audit.Fail(VerificationError::kLocalHeaderMismatch,
                        "ZIP entry overlaps the central directory");
    }
    expected_offset = entry_end;
  }

  local_entries_end = expected_offset;
  return true;
}

struct SigningBlockInfo {
  std::size_t offset = 0;
  Slice v2_value;
  Slice v3_value;
  bool has_v2 = false;
  bool has_v3 = false;
};

bool LocateSigningBlock(Slice file, const EocdInfo& eocd,
                        std::size_t local_entries_end,
                        SigningBlockInfo& block, Audit& audit) {
  const std::size_t cd_offset =
      static_cast<std::size_t>(eocd.central_directory_offset);
  if (cd_offset < 24U) {
    return audit.Fail(VerificationError::kSigningBlockMissing,
                      "no room for an APK Signing Block before the ZIP directory");
  }

  const Slice magic = Subslice(file, cd_offset - 16U, 16U);
  if (magic.size != kApkSigningBlockMagic.size() ||
      std::memcmp(magic.data, kApkSigningBlockMagic.data(),
                  kApkSigningBlockMagic.size()) != 0) {
    return audit.Fail(VerificationError::kSigningBlockMissing,
                      "APK Signing Block magic is missing");
  }

  std::uint64_t trailing_size = 0;
  if (!ReadU64At(file, cd_offset - 24U, trailing_size)) {
    return audit.Fail(VerificationError::kSigningBlockOutOfBounds,
                      "truncated APK Signing Block footer");
  }
  if (trailing_size < 24U ||
      trailing_size > static_cast<std::uint64_t>(cd_offset) ||
      trailing_size > std::numeric_limits<std::uint64_t>::max() - 8U) {
    return audit.Fail(VerificationError::kSigningBlockOutOfBounds,
                      "APK Signing Block size is out of bounds");
  }
  const std::uint64_t total_size = trailing_size + 8U;
  if (total_size > static_cast<std::uint64_t>(cd_offset)) {
    return audit.Fail(VerificationError::kSigningBlockOutOfBounds,
                      "APK Signing Block extends before file start");
  }
  const std::size_t block_offset =
      cd_offset - static_cast<std::size_t>(total_size);
  std::uint64_t leading_size = 0;
  if (!ReadU64At(file, block_offset, leading_size)) {
    return audit.Fail(VerificationError::kSigningBlockOutOfBounds,
                      "truncated APK Signing Block leading size");
  }
  if (leading_size != trailing_size) {
    return audit.Fail(VerificationError::kSigningBlockSizeMismatch,
                      "APK Signing Block leading/trailing sizes differ");
  }
  if (block_offset < local_entries_end) {
    return audit.Fail(VerificationError::kSigningBlockOutOfBounds,
                      "APK Signing Block overlaps a ZIP entry");
  }
  if (block_offset > local_entries_end) {
    return audit.Fail(VerificationError::kCentralDirectoryGap,
                      "unindexed bytes exist between ZIP entries and "
                      "APK Signing Block");
  }

  const std::size_t pairs_offset = block_offset + 8U;
  const std::size_t pairs_end = cd_offset - 24U;
  if (pairs_offset > pairs_end) {
    return audit.Fail(VerificationError::kMalformedSigningBlock,
                      "APK Signing Block pair area is inverted");
  }

  Reader pairs(file.data + pairs_offset, pairs_end - pairs_offset);
  bool seen_v2 = false;
  bool seen_v3 = false;
  while (pairs.remaining() != 0) {
    if (pairs.remaining() < 12U) {
      return audit.Fail(VerificationError::kMalformedSigningBlock,
                        "truncated APK Signing Block pair header");
    }
    std::uint64_t pair_size = 0;
    std::uint32_t pair_id = 0;
    if (!pairs.ReadU64(pair_size) || !pairs.ReadU32(pair_id)) {
      return audit.Fail(VerificationError::kMalformedSigningBlock,
                        "truncated APK Signing Block pair");
    }
    if (pair_size < 4U ||
        pair_size - 4U > static_cast<std::uint64_t>(pairs.remaining())) {
      return audit.Fail(VerificationError::kMalformedSigningBlock,
                        "APK Signing Block pair length is invalid");
    }
    Slice value;
    if (!pairs.ReadBytes(static_cast<std::size_t>(pair_size - 4U), value)) {
      return audit.Fail(VerificationError::kMalformedSigningBlock,
                        "APK Signing Block pair value is truncated");
    }

    if (pair_id == kV2SignatureBlockId) {
      if (seen_v2) {
        return audit.Fail(VerificationError::kDuplicateSignatureBlockId,
                          "duplicate APK Signature Scheme v2 block ID");
      }
      seen_v2 = true;
      block.v2_value = value;
    } else if (pair_id == kV3SignatureBlockId) {
      if (seen_v3) {
        return audit.Fail(VerificationError::kDuplicateSignatureBlockId,
                          "duplicate APK Signature Scheme v3 block ID");
      }
      seen_v3 = true;
      block.v3_value = value;
    }
  }

  if (!seen_v2 && !seen_v3) {
    return audit.Fail(VerificationError::kMalformedSigningBlock,
                      "APK Signing Block contains no v2 or v3 signature");
  }

  block.offset = block_offset;
  block.has_v2 = seen_v2;
  block.has_v3 = seen_v3;
  return true;
}

bool IsSha256SignatureAlgorithm(std::uint32_t algorithm_id) {
  switch (algorithm_id) {
    case 0x0101U:  // RSA-PSS with SHA-256
    case 0x0103U:  // RSA PKCS#1 v1.5 with SHA-256
    case 0x0201U:  // ECDSA with SHA-256
    case 0x0301U:  // DSA with SHA-256
    case 0x0421U:  // verity RSA PKCS#1 v1.5 with SHA-256
    case 0x0423U:  // verity ECDSA with SHA-256
    case 0x0425U:  // verity DSA with SHA-256
      return true;
    default:
      return false;
  }
}

bool ConstantTimeEqual(const std::array<std::uint8_t, 32>& lhs,
                       Slice rhs) {
  if (rhs.size != lhs.size()) {
    return false;
  }
  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    difference = static_cast<std::uint8_t>(difference |
                                           (lhs[i] ^ rhs.data[i]));
  }
  return difference == 0;
}

bool ParseDigests(Slice digests,
                  const std::array<std::uint8_t, 32>& expected_digest,
                  Audit& audit) {
  Reader reader(digests);
  bool found_sha256 = false;
  std::vector<std::uint32_t> algorithms;
  while (reader.remaining() != 0) {
    Slice record;
    if (!reader.ReadLengthPrefixed(record)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "truncated signature digest record");
    }
    Reader record_reader(record);
    std::uint32_t algorithm_id = 0;
    Slice digest;
    if (!record_reader.ReadU32(algorithm_id) ||
        !record_reader.ReadLengthPrefixed(digest) ||
        record_reader.remaining() != 0) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "malformed signature digest record");
    }
    if (std::find(algorithms.begin(), algorithms.end(), algorithm_id) !=
        algorithms.end()) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "duplicate signature digest algorithm ID");
    }
    algorithms.push_back(algorithm_id);

    if (!IsSha256SignatureAlgorithm(algorithm_id)) {
      return audit.Fail(VerificationError::kUnsupportedDigestAlgorithm,
                        "only SHA-256 APK signature algorithms are supported");
    }
    if (!ConstantTimeEqual(expected_digest, digest)) {
      return audit.Fail(VerificationError::kDigestMismatch,
                        "APK content digest does not match signed_data");
    }
    found_sha256 = true;
  }
  if (!found_sha256) {
    return audit.Fail(VerificationError::kMalformedSignature,
                      "signer contains no content digest");
  }
  return true;
}

bool ParseCertificates(Slice certificates, Audit& audit) {
  Reader reader(certificates);
  std::size_t count = 0;
  while (reader.remaining() != 0) {
    Slice certificate;
    if (!reader.ReadLengthPrefixed(certificate) || certificate.size == 0) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "malformed signer certificate");
    }
    ++count;
  }
  if (count == 0) {
    return audit.Fail(VerificationError::kMalformedSignature,
                      "signer contains no certificate");
  }
  return true;
}

bool ParseAdditionalAttributes(Slice attributes, bool* has_v3_marker,
                               Audit& audit) {
  Reader reader(attributes);
  std::vector<std::uint32_t> ids;
  while (reader.remaining() != 0) {
    Slice attribute;
    if (!reader.ReadLengthPrefixed(attribute)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "truncated signer additional attribute");
    }
    Reader attribute_reader(attribute);
    std::uint32_t id = 0;
    if (!attribute_reader.ReadU32(id)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "additional attribute has no ID");
    }
    if (std::find(ids.begin(), ids.end(), id) != ids.end()) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "duplicate signer additional attribute ID");
    }
    ids.push_back(id);
    if (id == kV3RollbackProtectionAttributeId && has_v3_marker != nullptr) {
      *has_v3_marker = true;
    }
  }
  return true;
}

bool ParseSignatures(Slice signatures, Audit& audit) {
  Reader reader(signatures);
  std::vector<std::uint32_t> algorithms;
  std::size_t count = 0;
  while (reader.remaining() != 0) {
    Slice record;
    if (!reader.ReadLengthPrefixed(record)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "truncated signer signature record");
    }
    Reader record_reader(record);
    std::uint32_t algorithm_id = 0;
    Slice signature;
    if (!record_reader.ReadU32(algorithm_id) ||
        !record_reader.ReadLengthPrefixed(signature) ||
        record_reader.remaining() != 0 || signature.size == 0) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "malformed signer signature record");
    }
    if (std::find(algorithms.begin(), algorithms.end(), algorithm_id) !=
        algorithms.end()) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "duplicate signer signature algorithm ID");
    }
    algorithms.push_back(algorithm_id);
    ++count;
  }
  if (count == 0) {
    return audit.Fail(VerificationError::kMalformedSignature,
                      "signer contains no signatures");
  }
  return true;
}

bool ParseSchemeBlock(Slice block, bool is_v3,
                      const std::array<std::uint8_t, 32>& expected_digest,
                      bool* all_v2_have_stripping_marker,
                      std::size_t& signer_count, Audit& audit) {
  Reader block_reader(block);
  Slice signers;
  if (!block_reader.ReadLengthPrefixed(signers) ||
      block_reader.remaining() != 0) {
    return audit.Fail(VerificationError::kMalformedSignature,
                      "signature scheme block has invalid signer sequence");
  }

  Reader signers_reader(signers);
  std::size_t count = 0;
  while (signers_reader.remaining() != 0) {
    Slice signer;
    if (!signers_reader.ReadLengthPrefixed(signer) || signer.size == 0) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "malformed signature signer");
    }
    Reader signer_reader(signer);
    Slice signed_data;
    if (!signer_reader.ReadLengthPrefixed(signed_data)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "signer has no signed_data");
    }

    std::uint32_t outer_min_sdk = 0;
    std::uint32_t outer_max_sdk = 0;
    if (is_v3 && (!signer_reader.ReadU32(outer_min_sdk) ||
                  !signer_reader.ReadU32(outer_max_sdk))) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "v3 signer is missing its SDK range");
    }

    Slice signatures;
    Slice public_key;
    if (!signer_reader.ReadLengthPrefixed(signatures) ||
        !signer_reader.ReadLengthPrefixed(public_key) ||
        signer_reader.remaining() != 0 || public_key.size == 0) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "malformed signer signature/public-key fields");
    }

    Reader signed_data_reader(signed_data);
    Slice digests;
    Slice certificates;
    if (!signed_data_reader.ReadLengthPrefixed(digests) ||
        !signed_data_reader.ReadLengthPrefixed(certificates)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "signed_data is missing digests/certificates");
    }

    std::uint32_t inner_min_sdk = 0;
    std::uint32_t inner_max_sdk = 0;
    if (is_v3 &&
        (!signed_data_reader.ReadU32(inner_min_sdk) ||
         !signed_data_reader.ReadU32(inner_max_sdk))) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "v3 signed_data is missing its SDK range");
    }
    Slice attributes;
    if (!signed_data_reader.ReadLengthPrefixed(attributes) ||
        signed_data_reader.remaining() != 0) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "signed_data has a malformed attribute sequence");
    }
    if (is_v3 && (outer_min_sdk != inner_min_sdk ||
                  outer_max_sdk != inner_max_sdk)) {
      return audit.Fail(VerificationError::kMalformedSignature,
                        "v3 inner/outer SDK ranges disagree");
    }

    if (!ParseDigests(digests, expected_digest, audit) ||
        !ParseCertificates(certificates, audit) ||
        !ParseSignatures(signatures, audit)) {
      return false;
    }

    bool has_stripping_marker = false;
    if (!ParseAdditionalAttributes(attributes, &has_stripping_marker, audit)) {
      return false;
    }
    if (!is_v3 && all_v2_have_stripping_marker != nullptr &&
        !has_stripping_marker) {
      *all_v2_have_stripping_marker = false;
    }
    ++count;
  }

  if (count == 0) {
    return audit.Fail(VerificationError::kMalformedSignature,
                      "signature scheme block has no signers");
  }
  signer_count = count;
  return true;
}

std::uint64_t ChunkCount(std::uint64_t size) {
  return size / kDigestChunkSize +
         (size % kDigestChunkSize == 0 ? 0U : 1U);
}

void HashSection(Slice section, detail::Sha256& top) {
  std::size_t offset = 0;
  while (offset < section.size) {
    const std::size_t remaining = section.size - offset;
    const std::size_t chunk_size = static_cast<std::size_t>(
        std::min<std::uint64_t>(kDigestChunkSize,
                                static_cast<std::uint64_t>(remaining)));
    detail::Sha256 chunk;
    const std::uint8_t chunk_prefix = 0xa5U;
    std::array<std::uint8_t, 4> length_bytes = {
        static_cast<std::uint8_t>(chunk_size),
        static_cast<std::uint8_t>(chunk_size >> 8U),
        static_cast<std::uint8_t>(chunk_size >> 16U),
        static_cast<std::uint8_t>(chunk_size >> 24U)};
    chunk.Update(&chunk_prefix, 1);
    chunk.Update(length_bytes.data(), length_bytes.size());
    chunk.Update(section.data + offset, chunk_size);
    const std::array<std::uint8_t, 32> digest = chunk.Finish();
    top.Update(digest.data(), digest.size());
    offset += chunk_size;
  }
}

bool ComputeContentDigest(
    Slice file, const EocdInfo& eocd, std::size_t signing_block_offset,
    std::array<std::uint8_t, 32>& digest, Audit& audit) {
  const Slice section1 = Subslice(file, 0, signing_block_offset);
  const Slice section3 =
      Subslice(file, static_cast<std::size_t>(eocd.central_directory_offset),
               static_cast<std::size_t>(eocd.central_directory_size));
  const std::size_t section4_size = file.size - eocd.offset;
  if (section1.size != signing_block_offset || section3.size == 0 ||
      section4_size < kEocdHeaderSize) {
    return audit.Fail(VerificationError::kInvalidEocd,
                      "could not isolate APK digest sections");
  }
  std::vector<std::uint8_t> section4(
      file.data + eocd.offset, file.data + file.size);
  for (std::size_t i = 0; i < 4; ++i) {
    const std::uint32_t value =
        static_cast<std::uint32_t>(signing_block_offset);
    section4[16U + i] = static_cast<std::uint8_t>(value >> (i * 8U));
  }

  const std::uint64_t total_chunks64 =
      ChunkCount(static_cast<std::uint64_t>(section1.size)) +
      ChunkCount(static_cast<std::uint64_t>(section3.size)) +
      ChunkCount(static_cast<std::uint64_t>(section4.size()));
  if (total_chunks64 > std::numeric_limits<std::uint32_t>::max()) {
    return audit.Fail(VerificationError::kInvalidInput,
                      "APK has too many 1 MiB digest chunks");
  }
  const std::uint32_t total_chunks =
      static_cast<std::uint32_t>(total_chunks64);

  detail::Sha256 top;
  const std::uint8_t top_prefix = 0x5aU;
  const std::array<std::uint8_t, 4> count_bytes = {
      static_cast<std::uint8_t>(total_chunks),
      static_cast<std::uint8_t>(total_chunks >> 8U),
      static_cast<std::uint8_t>(total_chunks >> 16U),
      static_cast<std::uint8_t>(total_chunks >> 24U)};
  top.Update(&top_prefix, 1);
  top.Update(count_bytes.data(), count_bytes.size());
  HashSection(section1, top);
  HashSection(section3, top);
  HashSection(Slice{section4.data(), section4.size()}, top);
  digest = top.Finish();
  return true;
}

}  // namespace

VerificationResult VerifyApkSignatureV2V3(const std::uint8_t* data,
                                          std::size_t size) {
  Audit audit;
  if (data == nullptr && size != 0) {
    audit.Fail(VerificationError::kInvalidInput,
               "null APK buffer with a non-zero size");
    return audit.result;
  }
  if (size == 0) {
    audit.Fail(VerificationError::kInvalidInput, "APK buffer is empty");
    return audit.result;
  }

  const Slice file{data, size};
  EocdInfo eocd;
  if (!LocateEocd(file, eocd, audit)) {
    return audit.result;
  }
  const Slice central_directory =
      Subslice(file, static_cast<std::size_t>(eocd.central_directory_offset),
               static_cast<std::size_t>(eocd.central_directory_size));
  std::uint32_t cd_signature = 0;
  if (central_directory.size < 4U ||
      !ReadU32At(central_directory, 0, cd_signature) ||
      cd_signature != kCentralDirectorySignature) {
    audit.Fail(VerificationError::kInvalidCentralDirectory,
               "central directory does not start with its signature");
    return audit.result;
  }

  std::vector<CentralDirectoryEntry> entries;
  if (!ParseCentralDirectory(central_directory, eocd.entry_count, entries,
                             audit)) {
    return audit.result;
  }
  std::size_t local_entries_end = 0;
  if (!ValidateLocalFiles(file, entries, local_entries_end, audit)) {
    return audit.result;
  }

  SigningBlockInfo block;
  if (!LocateSigningBlock(file, eocd, local_entries_end, block, audit)) {
    return audit.result;
  }

  std::array<std::uint8_t, 32> content_digest{};
  if (!ComputeContentDigest(file, eocd, block.offset, content_digest, audit)) {
    return audit.result;
  }

  std::size_t signer_count = 0;
  bool v2_has_stripping_marker = true;
  if (block.has_v2) {
    std::size_t v2_signer_count = 0;
    if (!ParseSchemeBlock(block.v2_value, false, content_digest,
                          &v2_has_stripping_marker, v2_signer_count, audit)) {
      return audit.result;
    }
    signer_count += v2_signer_count;
  }
  if (block.has_v3) {
    std::size_t v3_signer_count = 0;
    if (!ParseSchemeBlock(block.v3_value, true, content_digest, nullptr,
                          v3_signer_count, audit)) {
      return audit.result;
    }
    signer_count += v3_signer_count;
  }

  if (block.has_v2 && !v2_has_stripping_marker) {
    audit.Fail(VerificationError::kV3StrippingAttributeMissing,
               "v2 signer is missing the 0x3ba06f8c anti-stripping attribute");
    return audit.result;
  }
  if (block.has_v2 && !block.has_v3) {
    audit.Fail(VerificationError::kV3SignatureStripped,
               "v2 signer attests to v3 but the v3 block is absent");
    return audit.result;
  }

  audit.result.content_digest = content_digest;
  audit.result.signing_block_offset =
      static_cast<std::uint64_t>(block.offset);
  audit.result.central_directory_offset =
      static_cast<std::uint64_t>(eocd.central_directory_offset);
  audit.result.eocd_offset = static_cast<std::uint64_t>(eocd.offset);
  audit.result.signer_count = signer_count;
  audit.result.has_v2_signature = block.has_v2;
  audit.result.has_v3_signature = block.has_v3;
  audit.result.message = "APK ZIP and v2/v3 signature structures are valid";
  return audit.result;
}

const char* VerificationErrorName(VerificationError error) noexcept {
  switch (error) {
    case VerificationError::kNone:
      return "none";
    case VerificationError::kInvalidInput:
      return "invalid_input";
    case VerificationError::kInputTooSmall:
      return "input_too_small";
    case VerificationError::kEocdNotFound:
      return "eocd_not_found";
    case VerificationError::kEocdTrailingData:
      return "eocd_trailing_data";
    case VerificationError::kEocdAmbiguous:
      return "eocd_ambiguous";
    case VerificationError::kZip64NotAllowed:
      return "zip64_not_allowed";
    case VerificationError::kInvalidEocd:
      return "invalid_eocd";
    case VerificationError::kInvalidCentralDirectory:
      return "invalid_central_directory";
    case VerificationError::kCentralDirectoryGap:
      return "central_directory_gap";
    case VerificationError::kLocalHeaderMismatch:
      return "local_header_mismatch";
    case VerificationError::kJanusHeaderDetected:
      return "janus_header_detected";
    case VerificationError::kSigningBlockMissing:
      return "signing_block_missing";
    case VerificationError::kSigningBlockSizeMismatch:
      return "signing_block_size_mismatch";
    case VerificationError::kSigningBlockOutOfBounds:
      return "signing_block_out_of_bounds";
    case VerificationError::kMalformedSigningBlock:
      return "malformed_signing_block";
    case VerificationError::kDuplicateSignatureBlockId:
      return "duplicate_signature_block_id";
    case VerificationError::kMalformedSignature:
      return "malformed_signature";
    case VerificationError::kUnsupportedDigestAlgorithm:
      return "unsupported_digest_algorithm";
    case VerificationError::kDigestMismatch:
      return "digest_mismatch";
    case VerificationError::kV3StrippingAttributeMissing:
      return "v3_stripping_attribute_missing";
    case VerificationError::kV3SignatureStripped:
      return "v3_signature_stripped";
  }
  return "unknown";
}

}  // namespace apkguard
