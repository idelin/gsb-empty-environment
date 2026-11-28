#include "vagg/aggregation.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace vagg {

namespace {

constexpr std::size_t kInitialCapacity = 32;
constexpr std::uint64_t kFallbackSalt = 0x9e3779b97f4a7c15ULL;
constexpr std::uint64_t kDistinctSalt = 0xd6e8feb86659fd93ULL;

std::uint64_t rotl64(std::uint64_t value, unsigned shift) {
  return (value << shift) | (value >> (64U - shift));
}

std::uint64_t mix64(std::uint64_t value) {
  value ^= value >> 33U;
  value *= 0xff51afd7ed558ccdULL;
  value ^= value >> 33U;
  value *= 0xc4ceb9fe1a85ec53ULL;
  value ^= value >> 33U;
  return value;
}

std::int64_t checkedAddInt64(std::int64_t left, std::int64_t right, const char* what) {
  constexpr std::int64_t kMax = (std::numeric_limits<std::int64_t>::max)();
  constexpr std::int64_t kMin = (std::numeric_limits<std::int64_t>::min)();
  if ((right > 0 && left > kMax - right) || (right < 0 && left < kMin - right)) {
    throw std::overflow_error(std::string(what) + " overflow");
  }
  return left + right;
}

std::uint64_t load64le(const std::uint8_t* data) {
  return static_cast<std::uint64_t>(data[0]) |
         (static_cast<std::uint64_t>(data[1]) << 8U) |
         (static_cast<std::uint64_t>(data[2]) << 16U) |
         (static_cast<std::uint64_t>(data[3]) << 24U) |
         (static_cast<std::uint64_t>(data[4]) << 32U) |
         (static_cast<std::uint64_t>(data[5]) << 40U) |
         (static_cast<std::uint64_t>(data[6]) << 48U) |
         (static_cast<std::uint64_t>(data[7]) << 56U);
}

std::uint64_t hashBytes(const std::uint8_t* data, std::size_t size, std::uint64_t seed) {
  std::uint64_t hash =
      seed + kFallbackSalt + static_cast<std::uint64_t>(size) * 0x9ddfea08eb382d69ULL;
  std::size_t offset = 0;
  while (offset + 8 <= size) {
    std::uint64_t block = load64le(data + offset);
    block *= 0xbf58476d1ce4e5b9ULL;
    block ^= block >> 31U;
    block *= 0x94d049bb133111ebULL;
    hash ^= block;
    hash = rotl64(hash, 27U) * 5U + 0x52dce729U;
    offset += 8;
  }
  std::uint64_t tail = 0;
  unsigned shift = 0;
  while (offset < size) {
    tail |= static_cast<std::uint64_t>(data[offset]) << shift;
    shift += 8U;
    ++offset;
  }
  hash ^= mix64(tail + static_cast<std::uint64_t>(size & 7U));
  return mix64(hash);
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xffU));
  out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
  out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
  out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
}

void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
  for (unsigned shift = 0; shift < 64U; shift += 8U) {
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffU));
  }
}

void appendBytes(std::vector<std::uint8_t>& out, const std::uint8_t* data, std::size_t size) {
  if (size != 0) {
    out.insert(out.end(), data, data + size);
  }
}

class Cursor {
 public:
  Cursor(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size), position_(0) {}

  std::uint8_t u8() {
    require(1);
    return data_[position_++];
  }

  std::uint32_t u32() {
    require(4);
    const std::uint32_t value =
        static_cast<std::uint32_t>(data_[position_]) |
        (static_cast<std::uint32_t>(data_[position_ + 1]) << 8U) |
        (static_cast<std::uint32_t>(data_[position_ + 2]) << 16U) |
        (static_cast<std::uint32_t>(data_[position_ + 3]) << 24U);
    position_ += 4;
    return value;
  }

  std::uint64_t u64() {
    require(8);
    const std::uint64_t value = load64le(data_ + position_);
    position_ += 8;
    return value;
  }

  const std::uint8_t* bytes(std::size_t count) {
    require(count);
    const std::uint8_t* pointer = data_ + position_;
    position_ += count;
    return pointer;
  }

  void skip(std::size_t count) {
    require(count);
    position_ += count;
  }

  std::size_t remaining() const { return size_ - position_; }

 private:
  void require(std::size_t count) const {
    if (count > size_ - position_) {
      throw std::runtime_error("corrupt spill record: truncated field");
    }
  }

  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t position_;
};

std::uint64_t canonicalDoubleBits(double value) {
  std::uint64_t bits = 0;
  static_assert(sizeof(bits) == sizeof(value), "double must be 64-bit");
  std::memcpy(&bits, &value, sizeof(bits));
  if (bits == 0x8000000000000000ULL) {
    return 0;
  }
  const std::uint64_t exponent = bits & 0x7ff0000000000000ULL;
  const std::uint64_t mantissa = bits & 0x000fffffffffffffULL;
  if (exponent == 0x7ff0000000000000ULL && mantissa != 0) {
    return 0x7ff8000000000000ULL;
  }
  return bits;
}

void appendEncodedValue(const Vector& vector, std::size_t row, std::vector<std::uint8_t>& out) {
  out.clear();
  switch (vector.type()) {
    case Type::Int64:
      appendU64(out, static_cast<std::uint64_t>(vector.getInt64(row)));
      break;
    case Type::Double:
      appendU64(out, canonicalDoubleBits(vector.getDouble(row)));
      break;
    case Type::String: {
      const std::string_view value = vector.getString(row);
      if (value.size() > (std::numeric_limits<std::uint32_t>::max)()) {
        throw ResourceExhausted("distinct value exceeds 4 GiB");
      }
      appendU32(out, static_cast<std::uint32_t>(value.size()));
      appendBytes(out, reinterpret_cast<const std::uint8_t*>(value.data()), value.size());
      break;
    }
  }
}

void encodeKey(const DataChunk& chunk, const std::vector<int>& key_columns, std::size_t row,
               std::vector<std::uint8_t>& out) {
  out.clear();
  for (const int column_index : key_columns) {
    const Vector& vector = chunk.column(static_cast<std::size_t>(column_index));
    if (!vector.isValid(row)) {
      out.push_back(0);
      continue;
    }
    out.push_back(1);
    switch (vector.type()) {
      case Type::Int64:
        appendU64(out, static_cast<std::uint64_t>(vector.getInt64(row)));
        break;
      case Type::Double:
        appendU64(out, canonicalDoubleBits(vector.getDouble(row)));
        break;
      case Type::String: {
        const std::string_view value = vector.getString(row);
        if (value.size() > (std::numeric_limits<std::uint32_t>::max)()) {
          throw ResourceExhausted("group key string exceeds 4 GiB");
        }
        appendU32(out, static_cast<std::uint32_t>(value.size()));
        appendBytes(out, reinterpret_cast<const std::uint8_t*>(value.data()), value.size());
        break;
      }
    }
  }
}

bool isNumeric(Type type) {
  return type == Type::Int64 || type == Type::Double;
}

double numericValue(const Vector& vector, std::size_t row) {
  switch (vector.type()) {
    case Type::Int64:
      return static_cast<double>(vector.getInt64(row));
    case Type::Double:
      return vector.getDouble(row);
    case Type::String:
      break;
  }
  throw std::logic_error("numeric aggregate applied to a string column");
}

bool typedLess(Type type, std::int64_t left_i, double left_d, std::string_view left_s,
               std::int64_t right_i, double right_d, std::string_view right_s) {
  switch (type) {
    case Type::Int64:
      return left_i < right_i;
    case Type::Double:
      return left_d < right_d;
    case Type::String:
      return left_s < right_s;
  }
  return false;
}

bool typedGreater(Type type, std::int64_t left_i, double left_d, std::string_view left_s,
                  std::int64_t right_i, double right_d, std::string_view right_s) {
  switch (type) {
    case Type::Int64:
      return left_i > right_i;
    case Type::Double:
      return left_d > right_d;
    case Type::String:
      return left_s > right_s;
  }
  return false;
}

std::size_t normalBits(std::uint32_t level, std::uint32_t radix_bits) {
  const std::uint64_t used = static_cast<std::uint64_t>(level) * radix_bits;
  if (used >= 64U) {
    return 0;
  }
  const std::uint64_t remaining = 64U - used;
  return static_cast<std::size_t>((std::min)(static_cast<std::uint64_t>(radix_bits), remaining));
}

enum class RoutingMode : std::uint8_t { Normal, Fallback };

std::uint64_t fallbackHash(const std::uint8_t* key, std::size_t key_size, std::uint64_t seed,
                           std::uint32_t level) {
  return hashBytes(key, key_size,
                   seed ^ (kFallbackSalt * (static_cast<std::uint64_t>(level) + 1U)));
}

