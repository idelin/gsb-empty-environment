#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

namespace vagg {

enum class Type : std::uint8_t {
  Int64,
  Double,
  String,
  BIGINT = Int64,
  DOUBLE = Double,
  VARCHAR = String,
};

const char* typeName(Type type) noexcept;

/// A typed, columnar vector with a validity bitmap.
///
/// The validity byte is 1 for a valid SQL value and 0 for SQL NULL.  All
/// vectors in a DataChunk must have the same length.
class Vector {
 public:
  explicit Vector(Type type);

  Type type() const noexcept { return type_; }
  std::size_t size() const noexcept { return size_; }

  bool isValid(std::size_t row) const;
  bool isNull(std::size_t row) const { return !isValid(row); }

  void setNull(std::size_t row, bool is_null);
  void appendNull();
  void appendInt64(std::int64_t value);
  void appendDouble(double value);
  void appendString(std::string_view value);
  void appendFrom(const Vector& other, std::size_t row);

  std::int64_t getInt64(std::size_t row) const;
  double getDouble(std::size_t row) const;
  std::string_view getString(std::size_t row) const;

  const std::uint8_t* validityData() const noexcept { return validity_.data(); }

  void reserve(std::size_t rows);
  void clear();

 private:
  void checkRow(std::size_t row) const;
  void checkType(Type expected) const;

  Type type_;
  std::size_t size_ = 0;
  std::vector<std::uint8_t> validity_;
  std::vector<std::int64_t> int64_data_;
  std::vector<double> double_data_;
  std::vector<std::uint64_t> string_offsets_;
  std::vector<char> string_data_;
};

/// A columnar batch used as both aggregation input and output batches.
class DataChunk {
 public:
  DataChunk() = default;

  std::size_t rowCount() const noexcept;
  std::size_t columnCount() const noexcept { return columns_.size(); }
  std::size_t numRows() const noexcept { return rowCount(); }
  std::size_t numColumns() const noexcept { return columnCount(); }
  bool empty() const noexcept { return rowCount() == 0; }

  Vector& addColumn(Type type);
  void addColumn(Vector column);

  Vector& column(std::size_t index);
  const Vector& column(std::size_t index) const;

  void reserve(std::size_t rows);
  void clearRows();
  void clear();

 private:
  std::deque<Vector> columns_;
};

}  // namespace vagg
