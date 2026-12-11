#include "sparse_presolve/presolve.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace sparse_presolve {
namespace {

inline bool finite_bound(double v)
{
    return std::isfinite(v);
}

inline double safe_abs(double v)
{
    return std::fabs(v);
}

// A small double-double accumulator.  Products and sums are formed with an
// error term, so cancellation in rows whose coefficients differ by many
// orders of magnitude does not feed directly into reduction decisions.
struct Wide {
    double hi = 0.0;
    double lo = 0.0;

    Wide() = default;
    explicit Wide(double v) : hi(v), lo(0.0) {}
    Wide(double h, double l) : hi(h), lo(l) {}
};

inline Wide quick_two_sum(double a, double b)
{
    const double s = a + b;
    const double e = b - (s - a);
    return Wide(s, e);
}

inline Wide wide_add(Wide a, Wide b)
{
    if (!std::isfinite(a.hi) || !std::isfinite(b.hi)) {
        return Wide(a.hi + b.hi);
    }
    const double s = a.hi + b.hi;
    const double v = s - a.hi;
    const double e = (a.hi - (s - v)) + (b.hi - v) + a.lo + b.lo;
    return quick_two_sum(s, e);
}

inline Wide wide_neg(Wide a)
{
    return Wide(-a.hi, -a.lo);
}

inline Wide wide_sub(Wide a, Wide b)
{
    return wide_add(a, wide_neg(b));
}

inline Wide wide_mul(double a, double b)
{
    if (!std::isfinite(a) || !std::isfinite(b)) {
        return Wide(a * b);
    }
    const double p = a * b;
    return Wide(p, std::fma(a, b, -p));
}

inline Wide wide_div(Wide a, double b)
{
    if (!std::isfinite(a.hi) || !std::isfinite(b) || b == 0.0) {
        return Wide(a.hi / b);
    }
    const double q1 = a.hi / b;
    Wide r = wide_sub(a, wide_mul(q1, b));
    const double q2 = r.hi / b;
    return quick_two_sum(q1, q2);
}

inline double wide_to_double(Wide a)
{
    return a.hi + a.lo;
}

inline double status_margin(double tolerance, double scale)
{
    constexpr double kRoundoff = 64.0 * std::numeric_limits<double>::epsilon();
    return tolerance + kRoundoff * std::max(1.0, std::fabs(scale));
}

template <class T>
void append_unique(std::vector<T>& out, T value)
{
    if (out.empty() || out.back() != value) {
        out.push_back(value);
    }
}

struct RowActivity {
    Wide min_sum;
    Wide max_sum;
    std::uint32_t min_inf = 0;
    std::uint32_t max_inf = 0;
    std::uint32_t entries = 0;
};

struct Csc {
    std::vector<Offset> col_ptr;
    std::vector<Index> row_ind;
    std::vector<Offset> position;
};

Csc build_csc(const Matrix& A)
{
    Csc csc;
    csc.col_ptr.assign(static_cast<std::size_t>(A.cols) + 1, 0);
    csc.row_ind.resize(A.col_ind.size());
    csc.position.resize(A.col_ind.size());

    for (Offset p = 0; p < A.col_ind.size(); ++p) {
        ++csc.col_ptr[static_cast<std::size_t>(A.col_ind[p]) + 1];
    }
    for (Index j = 0; j < A.cols; ++j) {
        csc.col_ptr[static_cast<std::size_t>(j) + 1] +=
            csc.col_ptr[static_cast<std::size_t>(j)];
    }
    std::vector<Offset> next(csc.col_ptr.begin(), csc.col_ptr.end() - 1);
    for (Index i = 0; i < A.rows; ++i) {
        for (Offset p = A.row_ptr[i]; p < A.row_ptr[static_cast<std::size_t>(i) + 1];
             ++p) {
            const Index j = A.col_ind[static_cast<std::size_t>(p)];
            const Offset q = next[j]++;
            csc.row_ind[static_cast<std::size_t>(q)] = i;
            csc.position[static_cast<std::size_t>(q)] = p;
        }
    }
    return csc;
}

struct Op {
    enum class Kind : std::uint8_t { Fixed, EmptyColumn, FreeColumn };
    Index col = 0;
    double value = 0.0;
    double rhs = 0.0;
    double pivot = 1.0;
    std::vector<std::pair<Index, double>> terms;
    Kind kind = Kind::Fixed;
};

}  // namespace

struct PostsolvePlan {
    Model original;
    std::vector<Op> ops;
};

Matrix::Matrix(Index rows_, Index cols_, std::vector<Offset> row_ptr_,
               std::vector<Index> col_ind_, std::vector<double> value_)
    : rows(rows_),
      cols(cols_),
      row_ptr(std::move(row_ptr_)),
      col_ind(std::move(col_ind_)),
      value(std::move(value_))
{
}

bool Matrix::structurally_valid(std::string* why) const
{
    auto fail = [&](const char* text) {
        if (why != nullptr) {
            *why = text;
        }
        return false;
    };
    if (row_ptr.size() != static_cast<std::size_t>(rows) + 1) {
        return fail("row_ptr length is not rows + 1");
    }
    if (row_ptr.front() != 0) {
        return fail("row_ptr[0] must be zero");
    }
    if (row_ptr.back() != col_ind.size() || value.size() != col_ind.size()) {
        return fail("matrix value/index lengths disagree with row_ptr");
    }
    for (Index i = 0; i < rows; ++i) {
        if (row_ptr[static_cast<std::size_t>(i)] >
            row_ptr[static_cast<std::size_t>(i) + 1]) {
            return fail("row_ptr must be nondecreasing");
        }
        Index previous = 0;
        bool have_previous = false;
        for (Offset p = row_ptr[i]; p < row_ptr[static_cast<std::size_t>(i) + 1];
             ++p) {
            const Index j = col_ind[static_cast<std::size_t>(p)];
            if (j >= cols) {
                return fail("column index out of range");
            }
            if (have_previous && j <= previous) {
                return fail("row entries must be sorted and unique");
            }
            if (!std::isfinite(value[static_cast<std::size_t>(p)])) {
                return fail("matrix coefficient is not finite");
            }
            previous = j;
            have_previous = true;
        }
    }
    return true;
}

Matrix Matrix::from_triplets(Index rows_, Index cols_,
                             const std::vector<Index>& row_ind,
                             const std::vector<Index>& col_ind,
                             const std::vector<double>& value)
{
    if (row_ind.size() != col_ind.size() || row_ind.size() != value.size()) {
        throw std::invalid_argument("triplet arrays have different lengths");
    }
    for (std::size_t k = 0; k < row_ind.size(); ++k) {
        if (row_ind[k] >= rows_ || col_ind[k] >= cols_) {
            throw std::invalid_argument("triplet index out of range");
        }
        if (!std::isfinite(value[k])) {
            throw std::invalid_argument("matrix coefficient is not finite");
        }
    }
    std::vector<std::size_t> order(row_ind.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (row_ind[a] != row_ind[b]) {
            return row_ind[a] < row_ind[b];
        }
        return col_ind[a] < col_ind[b];
    });

    Matrix A;
    A.rows = rows_;
    A.cols = cols_;
    A.row_ptr.assign(static_cast<std::size_t>(rows_) + 1, 0);
    A.col_ind.reserve(order.size());
    A.value.reserve(order.size());

    std::size_t cursor = 0;
    for (Index i = 0; i < rows_; ++i) {
        A.row_ptr[i] = static_cast<Offset>(A.col_ind.size());
        while (cursor < order.size() && row_ind[order[cursor]] == i) {
            const Index j = col_ind[order[cursor]];
            Wide sum(0.0);
            while (cursor < order.size() && row_ind[order[cursor]] == i &&
                   col_ind[order[cursor]] == j) {
                const std::size_t k = order[cursor];
                sum = wide_add(sum, Wide(value[k]));
                ++cursor;
            }
            const double combined = wide_to_double(sum);
            if (combined != 0.0) {
                A.col_ind.push_back(j);
                A.value.push_back(combined);
            }
        }
    }
    A.row_ptr[static_cast<std::size_t>(rows_)] =
        static_cast<Offset>(A.col_ind.size());
    return A;
}

