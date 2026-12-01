#include "meta_journal.h"

#include <array>
#include <charconv>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "wiscdb/crc32c.h"

namespace wiscdb {
namespace detail {
namespace {

constexpr std::uint32_t kMetaMagic = 0x58444957U;
constexpr std::uint16_t kMetaVersion = 1U;
constexpr std::uint32_t kMetaHeaderSize = 32U;
constexpr std::uint32_t kLocationPayloadSize = 24U;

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

bool PreadAll(int fd, void* buffer, std::size_t size,
              std::uint64_t offset) noexcept {
  auto* out = static_cast<std::uint8_t*>(buffer);
  std::size_t done = 0U;
  while (done < size) {
    off_t file_offset = 0;
    if (!OffTFromU64(offset + static_cast<std::uint64_t>(done),
                     &file_offset)) {
      return false;
    }
    const ssize_t result = ::pread(fd, out + done, size - done, file_offset);
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (result == 0) {
      return false;
    }
    done += static_cast<std::size_t>(result);
  }
  return true;
}

bool PwriteAll(int fd, const void* buffer, std::size_t size,
               std::uint64_t offset) noexcept {
  const auto* in = static_cast<const std::uint8_t*>(buffer);
  std::size_t done = 0U;
  while (done < size) {
    off_t file_offset = 0;
    if (!OffTFromU64(offset + static_cast<std::uint64_t>(done),
                     &file_offset)) {
      return false;
    }
    const ssize_t result = ::pwrite(fd, in + done, size - done, file_offset);
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (result == 0) {
      return false;
    }
    done += static_cast<std::size_t>(result);
  }
  return true;
}

std::array<std::uint8_t, kMetaHeaderSize> EncodeHeader(
    MetaOp op, std::uint16_t flags, std::uint32_t key_length,
    std::uint32_t payload_length, std::uint64_t seq_num, std::uint32_t crc) {
  std::array<std::uint8_t, kMetaHeaderSize> raw{};
  StoreU32(raw.data(), kMetaMagic);
  StoreU16(raw.data() + 4U, kMetaVersion);
  raw[6] = static_cast<std::uint8_t>(op);
  raw[7] = static_cast<std::uint8_t>(flags & 0xFFU);
  StoreU32(raw.data() + 8U, key_length);
  StoreU32(raw.data() + 12U, payload_length);
  StoreU64(raw.data() + 16U, seq_num);
  StoreU32(raw.data() + 24U, crc);
  return raw;
}

std::array<std::uint8_t, kLocationPayloadSize> EncodeLocation(
    const Location& location, std::uint16_t record_flags) {
  std::array<std::uint8_t, kLocationPayloadSize> payload{};
  StoreU64(payload.data(), location.file_id);
  StoreU64(payload.data() + 8U, location.offset);
  StoreU32(payload.data() + 16U, location.length);
  StoreU16(payload.data() + 20U, record_flags);
  return payload;
}

bool DecodeLocation(const std::uint8_t* payload, std::uint16_t* record_flags,
                    Location* location) {
  location->file_id = LoadU64(payload);
  location->offset = LoadU64(payload + 8U);
  location->length = LoadU32(payload + 16U);
  *record_flags = LoadU16(payload + 20U);
  const std::uint16_t reserved = LoadU16(payload + 22U);
  return reserved == 0U;
}

std::uint32_t ComputeCrc(
    const std::array<std::uint8_t, kMetaHeaderSize>& raw,
    std::string_view key, std::string_view payload) noexcept {
  std::uint32_t crc = Crc32C(raw.data(), 24U);
  crc = Crc32CExtend(crc, key.data(), key.size());
  return Crc32CExtend(crc, payload.data(), payload.size());
}

std::string IoMessage(const std::string& action, const std::string& path) {
  return action + " '" + path + "': " + std::strerror(errno);
}

}  // namespace

MetaJournal::MetaJournal(std::string path) : path_(std::move(path)) {}

MetaJournal::~MetaJournal() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

Status MetaJournal::Open(std::vector<MetaEntry>* recovered_entries) {
  if (recovered_entries == nullptr) {
    return Status::InvalidArgument("recovered_entries must not be null");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (fd_ >= 0) {
    return Status::Ok();
  }
  fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC,
               static_cast<mode_t>(0644));
  if (fd_ < 0) {
    return Status::IoError(IoMessage("open metadata journal", path_));
  }

  struct stat file_stat {};
  if (::fstat(fd_, &file_stat) != 0) {
    return Status::IoError(IoMessage("stat metadata journal", path_));
  }
  if (file_stat.st_size < 0) {
    return Status::Corruption("negative metadata journal size");
  }
  const std::uint64_t file_size =
      static_cast<std::uint64_t>(file_stat.st_size);
  std::uint64_t offset = 0U;
  record_count_ = 0U;
  while (offset < file_size) {
    if (file_size - offset < static_cast<std::uint64_t>(kMetaHeaderSize)) {
      break;
    }
    std::array<std::uint8_t, kMetaHeaderSize> raw{};
    if (!PreadAll(fd_, raw.data(), raw.size(), offset)) {
      break;
    }
    if (LoadU32(raw.data()) != kMetaMagic ||
        LoadU16(raw.data() + 4U) != kMetaVersion) {
      break;
    }
    const auto op = static_cast<MetaOp>(raw[6]);
    const std::uint16_t flags = static_cast<std::uint16_t>(raw[7]);
    const std::uint32_t key_length = LoadU32(raw.data() + 8U);
    const std::uint32_t payload_length = LoadU32(raw.data() + 12U);
    const std::uint64_t seq_num = LoadU64(raw.data() + 16U);
    const std::uint32_t stored_crc = LoadU32(raw.data() + 24U);
    const std::uint64_t record_size =
        static_cast<std::uint64_t>(kMetaHeaderSize) +
        static_cast<std::uint64_t>(key_length) +
        static_cast<std::uint64_t>(payload_length);
    if (record_size > file_size - offset) {
      break;
    }
    if (op != MetaOp::kPutInline && op != MetaOp::kPutLarge &&
        op != MetaOp::kDelete && op != MetaOp::kRelocate) {
      break;
    }
    std::string key(static_cast<std::size_t>(key_length), '\0');
    std::string payload(static_cast<std::size_t>(payload_length), '\0');
    const std::uint64_t key_offset =
        offset + static_cast<std::uint64_t>(kMetaHeaderSize);
    if (!key.empty() &&
        !PreadAll(fd_, key.data(), key.size(), key_offset)) {
      break;
    }
    if (!payload.empty() &&
        !PreadAll(fd_, payload.data(), payload.size(),
                  key_offset + static_cast<std::uint64_t>(key_length))) {
      break;
    }
    if (ComputeCrc(raw, key, payload) != stored_crc) {
      break;
    }

    MetaEntry entry;
    entry.op = op;
    entry.seq_num = seq_num;
    entry.key = std::move(key);
    if (op == MetaOp::kPutInline) {
      if ((flags & 1U) == 0U) {
        break;
      }
      entry.inline_value = std::move(payload);
    } else if (op == MetaOp::kPutLarge || op == MetaOp::kRelocate) {
      if (payload.size() != static_cast<std::size_t>(kLocationPayloadSize)) {
        break;
      }
      const auto* location_bytes =
          reinterpret_cast<const std::uint8_t*>(payload.data());
      if (!DecodeLocation(location_bytes, &entry.record_flags,
                          &entry.location)) {
        break;
      }
    } else if (op == MetaOp::kDelete) {
      if (!payload.empty()) {
        break;
      }
    }
    recovered_entries->push_back(std::move(entry));
    offset += record_size;
    ++record_count_;
  }

  if (offset != file_size) {
    off_t truncate_at = 0;
    if (!OffTFromU64(offset, &truncate_at)) {
      return Status::Corruption("metadata journal offset overflow");
    }
    if (::ftruncate(fd_, truncate_at) != 0) {
      return Status::IoError(IoMessage("truncate metadata journal", path_));
    }
    truncated_bytes_ += file_size - offset;
  }
  size_bytes_ = offset;
  return Status::Ok();
}

Status MetaJournal::Close() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (fd_ < 0) {
    return Status::Ok();
  }
  if (::fdatasync(fd_) != 0) {
    const std::string message = IoMessage("sync metadata journal", path_);
    (void)::close(fd_);
    fd_ = -1;
    return Status::IoError(message);
  }
  if (::close(fd_) != 0) {
    fd_ = -1;
    return Status::IoError(IoMessage("close metadata journal", path_));
  }
  fd_ = -1;
  return Status::Ok();
}

bool MetaJournal::is_open() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return fd_ >= 0;
}

