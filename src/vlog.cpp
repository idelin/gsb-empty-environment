#include "wiscdb/vlog.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "wiscdb/crc32c.h"

namespace wiscdb {
namespace {

constexpr std::size_t kFileNameDigits = 20U;
constexpr char kSegmentSuffix[] = ".vlog";

enum class IoResult {
  kOk,
  kEof,
  kError,
};

void StoreU16(std::uint8_t* out, std::uint16_t value) noexcept {
  out[0] = static_cast<std::uint8_t>(value & 0xFFU);
  out[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void StoreU32(std::uint8_t* out, std::uint32_t value) noexcept {
  out[0] = static_cast<std::uint8_t>(value & 0xFFU);
  out[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  out[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
  out[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void StoreU64(std::uint8_t* out, std::uint64_t value) noexcept {
  for (std::size_t i = 0U; i < 8U; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (i * 8U)) & 0xFFU);
  }
}

std::uint16_t LoadU16(const std::uint8_t* in) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(in[0]) |
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[1]) << 8U));
}

std::uint32_t LoadU32(const std::uint8_t* in) noexcept {
  return static_cast<std::uint32_t>(in[0]) |
         (static_cast<std::uint32_t>(in[1]) << 8U) |
         (static_cast<std::uint32_t>(in[2]) << 16U) |
         (static_cast<std::uint32_t>(in[3]) << 24U);
}

std::uint64_t LoadU64(const std::uint8_t* in) noexcept {
  std::uint64_t value = 0U;
  for (std::size_t i = 0U; i < 8U; ++i) {
    value |= static_cast<std::uint64_t>(in[i]) << (i * 8U);
  }
  return value;
}

bool OffTFromU64(std::uint64_t value, off_t* out) noexcept {
  const auto max_off = static_cast<std::uint64_t>(
      std::numeric_limits<off_t>::max());
  if (value > max_off) {
    return false;
  }
  *out = static_cast<off_t>(value);
  return true;
}

IoResult PreadAll(int fd, void* buffer, std::size_t size,
                  std::uint64_t offset) noexcept {
  auto* out = static_cast<std::uint8_t*>(buffer);
  std::size_t done = 0U;
  while (done < size) {
    off_t file_offset = 0;
    if (!OffTFromU64(offset + static_cast<std::uint64_t>(done),
                     &file_offset)) {
      return IoResult::kError;
    }
    const ssize_t result =
        ::pread(fd, out + done, size - done, file_offset);
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      return IoResult::kError;
    }
    if (result == 0) {
      return done == 0U ? IoResult::kEof : IoResult::kError;
    }
    done += static_cast<std::size_t>(result);
  }
  return IoResult::kOk;
}

IoResult PwriteAll(int fd, const void* buffer, std::size_t size,
                   std::uint64_t offset) noexcept {
  const auto* in = static_cast<const std::uint8_t*>(buffer);
  std::size_t done = 0U;
  while (done < size) {
    off_t file_offset = 0;
    if (!OffTFromU64(offset + static_cast<std::uint64_t>(done),
                     &file_offset)) {
      return IoResult::kError;
    }
    const ssize_t result =
        ::pwrite(fd, in + done, size - done, file_offset);
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      return IoResult::kError;
    }
    if (result == 0) {
      return IoResult::kError;
    }
    done += static_cast<std::size_t>(result);
  }
  return IoResult::kOk;
}

std::string IoMessage(const std::string& action, const std::string& path) {
  return action + " '" + path + "': " + std::strerror(errno);
}

std::string SegmentFileName(std::uint64_t file_id) {
  std::string digits = std::to_string(file_id);
  if (digits.size() < kFileNameDigits) {
    digits.insert(digits.begin(),
                  kFileNameDigits - digits.size(), static_cast<char>('0'));
  }
  return digits + kSegmentSuffix;
}

bool ParseSegmentFileName(std::string_view name, std::uint64_t* file_id) {
  const std::string_view suffix{kSegmentSuffix,
                                sizeof(kSegmentSuffix) - 1U};
  if (name.size() != kFileNameDigits + suffix.size()) {
    return false;
  }
  if (name.substr(kFileNameDigits) != suffix) {
    return false;
  }
  std::uint64_t parsed = 0U;
  const char* begin = name.data();
  const char* end = begin + static_cast<std::ptrdiff_t>(kFileNameDigits);
  const auto result = std::from_chars(begin, end, parsed, 10);
  if (result.ec != std::errc() || result.ptr != end) {
    return false;
  }
  *file_id = parsed;
  return true;
}