std::uint32_t routeIndex(std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                         std::uint32_t level, RoutingMode mode, std::uint32_t radix_bits,
                         std::uint64_t seed) {
  if (mode == RoutingMode::Fallback) {
    const std::uint64_t rehashed = fallbackHash(key, key_size, seed, level);
    return static_cast<std::uint32_t>(rehashed &
                                      ((std::uint64_t{1} << radix_bits) - std::uint64_t{1}));
  }
  const std::size_t bits = normalBits(level, radix_bits);
  if (bits == 0) {
    const std::uint64_t rehashed = fallbackHash(key, key_size, seed, level);
    return static_cast<std::uint32_t>(rehashed &
                                      ((std::uint64_t{1} << radix_bits) - std::uint64_t{1}));
  }
  const std::uint64_t used = static_cast<std::uint64_t>(level) * radix_bits;
  const std::uint64_t shift = 64U - used - static_cast<std::uint64_t>(bits);
  const std::uint64_t mask = (std::uint64_t{1} << bits) - std::uint64_t{1};
  return static_cast<std::uint32_t>((hash >> shift) & mask);
}

std::size_t childCount(std::uint32_t level, RoutingMode mode, std::uint32_t radix_bits) {
  const std::size_t bits =
      mode == RoutingMode::Fallback ? static_cast<std::size_t>(radix_bits)
                                    : normalBits(level, radix_bits);
  if (bits == 0) {
    return std::size_t{1} << radix_bits;
  }
  return std::size_t{1} << bits;
}

struct AggCell {
  std::int64_t i64 = 0;
  double f64 = 0.0;
  void* ptr = nullptr;
  std::uint8_t has_value = 0;
  std::uint8_t reserved[7] = {};
};

struct TableEntry {
  std::uint64_t hash = 0;
  std::uint32_t key_offset = 0;
  std::uint32_t key_length = 0;
};

class DistinctSet {
 public:
  explicit DistinctSet(MemoryPool& pool)
      : pool_(&pool),
        slots_(PoolAllocator<Slot>(&pool)),
        arena_(PoolAllocator<std::uint8_t>(&pool)) {}

  std::size_t size() const { return size_; }

  /// Inserts an encoded value.  Returns true when the value was new.
  /// @throws MemoryLimitExceeded when the set cannot grow within the pool.
  bool insert(const std::uint8_t* key, std::size_t key_size, std::uint64_t hash) {
    if (slots_.empty() || (size_ + 1U) * 2U > slots_.size()) {
      grow();
    }
    const std::size_t mask = slots_.size() - 1U;
    std::size_t slot = static_cast<std::size_t>(hash) & mask;
    while (slots_[slot].occupied != 0) {
      if (slots_[slot].hash == hash && slots_[slot].length == key_size &&
          (key_size == 0 ||
           std::memcmp(arena_.data() + slots_[slot].offset, key, key_size) == 0)) {
        return false;
      }
      slot = (slot + 1U) & mask;
    }
    if (key_size > (std::numeric_limits<std::uint32_t>::max)()) {
      throw ResourceExhausted("distinct value exceeds 4 GiB");
    }
    if (static_cast<std::size_t>(arena_.size()) + key_size >
        (std::numeric_limits<std::uint32_t>::max)()) {
      throw ResourceExhausted("single distinct set exceeds 4 GiB");
    }
    const auto offset = static_cast<std::uint32_t>(arena_.size());
    if (key_size != 0) {
      arena_.insert(arena_.end(), key, key + key_size);
    }
    slots_[slot].hash = hash;
    slots_[slot].offset = offset;
    slots_[slot].length = static_cast<std::uint32_t>(key_size);
    slots_[slot].occupied = 1;
    ++size_;
    return true;
  }

  template <typename F>
  void forEach(F&& callback) const {
    for (const Slot& slot : slots_) {
      if (slot.occupied != 0) {
        const std::uint8_t* value =
            slot.length == 0 ? nullptr : arena_.data() + slot.offset;
        callback(value, static_cast<std::size_t>(slot.length));
      }
    }
  }

  void mergeFrom(const DistinctSet& other) {
    other.forEach([&](const std::uint8_t* value, std::size_t length) {
      insert(value, length, hashBytes(value, length, kDistinctSalt));
    });
  }

 private:
  struct Slot {
    std::uint64_t hash = 0;
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
    std::uint32_t occupied = 0;
    std::uint32_t reserved = 0;
  };

  void grow() {
    const std::size_t new_capacity = slots_.empty() ? 16U : slots_.size() * 2U;
    std::vector<Slot, PoolAllocator<Slot>> next{PoolAllocator<Slot>(pool_)};
    next.resize(new_capacity);
    const std::size_t mask = new_capacity - 1U;
    for (const Slot& slot : slots_) {
      if (slot.occupied == 0) {
        continue;
      }
      std::size_t target = static_cast<std::size_t>(slot.hash) & mask;
      while (next[target].occupied != 0) {
        target = (target + 1U) & mask;
      }
      next[target] = slot;
    }
    slots_.swap(next);
  }

  MemoryPool* pool_;
  std::vector<Slot, PoolAllocator<Slot>> slots_;
  std::vector<std::uint8_t, PoolAllocator<std::uint8_t>> arena_;
  std::size_t size_ = 0;
};

class GroupTable {
 public:
  GroupTable(MemoryPool& pool, const std::vector<AggSpec>& aggregates,
             const std::vector<Type>& key_types, const std::vector<Type>& value_types)
      : pool_(&pool),
        aggregates_(aggregates),
        key_types_(key_types),
        value_types_(value_types),
        num_aggregates_(aggregates.size()),
        ctrl_(PoolAllocator<std::uint8_t>(&pool)),
        entries_(PoolAllocator<TableEntry>(&pool)),
        cells_(PoolAllocator<AggCell>(&pool)),
        arena_(PoolAllocator<std::uint8_t>(&pool)) {}

  ~GroupTable() { releaseResources(); }

  GroupTable(const GroupTable&) = delete;
  GroupTable& operator=(const GroupTable&) = delete;

  GroupTable(GroupTable&& other) noexcept
      : pool_(other.pool_),
        aggregates_(std::move(other.aggregates_)),
        key_types_(std::move(other.key_types_)),
        value_types_(std::move(other.value_types_)),
        num_aggregates_(other.num_aggregates_),
        ctrl_(std::move(other.ctrl_)),
        entries_(std::move(other.entries_)),
        cells_(std::move(other.cells_)),
        arena_(std::move(other.arena_)),
        size_(other.size_),
        mask_(other.mask_),
        uniform_hash_(other.uniform_hash_),
        first_hash_(other.first_hash_),
        has_entries_(other.has_entries_) {
    other.resetFields();
  }

  GroupTable& operator=(GroupTable&& other) noexcept {
    if (this != &other) {
      releaseResources();
      freeAllVectors();
      pool_ = other.pool_;
      aggregates_ = std::move(other.aggregates_);
      key_types_ = std::move(other.key_types_);
      value_types_ = std::move(other.value_types_);
      num_aggregates_ = other.num_aggregates_;
      ctrl_ = std::move(other.ctrl_);
      entries_ = std::move(other.entries_);
      cells_ = std::move(other.cells_);
      arena_ = std::move(other.arena_);
      size_ = other.size_;
      mask_ = other.mask_;
      uniform_hash_ = other.uniform_hash_;
      first_hash_ = other.first_hash_;
      has_entries_ = other.has_entries_;
      other.resetFields();
    }
    return *this;
  }

  bool empty() const { return size_ == 0; }
  std::size_t size() const { return size_; }
  std::size_t capacity() const { return ctrl_.size(); }
  std::size_t numAggregates() const { return num_aggregates_; }
  bool uniformHash() const { return uniform_hash_; }

  bool occupied(std::size_t slot) const { return ctrl_[slot] != 0; }
  const TableEntry& entry(std::size_t slot) const { return entries_[slot]; }
  const AggCell* cells(std::size_t slot) const {
    return num_aggregates_ == 0 ? nullptr : cells_.data() + slot * num_aggregates_;
  }
  const std::uint8_t* keyData() const { return arena_.empty() ? nullptr : arena_.data(); }

  void reset() {
    releaseResources();
    freeAllVectors();
    size_ = 0;
    mask_ = 0;
    uniform_hash_ = true;
    first_hash_ = 0;
    has_entries_ = false;
  }