Matrix Matrix::normalized(std::string* why) const
{
    if (why != nullptr) {
        why->clear();
    }
    if (rows > 0 && !row_ptr.empty() && row_ptr.front() != 0) {
        if (why != nullptr) {
            *why = "row_ptr[0] must be zero";
        }
        return {};
    }
    if (structurally_valid(why)) {
        bool has_zero = false;
        for (double v : value) {
            if (v == 0.0) {
                has_zero = true;
                break;
            }
        }
        if (!has_zero) {
            return *this;
        }
    }

    if (row_ptr.size() != static_cast<std::size_t>(rows) + 1 ||
        value.size() != col_ind.size() || row_ptr.back() != col_ind.size()) {
        return {};
    }
    std::vector<Index> rr;
    std::vector<Index> cc;
    std::vector<double> vv;
    rr.reserve(col_ind.size());
    cc.reserve(col_ind.size());
    vv.reserve(value.size());
    for (Index i = 0; i < rows; ++i) {
        const Offset begin = row_ptr[i];
        const Offset end = row_ptr[static_cast<std::size_t>(i) + 1];
        if (begin > end) {
            if (why != nullptr) {
                *why = "row_ptr must be nondecreasing";
            }
            return {};
        }
        for (Offset p = begin; p < end; ++p) {
            if (col_ind[static_cast<std::size_t>(p)] >= cols ||
                !std::isfinite(value[static_cast<std::size_t>(p)])) {
                if (why != nullptr) {
                    *why = "invalid column index or coefficient";
                }
                return {};
            }
            rr.push_back(i);
            cc.push_back(col_ind[static_cast<std::size_t>(p)]);
            vv.push_back(value[static_cast<std::size_t>(p)]);
        }
    }
    return from_triplets(rows, cols, rr, cc, vv);
}

Model Model::from_rows(Index rows_, Index cols_,
                       const std::vector<Index>& row_ind,
                       const std::vector<Index>& col_ind,
                       const std::vector<double>& value,
                       const std::vector<RowSense>& sense,
                       const std::vector<double>& rhs,
                       const std::vector<double>& col_lower_,
                       const std::vector<double>& col_upper_,
                       const std::vector<double>& objective_,
                       bool minimize_)
{
    if (sense.size() != rows_ || rhs.size() != rows_) {
        throw std::invalid_argument("row sense/rhs size does not match rows");
    }
    if (col_lower_.size() != cols_ || col_upper_.size() != cols_ ||
        objective_.size() != cols_) {
        throw std::invalid_argument("column array size does not match cols");
    }
    Model model;
    model.A = Matrix::from_triplets(rows_, cols_, row_ind, col_ind, value);
    model.row_lower.resize(rows_);
    model.row_upper.resize(rows_);
    for (Index i = 0; i < rows_; ++i) {
        switch (sense[i]) {
        case RowSense::LessEqual:
            model.row_lower[i] = -kInf;
            model.row_upper[i] = rhs[i];
            break;
        case RowSense::GreaterEqual:
            model.row_lower[i] = rhs[i];
            model.row_upper[i] = kInf;
            break;
        case RowSense::Equal:
            model.row_lower[i] = rhs[i];
            model.row_upper[i] = rhs[i];
            break;
        }
    }
    model.col_lower = col_lower_;
    model.col_upper = col_upper_;
    model.objective = objective_;
    model.minimize = minimize_;
    return model;
}

const char* to_string(Status status) noexcept
{
    switch (status) {
    case Status::Reduced:
        return "reduced";
    case Status::Optimal:
        return "optimal";
    case Status::Infeasible:
        return "infeasible";
    case Status::Unbounded:
        return "unbounded";
    case Status::InvalidInput:
        return "invalid_input";
    }
    return "unknown";
}

namespace {

class Engine {
public:
    Engine(const Model& input, Options options)
        : input_(input), options_(options)
    {
    }

    Result run()
    {
        Result result;
        result.stats.input_rows = input_.A.rows;
        result.stats.input_cols = input_.A.cols;
        result.stats.input_nnz = input_.A.nnz();

        std::string why;
        if (!validate(why)) {
            result.status = Status::InvalidInput;
            result.message = std::move(why);
            return result;
        }

        for (Index j = 0; j < input_.A.cols; ++j) {
            const double lo = input_.col_lower[j];
            const double hi = input_.col_upper[j];
            if (lo > hi || lo == kInf || hi == -kInf) {
                result.status = Status::Infeasible;
                result.witness_col = j;
                result.message = "column bounds are empty";
                return result;
            }
        }
        for (Index i = 0; i < input_.A.rows; ++i) {
            const double lo = input_.row_lower[i];
            const double hi = input_.row_upper[i];
            if (lo > hi || lo == kInf || hi == -kInf) {
                result.status = Status::Infeasible;
                result.witness_row = i;
                result.message = "row bounds are empty";
                return result;
            }
        }

        original_ = input_;
        original_.A = input_.A.normalized(&why);
        if (!why.empty()) {
            result.status = Status::InvalidInput;
            result.message = std::move(why);
            return result;
        }

        m_ = original_.A.rows;
        n_ = original_.A.cols;
        row_ptr_ = original_.A.row_ptr;
        col_ind_ = original_.A.col_ind;
        value_ = original_.A.value;
        csc_ = build_csc(original_.A);

        row_lower_.resize(m_);
        row_upper_.resize(m_);
        col_lower_ = original_.col_lower;
        col_upper_ = original_.col_upper;
        objective_ = original_.objective;
        objective_offset_ = Wide(original_.objective_offset);

        row_active_.assign(m_, 1);
        col_active_.assign(n_, 1);
        row_queued_.assign(m_, 0);
        col_queued_.assign(n_, 0);
        row_nnz_.assign(m_, 0);
        col_nnz_.assign(n_, 0);
        unbounded_retained_.assign(n_, 0);

        for (Index i = 0; i < m_; ++i) {
            row_nnz_[i] = static_cast<std::uint32_t>(
                row_ptr_[static_cast<std::size_t>(i) + 1] - row_ptr_[i]);
        }
        for (Index j = 0; j < n_; ++j) {
            col_nnz_[j] = static_cast<std::uint32_t>(
                csc_.col_ptr[static_cast<std::size_t>(j) + 1] -
                csc_.col_ptr[j]);
        }

        if (!scale_rows(result)) {
            return result;
        }

        for (Index i = 0; i < m_; ++i) {
            row_lower_[i] = scaled_row_lower_[i];
            row_upper_[i] = scaled_row_upper_[i];
        }

        row_queue_.reserve(static_cast<std::size_t>(m_) + 16);
        col_queue_.reserve(static_cast<std::size_t>(n_) + 16);
        for (Index i = 0; i < m_; ++i) {
            enqueue_row(i);
        }
        for (Index j = 0; j < n_; ++j) {
            if (options_.remove_fixed_columns && col_lower_[j] == col_upper_[j]) {
                enqueue_col(j);
            } else if (options_.remove_empty_columns && col_nnz_[j] == 0) {
                enqueue_col(j);
            }
        }

        const std::uint64_t event_budget =
            std::max<std::uint64_t>(
                4096, static_cast<std::uint64_t>(options_.max_passes) *
                          (static_cast<std::uint64_t>(m_) + n_ + 8) * 8);
        std::uint64_t events = 0;
        bool budget_hit = false;

        while (col_head_ < col_queue_.size() || row_head_ < row_queue_.size()) {
            if (++events > event_budget) {
                budget_hit = true;
                break;
            }
            if (col_head_ < col_queue_.size()) {
                const Index j = col_queue_[col_head_++];
                col_queued_[j] = 0;
                process_column(j, result);
            } else {
                const Index i = row_queue_[row_head_++];
                row_queued_[i] = 0;
                process_row(i, result);
            }
            if (result.status == Status::Infeasible) {
                finish_infeasible(result);
                return result;
            }
            compact_queues();
        }
        if (budget_hit) {
            result.message = "reduction event budget reached; remaining model kept";
        }
        if (detect_parallel_infeasibility(result)) {
            finish_infeasible(result);
            return result;
        }
        if (options_.detect_coupled_equalities &&
            detect_equality_infeasibility(result)) {
            finish_infeasible(result);
            return result;
        }

        finish(result);
        return result;
    }

private:
    bool validate(std::string& why) const
    {
        if (input_.A.rows > std::numeric_limits<Index>::max() ||
            input_.A.cols > std::numeric_limits<Index>::max()) {
            why = "model dimensions exceed 32-bit sparse index range";
            return false;
        }
        if (input_.row_lower.size() != input_.A.rows ||
            input_.row_upper.size() != input_.A.rows ||
            input_.col_lower.size() != input_.A.cols ||
            input_.col_upper.size() != input_.A.cols ||
            input_.objective.size() != input_.A.cols) {
            why = "model array sizes do not match matrix dimensions";
            return false;
        }
        if (!std::isfinite(input_.objective_offset)) {
            why = "objective offset is not finite";
            return false;
        }
        for (Index j = 0; j < input_.A.cols; ++j) {
            if (std::isnan(input_.objective[j]) ||
                std::isnan(input_.col_lower[j]) ||
                std::isnan(input_.col_upper[j])) {
                why = "NaN in objective or column bounds";
                return false;
            }
            if (!std::isfinite(input_.objective[j])) {
                why = "objective coefficient is not finite";
                return false;
            }
        }
        for (Index i = 0; i < input_.A.rows; ++i) {
            if (std::isnan(input_.row_lower[i]) ||
                std::isnan(input_.row_upper[i])) {
                why = "NaN in row bounds";
                return false;
            }
        }
        return true;
    }

