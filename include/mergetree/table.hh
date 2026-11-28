#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "mergetree/data_part.hh"
#include "mergetree/engine.hh"
#include "mergetree/mutation.hh"
#include "mergetree/row.hh"
#include "mergetree/schema.hh"

namespace mergetree {

using PartPtr = std::shared_ptr<const DataPart>;
using PartSet = std::vector<PartPtr>;

// 不可变快照：抓取时的部件目录 + Mutation 日志。
// 后台合并只替换共享指针集合，已持有快照的查询继续读旧部件，
// 从而实现原子部件目录提交与读写并发互不干扰。
class Snapshot {
public:
    Snapshot() = default;
    Snapshot(PartSet parts, std::shared_ptr<const MutationLog> mutations)
        : parts_(std::move(parts)), mutations_(std::move(mutations)) {}

    const PartSet& parts() const noexcept { return parts_; }
    const MutationLog& mutations() const noexcept {
        static const MutationLog empty;
        return mutations_ ? *mutations_ : empty;
    }

    std::vector<std::string> part_names() const {
        std::vector<std::string> names;
        names.reserve(parts_.size());
        for (const PartPtr& part : parts_) {
            names.push_back(part->name());
        }
        return names;
    }

private:
    PartSet parts_;
    std::shared_ptr<const MutationLog> mutations_;
};

struct SelectOptions {
    bool final = false;
    KeyRange range = KeyRange::all();
    RowPredicate where;
};

struct SelectResult {
    std::vector<Row> rows;
    ScanStats stats;
};

class Table {
public:
    Table(Schema schema, EngineConfig engine, size_t index_granularity = 8192)
        : schema_(std::move(schema)),
          engine_(engine),
          index_granularity_(index_granularity),
          mutation_log_(std::make_shared<MutationLog>()) {
        validate_engine();
        if (index_granularity == 0) {
            throw std::invalid_argument("index granularity must be positive");
        }
    }

    const Schema& schema() const noexcept { return schema_; }
    const EngineConfig& engine() const noexcept { return engine_; }
    size_t index_granularity() const noexcept { return index_granularity_; }

    // 普通插入：分配一个全局 block number，生成 level=0 的不可变部件。
    PartPtr insert(std::vector<Row> rows) {
        validate_rows(rows);
        std::unique_lock lock(mutex_);
        const int64_t block = ++block_counter_;
        int64_t seq = write_seq_;
        for (Row& row : rows) {
            row.origin_block = block;
            row.write_seq = ++seq;
        }
        write_seq_ = seq;
        sort_rows(rows);

        auto part = DataPart::create(
            DataPart::build_name(block, block, 0, 0), block, block, 0, 0,
            std::move(rows), schema_, index_granularity_);
        parts_.push_back(part);
        return part;
    }

    // 异步 ALTER DELETE：仅入队并分配全局 mutation_version，不立即重写部件。
    int64_t enqueue_delete(RowPredicate where) {
        std::unique_lock lock(mutex_);
        const int64_t version = ++block_counter_;
        Mutation mutation;
        mutation.version = version;
        mutation.kind = MutationKind::Delete;
        mutation.where = std::move(where);
        append_mutation(std::move(mutation));
        return version;
    }

    // 异步 ALTER UPDATE：禁止修改排序键列（否则稀疏主键与排序失效）。
    int64_t enqueue_update(std::vector<Assignment> assignments,
                           RowPredicate where) {
        if (assignments.empty()) {
            throw std::invalid_argument("update needs at least one assignment");
        }
        for (const Assignment& assignment : assignments) {
            if (assignment.column >= schema_.column_count()) {
                throw std::invalid_argument("assignment column out of range");
            }
            if (schema_.is_key_column(assignment.column)) {
                throw std::invalid_argument(
                    "updating sorting key columns is not supported");
            }
        }
        std::unique_lock lock(mutex_);
        const int64_t version = ++block_counter_;
        Mutation mutation;
        mutation.version = version;
        mutation.kind = MutationKind::Update;
        mutation.where = std::move(where);
        mutation.assignments = std::move(assignments);
        append_mutation(std::move(mutation));
        return version;
    }

    Snapshot take_snapshot() const {
        std::shared_lock lock(mutex_);
        return Snapshot(parts_, mutation_log_);
    }

