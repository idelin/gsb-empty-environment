#ifndef COWFS_COWFS_HPP
#define COWFS_COWFS_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cowfs {

inline constexpr uint32_t kNodeMagic = 0x434F574EU;
inline constexpr uint32_t kSuperblockMagic = 0x434F5753U;
inline constexpr uint16_t kFormatVersion = 1U;
inline constexpr uint32_t kMinBlockSize = 2048U;
inline constexpr uint32_t kMaxBlockSize = 65536U;
inline constexpr uint32_t kMaxSnapshots = 64U;
inline constexpr uint32_t kNodeHeaderSize = 32U;
inline constexpr uint32_t kNodeItemSize = 24U;
inline constexpr uint32_t kCrcSize = 4U;
inline constexpr uint32_t kSuperblockHeaderSize = 64U;
inline constexpr uint32_t kSuperblockEntrySize = 24U;
inline constexpr uint64_t kNoGeneration = 0U;

enum class Error {
  OK = 0,
  CORRUPT_BLOCK,
  IO_ERROR,
  INVALID_ARGUMENT,
  INVALID_BLOCK,
  NO_SPACE,
  NOT_FOUND,
  ALREADY_EXISTS,
  NO_TRANSACTION,
  TRANSACTION_ACTIVE,
  TRANSACTION_PREPARED,
  TOO_MANY_SNAPSHOTS,
  SNAPSHOT_NOT_FOUND,
  BUSY
};

inline const char* error_name(Error error) noexcept {
  switch (error) {
    case Error::OK:
      return "OK";
    case Error::CORRUPT_BLOCK:
      return "CORRUPT_BLOCK";
    case Error::IO_ERROR:
      return "IO_ERROR";
    case Error::INVALID_ARGUMENT:
      return "INVALID_ARGUMENT";
    case Error::INVALID_BLOCK:
      return "INVALID_BLOCK";
    case Error::NO_SPACE:
      return "NO_SPACE";
    case Error::NOT_FOUND:
      return "NOT_FOUND";
    case Error::ALREADY_EXISTS:
      return "ALREADY_EXISTS";
    case Error::NO_TRANSACTION:
      return "NO_TRANSACTION";
    case Error::TRANSACTION_ACTIVE:
      return "TRANSACTION_ACTIVE";
    case Error::TRANSACTION_PREPARED:
      return "TRANSACTION_PREPARED";
    case Error::TOO_MANY_SNAPSHOTS:
      return "TOO_MANY_SNAPSHOTS";
    case Error::SNAPSHOT_NOT_FOUND:
      return "SNAPSHOT_NOT_FOUND";
    case Error::BUSY:
      return "BUSY";
  }
  return "UNKNOWN";
}

struct Status {
  Error code = Error::OK;
  std::string message;

  Status() = default;
  Status(Error error, std::string detail = {})
      : code(error), message(std::move(detail)) {}

  [[nodiscard]] bool ok() const noexcept { return code == Error::OK; }
  explicit operator bool() const noexcept { return ok(); }
};

inline Status ok_status() { return Status{}; }

inline Status make_error(Error error, std::string detail = {}) {
  return Status(error, std::move(detail));
}

inline uint32_t crc32c(const void* data, std::size_t length) noexcept;
inline uint32_t crc32c(const std::vector<uint8_t>& bytes) noexcept;

template <typename T>
class Result {
 public:
  Result(T value) : value_(std::move(value)), status_() {}
  Result(Status status) : value_(std::nullopt), status_(std::move(status)) {}

  [[nodiscard]] bool ok() const noexcept { return status_.ok(); }
  explicit operator bool() const noexcept { return ok(); }

  [[nodiscard]] const Status& status() const noexcept { return status_; }
  [[nodiscard]] Status& status() noexcept { return status_; }

  [[nodiscard]] const T& value() const& { return value_.value(); }
  [[nodiscard]] T& value() & { return value_.value(); }
  [[nodiscard]] T&& value() && { return std::move(value_.value()); }

  [[nodiscard]] const T& operator*() const& { return value(); }
  [[nodiscard]] T& operator*() & { return value(); }
  [[nodiscard]] const T* operator->() const { return &value(); }
  [[nodiscard]] T* operator->() { return &value(); }

 private:
  std::optional<T> value_;
  Status status_;
};

template <>
class Result<void> {
 public:
  Result() : status_() {}
  Result(Status status) : status_(std::move(status)) {}

  [[nodiscard]] bool ok() const noexcept { return status_.ok(); }
  explicit operator bool() const noexcept { return ok(); }
  [[nodiscard]] const Status& status() const noexcept { return status_; }
  [[nodiscard]] Status& status() noexcept { return status_; }

 private:
  Status status_;
};

namespace detail {

inline constexpr std::array<uint32_t, 256> make_crc32c_table() noexcept {
  std::array<uint32_t, 256> table{};
  for (uint32_t index = 0U; index < 256U; ++index) {
    uint32_t value = index;
    for (uint32_t bit = 0U; bit < 8U; ++bit) {
      if ((value & 1U) != 0U) {
        value = (value >> 1U) ^ 0x82F63B78U;
      } else {
        value >>= 1U;
      }
    }
    table[index] = value;
  }
  return table;
}

inline const std::array<uint32_t, 256>& crc32c_table() noexcept {
  static constexpr std::array<uint32_t, 256> table = make_crc32c_table();
  return table;
}

inline void put_u16(std::vector<uint8_t>& bytes, std::size_t offset,
                    uint16_t value) noexcept {
  bytes[offset] = static_cast<uint8_t>(value & 0xFFU);
  bytes[offset + 1U] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
}

inline void put_u32(std::vector<uint8_t>& bytes, std::size_t offset,
                    uint32_t value) noexcept {
  for (uint32_t index = 0U; index < 4U; ++index) {
    bytes[offset + index] =
        static_cast<uint8_t>((value >> (index * 8U)) & 0xFFU);
  }
}

inline void put_u64(std::vector<uint8_t>& bytes, std::size_t offset,
                    uint64_t value) noexcept {
  for (uint32_t index = 0U; index < 8U; ++index) {
    bytes[offset + index] =
        static_cast<uint8_t>((value >> (index * 8U)) & 0xFFU);
  }
}

inline uint16_t get_u16(const std::vector<uint8_t>& bytes,
                        std::size_t offset) noexcept {
  return static_cast<uint16_t>(
      static_cast<uint16_t>(bytes[offset]) |
      static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset + 1U]) << 8U));
}

inline uint32_t get_u32(const std::vector<uint8_t>& bytes,
                        std::size_t offset) noexcept {
  uint32_t value = 0U;
  for (uint32_t index = 0U; index < 4U; ++index) {
    value |= static_cast<uint32_t>(bytes[offset + index])
             << (index * 8U);
  }
  return value;
}

inline uint64_t get_u64(const std::vector<uint8_t>& bytes,
                        std::size_t offset) noexcept {
  uint64_t value = 0U;
  for (uint32_t index = 0U; index < 8U; ++index) {
    value |= static_cast<uint64_t>(bytes[offset + index])
             << (index * 8U);
  }
  return value;
}

inline void append_checksum(std::vector<uint8_t>& bytes,
                            std::size_t checksum_offset) noexcept {
  const uint32_t checksum =
      ::cowfs::crc32c(bytes.data(), checksum_offset);
  put_u32(bytes, checksum_offset, checksum);
}

inline bool verify_checksum(const std::vector<uint8_t>& bytes,
                            std::size_t checksum_offset) noexcept {
  if (bytes.size() < checksum_offset + kCrcSize) {
    return false;
  }
  const uint32_t expected = get_u32(bytes, checksum_offset);
  const uint32_t actual =
      ::cowfs::crc32c(bytes.data(), checksum_offset);
  return expected == actual;
}

}  // namespace detail

inline uint32_t crc32c(const void* data, std::size_t length) noexcept {
  const auto* bytes = static_cast<const uint8_t*>(data);
  uint32_t value = 0xFFFFFFFFU;
  const auto& table = detail::crc32c_table();
  for (std::size_t index = 0U; index < length; ++index) {
    const uint32_t table_index =
        (value ^ static_cast<uint32_t>(bytes[index])) & 0xFFU;
    value = table[table_index] ^ (value >> 8U);
  }
  return ~value;
}

inline uint32_t crc32c(const std::vector<uint8_t>& bytes) noexcept {
  return crc32c(bytes.data(), bytes.size());
}

struct NodeItem {
  uint64_t key = 0U;
  uint64_t value = 0U;
  uint64_t child_generation = 0U;
};

struct Node {
  uint64_t generation = 0U;
  uint16_t level = 0U;
  std::vector<NodeItem> items;

  [[nodiscard]] static uint32_t capacity(uint32_t block_size) noexcept;

  [[nodiscard]] Result<std::vector<uint8_t>> serialize(
      uint32_t block_size) const;

  [[nodiscard]] static Result<Node> deserialize(
      const std::vector<uint8_t>& block, uint64_t expected_generation);

  [[nodiscard]] static Result<Node> deserialize(
      const std::vector<uint8_t>& block);
};

inline uint32_t Node::capacity(uint32_t block_size) noexcept {
  if (block_size < kNodeHeaderSize + kCrcSize + kNodeItemSize) {
    return 0U;
  }
  return (block_size - kNodeHeaderSize - kCrcSize) / kNodeItemSize;
}