  /// Applies one input row.  Returns false when the pool cannot grow the table
  /// and the caller must spill.
  bool updateRow(std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                 const DataChunk& chunk, std::size_t row) {
    std::size_t slot = 0;
    const ProbeResult probe = findOrInsert(hash, key, key_size, &slot);
    if (probe == ProbeResult::NeedMemory) {
      return false;
    }
    AggCell* cell = num_aggregates_ == 0 ? nullptr : cells_.data() + slot * num_aggregates_;

    try {
      // Pass 1: operations that may allocate.  All are idempotent so a retry
      // after a spill cannot double-apply a value.
      for (std::size_t index = 0; index < num_aggregates_; ++index) {
        const AggSpec& spec = aggregates_[index];
        if (spec.kind == AggKind::CountStar) {
          continue;
        }
        const Vector& vector = chunk.column(static_cast<std::size_t>(spec.value_column));
        const bool valid = vector.isValid(row);
        if (spec.kind == AggKind::CountDistinct) {
          if (valid) {
            ensureDistinctSet(cell[index]);
            appendEncodedValue(vector, row, value_scratch_);
            auto* set = static_cast<DistinctSet*>(cell[index].ptr);
            set->insert(value_scratch_.data(), value_scratch_.size(),
                        hashBytes(value_scratch_.data(), value_scratch_.size(),
                                  kDistinctSalt ^ hash));
            cell[index].i64 = static_cast<std::int64_t>(set->size());
          }
        } else if ((spec.kind == AggKind::Min || spec.kind == AggKind::Max) &&
                   value_types_[index] == Type::String) {
          if (valid) {
            mergeStringExtreme(cell[index], vector.getString(row), spec.kind);
          }
        }
      }
    } catch (const MemoryLimitExceeded&) {
      return false;
    } catch (const std::bad_alloc&) {
      return false;
    }

    // Pass 2: allocation-free numeric accumulation.
    for (std::size_t index = 0; index < num_aggregates_; ++index) {
      const AggSpec& spec = aggregates_[index];
      AggCell& target = cell[index];
      if (spec.kind == AggKind::CountStar) {
        target.i64 = checkedAddInt64(target.i64, 1, "COUNT");
        target.has_value = 1;
        continue;
      }
      const Vector& vector = chunk.column(static_cast<std::size_t>(spec.value_column));
      const bool valid = vector.isValid(row);
      switch (spec.kind) {
        case AggKind::CountStar:
          break;
        case AggKind::Count:
          if (valid) {
            target.i64 = checkedAddInt64(target.i64, 1, "COUNT");
          }
          target.has_value = 1;
          break;
        case AggKind::Sum:
          if (valid) {
            if (value_types_[index] == Type::Double) {
              target.f64 += vector.getDouble(row);
            } else {
              target.i64 =
                  checkedAddInt64(target.i64, vector.getInt64(row), "SUM");
            }
            target.has_value = 1;
          }
          break;
        case AggKind::Min:
        case AggKind::Max: {
          if (!valid || value_types_[index] == Type::String) {
            break;
          }
          const bool replace =
              target.has_value == 0 ||
              (spec.kind == AggKind::Min
                   ? typedLess(value_types_[index], valueAsInt(vector, row),
                               numericValue(vector, row), {},
                               target.i64, target.f64, {})
                   : typedGreater(value_types_[index], valueAsInt(vector, row),
                                  numericValue(vector, row), {},
                                  target.i64, target.f64, {}));
          if (replace) {
            if (value_types_[index] == Type::Double) {
              target.f64 = vector.getDouble(row);
            } else {
              target.i64 = vector.getInt64(row);
            }
            target.has_value = 1;
          }
          break;
        }
        case AggKind::Avg:
          if (valid) {
            target.f64 += numericValue(vector, row);
            target.i64 = checkedAddInt64(target.i64, 1, "AVG count");
            target.has_value = 1;
          }
          break;
        case AggKind::CountDistinct:
          break;
      }
    }
    return true;
  }

  struct ParsedCell {
    AggCell cell;
    std::vector<std::vector<std::uint8_t>> distinct_values;
    std::vector<std::uint8_t> string_value;
  };

  using ParsedRecord = std::vector<ParsedCell>;

  /// Merges a parsed spilled record.  Returns false when memory is exhausted.
  bool combineRecord(std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                     const ParsedRecord& record) {
    std::size_t slot = 0;
    const ProbeResult probe = findOrInsert(hash, key, key_size, &slot);
    if (probe == ProbeResult::NeedMemory) {
      return false;
    }
    AggCell* cell = num_aggregates_ == 0 ? nullptr : cells_.data() + slot * num_aggregates_;

    try {
      for (std::size_t index = 0; index < num_aggregates_; ++index) {
        const AggSpec& spec = aggregates_[index];
        if (spec.kind == AggKind::CountDistinct) {
          if (!record[index].distinct_values.empty()) {
            ensureDistinctSet(cell[index]);
            auto* set = static_cast<DistinctSet*>(cell[index].ptr);
            for (const auto& value : record[index].distinct_values) {
              set->insert(value.data(), value.size(),
                          hashBytes(value.data(), value.size(), kDistinctSalt ^ hash));
            }
            cell[index].i64 = static_cast<std::int64_t>(set->size());
          }
        } else if ((spec.kind == AggKind::Min || spec.kind == AggKind::Max) &&
                   value_types_[index] == Type::String) {
          if (record[index].cell.has_value != 0) {
            const std::string_view value =
                record[index].string_value.empty()
                    ? std::string_view{}
                    : std::string_view(
                          reinterpret_cast<const char*>(record[index].string_value.data()),
                          record[index].string_value.size());
            mergeStringExtreme(cell[index], value, spec.kind);
          }
        }
      }
    } catch (const MemoryLimitExceeded&) {
      return false;
    } catch (const std::bad_alloc&) {
      return false;
    }

    for (std::size_t index = 0; index < num_aggregates_; ++index) {
      const AggSpec& spec = aggregates_[index];
      AggCell& target = cell[index];
      const AggCell& source = record[index].cell;
      switch (spec.kind) {
        case AggKind::CountStar:
        case AggKind::Count:
        case AggKind::Sum:
          target.i64 = checkedAddInt64(target.i64, source.i64, "aggregate");
          target.f64 += source.f64;
          target.has_value = static_cast<std::uint8_t>(target.has_value | source.has_value);
          break;
        case AggKind::Min:
        case AggKind::Max:
          if (value_types_[index] == Type::String) {
            break;
          }
          if (source.has_value != 0) {
            const bool replace =
                target.has_value == 0 ||
                (spec.kind == AggKind::Min
                     ? typedLess(value_types_[index], source.i64, source.f64, {},
                                 target.i64, target.f64, {})
                     : typedGreater(value_types_[index], source.i64, source.f64, {},
                                    target.i64, target.f64, {}));
            if (replace) {
              target.i64 = source.i64;
              target.f64 = source.f64;
              target.has_value = 1;
            }
          }
          break;
        case AggKind::Avg:
          target.f64 += source.f64;
          target.i64 = checkedAddInt64(target.i64, source.i64, "AVG count");
          if (target.i64 > 0) {
            target.has_value = 1;
          }
          break;
        case AggKind::CountDistinct:
          break;
      }
    }
    return true;
  }

  template <typename F>
  void forEach(F&& callback) const {
    const std::uint8_t* arena = keyData();
    for (std::size_t slot = 0; slot < ctrl_.size(); ++slot) {
      if (ctrl_[slot] == 0) {
        continue;
      }
      const TableEntry& current = entries_[slot];
      callback(current.hash, current.key_length == 0 ? nullptr : arena + current.key_offset,
               static_cast<std::size_t>(current.key_length),
               num_aggregates_ == 0 ? nullptr : cells_.data() + slot * num_aggregates_);
    }
  }

 private:
  enum class ProbeResult { Found, Inserted, NeedMemory };

  static std::int64_t valueAsInt(const Vector& vector, std::size_t row) {
    return vector.type() == Type::Int64 ? vector.getInt64(row) : 0;
  }

  void ensureDistinctSet(AggCell& cell) {
    if (cell.ptr != nullptr) {
      return;
    }
    void* memory = pool_->allocate(sizeof(DistinctSet), alignof(DistinctSet));
    try {
      cell.ptr = new (memory) DistinctSet(*pool_);
    } catch (...) {
      pool_->deallocate(memory, sizeof(DistinctSet), alignof(DistinctSet));
      throw;
    }
    cell.i64 = 0;
  }

  void mergeStringExtreme(AggCell& cell, std::string_view value, AggKind kind) {
    const bool has_current = cell.has_value != 0;
    if (has_current) {
      const auto current_length = static_cast<std::size_t>(cell.i64);
      const std::string_view current =
          cell.ptr == nullptr
              ? std::string_view{}
              : std::string_view(reinterpret_cast<const char*>(cell.ptr), current_length);
      if ((kind == AggKind::Min && !(value < current)) ||
          (kind == AggKind::Max && !(value > current))) {
        return;
      }
    }
    if (value.size() > (std::numeric_limits<std::int64_t>::max)()) {
      throw ResourceExhausted("string aggregate value exceeds 8 EiB");
    }
    std::uint8_t* next = nullptr;
    if (!value.empty()) {
      next = static_cast<std::uint8_t*>(pool_->allocate(value.size(), alignof(std::uint8_t)));
      std::memcpy(next, value.data(), value.size());
    }
    if (cell.ptr != nullptr && cell.has_value != 0) {
      pool_->deallocate(cell.ptr, static_cast<std::size_t>(cell.i64), alignof(std::uint8_t));
    }
    cell.ptr = next;
    cell.i64 = static_cast<std::int64_t>(value.size());
    cell.has_value = 1;
  }