    SelectResult select(const SelectOptions& options) const {
        return select(take_snapshot(), options);
    }

    SelectResult select(const Snapshot& snapshot,
                        const SelectOptions& options) const {
        SelectResult result;
        std::vector<Row> accumulated;
        for (const PartPtr& part : snapshot.parts()) {
            ScanStats part_stats;
            // 非 FINAL 模式下，WHERE 在 Mutation 投影后按行过滤。
            std::vector<Row> rows = part->scan(
                schema_, options.range,
                options.final ? RowPredicate{} : options.where, part_stats);
            result.stats.add(part_stats);
            rows = project_rows(std::move(rows), part, snapshot.mutations());
            for (Row& row : rows) {
                accumulated.push_back(std::move(row));
            }
        }

        if (options.final) {
            sort_rows(accumulated);
            accumulated =
                combine_rows(std::move(accumulated), schema_, engine_);
            if (options.where) {
                std::vector<Row> filtered;
                for (Row& row : accumulated) {
                    if (options.where(row)) {
                        filtered.push_back(std::move(row));
                    }
                }
                accumulated = std::move(filtered);
            }
        }
        result.stats.rows_returned = accumulated.size();
        result.rows = std::move(accumulated);
        return result;
    }

    // 后台多路归并：物化适用 Mutation -> 引擎语义合并 -> 原子替换部件目录。
    // part_indices 为空时合并当前目录中的全部部件。
    PartPtr merge_parts(const std::vector<size_t>& part_indices = {}) {
        std::unique_lock lock(mutex_);
        if (parts_.empty()) {
            throw std::invalid_argument("no parts to merge");
        }
        std::vector<size_t> selected = part_indices;
        if (selected.empty()) {
            selected.resize(parts_.size());
            for (size_t i = 0; i < parts_.size(); ++i) {
                selected[i] = i;
            }
        }
        std::vector<PartPtr> sources;
        sources.reserve(selected.size());
        for (size_t index : selected) {
            if (index >= parts_.size()) {
                throw std::invalid_argument("part index out of range");
            }
            sources.push_back(parts_[index]);
        }

        // 单部件且无待物化 Mutation 时无需重写。
        if (sources.size() == 1 &&
            sources[0]->mutation_version() == latest_mutation_version()) {
            return sources[0];
        }

        int64_t min_block = std::numeric_limits<int64_t>::max();
        int64_t max_block = std::numeric_limits<int64_t>::min();
        uint32_t max_level = 0;
        std::vector<Row> merged;
        for (const PartPtr& part : sources) {
            min_block = std::min(min_block, part->min_block());
            max_block = std::max(max_block, part->max_block());
            max_level = std::max(max_level, part->level());
            std::vector<Row> rows =
                project_rows(part->rows(), part, *mutation_log_);
            for (Row& row : rows) {
                merged.push_back(std::move(row));
            }
        }
        sort_rows(merged);
        merged = combine_rows(std::move(merged), schema_, engine_);
        if (merged.empty()) {
            throw std::invalid_argument(
                "merge produced an empty part; all rows were removed");
        }

        const int64_t new_mutation_version = latest_mutation_version();
        auto new_part = DataPart::create(
            DataPart::build_name(min_block, max_block, max_level + 1,
                                 new_mutation_version),
            min_block, max_block, max_level + 1, new_mutation_version,
            std::move(merged), schema_, index_granularity_);

        // 原子目录提交：先在本地构建新向量，再整体替换共享状态。
        PartSet next;
        next.reserve(parts_.size() - sources.size() + 1);
        for (const PartPtr& part : parts_) {
            if (std::find(sources.begin(), sources.end(), part) ==
                sources.end()) {
                next.push_back(part);
            }
        }
        next.push_back(new_part);
        std::sort(next.begin(), next.end(),
                  [](const PartPtr& lhs, const PartPtr& rhs) {
                      return lhs->min_block() < rhs->min_block();
                  });
        parts_.swap(next);
        return new_part;
    }

    size_t part_count() const {
        std::shared_lock lock(mutex_);
        return parts_.size();
    }

