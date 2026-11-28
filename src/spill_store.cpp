#include "vagg/spill_store.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <list>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace vagg {

namespace {

std::atomic<std::uint64_t> g_spill_store_counter{0};

void encodeU32(std::uint8_t* out, std::uint32_t value) {
  out[0] = static_cast<std::uint8_t>(value & 0xffU);
  out[1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
  out[2] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
  out[3] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

std::uint32_t decodeU32(const std::uint8_t* in) {
  return static_cast<std::uint32_t>(in[0]) |
         (static_cast<std::uint32_t>(in[1]) << 8U) |
         (static_cast<std::uint32_t>(in[2]) << 16U) |
         (static_cast<std::uint32_t>(in[3]) << 24U);
}

void checkRecordSize(std::size_t size) {
  if (size > (std::numeric_limits<std::uint32_t>::max)()) {
    throw std::length_error("spill record exceeds 4 GiB");
  }
}

std::string makeUniqueDirectoryName() {
  const auto counter = g_spill_store_counter.fetch_add(1, std::memory_order_relaxed);
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
#if defined(__unix__) || defined(__APPLE__)
  const auto pid = static_cast<long long>(::getpid());
#else
  const auto pid = 0LL;
#endif
  std::ostringstream os;
  os << "vagg_spill_" << pid << '_' << now << '_' << counter;
  return os.str();
}

}  // namespace

struct MemorySpillStore::Impl {
  struct Partition {
    std::vector<std::vector<std::uint8_t>> records;
    std::uint64_t bytes = 0;
  };

  std::vector<std::shared_ptr<Partition>> partitions;
  std::uint64_t total_bytes = 0;
};

namespace {

class MemorySpillReader final : public SpillReader {
 public:
  explicit MemorySpillReader(std::shared_ptr<MemorySpillStore::Impl::Partition> partition)
      : partition_(std::move(partition)) {}

  bool next(const std::uint8_t** data, std::size_t* size) override {
    if (index_ >= partition_->records.size()) {
      return false;
    }
    const auto& record = partition_->records[index_++];
    *data = record.empty() ? nullptr : record.data();
    *size = record.size();
    bytes_read_ += record.size();
    return true;
  }

  std::uint64_t bytesRead() const override { return bytes_read_; }

 private:
  std::shared_ptr<MemorySpillStore::Impl::Partition> partition_;
  std::size_t index_ = 0;
  std::uint64_t bytes_read_ = 0;
};

class FileSpillReader final : public SpillReader {
 public:
  explicit FileSpillReader(std::string path) : path_(std::move(path)) {}

  ~FileSpillReader() override {
    if (file_ != nullptr) {
      std::fclose(file_);
    }
  }

  bool next(const std::uint8_t** data, std::size_t* size) override {
    if (eof_) {
      return false;
    }
    if (file_ == nullptr) {
      file_ = std::fopen(path_.c_str(), "rb");
      if (file_ == nullptr) {
        eof_ = true;
        return false;
      }
    }
    std::uint8_t header[4];
    const std::size_t header_read = std::fread(header, 1, sizeof(header), file_);
    if (header_read == 0) {
      if (std::ferror(file_) != 0) {
        throw std::runtime_error("error reading spill record header");
      }
      eof_ = true;
      return false;
    }
    if (header_read != sizeof(header)) {
      throw std::runtime_error("truncated spill record header");
    }
    const auto length = decodeU32(header);
    buffer_.resize(length);
    if (length != 0) {
      const std::size_t payload_read = std::fread(buffer_.data(), 1, length, file_);
      if (payload_read != length) {
        throw std::runtime_error("truncated spill record payload");
      }
    }
    *data = buffer_.empty() ? nullptr : buffer_.data();
    *size = buffer_.size();
    bytes_read_ += static_cast<std::uint64_t>(sizeof(header)) + length;
    return true;
  }

  std::uint64_t bytesRead() const override { return bytes_read_; }

 private:
  std::string path_;
  std::FILE* file_ = nullptr;
  std::vector<std::uint8_t> buffer_;
  std::uint64_t bytes_read_ = 0;
  bool eof_ = false;
};

}  // namespace

MemorySpillStore::MemorySpillStore() : impl_(std::make_unique<Impl>()) {}

MemorySpillStore::~MemorySpillStore() = default;

std::uint32_t MemorySpillStore::createPartition() {
  const auto id = static_cast<std::uint32_t>(impl_->partitions.size());
  impl_->partitions.push_back(std::make_shared<Impl::Partition>());
  return id;
}

void MemorySpillStore::appendRecord(std::uint32_t partition, const void* data, std::size_t size) {
  if (partition >= impl_->partitions.size() || !impl_->partitions[partition]) {
    throw std::out_of_range("MemorySpillStore partition does not exist");
  }
  if (size != 0 && data == nullptr) {
    throw std::invalid_argument("MemorySpillStore appendRecord received null data");
  }
  auto& part = *impl_->partitions[partition];
  if (size == 0) {
    part.records.emplace_back();
  } else {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    part.records.emplace_back(bytes, bytes + size);
  }
  part.bytes += size;
  impl_->total_bytes += size;
}

std::unique_ptr<SpillReader> MemorySpillStore::openPartition(std::uint32_t partition) {
  if (partition >= impl_->partitions.size() || !impl_->partitions[partition]) {
    throw std::out_of_range("MemorySpillStore partition does not exist");
  }
  return std::make_unique<MemorySpillReader>(impl_->partitions[partition]);
}

void MemorySpillStore::dropPartition(std::uint32_t partition) {
  if (partition < impl_->partitions.size()) {
    impl_->partitions[partition].reset();
  }
}

std::uint64_t MemorySpillStore::bytesWritten() const {
  return impl_->total_bytes;
}

std::size_t MemorySpillStore::recordCount(std::uint32_t partition) const {
  if (partition >= impl_->partitions.size() || !impl_->partitions[partition]) {
    return 0;
  }
  return impl_->partitions[partition]->records.size();
}

std::size_t MemorySpillStore::partitionCount() const {
  return impl_->partitions.size();
}

struct FileSpillStore::Impl {
  struct PartFile {
    std::uint32_t id = 0;
    std::string path;
    std::FILE* writer = nullptr;
    std::uint64_t bytes = 0;
    std::size_t records = 0;
    bool dropped = false;
  };

  static constexpr std::size_t kMaxOpenWriters = 128;

  std::string directory;
  std::vector<std::shared_ptr<PartFile>> partitions;
  std::uint64_t total_bytes = 0;
  std::size_t open_writers = 0;

  void closeWriter(PartFile& part) {
    if (part.writer != nullptr) {
      std::fflush(part.writer);
      std::fclose(part.writer);
      part.writer = nullptr;
      if (open_writers > 0) {
        --open_writers;
      }
    }
  }

  void ensureWriterSlot() {
    if (open_writers < kMaxOpenWriters) {
      return;
    }
    for (const auto& candidate : partitions) {
      if (candidate && candidate->writer != nullptr) {
        closeWriter(*candidate);
        return;
      }
    }
  }

  PartFile& require(std::uint32_t partition) {
    if (partition >= partitions.size() || !partitions[partition] ||
        partitions[partition]->dropped) {
      throw std::out_of_range("FileSpillStore partition does not exist");
    }
    return *partitions[partition];
  }
};

FileSpillStore::FileSpillStore(std::string directory) : impl_(std::make_unique<Impl>()) {
  namespace fs = std::filesystem;
  fs::path base;
  if (directory.empty()) {
    const char* tmpdir = std::getenv("TMPDIR");
    if (tmpdir != nullptr && tmpdir[0] != '\0') {
      base = tmpdir;
    } else {
      try {
        base = fs::temp_directory_path();
      } catch (const fs::filesystem_error&) {
        base = ".";
      }
    }
  } else {
    base = std::move(directory);
  }
  impl_->directory = (base / makeUniqueDirectoryName()).string();
  std::error_code ec;
  fs::create_directories(impl_->directory, ec);
  if (ec) {
    throw std::runtime_error("unable to create spill directory '" + impl_->directory +
                             "': " + ec.message());
  }
}

FileSpillStore::~FileSpillStore() {
  if (!impl_) {
    return;
  }
  for (auto& part : impl_->partitions) {
    if (part && part->writer != nullptr) {
      impl_->closeWriter(*part);
    }
  }
  std::error_code ec;
  std::filesystem::remove_all(impl_->directory, ec);
}

std::uint32_t FileSpillStore::createPartition() {
  auto part = std::make_shared<Impl::PartFile>();
  part->id = static_cast<std::uint32_t>(impl_->partitions.size());
  part->path = (std::filesystem::path(impl_->directory) /
                ("part_" + std::to_string(part->id) + ".bin"))
                   .string();
  impl_->partitions.push_back(std::move(part));
  return impl_->partitions.back()->id;
}

void FileSpillStore::appendRecord(std::uint32_t partition, const void* data, std::size_t size) {
  checkRecordSize(size);
  auto& part = impl_->require(partition);
  if (size != 0 && data == nullptr) {
    throw std::invalid_argument("FileSpillStore appendRecord received null data");
  }
  if (part.writer == nullptr) {
    impl_->ensureWriterSlot();
    part.writer = std::fopen(part.path.c_str(), "ab");
    if (part.writer == nullptr) {
      throw std::runtime_error("unable to open spill file '" + part.path + "'");
    }
    ++impl_->open_writers;
  }
  std::uint8_t header[4];
  encodeU32(header, static_cast<std::uint32_t>(size));
  if (std::fwrite(header, 1, sizeof(header), part.writer) != sizeof(header)) {
    throw std::runtime_error("unable to write spill record header");
  }
  if (size != 0 && std::fwrite(data, 1, size, part.writer) != size) {
    throw std::runtime_error("unable to write spill record payload");
  }
  part.bytes += size;
  ++part.records;
  impl_->total_bytes += size;
}

std::unique_ptr<SpillReader> FileSpillStore::openPartition(std::uint32_t partition) {
  auto& part = impl_->require(partition);
  impl_->closeWriter(part);
  return std::make_unique<FileSpillReader>(part.path);
}

void FileSpillStore::dropPartition(std::uint32_t partition) {
  if (partition >= impl_->partitions.size() || !impl_->partitions[partition]) {
    return;
  }
  auto& part = *impl_->partitions[partition];
  impl_->closeWriter(part);
  if (!part.dropped) {
    std::error_code ec;
    std::filesystem::remove(part.path, ec);
    part.dropped = true;
    part.records = 0;
  }
}

std::uint64_t FileSpillStore::bytesWritten() const {
  return impl_->total_bytes;
}

std::size_t FileSpillStore::recordCount(std::uint32_t partition) const {
  if (partition >= impl_->partitions.size() || !impl_->partitions[partition]) {
    return 0;
  }
  return impl_->partitions[partition]->records;
}

std::size_t FileSpillStore::partitionCount() const {
  return impl_->partitions.size();
}

const std::string& FileSpillStore::directory() const {
  return impl_->directory;
}

}  // namespace vagg