    bool scale_rows(Result&)
    {
        scaled_row_lower_.resize(m_);
        scaled_row_upper_.resize(m_);
        for (Index i = 0; i < m_; ++i) {
            scaled_row_lower_[i] = Wide(original_.row_lower[i]);
            scaled_row_upper_[i] = Wide(original_.row_upper[i]);
        }
        if (!options_.row_scaling) {
            return true;
        }

        for (Index i = 0; i < m_; ++i) {
            const Offset begin = row_ptr_[i];
            const Offset end = row_ptr_[static_cast<std::size_t>(i) + 1];
            if (begin == end) {
                continue;
            }
            double max_abs = 0.0;
            for (Offset p = begin; p < end; ++p) {
                max_abs = std::max(max_abs, safe_abs(value_[static_cast<std::size_t>(p)]));
            }
            if (max_abs == 0.0) {
                continue;
            }
            int exponent = 0;
            std::frexp(max_abs, &exponent);
            bool can_scale = exponent > -900 && exponent < 900;
            if (can_scale) {
                const double lo = original_.row_lower[i];
                const double hi = original_.row_upper[i];
                if (finite_bound(lo) && !std::isfinite(std::ldexp(lo, -exponent))) {
                    can_scale = false;
                }
                if (finite_bound(hi) && !std::isfinite(std::ldexp(hi, -exponent))) {
                    can_scale = false;
                }
            }
            if (!can_scale) {
                continue;
            }
            if (finite_bound(original_.row_lower[i])) {
                scaled_row_lower_[i] =
                    Wide(std::ldexp(original_.row_lower[i], -exponent));
            }
            if (finite_bound(original_.row_upper[i])) {
                scaled_row_upper_[i] =
                    Wide(std::ldexp(original_.row_upper[i], -exponent));
            }
            for (Offset p = begin; p < end; ++p) {
                value_[static_cast<std::size_t>(p)] =
                    std::ldexp(value_[static_cast<std::size_t>(p)], -exponent);
            }
        }
        return true;
    }

    inline void enqueue_row(Index i)
    {
        if (row_active_[i] && !row_queued_[i]) {
            row_queued_[i] = 1;
            row_queue_.push_back(i);
        }
    }

    inline void enqueue_col(Index j)
    {
        if (col_active_[j] && !col_queued_[j]) {
            col_queued_[j] = 1;
            col_queue_.push_back(j);
        }
    }

    void compact_queues()
    {
        if (row_head_ > 1048576 && row_head_ * 2 > row_queue_.size()) {
            row_queue_.erase(row_queue_.begin(),
                             row_queue_.begin() + static_cast<std::ptrdiff_t>(row_head_));
            row_head_ = 0;
        }
        if (col_head_ > 1048576 && col_head_ * 2 > col_queue_.size()) {
            col_queue_.erase(col_queue_.begin(),
                             col_queue_.begin() + static_cast<std::ptrdiff_t>(col_head_));
            col_head_ = 0;
        }
    }

    void remove_row(Index i)
    {
        if (!row_active_[i]) {
            return;
        }
        row_active_[i] = 0;
        for (Offset p = row_ptr_[i]; p < row_ptr_[static_cast<std::size_t>(i) + 1];
             ++p) {
            const Index j = col_ind_[static_cast<std::size_t>(p)];
            if (!col_active_[j] || col_nnz_[j] == 0) {
                continue;
            }
            --col_nnz_[j];
            if (col_nnz_[j] == 0 && options_.remove_empty_columns &&
                !unbounded_retained_[j]) {
                enqueue_col(j);
            }
        }
        row_nnz_[i] = 0;
    }

    void process_column(Index j, Result& result)
    {
        if (!col_active_[j]) {
            return;
        }
        if (col_nnz_[j] == 0) {
            if (!options_.remove_empty_columns || unbounded_retained_[j]) {
                return;
            }
            process_empty_column(j, result);
            return;
        }
        if (options_.remove_fixed_columns && col_lower_[j] == col_upper_[j]) {
            process_fixed_column(j, result);
        }
    }

    void process_fixed_column(Index j, Result& result)
    {
        const double value = col_lower_[j];
        const Offset begin = csc_.col_ptr[j];
        const Offset end = csc_.col_ptr[static_cast<std::size_t>(j) + 1];
        for (Offset q = begin; q < end; ++q) {
            const Index i = csc_.row_ind[static_cast<std::size_t>(q)];
            if (!row_active_[i]) {
                continue;
            }
            const Offset p = csc_.position[static_cast<std::size_t>(q)];
            const double a = value_[static_cast<std::size_t>(p)];
            if (value == 0.0) {
                if (row_nnz_[i] > 0) {
                    --row_nnz_[i];
                }
                enqueue_row(i);
                continue;
            }
            const Wide old_lower = row_lower_[i];
            const Wide old_upper = row_upper_[i];
            const Wide shift = wide_mul(a, value);
            row_lower_[i] = wide_sub(old_lower, shift);
            row_upper_[i] = wide_sub(old_upper, shift);

            // A fixed-variable substitution can leave pure roundoff in a row
            // that was mathematically consistent before elimination.  Treat
            // residuals below the double-precision noise of the row as zero.
            double row_scale = 1.0;
            const double old_lo = wide_to_double(old_lower);
            const double old_hi = wide_to_double(old_upper);
            const double shift_value = wide_to_double(shift);
            if (finite_bound(old_lo)) {
                row_scale = std::max(row_scale, safe_abs(old_lo));
            }
            if (finite_bound(old_hi)) {
                row_scale = std::max(row_scale, safe_abs(old_hi));
            }
            if (finite_bound(shift_value)) {
                row_scale = std::max(row_scale, safe_abs(shift_value));
            }
            const double zero_band =
                status_margin(options_.feasibility_tolerance, row_scale);
            if (finite_bound(wide_to_double(row_lower_[i])) &&
                safe_abs(wide_to_double(row_lower_[i])) <= zero_band) {
                row_lower_[i] = Wide(0.0);
            }
            if (finite_bound(wide_to_double(row_upper_[i])) &&
                safe_abs(wide_to_double(row_upper_[i])) <= zero_band) {
                row_upper_[i] = Wide(0.0);
            }
            if (row_nnz_[i] > 0) {
                --row_nnz_[i];
            }
            enqueue_row(i);
        }
        col_nnz_[j] = 0;
        col_active_[j] = 0;
        objective_offset_ =
            wide_add(objective_offset_, wide_mul(objective_[j], value));
        result.stats.fixed_columns++;
        Op op;
        op.kind = Op::Kind::Fixed;
        op.col = j;
        op.value = value;
        ops_.push_back(std::move(op));
    }