struct DecodedHeader {
  std::uint16_t version = 0U;
  std::uint16_t flags = 0U;
  std::uint32_t key_length = 0U;
  std::uint32_t value_length = 0U;
  std::uint64_t seq_num = 0U;
  std::uint32_t crc = 0U;
  std::uint32_t record_bytes = 0U;
};

bool DecodeHeader(const std::array<std::uint8_t, kVlogRecordHeaderSize>& raw,
                  DecodedHeader* header) {
  if (LoadU32(raw.data()) != kVlogRecordMagic) {
    return false;
  }
  header->version = LoadU16(raw.data() + 4U);
  if (header->version != kVlogFormatVersion) {
    return false;
  }
  header->flags = LoadU16(raw.data() + 6U);
  header->key_length = LoadU32(raw.data() + 8U);
  header->value_length = LoadU32(raw.data() + 12U);
  header->seq_num = LoadU64(raw.data() + 16U);
  header->crc = LoadU32(raw.data() + 24U);
  const std::uint64_t total =
      static_cast<std::uint64_t>(kVlogRecordHeaderSize) +
      static_cast<std::uint64_t>(header->key_length) +
      static_cast<std::uint64_t>(header->value_length);
  if (total > static_cast<std::uint64_t>(
                  std::numeric_limits<std::uint32_t>::max())) {
    return false;
  }
  header->record_bytes = static_cast<std::uint32_t>(total);
  return true;
}

std::array<std::uint8_t, kVlogRecordHeaderSize> EncodeHeader(
    std::uint16_t flags, std::uint32_t key_length, std::uint32_t value_length,
    std::uint64_t seq_num, std::uint32_t crc) {
  std::array<std::uint8_t, kVlogRecordHeaderSize> raw{};
  StoreU32(raw.data(), kVlogRecordMagic);
  StoreU16(raw.data() + 4U, kVlogFormatVersion);
  StoreU16(raw.data() + 6U, flags);
  StoreU32(raw.data() + 8U, key_length);
  StoreU32(raw.data() + 12U, value_length);
  StoreU64(raw.data() + 16U, seq_num);
  StoreU32(raw.data() + 24U, crc);
  return raw;
}

std::uint32_t ComputeRecordCrc(
    const std::array<std::uint8_t, kVlogRecordHeaderSize>& raw,
    std::string_view key, std::string_view value) {
  std::uint32_t crc = Crc32C(raw.data(), 24U);
  crc = Crc32CExtend(crc, key.data(), key.size());
  return Crc32CExtend(crc, value.data(), value.size());
}

}  // namespace

struct VlogSegment {
  int fd = -1;
  std::uint64_t file_id = 0U;
  std::string path;
  std::atomic<std::uint64_t> size_bytes{0U};
  std::atomic<std::uint64_t> record_count{0U};
  bool active = false;
  bool unlink_on_close = false;

  VlogSegment() = default;
  VlogSegment(const VlogSegment&) = delete;
  VlogSegment& operator=(const VlogSegment&) = delete;

  ~VlogSegment() {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
    if (unlink_on_close && !path.empty()) {
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
    }
  }
};

struct ValueLog::Impl {
  mutable std::mutex mutex;
  std::string directory;
  VLogOptions options;
  bool open = false;
  std::uint64_t next_file_id = 1U;
  std::uint64_t active_file_id = 0U;
  std::map<std::uint64_t, std::shared_ptr<VlogSegment>> segments;
  RecoveryReport recovery;

  std::string SegmentPath(std::uint64_t file_id) const {
    return (std::filesystem::path(directory) / SegmentFileName(file_id))
        .string();
  }

  Status CreateSegmentLocked(std::uint64_t file_id,
                             std::shared_ptr<VlogSegment>* created) {
    auto segment = std::make_shared<VlogSegment>();
    segment->file_id = file_id;
    segment->path = SegmentPath(file_id);
    segment->fd =
        ::open(segment->path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC,
               static_cast<mode_t>(0644));
    if (segment->fd < 0) {
      return Status::IoError(IoMessage("open", segment->path));
    }
    segments.emplace(file_id, segment);
    *created = std::move(segment);
    return Status::Ok();
  }