  void destroyCell(const AggSpec& spec, AggCell& cell, std::size_t index) {
    if (spec.kind == AggKind::CountDistinct && cell.ptr != nullptr) {
      auto* set = static_cast<DistinctSet*>(cell.ptr);
      set->~DistinctSet();
      pool_->deallocate(set, sizeof(DistinctSet), alignof(DistinctSet));
      cell.ptr = nullptr;
    } else if ((spec.kind == AggKind::Min || spec.kind == AggKind::Max) &&
               value_types_[index] == Type::String && cell.ptr != nullptr &&
               cell.has_value != 0) {
      pool_->deallocate(cell.ptr, static_cast<std::size_t>(cell.i64), alignof(std::uint8_t));
      cell.ptr = nullptr;
    }
  }

  void releaseResources() {
    if (ctrl_.empty()) {
      return;
    }
    for (std::size_t slot = 0; slot < ctrl_.size(); ++slot) {
      if (ctrl_[slot] == 0) {
        continue;
      }
      if (num_aggregates_ == 0) {
        continue;
      }
      AggCell* cell = cells_.data() + slot * num_aggregates_;
      for (std::size_t index = 0; index < num_aggregates_; ++index) {
        destroyCell(aggregates_[index], cell[index], index);
      }
    }
  }

  template <typename V>
  static void freeVector(V& vector) {
    V empty{vector.get_allocator()};
    vector.swap(empty);
  }

  void freeAllVectors() {
    freeVector(ctrl_);
    freeVector(entries_);
    freeVector(cells_);
    freeVector(arena_);
  }

  void resetFields() {
    size_ = 0;
    mask_ = 0;
    uniform_hash_ = true;
    first_hash_ = 0;
    has_entries_ = false;
  }

  bool growTo(std::size_t new_capacity) {
    std::vector<std::uint8_t, PoolAllocator<std::uint8_t>> next_ctrl{
        PoolAllocator<std::uint8_t>(pool_)};
    std::vector<TableEntry, PoolAllocator<TableEntry>> next_entries{
        PoolAllocator<TableEntry>(pool_)};
    std::vector<AggCell, PoolAllocator<AggCell>> next_cells{
        PoolAllocator<AggCell>(pool_)};
    try {
      next_ctrl.resize(new_capacity, 0);
      next_entries.resize(new_capacity);
      next_cells.resize(new_capacity * num_aggregates_);
    } catch (const MemoryLimitExceeded&) {
      return false;
    } catch (const std::bad_alloc&) {
      return false;
    }

    const std::size_t new_mask = new_capacity - 1U;
    for (std::size_t slot = 0; slot < ctrl_.size(); ++slot) {
      if (ctrl_[slot] == 0) {
        continue;
      }
      std::size_t target = static_cast<std::size_t>(entries_[slot].hash) & new_mask;
      while (next_ctrl[target] != 0) {
        target = (target + 1U) & new_mask;
      }
      next_ctrl[target] = 1;
      next_entries[target] = entries_[slot];
      for (std::size_t index = 0; index < num_aggregates_; ++index) {
        next_cells[target * num_aggregates_ + index] =
            cells_[slot * num_aggregates_ + index];
      }
    }

    ctrl_.swap(next_ctrl);
    entries_.swap(next_entries);
    cells_.swap(next_cells);
    mask_ = new_mask;
    return true;
  }

  ProbeResult findOrInsert(std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                           std::size_t* slot_out) {
    if (mask_ != 0) {
      std::size_t probe = static_cast<std::size_t>(hash) & mask_;
      while (ctrl_[probe] != 0) {
        const TableEntry& current = entries_[probe];
        if (current.hash == hash && current.key_length == key_size &&
            (key_size == 0 ||
             std::memcmp(arena_.data() + current.key_offset, key, key_size) == 0)) {
          *slot_out = probe;
          return ProbeResult::Found;
        }
        probe = (probe + 1U) & mask_;
      }
      if ((size_ + 1U) * 2U > capacity()) {
        if (!growTo(capacity() * 2U)) {
          return ProbeResult::NeedMemory;
        }
      }
    } else {
      if (!growTo(kInitialCapacity)) {
        return ProbeResult::NeedMemory;
      }
    }

    std::size_t slot = static_cast<std::size_t>(hash) & mask_;
    while (ctrl_[slot] != 0) {
      const TableEntry& current = entries_[slot];
      if (current.hash == hash && current.key_length == key_size &&
          (key_size == 0 ||
           std::memcmp(arena_.data() + current.key_offset, key, key_size) == 0)) {
        *slot_out = slot;
        return ProbeResult::Found;
      }
      slot = (slot + 1U) & mask_;
    }

    if (key_size > (std::numeric_limits<std::uint32_t>::max)()) {
      throw ResourceExhausted("group key exceeds 4 GiB");
    }
    if (static_cast<std::size_t>(arena_.size()) + key_size >
        (std::numeric_limits<std::uint32_t>::max)()) {
      throw ResourceExhausted("group key arena exceeds 4 GiB");
    }
    const auto key_offset = static_cast<std::uint32_t>(arena_.size());
    if (key_size != 0) {
      try {
        arena_.insert(arena_.end(), key, key + key_size);
      } catch (const MemoryLimitExceeded&) {
        return ProbeResult::NeedMemory;
      } catch (const std::bad_alloc&) {
        return ProbeResult::NeedMemory;
      }
    }

    ctrl_[slot] = 1;
    entries_[slot].hash = hash;
    entries_[slot].key_offset = key_offset;
    entries_[slot].key_length = static_cast<std::uint32_t>(key_size);
    for (std::size_t index = 0; index < num_aggregates_; ++index) {
      cells_[slot * num_aggregates_ + index] = AggCell{};
    }
    ++size_;
    if (!has_entries_) {
      first_hash_ = hash;
      has_entries_ = true;
    } else if (hash != first_hash_) {
      uniform_hash_ = false;
    }
    *slot_out = slot;
    return ProbeResult::Inserted;
  }

  MemoryPool* pool_;
  std::vector<AggSpec> aggregates_;
  std::vector<Type> key_types_;
  std::vector<Type> value_types_;
  std::size_t num_aggregates_;
  std::vector<std::uint8_t, PoolAllocator<std::uint8_t>> ctrl_;
  std::vector<TableEntry, PoolAllocator<TableEntry>> entries_;
  std::vector<AggCell, PoolAllocator<AggCell>> cells_;
  std::vector<std::uint8_t, PoolAllocator<std::uint8_t>> arena_;
  std::size_t size_ = 0;
  std::size_t mask_ = 0;
  bool uniform_hash_ = true;
  std::uint64_t first_hash_ = 0;
  bool has_entries_ = false;
  std::vector<std::uint8_t> value_scratch_;
};

Type aggregateOutputType(const AggSpec& spec, Type value_type) {
  switch (spec.kind) {
    case AggKind::CountStar:
    case AggKind::Count:
    case AggKind::CountDistinct:
      return Type::Int64;
    case AggKind::Sum:
    case AggKind::Min:
    case AggKind::Max:
      return value_type;
    case AggKind::Avg:
      return Type::Double;
  }
  return Type::Int64;
}

void validateSpecs(const std::vector<int>& key_columns, const std::vector<AggSpec>& aggregates,
                   const std::vector<HavingSpec>& having) {
  if (key_columns.empty() && aggregates.empty()) {
    throw std::invalid_argument("aggregation requires group keys or aggregates");
  }
  for (const int column : key_columns) {
    if (column < 0) {
      throw std::invalid_argument("negative group-key column index");
    }
  }
  for (const AggSpec& spec : aggregates) {
    if (spec.kind == AggKind::CountStar) {
      if (spec.value_column != -1) {
        throw std::invalid_argument("COUNT(*) must not reference a value column");
      }
    } else if (spec.value_column < 0) {
      throw std::invalid_argument("aggregate requires a non-negative value column");
    }
  }
  for (const HavingSpec& predicate : having) {
    if (predicate.aggregate_index >= aggregates.size()) {
      throw std::invalid_argument("HAVING aggregate index out of range");
    }
  }
}

void validateOptions(const AggregationOptions& options) {
  if (options.radix_bits == 0 || options.radix_bits > 16) {
    throw std::invalid_argument("radix_bits must be in [1, 16]");
  }
  if (options.output_batch_size == 0) {
    throw std::invalid_argument("output_batch_size must be positive");
  }
  if (options.max_recursion_depth == 0) {
    throw std::invalid_argument("max_recursion_depth must be positive");
  }
}