    void process_empty_column(Index j, Result& result)
    {
        const double c = objective_[j];
        const double signed_c = original_.minimize ? c : -c;
        const double lo = col_lower_[j];
        const double hi = col_upper_[j];
        double value = 0.0;
        bool unbounded = false;
        double direction = 0.0;
        if (signed_c > 0.0) {
            if (finite_bound(lo)) {
                value = lo;
            } else {
                unbounded = true;
                direction = -1.0;
            }
        } else if (signed_c < 0.0) {
            if (finite_bound(hi)) {
                value = hi;
            } else {
                unbounded = true;
                direction = 1.0;
            }
        } else {
            if (lo > 0.0) {
                value = lo;
            } else if (hi < 0.0) {
                value = hi;
            }
        }
        if (unbounded) {
            // Keep the empty improving column in the reduced model.  This is
            // important when other rows have not yet been certified feasible:
            // an external solve will resolve infeasible-vs-unbounded nuance.
            unbounded_retained_[j] = 1;
            if (!result.unbounded_column.has_value()) {
                result.unbounded_column = j;
                unbounded_direction_ = direction;
            }
            return;
        }
        col_nnz_[j] = 0;
        col_active_[j] = 0;
        objective_offset_ =
            wide_add(objective_offset_, wide_mul(objective_[j], value));
        result.stats.empty_columns++;
        Op op;
        op.kind = Op::Kind::EmptyColumn;
        op.col = j;
        op.value = value;
        ops_.push_back(std::move(op));
    }

    void process_row(Index i, Result& result)
    {
        if (!row_active_[i]) {
            return;
        }
        if (row_nnz_[i] == 0) {
            const double lo = wide_to_double(row_lower_[i]);
            const double hi = wide_to_double(row_upper_[i]);
            const double margin = status_margin(options_.feasibility_tolerance, 1.0);
            if (lo > margin || hi < -margin) {
                result.status = Status::Infeasible;
                result.witness_row = i;
                result.message = "empty row violates its bounds";
                return;
            }
            result.stats.empty_rows++;
            remove_row(i);
            return;
        }

        if (row_nnz_[i] == 1) {
            process_singleton_row(i, result);
            return;
        }
        if (try_free_column_elimination(i, result)) {
            return;
        }

        RowActivity activity = compute_activity(i);
        if (activity.min_inf == 0) {
            const double act = wide_to_double(activity.min_sum);
            const double hi = wide_to_double(row_upper_[i]);
            if (finite_bound(hi)) {
                const double margin =
                    status_margin(options_.feasibility_tolerance,
                                  std::max(safe_abs(act), safe_abs(hi)));
                if (act > hi + margin) {
                    result.status = Status::Infeasible;
                    result.witness_row = i;
                    result.message = "minimum row activity exceeds row upper bound";
                    return;
                }
            }
        }
        if (activity.max_inf == 0) {
            const double act = wide_to_double(activity.max_sum);
            const double lo = wide_to_double(row_lower_[i]);
            if (finite_bound(lo)) {
                const double margin =
                    status_margin(options_.feasibility_tolerance,
                                  std::max(safe_abs(act), safe_abs(lo)));
                if (act < lo - margin) {
                    result.status = Status::Infeasible;
                    result.witness_row = i;
                    result.message = "maximum row activity is below row lower bound";
                    return;
                }
            }
        }

        if (options_.remove_redundant_rows && row_implied(i, activity)) {
            result.stats.redundant_rows++;
            remove_row(i);
            return;
        }

        if (options_.bound_tightening) {
            const std::uint64_t tightenings_before =
                result.stats.bound_tightenings;
            tighten_from_row(i, activity, result);
            if (result.stats.bound_tightenings > tightenings_before) {
                enqueue_row(i);
            }
        }
        if (result.status == Status::Infeasible) {
            return;
        }
        if (options_.remove_redundant_rows && row_implied(i, compute_activity(i))) {
            result.stats.redundant_rows++;
            remove_row(i);
        }
    }

    void process_singleton_row(Index i, Result& result)
    {
        Index j = 0;
        double a = 0.0;
        for (Offset p = row_ptr_[i]; p < row_ptr_[static_cast<std::size_t>(i) + 1];
             ++p) {
            const Index candidate = col_ind_[static_cast<std::size_t>(p)];
            if (col_active_[candidate]) {
                j = candidate;
                a = value_[static_cast<std::size_t>(p)];
                break;
            }
        }
        if (a == 0.0) {
            remove_row(i);
            return;
        }

        const double lo = wide_to_double(row_lower_[i]);
        const double hi = wide_to_double(row_upper_[i]);
        double new_lo = col_lower_[j];
        double new_hi = col_upper_[j];
        if (finite_bound(lo)) {
            const double candidate = lo / a;
            if (a > 0.0) {
                new_lo = std::max(new_lo, candidate);
            } else {
                new_hi = std::min(new_hi, candidate);
            }
        }
        if (finite_bound(hi)) {
            const double candidate = hi / a;
            if (a > 0.0) {
                new_hi = std::min(new_hi, candidate);
            } else {
                new_lo = std::max(new_lo, candidate);
            }
        }

        const double scale =
            std::max({1.0, safe_abs(new_lo), safe_abs(new_hi)});
        const double margin = status_margin(options_.feasibility_tolerance, scale);
        if (new_lo > new_hi + margin) {
            result.status = Status::Infeasible;
            result.witness_row = i;
            result.witness_col = j;
            result.message = "singleton row conflicts with variable bounds";
            return;
        }
        if (new_lo > new_hi) {
            const double middle = 0.5 * (new_lo + new_hi);
            new_lo = middle;
            new_hi = middle;
        }

        const bool changed = new_lo != col_lower_[j] || new_hi != col_upper_[j];
        if (changed) {
            col_lower_[j] = new_lo;
            col_upper_[j] = new_hi;
            result.stats.bound_tightenings++;
            enqueue_incident_rows(j, i);
            if (options_.remove_fixed_columns && new_lo == new_hi) {
                enqueue_col(j);
            }
        }
        result.stats.singleton_rows++;
        remove_row(i);
    }

    bool try_free_column_elimination(Index i, Result& result)
    {
        if (!row_is_equality(i)) {
            return false;
        }
        Index pivot_col = std::numeric_limits<Index>::max();
        double pivot = 0.0;
        double max_abs = 0.0;
        for (Offset p = row_ptr_[i]; p < row_ptr_[static_cast<std::size_t>(i) + 1];
             ++p) {
            const Index j = col_ind_[static_cast<std::size_t>(p)];
            if (!col_active_[j]) {
                continue;
            }
            const double a = value_[static_cast<std::size_t>(p)];
            max_abs = std::max(max_abs, safe_abs(a));
            if (col_nnz_[j] == 1 && !finite_bound(col_lower_[j]) &&
                !finite_bound(col_upper_[j]) &&
                safe_abs(a) > safe_abs(pivot)) {
                pivot_col = j;
                pivot = a;
            }
        }
        if (pivot_col == std::numeric_limits<Index>::max() ||
            safe_abs(pivot) <= 1e-14 * max_abs) {
            return false;
        }

        const double lo = wide_to_double(row_lower_[i]);
        const double hi = wide_to_double(row_upper_[i]);
        const double rhs = 0.5 * (lo + hi);
        const double inv_pivot = 1.0 / pivot;
        Op op;
        op.kind = Op::Kind::FreeColumn;
        op.col = pivot_col;
        op.rhs = rhs;
        op.pivot = pivot;
        op.terms.reserve(static_cast<std::size_t>(row_nnz_[i] - 1));

        const double c_pivot = objective_[pivot_col];
        objective_offset_ = wide_add(
            objective_offset_, Wide(c_pivot * rhs * inv_pivot));
        for (Offset p = row_ptr_[i]; p < row_ptr_[static_cast<std::size_t>(i) + 1];
             ++p) {
            const Index j = col_ind_[static_cast<std::size_t>(p)];
            if (!col_active_[j] || j == pivot_col) {
                continue;
            }
            const double a = value_[static_cast<std::size_t>(p)];
            op.terms.emplace_back(j, a);
            objective_[j] -= c_pivot * a * inv_pivot;
        }
        ops_.push_back(std::move(op));

        col_active_[pivot_col] = 0;
        col_nnz_[pivot_col] = 0;
        remove_row(i);
        result.stats.free_columns++;
        return true;
    }

