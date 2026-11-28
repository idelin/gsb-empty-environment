#include "rar5guard/rar5_guard.h"

#include <array>
#include <istream>
#include <unordered_map>

namespace rar5guard {

namespace {

// RAR5 block types.
constexpr std::uint64_t kBlockMain = 1;
constexpr std::uint64_t kBlockFile = 2;
constexpr std::uint64_t kBlockService = 3;
constexpr std::uint64_t kBlockEncryption = 4;
constexpr std::uint64_t kBlockEnd = 5;

// Common header flags.
constexpr std::uint64_t kHeaderExtraArea = 0x01;
constexpr std::uint64_t kHeaderDataArea = 0x02;
constexpr std::uint64_t kHeaderKnownFlags = 0x03;

// File header flags.
constexpr std::uint64_t kFileDirectory = 0x01;
constexpr std::uint64_t kFileCrc32 = 0x04;
constexpr std::uint64_t kFileEncrypted = 0x40;

// Extra area record types.
constexpr std::uint64_t kExtraRedir = 0x05;

// REDIR flags.
constexpr std::uint64_t kRedirNamePresent = 0x01;
constexpr std::uint64_t kRedirNameUnicode = 0x02;
constexpr std::uint64_t kRedirKnownFlags = 0x03;

constexpr int kMaxVintBytes = 10;
constexpr int kMaxLinkExpansions = 128;

class ParseError {
 public:
  explicit ParseError(AuditStatus status) : status_(status) {}
  AuditStatus status() const { return status_; }

 private:
  AuditStatus status_;
};

class Cursor {
 public:
  Cursor(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  std::size_t pos() const { return pos_; }
  std::size_t remaining() const { return size_ - pos_; }
  bool eof() const { return pos_ == size_; }

  void seek(std::size_t pos) {
    if (pos > size_) throw ParseError(AuditStatus::kTruncated);
    pos_ = pos;
  }

  std::uint8_t u8() {
    if (pos_ >= size_) throw ParseError(AuditStatus::kTruncated);
    return data_[pos_++];
  }

  std::uint32_t u32le() {
    if (remaining() < 4) throw ParseError(AuditStatus::kTruncated);
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      value |= static_cast<std::uint32_t>(data_[pos_++]) << (8 * i);
    }
    return value;
  }

  const std::uint8_t* take(std::size_t count) {
    if (count > remaining()) throw ParseError(AuditStatus::kTruncated);
    const std::uint8_t* result = data_ + pos_;
    pos_ += count;
    return result;
  }

  struct Vint {
    std::uint64_t value;
    std::size_t raw_size;
  };

  // Strict RAR5 VINT: up to 10 bytes, 7 little-endian data bits per byte,
  // high bit is the continuation flag.
  Vint vint(bool require_canonical) {
    const std::size_t start = pos_;
    std::uint64_t value = 0;
    for (int i = 0; i < kMaxVintBytes; ++i) {
      std::uint8_t byte;
      try {
        byte = u8();
      } catch (const ParseError&) {
        throw ParseError(AuditStatus::kVintTruncated);
      }
      if (i == kMaxVintBytes - 1) {
        // The 10th byte only carries bit 63. A continuation bit would demand
        // an 11th byte, which RAR5 VINTs must never use.
        if ((byte & 0x80U) != 0) {
          throw ParseError(AuditStatus::kVintTooLong);
        }
        if (byte > 1) {
          throw ParseError(AuditStatus::kVintOverflow);
        }
        if (byte == 0 && require_canonical) {
          throw ParseError(AuditStatus::kVintNotCanonical);
        }
        value |= static_cast<std::uint64_t>(byte) << 63;
        return Vint{value, pos_ - start};
      } else {
        value |= static_cast<std::uint64_t>(byte & 0x7FU) << (7 * i);
        if ((byte & 0x80U) == 0) {
          if (i > 0 && (byte & 0x7FU) == 0 && require_canonical) {
            throw ParseError(AuditStatus::kVintNotCanonical);
          }
          return Vint{value, pos_ - start};
        }
      }
    }
    throw ParseError(AuditStatus::kVintTooLong);
  }

