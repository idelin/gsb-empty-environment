#ifndef MVCC_TYPES_HPP
#define MVCC_TYPES_HPP

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace mvcc {

// Hidden column DB_TRX_ID: transaction id allocated when a transaction begins.
using TrxId = std::uint64_t;

// Commit sequence number (InnoDB trx_no), assigned in commit order.
using TrxNo = std::uint64_t;

// Undo page / slot addressing encoded inside DB_ROLL_PTR.
using PageId = std::uint32_t;
using SlotId = std::uint32_t;
using RollPtr = std::uint64_t;

// Primary key type used by the demo table.
using PrimaryKey = std::int64_t;

// Column index inside a schema.
using ColumnIndex = std::uint32_t;

// Null roll pointer.
constexpr RollPtr kNullRollPtr = 0;

// Sentinel stored in DB_ROLL_PTR of a version that was born by a committed
// Insert undo which has already been released: the chain ends here because the
// row did not exist before the inserting transaction.
constexpr RollPtr kInsertBirthRollPtr = UINT64_C(0xFFFFFFFFFFFFFFFF);

enum class ValueType : std::uint8_t {
  Int64 = 0,
  String = 1,
};

// A dynamically typed column value. Zero third-party dependencies.
class Field {
 public:
  Field() : value_(std::monostate{}) {}
  Field(std::int64_t value) : value_(value) {}
  Field(const char* value) : value_(std::string(value)) {}
  Field(std::string value) : value_(std::move(value)) {}
  Field(std::monostate) : value_(std::monostate{}) {}

  bool isNull() const {
    return std::holds_alternative<std::monostate>(value_);
  }

  std::int64_t asInt() const { return std::get<std::int64_t>(value_); }

  const std::string& asString() const {
    return std::get<std::string>(value_);
  }

  ValueType type() const {
    if (std::holds_alternative<std::int64_t>(value_)) {
      return ValueType::Int64;
    }
    if (std::holds_alternative<std::string>(value_)) {
      return ValueType::String;
    }
    return ValueType::Int64;  // null has no declared type in this library
  }

  bool operator==(const Field& other) const;
  bool operator!=(const Field& other) const { return !(*this == other); }
  bool operator<(const Field& other) const;

 private:
  std::variant<std::monostate, std::int64_t, std::string> value_;
};

using Row = std::vector<Field>;

struct ColumnDef {
  std::string name;
  ValueType type = ValueType::Int64;
};

struct Schema {
  std::vector<ColumnDef> columns;
  ColumnIndex pk_column = 0;

  std::size_t size() const { return columns.size(); }
  const ColumnDef& at(ColumnIndex index) const {
    return columns[static_cast<std::size_t>(index)];
  }
};

struct IndexSpec {
  std::string name;
  ColumnIndex column = 0;
};

inline Field intField(std::int64_t value) { return Field(value); }

inline Field stringField(std::string value) { return Field(std::move(value)); }

std::string fieldToString(const Field& field);

// Encode/decode a roll pointer as (page_id << 32) | slot_id.
RollPtr encodeRollPtr(PageId page, SlotId slot);
void decodeRollPtr(RollPtr ptr, PageId& page, SlotId& slot);

}  // namespace mvcc

#endif  // MVCC_TYPES_HPP