    bool row_is_equality(Index i) const
    {
        const double lo = wide_to_double(row_lower_[i]);
        const double hi = wide_to_double(row_upper_[i]);
        if (!finite_bound(lo) || !finite_bound(hi)) {
            return false;
        }
        const double scale = std::max({1.0, safe_abs(lo), safe_abs(hi)});
        return safe_abs(lo - hi) <=
               status_margin(options_.feasibility_tolerance, scale);
    }

    RowActivity compute_activity(Index i) const
    {
        RowActivity result;
        const Offset begin = row_ptr_[i];
        const Offset end = row_ptr_[static_cast<std::size_t>(i) + 1];
        for (Offset p = begin; p < end; ++p) {
            const Index j = col_ind_[static_cast<std::size_t>(p)];
            if (!col_active_[j]) {
                continue;
            }
            const double a = value_[static_cast<std::size_t>(p)];
            const double lo = col_lower_[j];
            const double hi = col_upper_[j];
            ++result.entries;

            const bool min_is_inf = a > 0.0 ? !finite_bound(lo) : !finite_bound(hi);
            const double min_bound = a > 0.0 ? lo : hi;
            if (min_is_inf) {
                ++result.min_inf;
            } else {
                result.min_sum =
                    wide_add(result.min_sum, wide_mul(a, min_bound));
            }

            const bool max_is_inf = a > 0.0 ? !finite_bound(hi) : !finite_bound(lo);
            const double max_bound = a > 0.0 ? hi : lo;
            if (max_is_inf) {
                ++result.max_inf;
            } else {
                result.max_sum =
                    wide_add(result.max_sum, wide_mul(a, max_bound));
            }
        }
        return result;
    }

    bool row_implied(Index i, const RowActivity& activity) const
    {
        const double lo = wide_to_double(row_lower_[i]);
        const double hi = wide_to_double(row_upper_[i]);
        if (finite_bound(lo)) {
            if (activity.min_inf != 0) {
                return false;
            }
            const double act = wide_to_double(activity.min_sum);
            const double margin =
                status_margin(options_.feasibility_tolerance,
                              std::max(safe_abs(act), safe_abs(lo)));
            if (act < lo - margin) {
                return false;
            }
        }
        if (finite_bound(hi)) {
            if (activity.max_inf != 0) {
                return false;
            }
            const double act = wide_to_double(activity.max_sum);
            const double margin =
                status_margin(options_.feasibility_tolerance,
                              std::max(safe_abs(act), safe_abs(hi)));
            if (act > hi + margin) {
                return false;
            }
        }
        return true;
    }

    void tighten_from_row(Index i, const RowActivity& activity, Result& result)
    {
        const Wide lo_w = row_lower_[i];
        const Wide hi_w = row_upper_[i];
        const double lo = wide_to_double(lo_w);
        const double hi = wide_to_double(hi_w);
        const Offset begin = row_ptr_[i];
        const Offset end = row_ptr_[static_cast<std::size_t>(i) + 1];

        for (Offset p = begin; p < end; ++p) {
            const Index j = col_ind_[static_cast<std::size_t>(p)];
            if (!col_active_[j]) {
                continue;
            }
            const double a = value_[static_cast<std::size_t>(p)];
            const double lb = col_lower_[j];
            const double ub = col_upper_[j];
            const bool contributes_min_inf =
                a > 0.0 ? !finite_bound(lb) : !finite_bound(ub);
            const bool contributes_max_inf =
                a > 0.0 ? !finite_bound(ub) : !finite_bound(lb);

            Wide min_others;
            bool min_others_inf = false;
            if (activity.min_inf - static_cast<std::uint32_t>(contributes_min_inf) >
                0) {
                min_others_inf = true;
            } else if (activity.min_inf == 0 ||
                       (activity.min_inf == 1 && contributes_min_inf)) {
                min_others = activity.min_sum;
                if (!contributes_min_inf) {
                    const double b = a > 0.0 ? lb : ub;
                    min_others =
                        wide_sub(min_others, wide_mul(a, b));
                }
            }

            Wide max_others;
            bool max_others_inf = false;
            if (activity.max_inf - static_cast<std::uint32_t>(contributes_max_inf) >
                0) {
                max_others_inf = true;
            } else if (activity.max_inf == 0 ||
                       (activity.max_inf == 1 && contributes_max_inf)) {
                max_others = activity.max_sum;
                if (!contributes_max_inf) {
                    const double b = a > 0.0 ? ub : lb;
                    max_others =
                        wide_sub(max_others, wide_mul(a, b));
                }
            }

            double candidate_lo = -kInf;
            double candidate_hi = kInf;
            if (a > 0.0) {
                if (finite_bound(lo) && !max_others_inf) {
                    candidate_lo = wide_to_double(wide_div(wide_sub(lo_w, max_others), a));
                }
                if (finite_bound(hi) && !min_others_inf) {
                    candidate_hi = wide_to_double(wide_div(wide_sub(hi_w, min_others), a));
                }
            } else {
                if (finite_bound(hi) && !min_others_inf) {
                    candidate_lo = wide_to_double(wide_div(wide_sub(hi_w, min_others), a));
                }
                if (finite_bound(lo) && !max_others_inf) {
                    candidate_hi = wide_to_double(wide_div(wide_sub(lo_w, max_others), a));
                }
            }

            bool changed = false;
            double new_lb = lb;
            double new_ub = ub;
            if (std::isfinite(candidate_lo)) {
                const double scale = std::max({1.0, safe_abs(lb), safe_abs(candidate_lo)});
                const double threshold = status_margin(options_.feasibility_tolerance, scale);
                if (candidate_lo > lb + threshold) {
                    new_lb = candidate_lo;
                    changed = true;
                }
            }
            if (std::isfinite(candidate_hi)) {
                const double scale = std::max({1.0, safe_abs(ub), safe_abs(candidate_hi)});
                const double threshold = status_margin(options_.feasibility_tolerance, scale);
                if (candidate_hi < ub - threshold) {
                    new_ub = candidate_hi;
                    changed = true;
                }
            }
            if (!changed) {
                continue;
            }
            const double conflict_scale =
                std::max({1.0, safe_abs(new_lb), safe_abs(new_ub)});
            const double conflict_margin =
                status_margin(options_.feasibility_tolerance, conflict_scale);
            if (new_lb > new_ub + conflict_margin) {
                result.status = Status::Infeasible;
                result.witness_row = i;
                result.witness_col = j;
                result.message = "row tightening produced contradictory bounds";
                return;
            }
            if (new_lb > new_ub) {
                const double middle = 0.5 * (new_lb + new_ub);
                new_lb = middle;
                new_ub = middle;
            }
            col_lower_[j] = new_lb;
            col_upper_[j] = new_ub;
            result.stats.bound_tightenings++;
            enqueue_incident_rows(j, i);
            if (options_.remove_fixed_columns && new_lb == new_ub) {
                enqueue_col(j);
            }
        }
    }

    void enqueue_incident_rows(Index j, Index skip_row)
    {
        for (Offset q = csc_.col_ptr[j];
             q < csc_.col_ptr[static_cast<std::size_t>(j) + 1]; ++q) {
            const Index i = csc_.row_ind[static_cast<std::size_t>(q)];
            if (i != skip_row && row_active_[i]) {
                enqueue_row(i);
            }
        }
    }