inline Result<std::vector<uint8_t>> Node::serialize(
    uint32_t block_size) const {
  const uint32_t max_items = capacity(block_size);
  if (max_items == 0U) {
    return Status(Error::INVALID_ARGUMENT, "block is too small for a node");
  }
  if (items.size() > static_cast<std::size_t>(max_items)) {
    return Status(Error::INVALID_ARGUMENT, "node has too many items");
  }
  if (generation == kNoGeneration) {
    return Status(Error::INVALID_ARGUMENT, "node generation must be non-zero");
  }

  std::vector<uint8_t> bytes(block_size, 0U);
  detail::put_u32(bytes, 0U, kNodeMagic);
  detail::put_u16(bytes, 4U, kFormatVersion);
  detail::put_u16(bytes, 6U, level);
  detail::put_u64(bytes, 8U, generation);
  detail::put_u32(bytes, 16U, static_cast<uint32_t>(items.size()));
  detail::put_u32(bytes, 20U, level == 0U ? 1U : 2U);
  detail::put_u32(bytes, 24U, block_size);
  detail::put_u32(bytes, 28U, 0U);

  std::size_t offset = kNodeHeaderSize;
  for (const NodeItem& item : items) {
    detail::put_u64(bytes, offset, item.key);
    detail::put_u64(bytes, offset + 8U, item.value);
    detail::put_u64(bytes, offset + 16U, item.child_generation);
    offset += kNodeItemSize;
  }

  const std::size_t checksum_offset =
      static_cast<std::size_t>(block_size) - kCrcSize;
  detail::append_checksum(bytes, checksum_offset);
  return bytes;
}

inline Result<Node> Node::deserialize(const std::vector<uint8_t>& block,
                                      uint64_t expected_generation) {
  if (block.size() < static_cast<std::size_t>(kNodeHeaderSize + kCrcSize)) {
    return Status(Error::CORRUPT_BLOCK, "node block is truncated");
  }
  if (!detail::verify_checksum(
          block, block.size() - static_cast<std::size_t>(kCrcSize))) {
    return Status(Error::CORRUPT_BLOCK, "node CRC32C mismatch");
  }
  if (detail::get_u32(block, 0U) != kNodeMagic) {
    return Status(Error::CORRUPT_BLOCK, "node magic mismatch");
  }
  if (detail::get_u16(block, 4U) != kFormatVersion) {
    return Status(Error::CORRUPT_BLOCK, "node format version mismatch");
  }

  const uint32_t stored_block_size = detail::get_u32(block, 24U);
  if (stored_block_size != block.size()) {
    return Status(Error::CORRUPT_BLOCK, "node block size mismatch");
  }

  Node node;
  node.level = detail::get_u16(block, 6U);
  node.generation = detail::get_u64(block, 8U);
  if (node.generation == kNoGeneration) {
    return Status(Error::CORRUPT_BLOCK, "node generation is zero");
  }
  if (node.generation != expected_generation) {
    return Status(Error::CORRUPT_BLOCK, "node generation mismatch");
  }

  const uint32_t item_count = detail::get_u32(block, 16U);
  const uint32_t max_items = Node::capacity(stored_block_size);
  if (item_count > max_items) {
    return Status(Error::CORRUPT_BLOCK, "node item count exceeds capacity");
  }
  const uint32_t flags = detail::get_u32(block, 20U);
  const uint32_t expected_flags = node.level == 0U ? 1U : 2U;
  if (flags != expected_flags) {
    return Status(Error::CORRUPT_BLOCK, "node level flags mismatch");
  }

  node.items.reserve(item_count);
  std::size_t offset = kNodeHeaderSize;
  for (uint32_t index = 0U; index < item_count; ++index) {
    NodeItem item;
    item.key = detail::get_u64(block, offset);
    item.value = detail::get_u64(block, offset + 8U);
    item.child_generation = detail::get_u64(block, offset + 16U);
    if (node.level > 0U && item.child_generation == kNoGeneration) {
      return Status(Error::CORRUPT_BLOCK,
                    "internal node has a zero child generation");
    }
    if (node.level == 0U && item.child_generation != 0U) {
      return Status(Error::CORRUPT_BLOCK,
                    "leaf node has a non-zero child generation");
    }
    node.items.push_back(item);
    offset += kNodeItemSize;
  }
  for (std::size_t index = 1U; index < node.items.size(); ++index) {
    if (node.items[index - 1U].key >= node.items[index].key) {
      return Status(Error::CORRUPT_BLOCK,
                    "node keys are not strictly sorted");
    }
  }
  return node;
}

inline Result<Node> Node::deserialize(const std::vector<uint8_t>& block) {
  if (block.size() < static_cast<std::size_t>(kNodeHeaderSize + kCrcSize)) {
    return Status(Error::CORRUPT_BLOCK, "node block is truncated");
  }
  const uint64_t generation = detail::get_u64(block, 8U);
  return deserialize(block, generation);
}

class BlockDevice {
 public:
  virtual ~BlockDevice() = default;

  [[nodiscard]] virtual uint32_t block_size() const noexcept = 0;
  [[nodiscard]] virtual uint64_t block_count() const noexcept = 0;

  [[nodiscard]] virtual Result<std::vector<uint8_t>> read_block(
      uint64_t block_id) const = 0;
  virtual Status write_block(uint64_t block_id,
                             const std::vector<uint8_t>& data) = 0;
  virtual Status flush() = 0;
};

class MemoryBlockDevice final : public BlockDevice {
 public:
  explicit MemoryBlockDevice(uint32_t block_size = 4096U,
                             uint64_t block_count = 4096U);

  [[nodiscard]] uint32_t block_size() const noexcept override {
    return block_size_;
  }
  [[nodiscard]] uint64_t block_count() const noexcept override {
    return block_count_;
  }

  [[nodiscard]] Result<std::vector<uint8_t>> read_block(
      uint64_t block_id) const override;
  Status write_block(uint64_t block_id,
                     const std::vector<uint8_t>& data) override;
  Status flush() override;

  Status flip_bit(uint64_t block_id, uint32_t bit_index);
  Status corrupt_byte(uint64_t block_id, uint32_t byte_offset,
                      uint8_t xor_mask);
  void set_fail_next_write(bool fail) noexcept { fail_next_write_ = fail; }
  void set_fail_next_flush(bool fail) noexcept { fail_next_flush_ = fail; }

  [[nodiscard]] uint64_t write_count() const noexcept { return write_count_; }
  [[nodiscard]] uint64_t flush_count() const noexcept { return flush_count_; }
  [[nodiscard]] bool last_flush_succeeded() const noexcept {
    return last_flush_succeeded_;
  }

 private:
  uint32_t block_size_;
  uint64_t block_count_;
  std::vector<uint8_t> data_;
  bool fail_next_write_ = false;
  bool fail_next_flush_ = false;
  bool last_flush_succeeded_ = true;
  uint64_t write_count_ = 0U;
  uint64_t flush_count_ = 0U;
};

inline MemoryBlockDevice::MemoryBlockDevice(uint32_t block_size,
                                            uint64_t block_count)
    : block_size_(block_size), block_count_(block_count) {
  if (block_size == 0U) {
    throw std::invalid_argument("block size must be non-zero");
  }
  const auto max_size =
      static_cast<uint64_t>(std::numeric_limits<std::size_t>::max());
  if (block_count > max_size / static_cast<uint64_t>(block_size)) {
    throw std::invalid_argument("memory block device is too large");
  }
  data_.assign(static_cast<std::size_t>(block_count) *
                   static_cast<std::size_t>(block_size),
               0U);
}

inline Result<std::vector<uint8_t>> MemoryBlockDevice::read_block(
    uint64_t block_id) const {
  if (block_id >= block_count_) {
    return Status(Error::INVALID_BLOCK, "block id is out of range");
  }
  const std::size_t offset =
      static_cast<std::size_t>(block_id) *
      static_cast<std::size_t>(block_size_);
  std::vector<uint8_t> bytes(
      data_.begin() + static_cast<std::ptrdiff_t>(offset),
      data_.begin() +
          static_cast<std::ptrdiff_t>(offset + block_size_));
  return bytes;
}

inline Status MemoryBlockDevice::write_block(
    uint64_t block_id, const std::vector<uint8_t>& data) {
  if (block_id >= block_count_) {
    return Status(Error::INVALID_BLOCK, "block id is out of range");
  }
  if (data.size() != block_size_) {
    return Status(Error::INVALID_ARGUMENT, "write size does not match block size");
  }
  if (fail_next_write_) {
    fail_next_write_ = false;
    return Status(Error::IO_ERROR, "injected write failure");
  }
  const std::size_t offset =
      static_cast<std::size_t>(block_id) *
      static_cast<std::size_t>(block_size_);
  std::copy(data.begin(), data.end(),
            data_.begin() + static_cast<std::ptrdiff_t>(offset));
  ++write_count_;
  return ok_status();
}

inline Status MemoryBlockDevice::flush() {
  ++flush_count_;
  if (fail_next_flush_) {
    fail_next_flush_ = false;
    last_flush_succeeded_ = false;
    return Status(Error::IO_ERROR, "injected flush failure");
  }
  last_flush_succeeded_ = true;
  return ok_status();
}

inline Status MemoryBlockDevice::flip_bit(uint64_t block_id,
                                          uint32_t bit_index) {
  if (block_id >= block_count_) {
    return Status(Error::INVALID_BLOCK, "block id is out of range");
  }
  if (bit_index >= block_size_ * 8U) {
    return Status(Error::INVALID_ARGUMENT, "bit index is out of range");
  }
  const std::size_t offset =
      static_cast<std::size_t>(block_id) *
          static_cast<std::size_t>(block_size_) +
      static_cast<std::size_t>(bit_index / 8U);
  data_[offset] ^= static_cast<uint8_t>(1U << (bit_index % 8U));
  return ok_status();
}

inline Status MemoryBlockDevice::corrupt_byte(uint64_t block_id,
                                              uint32_t byte_offset,
                                              uint8_t xor_mask) {
  if (block_id >= block_count_) {
    return Status(Error::INVALID_BLOCK, "block id is out of range");
  }
  if (byte_offset >= block_size_) {
    return Status(Error::INVALID_ARGUMENT, "byte offset is out of range");
  }
  const std::size_t offset =
      static_cast<std::size_t>(block_id) *
          static_cast<std::size_t>(block_size_) +
      static_cast<std::size_t>(byte_offset);
  data_[offset] ^= xor_mask;
  return ok_status();
}

struct SnapshotInfo {
  uint64_t id = 0U;
  uint64_t root_id = 0U;
  uint64_t root_generation = 0U;
};

