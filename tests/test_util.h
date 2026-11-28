#pragma once

#include "vagg/aggregation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition)                                                              \
  do {                                                                                \
    if (!(condition)) {                                                               \
      std::ostringstream check_message;                                               \
      check_message << __FILE__ << ':' << __LINE__ << " CHECK failed: " #condition;   \
      throw std::runtime_error(check_message.str());                                  \
    }                                                                                 \
  } while (false)

namespace test {

inline std::string scalarSignature(const vagg::Scalar& scalar) {
  std::ostringstream out;
  out << static_cast<int>(scalar.type) << ':';
  if (scalar.is_null) {
    out << "NULL";
    return out.str();
  }
  switch (scalar.type) {
    case vagg::Type::Int64:
      out << scalar.i64;
      break;
    case vagg::Type::Double:
      out << scalar.f64;
      break;
    case vagg::Type::String:
      out << scalar.str;
      break;
  }
  return out.str();
}

inline std::string rowSignature(const vagg::ResultRow& row) {
  std::ostringstream out;
  for (const auto& key : row.keys) {
    out << scalarSignature(key) << '|';
  }
  return out.str();
}

inline bool scalarEqual(const vagg::Scalar& left, const vagg::Scalar& right) {
  if (left.type != right.type || left.is_null != right.is_null) {
    return false;
  }
  if (left.is_null) {
    return true;
  }
  switch (left.type) {
    case vagg::Type::Int64:
      return left.i64 == right.i64;
    case vagg::Type::Double: {
      if (std::isnan(left.f64) && std::isnan(right.f64)) {
        return true;
      }
      const double scale = (std::max)(1.0, (std::max)(std::fabs(left.f64), std::fabs(right.f64)));
      return std::fabs(left.f64 - right.f64) <= 1e-9 * scale;
    }
    case vagg::Type::String:
      return left.str == right.str;
  }
  return false;
}

inline void requireSameResults(const std::vector<vagg::ResultRow>& expected,
                               const std::vector<vagg::ResultRow>& actual) {
  CHECK(expected.size() == actual.size());
  std::map<std::string, const vagg::ResultRow*> expected_by_key;
  std::map<std::string, const vagg::ResultRow*> actual_by_key;
  for (const auto& row : expected) {
    expected_by_key.emplace(rowSignature(row), &row);
  }
  for (const auto& row : actual) {
    actual_by_key.emplace(rowSignature(row), &row);
  }
  CHECK(expected_by_key.size() == expected.size());
  CHECK(actual_by_key.size() == actual.size());
  CHECK(expected_by_key.size() == actual_by_key.size());
  for (const auto& item : expected_by_key) {
    const auto found = actual_by_key.find(item.first);
    CHECK(found != actual_by_key.end());
    const vagg::ResultRow& left = *item.second;
    const vagg::ResultRow& right = *found->second;
    CHECK(left.keys.size() == right.keys.size());
    CHECK(left.aggregates.size() == right.aggregates.size());
    for (std::size_t index = 0; index < left.keys.size(); ++index) {
      CHECK(scalarEqual(left.keys[index], right.keys[index]));
    }
    for (std::size_t index = 0; index < left.aggregates.size(); ++index) {
      if (!scalarEqual(left.aggregates[index], right.aggregates[index])) {
        std::ostringstream message;
        message << "aggregate mismatch for key " << item.first << " at column " << index
                << ": expected " << scalarSignature(left.aggregates[index]) << " got "
                << scalarSignature(right.aggregates[index]);
        throw std::runtime_error(message.str());
      }
    }
  }
}

inline vagg::ResultRow findRow(const std::vector<vagg::ResultRow>& rows,
                               const std::string& key_signature) {
  for (const auto& row : rows) {
    if (rowSignature(row) == key_signature) {
      return row;
    }
  }
  throw std::runtime_error("row not found: " + key_signature);
}

inline std::vector<vagg::ResultRow> chunkToRows(const vagg::DataChunk& chunk,
                                                std::size_t key_columns) {
  std::vector<vagg::ResultRow> rows;
  for (std::size_t row = 0; row < chunk.rowCount(); ++row) {
    vagg::ResultRow result;
    for (std::size_t column = 0; column < chunk.columnCount(); ++column) {
      const vagg::Vector& vector = chunk.column(column);
      vagg::Scalar scalar;
      if (vector.isNull(row)) {
        scalar = vagg::Scalar::null(vector.type());
      } else {
        switch (vector.type()) {
          case vagg::Type::Int64:
            scalar = vagg::Scalar::fromInt64(vector.getInt64(row));
            break;
          case vagg::Type::Double:
            scalar = vagg::Scalar::fromDouble(vector.getDouble(row));
            break;
          case vagg::Type::String:
            scalar = vagg::Scalar::fromString(std::string(vector.getString(row)));
            break;
        }
      }
      if (column < key_columns) {
        result.keys.push_back(std::move(scalar));
      } else {
        result.aggregates.push_back(std::move(scalar));
      }
    }
    rows.push_back(std::move(result));
  }
  return rows;
}

inline std::vector<vagg::ResultRow> runAggregation(
    const vagg::DataChunk& chunk, const std::vector<int>& keys,
    const std::vector<vagg::AggSpec>& aggregates, std::size_t memory_limit,
    vagg::SpillStore& store, const vagg::AggregationOptions& options = {}) {
  vagg::MemoryPool pool(memory_limit);
  vagg::Aggregator aggregator(pool, store, keys, aggregates, options);
  aggregator.update(chunk);
  auto result = aggregator.finalize();
  return result->collectAll();
}

}  // namespace test