    void finish_infeasible(Result& result)
    {
        result.status = Status::Infeasible;
        result.reduced = Model{};
        result.stats.output_rows = 0;
        result.stats.output_cols = 0;
        result.stats.output_nnz = 0;
    }

    void finish(Result& result)
    {
        std::size_t active_rows = 0;
        std::size_t active_cols = 0;
        bool has_retained_unbounded = false;
        for (Index i = 0; i < m_; ++i) {
            active_rows += row_active_[i] != 0;
        }
        for (Index j = 0; j < n_; ++j) {
            active_cols += col_active_[j] != 0;
            has_retained_unbounded = has_retained_unbounded ||
                                     (col_active_[j] && unbounded_retained_[j]);
        }

        if (certify_unbounded_ray(result)) {
            result.stats.output_rows = 0;
            result.stats.output_cols = active_cols;
            result.stats.output_nnz = 0;
            return;
        }

        if (has_retained_unbounded && active_rows == 0) {
            result.status = Status::Unbounded;
            if (result.unbounded_column.has_value()) {
                result.unbounded_ray.assign(n_, 0.0);
                result.unbounded_ray[*result.unbounded_column] =
                    unbounded_direction_;
            }
            finish_unbounded_stats(result, active_cols);
            return;
        }

        build_reduced(result);
        result.stats.output_rows = result.reduced.A.rows;
        result.stats.output_cols = result.reduced.A.cols;
        result.stats.output_nnz = result.reduced.A.nnz();
        result.objective_offset = wide_to_double(objective_offset_);
        result.reduced.objective_offset = result.objective_offset;
        result.status =
            (active_rows == 0 && active_cols == 0) ? Status::Optimal : Status::Reduced;
        install_postsolve_plan(result);
    }

    void finish_unbounded_stats(Result& result, std::size_t active_cols) const
    {
        result.stats.output_rows = 0;
        result.stats.output_cols = active_cols;
        result.stats.output_nnz = 0;
    }

    void build_reduced(Result& result)
    {
        result.row_map.clear();
        result.col_map.clear();
        result.row_map.reserve(m_);
        result.col_map.reserve(n_);
        std::vector<Index> old_to_new_row(m_, std::numeric_limits<Index>::max());
        std::vector<Index> old_to_new_col(n_, std::numeric_limits<Index>::max());
        for (Index i = 0; i < m_; ++i) {
            if (row_active_[i]) {
                old_to_new_row[i] =
                    static_cast<Index>(result.row_map.size());
                result.row_map.push_back(i);
            }
        }
        for (Index j = 0; j < n_; ++j) {
            if (col_active_[j]) {
                old_to_new_col[j] =
                    static_cast<Index>(result.col_map.size());
                result.col_map.push_back(j);
            }
        }

        const Index reduced_rows = static_cast<Index>(result.row_map.size());
        const Index reduced_cols = static_cast<Index>(result.col_map.size());
        std::vector<Offset> rp(static_cast<std::size_t>(reduced_rows) + 1, 0);
        std::vector<Index> ci;
        std::vector<double> vv;
        ci.reserve(col_ind_.size());
        vv.reserve(col_ind_.size());

        for (Index r = 0; r < reduced_rows; ++r) {
            const Index old_row = result.row_map[r];
            rp[r] = static_cast<Offset>(ci.size());
            for (Offset p = row_ptr_[old_row];
                 p < row_ptr_[static_cast<std::size_t>(old_row) + 1]; ++p) {
                const Index old_col = col_ind_[static_cast<std::size_t>(p)];
                if (!col_active_[old_col]) {
                    continue;
                }
                const double a = value_[static_cast<std::size_t>(p)];
                if (a == 0.0) {
                    continue;
                }
                ci.push_back(old_to_new_col[old_col]);
                vv.push_back(a);
            }
        }
        rp[static_cast<std::size_t>(reduced_rows)] =
            static_cast<Offset>(ci.size());

        Model reduced;
        reduced.A = Matrix(reduced_rows, reduced_cols, std::move(rp),
                           std::move(ci), std::move(vv));
        reduced.row_lower.resize(reduced_rows);
        reduced.row_upper.resize(reduced_rows);
        reduced.col_lower.resize(reduced_cols);
        reduced.col_upper.resize(reduced_cols);
        reduced.objective.resize(reduced_cols);
        for (Index r = 0; r < reduced_rows; ++r) {
            const Index old_row = result.row_map[r];
            reduced.row_lower[r] = wide_to_double(row_lower_[old_row]);
            reduced.row_upper[r] = wide_to_double(row_upper_[old_row]);
        }
        for (Index c = 0; c < reduced_cols; ++c) {
            const Index old_col = result.col_map[c];
            reduced.col_lower[c] = col_lower_[old_col];
            reduced.col_upper[c] = col_upper_[old_col];
            reduced.objective[c] = objective_[old_col];
        }
        reduced.minimize = original_.minimize;
        reduced.objective_offset = wide_to_double(objective_offset_);
        result.reduced = std::move(reduced);
    }

    void install_postsolve_plan(Result& result)
    {
        auto plan = std::make_shared<PostsolvePlan>();
        plan->original = original_;
        plan->ops = std::move(ops_);
        result.postsolve_plan = std::move(plan);
    }

    bool detect_parallel_infeasibility(Result& result)
    {
        std::unordered_map<std::uint64_t, Index> representative;
        representative.reserve(static_cast<std::size_t>(m_) * 2 + 1);
        for (Index i = 0; i < m_; ++i) {
            if (!row_active_[i] || row_nnz_[i] < 2) {
                continue;
            }
            std::uint64_t hash = 1469598103934665603ull;
            double pivot = 0.0;
            for (Offset p = row_ptr_[i];
                 p < row_ptr_[static_cast<std::size_t>(i) + 1]; ++p) {
                const Index j = col_ind_[static_cast<std::size_t>(p)];
                if (!col_active_[j]) {
                    continue;
                }
                const double a = value_[static_cast<std::size_t>(p)];
                if (pivot == 0.0) {
                    pivot = a;
                }
                const double ratio = a / pivot;
                std::uint64_t bits = 0;
                static_assert(sizeof(bits) == sizeof(ratio));
                std::memcpy(&bits, &ratio, sizeof(bits));
                hash ^= static_cast<std::uint64_t>(j) + 0x9e3779b97f4a7c15ull +
                        (hash << 6) + (hash >> 2);
                hash ^= bits + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
            }
            auto [it, inserted] = representative.emplace(hash, i);
            if (inserted) {
                continue;
            }
            const Index previous = it->second;
            if (!rows_are_proportional(i, previous)) {
                continue;
            }
            const double pivot_i = first_active_coefficient(i);
            const double pivot_p = first_active_coefficient(previous);
            auto interval = [&](Index row, double row_pivot) {
                double lo = wide_to_double(row_lower_[row]) / row_pivot;
                double hi = wide_to_double(row_upper_[row]) / row_pivot;
                if (row_pivot < 0.0) {
                    std::swap(lo, hi);
                }
                return std::pair<double, double>{lo, hi};
            };
            const auto [lo_i, hi_i] = interval(i, pivot_i);
            const auto [lo_p, hi_p] = interval(previous, pivot_p);
            const bool i_ends_below_p =
                finite_bound(hi_i) && finite_bound(lo_p) &&
                hi_i < lo_p -
                           status_margin(options_.feasibility_tolerance,
                                         std::max({1.0, safe_abs(hi_i),
                                                   safe_abs(lo_p)}));
            const bool p_ends_below_i =
                finite_bound(hi_p) && finite_bound(lo_i) &&
                hi_p < lo_i -
                           status_margin(options_.feasibility_tolerance,
                                         std::max({1.0, safe_abs(hi_p),
                                                   safe_abs(lo_i)}));
            if (i_ends_below_p || p_ends_below_i) {
                result.status = Status::Infeasible;
                result.witness_row = i;
                result.message = "proportional rows have contradictory bounds";
                return true;
            }
        }
        return false;
    }