struct Stats {
  uint64_t committed_generation = 0U;
  uint64_t total_blocks = 0U;
  uint64_t used_blocks = 0U;
  uint64_t free_blocks = 0U;
  uint64_t snapshot_count = 0U;
  uint64_t allocation_events = 0U;
  uint64_t pending_allocations = 0U;
  uint64_t deferred_frees = 0U;
};

struct AuditReport {
  bool ok = false;
  uint64_t total_blocks = 0U;
  uint64_t reserved_superblock_blocks = 0U;
  uint64_t live_blocks = 0U;
  uint64_t free_blocks = 0U;
  uint64_t bitmap_mismatches = 0U;
  uint64_t refcount_mismatches = 0U;
  std::string diagnostic;
};

class CowFilesystem {
 public:
  static Result<std::unique_ptr<CowFilesystem>> format(
      std::shared_ptr<BlockDevice> device);
  static Result<std::unique_ptr<CowFilesystem>> open(
      std::shared_ptr<BlockDevice> device);
  static Result<std::unique_ptr<CowFilesystem>> recover(
      std::shared_ptr<BlockDevice> device);

  ~CowFilesystem();
  CowFilesystem(const CowFilesystem&) = delete;
  CowFilesystem& operator=(const CowFilesystem&) = delete;
  CowFilesystem(CowFilesystem&&) = delete;
  CowFilesystem& operator=(CowFilesystem&&) = delete;

  [[nodiscard]] Result<uint64_t> begin_transaction();
  [[nodiscard]] Result<uint64_t> begin_snapshot_transaction(uint64_t snapshot_id);
  [[nodiscard]] Status put(uint64_t key, uint64_t value);
  [[nodiscard]] Status erase(uint64_t key);

  [[nodiscard]] Status insert(uint64_t key, uint64_t value);

  [[nodiscard]] Result<uint64_t> get(uint64_t key) const;
  [[nodiscard]] Result<uint64_t> get_snapshot(uint64_t snapshot_id,
                                               uint64_t key) const;

  [[nodiscard]] Status prepare();

  [[nodiscard]] Status commit();
  [[nodiscard]] Status abort();

  [[nodiscard]] Result<uint64_t> create_snapshot();
  [[nodiscard]] Result<uint64_t> create_snapshot(uint64_t root_id);
  [[nodiscard]] Result<uint64_t> create_snapshot_from_root(uint64_t root_id);
  [[nodiscard]] Status drop_snapshot(uint64_t snapshot_id);

  [[nodiscard]] Result<Node> read_node(uint64_t block_id,
                                       uint64_t expected_generation) const;
  [[nodiscard]] Result<uint64_t> leaf_block_for_key(uint64_t key) const;
  [[nodiscard]] Result<uint64_t> snapshot_leaf_block_for_key(
      uint64_t snapshot_id, uint64_t key) const;

  [[nodiscard]] uint64_t root_id() const noexcept { return root_.root_id; }
  [[nodiscard]] uint64_t root_generation() const noexcept {
    return root_.root_generation;
  }
  [[nodiscard]] uint64_t generation() const noexcept { return generation_; }
  [[nodiscard]] uint32_t block_size() const noexcept { return block_size_; }
  [[nodiscard]] uint64_t block_count() const noexcept { return block_count_; }
  [[nodiscard]] uint64_t physical_refcount(uint64_t block_id) const;
  [[nodiscard]] bool is_block_allocated(uint64_t block_id) const;
  [[nodiscard]] std::vector<SnapshotInfo> snapshots() const {
    return snapshots_;
  }
  [[nodiscard]] std::vector<NodeItem> items() const;
  [[nodiscard]] std::vector<NodeItem> snapshot_items(uint64_t snapshot_id) const;
  [[nodiscard]] Stats stats() const;
  [[nodiscard]] Result<AuditReport> audit() const;

  [[nodiscard]] bool transaction_active() const noexcept {
    return tx_.active;
  }
  [[nodiscard]] bool transaction_prepared() const noexcept {
    return tx_.prepared;
  }
  [[nodiscard]] uint64_t transaction_generation() const noexcept {
    return tx_.active ? tx_.generation : 0U;
  }

 private:
  struct RootRecord {
    uint64_t root_id = 0U;
    uint64_t root_generation = 0U;
  };

  struct BlockMeta {
    uint64_t generation = 0U;
    uint64_t refs = 0U;
  };

  struct WritableNode {
    RootRecord ref;
    Node node;
    bool copied = false;
  };

  struct InsertOutcome {
    RootRecord ref;
    uint64_t min_key = 0U;
    uint16_t level = 0U;
    bool split = false;
    RootRecord right;
    uint64_t separator = 0U;
  };

  struct EraseOutcome {
    RootRecord ref;
    uint64_t min_key = 0U;
    uint16_t level = 0U;
    bool empty = false;
  };

  struct Transaction {
    bool active = false;
    bool prepared = false;
    bool modified = false;
    bool target_snapshot = false;
    uint64_t snapshot_id = 0U;
    uint64_t generation = 0U;
    RootRecord original_root;
    RootRecord current_root;
    bool working_root_owned = false;
    std::vector<uint64_t> allocations;
    std::vector<uint64_t> deferred_free;
  };

  struct Superblock {
    uint64_t generation = 0U;
    uint32_t block_size = 0U;
    uint64_t total_blocks = 0U;
    RootRecord root;
    uint64_t next_snapshot_id = 0U;
    std::vector<SnapshotInfo> snapshots;
  };

  explicit CowFilesystem(std::shared_ptr<BlockDevice> device);

  static Result<std::vector<uint8_t>> encode_superblock(
      const Superblock& superblock, uint32_t block_size);
  static Result<Superblock> decode_superblock(
      const std::vector<uint8_t>& bytes, uint32_t expected_block_size);

  [[nodiscard]] Status load_superblocks(Superblock& selected,
                                        uint32_t& selected_slot) const;
  [[nodiscard]] Status write_superblock(const Superblock& superblock);
  [[nodiscard]] Status write_node(const Node& node, uint64_t block_id);
  [[nodiscard]] Status retain_block(uint64_t block_id);
  [[nodiscard]] Status release_block(uint64_t block_id);
  [[nodiscard]] Result<uint64_t> allocate_block();
  [[nodiscard]] Result<WritableNode> make_writable(const RootRecord& ref);
  [[nodiscard]] Result<InsertOutcome> insert_rec(const RootRecord& ref,
                                                 uint64_t key,
                                                 uint64_t value);
  [[nodiscard]] Result<EraseOutcome> erase_rec(const RootRecord& ref,
                                               uint64_t key);
  [[nodiscard]] Result<uint64_t> lookup(const RootRecord& ref,
                                        uint64_t key) const;
  [[nodiscard]] Result<uint64_t> find_leaf(const RootRecord& ref,
                                           uint64_t key) const;
  [[nodiscard]] static std::size_t choose_child(
      const std::vector<NodeItem>& items, uint64_t key) noexcept;
  [[nodiscard]] static bool same_ref(const RootRecord& left,
                                     const RootRecord& right) noexcept;

  [[nodiscard]] Status rebuild_live_state(
      const RootRecord& root, const std::vector<SnapshotInfo>& snapshots,
      std::vector<bool>& used,
      std::unordered_map<uint64_t, BlockMeta>& metadata) const;
  [[nodiscard]] Status rebuild_current_state();
  [[nodiscard]] Status finish_transaction_commit(const Superblock& superblock);
  void discard_transaction_state();
  [[nodiscard]] Status flush_device();
  [[nodiscard]] Superblock current_superblock() const;
  [[nodiscard]] std::optional<std::size_t> snapshot_index(
      uint64_t snapshot_id) const;
  [[nodiscard]] RootRecord root_for_snapshot(uint64_t snapshot_id) const;

  std::shared_ptr<BlockDevice> device_;
  uint32_t block_size_ = 0U;
  uint64_t block_count_ = 0U;
  uint64_t generation_ = 0U;
  uint32_t active_slot_ = 0U;
  RootRecord root_;
  uint64_t next_snapshot_id_ = 0U;
  std::vector<SnapshotInfo> snapshots_;
  std::vector<bool> used_;
  std::unordered_map<uint64_t, BlockMeta> metadata_;
  Transaction tx_;
  uint64_t allocation_events_ = 0U;
  uint64_t alloc_hint_ = 2U;
};

inline CowFilesystem::CowFilesystem(std::shared_ptr<BlockDevice> device)
    : device_(std::move(device)) {}

inline CowFilesystem::~CowFilesystem() = default;

inline Result<std::vector<uint8_t>> CowFilesystem::encode_superblock(
    const Superblock& superblock, uint32_t block_size) {
  if (block_size < kMinBlockSize || block_size > kMaxBlockSize) {
    return Status(Error::INVALID_ARGUMENT, "unsupported superblock block size");
  }
  if (superblock.snapshots.size() > static_cast<std::size_t>(kMaxSnapshots)) {
    return Status(Error::TOO_MANY_SNAPSHOTS, "snapshot limit reached");
  }
  const std::size_t entries_end =
      static_cast<std::size_t>(kSuperblockHeaderSize) +
      superblock.snapshots.size() * static_cast<std::size_t>(kSuperblockEntrySize);
  if (entries_end + kCrcSize > block_size) {
    return Status(Error::NO_SPACE, "snapshots do not fit in superblock");
  }

  std::vector<uint8_t> bytes(block_size, 0U);
  detail::put_u32(bytes, 0U, kSuperblockMagic);
  detail::put_u16(bytes, 4U, kFormatVersion);
  detail::put_u16(bytes, 6U, 0U);
  detail::put_u32(bytes, 8U, block_size);
  detail::put_u32(bytes, 12U, static_cast<uint32_t>(superblock.snapshots.size()));
  detail::put_u64(bytes, 16U, superblock.generation);
  detail::put_u64(bytes, 24U, superblock.root.root_id);
  detail::put_u64(bytes, 32U, superblock.root.root_generation);
  detail::put_u64(bytes, 40U, superblock.next_snapshot_id);
  detail::put_u64(bytes, 48U, superblock.total_blocks);
  detail::put_u32(bytes, 56U, kMaxSnapshots);
  detail::put_u32(bytes, 60U, 0U);

  std::size_t offset = kSuperblockHeaderSize;
  for (const SnapshotInfo& snapshot : superblock.snapshots) {
    detail::put_u64(bytes, offset, snapshot.id);
    detail::put_u64(bytes, offset + 8U, snapshot.root_id);
    detail::put_u64(bytes, offset + 16U, snapshot.root_generation);
    offset += kSuperblockEntrySize;
  }
  detail::append_checksum(
      bytes, static_cast<std::size_t>(block_size) - kCrcSize);
  return bytes;
}