  Status ScanSegmentForOpenLocked(const std::shared_ptr<VlogSegment>& segment,
                                  bool* did_truncate) {
    struct stat file_stat {};
    if (::fstat(segment->fd, &file_stat) != 0) {
      return Status::IoError(IoMessage("stat", segment->path));
    }
    if (file_stat.st_size < 0) {
      return Status::Corruption("negative segment size: " + segment->path);
    }
    const std::uint64_t file_size =
        static_cast<std::uint64_t>(file_stat.st_size);
    std::uint64_t offset = 0U;
    std::uint64_t records = 0U;
    while (offset < file_size) {
      const std::uint64_t remaining = file_size - offset;
      if (remaining < static_cast<std::uint64_t>(kVlogRecordHeaderSize)) {
        break;
      }
      std::array<std::uint8_t, kVlogRecordHeaderSize> raw{};
      const IoResult header_result =
          PreadAll(segment->fd, raw.data(), raw.size(), offset);
      if (header_result != IoResult::kOk) {
        break;
      }
      DecodedHeader header;
      if (!DecodeHeader(raw, &header)) {
        break;
      }
      if (static_cast<std::uint64_t>(header.record_bytes) > remaining ||
          static_cast<std::uint64_t>(header.record_bytes) >
              options.segment_bytes) {
        break;
      }
      std::string key(static_cast<std::size_t>(header.key_length), '\0');
      std::string value(static_cast<std::size_t>(header.value_length), '\0');
      const std::uint64_t payload_offset =
          offset + static_cast<std::uint64_t>(kVlogRecordHeaderSize);
      if (!key.empty()) {
        if (PreadAll(segment->fd, key.data(), key.size(), payload_offset) !=
            IoResult::kOk) {
          break;
        }
      }
      if (!value.empty()) {
        const std::uint64_t value_offset =
            payload_offset + static_cast<std::uint64_t>(header.key_length);
        if (PreadAll(segment->fd, value.data(), value.size(), value_offset) !=
            IoResult::kOk) {
          break;
        }
      }
      if (ComputeRecordCrc(raw, key, value) != header.crc) {
        break;
      }
      offset += static_cast<std::uint64_t>(header.record_bytes);
      ++records;
    }

    if (offset != file_size) {
      if (!options.truncate_corrupt_tail) {
        return Status::Corruption("incomplete or corrupt record tail in '" +
                                  segment->path + "'");
      }
      off_t truncate_at = 0;
      if (!OffTFromU64(offset, &truncate_at)) {
        return Status::Corruption("segment offset is not representable");
      }
      if (::ftruncate(segment->fd, truncate_at) != 0) {
        return Status::IoError(IoMessage("truncate", segment->path));
      }
      recovery.bytes_truncated += file_size - offset;
      recovery.truncated = true;
      *did_truncate = true;
    }
    segment->size_bytes.store(offset, std::memory_order_release);
    segment->record_count.store(records, std::memory_order_release);
    recovery.records_recovered += records;
    return Status::Ok();
  }

  Status ScanSegmentContents(const std::shared_ptr<VlogSegment>& segment,
                             const RecordScanCallback& callback,
                             bool* stopped_by_visitor) const {
    const std::uint64_t segment_size =
        segment->size_bytes.load(std::memory_order_acquire);
    std::uint64_t offset = 0U;
    while (offset < segment_size) {
      std::array<std::uint8_t, kVlogRecordHeaderSize> raw{};
      if (PreadAll(segment->fd, raw.data(), raw.size(), offset) !=
          IoResult::kOk) {
        return Status::IoError("short read in segment");
      }
      DecodedHeader header;
      if (!DecodeHeader(raw, &header)) {
        return Status::Corruption("invalid record header");
      }
      if (static_cast<std::uint64_t>(header.record_bytes) >
          segment_size - offset) {
        return Status::Corruption("record extends past segment end");
      }
      std::string key(static_cast<std::size_t>(header.key_length), '\0');
      std::string value(static_cast<std::size_t>(header.value_length), '\0');
      const std::uint64_t payload_offset =
          offset + static_cast<std::uint64_t>(kVlogRecordHeaderSize);
      if (!key.empty() &&
          PreadAll(segment->fd, key.data(), key.size(), payload_offset) !=
              IoResult::kOk) {
        return Status::IoError("short key read in segment");
      }
      if (!value.empty()) {
        const std::uint64_t value_offset =
            payload_offset + static_cast<std::uint64_t>(header.key_length);
        if (PreadAll(segment->fd, value.data(), value.size(), value_offset) !=
            IoResult::kOk) {
          return Status::IoError("short value read in segment");
        }
      }
      if (ComputeRecordCrc(raw, key, value) != header.crc) {
        return Status::Corruption("record CRC32C mismatch");
      }
      ScannedRecord record;
      record.location.file_id = segment->file_id;
      record.location.offset = offset;
      record.location.length = header.value_length;
      record.location.seq_num = header.seq_num;
      record.key = key;
      record.value = value;
      record.flags = header.flags;
      record.record_bytes = header.record_bytes;
      if (callback && !callback(record)) {
        *stopped_by_visitor = true;
        return Status::Ok();
      }
      offset += static_cast<std::uint64_t>(header.record_bytes);
    }
    return Status::Ok();
  }
};