    int64_t latest_mutation_version() const {
        return mutation_log_->empty() ? 0 : mutation_log_->back().version;
    }

private:
    // 核心投影规则：仅对 origin_block < mutation.version 的历史行生效；
    // origin_block >= mutation.version 的新写入行一律屏蔽该 Mutation。
    static bool mutation_applies(const Mutation& mutation, const Row& row,
                                 const DataPart& part) {
        if (part.mutation_version() >= mutation.version) {
            return false;  // 已物化进部件，跳过
        }
        return row.origin_block < mutation.version;
    }

    std::vector<Row> project_rows(std::vector<Row> rows,
                                  const PartPtr& part,
                                  const MutationLog& log) const {
        std::vector<Row> output;
        output.reserve(rows.size());
        for (Row& raw : rows) {
            bool deleted = false;
            Row current = std::move(raw);
            for (const Mutation& mutation : log) {
                if (!mutation_applies(mutation, current, *part)) {
                    continue;
                }
                ProjectionResult projected =
                    apply_mutation(mutation, std::move(current));
                if (projected.deleted) {
                    deleted = true;
                    break;
                }
                current = std::move(projected.row);
            }
            if (!deleted) {
                output.push_back(std::move(current));
            }
        }
        return output;
    }

    void append_mutation(Mutation mutation) {
        const int64_t latest = latest_mutation_version();
        if (mutation.version <= latest) {
            throw std::logic_error("mutation version must be monotonic");
        }
        auto next = std::make_shared<MutationLog>(*mutation_log_);
        next->push_back(std::move(mutation));
        mutation_log_.swap(next);
    }

    void sort_rows(std::vector<Row>& rows) const {
        const std::vector<size_t>& keys = schema_.key_columns();
        std::stable_sort(rows.begin(), rows.end(),
                         [&keys](const Row& lhs, const Row& rhs) {
                             for (size_t column : keys) {
                                 const int cmp =
                                     Value::compare(lhs[column], rhs[column]);
                                 if (cmp != 0) {
                                     return cmp < 0;
                                 }
                             }
                             return lhs.write_seq < rhs.write_seq;
                         });
    }

    void validate_engine() const {
        const size_t columns = schema_.column_count();
        if (engine_.version_column >= columns ||
            engine_.sign_or_delete_column >= columns) {
            throw std::invalid_argument("engine column out of range");
        }
        if (engine_.kind == EngineKind::VersionedCollapsing &&
            !schema_.is_key_column(engine_.version_column)) {
            throw std::invalid_argument(
                "collapsing version column must be part of the sorting key");
        }
    }

    void validate_rows(const std::vector<Row>& rows) const {
        if (rows.empty()) {
            throw std::invalid_argument("cannot insert empty block");
        }
        for (const Row& row : rows) {
            if (row.size() != schema_.column_count()) {
                throw std::invalid_argument("row width does not match schema");
            }
            for (size_t i = 0; i < row.size(); ++i) {
                if (row[i].is_null()) {
                    throw std::invalid_argument("null values are not supported");
                }
                check_value_type(row[i], schema_.columns()[i].type);
            }
            if (engine_.kind == EngineKind::VersionedCollapsing) {
                const int64_t sign =
                    row[engine_.sign_or_delete_column].as_int64();
                if (sign != 1 && sign != -1) {
                    throw std::invalid_argument(
                        "collapsing sign must be +1 or -1");
                }
            }
        }
    }

    static void check_value_type(const Value& value, ColumnType expected) {
        const auto& storage = value.storage();
        if (std::holds_alternative<std::monostate>(storage)) {
            throw std::invalid_argument("unexpected null value");
        }
        if (expected == ColumnType::Int64 &&
            !std::holds_alternative<int64_t>(storage)) {
            throw std::invalid_argument("expected Int64 column value");
        }
        if (expected == ColumnType::Double &&
            !std::holds_alternative<double>(storage)) {
            throw std::invalid_argument("expected Double column value");
        }
        if (expected == ColumnType::String &&
            !std::holds_alternative<std::string>(storage)) {
            throw std::invalid_argument("expected String column value");
        }
    }

    Schema schema_;
    EngineConfig engine_;
    size_t index_granularity_;
    mutable std::shared_mutex mutex_;
    PartSet parts_;
    std::shared_ptr<MutationLog> mutation_log_;
    int64_t block_counter_ = 0;
    int64_t write_seq_ = 0;
};

}  // namespace mergetree
