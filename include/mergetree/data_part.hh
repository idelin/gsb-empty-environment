#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "mergetree/row.hh"
#include "mergetree/schema.hh"
#include "mergetree/mutation.hh"

namespace mergetree {

struct KeyBound {
    KeyTuple value;
    bool inclusive = true;
    bool prefix = false;  // true 表示 value 是排序键前缀（仅 WHERE 前缀等值时使用）
};

struct KeyRange {
    std::optional<KeyBound> lower;
    std::optional<KeyBound> upper;

    static KeyRange all() { return KeyRange{}; }

    static KeyRange point(KeyTuple key) {
        KeyRange range;
        range.lower = KeyBound{key, true, false};
        range.upper = KeyBound{std::move(key), true, false};
        return range;
    }
};

struct ScanStats {
    size_t parts_read = 0;
    size_t granules_scanned = 0;
    size_t rows_scanned = 0;
    size_t rows_returned = 0;

    void add(const ScanStats& other) {
        parts_read += other.parts_read;
        granules_scanned += other.granules_scanned;
        rows_scanned += other.rows_scanned;
        rows_returned += other.rows_returned;
    }
};

// 有序不可变数据部件：minBlock_maxBlock_level[_mutVer]。
class DataPart {
public:
    static std::shared_ptr<DataPart> create(
        std::string name,
        int64_t min_block,
        int64_t max_block,
        uint32_t level,
        int64_t mutation_version,
        std::vector<Row> rows,
        const Schema& schema,
        size_t index_granularity) {
        if (rows.empty()) {
            throw std::invalid_argument("data part must contain rows");
        }
        if (index_granularity == 0) {
            throw std::invalid_argument("index granularity must be positive");
        }
        auto part = std::shared_ptr<DataPart>(new DataPart(
            std::move(name), min_block, max_block, level, mutation_version,
            std::move(rows), schema, index_granularity));
        part->rebuild_index(schema);
        return part;
    }

    const std::string& name() const noexcept { return name_; }
    int64_t min_block() const noexcept { return min_block_; }
    int64_t max_block() const noexcept { return max_block_; }
    uint32_t level() const noexcept { return level_; }
    int64_t mutation_version() const noexcept { return mutation_version_; }
    size_t row_count() const noexcept { return rows_.size(); }
    size_t granularity() const noexcept { return index_granularity_; }
    const std::vector<Row>& rows() const noexcept { return rows_; }
    const std::vector<KeyTuple>& index_samples() const noexcept {
        return index_samples_;
    }

    static std::string build_name(int64_t min_block,
                                  int64_t max_block,
                                  uint32_t level,
                                  int64_t mutation_version) {
        std::string name = std::to_string(min_block) + "_" +
                           std::to_string(max_block) + "_" +
                           std::to_string(static_cast<int64_t>(level));
        if (mutation_version > 0) {
            name += "_" + std::to_string(mutation_version);
        }
        return name;
    }

    // 仅扫描主键区间可能命中的 Granule；filter 在裁剪后的行上执行。
    std::vector<Row> scan(const Schema& schema,
                          const KeyRange& range,
                          const RowPredicate& filter,
                          ScanStats& stats) const {
        const size_t total = rows_.size();
        size_t start_row = 0;
        size_t end_row = total;
        size_t first_granule = 0;
        size_t end_granule = granule_count();

        if (range.lower) {
            size_t sample_pos = 0;
            while (sample_pos < index_samples_.size() &&
                   compare_bound(index_samples_[sample_pos], *range.lower) < 0) {
                ++sample_pos;
            }
            // 下界严格大于最后一个采样键时，整个部件都不可能命中。
            if (sample_pos == index_samples_.size()) {
                return {};
            }
            first_granule = sample_pos == 0 ? 0 : sample_pos - 1;
            start_row = first_granule * index_granularity_;
        }
        if (range.upper) {
            // 首个严格大于上界的采样键之前的 Granule 才可能命中；
            // 上界高于全部采样键时只保留最后一个 Granule，而非全部扫描。
            size_t sample_pos =
                index_samples_.empty() ? 0 : index_samples_.size() - 1;
            while (sample_pos > 0 &&
                   compare_bound(index_samples_[sample_pos], *range.upper) > 0) {
                --sample_pos;
            }
            end_granule = sample_pos + 1;
            end_row = std::min(total, end_granule * index_granularity_);
        }

        if (end_row <= start_row) {
            return {};
        }

        stats.parts_read += 1;
        stats.granules_scanned += end_granule - first_granule;
        stats.rows_scanned += end_row - start_row;

        std::vector<Row> result;
        for (size_t i = start_row; i < end_row; ++i) {
            const Row& row = rows_[i];
            if (!matches_range(schema.extract_key(row.fields), range)) {
                continue;
            }
            if (filter && !filter(row)) {
                continue;
            }
            result.push_back(row);
            stats.rows_returned += 1;
        }
        return result;
    }

    size_t granule_count() const noexcept {
        return (rows_.size() + index_granularity_ - 1) / index_granularity_;
    }

private:
    DataPart(std::string name,
             int64_t min_block,
             int64_t max_block,
             uint32_t level,
             int64_t mutation_version,
             std::vector<Row> rows,
             const Schema& schema,
             size_t index_granularity)
        : name_(std::move(name)),
          min_block_(min_block),
          max_block_(max_block),
          level_(level),
          mutation_version_(mutation_version),
          rows_(std::move(rows)),
          index_granularity_(index_granularity),
          key_columns_(schema.key_columns()) {}

    void rebuild_index(const Schema& schema) {
        index_samples_.clear();
        for (size_t i = 0; i < rows_.size(); i += index_granularity_) {
            index_samples_.push_back(schema.extract_key(rows_[i].fields));
        }
    }

    static bool has_prefix(const KeyTuple& full, const KeyTuple& prefix) {
        if (full.size() < prefix.size()) {
            return false;
        }
        for (size_t i = 0; i < prefix.size(); ++i) {
            if (Value::compare(full[i], prefix[i]) != 0) {
                return false;
            }
        }
        return true;
    }

    // 前缀感知的键/边界比较：前缀匹配视为相等（落在边界内）。
    static int compare_bound(const KeyTuple& key, const KeyBound& bound) {
        const int cmp = compare_key_tuple(key, bound.value);
        if (cmp == 0) {
            return 0;
        }
        if (bound.prefix && has_prefix(key, bound.value)) {
            return 0;
        }
        return cmp;
    }

    static bool matches_range(const KeyTuple& key, const KeyRange& range) {
        if (range.lower) {
            const int cmp = compare_bound(key, *range.lower);
            if (cmp < 0 || (cmp == 0 && !range.lower->inclusive)) {
                return false;
            }
        }
        if (range.upper) {
            const int cmp = compare_bound(key, *range.upper);
            if (cmp > 0 || (cmp == 0 && !range.upper->inclusive)) {
                return false;
            }
        }
        return true;
    }

    std::string name_;
    int64_t min_block_;
    int64_t max_block_;
    uint32_t level_;
    int64_t mutation_version_;
    std::vector<Row> rows_;
    size_t index_granularity_;
    std::vector<size_t> key_columns_;
    std::vector<KeyTuple> index_samples_;
};

}  // namespace mergetree