Status MetaJournal::AppendPutInline(std::string_view key,
                                    std::string_view value,
                                    std::uint64_t seq_num) {
  return AppendRecord(MetaOp::kPutInline, key, value, seq_num, 1U);
}

Status MetaJournal::AppendPutLarge(std::string_view key,
                                   const Location& location,
                                   std::uint16_t flags,
                                   std::uint64_t seq_num) {
  const auto payload = EncodeLocation(location, flags);
  return AppendRecord(
      MetaOp::kPutLarge, key,
      std::string_view(reinterpret_cast<const char*>(payload.data()),
                       payload.size()),
      seq_num, 0U);
}

Status MetaJournal::AppendDelete(std::string_view key,
                                 std::uint64_t seq_num) {
  return AppendRecord(MetaOp::kDelete, key, std::string_view(), seq_num, 0U);
}

Status MetaJournal::AppendRelocate(std::string_view key,
                                   const Location& location,
                                   std::uint16_t flags,
                                   std::uint64_t seq_num) {
  const auto payload = EncodeLocation(location, flags);
  return AppendRecord(
      MetaOp::kRelocate, key,
      std::string_view(reinterpret_cast<const char*>(payload.data()),
                       payload.size()),
      seq_num, 0U);
}

Status MetaJournal::AppendRecord(MetaOp op, std::string_view key,
                                 std::string_view payload,
                                 std::uint64_t seq_num, std::uint16_t flags) {
  if (key.size() >
          static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max()) ||
      payload.size() >
          static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
    return Status::InvalidArgument("metadata key or payload is too large");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (fd_ < 0) {
    return Status::Closed("metadata journal is closed");
  }
  const std::uint32_t key_length = static_cast<std::uint32_t>(key.size());
  const std::uint32_t payload_length =
      static_cast<std::uint32_t>(payload.size());
  std::array<std::uint8_t, kMetaHeaderSize> raw =
      EncodeHeader(op, flags, key_length, payload_length, seq_num, 0U);
  const std::uint32_t crc = ComputeCrc(raw, key, payload);
  raw = EncodeHeader(op, flags, key_length, payload_length, seq_num, crc);

  const std::uint64_t record_offset = size_bytes_;
  bool ok = PwriteAll(fd_, raw.data(), raw.size(), record_offset);
  if (ok && !key.empty()) {
    ok = PwriteAll(fd_, key.data(), key.size(),
                   record_offset + static_cast<std::uint64_t>(kMetaHeaderSize));
  }
  if (ok && !payload.empty()) {
    ok = PwriteAll(
        fd_, payload.data(), payload.size(),
        record_offset + static_cast<std::uint64_t>(kMetaHeaderSize) +
            static_cast<std::uint64_t>(key_length));
  }
  if (!ok) {
    off_t rollback_at = 0;
    if (OffTFromU64(record_offset, &rollback_at)) {
      const int rollback_result = ::ftruncate(fd_, rollback_at);
      (void)rollback_result;
    }
    return Status::IoError(IoMessage("append metadata journal", path_));
  }
  size_bytes_ +=
      static_cast<std::uint64_t>(kMetaHeaderSize) +
      static_cast<std::uint64_t>(key_length) +
      static_cast<std::uint64_t>(payload_length);
  ++record_count_;
  return Status::Ok();
}

Status MetaJournal::Sync() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (fd_ < 0) {
    return Status::Closed("metadata journal is closed");
  }
  if (::fdatasync(fd_) != 0) {
    return Status::IoError(IoMessage("sync metadata journal", path_));
  }
  return Status::Ok();
}

std::uint64_t MetaJournal::record_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return record_count_;
}

std::uint64_t MetaJournal::truncated_bytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return truncated_bytes_;
}

std::uint64_t MetaJournal::file_bytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return size_bytes_;
}

}  // namespace detail
}  // namespace wiscdb