inline Result<CowFilesystem::Superblock> CowFilesystem::decode_superblock(
    const std::vector<uint8_t>& bytes, uint32_t expected_block_size) {
  if (bytes.size() != expected_block_size ||
      bytes.size() < static_cast<std::size_t>(kSuperblockHeaderSize + kCrcSize)) {
    return Status(Error::CORRUPT_BLOCK, "superblock block size mismatch");
  }
  if (!detail::verify_checksum(
          bytes, bytes.size() - static_cast<std::size_t>(kCrcSize))) {
    return Status(Error::CORRUPT_BLOCK, "superblock CRC32C mismatch");
  }
  if (detail::get_u32(bytes, 0U) != kSuperblockMagic) {
    return Status(Error::CORRUPT_BLOCK, "superblock magic mismatch");
  }
  if (detail::get_u16(bytes, 4U) != kFormatVersion) {
    return Status(Error::CORRUPT_BLOCK, "superblock version mismatch");
  }
  if (detail::get_u32(bytes, 8U) != expected_block_size) {
    return Status(Error::CORRUPT_BLOCK, "superblock stores another block size");
  }

  Superblock superblock;
  superblock.generation = detail::get_u64(bytes, 16U);
  superblock.block_size = detail::get_u32(bytes, 8U);
  superblock.root.root_id = detail::get_u64(bytes, 24U);
  superblock.root.root_generation = detail::get_u64(bytes, 32U);
  superblock.next_snapshot_id = detail::get_u64(bytes, 40U);
  superblock.total_blocks = detail::get_u64(bytes, 48U);
  const uint32_t snapshot_count = detail::get_u32(bytes, 12U);
  const uint32_t encoded_limit = detail::get_u32(bytes, 56U);

  if (superblock.generation == 0U || superblock.root.root_id < 2U ||
      superblock.root.root_generation == 0U ||
      superblock.next_snapshot_id == 0U || superblock.total_blocks < 3U) {
    return Status(Error::CORRUPT_BLOCK, "superblock fields are invalid");
  }
  if (encoded_limit != kMaxSnapshots ||
      snapshot_count > static_cast<uint32_t>(kMaxSnapshots)) {
    return Status(Error::CORRUPT_BLOCK, "unsupported snapshot limit");
  }
  const std::size_t available_entries =
      (bytes.size() - static_cast<std::size_t>(kSuperblockHeaderSize) -
       static_cast<std::size_t>(kCrcSize)) /
      static_cast<std::size_t>(kSuperblockEntrySize);
  if (snapshot_count > available_entries) {
    return Status(Error::CORRUPT_BLOCK, "snapshot directory is truncated");
  }

  superblock.snapshots.reserve(snapshot_count);
  std::size_t offset = kSuperblockHeaderSize;
  for (uint32_t index = 0U; index < snapshot_count; ++index) {
    SnapshotInfo snapshot;
    snapshot.id = detail::get_u64(bytes, offset);
    snapshot.root_id = detail::get_u64(bytes, offset + 8U);
    snapshot.root_generation = detail::get_u64(bytes, offset + 16U);
    if (snapshot.id == 0U || snapshot.root_id < 2U ||
        snapshot.root_generation == 0U) {
      return Status(Error::CORRUPT_BLOCK, "snapshot entry is invalid");
    }
    superblock.snapshots.push_back(snapshot);
    offset += kSuperblockEntrySize;
  }
  return superblock;
}

inline Status CowFilesystem::load_superblocks(Superblock& selected,
                                              uint32_t& selected_slot) const {
  std::optional<Superblock> first;
  std::optional<Superblock> second;
  Status first_error(Error::CORRUPT_BLOCK, "superblock slot 0 is invalid");
  Status second_error(Error::CORRUPT_BLOCK, "superblock slot 1 is invalid");

  Result<std::vector<uint8_t>> block0 = device_->read_block(0U);
  if (!block0.ok()) {
    return block0.status();
  }
  Result<Superblock> decoded0 =
      decode_superblock(block0.value(), block_size_);
  if (decoded0.ok()) {
    first = std::move(decoded0.value());
  } else {
    first_error = decoded0.status();
  }

  Result<std::vector<uint8_t>> block1 = device_->read_block(1U);
  if (!block1.ok()) {
    return block1.status();
  }
  Result<Superblock> decoded1 =
      decode_superblock(block1.value(), block_size_);
  if (decoded1.ok()) {
    second = std::move(decoded1.value());
  } else {
    second_error = decoded1.status();
  }

  if (!first.has_value() && !second.has_value()) {
    return Status(Error::CORRUPT_BLOCK,
                  "no valid superblock (" + first_error.message + "; " +
                      second_error.message + ")");
  }
  if (first.has_value() &&
      (!second.has_value() ||
       first->generation >= second->generation)) {
    selected = std::move(first.value());
    selected_slot = 0U;
  } else {
    selected = std::move(second.value());
    selected_slot = 1U;
  }
  return ok_status();
}

inline Status CowFilesystem::write_superblock(
    const Superblock& superblock) {
  Result<std::vector<uint8_t>> encoded =
      encode_superblock(superblock, block_size_);
  if (!encoded.ok()) {
    return encoded.status();
  }
  const uint32_t target_slot = (active_slot_ + 1U) % 2U;
  Status status = device_->write_block(target_slot, encoded.value());
  if (!status.ok()) {
    return status;
  }
  status = device_->flush();
  if (!status.ok()) {
    return status;
  }
  active_slot_ = target_slot;
  return ok_status();
}

inline Result<std::unique_ptr<CowFilesystem>> CowFilesystem::format(
    std::shared_ptr<BlockDevice> device) {
  if (!device) {
    return Status(Error::INVALID_ARGUMENT, "block device is null");
  }
  const uint32_t block_size = device->block_size();
  const uint64_t block_count = device->block_count();
  if (block_size < kMinBlockSize || block_size > kMaxBlockSize) {
    return Status(Error::INVALID_ARGUMENT, "unsupported block size");
  }
  if (block_count < 3U) {
    return Status(Error::NO_SPACE, "block device is too small");
  }
  const uint32_t max_items = Node::capacity(block_size);
  if (max_items < 4U) {
    return Status(Error::NO_SPACE, "block size does not fit a B-tree node");
  }

  std::unique_ptr<CowFilesystem> filesystem(
      new CowFilesystem(std::move(device)));
  filesystem->block_size_ = block_size;
  filesystem->block_count_ = block_count;

  const std::vector<uint8_t> zero(block_size, 0U);
  Status status = filesystem->device_->write_block(0U, zero);
  if (!status.ok()) {
    return status;
  }
  status = filesystem->device_->write_block(1U, zero);
  if (!status.ok()) {
    return status;
  }

  Node root_node;
  root_node.generation = 1U;
  root_node.level = 0U;
  filesystem->root_ = RootRecord{2U, 1U};
  filesystem->generation_ = 1U;
  filesystem->next_snapshot_id_ = 1U;
  status = filesystem->write_node(root_node, 2U);
  if (!status.ok()) {
    return status;
  }

  Superblock superblock = filesystem->current_superblock();
  filesystem->active_slot_ = 1U;
  status = filesystem->write_superblock(superblock);
  if (!status.ok()) {
    return status;
  }
  status = filesystem->device_->flush();
  if (!status.ok()) {
    return status;
  }
  status = filesystem->rebuild_current_state();
  if (!status.ok()) {
    return status;
  }
  return filesystem;
}

inline Result<std::unique_ptr<CowFilesystem>> CowFilesystem::open(
    std::shared_ptr<BlockDevice> device) {
  if (!device) {
    return Status(Error::INVALID_ARGUMENT, "block device is null");
  }
  const uint32_t block_size = device->block_size();
  if (block_size < kMinBlockSize || block_size > kMaxBlockSize) {
    return Status(Error::INVALID_ARGUMENT, "unsupported block size");
  }
  std::unique_ptr<CowFilesystem> filesystem(
      new CowFilesystem(std::move(device)));
  filesystem->block_size_ = block_size;
  filesystem->block_count_ = filesystem->device_->block_count();

  Superblock superblock;
  uint32_t slot = 0U;
  Status status = filesystem->load_superblocks(superblock, slot);
  if (!status.ok()) {
    return status;
  }
  if (superblock.total_blocks > filesystem->block_count_) {
    return Status(Error::CORRUPT_BLOCK,
                  "superblock refers to missing physical blocks");
  }
  if (superblock.snapshots.size() > static_cast<std::size_t>(kMaxSnapshots)) {
    return Status(Error::CORRUPT_BLOCK, "snapshot count exceeds limit");
  }

  filesystem->block_count_ = superblock.total_blocks;
  filesystem->generation_ = superblock.generation;
  filesystem->active_slot_ = slot;
  filesystem->root_ = superblock.root;
  filesystem->next_snapshot_id_ = superblock.next_snapshot_id;
  filesystem->snapshots_ = std::move(superblock.snapshots);

  status = filesystem->rebuild_current_state();
  if (!status.ok()) {
    return status;
  }
  return filesystem;
}

inline Result<std::unique_ptr<CowFilesystem>> CowFilesystem::recover(
    std::shared_ptr<BlockDevice> device) {
  return open(std::move(device));
}

