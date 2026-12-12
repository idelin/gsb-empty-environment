#include "modular.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <limits>
#include <queue>
#include <stdexcept>

namespace symra::detail {

namespace {

using Wide = unsigned __int128;

bool find_entry(const ModRow& row, uint32_t col, Mod& value) {
    auto it = std::lower_bound(
        row.begin(), row.end(), col,
        [](const ModEntry& entry, uint32_t key) { return entry.col < key; });
    if (it == row.end() || it->col != col) {
        return false;
    }
    value = it->value;
    return true;
}

class Eliminator {
public:
    Eliminator(const ModSystem& system, const PivotPlan* fixed_plan)
        : system_(system),
          fixed_plan_(fixed_plan),
          rows_(system.matrix),
          rhs_(system.rhs),
          p_(system.prime) {
        if (system.rows == 0) {
            words_ = 0;
        } else {
            words_ = (static_cast<std::size_t>(system.rows) + 63) / 64;
        }
        const std::size_t bit_words =
            static_cast<std::size_t>(system.cols) * words_;
        bits_.assign(bit_words, 0);
        column_counts_.assign(system.cols, 0);
        active_rows_.assign(system.rows, 1);
        active_columns_.assign(system.cols, 1);
        pivot_flags_.assign(system.cols, 0);
        pivot_row_of_.assign(system.rows, kNoPivot);
        for (uint32_t row = 0; row < system.rows; ++row) {
            for (const ModEntry& entry : rows_[row]) {
                set_bit(entry.col, row);
                ++column_counts_[entry.col];
            }
        }
    }

    ModularStatus run(ModSolution& result, std::string* error) {
        std::size_t fixed_index = 0;
        std::vector<uint32_t> affected;
        while (true) {
            uint32_t column = kNoColumn;
            uint32_t row = kNoRow;
            if (fixed_plan_ != nullptr) {
                if (fixed_index < fixed_plan_->steps.size()) {
                    column = fixed_plan_->steps[fixed_index].col;
                } else {
                    column = best_column();
                    if (column != kNoColumn) {
                        set_error(error,
                                  "modular pivot plan ended before elimination");
                        return ModularStatus::PlanMismatch;
                    }
                    break;
                }
            } else {
                if (!choose_pivot(column, row)) {
                    break;
                }
            }
            if (column >= system_.cols || !active_columns_[column]) {
                set_error(error, "modular pivot plan references inactive column");
                return ModularStatus::PlanMismatch;
            }

            if (fixed_plan_ != nullptr) {
                row = fixed_plan_->steps[fixed_index].row;
                if (row >= system_.rows || !active_rows_[row]) {
                    set_error(error, "modular pivot plan references inactive row");
                    return ModularStatus::PlanMismatch;
                }
            }

            Mod pivot = 0;
            if (!find_entry(rows_[row], column, pivot) || pivot == 0) {
                set_error(error,
                          "modular pivot vanished (prime divides a minor)");
                return ModularStatus::BadPrime;
            }
            if (column_counts_[column] == 0) {
                set_error(error, "modular pivot column has no active rows");
                return ModularStatus::BadPrime;
            }

            const Mod inverse = mod_inverse(pivot, p_);
            if (inverse == 0) {
                set_error(error, "modular pivot is not invertible");
                return ModularStatus::BadPrime;
            }
            for (ModEntry& entry : rows_[row]) {
                entry.value = mod_mul(entry.value, inverse, p_);
            }
            rhs_[row] = mod_mul(rhs_[row], inverse, p_);

            affected.clear();
            collect_rows(column, row, affected);
            for (uint32_t other : affected) {
                Mod factor = 0;
                if (!find_entry(rows_[other], column, factor) || factor == 0) {
                    set_error(error, "inconsistent modular column bookkeeping");
                    return ModularStatus::InvalidInput;
                }
                update_row(other, row, factor);
                rhs_[other] =
                    mod_sub(rhs_[other], mod_mul(factor, rhs_[row], p_), p_);
            }

            // The pivot column is no longer active.  Clear its membership
            // bits after the elimination pass.
            active_columns_[column] = 0;
            column_counts_[column] = 0;
            for (std::size_t word = 0; word < words_; ++word) {
                bits_[static_cast<std::size_t>(column) * words_ + word] = 0;
            }

            active_rows_[row] = 0;
            for (const ModEntry& entry : rows_[row]) {
                if (entry.col != column && active_columns_[entry.col] &&
                    column_counts_[entry.col] > 0) {
                    --column_counts_[entry.col];
                }
            }
            pivot_flags_[column] = 1;
            pivot_row_of_[row] = static_cast<uint32_t>(pivot_columns_.size());
            pivot_columns_.push_back(column);
            pivot_rows_.push_back(row);
            ++fixed_index;
        }

        if (fixed_plan_ != nullptr && fixed_index < fixed_plan_->steps.size()) {
            set_error(error, "modular pivot vanished before plan completion");
            return ModularStatus::BadPrime;
        }
        return finish(system_, result, error);
    }

private:
    static constexpr uint32_t kNoColumn = std::numeric_limits<uint32_t>::max();
    static constexpr uint32_t kNoRow = std::numeric_limits<uint32_t>::max();
    static constexpr uint32_t kNoPivot = std::numeric_limits<uint32_t>::max();