ValueLog::ValueLog(std::string directory, VLogOptions options)
    : impl_(std::make_unique<Impl>()) {
  impl_->directory = std::move(directory);
  impl_->options = options;
  if (impl_->options.segment_bytes <
      static_cast<std::uint64_t>(kVlogRecordHeaderSize) + 2U) {
    impl_->options.segment_bytes =
        static_cast<std::uint64_t>(kVlogRecordHeaderSize) + 2U;
  }
}

ValueLog::~ValueLog() {
  if (impl_) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->segments.clear();
    impl_->open = false;
  }
}

ValueLog::ValueLog(ValueLog&&) noexcept = default;
ValueLog& ValueLog::operator=(ValueLog&&) noexcept = default;

Status ValueLog::Open() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->open) {
    return Status::Ok();
  }

  std::error_code error;
  std::filesystem::create_directories(impl_->directory, error);
  if (error) {
    return Status::IoError("create directory '" + impl_->directory +
                           "': " + error.message());
  }

  std::vector<std::uint64_t> ids;
  std::filesystem::directory_iterator iterator(impl_->directory, error);
  if (error) {
    return Status::IoError("list directory '" + impl_->directory +
                           "': " + error.message());
  }
  const std::filesystem::directory_iterator end;
  for (; iterator != end; iterator.increment(error)) {
    if (error) {
      return Status::IoError("iterate directory: " + error.message());
    }
    if (!iterator->is_regular_file(error)) {
      error.clear();
      continue;
    }
    std::uint64_t file_id = 0U;
    if (ParseSegmentFileName(iterator->path().filename().string(),
                             &file_id)) {
      ids.push_back(file_id);
    }
  }
  std::sort(ids.begin(), ids.end());

  impl_->recovery = RecoveryReport{};
  impl_->segments.clear();
  impl_->next_file_id = 1U;
  impl_->active_file_id = 0U;

  for (const std::uint64_t file_id : ids) {
    auto segment = std::make_shared<VlogSegment>();
    segment->file_id = file_id;
    segment->path = impl_->SegmentPath(file_id);
    segment->fd =
        ::open(segment->path.c_str(), O_RDWR | O_CLOEXEC);
    if (segment->fd < 0) {
      impl_->segments.clear();
      return Status::IoError(IoMessage("open", segment->path));
    }
    bool truncated = false;
    Status status = impl_->ScanSegmentForOpenLocked(segment, &truncated);
    if (!status.ok()) {
      impl_->segments.clear();
      return status;
    }
    impl_->segments.emplace(file_id, std::move(segment));
    impl_->next_file_id =
        std::max(impl_->next_file_id, file_id + static_cast<std::uint64_t>(1U));
  }
  impl_->recovery.segments_found =
      static_cast<std::uint64_t>(impl_->segments.size());

  if (impl_->segments.empty()) {
    const std::uint64_t file_id = impl_->next_file_id++;
    std::shared_ptr<VlogSegment> created;
    Status status = impl_->CreateSegmentLocked(file_id, &created);
    if (!status.ok()) {
      return status;
    }
    created->active = true;
    impl_->active_file_id = file_id;
  } else {
    auto last = impl_->segments.rbegin();
    last->second->active = true;
    impl_->active_file_id = last->first;
  }
  impl_->open = true;
  return Status::Ok();
}

Status ValueLog::Close() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (!impl_->open) {
    return Status::Ok();
  }
  for (const auto& item : impl_->segments) {
    if (item.second->fd >= 0) {
      if (::fdatasync(item.second->fd) != 0) {
        impl_->segments.clear();
        impl_->open = false;
        impl_->active_file_id = 0U;
        return Status::IoError(IoMessage("sync", item.second->path));
      }
    }
  }
  impl_->segments.clear();
  impl_->open = false;
  impl_->active_file_id = 0U;
  return Status::Ok();
}