inline Result<Node> CowFilesystem::read_node(
    uint64_t block_id, uint64_t expected_generation) const {
  if (block_id >= block_count_) {
    return Status(Error::INVALID_BLOCK, "block id is out of range");
  }
  Result<std::vector<uint8_t>> bytes = device_->read_block(block_id);
  if (!bytes.ok()) {
    return bytes.status();
  }
  Result<Node> node = Node::deserialize(bytes.value(), expected_generation);
  if (!node.ok()) {
    return Status(node.status().code,
                  "block " + std::to_string(block_id) + ": " +
                      node.status().message);
  }
  return node;
}

inline Status CowFilesystem::write_node(const Node& node,
                                        uint64_t block_id) {
  Result<std::vector<uint8_t>> bytes = node.serialize(block_size_);
  if (!bytes.ok()) {
    return bytes.status();
  }
  return device_->write_block(block_id, bytes.value());
}

inline Status CowFilesystem::flush_device() { return device_->flush(); }

inline Status CowFilesystem::retain_block(uint64_t block_id) {
  auto iterator = metadata_.find(block_id);
  if (iterator == metadata_.end() || !used_[block_id]) {
    return Status(Error::CORRUPT_BLOCK,
                  "attempted to retain an unallocated block");
  }
  if (iterator->second.refs == std::numeric_limits<uint64_t>::max()) {
    return Status(Error::CORRUPT_BLOCK, "block reference count overflow");
  }
  ++iterator->second.refs;
  return ok_status();
}

inline Status CowFilesystem::release_block(uint64_t block_id) {
  auto iterator = metadata_.find(block_id);
  if (iterator == metadata_.end() || iterator->second.refs == 0U) {
    return Status(Error::CORRUPT_BLOCK,
                  "attempted to release an unreferenced block");
  }
  --iterator->second.refs;
  if (iterator->second.refs == 0U && tx_.active) {
    tx_.deferred_free.push_back(block_id);
  }
  return ok_status();
}

inline Result<uint64_t> CowFilesystem::allocate_block() {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "allocation requires a transaction");
  }
  for (uint64_t block_id = alloc_hint_; block_id < block_count_; ++block_id) {
    if (!used_[block_id]) {
      used_[block_id] = true;
      metadata_[block_id] = BlockMeta{tx_.generation, 0U};
      tx_.allocations.push_back(block_id);
      alloc_hint_ = block_id + 1U;
      ++allocation_events_;
      return block_id;
    }
  }
  return Status(Error::NO_SPACE, "physical block space exhausted");
}

inline bool CowFilesystem::same_ref(const RootRecord& left,
                                    const RootRecord& right) noexcept {
  return left.root_id == right.root_id &&
         left.root_generation == right.root_generation;
}

inline std::size_t CowFilesystem::choose_child(
    const std::vector<NodeItem>& items, uint64_t key) noexcept {
  std::size_t low = 0U;
  std::size_t high = items.size();
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2U;
    if (items[middle].key <= key) {
      low = middle + 1U;
    } else {
      high = middle;
    }
  }
  return low == 0U ? 0U : low - 1U;
}

inline Result<CowFilesystem::WritableNode> CowFilesystem::make_writable(
    const RootRecord& ref) {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "write requires a transaction");
  }
  auto metadata_iterator = metadata_.find(ref.root_id);
  if (metadata_iterator == metadata_.end()) {
    return Status(Error::CORRUPT_BLOCK, "node metadata is missing");
  }
  if (metadata_iterator->second.refs == 0U) {
    return Status(Error::CORRUPT_BLOCK, "node has no physical reference");
  }

  Result<Node> read = read_node(ref.root_id, ref.root_generation);
  if (!read.ok()) {
    return read.status();
  }
  if (read.value().generation > tx_.generation) {
    return Status(Error::CORRUPT_BLOCK,
                  "node generation is newer than the transaction");
  }

  const bool generation_requires_copy =
      read.value().generation < tx_.generation;
  const bool shared_requires_copy = metadata_iterator->second.refs != 1U;
  if (!generation_requires_copy && !shared_requires_copy) {
    WritableNode writable;
    writable.ref = ref;
    writable.node = std::move(read.value());
    writable.copied = false;
    return writable;
  }

  Result<uint64_t> allocated = allocate_block();
  if (!allocated.ok()) {
    return allocated.status();
  }
  Node copied = std::move(read.value());
  copied.generation = tx_.generation;
  if (copied.level > 0U) {
    for (const NodeItem& item : copied.items) {
      Status status = retain_block(item.value);
      if (!status.ok()) {
        return status;
      }
    }
  }
  tx_.deferred_free.push_back(ref.root_id);

  WritableNode writable;
  writable.ref = RootRecord{allocated.value(), tx_.generation};
  writable.node = std::move(copied);
  writable.copied = true;
  return writable;
}

inline Result<CowFilesystem::InsertOutcome> CowFilesystem::insert_rec(
    const RootRecord& ref, uint64_t key, uint64_t value) {
  Result<WritableNode> writable_result = make_writable(ref);
  if (!writable_result.ok()) {
    return writable_result.status();
  }
  WritableNode writable = std::move(writable_result.value());
  Node node = std::move(writable.node);
  const RootRecord output_ref{writable.ref.root_id, tx_.generation};
  const uint32_t max_items = Node::capacity(block_size_);

  if (node.level == 0U) {
    std::size_t low = 0U;
    std::size_t high = node.items.size();
    while (low < high) {
      const std::size_t middle = low + (high - low) / 2U;
      if (node.items[middle].key < key) {
        low = middle + 1U;
      } else {
        high = middle;
      }
    }
    if (low < node.items.size() && node.items[low].key == key) {
      node.items[low].value = value;
    } else {
      NodeItem item;
      item.key = key;
      item.value = value;
      item.child_generation = 0U;
      node.items.insert(node.items.begin() + static_cast<std::ptrdiff_t>(low),
                        item);
    }

    InsertOutcome outcome;
    outcome.ref = output_ref;
    outcome.level = 0U;
    if (node.items.size() > static_cast<std::size_t>(max_items)) {
      const std::size_t middle = node.items.size() / 2U;
      Node right;
      right.generation = tx_.generation;
      right.level = 0U;
      right.items.assign(
          node.items.begin() + static_cast<std::ptrdiff_t>(middle),
          node.items.end());
      node.items.erase(
          node.items.begin() + static_cast<std::ptrdiff_t>(middle),
          node.items.end());

      Result<uint64_t> right_id = allocate_block();
      if (!right_id.ok()) {
        return right_id.status();
      }
      Status status = write_node(node, output_ref.root_id);
      if (!status.ok()) {
        return status;
      }
      status = write_node(right, right_id.value());
      if (!status.ok()) {
        return status;
      }
      outcome.min_key = node.items.front().key;
      outcome.split = true;
      outcome.right = RootRecord{right_id.value(), tx_.generation};
      outcome.separator = right.items.front().key;
      return outcome;
    }

    Status status = write_node(node, output_ref.root_id);
    if (!status.ok()) {
      return status;
    }
    outcome.min_key = node.items.front().key;
    return outcome;
  }

  if (node.items.empty()) {
    return Status(Error::CORRUPT_BLOCK, "internal node is empty");
  }
  const std::size_t child_index = choose_child(node.items, key);
  const RootRecord old_child{node.items[child_index].value,
                             node.items[child_index].child_generation};
  Result<InsertOutcome> child_result = insert_rec(old_child, key, value);
  if (!child_result.ok()) {
    return child_result.status();
  }
  InsertOutcome child = std::move(child_result.value());

  if (!same_ref(child.ref, old_child)) {
    Status status = retain_block(child.ref.root_id);
    if (!status.ok()) {
      return status;
    }
    status = release_block(old_child.root_id);
    if (!status.ok()) {
      return status;
    }
    node.items[child_index].value = child.ref.root_id;
    node.items[child_index].child_generation = child.ref.root_generation;
  }
  node.items[child_index].key = child.min_key;

  if (child.split) {
    Status status = retain_block(child.right.root_id);
    if (!status.ok()) {
      return status;
    }
    NodeItem separator;
    separator.key = child.separator;
    separator.value = child.right.root_id;
    separator.child_generation = child.right.root_generation;
    node.items.insert(
        node.items.begin() +
            static_cast<std::ptrdiff_t>(child_index + 1U),
        separator);
  }

  InsertOutcome outcome;
  outcome.ref = output_ref;
  outcome.level = node.level;
  if (node.items.size() > static_cast<std::size_t>(max_items)) {
    const std::size_t middle = node.items.size() / 2U;
    Node right;
    right.generation = tx_.generation;
    right.level = node.level;
    right.items.assign(
        node.items.begin() + static_cast<std::ptrdiff_t>(middle),
        node.items.end());
    node.items.erase(
        node.items.begin() + static_cast<std::ptrdiff_t>(middle),
        node.items.end());

    Result<uint64_t> right_id = allocate_block();
    if (!right_id.ok()) {
      return right_id.status();
    }
    Status status = write_node(node, output_ref.root_id);
    if (!status.ok()) {
      return status;
    }
    status = write_node(right, right_id.value());
    if (!status.ok()) {
      return status;
    }
    outcome.min_key = node.items.front().key;
    outcome.split = true;
    outcome.right = RootRecord{right_id.value(), tx_.generation};
    outcome.separator = right.items.front().key;
    return outcome;
  }

  Status status = write_node(node, output_ref.root_id);
  if (!status.ok()) {
    return status;
  }
  outcome.min_key = node.items.front().key;
  return outcome;
}

