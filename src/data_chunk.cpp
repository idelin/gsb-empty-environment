#include "vagg/data_chunk.h"

#include <stdexcept>
#include <utility>

namespace vagg {

const char* typeName(Type type) noexcept {
  switch (type) {
    case Type::Int64:
      return "BIGINT";
    case Type::Double:
      return "DOUBLE";
    case Type::String:
      return "VARCHAR";
  }
  return "UNKNOWN";
}

Vector::Vector(Type type) : type_(type) {
  if (type_ == Type::String) {
    string_offsets_.push_back(0);
  }
}

void Vector::checkRow(std::size_t row) const {
  if (row >= size_) {
    throw std::out_of_range("Vector row index out of range");
  }
}

void Vector::checkType(Type expected) const {
  if (type_ != expected) {
    throw std::logic_error("Vector type mismatch");
  }
}

bool Vector::isValid(std::size_t row) const {
  checkRow(row);
  return validity_[row] != 0;
}

void Vector::setNull(std::size_t row, bool is_null) {
  checkRow(row);
  validity_[row] = is_null ? std::uint8_t{0} : std::uint8_t{1};
}

void Vector::appendNull() {
  validity_.push_back(0);
  switch (type_) {
    case Type::Int64:
      int64_data_.push_back(0);
      break;
    case Type::Double:
      double_data_.push_back(0.0);
      break;
    case Type::String:
      string_offsets_.push_back(string_offsets_.back());
      break;
  }
  ++size_;
}

void Vector::appendInt64(std::int64_t value) {
  checkType(Type::Int64);
  validity_.push_back(1);
  int64_data_.push_back(value);
  ++size_;
}

void Vector::appendDouble(double value) {
  checkType(Type::Double);
  validity_.push_back(1);
  double_data_.push_back(value);
  ++size_;
}

void Vector::appendString(std::string_view value) {
  checkType(Type::String);
  validity_.push_back(1);
  string_data_.insert(string_data_.end(), value.begin(), value.end());
  string_offsets_.push_back(static_cast<std::uint64_t>(string_data_.size()));
  ++size_;
}

void Vector::appendFrom(const Vector& other, std::size_t row) {
  if (type_ != other.type_) {
    throw std::logic_error("Vector::appendFrom type mismatch");
  }
  if (!other.isValid(row)) {
    appendNull();
    return;
  }
  switch (type_) {
    case Type::Int64:
      appendInt64(other.getInt64(row));
      break;
    case Type::Double:
      appendDouble(other.getDouble(row));
      break;
    case Type::String:
      appendString(other.getString(row));
      break;
  }
}

std::int64_t Vector::getInt64(std::size_t row) const {
  checkType(Type::Int64);
  checkRow(row);
  return int64_data_[row];
}

double Vector::getDouble(std::size_t row) const {
  checkType(Type::Double);
  checkRow(row);
  return double_data_[row];
}

std::string_view Vector::getString(std::size_t row) const {
  checkType(Type::String);
  checkRow(row);
  if (validity_[row] == 0) {
    return {};
  }
  const auto begin = static_cast<std::size_t>(string_offsets_[row]);
  const auto end = static_cast<std::size_t>(string_offsets_[row + 1]);
  return std::string_view(string_data_.data() + begin, end - begin);
}

void Vector::reserve(std::size_t rows) {
  validity_.reserve(rows);
  switch (type_) {
    case Type::Int64:
      int64_data_.reserve(rows);
      break;
    case Type::Double:
      double_data_.reserve(rows);
      break;
    case Type::String:
      string_offsets_.reserve(rows + 1);
      break;
  }
}

void Vector::clear() {
  size_ = 0;
  validity_.clear();
  int64_data_.clear();
  double_data_.clear();
  string_offsets_.clear();
  string_data_.clear();
  if (type_ == Type::String) {
    string_offsets_.push_back(0);
  }
}

std::size_t DataChunk::rowCount() const noexcept {
  return columns_.empty() ? 0 : columns_.front().size();
}

Vector& DataChunk::addColumn(Type type) {
  for (const auto& existing : columns_) {
    if (existing.size() != 0) {
      throw std::logic_error("Cannot add a column after rows were appended");
    }
  }
  columns_.emplace_back(type);
  return columns_.back();
}

void DataChunk::addColumn(Vector column) {
  if (!columns_.empty()) {
    const std::size_t expected = columns_.front().size();
    for (const auto& existing : columns_) {
      if (existing.size() != expected) {
        throw std::logic_error("DataChunk columns have inconsistent row counts");
      }
    }
    if (column.size() != expected) {
      throw std::logic_error("Cannot add a column with a different row count");
    }
  }
  columns_.push_back(std::move(column));
}

Vector& DataChunk::column(std::size_t index) {
  if (index >= columns_.size()) {
    throw std::out_of_range("DataChunk column index out of range");
  }
  return columns_[index];
}

const Vector& DataChunk::column(std::size_t index) const {
  if (index >= columns_.size()) {
    throw std::out_of_range("DataChunk column index out of range");
  }
  return columns_[index];
}

void DataChunk::reserve(std::size_t rows) {
  for (auto& column : columns_) {
    column.reserve(rows);
  }
}

void DataChunk::clearRows() {
  for (auto& column : columns_) {
    column.clear();
  }
}

void DataChunk::clear() {
  columns_.clear();
}

}  // namespace vagg