    void set_error(std::string* error, const char* message) const {
        if (error != nullptr) {
            *error = message;
        }
    }

    void set_bit(uint32_t col, uint32_t row) {
        const std::size_t word = static_cast<std::size_t>(col) * words_ +
                                 (row / 64);
        bits_[word] |= (uint64_t{1} << (row % 64));
    }

    void clear_bit(uint32_t col, uint32_t row) {
        const std::size_t word = static_cast<std::size_t>(col) * words_ +
                                 (row / 64);
        bits_[word] &= ~(uint64_t{1} << (row % 64));
    }

    bool test_bit(uint32_t col, uint32_t row) const {
        const std::size_t word = static_cast<std::size_t>(col) * words_ +
                                 (row / 64);
        return (bits_[word] & (uint64_t{1} << (row % 64))) != 0;
    }

    uint32_t best_column() const {
        uint32_t best = kNoColumn;
        uint32_t best_count = std::numeric_limits<uint32_t>::max();
        for (uint32_t col = 0; col < system_.cols; ++col) {
            if (!active_columns_[col]) {
                continue;
            }
            const uint32_t count = column_counts_[col];
            if (count == 0) {
                continue;
            }
            if (count < best_count) {
                best_count = count;
                best = col;
                if (count == 1) {
                    break;
                }
            }
        }
        return best;
    }

    uint32_t choose_pivot_row(uint32_t column) const {
        uint32_t best = kNoRow;
        std::size_t best_nnz = std::numeric_limits<std::size_t>::max();
        for (std::size_t word = 0; word < words_; ++word) {
            uint64_t block =
                bits_[static_cast<std::size_t>(column) * words_ + word];
            while (block != 0) {
                const unsigned bit = static_cast<unsigned>(
                    __builtin_ctzll(block));
                block &= block - 1;
                const uint32_t row =
                    static_cast<uint32_t>(word * 64 + bit);
                if (row >= system_.rows || !active_rows_[row]) {
                    continue;
                }
                if (rows_[row].size() < best_nnz) {
                    best_nnz = rows_[row].size();
                    best = row;
                }
            }
        }
        return best;
    }

    bool choose_pivot(uint32_t& column, uint32_t& row) const {
        // Markowitz: minimise (row nonzeros - 1) * (column nonzeros - 1).
        // The minimum-column-count set is normally tiny, but a shortlist also
        // catches the case where a slightly heavier column has a much sparser
        // pivot row.  This substantially reduces fill-in on irregular sparse
        // topologies.
        constexpr std::size_t kShortlist = 8;
        std::priority_queue<std::pair<uint32_t, uint32_t>> heap;
        for (uint32_t col = 0; col < system_.cols; ++col) {
            if (!active_columns_[col] || column_counts_[col] == 0) {
                continue;
            }
            const uint32_t count = column_counts_[col];
            const std::pair<uint32_t, uint32_t> item{count, col};
            if (heap.size() < kShortlist) {
                heap.push(item);
            } else if (item < heap.top()) {
                heap.pop();
                heap.push(item);
            }
        }
        if (heap.empty()) {
            return false;
        }
        std::vector<std::pair<uint32_t, uint32_t>> shortlist;
        shortlist.reserve(heap.size());
        while (!heap.empty()) {
            shortlist.push_back(heap.top());
            heap.pop();
        }
        std::sort(shortlist.begin(), shortlist.end());
        uint64_t best_cost = std::numeric_limits<uint64_t>::max();
        uint32_t best_column = kNoColumn;
        uint32_t best_row = kNoRow;
        for (const auto& candidate : shortlist) {
            const uint32_t candidate_column = candidate.second;
            const uint32_t candidate_row =
                choose_pivot_row(candidate_column);
            if (candidate_row == kNoRow) {
                continue;
            }
            const uint64_t row_nnz = rows_[candidate_row].size();
            const uint64_t column_nnz = candidate.first;
            const uint64_t cost = (row_nnz - 1) * (column_nnz - 1);
            if (cost < best_cost ||
                (cost == best_cost &&
                 std::make_pair(candidate.first, candidate_column) <
                     std::make_pair(
                         best_column == kNoColumn ? std::numeric_limits<uint32_t>::max()
                                              : column_counts_[best_column],
                         best_column))) {
                best_cost = cost;
                best_column = candidate_column;
                best_row = candidate_row;
            }
        }
        if (best_column == kNoColumn) {
            return false;
        }
        column = best_column;
        row = best_row;
        return true;
    }