inline Result<CowFilesystem::EraseOutcome> CowFilesystem::erase_rec(
    const RootRecord& ref, uint64_t key) {
  Result<WritableNode> writable_result = make_writable(ref);
  if (!writable_result.ok()) {
    return writable_result.status();
  }
  WritableNode writable = std::move(writable_result.value());
  Node node = std::move(writable.node);
  const RootRecord output_ref{writable.ref.root_id, tx_.generation};

  if (node.level == 0U) {
    std::size_t low = 0U;
    std::size_t high = node.items.size();
    while (low < high) {
      const std::size_t middle = low + (high - low) / 2U;
      if (node.items[middle].key < key) {
        low = middle + 1U;
      } else {
        high = middle;
      }
    }
    if (low >= node.items.size() || node.items[low].key != key) {
      return Status(Error::NOT_FOUND, "key not found");
    }
    node.items.erase(node.items.begin() + static_cast<std::ptrdiff_t>(low));

    EraseOutcome outcome;
    outcome.ref = output_ref;
    outcome.level = 0U;
    outcome.empty = node.items.empty();
    if (!node.items.empty()) {
      outcome.min_key = node.items.front().key;
    }
    Status status = write_node(node, output_ref.root_id);
    if (!status.ok()) {
      return status;
    }
    return outcome;
  }

  if (node.items.empty()) {
    return Status(Error::CORRUPT_BLOCK, "internal node is empty");
  }
  const std::size_t child_index = choose_child(node.items, key);
  const RootRecord old_child{node.items[child_index].value,
                             node.items[child_index].child_generation};
  Result<EraseOutcome> child_result = erase_rec(old_child, key);
  if (!child_result.ok()) {
    return child_result.status();
  }
  EraseOutcome child = std::move(child_result.value());

  if (child.empty) {
    Status status = release_block(old_child.root_id);
    if (!status.ok()) {
      return status;
    }
    if (!same_ref(child.ref, old_child)) {
      tx_.deferred_free.push_back(child.ref.root_id);
    }
    node.items.erase(
        node.items.begin() + static_cast<std::ptrdiff_t>(child_index));
  } else {
    if (!same_ref(child.ref, old_child)) {
      Status status = retain_block(child.ref.root_id);
      if (!status.ok()) {
        return status;
      }
      status = release_block(old_child.root_id);
      if (!status.ok()) {
        return status;
      }
      node.items[child_index].value = child.ref.root_id;
      node.items[child_index].child_generation =
          child.ref.root_generation;
    }
    node.items[child_index].key = child.min_key;
  }

  EraseOutcome outcome;
  outcome.ref = output_ref;
  outcome.level = node.level;
  outcome.empty = node.items.empty();
  if (outcome.empty) {
    return outcome;
  }
  outcome.min_key = node.items.front().key;
  Status status = write_node(node, output_ref.root_id);
  if (!status.ok()) {
    return status;
  }
  return outcome;
}

inline Status CowFilesystem::put(uint64_t key, uint64_t value) {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "put requires an open transaction");
  }
  if (tx_.prepared) {
    return Status(Error::TRANSACTION_PREPARED,
                  "transaction is already prepared");
  }

  Result<InsertOutcome> inserted = insert_rec(tx_.current_root, key, value);
  if (!inserted.ok()) {
    return inserted.status();
  }
  InsertOutcome outcome = std::move(inserted.value());
  RootRecord new_root = outcome.ref;

  if (outcome.split) {
    Result<uint64_t> root_id = allocate_block();
    if (!root_id.ok()) {
      return root_id.status();
    }
    Node root_node;
    root_node.generation = tx_.generation;
    root_node.level = static_cast<uint16_t>(outcome.level + 1U);
    NodeItem left;
    left.key = outcome.min_key;
    left.value = outcome.ref.root_id;
    left.child_generation = outcome.ref.root_generation;
    NodeItem right;
    right.key = outcome.separator;
    right.value = outcome.right.root_id;
    right.child_generation = outcome.right.root_generation;
    root_node.items.push_back(left);
    root_node.items.push_back(right);

    Status status = retain_block(left.value);
    if (!status.ok()) {
      return status;
    }
    status = retain_block(right.value);
    if (!status.ok()) {
      return status;
    }
    status = write_node(root_node, root_id.value());
    if (!status.ok()) {
      return status;
    }
    new_root = RootRecord{root_id.value(), tx_.generation};
  }

  if (!same_ref(new_root, tx_.current_root)) {
    Status status = retain_block(new_root.root_id);
    if (!status.ok()) {
      return status;
    }
    if (tx_.working_root_owned) {
      status = release_block(tx_.current_root.root_id);
      if (!status.ok()) {
        return status;
      }
    }
    tx_.current_root = new_root;
    tx_.working_root_owned = true;
  }
  tx_.modified = true;
  return ok_status();
}

inline Status CowFilesystem::erase(uint64_t key) {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "erase requires an open transaction");
  }
  if (tx_.prepared) {
    return Status(Error::TRANSACTION_PREPARED,
                  "transaction is already prepared");
  }
  Result<uint64_t> found = lookup(tx_.current_root, key);
  if (!found.ok()) {
    return found.status();
  }
  Result<EraseOutcome> erased = erase_rec(tx_.current_root, key);
  if (!erased.ok()) {
    return erased.status();
  }
  EraseOutcome outcome = std::move(erased.value());
  RootRecord new_root = outcome.ref;

  if (outcome.empty && outcome.level > 0U) {
    Result<uint64_t> leaf_id = allocate_block();
    if (!leaf_id.ok()) {
      return leaf_id.status();
    }
    Node empty_leaf;
    empty_leaf.generation = tx_.generation;
    empty_leaf.level = 0U;
    Status status = write_node(empty_leaf, leaf_id.value());
    if (!status.ok()) {
      return status;
    }
    if (!same_ref(outcome.ref, tx_.current_root)) {
      tx_.deferred_free.push_back(outcome.ref.root_id);
    }
    new_root = RootRecord{leaf_id.value(), tx_.generation};
  }

  if (!same_ref(new_root, tx_.current_root)) {
    Status status = retain_block(new_root.root_id);
    if (!status.ok()) {
      return status;
    }
    if (tx_.working_root_owned) {
      status = release_block(tx_.current_root.root_id);
      if (!status.ok()) {
        return status;
      }
    }
    tx_.current_root = new_root;
    tx_.working_root_owned = true;
  }

  while (true) {
    Result<Node> root_node =
        read_node(tx_.current_root.root_id,
                  tx_.current_root.root_generation);
    if (!root_node.ok()) {
      return root_node.status();
    }
    if (root_node.value().level == 0U ||
        root_node.value().items.size() != 1U) {
      break;
    }
    const NodeItem& only_child = root_node.value().items.front();
    const RootRecord child{only_child.value, only_child.child_generation};
    Status status = retain_block(child.root_id);
    if (!status.ok()) {
      return status;
    }
    status = release_block(tx_.current_root.root_id);
    if (!status.ok()) {
      return status;
    }
    tx_.current_root = child;
    tx_.working_root_owned = true;
  }

  tx_.modified = true;
  return ok_status();
}

inline Status CowFilesystem::insert(uint64_t key, uint64_t value) {
  if (tx_.active) {
    return put(key, value);
  }
  Result<uint64_t> started = begin_transaction();
  if (!started.ok()) {
    return started.status();
  }
  Status status = put(key, value);
  if (!status.ok()) {
    (void)abort();
    return status;
  }
  return commit();
}

inline Result<uint64_t> CowFilesystem::lookup(const RootRecord& ref,
                                               uint64_t key) const {
  RootRecord current = ref;
  int expected_level = -1;
  for (uint64_t depth = 0U; depth < block_count_; ++depth) {
    Result<Node> read = read_node(current.root_id, current.root_generation);
    if (!read.ok()) {
      return read.status();
    }
    const Node& node = read.value();
    if (expected_level >= 0 &&
        node.level != static_cast<uint16_t>(expected_level)) {
      return Status(Error::CORRUPT_BLOCK, "B-tree level mismatch");
    }
    if (node.level == 0U) {
      std::size_t low = 0U;
      std::size_t high = node.items.size();
      while (low < high) {
        const std::size_t middle = low + (high - low) / 2U;
        if (node.items[middle].key < key) {
          low = middle + 1U;
        } else {
          high = middle;
        }
      }
      if (low < node.items.size() && node.items[low].key == key) {
        return node.items[low].value;
      }
      return Status(Error::NOT_FOUND, "key not found");
    }
    if (node.items.empty()) {
      return Status(Error::CORRUPT_BLOCK, "internal node is empty");
    }
    const std::size_t child_index = choose_child(node.items, key);
    current.root_id = node.items[child_index].value;
    current.root_generation = node.items[child_index].child_generation;
    expected_level = static_cast<int>(node.level) - 1;
  }
  return Status(Error::CORRUPT_BLOCK, "B-tree depth exceeds block count");
}

inline Result<uint64_t> CowFilesystem::find_leaf(const RootRecord& ref,
                                                  uint64_t key) const {
  RootRecord current = ref;
  int expected_level = -1;
  for (uint64_t depth = 0U; depth < block_count_; ++depth) {
    Result<Node> read = read_node(current.root_id, current.root_generation);
    if (!read.ok()) {
      return read.status();
    }
    const Node& node = read.value();
    if (expected_level >= 0 &&
        node.level != static_cast<uint16_t>(expected_level)) {
      return Status(Error::CORRUPT_BLOCK, "B-tree level mismatch");
    }
    if (node.level == 0U) {
      return current.root_id;
    }
    if (node.items.empty()) {
      return Status(Error::CORRUPT_BLOCK, "internal node is empty");
    }
    const std::size_t child_index = choose_child(node.items, key);
    current.root_id = node.items[child_index].value;
    current.root_generation = node.items[child_index].child_generation;
    expected_level = static_cast<int>(node.level) - 1;
  }
  return Status(Error::CORRUPT_BLOCK, "B-tree depth exceeds block count");
}

inline Result<uint64_t> CowFilesystem::get(uint64_t key) const {
  RootRecord view = root_;
  if (tx_.active && !tx_.target_snapshot) {
    view = tx_.current_root;
  }
  return lookup(view, key);
}

