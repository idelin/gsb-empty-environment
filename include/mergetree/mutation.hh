#pragma once

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <vector>

#include "mergetree/row.hh"

namespace mergetree {

// 行级谓词与赋值表达式：库保持零依赖，不内置 SQL 解析器，
// 由嵌入方把 WHERE / SET 子句编译为下列回调。
using RowPredicate = std::function<bool(const Row&)>;
using RowExpression = std::function<Value(const Row&)>;

struct Assignment {
    size_t column;
    RowExpression expression;
};

enum class MutationKind { Delete, Update };

struct Mutation {
    int64_t version = 0;  // 全局递增 mutation_version
    MutationKind kind = MutationKind::Delete;
    RowPredicate where;   // 空谓词表示匹配全部行
    std::vector<Assignment> assignments;

    bool matches(const Row& row) const {
        return !where || where(row);
    }
};

using MutationLog = std::vector<Mutation>;

// 单条 Mutation 的投影结果。
struct ProjectionResult {
    bool deleted = false;
    Row row;
};

// 按一条 Mutation 投影一行：不匹配则原样返回。
inline ProjectionResult apply_mutation(const Mutation& mutation, Row row) {
    ProjectionResult result;
    if (!mutation.matches(row)) {
        result.row = std::move(row);
        return result;
    }
    if (mutation.kind == MutationKind::Delete) {
        result.deleted = true;
        result.row = std::move(row);
        return result;
    }
    for (const Assignment& assignment : mutation.assignments) {
        if (assignment.column >= row.size()) {
            throw std::invalid_argument("mutation assignment column out of range");
        }
        row[assignment.column] = assignment.expression(row);
    }
    result.row = std::move(row);
    return result;
}

}  // namespace mergetree
