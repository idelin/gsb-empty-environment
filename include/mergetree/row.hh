#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mergetree/value.hh"

namespace mergetree {

// 一行数据。origin_block 记录该行最初写入时的全局 block number，
// 用于判断异步 Mutation 是否适用（按行而非仅按部件）。
struct Row {
    std::vector<Value> fields;
    int64_t origin_block = 0;
    int64_t write_seq = 0;

    Row() = default;
    explicit Row(std::vector<Value> values) : fields(std::move(values)) {}

    Value& operator[](size_t index) { return fields[index]; }
    const Value& operator[](size_t index) const { return fields[index]; }
    size_t size() const noexcept { return fields.size(); }
};

}  // namespace mergetree