 private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t pos_ = 0;
};

bool IsAsciiAlpha(char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool IsControlChar(char ch) {
  const auto uc = static_cast<unsigned char>(ch);
  return uc < 0x20U || uc == 0x7FU;
}

std::vector<std::string> SplitComponents(const std::string& path) {
  std::vector<std::string> parts;
  std::string current;
  for (char ch : path) {
    if (ch == '/' || ch == '\\') {
      parts.push_back(current);
      current.clear();
    } else {
      current.push_back(ch);
    }
  }
  parts.push_back(current);
  return parts;
}

// Windows semantics: trailing spaces and dots are stripped from components.
std::string CanonicalComponent(std::string component) {
  while (!component.empty() &&
         (component.back() == ' ' || component.back() == '.')) {
    component.pop_back();
  }
  for (char& ch : component) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return component;
}

std::string JoinCanonical(const std::vector<std::string>& parts) {
  std::string result;
  for (const std::string& part : parts) {
    const std::string canon = CanonicalComponent(part);
    if (canon.empty()) continue;
    if (!result.empty()) result.push_back('/');
    result += canon;
  }
  return result;
}

// Reject absolute paths, control characters, ADS colons and ".." components.
AuditStatus ValidateEntryName(const std::string& name) {
  if (name.empty()) {
    return AuditStatus::kIllegalControlChar;
  }
  for (char ch : name) {
    if (IsControlChar(ch)) {
      return AuditStatus::kIllegalControlChar;
    }
  }
  if (name.front() == '/' || name.front() == '\\') {
    return AuditStatus::kAbsolutePath;
  }
  if (name.size() >= 2 && name[1] == ':' && IsAsciiAlpha(name[0])) {
    return AuditStatus::kAbsolutePath;
  }
  if (name.find(':') != std::string::npos) {
    return AuditStatus::kAdsInjection;
  }
  for (const std::string& part : SplitComponents(name)) {
    if (part == "..") {
      return AuditStatus::kPathTraversal;
    }
  }
  return AuditStatus::kOk;
}

// Lexically reduce a redirection target. Internal ".." components are allowed
// as long as the reduced path stays inside the extraction root.
AuditStatus ReduceTarget(const std::string& target,
                         std::vector<std::string>& reduced) {
  if (target.empty()) {
    return AuditStatus::kRedirMalformed;
  }
  for (char ch : target) {
    if (IsControlChar(ch)) {
      return AuditStatus::kRedirMalformed;
    }
  }
  if (target.front() == '/' || target.front() == '\\') {
    return AuditStatus::kAbsolutePath;
  }
  if (target.size() >= 2 && target[1] == ':' &&
      IsAsciiAlpha(target[0])) {
    return AuditStatus::kAbsolutePath;
  }
  if (target.find(':') != std::string::npos) {
    return AuditStatus::kAdsInjection;
  }
  for (const std::string& part : SplitComponents(target)) {
    if (part.empty() || part == ".") {
      continue;
    }
    if (part == "..") {
      if (reduced.empty()) {
        return AuditStatus::kRedirEscape;
      }
      reduced.pop_back();
    } else {
      reduced.push_back(part);
    }
  }
  return AuditStatus::kOk;
}

struct RedirRecord {
  RedirKind kind = RedirKind::kNone;
  std::string target;
};

class Auditor {
 public:
  explicit Auditor(const AuditPolicy& policy) : policy_(policy) {}

  AuditReport Run(const std::vector<std::uint8_t>& image) {
    AuditReport report;
    try {
      Parse(image, report);
      report.status = AuditStatus::kOk;
    } catch (const ParseError& error) {
      report.status = error.status();
      report.entries.clear();
    } catch (const std::exception&) {
      // Length/bad-alloc failures from oversized attacker-supplied sizes.
      report.status = AuditStatus::kTruncated;
      report.entries.clear();
    }
    return report;
  }

 private:
  AuditPolicy policy_;
  std::unordered_map<std::string, std::vector<std::string>> symlinks_;
  std::unordered_map<std::string, bool> canonical_names_;
  std::vector<std::string> pending_link_target_;
  RedirKind pending_link_kind_ = RedirKind::kNone;

  RedirRecord ParseRedir(const std::uint8_t* payload, std::size_t size) {
    Cursor cursor(payload, size);
    const auto redir_type =
        cursor.vint(policy_.require_canonical_vint).value;
    if (redir_type < 1 || redir_type > 5) {
      throw ParseError(AuditStatus::kRedirMalformed);
    }
    const auto flags = cursor.vint(policy_.require_canonical_vint).value;
    if ((flags & ~kRedirKnownFlags) != 0) {
      throw ParseError(AuditStatus::kRedirMalformed);
    }
    if ((flags & kRedirNameUnicode) != 0) {
      // Only raw byte target names are audited; a Unicode flag without the
      // companion name flag is a malformed record.
      if ((flags & kRedirNamePresent) == 0) {
        throw ParseError(AuditStatus::kRedirMalformed);
      }
    }
    RedirRecord record;
    record.kind = static_cast<RedirKind>(redir_type);
    if ((flags & kRedirNamePresent) != 0) {
      const auto name_len =
          cursor.vint(policy_.require_canonical_vint).value;
      if (name_len > cursor.remaining()) {
        throw ParseError(AuditStatus::kRedirMalformed);
      }
      const std::uint8_t* name =
          cursor.take(static_cast<std::size_t>(name_len));
      record.target.assign(reinterpret_cast<const char*>(name),
                           static_cast<std::size_t>(name_len));
    }
    if (!cursor.eof() || record.target.empty()) {
      throw ParseError(AuditStatus::kRedirMalformed);
    }
    return record;
  }

  RedirRecord ScanExtraArea(Cursor& area) {
    RedirRecord found;
    while (!area.eof()) {
      const auto record_type =
          area.vint(policy_.require_canonical_vint).value;
      const auto record_size =
          area.vint(policy_.require_canonical_vint).value;
      if (record_size > area.remaining()) {
        throw ParseError(AuditStatus::kExtraAreaMalformed);
      }
      const std::size_t payload_start = area.pos();
      if (record_type == kExtraRedir) {
        found = ParseRedir(
            area.take(static_cast<std::size_t>(record_size)),
            static_cast<std::size_t>(record_size));
      } else {
        area.seek(payload_start + static_cast<std::size_t>(record_size));
      }
    }
    return found;
  }

  void ValidateRedir(const RedirRecord& redir) {
    std::vector<std::string> reduced;
    const AuditStatus reduced_status = ReduceTarget(redir.target, reduced);
    if (reduced_status != AuditStatus::kOk) {
      throw ParseError(reduced_status);
    }
    if (redir.kind == RedirKind::kUnixSymlink ||
        redir.kind == RedirKind::kWindowsSymlink ||
        redir.kind == RedirKind::kWindowsJunction) {
      pending_link_target_ = reduced;
      pending_link_kind_ = redir.kind;
    }
  }

  // Expand directory symlink/junction prefixes so later entries cannot write
  // outside the extraction root through a previously created link.
  void ResolveWriteThroughLinks(std::vector<std::string>& components) {
    int expansions = 0;
    bool changed = true;
    while (changed) {
      changed = false;
      std::string prefix;
      for (std::size_t i = 0; i < components.size(); ++i) {
        const std::string canon = CanonicalComponent(components[i]);
        if (canon.empty()) {
          continue;
        }
        if (!prefix.empty()) prefix.push_back('/');
        prefix += canon;
        const auto link = symlinks_.find(prefix);
        if (link != symlinks_.end()) {
          if (++expansions > kMaxLinkExpansions) {
            throw ParseError(AuditStatus::kRedirEscape);
          }
          std::vector<std::string> next = link->second;
          next.insert(next.end(),
                      components.begin() +
                          static_cast<std::ptrdiff_t>(i + 1),
                      components.end());
          components = std::move(next);
          changed = true;
          break;
        }
      }
    }
  }

  struct FileFields {
    std::uint64_t file_flags = 0;
    std::uint64_t unpacked_size = 0;
    std::uint64_t compression_info = 0;
    std::uint32_t data_crc = 0;
    bool has_data_crc = false;
    std::string name;
  };

  FileFields ReadFileFields(Cursor& fixed) {
    FileFields fields;
    fields.file_flags =
        fixed.vint(policy_.require_canonical_vint).value;
    fields.unpacked_size =
        fixed.vint(policy_.require_canonical_vint).value;
    fixed.vint(policy_.require_canonical_vint);  // Attributes.
    if ((fields.file_flags & kFileCrc32) != 0) {
      fields.data_crc = fixed.u32le();
      fields.has_data_crc = true;
    }
    fields.compression_info =
        fixed.vint(policy_.require_canonical_vint).value;
    fixed.vint(policy_.require_canonical_vint);  // HostOS.
    const auto name_len =
        fixed.vint(policy_.require_canonical_vint).value;
    if (name_len > fixed.remaining()) {
      throw ParseError(AuditStatus::kTruncated);
    }
    const std::uint8_t* name =
        fixed.take(static_cast<std::size_t>(name_len));
    fields.name.assign(reinterpret_cast<const char*>(name),
                       static_cast<std::size_t>(name_len));
    return fields;
  }

  void ProcessEntry(const FileFields& fields, std::uint64_t data_size,
                    const RedirRecord& redir, AuditReport& report) {
    EntryInfo entry;
    entry.name = fields.name;
    entry.is_directory = (fields.file_flags & kFileDirectory) != 0;
    entry.unpacked_size = fields.unpacked_size;
    entry.data_size = data_size;
    const std::uint64_t method = (fields.compression_info >> 7) & 0x07;
    entry.stored = method == 0 &&
                   (fields.file_flags & kFileEncrypted) == 0;

    if (redir.kind != RedirKind::kNone) {
      ValidateRedir(redir);
      entry.redir = redir.kind;
      entry.redir_target = redir.target;
    }

    const AuditStatus name_status = ValidateEntryName(fields.name);
    if (name_status != AuditStatus::kOk) {
      throw ParseError(name_status);
    }

    std::vector<std::string> components = SplitComponents(fields.name);
    ResolveWriteThroughLinks(components);

    if (pending_link_kind_ != RedirKind::kNone) {
      const std::string link_key = JoinCanonical(components);
      if (link_key.empty()) {
        throw ParseError(AuditStatus::kRedirMalformed);
      }
      symlinks_[link_key] = pending_link_target_;
      pending_link_kind_ = RedirKind::kNone;
      pending_link_target_.clear();
    }

    const std::string canonical = JoinCanonical(components);
    if (canonical.empty()) {
      throw ParseError(AuditStatus::kIllegalControlChar);
    }
    if (canonical_names_.find(canonical) != canonical_names_.end()) {
      throw ParseError(AuditStatus::kAmbiguousName);
    }
    canonical_names_[canonical] = true;

    if (!entry.is_directory) {
      if (fields.unpacked_size >
          policy_.max_total_unpacked_bytes - report.total_unpacked) {
        throw ParseError(AuditStatus::kBombTotalExceeded);
      }
      report.total_unpacked += fields.unpacked_size;

      if (entry.stored && data_size != 0 &&
          policy_.max_compression_ratio != 0 &&
          fields.unpacked_size / policy_.max_compression_ratio > data_size) {
        throw ParseError(AuditStatus::kBombRatioExceeded);
      }
    }

    report.entries.push_back(entry);
  }

  void CheckStoredData(const FileFields& fields,
                       const std::vector<std::uint8_t>& image,
                       std::size_t data_offset, std::uint64_t data_size) {
    const std::uint64_t method = (fields.compression_info >> 7) & 0x07;
    if (!policy_.verify_stored_data_crc || method != 0 ||
        (fields.file_flags & kFileEncrypted) != 0 || !fields.has_data_crc) {
      return;
    }
    if (data_offset + data_size > image.size()) {
      throw ParseError(AuditStatus::kTruncated);
    }
    const std::uint32_t actual = Crc32(
        image.data() + data_offset, static_cast<std::size_t>(data_size));
    if (actual != fields.data_crc) {
      throw ParseError(AuditStatus::kDataCrcMismatch);
    }
  }

  void Parse(const std::vector<std::uint8_t>& image, AuditReport& report) {
    if (image.size() < kSignatureSize) {
      throw ParseError(AuditStatus::kTruncated);
    }
    for (std::size_t i = 0; i < kSignatureSize; ++i) {
      if (image[i] != kRar5Signature[i]) {
        throw ParseError(AuditStatus::kBadSignature);
      }
    }

    std::size_t offset = kSignatureSize;
    bool saw_end = false;
    while (offset < image.size()) {
      const std::size_t block_start = offset;
      Cursor block(image.data() + block_start, image.size() - block_start);
      const std::uint32_t stored_crc = block.u32le();
      const auto header_size_vint =
          block.vint(policy_.require_canonical_vint);
      const std::size_t header_size =
          static_cast<std::size_t>(header_size_vint.value);
      // Header region = HeaderSize VINT plus every remaining header byte.
      const std::size_t header_region =
          header_size_vint.raw_size + header_size;
      // Available bytes from the HeaderSize VINT onward (CRC already read).
      const std::size_t available_after_crc =
          image.size() - block_start - 4U;
      if (header_region > available_after_crc) {
        throw ParseError(AuditStatus::kTruncated);
      }
      const std::uint32_t actual_crc =
          Crc32(image.data() + block_start + 4, header_region);
      if (actual_crc != stored_crc) {
        throw ParseError(AuditStatus::kHeaderCrcMismatch);
      }

      // HeaderSize excludes its own VINT, so the header ends after
      // (current position + HeaderSize) bytes inside the block view.
      const std::size_t header_end = block.pos() + header_size;
      const auto header_type =
          block.vint(policy_.require_canonical_vint).value;
      if (header_type < kBlockMain || header_type > kBlockEnd) {
        throw ParseError(AuditStatus::kUnknownBlockType);
      }
      const auto header_flags =
          block.vint(policy_.require_canonical_vint).value;
      if ((header_flags & ~kHeaderKnownFlags) != 0) {
        throw ParseError(AuditStatus::kBadHeaderFlags);
      }

      std::uint64_t extra_area_size = 0;
      std::uint64_t data_size = 0;
      if ((header_flags & kHeaderExtraArea) != 0) {
        extra_area_size =
            block.vint(policy_.require_canonical_vint).value;
      }
      if ((header_flags & kHeaderDataArea) != 0) {
        data_size = block.vint(policy_.require_canonical_vint).value;
      }
      if (extra_area_size > header_end - block.pos()) {
        throw ParseError(AuditStatus::kExtraAreaOutOfRange);
      }
      const std::size_t fixed_end =
          header_end - static_cast<std::size_t>(extra_area_size);

      const std::size_t image_pos = block_start + header_end;
      if (data_size > image.size() - image_pos) {
        throw ParseError(AuditStatus::kDataSizeOverflow);
      }

      RedirRecord redir;
      if (extra_area_size != 0) {
        Cursor extra(image.data() + block_start + fixed_end,
                     static_cast<std::size_t>(extra_area_size));
        redir = ScanExtraArea(extra);
      }

      if (header_type == kBlockFile || header_type == kBlockService) {
        Cursor fixed(image.data() + block_start + block.pos(),
                     fixed_end - block.pos());
        const FileFields fields = ReadFileFields(fixed);
        ProcessEntry(fields, data_size, redir, report);
        if (header_type == kBlockFile) {
          CheckStoredData(fields, image, block_start + header_end,
                          data_size);
        }
      } else if (header_type == kBlockEncryption) {
        // Encryption headers carry no audited names; their extra area has
        // already been structurally walked above.
      }

      offset = image_pos + static_cast<std::size_t>(data_size);
      ++report.block_count;

      if (header_type == kBlockEnd) {
        saw_end = true;
        break;
      }
    }

    if (!saw_end) {
      throw ParseError(AuditStatus::kMissingEndOfArchive);
    }
  }

};

}  // namespace

AuditReport Audit(const std::vector<std::uint8_t>& data,
                  const AuditPolicy& policy) {
  Auditor auditor(policy);
  return auditor.Run(data);
}

AuditReport Audit(const std::uint8_t* data, std::size_t size,
                  const AuditPolicy& policy) {
  if (data == nullptr && size != 0) {
    AuditReport report;
    report.status = AuditStatus::kTruncated;
    return report;
  }
  std::vector<std::uint8_t> image(data, data + size);
  return Audit(image, policy);
}

AuditReport Audit(std::istream& input, const AuditPolicy& policy) {
  constexpr std::size_t kChunkSize = 8192;
  std::vector<std::uint8_t> image;
  std::array<std::uint8_t, kChunkSize> chunk{};
  while (input) {
    input.read(reinterpret_cast<char*>(chunk.data()),
               static_cast<std::streamsize>(chunk.size()));
    const std::streamsize got = input.gcount();
    if (got > 0) {
      image.insert(image.end(), chunk.begin(),
                   chunk.begin() + got);
    }
  }
  return Audit(image, policy);
}

}  // namespace rar5guard