void serializeRecord(std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                     const AggCell* cells, const std::vector<AggSpec>& aggregates,
                     const std::vector<Type>& value_types, std::vector<std::uint8_t>& out) {
  if (key_size > (std::numeric_limits<std::uint32_t>::max)()) {
    throw ResourceExhausted("spilled key exceeds 4 GiB");
  }
  out.clear();
  appendU64(out, hash);
  appendU32(out, static_cast<std::uint32_t>(key_size));
  appendBytes(out, key, key_size);
  for (std::size_t index = 0; index < aggregates.size(); ++index) {
    const AggCell& cell = cells[index];
    appendU64(out, static_cast<std::uint64_t>(cell.i64));
    std::uint64_t double_bits = 0;
    std::memcpy(&double_bits, &cell.f64, sizeof(double_bits));
    appendU64(out, double_bits);
    out.push_back(cell.has_value);
    for (int pad = 0; pad < 7; ++pad) {
      out.push_back(0);
    }
    if (aggregates[index].kind == AggKind::CountDistinct) {
      const auto* set = static_cast<const DistinctSet*>(cell.ptr);
      const std::size_t count = set == nullptr ? 0 : set->size();
      if (count > (std::numeric_limits<std::uint32_t>::max)()) {
        throw ResourceExhausted("distinct set exceeds 4 GiB entries");
      }
      appendU32(out, static_cast<std::uint32_t>(count));
      if (set != nullptr) {
        set->forEach([&](const std::uint8_t* value, std::size_t length) {
          if (length > (std::numeric_limits<std::uint32_t>::max)()) {
            throw ResourceExhausted("distinct value exceeds 4 GiB");
          }
          appendU32(out, static_cast<std::uint32_t>(length));
          appendBytes(out, value, length);
        });
      }
    } else if ((aggregates[index].kind == AggKind::Min ||
                aggregates[index].kind == AggKind::Max) &&
               value_types[index] == Type::String) {
      const std::size_t length =
          (cell.has_value != 0 && cell.ptr != nullptr)
              ? static_cast<std::size_t>(cell.i64)
              : 0U;
      if (length > (std::numeric_limits<std::uint32_t>::max)()) {
        throw ResourceExhausted("string aggregate value exceeds 4 GiB");
      }
      appendU32(out, static_cast<std::uint32_t>(length));
      if (length != 0) {
        appendBytes(out, static_cast<const std::uint8_t*>(cell.ptr), length);
      }
    }
  }
}

struct RecordHeader {
  std::uint64_t hash = 0;
  const std::uint8_t* key = nullptr;
  std::size_t key_size = 0;
};

RecordHeader parseRecord(const std::uint8_t* data, std::size_t size,
                         const std::vector<AggSpec>& aggregates,
                         const std::vector<Type>& value_types,
                         GroupTable::ParsedRecord& out) {
  Cursor cursor(data, size);
  RecordHeader header;
  header.hash = cursor.u64();
  header.key_size = cursor.u32();
  header.key = header.key_size == 0 ? nullptr : cursor.bytes(header.key_size);
  out.resize(aggregates.size());
  for (std::size_t index = 0; index < aggregates.size(); ++index) {
    GroupTable::ParsedCell& parsed = out[index];
    parsed.cell = AggCell{};
    parsed.distinct_values.clear();
    parsed.string_value.clear();
    parsed.cell.i64 = static_cast<std::int64_t>(cursor.u64());
    const std::uint64_t double_bits = cursor.u64();
    std::memcpy(&parsed.cell.f64, &double_bits, sizeof(double_bits));
    parsed.cell.has_value = cursor.u8();
    cursor.skip(7);
    if (aggregates[index].kind == AggKind::CountDistinct) {
      const std::uint32_t count = cursor.u32();
      parsed.distinct_values.reserve(count);
      for (std::uint32_t item = 0; item < count; ++item) {
        const std::uint32_t length = cursor.u32();
        const std::uint8_t* value = length == 0 ? nullptr : cursor.bytes(length);
        if (length == 0) {
          parsed.distinct_values.emplace_back();
        } else {
          parsed.distinct_values.emplace_back(value, value + length);
        }
      }
    } else if ((aggregates[index].kind == AggKind::Min ||
                aggregates[index].kind == AggKind::Max) &&
               value_types[index] == Type::String) {
      const std::uint32_t length = cursor.u32();
      if (length != 0) {
        const std::uint8_t* value = cursor.bytes(length);
        parsed.string_value.assign(value, value + length);
      }
    }
  }
  return header;
}

void parseCellsToRecord(const AggCell* cells, const std::vector<AggSpec>& aggregates,
                        const std::vector<Type>& value_types,
                        GroupTable::ParsedRecord& out) {
  out.resize(aggregates.size());
  for (std::size_t index = 0; index < aggregates.size(); ++index) {
    GroupTable::ParsedCell& parsed = out[index];
    parsed.cell = cells[index];
    parsed.cell.ptr = nullptr;
    parsed.distinct_values.clear();
    parsed.string_value.clear();
    if (aggregates[index].kind == AggKind::CountDistinct && cells[index].ptr != nullptr) {
      const auto* set = static_cast<const DistinctSet*>(cells[index].ptr);
      parsed.cell.i64 = static_cast<std::int64_t>(set->size());
      set->forEach([&](const std::uint8_t* value, std::size_t length) {
        parsed.distinct_values.emplace_back(value, value + length);
      });
    } else if ((aggregates[index].kind == AggKind::Min ||
                aggregates[index].kind == AggKind::Max) &&
               value_types[index] == Type::String && cells[index].ptr != nullptr &&
               cells[index].has_value != 0) {
      const auto* bytes = static_cast<const std::uint8_t*>(cells[index].ptr);
      const std::size_t length = static_cast<std::size_t>(cells[index].i64);
      if (length != 0) {
        parsed.string_value.assign(bytes, bytes + length);
      }
    }
  }
}

RoutingMode chooseRoutingMode(const GroupTable& table, std::uint32_t level,
                              std::uint32_t radix_bits) {
  if (normalBits(level, radix_bits) == 0) {
    return RoutingMode::Fallback;
  }
  if (table.size() > 1 && table.uniformHash()) {
    return RoutingMode::Fallback;
  }
  return RoutingMode::Normal;
}

void flushTableToPartitions(GroupTable& table, SpillStore& store,
                            const std::vector<AggSpec>& aggregates,
                            const std::vector<Type>& value_types,
                            const std::vector<std::uint32_t>& partitions,
                            std::uint32_t level, RoutingMode mode, std::uint32_t radix_bits,
                            std::uint64_t seed, std::vector<std::uint8_t>& scratch) {
  const std::size_t expected = childCount(level, mode, radix_bits);
  if (partitions.size() != expected) {
    throw std::logic_error("partition vector size does not match routing level");
  }
  table.forEach([&](std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                    const AggCell* cells) {
    const std::uint32_t target =
        routeIndex(hash, key, key_size, level, mode, radix_bits, seed);
    if (target >= partitions.size()) {
      throw std::logic_error("radix route produced out-of-range partition");
    }
    serializeRecord(hash, key, key_size, cells, aggregates, value_types, scratch);
    store.appendRecord(partitions[target], scratch.data(), scratch.size());
  });
}

struct PartitionBuildResult {
  std::unique_ptr<GroupTable> table;
  std::vector<std::uint32_t> children;
};

PartitionBuildResult buildPartitionTable(
    MemoryPool& pool, SpillStore& store, const std::vector<AggSpec>& aggregates,
    const std::vector<Type>& key_types, const std::vector<Type>& value_types,
    const AggregationOptions& options, std::uint32_t partition, std::uint32_t level) {
  if (level > options.max_recursion_depth) {
    throw ResourceExhausted("maximum recursive repartition depth exceeded at level " +
                            std::to_string(level));
  }

  PartitionBuildResult result;
  auto table = std::make_unique<GroupTable>(pool, aggregates, key_types, value_types);
  std::vector<std::uint8_t> scratch;
  GroupTable::ParsedRecord parsed;
  bool flushed = false;
  RoutingMode mode = RoutingMode::Normal;
  bool saw_record = false;

  {
    auto reader = store.openPartition(partition);
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    while (reader->next(&data, &size)) {
      saw_record = true;
      const RecordHeader header =
          parseRecord(data, size, aggregates, value_types, parsed);
      while (!table->combineRecord(header.hash, header.key, header.key_size, parsed)) {
        if (!options.enable_spilling) {
          throw MemoryLimitExceeded(0, pool.limit(), pool.used());
        }
        if (table->empty()) {
          throw ResourceExhausted(
              "a single group's aggregate state does not fit in the memory budget");
        }
        if (!flushed) {
          mode = chooseRoutingMode(*table, level, options.radix_bits);
          const std::size_t count = childCount(level, mode, options.radix_bits);
          result.children.reserve(count);
          for (std::size_t child = 0; child < count; ++child) {
            result.children.push_back(store.createPartition());
          }
          flushed = true;
        }
        flushTableToPartitions(*table, store, aggregates, value_types, result.children,
                               level, mode, options.radix_bits, options.hash_seed, scratch);
        table->reset();
      }
    }
  }
  store.dropPartition(partition);

  if (!saw_record) {
    return result;
  }
  if (!flushed) {
    if (!table->empty()) {
      result.table = std::move(table);
    }
    return result;
  }
  if (!table->empty()) {
    flushTableToPartitions(*table, store, aggregates, value_types, result.children, level,
                           mode, options.radix_bits, options.hash_seed, scratch);
    table->reset();
  }

  std::vector<std::uint32_t> non_empty;
  non_empty.reserve(result.children.size());
  for (const std::uint32_t child : result.children) {
    if (store.recordCount(child) != 0) {
      non_empty.push_back(child);
    } else {
      store.dropPartition(child);
    }
  }
  result.children = std::move(non_empty);
  return result;
}