bool ValueLog::is_open() const noexcept {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->open;
}

Status ValueLog::Append(std::string_view key, std::string_view value,
                        std::uint64_t seq_num, std::uint16_t flags,
                        Location* location) {
  if (location == nullptr) {
    return Status::InvalidArgument("location must not be null");
  }
  if (key.size() >
          static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()) ||
      value.size() >
          static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
    return Status::InvalidArgument("key or value is too large");
  }
  const std::uint64_t record_bytes =
      VlogRecordBytes(key.size(), value.size());
  if (record_bytes >
          static_cast<std::uint64_t>(
              std::numeric_limits<std::uint32_t>::max()) ||
      record_bytes > impl_->options.segment_bytes) {
    return Status::InvalidArgument(
        "record does not fit into a Vlog segment");
  }

  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (!impl_->open) {
    return Status::Closed();
  }
  auto active_it = impl_->segments.find(impl_->active_file_id);
  if (active_it == impl_->segments.end()) {
    return Status::Internal("active Vlog segment is missing");
  }
  std::shared_ptr<VlogSegment> active = active_it->second;
  const std::uint64_t active_size =
      active->size_bytes.load(std::memory_order_acquire);
  if (active_size + record_bytes > impl_->options.segment_bytes &&
      active_size > 0U) {
    active->active = false;
    const std::uint64_t new_id = impl_->next_file_id++;
    std::shared_ptr<VlogSegment> created;
    Status status = impl_->CreateSegmentLocked(new_id, &created);
    if (!status.ok()) {
      active->active = true;
      return status;
    }
    created->active = true;
    impl_->active_file_id = new_id;
    active = std::move(created);
  }

  const std::uint32_t key_length = static_cast<std::uint32_t>(key.size());
  const std::uint32_t value_length = static_cast<std::uint32_t>(value.size());
  std::array<std::uint8_t, kVlogRecordHeaderSize> raw =
      EncodeHeader(flags, key_length, value_length, seq_num, 0U);
  const std::uint32_t crc = ComputeRecordCrc(raw, key, value);
  raw = EncodeHeader(flags, key_length, value_length, seq_num, crc);

  const std::uint64_t record_offset =
      active->size_bytes.load(std::memory_order_acquire);
  bool write_ok =
      PwriteAll(active->fd, raw.data(), raw.size(), record_offset) ==
      IoResult::kOk;
  if (write_ok && !key.empty()) {
    write_ok =
        PwriteAll(active->fd, key.data(), key.size(),
                  record_offset +
                      static_cast<std::uint64_t>(kVlogRecordHeaderSize)) ==
        IoResult::kOk;
  }
  if (write_ok && !value.empty()) {
    write_ok =
        PwriteAll(active->fd, value.data(), value.size(),
                  record_offset +
                      static_cast<std::uint64_t>(kVlogRecordHeaderSize) +
                      static_cast<std::uint64_t>(key_length)) == IoResult::kOk;
  }
  if (!write_ok) {
    off_t rollback_at = 0;
    if (OffTFromU64(record_offset, &rollback_at)) {
      std::error_code ignored;
      const int rollback_result = ::ftruncate(active->fd, rollback_at);
      (void)rollback_result;
    }
    return Status::IoError(IoMessage("append", active->path));
  }
  active->size_bytes.fetch_add(record_bytes, std::memory_order_release);
  active->record_count.fetch_add(1U, std::memory_order_relaxed);

  if (impl_->options.sync_on_write && ::fdatasync(active->fd) != 0) {
    return Status::IoError(IoMessage("sync", active->path));
  }

  location->file_id = active->file_id;
  location->offset = record_offset;
  location->length = value_length;
  location->seq_num = seq_num;
  return Status::Ok();
}