inline Result<uint64_t> CowFilesystem::get_snapshot(
    uint64_t snapshot_id, uint64_t key) const {
  if (tx_.active && tx_.target_snapshot && tx_.snapshot_id == snapshot_id) {
    return lookup(tx_.current_root, key);
  }
  const std::optional<std::size_t> index = snapshot_index(snapshot_id);
  if (!index.has_value()) {
    return Status(Error::SNAPSHOT_NOT_FOUND, "snapshot does not exist");
  }
  const SnapshotInfo& snapshot = snapshots_[index.value()];
  return lookup(RootRecord{snapshot.root_id, snapshot.root_generation}, key);
}

inline std::optional<std::size_t> CowFilesystem::snapshot_index(
    uint64_t snapshot_id) const {
  for (std::size_t index = 0U; index < snapshots_.size(); ++index) {
    if (snapshots_[index].id == snapshot_id) {
      return index;
    }
  }
  return std::nullopt;
}

inline CowFilesystem::RootRecord CowFilesystem::root_for_snapshot(
    uint64_t snapshot_id) const {
  const std::optional<std::size_t> index = snapshot_index(snapshot_id);
  if (!index.has_value()) {
    return RootRecord{};
  }
  return RootRecord{snapshots_[index.value()].root_id,
                    snapshots_[index.value()].root_generation};
}

inline Result<uint64_t> CowFilesystem::begin_transaction() {
  if (tx_.active) {
    return Status(Error::TRANSACTION_ACTIVE, "a transaction is already active");
  }
  if (generation_ == std::numeric_limits<uint64_t>::max()) {
    return Status(Error::CORRUPT_BLOCK, "generation counter overflow");
  }
  tx_ = Transaction{};
  tx_.active = true;
  tx_.generation = generation_ + 1U;
  tx_.original_root = root_;
  tx_.current_root = root_;
  return tx_.generation;
}

inline Result<uint64_t> CowFilesystem::begin_snapshot_transaction(
    uint64_t snapshot_id) {
  if (tx_.active) {
    return Status(Error::TRANSACTION_ACTIVE, "a transaction is already active");
  }
  const std::optional<std::size_t> index = snapshot_index(snapshot_id);
  if (!index.has_value()) {
    return Status(Error::SNAPSHOT_NOT_FOUND, "snapshot does not exist");
  }
  if (generation_ == std::numeric_limits<uint64_t>::max()) {
    return Status(Error::CORRUPT_BLOCK, "generation counter overflow");
  }
  const SnapshotInfo& snapshot = snapshots_[index.value()];
  tx_ = Transaction{};
  tx_.active = true;
  tx_.target_snapshot = true;
  tx_.snapshot_id = snapshot_id;
  tx_.generation = generation_ + 1U;
  tx_.original_root =
      RootRecord{snapshot.root_id, snapshot.root_generation};
  tx_.current_root = tx_.original_root;
  return tx_.generation;
}

inline Status CowFilesystem::prepare() {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "no transaction to prepare");
  }
  if (tx_.prepared) {
    return ok_status();
  }
  Status status = flush_device();
  if (!status.ok()) {
    return status;
  }
  tx_.prepared = true;
  return ok_status();
}

inline CowFilesystem::Superblock CowFilesystem::current_superblock() const {
  Superblock superblock;
  superblock.generation = generation_;
  superblock.block_size = block_size_;
  superblock.total_blocks = block_count_;
  superblock.root = root_;
  superblock.next_snapshot_id = next_snapshot_id_;
  superblock.snapshots = snapshots_;
  return superblock;
}

inline Status CowFilesystem::finish_transaction_commit(
    const Superblock& superblock) {
  generation_ = superblock.generation;
  root_ = superblock.root;
  snapshots_ = superblock.snapshots;
  next_snapshot_id_ = superblock.next_snapshot_id;
  tx_ = Transaction{};
  return rebuild_current_state();
}

inline Status CowFilesystem::commit() {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "no transaction to commit");
  }
  if (!tx_.prepared) {
    Status status = prepare();
    if (!status.ok()) {
      return status;
    }
  }
  if (!tx_.modified) {
    tx_ = Transaction{};
    return ok_status();
  }

  Superblock superblock = current_superblock();
  superblock.generation = tx_.generation;
  if (tx_.target_snapshot) {
    const std::optional<std::size_t> index =
        snapshot_index(tx_.snapshot_id);
    if (!index.has_value()) {
      return Status(Error::SNAPSHOT_NOT_FOUND,
                    "target snapshot disappeared during transaction");
    }
    superblock.snapshots[index.value()].root_id = tx_.current_root.root_id;
    superblock.snapshots[index.value()].root_generation =
        tx_.current_root.root_generation;
  } else {
    superblock.root = tx_.current_root;
  }

  Result<std::vector<uint8_t>> encoded =
      encode_superblock(superblock, block_size_);
  if (!encoded.ok()) {
    return encoded.status();
  }
  Status status = write_superblock(superblock);
  if (!status.ok()) {
    return status;
  }
  return finish_transaction_commit(superblock);
}

inline void CowFilesystem::discard_transaction_state() {
  tx_ = Transaction{};
}

inline Status CowFilesystem::abort() {
  if (!tx_.active) {
    return Status(Error::NO_TRANSACTION, "no transaction to abort");
  }
  discard_transaction_state();
  return rebuild_current_state();
}

inline Result<uint64_t> CowFilesystem::create_snapshot() {
  return create_snapshot_from_root(root_.root_id);
}

inline Result<uint64_t> CowFilesystem::create_snapshot(uint64_t root_id) {
  return create_snapshot_from_root(root_id);
}

inline Result<uint64_t> CowFilesystem::create_snapshot_from_root(
    uint64_t root_id) {
  if (tx_.active) {
    return Status(Error::TRANSACTION_ACTIVE,
                  "snapshots are created only from committed roots");
  }
  if (snapshots_.size() >= static_cast<std::size_t>(kMaxSnapshots)) {
    return Status(Error::TOO_MANY_SNAPSHOTS, "snapshot limit reached");
  }
  const auto metadata_iterator = metadata_.find(root_id);
  if (metadata_iterator == metadata_.end()) {
    return Status(Error::INVALID_BLOCK, "snapshot root is not allocated");
  }
  if (next_snapshot_id_ == 0U ||
      next_snapshot_id_ == std::numeric_limits<uint64_t>::max()) {
    return Status(Error::CORRUPT_BLOCK, "snapshot id counter is exhausted");
  }
  if (generation_ == std::numeric_limits<uint64_t>::max()) {
    return Status(Error::CORRUPT_BLOCK, "generation counter overflow");
  }

  Result<Node> root_node =
      read_node(root_id, metadata_iterator->second.generation);
  if (!root_node.ok()) {
    return root_node.status();
  }

  SnapshotInfo snapshot;
  snapshot.id = next_snapshot_id_;
  snapshot.root_id = root_id;
  snapshot.root_generation = metadata_iterator->second.generation;

  Status status = retain_block(root_id);
  if (!status.ok()) {
    return status;
  }

  Superblock superblock = current_superblock();
  superblock.generation = generation_ + 1U;
  superblock.snapshots.push_back(snapshot);
  superblock.next_snapshot_id = next_snapshot_id_ + 1U;

  status = write_superblock(superblock);
  if (!status.ok()) {
    (void)release_block(root_id);
    return status;
  }
  generation_ = superblock.generation;
  snapshots_ = std::move(superblock.snapshots);
  next_snapshot_id_ = superblock.next_snapshot_id;
  return snapshot.id;
}

inline Status CowFilesystem::drop_snapshot(uint64_t snapshot_id) {
  if (tx_.active) {
    return Status(Error::TRANSACTION_ACTIVE,
                  "cannot drop a snapshot during a transaction");
  }
  const std::optional<std::size_t> index = snapshot_index(snapshot_id);
  if (!index.has_value()) {
    return Status(Error::SNAPSHOT_NOT_FOUND, "snapshot does not exist");
  }
  if (generation_ == std::numeric_limits<uint64_t>::max()) {
    return Status(Error::CORRUPT_BLOCK, "generation counter overflow");
  }

  Superblock superblock = current_superblock();
  const SnapshotInfo removed = superblock.snapshots[index.value()];
  superblock.snapshots.erase(
      superblock.snapshots.begin() +
      static_cast<std::ptrdiff_t>(index.value()));
  superblock.generation = generation_ + 1U;

  Status status = release_block(removed.root_id);
  if (!status.ok()) {
    return status;
  }
  status = write_superblock(superblock);
  if (!status.ok()) {
    (void)retain_block(removed.root_id);
    return status;
  }
  generation_ = superblock.generation;
  snapshots_ = std::move(superblock.snapshots);
  next_snapshot_id_ = superblock.next_snapshot_id;
  return rebuild_current_state();
}

inline Result<AuditReport> CowFilesystem::audit() const {
  if (tx_.active) {
    return Status(Error::BUSY, "abort or commit the active transaction first");
  }
  std::vector<bool> expected_used;
  std::unordered_map<uint64_t, BlockMeta> expected_metadata;
  Status status =
      rebuild_live_state(root_, snapshots_, expected_used, expected_metadata);
  if (!status.ok()) {
    return status;
  }

  AuditReport report;
  report.total_blocks = block_count_;
  report.reserved_superblock_blocks = 2U;
  report.live_blocks = static_cast<uint64_t>(expected_metadata.size());
  const uint64_t used_count =
      report.reserved_superblock_blocks + report.live_blocks;
  report.free_blocks =
      block_count_ >= used_count ? block_count_ - used_count : 0U;

  for (uint64_t block_id = 0U; block_id < block_count_; ++block_id) {
    const bool current_used =
        block_id < used_.size() ? used_[block_id] : false;
    const bool expected =
        block_id < expected_used.size() ? expected_used[block_id] : false;
    if (current_used != expected) {
      ++report.bitmap_mismatches;
    }
  }

  std::unordered_map<uint64_t, std::size_t> seen_blocks;
  for (uint64_t block_id = 0U; block_id < block_count_; ++block_id) {
    if (metadata_.count(block_id) != 0U) {
      seen_blocks[block_id] = 0U;
    }
  }
  for (const auto& entry : expected_metadata) {
    const auto current = metadata_.find(entry.first);
    if (current == metadata_.end()) {
      ++report.refcount_mismatches;
      continue;
    }
    if (current->second.refs != entry.second.refs ||
        current->second.generation != entry.second.generation) {
      ++report.refcount_mismatches;
    }
    seen_blocks.erase(entry.first);
  }
  report.refcount_mismatches += seen_blocks.size();

  report.ok = report.bitmap_mismatches == 0U &&
              report.refcount_mismatches == 0U;
  if (!report.ok) {
    report.diagnostic =
        "bitmap mismatches: " +
        std::to_string(report.bitmap_mismatches) +
        ", refcount mismatches: " +
        std::to_string(report.refcount_mismatches);
  }
  return report;
}