    double first_active_coefficient(Index row) const
    {
        for (Offset p = row_ptr_[row];
             p < row_ptr_[static_cast<std::size_t>(row) + 1]; ++p) {
            const Index j = col_ind_[static_cast<std::size_t>(p)];
            if (col_active_[j]) {
                return value_[static_cast<std::size_t>(p)];
            }
        }
        return 1.0;
    }

    bool detect_equality_infeasibility(Result& result)
    {
        struct PivotRow {
            std::map<Index, double> terms;
            double rhs = 0.0;
            double pivot = 0.0;
            double scale = 1.0;
        };
        std::unordered_map<Index, PivotRow> pivots;
        std::uint64_t work = 0;
        constexpr std::uint64_t kWorkLimit = 6000000;
        constexpr std::size_t kMaxPivotTerms = 200000;

        for (Index i = 0; i < m_; ++i) {
            if (!row_active_[i] || !row_is_equality(i)) {
                continue;
            }
            std::map<Index, double> terms;
            double rhs = 0.5 * (wide_to_double(row_lower_[i]) +
                                wide_to_double(row_upper_[i]));
            double row_scale = std::max(1.0, safe_abs(rhs));
            for (Offset p = row_ptr_[i];
                 p < row_ptr_[static_cast<std::size_t>(i) + 1]; ++p) {
                const Index j = col_ind_[static_cast<std::size_t>(p)];
                if (col_active_[j]) {
                    const double a = value_[static_cast<std::size_t>(p)];
                    terms[j] = a;
                    row_scale = std::max(row_scale, safe_abs(a));
                }
            }

            bool stored_pivot = false;
            while (!terms.empty()) {
                const auto first = terms.begin();
                auto pivot_it = pivots.find(first->first);
                if (pivot_it == pivots.end()) {
                    const double pivot = first->second;
                    if (safe_abs(pivot) < 1e-14) {
                        return false;
                    }
                    if (pivots.size() >=
                        static_cast<std::size_t>(n_) / 2 + 1) {
                        return false;
                    }
                    PivotRow row;
                    row.terms = std::move(terms);
                    row.rhs = rhs;
                    row.pivot = pivot;
                    row.scale = row_scale;
                    pivots.emplace(first->first, std::move(row));
                    stored_pivot = true;
                    break;
                }
                const PivotRow& pivot_row = pivot_it->second;
                const double multiplier = first->second / pivot_row.pivot;
                work += pivot_row.terms.size() + 1;
                if (work > kWorkLimit) {
                    return false;
                }
                terms.erase(terms.begin());
                for (const auto& [j, a] : pivot_row.terms) {
                    if (j == first->first) {
                        continue;
                    }
                    double& value = terms[j];
                    value -= multiplier * a;
                    if (safe_abs(value) <=
                        1e-14 * std::max(1.0, safe_abs(a))) {
                        terms.erase(j);
                    }
                }
                rhs -= multiplier * pivot_row.rhs;
                row_scale =
                    std::max({row_scale, safe_abs(rhs),
                              safe_abs(multiplier * pivot_row.rhs)});
                if (terms.size() > kMaxPivotTerms) {
                    return false;
                }
            }
            if (!stored_pivot && terms.empty()) {
                const double margin =
                    status_margin(options_.feasibility_tolerance,
                                  row_scale);
                if (safe_abs(rhs) > margin) {
                    result.status = Status::Infeasible;
                    result.witness_row = i;
                    result.message =
                        "coupled equality system is inconsistent";
                    return true;
                }
            }
        }
        return false;
    }

    bool rows_are_proportional(Index a, Index b) const
    {
        Offset pa = row_ptr_[a];
        Offset pb = row_ptr_[b];
        const Offset end_a = row_ptr_[static_cast<std::size_t>(a) + 1];
        const Offset end_b = row_ptr_[static_cast<std::size_t>(b) + 1];
        const double pivot_a = first_active_coefficient(a);
        const double pivot_b = first_active_coefficient(b);
        if (pivot_a == 0.0 || pivot_b == 0.0) {
            return false;
        }
        while (true) {
            while (pa < end_a &&
                   !col_active_[col_ind_[static_cast<std::size_t>(pa)]]) {
                ++pa;
            }
            while (pb < end_b &&
                   !col_active_[col_ind_[static_cast<std::size_t>(pb)]]) {
                ++pb;
            }
            if (pa == end_a || pb == end_b) {
                return pa == end_a && pb == end_b;
            }
            const Index ja = col_ind_[static_cast<std::size_t>(pa)];
            const Index jb = col_ind_[static_cast<std::size_t>(pb)];
            if (ja != jb) {
                return false;
            }
            const double ra =
                value_[static_cast<std::size_t>(pa)] / pivot_a;
            const double rb =
                value_[static_cast<std::size_t>(pb)] / pivot_b;
            const double scale = std::max({1.0, safe_abs(ra), safe_abs(rb)});
            if (safe_abs(ra - rb) > 1e-13 * scale) {
                return false;
            }
            ++pa;
            ++pb;
        }
    }

    bool certify_unbounded_ray(Result& result)
    {
        // Start from a convenient point (zero, clamped to bounds).  For each
        // improving column we may move that one column to repair rows that
        // contain it; if the resulting one-dimensional interval is feasible,
        // the base point and the improving direction are both certified.
        std::vector<double> base(n_, 0.0);
        for (Index j = 0; j < n_; ++j) {
            if (!col_active_[j]) {
                continue;
            }
            if (base[j] < col_lower_[j]) {
                base[j] = col_lower_[j];
            }
            if (base[j] > col_upper_[j]) {
                base[j] = col_upper_[j];
            }
        }
        std::vector<double> base_activity(m_, 0.0);
        std::vector<Index> bad_rows;
        for (Index i = 0; i < m_; ++i) {
            if (!row_active_[i]) {
                continue;
            }
            Wide activity(0.0);
            for (Offset p = row_ptr_[i];
                 p < row_ptr_[static_cast<std::size_t>(i) + 1]; ++p) {
                const Index j = col_ind_[static_cast<std::size_t>(p)];
                if (col_active_[j]) {
                    activity = wide_add(
                        activity,
                        wide_mul(value_[static_cast<std::size_t>(p)], base[j]));
                }
            }
            const double act = wide_to_double(activity);
            base_activity[i] = act;
            const double lo = wide_to_double(row_lower_[i]);
            const double hi = wide_to_double(row_upper_[i]);
            bool bad = false;
            if (finite_bound(lo)) {
                const double margin =
                    status_margin(options_.feasibility_tolerance,
                                  std::max(safe_abs(act), safe_abs(lo)));
                if (act < lo - margin) {
                    bad = true;
                }
            }
            if (finite_bound(hi)) {
                const double margin =
                    status_margin(options_.feasibility_tolerance,
                                  std::max(safe_abs(act), safe_abs(hi)));
                if (act > hi + margin) {
                    bad = true;
                }
            }
            if (bad) {
                bad_rows.push_back(i);
            }
        }

        for (Index j = 0; j < n_; ++j) {
            if (!col_active_[j]) {
                continue;
            }
            const double signed_c =
                original_.minimize ? objective_[j] : -objective_[j];
            if (signed_c == 0.0) {
                continue;
            }
            const double direction = signed_c < 0.0 ? 1.0 : -1.0;
            if ((direction > 0.0 && finite_bound(col_upper_[j])) ||
                (direction < 0.0 && finite_bound(col_lower_[j]))) {
                continue;
            }
            bool blocked = false;
            for (Offset q = csc_.col_ptr[j];
                 q < csc_.col_ptr[static_cast<std::size_t>(j) + 1]; ++q) {
                const Index i = csc_.row_ind[static_cast<std::size_t>(q)];
                if (!row_active_[i]) {
                    continue;
                }
                const Offset p = csc_.position[static_cast<std::size_t>(q)];
                const double delta =
                    value_[static_cast<std::size_t>(p)] * direction;
                if ((delta > 0.0 &&
                     finite_bound(wide_to_double(row_upper_[i]))) ||
                    (delta < 0.0 &&
                     finite_bound(wide_to_double(row_lower_[i])))) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) {
                continue;
            }

            bool bad_rows_repairable = true;
            for (Index i : bad_rows) {
                const auto begin =
                    row_ptr_[i] + static_cast<Offset>(0);
                const auto end =
                    row_ptr_[static_cast<std::size_t>(i) + 1];
                const auto first =
                    col_ind_.begin() + static_cast<std::ptrdiff_t>(begin);
                const auto last =
                    col_ind_.begin() + static_cast<std::ptrdiff_t>(end);
                const auto found = std::lower_bound(first, last, j);
                if (found == last || *found != j || !col_active_[j]) {
                    bad_rows_repairable = false;
                    break;
                }
            }
            if (!bad_rows_repairable) {
                continue;
            }

            double feasible_lo = col_lower_[j];
            double feasible_hi = col_upper_[j];
            const double base_j = base[j];
            for (Offset q = csc_.col_ptr[j];
                 q < csc_.col_ptr[static_cast<std::size_t>(j) + 1]; ++q) {
                const Index i = csc_.row_ind[static_cast<std::size_t>(q)];
                if (!row_active_[i]) {
                    continue;
                }
                const Offset p = csc_.position[static_cast<std::size_t>(q)];
                const double a = value_[static_cast<std::size_t>(p)];
                const double others = base_activity[i] - a * base_j;
                const double lo = wide_to_double(row_lower_[i]);
                const double hi = wide_to_double(row_upper_[i]);
                if (finite_bound(lo)) {
                    const double candidate = (lo - others) / a;
                    if (a > 0.0) {
                        feasible_lo = std::max(feasible_lo, candidate);
                    } else {
                        feasible_hi = std::min(feasible_hi, candidate);
                    }
                }
                if (finite_bound(hi)) {
                    const double candidate = (hi - others) / a;
                    if (a > 0.0) {
                        feasible_hi = std::min(feasible_hi, candidate);
                    } else {
                        feasible_lo = std::max(feasible_lo, candidate);
                    }
                }
            }
            const double scale =
                std::max({1.0, safe_abs(feasible_lo), safe_abs(feasible_hi)});
            bool interval_empty =
                (std::isinf(feasible_lo) && feasible_lo > 0.0) ||
                (std::isinf(feasible_hi) && feasible_hi < 0.0);
            if (std::isfinite(feasible_lo) && std::isfinite(feasible_hi) &&
                feasible_lo > feasible_hi +
                                  status_margin(options_.feasibility_tolerance,
                                                scale)) {
                interval_empty = true;
            }
            if (interval_empty) {
                continue;
            }
            result.status = Status::Unbounded;
            result.unbounded_column = j;
            result.unbounded_ray.assign(n_, 0.0);
            result.unbounded_ray[j] = direction;
            result.message = "certified improving ray";
            return true;
        }
        return false;
    }