    void collect_rows(uint32_t column, uint32_t pivot_row,
                      std::vector<uint32_t>& out) const {
        for (std::size_t word = 0; word < words_; ++word) {
            uint64_t block =
                bits_[static_cast<std::size_t>(column) * words_ + word];
            while (block != 0) {
                const unsigned bit = static_cast<unsigned>(
                    __builtin_ctzll(block));
                block &= block - 1;
                const uint32_t row =
                    static_cast<uint32_t>(word * 64 + bit);
                if (row != pivot_row && active_rows_[row]) {
                    out.push_back(row);
                }
            }
        }
    }

    void update_row(uint32_t target_index, uint32_t pivot_index,
                    Mod factor) {
        ModRow& target = rows_[target_index];
        const ModRow& pivot = rows_[pivot_index];
        const bool active = active_rows_[target_index] != 0;
        scratch_.clear();
        scratch_.reserve(target.size() + pivot.size());
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < target.size() || j < pivot.size()) {
            if (j == pivot.size() ||
                (i < target.size() && target[i].col < pivot[j].col)) {
                scratch_.push_back(target[i]);
                ++i;
                continue;
            }
            if (i == target.size() || pivot[j].col < target[i].col) {
                const Mod value = mod_neg(mod_mul(factor, pivot[j].value, p_), p_);
                if (value != 0) {
                    const uint32_t col = pivot[j].col;
                    scratch_.push_back(ModEntry{col, value});
                    set_bit(col, target_index);
                    if (active) {
                        ++column_counts_[col];
                    }
                }
                ++j;
                continue;
            }
            const ModEntry& left = target[i];
            const Mod value =
                mod_sub(left.value, mod_mul(factor, pivot[j].value, p_), p_);
            if (value == 0) {
                clear_bit(left.col, target_index);
                if (active && column_counts_[left.col] > 0) {
                    --column_counts_[left.col];
                }
            } else {
                scratch_.push_back(ModEntry{left.col, value});
            }
            ++i;
            ++j;
        }
        target.swap(scratch_);
    }

    ModularStatus finish(const ModSystem& system, ModSolution& result,
                         std::string* error) {
        (void)error;
        bool consistent = true;
        for (uint32_t row = 0; row < system.rows; ++row) {
            if (pivot_row_of_[row] != kNoPivot) {
                continue;
            }
            if (!rows_[row].empty() || rhs_[row] != 0) {
                consistent = false;
                break;
            }
        }

        result.consistent = consistent;
        result.rank = static_cast<uint32_t>(pivot_columns_.size());
        result.pivot_columns = pivot_columns_;
        result.free_columns.clear();
        for (uint32_t col = 0; col < system.cols; ++col) {
            if (!pivot_flags_[col]) {
                result.free_columns.push_back(col);
            }
        }
        result.particular.assign(system.cols, 0);
        // Back substitution on the row-echelon form.  Rows are ordered by
        // pivot step; a pivot row may contain later pivot columns but never an
        // earlier pivot column.
        for (std::size_t t = pivot_columns_.size(); t-- > 0;) {
            const uint32_t pivot_col = pivot_columns_[t];
            const uint32_t row = pivot_rows_[t];
            Mod value = rhs_[row];
            for (const ModEntry& entry : rows_[row]) {
                if (entry.col == pivot_col) {
                    continue;
                }
                if (result.particular[entry.col] != 0) {
                    value = mod_sub(
                        value,
                        mod_mul(entry.value, result.particular[entry.col], p_),
                        p_);
                }
            }
            result.particular[pivot_col] = value;
        }

        result.kernel_basis.assign(result.free_columns.size(), ModVector{});
        if (!result.free_columns.empty()) {
            std::vector<Mod> vector(system.cols, 0);
            for (std::size_t basis_index = 0;
                 basis_index < result.free_columns.size(); ++basis_index) {
                std::fill(vector.begin(), vector.end(), 0);
                vector[result.free_columns[basis_index]] = 1;
                for (std::size_t t = pivot_columns_.size(); t-- > 0;) {
                    const uint32_t pivot_col = pivot_columns_[t];
                    const uint32_t row = pivot_rows_[t];
                    Mod value = 0;
                    for (const ModEntry& entry : rows_[row]) {
                        if (entry.col == pivot_col) {
                            continue;
                        }
                        if (vector[entry.col] != 0) {
                            value = mod_add(
                                value,
                                mod_mul(entry.value, vector[entry.col], p_),
                                p_);
                        }
                    }
                    vector[pivot_col] = mod_neg(value, p_);
                }
                ModVector& basis = result.kernel_basis[basis_index];
                for (uint32_t col = 0; col < system.cols; ++col) {
                    if (vector[col] != 0) {
                        basis.push_back(ModEntry{col, vector[col]});
                    }
                }
            }
        }

        result.plan.prime = p_;
        result.plan.steps.clear();
        result.plan.steps.reserve(pivot_columns_.size());
        for (std::size_t t = 0; t < pivot_columns_.size(); ++t) {
            result.plan.steps.push_back(
                PivotStep{pivot_columns_[t], pivot_rows_[t]});
        }
        result.plan.pivot_columns = result.pivot_columns;
        result.plan.free_columns = result.free_columns;
        return ModularStatus::Ok;
    }

