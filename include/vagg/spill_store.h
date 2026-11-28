#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace vagg {

/// Pull-based reader over one logical spill partition.
///
/// `next()` returns a pointer to a record owned by the reader.  The pointer is
/// valid until the next call to `next()` or destruction of the reader.
class SpillReader {
 public:
  virtual ~SpillReader() = default;
  virtual bool next(const std::uint8_t** data, std::size_t* size) = 0;
  virtual std::uint64_t bytesRead() const = 0;
};

/// Abstract record-oriented spill storage.
///
/// Partitions are independent append-only streams.  A store implementation is
/// free to use memory, files, or any other medium; the aggregation engine only
/// keeps a small bounded working set in its MemoryPool.
class SpillStore {
 public:
  virtual ~SpillStore() = default;

  virtual std::uint32_t createPartition() = 0;
  virtual void appendRecord(std::uint32_t partition, const void* data, std::size_t size) = 0;
  virtual std::unique_ptr<SpillReader> openPartition(std::uint32_t partition) = 0;
  virtual void dropPartition(std::uint32_t partition) = 0;

  virtual std::uint64_t bytesWritten() const = 0;
  virtual std::size_t recordCount(std::uint32_t partition) const = 0;
  virtual std::size_t partitionCount() const = 0;

  void write(std::uint32_t partition, const void* data, std::size_t size) {
    appendRecord(partition, data, size);
  }
  std::unique_ptr<SpillReader> read(std::uint32_t partition) {
    return openPartition(partition);
  }
  std::uint64_t totalBytesWritten() const { return bytesWritten(); }
};

/// In-process spill store.  Useful for deterministic tests and for embedding
/// in environments where an external temporary directory is undesirable.
class MemorySpillStore final : public SpillStore {
 public:
  struct Impl;

  MemorySpillStore();
  ~MemorySpillStore() override;

  MemorySpillStore(const MemorySpillStore&) = delete;
  MemorySpillStore& operator=(const MemorySpillStore&) = delete;

  std::uint32_t createPartition() override;
  void appendRecord(std::uint32_t partition, const void* data, std::size_t size) override;
  std::unique_ptr<SpillReader> openPartition(std::uint32_t partition) override;
  void dropPartition(std::uint32_t partition) override;
  std::uint64_t bytesWritten() const override;
  std::size_t recordCount(std::uint32_t partition) const override;
  std::size_t partitionCount() const override;

 private:
  std::unique_ptr<Impl> impl_;
};

/// File-backed spill store.  Files live in a private directory below TMPDIR
/// (or the directory supplied to the constructor) and are removed on
/// destruction.
class FileSpillStore final : public SpillStore {
 public:
  struct Impl;

  explicit FileSpillStore(std::string directory = {});
  ~FileSpillStore() override;

  FileSpillStore(const FileSpillStore&) = delete;
  FileSpillStore& operator=(const FileSpillStore&) = delete;

  std::uint32_t createPartition() override;
  void appendRecord(std::uint32_t partition, const void* data, std::size_t size) override;
  std::unique_ptr<SpillReader> openPartition(std::uint32_t partition) override;
  void dropPartition(std::uint32_t partition) override;
  std::uint64_t bytesWritten() const override;
  std::size_t recordCount(std::uint32_t partition) const override;
  std::size_t partitionCount() const override;

  const std::string& directory() const;

 private:
  std::unique_ptr<Impl> impl_;
};

}  // namespace vagg
