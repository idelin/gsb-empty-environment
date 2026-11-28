#pragma once

#include <stdexcept>
#include <string>
#include <vector>

#include "mergetree/value.hh"

namespace mergetree {

enum class ColumnType { Int64, Double, String };

struct ColumnSpec {
    std::string name;
    ColumnType type = ColumnType::Int64;
};

// 列布局 + 排序键（稀疏主键）列下标。
class Schema {
public:
    Schema(std::vector<ColumnSpec> columns, std::vector<size_t> key_columns)
        : columns_(std::move(columns)),
          key_columns_(std::move(key_columns)) {
        if (columns_.empty()) {
            throw std::invalid_argument("schema must contain columns");
        }
        if (key_columns_.empty()) {
            throw std::invalid_argument("sorting key must not be empty");
        }
        for (size_t index : key_columns_) {
            if (index >= columns_.size()) {
                throw std::invalid_argument("key column index out of range");
            }
        }
    }

    const std::vector<ColumnSpec>& columns() const noexcept {
        return columns_;
    }

    const std::vector<size_t>& key_columns() const noexcept {
        return key_columns_;
    }

    size_t column_count() const noexcept { return columns_.size(); }

    size_t column_index(const std::string& name) const {
        for (size_t i = 0; i < columns_.size(); ++i) {
            if (columns_[i].name == name) {
                return i;
            }
        }
        throw std::invalid_argument("unknown column: " + name);
    }

    bool has_column(const std::string& name) const noexcept {
        for (const auto& column : columns_) {
            if (column.name == name) {
                return true;
            }
        }
        return false;
    }

    bool is_key_column(size_t column) const noexcept {
        for (size_t key : key_columns_) {
            if (key == column) {
                return true;
            }
        }
        return false;
    }

    KeyTuple extract_key(const std::vector<Value>& fields) const {
        KeyTuple key;
        key.reserve(key_columns_.size());
        for (size_t index : key_columns_) {
            key.push_back(fields[index]);
        }
        return key;
    }

private:
    std::vector<ColumnSpec> columns_;
    std::vector<size_t> key_columns_;
};

}  // namespace mergetree