    const Model& input_;
    Options options_;
    Model original_;
    Index m_ = 0;
    Index n_ = 0;
    std::vector<Offset> row_ptr_;
    std::vector<Index> col_ind_;
    std::vector<double> value_;
    Csc csc_;
    std::vector<Wide> row_lower_;
    std::vector<Wide> row_upper_;
    std::vector<Wide> scaled_row_lower_;
    std::vector<Wide> scaled_row_upper_;
    std::vector<double> col_lower_;
    std::vector<double> col_upper_;
    std::vector<double> objective_;
    Wide objective_offset_;
    std::vector<std::uint8_t> row_active_;
    std::vector<std::uint8_t> col_active_;
    std::vector<std::uint8_t> row_queued_;
    std::vector<std::uint8_t> col_queued_;
    std::vector<std::uint8_t> unbounded_retained_;
    std::vector<std::uint32_t> row_nnz_;
    std::vector<std::uint32_t> col_nnz_;
    std::vector<Index> row_queue_;
    std::vector<Index> col_queue_;
    std::size_t row_head_ = 0;
    std::size_t col_head_ = 0;
    std::vector<Op> ops_;
    double unbounded_direction_ = 0.0;
};

}  // namespace

PostsolveResult Result::postsolve(const std::vector<double>& reduced_x) const
{
    PostsolveResult out;
    if (postsolve_plan == nullptr ||
        (status != Status::Reduced && status != Status::Optimal)) {
        return out;
    }
    const PostsolvePlan& plan = *postsolve_plan;
    const std::size_t original_cols = plan.original.A.cols;
    if ((status == Status::Optimal && !reduced_x.empty()) ||
        (status == Status::Reduced && reduced_x.size() != col_map.size())) {
        return out;
    }
    if (status == Status::Reduced) {
        for (double value : reduced_x) {
            if (!std::isfinite(value)) {
                return out;
            }
        }
    }

    const double missing = std::numeric_limits<double>::quiet_NaN();
    out.x.assign(original_cols, missing);
    if (status == Status::Reduced) {
        for (std::size_t k = 0; k < col_map.size(); ++k) {
            out.x[col_map[k]] = reduced_x[k];
        }
    }
    for (auto it = plan.ops.rbegin(); it != plan.ops.rend(); ++it) {
        const Op& op = *it;
        if (op.col >= original_cols) {
            continue;
        }
        if (op.kind == Op::Kind::Fixed || op.kind == Op::Kind::EmptyColumn) {
            out.x[op.col] = op.value;
            continue;
        }
        Wide numerator(op.rhs);
        bool missing_term = false;
        for (const auto& [j, a] : op.terms) {
            if (j >= original_cols || !std::isfinite(out.x[j])) {
                missing_term = true;
                break;
            }
            numerator = wide_sub(numerator, wide_mul(a, out.x[j]));
        }
        if (!missing_term) {
            out.x[op.col] = wide_to_double(wide_div(numerator, op.pivot));
        }
    }
    for (double value : out.x) {
        if (!std::isfinite(value)) {
            return out;
        }
    }

    const Model& original = plan.original;
    Wide objective(original.objective_offset);
    double max_row_abs = 0.0;
    double max_row_rel = 0.0;
    double max_bound = 0.0;

    for (Index i = 0; i < original.A.rows; ++i) {
        Wide activity(0.0);
        for (Offset p = original.A.row_ptr[i];
             p < original.A.row_ptr[static_cast<std::size_t>(i) + 1]; ++p) {
            const Index j = original.A.col_ind[static_cast<std::size_t>(p)];
            const double a = original.A.value[static_cast<std::size_t>(p)];
            activity = wide_add(activity, wide_mul(a, out.x[j]));
        }
        const double act = wide_to_double(activity);
        double violation = 0.0;
        double scale = std::max(1.0, safe_abs(act));
        const double lo = original.row_lower[i];
        const double hi = original.row_upper[i];
        if (finite_bound(lo)) {
            scale = std::max(scale, safe_abs(lo));
            if (act < lo) {
                violation = std::max(violation, lo - act);
            }
        }
        if (finite_bound(hi)) {
            scale = std::max(scale, safe_abs(hi));
            if (act > hi) {
                violation = std::max(violation, act - hi);
            }
        }
        max_row_abs = std::max(max_row_abs, violation);
        max_row_rel = std::max(max_row_rel, violation / scale);
    }
    for (Index j = 0; j < original.A.cols; ++j) {
        const double lo = original.col_lower[j];
        const double hi = original.col_upper[j];
        if (finite_bound(lo) && out.x[j] < lo) {
            max_bound = std::max(max_bound, lo - out.x[j]);
        }
        if (finite_bound(hi) && out.x[j] > hi) {
            max_bound = std::max(max_bound, out.x[j] - hi);
        }
        objective =
            wide_add(objective, wide_mul(original.objective[j], out.x[j]));
    }

    out.valid_input = true;
    out.objective = wide_to_double(objective);
    out.max_absolute_row_violation = max_row_abs;
    out.max_relative_row_violation = max_row_rel;
    out.max_bound_violation = max_bound;
    return out;
}

Presolver::Presolver(Options options) : options_(std::move(options)) {}

Result Presolver::run(const Model& model) const
{
    Engine engine(model, options_);
    return engine.run();
}

Result presolve(const Model& model, Options options)
{
    Presolver presolver(std::move(options));
    return presolver.run(model);
}

}  // namespace sparse_presolve