void appendDecodedKey(const std::uint8_t* data, std::size_t size,
                      const std::vector<Type>& key_types, DataChunk& out) {
  Cursor cursor(data, size);
  for (std::size_t index = 0; index < key_types.size(); ++index) {
    Vector& vector = out.column(index);
    const std::uint8_t tag = cursor.u8();
    if (tag == 0) {
      vector.appendNull();
      continue;
    }
    switch (key_types[index]) {
      case Type::Int64:
        vector.appendInt64(static_cast<std::int64_t>(cursor.u64()));
        break;
      case Type::Double: {
        const std::uint64_t bits = cursor.u64();
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof(value));
        vector.appendDouble(value);
        break;
      }
      case Type::String: {
        const std::uint32_t length = cursor.u32();
        const std::uint8_t* bytes = cursor.bytes(length);
        vector.appendString(std::string_view(reinterpret_cast<const char*>(bytes), length));
        break;
      }
    }
  }
}

Scalar makeScalarForAggregate(const AggCell& cell, const AggSpec& spec, Type value_type) {
  switch (spec.kind) {
    case AggKind::CountStar:
    case AggKind::Count:
      return Scalar::fromInt64(cell.i64);
    case AggKind::CountDistinct: {
      const auto* set = static_cast<const DistinctSet*>(cell.ptr);
      return Scalar::fromInt64(set == nullptr ? 0 : static_cast<std::int64_t>(set->size()));
    }
    case AggKind::Sum:
      if (cell.has_value == 0) {
        return Scalar::null(value_type);
      }
      return value_type == Type::Double ? Scalar::fromDouble(cell.f64)
                                        : Scalar::fromInt64(cell.i64);
    case AggKind::Min:
    case AggKind::Max:
      if (cell.has_value == 0) {
        return Scalar::null(value_type);
      }
      if (value_type == Type::String) {
        const std::size_t length = static_cast<std::size_t>(cell.i64);
        if (length == 0) {
          return Scalar::fromString(std::string{});
        }
        return Scalar::fromString(
            std::string(reinterpret_cast<const char*>(cell.ptr), length));
      }
      return value_type == Type::Double ? Scalar::fromDouble(cell.f64)
                                        : Scalar::fromInt64(cell.i64);
    case AggKind::Avg:
      if (cell.i64 == 0) {
        return Scalar::null(Type::Double);
      }
      return Scalar::fromDouble(cell.f64 / static_cast<double>(cell.i64));
  }
  return Scalar::null(value_type);
}

bool evaluateHaving(const std::vector<HavingSpec>& having, const std::vector<Scalar>& values) {
  for (const HavingSpec& predicate : having) {
    const Scalar& value = values[predicate.aggregate_index];
    if (value.is_null || predicate.value_is_null) {
      return false;
    }
    double numeric = 0.0;
    if (value.type == Type::Int64) {
      numeric = static_cast<double>(value.i64);
    } else if (value.type == Type::Double) {
      numeric = value.f64;
    } else {
      return false;
    }
    bool passes = false;
    switch (predicate.op) {
      case CompareOp::Eq:
        passes = numeric == predicate.value;
        break;
      case CompareOp::Ne:
        passes = numeric != predicate.value;
        break;
      case CompareOp::Lt:
        passes = numeric < predicate.value;
        break;
      case CompareOp::Le:
        passes = numeric <= predicate.value;
        break;
      case CompareOp::Gt:
        passes = numeric > predicate.value;
        break;
      case CompareOp::Ge:
        passes = numeric >= predicate.value;
        break;
    }
    if (!passes) {
      return false;
    }
  }
  return true;
}

}  // namespace

ResourceExhausted::ResourceExhausted(const std::string& message)
    : std::runtime_error(message) {}

AggSpec AggSpec::countStar() { return AggSpec{AggKind::CountStar, -1}; }
AggSpec AggSpec::count(int column) { return AggSpec{AggKind::Count, column}; }
AggSpec AggSpec::sum(int column) { return AggSpec{AggKind::Sum, column}; }
AggSpec AggSpec::min(int column) { return AggSpec{AggKind::Min, column}; }
AggSpec AggSpec::max(int column) { return AggSpec{AggKind::Max, column}; }
AggSpec AggSpec::avg(int column) { return AggSpec{AggKind::Avg, column}; }
AggSpec AggSpec::countDistinct(int column) {
  return AggSpec{AggKind::CountDistinct, column};
}

Scalar Scalar::null(Type type) {
  Scalar scalar;
  scalar.type = type;
  scalar.is_null = true;
  return scalar;
}

Scalar Scalar::fromInt64(std::int64_t value) {
  Scalar scalar;
  scalar.type = Type::Int64;
  scalar.is_null = false;
  scalar.i64 = value;
  return scalar;
}

Scalar Scalar::fromDouble(double value) {
  Scalar scalar;
  scalar.type = Type::Double;
  scalar.is_null = false;
  scalar.f64 = value;
  return scalar;
}

Scalar Scalar::fromString(std::string value) {
  Scalar scalar;
  scalar.type = Type::String;
  scalar.is_null = false;
  scalar.str = std::move(value);
  return scalar;
}

struct Aggregator::Impl {
  MemoryPool& pool;
  SpillStore& store;
  std::vector<int> key_columns;
  std::vector<AggSpec> aggregates;
  std::vector<HavingSpec> having;
  AggregationOptions options;
  std::vector<Type> key_types;
  std::vector<Type> value_types;
  bool schema_set = false;
  std::unique_ptr<GroupTable> table;
  std::vector<std::uint32_t> root_partitions;
  bool roots_created = false;
  bool root_mode_decided = false;
  RoutingMode root_mode = RoutingMode::Normal;
  bool spilled = false;
  std::size_t spill_flushes = 0;
  bool finalized = false;
  std::vector<std::uint8_t> key_scratch;
  std::vector<std::uint8_t> record_scratch;
  std::size_t rows_seen = 0;

  Impl(MemoryPool& memory_pool, SpillStore& spill_store, std::vector<int> keys,
       std::vector<AggSpec> specs, std::vector<HavingSpec> predicates,
       AggregationOptions agg_options)
      : pool(memory_pool),
        store(spill_store),
        key_columns(std::move(keys)),
        aggregates(std::move(specs)),
        having(std::move(predicates)),
        options(std::move(agg_options)) {
    validateOptions(options);
    validateSpecs(key_columns, aggregates, having);
  }

  void ensureTable() {
    if (!table) {
      table = std::make_unique<GroupTable>(pool, aggregates, key_types, value_types);
    }
  }

  std::uint64_t baseHash(const std::uint8_t* key, std::size_t size) const {
    if (options.hash_override) {
      return options.hash_override(key, size);
    }
    return hashBytes(key, size, options.hash_seed);
  }

  void setSchema(const DataChunk& chunk) {
    const std::size_t rows = chunk.rowCount();
    for (std::size_t column = 0; column < chunk.columnCount(); ++column) {
      if (chunk.column(column).size() != rows) {
        throw std::invalid_argument("DataChunk columns have different row counts");
      }
    }

    std::vector<Type> next_keys;
    next_keys.reserve(key_columns.size());
    for (const int column : key_columns) {
      if (static_cast<std::size_t>(column) >= chunk.columnCount()) {
        throw std::out_of_range("group-key column index out of range");
      }
      next_keys.push_back(chunk.column(static_cast<std::size_t>(column)).type());
    }

    std::vector<Type> next_values;
    next_values.reserve(aggregates.size());
    for (const AggSpec& spec : aggregates) {
      if (spec.kind == AggKind::CountStar) {
        next_values.push_back(Type::Int64);
        continue;
      }
      if (static_cast<std::size_t>(spec.value_column) >= chunk.columnCount()) {
        throw std::out_of_range("aggregate value column index out of range");
      }
      const Type value_type = chunk.column(static_cast<std::size_t>(spec.value_column)).type();
      if ((spec.kind == AggKind::Sum || spec.kind == AggKind::Avg) &&
          !isNumeric(value_type)) {
        throw std::invalid_argument("SUM/AVG requires a numeric value column");
      }
      next_values.push_back(value_type);
    }

    if (!schema_set) {
      key_types = std::move(next_keys);
      value_types = std::move(next_values);
      schema_set = true;
    } else if (next_keys != key_types || next_values != value_types) {
      throw std::invalid_argument("DataChunk schema does not match previous batches");
    }
    ensureTable();
  }