inline Status CowFilesystem::rebuild_live_state(
    const RootRecord& root, const std::vector<SnapshotInfo>& snapshots,
    std::vector<bool>& used,
    std::unordered_map<uint64_t, BlockMeta>& metadata) const {
  if (block_count_ < 3U) {
    return Status(Error::CORRUPT_BLOCK, "filesystem has no allocatable blocks");
  }
  used.assign(static_cast<std::size_t>(block_count_), false);
  used[0] = true;
  used[1] = true;
  metadata.clear();

  struct WorkItem {
    uint64_t id = 0U;
    uint64_t generation = 0U;
    int expected_level = -1;
  };
  struct SeenItem {
    uint64_t generation = 0U;
    int level = -1;
  };

  std::unordered_map<uint64_t, uint64_t> refs;
  std::unordered_map<uint64_t, SeenItem> seen;
  std::vector<WorkItem> work;

  auto add_ref = [&refs, this](uint64_t block_id) -> Status {
    if (block_id < 2U || block_id >= block_count_) {
      return Status(Error::CORRUPT_BLOCK,
                    "B-tree references an invalid physical block");
    }
    if (refs[block_id] == std::numeric_limits<uint64_t>::max()) {
      return Status(Error::CORRUPT_BLOCK, "reference count overflow");
    }
    ++refs[block_id];
    return ok_status();
  };

  if (root.root_id < 2U || root.root_id >= block_count_ ||
      root.root_generation == 0U) {
    return Status(Error::CORRUPT_BLOCK, "committed root is invalid");
  }
  Status status = add_ref(root.root_id);
  if (!status.ok()) {
    return status;
  }
  work.push_back(WorkItem{root.root_id, root.root_generation, -1});

  std::unordered_map<uint64_t, bool> snapshot_ids_seen;
  for (const SnapshotInfo& snapshot : snapshots) {
    if (snapshot.id == 0U) {
      return Status(Error::CORRUPT_BLOCK, "snapshot id is zero");
    }
    if (snapshot_ids_seen[snapshot.id]) {
      return Status(Error::CORRUPT_BLOCK, "duplicate snapshot id");
    }
    snapshot_ids_seen[snapshot.id] = true;
    if (snapshot.root_id < 2U || snapshot.root_id >= block_count_ ||
        snapshot.root_generation == 0U) {
      return Status(Error::CORRUPT_BLOCK, "snapshot root is invalid");
    }
    status = add_ref(snapshot.root_id);
    if (!status.ok()) {
      return status;
    }
    work.push_back(
        WorkItem{snapshot.root_id, snapshot.root_generation, -1});
  }

  while (!work.empty()) {
    const WorkItem item = work.back();
    work.pop_back();

    const auto seen_iterator = seen.find(item.id);
    if (seen_iterator != seen.end()) {
      if (seen_iterator->second.generation != item.generation ||
          (item.expected_level >= 0 &&
           seen_iterator->second.level != item.expected_level)) {
        return Status(Error::CORRUPT_BLOCK,
                      "shared block metadata is inconsistent");
      }
      continue;
    }

    Result<Node> read = read_node(item.id, item.generation);
    if (!read.ok()) {
      return read.status();
    }
    const Node& node = read.value();
    if (item.expected_level >= 0 &&
        node.level != static_cast<uint16_t>(item.expected_level)) {
      return Status(Error::CORRUPT_BLOCK, "B-tree level mismatch");
    }
    if (node.level > 0U && node.items.empty()) {
      return Status(Error::CORRUPT_BLOCK, "internal node is empty");
    }
    for (std::size_t index = 1U; index < node.items.size(); ++index) {
      if (node.items[index - 1U].key >= node.items[index].key) {
        return Status(Error::CORRUPT_BLOCK, "node keys are not strictly sorted");
      }
    }
    seen[item.id] =
        SeenItem{node.generation, static_cast<int>(node.level)};

    if (node.level > 0U) {
      const int child_level = static_cast<int>(node.level) - 1;
      for (const NodeItem& child : node.items) {
        status = add_ref(child.value);
        if (!status.ok()) {
          return status;
        }
        work.push_back(
            WorkItem{child.value, child.child_generation, child_level});
      }
    }
  }

  for (const auto& reference : refs) {
    const auto seen_iterator = seen.find(reference.first);
    if (seen_iterator == seen.end()) {
      return Status(Error::CORRUPT_BLOCK,
                    "referenced block was not traversed");
    }
    used[reference.first] = true;
    metadata[reference.first] =
        BlockMeta{seen_iterator->second.generation, reference.second};
  }
  return ok_status();
}

inline Status CowFilesystem::rebuild_current_state() {
  std::vector<bool> rebuilt_used;
  std::unordered_map<uint64_t, BlockMeta> rebuilt_metadata;
  Status status =
      rebuild_live_state(root_, snapshots_, rebuilt_used, rebuilt_metadata);
  if (!status.ok()) {
    return status;
  }
  used_ = std::move(rebuilt_used);
  metadata_ = std::move(rebuilt_metadata);
  alloc_hint_ = 2U;
  return ok_status();
}

inline uint64_t CowFilesystem::physical_refcount(uint64_t block_id) const {
  const auto iterator = metadata_.find(block_id);
  return iterator == metadata_.end() ? 0U : iterator->second.refs;
}

inline bool CowFilesystem::is_block_allocated(uint64_t block_id) const {
  return block_id < used_.size() && used_[block_id];
}

inline std::vector<NodeItem> CowFilesystem::items() const {
  std::vector<NodeItem> result;
  struct Pending {
    RootRecord ref;
    int expected_level = -1;
  };
  std::vector<Pending> pending;
  pending.push_back(Pending{root_, -1});
  while (!pending.empty()) {
    const Pending current = pending.back();
    pending.pop_back();
    Result<Node> read =
        read_node(current.ref.root_id, current.ref.root_generation);
    if (!read.ok()) {
      return {};
    }
    if (current.expected_level >= 0 &&
        read.value().level !=
            static_cast<uint16_t>(current.expected_level)) {
      return {};
    }
    if (read.value().level == 0U) {
      result.insert(result.end(), read.value().items.begin(),
                    read.value().items.end());
    } else {
      const int child_level = static_cast<int>(read.value().level) - 1;
      for (auto iterator = read.value().items.rbegin();
           iterator != read.value().items.rend(); ++iterator) {
        pending.push_back(Pending{
            RootRecord{iterator->value, iterator->child_generation},
            child_level});
      }
    }
  }
  return result;
}

inline std::vector<NodeItem> CowFilesystem::snapshot_items(
    uint64_t snapshot_id) const {
  const std::optional<std::size_t> index = snapshot_index(snapshot_id);
  if (!index.has_value()) {
    return {};
  }
  const SnapshotInfo& snapshot = snapshots_[index.value()];
  std::vector<NodeItem> result;
  struct Pending {
    RootRecord ref;
    int expected_level = -1;
  };
  std::vector<Pending> pending;
  pending.push_back(
      Pending{RootRecord{snapshot.root_id, snapshot.root_generation}, -1});
  while (!pending.empty()) {
    const Pending current = pending.back();
    pending.pop_back();
    Result<Node> read =
        read_node(current.ref.root_id, current.ref.root_generation);
    if (!read.ok()) {
      return {};
    }
    if (current.expected_level >= 0 &&
        read.value().level !=
            static_cast<uint16_t>(current.expected_level)) {
      return {};
    }
    if (read.value().level == 0U) {
      result.insert(result.end(), read.value().items.begin(),
                    read.value().items.end());
    } else {
      const int child_level = static_cast<int>(read.value().level) - 1;
      for (auto iterator = read.value().items.rbegin();
           iterator != read.value().items.rend(); ++iterator) {
        pending.push_back(Pending{
            RootRecord{iterator->value, iterator->child_generation},
            child_level});
      }
    }
  }
  return result;
}

inline Stats CowFilesystem::stats() const {
  Stats result;
  result.committed_generation = generation_;
  result.total_blocks = block_count_;
  uint64_t used = 0U;
  for (uint64_t block_id = 0U; block_id < block_count_; ++block_id) {
    if (block_id < used_.size() && used_[block_id]) {
      ++used;
    }
  }
  result.used_blocks = used;
  result.free_blocks = block_count_ - used;
  result.snapshot_count = static_cast<uint64_t>(snapshots_.size());
  result.allocation_events = allocation_events_;
  result.pending_allocations = static_cast<uint64_t>(tx_.allocations.size());
  result.deferred_frees = static_cast<uint64_t>(tx_.deferred_free.size());
  return result;
}

inline Result<uint64_t> CowFilesystem::leaf_block_for_key(
    uint64_t key) const {
  return find_leaf(root_, key);
}

inline Result<uint64_t> CowFilesystem::snapshot_leaf_block_for_key(
    uint64_t snapshot_id, uint64_t key) const {
  const std::optional<std::size_t> index = snapshot_index(snapshot_id);
  if (!index.has_value()) {
    return Status(Error::SNAPSHOT_NOT_FOUND, "snapshot does not exist");
  }
  const SnapshotInfo& snapshot = snapshots_[index.value()];
  return find_leaf(RootRecord{snapshot.root_id, snapshot.root_generation}, key);
}

}  // namespace cowfs

#endif  // COWFS_COWFS_HPP