    const ModSystem& system_;
    const PivotPlan* fixed_plan_ = nullptr;
    std::vector<ModRow> rows_;
    std::vector<Mod> rhs_;
    Mod p_ = 0;
    std::size_t words_ = 0;
    std::vector<uint64_t> bits_;
    std::vector<uint32_t> column_counts_;
    std::vector<uint8_t> active_rows_;
    std::vector<uint8_t> active_columns_;
    std::vector<uint8_t> pivot_flags_;
    std::vector<uint32_t> pivot_row_of_;
    std::vector<uint32_t> pivot_columns_;
    std::vector<uint32_t> pivot_rows_;
    std::vector<ModEntry> scratch_;
};

} // namespace

uint64_t mod_add(uint64_t a, uint64_t b, uint64_t p) {
    const uint64_t sum = a + b;
    return sum >= p ? sum - p : sum;
}

uint64_t mod_sub(uint64_t a, uint64_t b, uint64_t p) {
    return a >= b ? a - b : a + p - b;
}

uint64_t mod_mul(uint64_t a, uint64_t b, uint64_t p) {
    return static_cast<uint64_t>((static_cast<Wide>(a) * b) % p);
}

uint64_t mod_neg(uint64_t a, uint64_t p) {
    return a == 0 ? 0 : p - a;
}

uint64_t mod_pow(uint64_t base, uint64_t exponent, uint64_t p) {
    uint64_t result = 1;
    base %= p;
    while (exponent != 0) {
        if ((exponent & 1) != 0) {
            result = mod_mul(result, base, p);
        }
        exponent >>= 1;
        if (exponent != 0) {
            base = mod_mul(base, base, p);
        }
    }
    return result;
}

uint64_t mod_inverse(uint64_t a, uint64_t p) {
    if (a == 0) {
        return 0;
    }
    return mod_pow(a, p - 2, p);
}

bool is_prime_u64(uint64_t value) {
    if (value < 2) {
        return false;
    }
    static constexpr uint64_t small_primes[] = {
        2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
    for (uint64_t prime : small_primes) {
        if (value == prime) {
            return true;
        }
        if (value % prime == 0) {
            return false;
        }
    }
    uint64_t d = value - 1;
    unsigned s = 0;
    while ((d & 1) == 0) {
        d >>= 1;
        ++s;
    }
    for (uint64_t base : small_primes) {
        uint64_t x = mod_pow(base % value, d, value);
        if (x == 1 || x == value - 1) {
            continue;
        }
        bool witness = true;
        for (unsigned r = 1; r < s; ++r) {
            x = mod_mul(x, x, value);
            if (x == value - 1) {
                witness = false;
                break;
            }
            if (x == 1) {
                return false;
            }
        }
        if (witness) {
            return false;
        }
    }
    return true;
}

uint64_t previous_prime(uint64_t start) {
    if (start <= 2) {
        return 2;
    }
    if ((start & 1) == 0) {
        --start;
    }
    while (start >= 3 && !is_prime_u64(start)) {
        start -= 2;
    }
    return start;
}

ModularStatus solve_modular(const ModSystem& system, const PivotPlan* fixed_plan,
                            ModSolution& result, std::string* error) {
    if (system.prime < 3 || system.prime >= (uint64_t{1} << 61)) {
        if (error != nullptr) {
            *error = "invalid modular prime";
        }
        return ModularStatus::InvalidInput;
    }
    if (system.matrix.size() != system.rows ||
        system.rhs.size() != system.rows) {
        if (error != nullptr) {
            *error = "invalid modular system dimensions";
        }
        return ModularStatus::InvalidInput;
    }
    for (const ModRow& row : system.matrix) {
        for (const ModEntry& entry : row) {
            if (entry.col >= system.cols || entry.value == 0) {
                if (error != nullptr) {
                    *error = "invalid modular matrix entry";
                }
                return ModularStatus::InvalidInput;
            }
        }
    }
    Eliminator eliminator(system, fixed_plan);
    return eliminator.run(result, error);
}

} // namespace symra::detail