  void ensureRoots() {
    if (!root_mode_decided) {
      root_mode = chooseRoutingMode(*table, 0, options.radix_bits);
      root_mode_decided = true;
    }
    if (!roots_created) {
      const std::size_t count = childCount(0, root_mode, options.radix_bits);
      root_partitions.reserve(count);
      for (std::size_t index = 0; index < count; ++index) {
        root_partitions.push_back(store.createPartition());
      }
      roots_created = true;
    }
  }

  void spillRoot() {
    if (!table || table->empty()) {
      throw ResourceExhausted(
          "cannot spill an empty aggregation table; the memory budget is too small");
    }
    ensureRoots();
    flushTableToPartitions(*table, store, aggregates, value_types, root_partitions, 0,
                           root_mode, options.radix_bits, options.hash_seed, record_scratch);
    ++spill_flushes;
    table->reset();
    spilled = true;
  }

  void insertParsed(std::uint64_t hash, const std::uint8_t* key, std::size_t key_size,
                    const GroupTable::ParsedRecord& record) {
    ensureTable();
    while (!table->combineRecord(hash, key, key_size, record)) {
      if (!options.enable_spilling) {
        throw MemoryLimitExceeded(0, pool.limit(), pool.used());
      }
      spillRoot();
    }
  }
};

struct AggregationResult::Impl {
  MemoryPool* pool;
  SpillStore* store;
  std::vector<AggSpec> aggregates;
  std::vector<Type> key_types;
  std::vector<Type> value_types;
  std::vector<HavingSpec> having;
  AggregationOptions options;
  std::unique_ptr<GroupTable> current;
  std::size_t current_slot = 0;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> pending;
  std::vector<Type> output_types;
  std::vector<Scalar> aggregate_scratch;
  std::size_t batches = 0;
  std::uint32_t max_level = 0;
  bool synthetic_empty_global = false;
  bool synthetic_done = false;
  bool done = false;

  Impl(MemoryPool& memory_pool, SpillStore& spill_store, std::vector<AggSpec> specs,
       std::vector<Type> keys, std::vector<Type> values, std::vector<HavingSpec> predicates,
       AggregationOptions agg_options)
      : pool(&memory_pool),
        store(&spill_store),
        aggregates(std::move(specs)),
        key_types(std::move(keys)),
        value_types(std::move(values)),
        having(std::move(predicates)),
        options(std::move(agg_options)) {
    output_types = key_types;
    output_types.reserve(key_types.size() + aggregates.size());
    for (std::size_t index = 0; index < aggregates.size(); ++index) {
      const Type value_type = index < value_types.size() ? value_types[index] : Type::Int64;
      output_types.push_back(aggregateOutputType(aggregates[index], value_type));
    }
    aggregate_scratch.resize(aggregates.size());
  }

  void ensureSchema(DataChunk& out) const {
    if (out.columnCount() == 0) {
      for (const Type type : output_types) {
        out.addColumn(type);
      }
      return;
    }
    if (out.columnCount() != output_types.size()) {
      throw std::invalid_argument("result DataChunk has the wrong number of columns");
    }
    for (std::size_t index = 0; index < output_types.size(); ++index) {
      if (out.column(index).type() != output_types[index]) {
        throw std::invalid_argument("result DataChunk has an incompatible column type");
      }
    }
  }

  void appendRow(const GroupTable& table, std::size_t slot, DataChunk& out) {
    const TableEntry& entry = table.entry(slot);
    const AggCell* cells = table.cells(slot);
    for (std::size_t index = 0; index < aggregates.size(); ++index) {
      aggregate_scratch[index] =
          makeScalarForAggregate(cells[index], aggregates[index], value_types[index]);
    }
    if (!evaluateHaving(having, aggregate_scratch)) {
      return;
    }
    const std::uint8_t* key =
        entry.key_length == 0 ? nullptr : table.keyData() + entry.key_offset;
    appendDecodedKey(key, entry.key_length, key_types, out);
    for (std::size_t index = 0; index < aggregates.size(); ++index) {
      const Scalar& value = aggregate_scratch[index];
      Vector& vector = out.column(key_types.size() + index);
      if (value.is_null) {
        vector.appendNull();
        continue;
      }
      appendScalar(vector, value);
    }
  }

  static void appendScalar(Vector& vector, const Scalar& value) {
    switch (value.type) {
      case Type::Int64:
        vector.appendInt64(value.i64);
        break;
      case Type::Double:
        vector.appendDouble(value.f64);
        break;
      case Type::String:
        vector.appendString(value.str);
        break;
    }
  }

  bool appendSyntheticGlobalRow(DataChunk& out) {
    synthetic_done = true;
    for (std::size_t index = 0; index < aggregates.size(); ++index) {
      switch (aggregates[index].kind) {
        case AggKind::CountStar:
        case AggKind::Count:
        case AggKind::CountDistinct:
          aggregate_scratch[index] = Scalar::fromInt64(0);
          break;
        case AggKind::Sum:
        case AggKind::Min:
        case AggKind::Max:
        case AggKind::Avg:
          aggregate_scratch[index] = Scalar::null(output_types[key_types.size() + index]);
          break;
      }
    }
    if (!evaluateHaving(having, aggregate_scratch)) {
      return false;
    }
    for (std::size_t index = 0; index < aggregates.size(); ++index) {
      Vector& vector = out.column(key_types.size() + index);
      if (aggregate_scratch[index].is_null) {
        vector.appendNull();
      } else {
        appendScalar(vector, aggregate_scratch[index]);
      }
    }
    return true;
  }

  bool next(DataChunk& out) {
    ensureSchema(out);
    out.clearRows();
    const std::size_t batch = (std::max)(std::size_t{1}, options.output_batch_size);

    if (synthetic_empty_global && !synthetic_done) {
      (void)appendSyntheticGlobalRow(out);
      if (out.rowCount() != 0) {
        ++batches;
        if (pending.empty() && !current) {
          done = true;
        }
        return true;
      }
    }

    while (out.rowCount() < batch) {
      if (!current) {
        if (pending.empty()) {
          done = true;
          break;
        }
        const auto pending_item = pending.back();
        pending.pop_back();
        if (pending_item.second > max_level) {
          max_level = pending_item.second;
        }
        PartitionBuildResult built =
            buildPartitionTable(*pool, *store, aggregates, key_types, value_types, options,
                                pending_item.first, pending_item.second);
        if (built.table && !built.table->empty()) {
          current = std::move(built.table);
          current_slot = 0;
        } else {
          for (auto iterator = built.children.rbegin(); iterator != built.children.rend();
               ++iterator) {
            pending.emplace_back(*iterator, pending_item.second + 1U);
          }
        }
        continue;
      }

      while (current_slot < current->capacity() && out.rowCount() < batch) {
        const std::size_t slot = current_slot++;
        if (!current->occupied(slot)) {
          continue;
        }
        appendRow(*current, slot, out);
      }
      if (current_slot >= current->capacity()) {
        current.reset();
        current_slot = 0;
      }
      if (out.rowCount() >= batch) {
        break;
      }
    }

    if (out.rowCount() != 0) {
      ++batches;
      if (!current && pending.empty()) {
        done = true;
      }
      return true;
    }
    return false;
  }

  std::vector<ResultRow> collectAll() {
    std::vector<ResultRow> rows;
    DataChunk chunk;
    while (next(chunk)) {
      for (std::size_t row = 0; row < chunk.rowCount(); ++row) {
        ResultRow result;
        result.keys.reserve(key_types.size());
        result.aggregates.reserve(aggregates.size());
        for (std::size_t column = 0; column < chunk.columnCount(); ++column) {
          const Vector& vector = chunk.column(column);
          Scalar scalar;
          if (vector.isNull(row)) {
            scalar = Scalar::null(vector.type());
          } else {
            switch (vector.type()) {
              case Type::Int64:
                scalar = Scalar::fromInt64(vector.getInt64(row));
                break;
              case Type::Double:
                scalar = Scalar::fromDouble(vector.getDouble(row));
                break;
              case Type::String:
                scalar = Scalar::fromString(std::string(vector.getString(row)));
                break;
            }
          }
          if (column < key_types.size()) {
            result.keys.push_back(std::move(scalar));
          } else {
            result.aggregates.push_back(std::move(scalar));
          }
        }
        rows.push_back(std::move(result));
      }
    }
    return rows;
  }
};

