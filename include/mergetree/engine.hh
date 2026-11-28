#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "mergetree/row.hh"
#include "mergetree/schema.hh"

namespace mergetree {

enum class EngineKind { Replacing, VersionedCollapsing };

struct EngineConfig {
    EngineKind kind = EngineKind::Replacing;
    size_t version_column = 0;
    size_t sign_or_delete_column = 0;
    std::string sign_column_name;
    std::string version_column_name;

    static EngineConfig replacing(size_t version_column,
                                  size_t is_deleted_column) {
        EngineConfig config;
        config.kind = EngineKind::Replacing;
        config.version_column = version_column;
        config.sign_or_delete_column = is_deleted_column;
        return config;
    }

    static EngineConfig collapsing(size_t sign_column, size_t version_column) {
        EngineConfig config;
        config.kind = EngineKind::VersionedCollapsing;
        config.version_column = version_column;
        config.sign_or_delete_column = sign_column;
        return config;
    }
};

inline bool same_sorting_key(const Row& lhs,
                             const Row& rhs,
                             const std::vector<size_t>& key_columns) {
    for (size_t column : key_columns) {
        if (Value::compare(lhs[column], rhs[column]) != 0) {
            return false;
        }
    }
    return true;
}

inline int64_t int_column(const Row& row, size_t column) {
    return row[column].as_int64();
}

// ReplacingMergeTree(ver, is_deleted)：
// 同排序键保留最大 ver；同 ver 由 write_seq 决定后写胜出；
// 胜出行为删除标记时整键清除。
inline std::vector<Row> combine_replacing(
    std::vector<Row> rows,
    const std::vector<size_t>& key_columns,
    size_t version_column,
    size_t is_deleted_column) {
    std::vector<Row> result;
    size_t index = 0;
    while (index < rows.size()) {
        size_t end = index + 1;
        while (end < rows.size() &&
               same_sorting_key(rows[index], rows[end], key_columns)) {
            ++end;
        }

        size_t winner = index;
        for (size_t candidate = index + 1; candidate < end; ++candidate) {
            const int64_t winner_ver = int_column(rows[winner], version_column);
            const int64_t candidate_ver =
                int_column(rows[candidate], version_column);
            if (candidate_ver > winner_ver ||
                (candidate_ver == winner_ver &&
                 rows[candidate].write_seq > rows[winner].write_seq)) {
                winner = candidate;
            }
        }

        if (int_column(rows[winner], is_deleted_column) == 0) {
            result.push_back(rows[winner]);
        }
        index = end;
    }
    return result;
}

// VersionedCollapsingMergeTree(sign, version)：
// 输入已按 (sorting_key, version) 排序。对每个 (key, version) 组，
// 用堆栈精确抵消 +1/-1 对；乱序到达（-1 先于 +1）同样可抵消，
// 不同 version 永不互相抵消，未配对行全部保留。
inline std::vector<Row> combine_collapsing(
    std::vector<Row> rows,
    const std::vector<size_t>& key_columns,
    size_t sign_column,
    size_t version_column) {
    std::vector<Row> result;
    size_t index = 0;
    while (index < rows.size()) {
        std::vector<Row> stack;
        const size_t group_start = index;
        while (index < rows.size() &&
               same_sorting_key(rows[group_start], rows[index], key_columns) &&
               int_column(rows[group_start], version_column) ==
                   int_column(rows[index], version_column)) {
            const int64_t sign = int_column(rows[index], sign_column);
            if (sign != 1 && sign != -1) {
                throw std::invalid_argument(
                    "collapsing sign must be +1 or -1");
            }
            if (!stack.empty() &&
                int_column(stack.back(), sign_column) == -sign) {
                stack.pop_back();  // 抵消一对（与到达顺序无关）
            } else {
                stack.push_back(rows[index]);
            }
            ++index;
        }
        for (Row& row : stack) {
            result.push_back(std::move(row));
        }
    }
    return result;
}

inline std::vector<Row> combine_rows(std::vector<Row> rows,
                                     const Schema& schema,
                                     const EngineConfig& engine) {
    if (engine.kind == EngineKind::Replacing) {
        return combine_replacing(std::move(rows), schema.key_columns(),
                                 engine.version_column,
                                 engine.sign_or_delete_column);
    }
    return combine_collapsing(std::move(rows), schema.key_columns(),
                              engine.sign_or_delete_column,
                              engine.version_column);
}

}  // namespace mergetree