Status ValueLog::Read(const Location& location, std::string* value,
                      std::string* key, std::uint16_t* flags) const {
  if (value == nullptr) {
    return Status::InvalidArgument("value output must not be null");
  }
  std::shared_ptr<VlogSegment> segment;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->open) {
      return Status::Closed();
    }
    const auto it = impl_->segments.find(location.file_id);
    if (it == impl_->segments.end()) {
      return Status::NotFound("Vlog segment not found");
    }
    segment = it->second;
  }

  std::array<std::uint8_t, kVlogRecordHeaderSize> raw{};
  if (PreadAll(segment->fd, raw.data(), raw.size(), location.offset) !=
      IoResult::kOk) {
    return Status::Corruption("short Vlog record header");
  }
  DecodedHeader header;
  if (!DecodeHeader(raw, &header)) {
    return Status::Corruption("invalid Vlog record header");
  }
  if (header.value_length != location.length ||
      header.seq_num != location.seq_num) {
    return Status::Corruption("Vlog location does not match record header");
  }
  const std::uint64_t segment_size =
      segment->size_bytes.load(std::memory_order_acquire);
  if (static_cast<std::uint64_t>(header.record_bytes) >
      segment_size - std::min(segment_size, location.offset)) {
    return Status::Corruption("Vlog record extends past segment end");
  }

  std::string local_key(static_cast<std::size_t>(header.key_length), '\0');
  std::string local_value(static_cast<std::size_t>(header.value_length), '\0');
  const std::uint64_t payload_offset =
      location.offset + static_cast<std::uint64_t>(kVlogRecordHeaderSize);
  if (!local_key.empty() &&
      PreadAll(segment->fd, local_key.data(), local_key.size(),
               payload_offset) != IoResult::kOk) {
    return Status::Corruption("short Vlog key");
  }
  if (!local_value.empty()) {
    const std::uint64_t value_offset =
        payload_offset + static_cast<std::uint64_t>(header.key_length);
    if (PreadAll(segment->fd, local_value.data(), local_value.size(),
                 value_offset) != IoResult::kOk) {
      return Status::Corruption("short Vlog value");
    }
  }
  if (ComputeRecordCrc(raw, local_key, local_value) != header.crc) {
    return Status::Corruption("Vlog record CRC32C mismatch");
  }
  *value = std::move(local_value);
  if (key != nullptr) {
    *key = std::move(local_key);
  }
  if (flags != nullptr) {
    *flags = header.flags;
  }
  return Status::Ok();
}

Status ValueLog::ScanSegment(std::uint64_t file_id,
                             const RecordScanCallback& callback) const {
  std::shared_ptr<VlogSegment> segment;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->open) {
      return Status::Closed();
    }
    const auto it = impl_->segments.find(file_id);
    if (it == impl_->segments.end()) {
      return Status::NotFound("Vlog segment not found");
    }
    segment = it->second;
  }
  bool stopped = false;
  return impl_->ScanSegmentContents(segment, callback, &stopped);
}

Status ValueLog::RemoveSegment(std::uint64_t file_id) {
  std::shared_ptr<VlogSegment> removed;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->open) {
      return Status::Closed();
    }
    const auto it = impl_->segments.find(file_id);
    if (it == impl_->segments.end()) {
      return Status::NotFound("Vlog segment not found");
    }
    if (it->second->active || file_id == impl_->active_file_id) {
      return Status::Busy("cannot remove the active Vlog segment");
    }
    removed = it->second;
    impl_->segments.erase(it);
    removed->unlink_on_close = true;
  }
  return Status::Ok();
}

std::vector<SegmentInfo> ValueLog::Segments() const {
  std::vector<SegmentInfo> result;
  std::lock_guard<std::mutex> lock(impl_->mutex);
  result.reserve(impl_->segments.size());
  for (const auto& item : impl_->segments) {
    SegmentInfo info;
    info.file_id = item.second->file_id;
    info.file_bytes = item.second->size_bytes.load(std::memory_order_acquire);
    info.record_count =
        item.second->record_count.load(std::memory_order_acquire);
    info.active = item.second->active;
    result.push_back(info);
  }
  return result;
}

std::uint64_t ValueLog::active_file_id() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->active_file_id;
}

RecoveryReport ValueLog::recovery_report() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->recovery;
}

std::string ValueLog::SegmentPath(std::uint64_t file_id) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->SegmentPath(file_id);
}

Status ValueLog::Sync() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (!impl_->open) {
    return Status::Closed();
  }
  for (const auto& item : impl_->segments) {
    if (item.second->fd >= 0 && ::fdatasync(item.second->fd) != 0) {
      return Status::IoError(IoMessage("sync", item.second->path));
    }
  }
  return Status::Ok();
}

std::uint64_t VlogRecordBytes(std::size_t key_size,
                              std::size_t value_size) noexcept {
  return static_cast<std::uint64_t>(kVlogRecordHeaderSize) +
         static_cast<std::uint64_t>(key_size) +
         static_cast<std::uint64_t>(value_size);
}

}  // namespace wiscdb