AggregationResult::AggregationResult(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

AggregationResult::~AggregationResult() = default;

AggregationResult::AggregationResult(AggregationResult&& other) noexcept
    : impl_(std::move(other.impl_)) {}

AggregationResult& AggregationResult::operator=(AggregationResult&& other) noexcept {
  if (this != &other) {
    impl_ = std::move(other.impl_);
  }
  return *this;
}

bool AggregationResult::next(DataChunk& out) {
  if (!impl_) {
    return false;
  }
  return impl_->next(out);
}

std::vector<ResultRow> AggregationResult::collectAll() {
  if (!impl_) {
    return {};
  }
  return impl_->collectAll();
}

bool AggregationResult::exhausted() const noexcept {
  return !impl_ || impl_->done;
}

std::size_t AggregationResult::batchesProduced() const noexcept {
  return impl_ ? impl_->batches : 0;
}

std::uint32_t AggregationResult::maxRecursionDepth() const noexcept {
  return impl_ ? impl_->max_level : 0;
}

std::size_t AggregationResult::keyColumnCount() const noexcept {
  return impl_ ? impl_->key_types.size() : 0;
}

std::size_t AggregationResult::aggregateColumnCount() const noexcept {
  return impl_ ? impl_->aggregates.size() : 0;
}

const std::vector<Type>& AggregationResult::outputTypes() const noexcept {
  static const std::vector<Type> empty;
  return impl_ ? impl_->output_types : empty;
}

Aggregator::Aggregator(MemoryPool& pool, SpillStore& store, std::vector<int> key_columns,
                       std::vector<AggSpec> aggregates, AggregationOptions options)
    : impl_(std::make_unique<Impl>(pool, store, std::move(key_columns),
                                   std::move(aggregates), std::vector<HavingSpec>{},
                                   std::move(options))) {}

Aggregator::Aggregator(MemoryPool& pool, SpillStore& store, std::vector<int> key_columns,
                       std::vector<AggSpec> aggregates, std::vector<HavingSpec> having,
                       AggregationOptions options)
    : impl_(std::make_unique<Impl>(pool, store, std::move(key_columns),
                                   std::move(aggregates), std::move(having),
                                   std::move(options))) {}

Aggregator::~Aggregator() = default;

Aggregator::Aggregator(Aggregator&& other) noexcept : impl_(std::move(other.impl_)) {}

Aggregator& Aggregator::operator=(Aggregator&& other) noexcept {
  if (this != &other) {
    impl_ = std::move(other.impl_);
  }
  return *this;
}

void Aggregator::update(const DataChunk& chunk) {
  if (!impl_) {
    throw std::logic_error("use of moved-from Aggregator");
  }
  if (impl_->finalized) {
    throw std::logic_error("cannot update a finalised Aggregator");
  }
  impl_->setSchema(chunk);
  impl_->rows_seen += chunk.rowCount();
  if (chunk.rowCount() == 0) {
    return;
  }
  for (std::size_t row = 0; row < chunk.rowCount(); ++row) {
    encodeKey(chunk, impl_->key_columns, row, impl_->key_scratch);
    const std::uint8_t* key =
        impl_->key_scratch.empty() ? nullptr : impl_->key_scratch.data();
    const std::uint64_t hash = impl_->baseHash(key, impl_->key_scratch.size());
    while (!impl_->table->updateRow(hash, key, impl_->key_scratch.size(), chunk, row)) {
      if (!impl_->options.enable_spilling) {
        throw MemoryLimitExceeded(0, impl_->pool.limit(), impl_->pool.used());
      }
      if (impl_->table->empty()) {
        throw ResourceExhausted(
            "aggregation table cannot fit in the configured memory budget");
      }
      impl_->spillRoot();
    }
  }
}

void Aggregator::combine(Aggregator& other) {
  if (this == &other) {
    throw std::invalid_argument("cannot combine an Aggregator with itself");
  }
  if (!impl_ || !other.impl_) {
    throw std::logic_error("use of moved-from Aggregator");
  }
  if (impl_->finalized || other.impl_->finalized) {
    throw std::logic_error("cannot combine a finalised Aggregator");
  }
  if (impl_->key_columns != other.impl_->key_columns) {
    throw std::invalid_argument("cannot combine aggregators with different group keys");
  }
  if (impl_->aggregates.size() != other.impl_->aggregates.size()) {
    throw std::invalid_argument("cannot combine aggregators with different aggregates");
  }
  for (std::size_t index = 0; index < impl_->aggregates.size(); ++index) {
    if (impl_->aggregates[index].kind != other.impl_->aggregates[index].kind ||
        impl_->aggregates[index].value_column != other.impl_->aggregates[index].value_column) {
      throw std::invalid_argument("cannot combine aggregators with different aggregates");
    }
  }

  if (!other.impl_->schema_set) {
    return;
  }
  if (!impl_->schema_set) {
    impl_->key_types = other.impl_->key_types;
    impl_->value_types = other.impl_->value_types;
    impl_->schema_set = true;
    impl_->ensureTable();
  } else if (impl_->key_types != other.impl_->key_types ||
             impl_->value_types != other.impl_->value_types) {
    throw std::invalid_argument("cannot combine aggregators with different input schemas");
  }

  GroupTable::ParsedRecord parsed;
  if (other.impl_->table) {
    other.impl_->table->forEach(
        [&](std::uint64_t /*hash*/, const std::uint8_t* key, std::size_t key_size,
            const AggCell* cells) {
          parseCellsToRecord(cells, other.impl_->aggregates, other.impl_->value_types, parsed);
          const std::uint64_t destination_hash = impl_->baseHash(key, key_size);
          impl_->insertParsed(destination_hash, key, key_size, parsed);
        });
  }

  for (const std::uint32_t partition : other.impl_->root_partitions) {
    if (other.impl_->store.recordCount(partition) == 0) {
      continue;
    }
    auto reader = other.impl_->store.openPartition(partition);
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    while (reader->next(&data, &size)) {
      const RecordHeader header = parseRecord(data, size, other.impl_->aggregates,
                                              other.impl_->value_types, parsed);
      const std::uint64_t destination_hash =
          impl_->baseHash(header.key, header.key_size);
      impl_->insertParsed(destination_hash, header.key, header.key_size, parsed);
    }
  }
  impl_->rows_seen += other.impl_->rows_seen;
}

std::unique_ptr<AggregationResult> Aggregator::finalize() {
  if (!impl_) {
    throw std::logic_error("use of moved-from Aggregator");
  }
  if (impl_->finalized) {
    throw std::logic_error("Aggregator::finalize called twice");
  }
  impl_->finalized = true;

  auto result_impl = std::make_unique<AggregationResult::Impl>(
      impl_->pool, impl_->store, impl_->aggregates, impl_->key_types, impl_->value_types,
      impl_->having, impl_->options);
  if (impl_->key_columns.empty() && impl_->rows_seen == 0) {
    result_impl->synthetic_empty_global = true;
  }

  if (!impl_->spilled) {
    if (impl_->table) {
      result_impl->current = std::move(impl_->table);
      result_impl->current_slot = 0;
    }
    return std::unique_ptr<AggregationResult>(
        new AggregationResult(std::move(result_impl)));
  }

  if (impl_->table && !impl_->table->empty()) {
    impl_->ensureRoots();
    flushTableToPartitions(*impl_->table, impl_->store, impl_->aggregates,
                           impl_->value_types, impl_->root_partitions, 0, impl_->root_mode,
                           impl_->options.radix_bits, impl_->options.hash_seed,
                           impl_->record_scratch);
    ++impl_->spill_flushes;
    impl_->table->reset();
  }

  result_impl->pending.reserve(impl_->root_partitions.size());
  for (const std::uint32_t partition : impl_->root_partitions) {
    if (impl_->store.recordCount(partition) != 0) {
      result_impl->pending.emplace_back(partition, 1U);
    }
  }
  return std::unique_ptr<AggregationResult>(
      new AggregationResult(std::move(result_impl)));
}

bool Aggregator::hasSpilled() const noexcept {
  return impl_ && impl_->spilled;
}

std::size_t Aggregator::spilledPartitionCount() const noexcept {
  if (!impl_ || !impl_->roots_created) {
    return 0;
  }
  std::size_t count = 0;
  for (const std::uint32_t partition : impl_->root_partitions) {
    if (impl_->store.recordCount(partition) != 0) {
      ++count;
    }
  }
  return count;
}

std::uint64_t Aggregator::spilledBytes() const noexcept {
  return impl_ ? impl_->store.bytesWritten() : 0;
}

std::size_t Aggregator::spillFlushCount() const noexcept {
  return impl_ ? impl_->spill_flushes : 0;
}

std::size_t Aggregator::groupCountInMemory() const noexcept {
  return impl_ && impl_->table ? impl_->table->size() : 0;
}

MemoryPool& Aggregator::pool() noexcept {
  static MemoryPool fallback_pool(0);
  return impl_ ? impl_->pool : fallback_pool;
}

const std::vector<Type>& Aggregator::keyTypes() const noexcept {
  static const std::vector<Type> empty;
  return impl_ ? impl_->key_types : empty;
}

const std::vector<Type>& Aggregator::valueTypes() const noexcept {
  static const std::vector<Type> empty;
  return impl_ ? impl_->value_types : empty;
}

}  // namespace vagg
