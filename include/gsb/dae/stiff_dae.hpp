#ifndef GSB_DAE_STIFF_DAE_HPP
#define GSB_DAE_STIFF_DAE_HPP

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace gsb::dae {

using Real = double;
using Size = std::size_t;

inline constexpr Real quiet_nan = std::numeric_limits<Real>::quiet_NaN();
inline constexpr Real infinity = std::numeric_limits<Real>::infinity();

enum class SolveStatus : std::uint8_t {
    ok = 0,
    reached_final_time,
    terminal_event,
    event_limit,
    step_limit,
    rejected_step_limit,
    newton_failure,
    singular_jacobian,
    factor_storage_exceeded,
    callback_failure,
    non_finite_input,
    non_finite_callback,
    invalid_configuration,
    initialization_failure,
    reset_failure,
    minimum_step_underflow
};

inline const char* status_name(SolveStatus status) noexcept {
    switch (status) {
    case SolveStatus::ok: return "ok";
    case SolveStatus::reached_final_time: return "reached final time";
    case SolveStatus::terminal_event: return "terminal event";
    case SolveStatus::event_limit: return "event record limit";
    case SolveStatus::step_limit: return "step limit";
    case SolveStatus::rejected_step_limit: return "rejected step limit";
    case SolveStatus::newton_failure: return "Newton failure";
    case SolveStatus::singular_jacobian: return "singular Jacobian";
    case SolveStatus::factor_storage_exceeded: return "sparse factor storage exceeded";
    case SolveStatus::callback_failure: return "callback returned false";
    case SolveStatus::non_finite_input: return "non-finite input";
    case SolveStatus::non_finite_callback: return "non-finite callback value";
    case SolveStatus::invalid_configuration: return "invalid configuration";
    case SolveStatus::initialization_failure: return "initialization failure";
    case SolveStatus::reset_failure: return "event reset projection failure";
    case SolveStatus::minimum_step_underflow: return "minimum step underflow";
    }
    return "unknown status";
}

inline bool is_success(SolveStatus status) noexcept {
    return status == SolveStatus::reached_final_time ||
           status == SolveStatus::terminal_event ||
           status == SolveStatus::ok;
}

enum class EventDirection : std::uint8_t {
    any = 0,
    rising = 1,
    falling = 2
};

struct EventSpec {
    EventDirection direction = EventDirection::any;
    bool terminal = false;
};

struct EventRecord {
    Real time = 0;
    Real indicator_before = 0;
    Real indicator_after = 0;
    Size indicator_index = 0;
    Size sequence = 0;
    bool terminal = false;
};

struct Diagnostics {
    SolveStatus status = SolveStatus::ok;
    const char* message = "";
    Size equation = static_cast<Size>(-1);
    Size iteration = 0;
    Real time = 0;
    Real pivot = 0;
    Real normalized_residual = 0;
};

struct JacobianPattern {
    Size dimension = 0;
    std::vector<Size> row_offsets;
    std::vector<Size> column_indices;

    Size nonzeros() const noexcept { return column_indices.size(); }

    bool valid(Size* bad_row = nullptr) const noexcept {
        if (dimension == 0 || row_offsets.size() != dimension + 1) {
            if (bad_row) *bad_row = 0;
            return false;
        }
        if (row_offsets.front() != 0) {
            if (bad_row) *bad_row = 0;
            return false;
        }
        for (Size row = 0; row < dimension; ++row) {
            const Size begin = row_offsets[row];
            const Size end = row_offsets[row + 1];
            if (end < begin || end > column_indices.size()) {
                if (bad_row) *bad_row = row;
                return false;
            }
            for (Size p = begin; p < end; ++p) {
                if (column_indices[p] >= dimension ||
                    (p != begin && column_indices[p] <= column_indices[p - 1])) {
                    if (bad_row) *bad_row = row;
                    return false;
                }
            }
        }
        if (row_offsets.back() != column_indices.size()) {
            if (bad_row) *bad_row = dimension;
            return false;
        }
        return true;
    }
};

struct SystemCallbacks {
    void* context = nullptr;

    // F(t, y, y') is written to residual.  The return value must be false only
    // when the host callback itself failed.
    bool (*residual)(void* context, Real t, const Real* y, const Real* yp,
                     Real* residual, Size n) = nullptr;

    // dF/dy and dF/dy' are written in the order prescribed by the sparse
    // pattern.  Entries that are structurally present but numerically zero
    // must be written as zero.
    bool (*jacobian)(void* context, Real t, const Real* y, const Real* yp,
                     Real* df_dy, Real* df_dyp, Size nnz) = nullptr;

    bool (*events)(void* context, Real t, const Real* y,
                   Real* indicators, Size event_count) = nullptr;

    // The reset callback may update y in place.  y' and algebraic variables
    // are projected back onto F(t, y, y') = 0 by the integrator.
    bool (*reset)(void* context, Real t, Real* y, Size n, Size event_index) = nullptr;
};

struct Problem {
    Size dimension = 0;
    JacobianPattern jacobian_pattern;
    SystemCallbacks callbacks;
    Size event_count = 0;
    const EventSpec* event_specs = nullptr;
    // A nonzero byte marks an algebraic variable.  nullptr means that every
    // variable is differential (the pure ODE degeneration).
    const std::uint8_t* algebraic_mask = nullptr;
};

struct SolverOptions {
    Real relative_tolerance = static_cast<Real>(1e-8);
    Real absolute_tolerance = static_cast<Real>(1e-10);

    Size minimum_order = 1;
    Size maximum_order = 5;
    Size maximum_newton_iterations = 12;
    Size maximum_initialization_iterations = 24;
    Size maximum_steps = 2000000;
    Size maximum_rejected_steps = 20000;

    Real initial_step = 0;
    Real minimum_step = 0;
    Real maximum_step = 0;

    Real residual_normalized_tolerance = static_cast<Real>(5e-3);
    Real error_safety = static_cast<Real>(0.9);
    Real error_limit_with_events = static_cast<Real>(5e-4);
    Real error_roundoff_floor = static_cast<Real>(5e-4);
    Real error_roundoff_step = 0;
    Real minimum_step_factor = static_cast<Real>(0.2);
    Real maximum_step_factor = static_cast<Real>(1.5);

    Size event_scan_intervals = 16;
    Real event_time_tolerance = static_cast<Real>(2e-13);
    Real event_time_relative_tolerance = static_cast<Real>(4e-15);
    Real event_zero_tolerance = static_cast<Real>(1e-12);

    bool project_initial_state = true;
};

struct WorkspaceOptions {
    // Zero asks for an automatic estimate.  The value is fixed-capacity
    // storage for sparse LU fill-in; an insufficient value is reported as
    // factor_storage_exceeded rather than triggering an allocation.
    Size factor_storage_entries = 0;
    Size maximum_event_records = 4096;
};

struct IntegrationResult {
    SolveStatus status = SolveStatus::invalid_configuration;
    Real t = 0;
    Size accepted_steps = 0;
    Size rejected_steps = 0;
    Size attempted_steps = 0;
    Size newton_iterations = 0;
    Size events = 0;
    Real max_absolute_residual = 0;
    Real max_normalized_residual = 0;
    Real last_step = 0;
    const EventRecord* event_records = nullptr;
    Diagnostics diagnostics;

    bool succeeded() const noexcept { return is_success(status); }
};

class Integrator {
public:
    Integrator() = default;
    Integrator(const Integrator&) = delete;
    Integrator& operator=(const Integrator&) = delete;

    SolveStatus configure(const Problem& problem,
                          const SolverOptions& options = {},
                          const WorkspaceOptions& workspace = {});

    // Copies y0/yp0 into fixed workspace, optionally projects an inconsistent
    // initial state, integrates to t_end, and writes y_out/yp_out.
    IntegrationResult integrate(Real t0, const Real* y0, const Real* yp0,
                                Real t_end, Real* y_out, Real* yp_out);

    // Makes an initial state consistent without advancing time.  The supplied
    // y0 and yp0 arrays are copied to y_out and yp_out.
    SolveStatus make_consistent(Real t, const Real* y0, const Real* yp0,
                                Real* y_out, Real* yp_out);

    Size dimension() const noexcept { return n_; }
    bool configured() const noexcept { return configured_; }
    const EventRecord* event_records() const noexcept { return event_records_.data(); }
    Size event_record_count() const noexcept { return event_count_total_; }

private:
    static constexpr Size npos = static_cast<Size>(-1);

    struct ProjectionEntry {
        Size column;
        Size source;
        std::uint8_t kind;
    };

    struct SparseLu {
        void reserve(Size n, Size capacity);
        void begin();
        bool add(Size row, Size column, Real value);
        bool factor(const Size* row_offsets, const Size* columns,
                    const Real* values, Size n, Size nnz,
                    Size& failed_column, Real& failed_pivot);
        bool solve(const Real* rhs, Real* solution) const noexcept;
        Size capacity() const noexcept { return capacity_; }

        Size n_ = 0;
        Size capacity_ = 0;
        Size entries_ = 0;
        std::vector<Size> row_of_, column_of_;
        std::vector<Real> value_;
        std::vector<Size> row_next_, column_next_;
        std::vector<Size> row_head_, row_tail_;
        std::vector<Size> column_head_, column_tail_;
        std::vector<Size> pivot_row_;
        std::vector<Real> pivot_value_;
        std::vector<std::uint8_t> active_;
    };

    struct StepProbe {
        bool accepted = false;
        SolveStatus status = SolveStatus::ok;
        Real error_norm = 0;
        Real raw_residual = 0;
        Real normalized_residual = 0;
        Size newton_iterations = 0;
        Diagnostics diagnostics;
    };

    bool validate_inputs(const Problem& problem, const SolverOptions& options,
                         const WorkspaceOptions& workspace,
                         Diagnostics& diagnostics) noexcept;
    void prepare_buffers(const WorkspaceOptions& workspace);
    bool build_projection_pattern(Diagnostics& diagnostics);
    bool build_finite_difference_transpose(Diagnostics& diagnostics);

    bool evaluate_residual(Real t, Real* y, Real* yp, Real* residual,
                           Diagnostics& diagnostics);
    bool evaluate_jacobian(Real t, Real* y, Real* yp, Real* df_dy, Real* df_dyp,
                           Diagnostics& diagnostics);
    bool evaluate_events(Real t, const Real* y, Real* indicators,
                         Diagnostics& diagnostics);

    Real residual_norm(const Real* residual, const Real* y, const Real* yp) const noexcept;
    Real raw_max(const Real* residual) const noexcept;
    bool all_finite(const Real* values, Size count) const noexcept;

    bool solve_projection(Real t, Real* y, Real* yp, Size result_event,
                          SolveStatus& failure_status, Diagnostics& diagnostics);
    bool apply_reset(Real t, Size event_index, SolveStatus& failure_status,
                     Diagnostics& diagnostics);

    StepProbe attempt_step(Real t_current, Real h, Size order, Size history_count,
                           Real* y_out, Real* yp_out);
    bool compute_bdf_weights(Real t_new, Size order, Size history_count,
                             Real* weights, Real& leading_weight) const noexcept;
    bool compute_predictor(Real t_new, Size history_count, Size order,
                           Real* predicted) const noexcept;
    bool compute_dense_weights(Real t, Size count, Real* weights) noexcept;
    bool evaluate_dense(Real t, Real* y) noexcept;

    bool scan_and_locate_event(Real t_left, Real t_right,
                               Size& event_index, Real& event_time,
                               Real& indicator_before, Real& indicator_after,
                               bool& rising,
                               Diagnostics& diagnostics);
    bool event_crosses(Real left, Real right, EventDirection direction) const noexcept;
    bool root_value_at(Real t, Size event_index, Real& value,
                       Diagnostics& diagnostics);
    bool find_root(Real left, Real right, Real g_left, Real g_right,
                   Size event_index, Real& root, Real& root_value,
                   Diagnostics& diagnostics);
    Real event_closure(Real a, Real b, Real candidate) const noexcept;

    void refresh_event_values(Real t, const Real* y, Diagnostics& diagnostics,
                              SolveStatus& status);
    void shift_history(Real t_new, const Real* y_new, const Real* yp_new) noexcept;
    void restart_history(Real t, const Real* y, const Real* yp) noexcept;
    void set_failure(IntegrationResult& result, SolveStatus status,
                     const Diagnostics& diagnostics) const noexcept;

    bool configured_ = false;
    Problem problem_{};
    SolverOptions options_{};
    WorkspaceOptions workspace_{};
    JacobianPattern pattern_{};
    std::vector<EventSpec> event_specs_;
    std::vector<std::uint8_t> algebraic_;
    Size n_ = 0;
    Size nnz_ = 0;
    Size algebraic_count_ = 0;
    Size differential_count_ = 0;
    Size history_capacity_ = 0;
    Size scan_points_ = 0;
    Real current_step_ = 0;
    Real roundoff_step_ = 0;

    std::vector<Size> algebraic_unknown_;
    std::vector<Size> differential_unknown_;
    std::vector<Size> projection_row_offsets_;
    std::vector<Size> projection_columns_;
    std::vector<Size> projection_source_;
    std::vector<std::uint8_t> projection_kind_;
    Size projection_nnz_ = 0;

    std::vector<Size> fd_column_offsets_;
    std::vector<Size> fd_rows_;
    std::vector<Size> fd_pattern_indices_;

    std::vector<Real> y_, yp_;
    std::vector<Real> trial_y_, trial_yp_;
    std::vector<Real> predicted_;
    std::vector<Real> residual_;
    std::vector<Real> perturbed_residual_;
    std::vector<Real> delta_;
    std::vector<Real> dense_y_;
    std::vector<Real> root_y_;
    std::vector<Real> scan_state_;
    std::vector<Real> cache_y_, cache_yp_;
    std::vector<Real> residual_hist_;

    std::vector<Real> history_t_;
    std::vector<Real> history_y_;
    std::vector<Real> history_yp_;
    std::vector<Real> dense_t_;
    Size dense_count_ = 0;

    std::vector<Real> df_dy_, df_dyp_, jacobian_values_;
    std::vector<Real> projection_values_;
    std::vector<Real> df_dy_cache_, df_dyp_cache_;

    std::vector<Real> event_previous_;
    std::vector<Real> event_current_;
    std::vector<Real> event_scan_;
    std::vector<Real> root_event_values_;
    std::vector<Real> event_last_time_;
    std::vector<std::uint8_t> event_armed_;
    std::vector<std::int8_t> event_rearm_sign_;

    std::vector<double> bdf_weights_;
    std::vector<double> predictor_weights_;
    std::vector<double> dense_weights_;

    SparseLu lu_;
    std::vector<EventRecord> event_records_;
    Size event_count_total_ = 0;
    IntegrationResult last_result_{};
};

namespace detail {

inline bool finite_value(Real x) noexcept {
    return std::isfinite(x) != 0;
}

inline Size checked_product(Size a, Size b) noexcept {
    if (a != 0 && b > std::numeric_limits<Size>::max() / a) return static_cast<Size>(-1);
    return a * b;
}

inline Size automatic_factor_capacity(Size n, Size nnz, Size projection_nnz) noexcept {
    const Size dense = checked_product(n, n);
    if (dense == static_cast<Size>(-1)) return nnz > 0 ? nnz : 1;
    const Size base = std::max(nnz, projection_nnz);
    const Size extra = checked_product(n, static_cast<Size>(24));
    const Size sum = (extra == static_cast<Size>(-1) || base > std::numeric_limits<Size>::max() - extra)
                         ? dense
                         : base + extra;
    Size estimate = std::max(checked_product(base, static_cast<Size>(4)), sum);
    if (estimate > dense) estimate = dense;
    return std::max(estimate, base);
}

inline bool vandermonde_weights(Size count, const Real* nodes, Size target_power,
                                Real* weights) noexcept {
    constexpr Size maximum = 8;
    if (count == 0 || count > maximum) return false;
    Real matrix[maximum][maximum] = {};
    Real rhs[maximum] = {};
    for (Size column = 0; column < count; ++column) {
        Real power = 1;
        for (Size row = 0; row < count; ++row) {
            matrix[row][column] = power;
            power *= nodes[column];
            if (!finite_value(power) && row + 1 < count) return false;
        }
        rhs[column] = column == target_power ? static_cast<Real>(1) : static_cast<Real>(0);
    }
    for (Size column = 0; column < count; ++column) {
        Size pivot = column;
        Real maximum_value = std::abs(matrix[column][column]);
        for (Size row = column + 1; row < count; ++row) {
            const Real candidate = std::abs(matrix[row][column]);
            if (candidate > maximum_value) {
                maximum_value = candidate;
                pivot = row;
            }
        }
        if (maximum_value <= std::numeric_limits<Real>::min()) return false;
        if (pivot != column) {
            for (Size j = column; j < count; ++j) {
                std::swap(matrix[pivot][j], matrix[column][j]);
            }
            std::swap(rhs[pivot], rhs[column]);
        }
        const Real diagonal = matrix[column][column];
        for (Size row = column + 1; row < count; ++row) {
            const Real factor = matrix[row][column] / diagonal;
            matrix[row][column] = 0;
            for (Size j = column + 1; j < count; ++j) {
                matrix[row][j] -= factor * matrix[column][j];
            }
            rhs[row] -= factor * rhs[column];
        }
    }
    for (Size kk = count; kk > 0; --kk) {
        const Size row = kk - 1;
        Real value = rhs[row];
        for (Size column = row + 1; column < count; ++column) {
            value -= matrix[row][column] * weights[column];
        }
        weights[row] = value / matrix[row][row];
        if (!finite_value(weights[row])) return false;
    }
    return true;
}

}  // namespace detail

inline void Integrator::SparseLu::reserve(Size n, Size capacity) {
    n_ = n;
    capacity_ = std::max(capacity, static_cast<Size>(1));
    entries_ = 0;
    row_of_.resize(capacity_);
    column_of_.resize(capacity_);
    value_.resize(capacity_);
    row_next_.resize(capacity_);
    column_next_.resize(capacity_);
    row_head_.resize(n_, npos);
    row_tail_.resize(n_, npos);
    column_head_.resize(n_, npos);
    column_tail_.resize(n_, npos);
    pivot_row_.resize(n_, npos);
    pivot_value_.resize(n_, 0);
    active_.resize(n_, 0);
}

inline void Integrator::SparseLu::begin() {
    entries_ = 0;
    std::fill(row_head_.begin(), row_head_.end(), npos);
    std::fill(row_tail_.begin(), row_tail_.end(), npos);
    std::fill(column_head_.begin(), column_head_.end(), npos);
    std::fill(column_tail_.begin(), column_tail_.end(), npos);
}

inline bool Integrator::SparseLu::add(Size row, Size column, Real value) {
    if (entries_ >= capacity_ || row >= n_ || column >= n_) return false;
    const Size e = entries_++;
    row_of_[e] = row;
    column_of_[e] = column;
    value_[e] = value;
    row_next_[e] = npos;
    column_next_[e] = npos;

    if (row_tail_[row] == npos) {
        row_head_[row] = e;
    } else {
        row_next_[row_tail_[row]] = e;
    }
    row_tail_[row] = e;

    if (column_tail_[column] == npos) {
        column_head_[column] = e;
    } else {
        column_next_[column_tail_[column]] = e;
    }
    column_tail_[column] = e;
    return true;
}

inline bool Integrator::SparseLu::factor(
    const Size* row_offsets, const Size* columns, const Real* values,
    Size n, Size nnz, Size& failed_column, Real& failed_pivot) {
    begin();
    if (n != n_ || nnz > capacity_) {
        failed_column = 0;
        failed_pivot = 0;
        return false;
    }
    for (Size row = 0; row < n; ++row) {
        for (Size p = row_offsets[row]; p < row_offsets[row + 1]; ++p) {
            if (!add(row, columns[p], values[p])) {
                failed_column = row;
                failed_pivot = 0;
                return false;
            }
        }
    }
    std::fill(active_.begin(), active_.end(), static_cast<std::uint8_t>(1));
    for (Size k = 0; k < n; ++k) {
        Real column_max = 0;
        Size pivot = npos;
        for (Size e = column_head_[k]; e != npos; e = column_next_[e]) {
            const Size row = row_of_[e];
            if (active_[row] == 0) continue;
            const Real magnitude = std::abs(value_[e]);
            if (detail::finite_value(magnitude) && magnitude > column_max) {
                column_max = magnitude;
                pivot = row;
            }
        }
        if (pivot == npos || column_max == 0 ||
            column_max <= std::numeric_limits<Real>::min()) {
            failed_column = k;
            failed_pivot = column_max;
            return false;
        }

        Real pivot_entry = 0;
        for (Size e = row_head_[pivot]; e != npos; e = row_next_[e]) {
            if (column_of_[e] == k) {
                pivot_entry = value_[e];
                break;
            }
        }
        if (!detail::finite_value(pivot_entry) ||
            std::abs(pivot_entry) <=
                static_cast<Real>(64) * std::numeric_limits<Real>::epsilon() * column_max) {
            failed_column = k;
            failed_pivot = pivot_entry;
            return false;
        }

        pivot_row_[k] = pivot;
        pivot_value_[k] = pivot_entry;
        active_[pivot] = 0;

        for (Size e = column_head_[k]; e != npos; e = column_next_[e]) {
            const Size row = row_of_[e];
            if (row == pivot || active_[row] == 0) continue;
            const Real multiplier = value_[e] / pivot_entry;
            value_[e] = multiplier;
            if (!detail::finite_value(multiplier)) {
                failed_column = k;
                failed_pivot = value_[e];
                return false;
            }
            for (Size pe = row_head_[pivot]; pe != npos; pe = row_next_[pe]) {
                const Size column = column_of_[pe];
                if (column <= k) continue;
                const Real update = multiplier * value_[pe];
                Size destination = npos;
                for (Size de = row_head_[row]; de != npos; de = row_next_[de]) {
                    if (column_of_[de] == column) {
                        destination = de;
                        break;
                    }
                }
                if (destination == npos) {
                    if (!add(row, column, -update)) {
                        failed_column = k;
                        failed_pivot = column;
                        return false;
                    }
                } else {
                    value_[destination] -= update;
                }
            }
        }
    }
    return true;
}

inline bool Integrator::SparseLu::solve(const Real* rhs, Real* solution) const noexcept {
    std::fill(solution, solution + n_, static_cast<Real>(0));
    for (Size k = 0; k < n_; ++k) {
        const Size row = pivot_row_[k];
        Real sum = rhs[row];
        for (Size e = row_head_[row]; e != npos; e = row_next_[e]) {
            const Size column = column_of_[e];
            if (column >= k) continue;
            sum -= value_[e] * solution[column];
        }
        solution[k] = sum;
        if (!detail::finite_value(sum)) return false;
    }
    for (Size kk = n_; kk > 0; --kk) {
        const Size k = kk - 1;
        const Size row = pivot_row_[k];
        Real sum = solution[k];
        for (Size e = row_head_[row]; e != npos; e = row_next_[e]) {
            const Size column = column_of_[e];
            if (column <= k) continue;
            sum -= value_[e] * solution[column];
        }
        solution[k] = sum / pivot_value_[k];
        if (!detail::finite_value(solution[k])) return false;
    }
    return true;
}

inline bool Integrator::validate_inputs(
    const Problem& problem, const SolverOptions& options,
    const WorkspaceOptions& workspace, Diagnostics& diagnostics) noexcept {
    diagnostics = {};
    diagnostics.status = SolveStatus::invalid_configuration;
    if (problem.dimension == 0 || problem.jacobian_pattern.dimension != problem.dimension ||
        !problem.callbacks.residual) {
        diagnostics.message = "dimension or residual callback is invalid";
        return false;
    }
    Size bad_row = 0;
    if (!problem.jacobian_pattern.valid(&bad_row)) {
        diagnostics.message = "sparse Jacobian pattern is invalid";
        diagnostics.equation = bad_row;
        return false;
    }
    if (problem.event_count != 0 && !problem.event_specs) {
        diagnostics.message = "event specifications are missing";
        return false;
    }
    if (problem.event_count != 0 && !problem.callbacks.events) {
        diagnostics.message = "event callback is missing";
        return false;
    }
    if (!(options.absolute_tolerance > 0) ||
        !(options.relative_tolerance >= 0) ||
        options.maximum_order < 1 || options.maximum_order > 5 ||
        options.minimum_order < 1 || options.minimum_order > options.maximum_order ||
        options.maximum_newton_iterations == 0 ||
        options.maximum_initialization_iterations == 0 ||
        options.event_scan_intervals == 0 ||
        options.event_scan_intervals > 4096 ||
        !(options.residual_normalized_tolerance > 0) ||
        !(options.error_safety > 0 && options.error_safety <= 1) ||
        !(options.error_limit_with_events > 0 && options.error_limit_with_events <= 1) ||
        !(options.error_roundoff_floor > 0 && options.error_roundoff_floor <= 1) ||
        !(options.error_roundoff_step >= 0) ||
        !(options.minimum_step_factor > 0 && options.minimum_step_factor < 1) ||
        !(options.maximum_step_factor > 1) ||
        !(options.event_time_tolerance >= 0) ||
        !(options.event_time_relative_tolerance >= 0) ||
        !(options.event_zero_tolerance >= 0)) {
        diagnostics.message = "solver option is outside its valid range";
        return false;
    }
    if (options.minimum_step < 0 || options.initial_step < 0 ||
        options.maximum_step < 0 ||
        (options.minimum_step > 0 && options.maximum_step > 0 &&
         options.minimum_step > options.maximum_step)) {
        diagnostics.message = "step limits are invalid";
        return false;
    }
    if (workspace.maximum_event_records == 0) {
        diagnostics.message = "event record capacity is zero";
        return false;
    }
    return true;
}

inline SolveStatus Integrator::configure(
    const Problem& problem, const SolverOptions& options,
    const WorkspaceOptions& workspace) {
    configured_ = false;
    Diagnostics diagnostics;
    if (!validate_inputs(problem, options, workspace, diagnostics)) {
        last_result_ = {};
        last_result_.status = diagnostics.status;
        last_result_.diagnostics = diagnostics;
        return diagnostics.status;
    }

    problem_ = problem;
    options_ = options;
    workspace_ = workspace;
    n_ = problem.dimension;
    nnz_ = problem.jacobian_pattern.nonzeros();
    pattern_ = problem.jacobian_pattern;
    event_specs_.clear();
    if (problem.event_count != 0) {
        event_specs_.assign(problem.event_specs,
                            problem.event_specs + problem.event_count);
    }

    algebraic_.assign(n_, 0);
    if (problem.algebraic_mask) {
        bool mask_valid = true;
        for (Size i = 0; i < n_; ++i) {
            const std::uint8_t value = problem.algebraic_mask[i];
            if (value != 0 && value != 1) {
                mask_valid = false;
                diagnostics.equation = i;
                break;
            }
            algebraic_[i] = value;
        }
        if (!mask_valid) {
            diagnostics.status = SolveStatus::invalid_configuration;
            diagnostics.message = "algebraic mask must contain only 0 or 1";
            last_result_ = {};
            last_result_.status = diagnostics.status;
            last_result_.diagnostics = diagnostics;
            return diagnostics.status;
        }
    }

    algebraic_count_ = 0;
    differential_count_ = 0;
    algebraic_unknown_.assign(n_, npos);
    differential_unknown_.assign(n_, npos);
    for (Size i = 0; i < n_; ++i) {
        if (algebraic_[i]) {
            algebraic_unknown_[i] = algebraic_count_++;
        } else {
            differential_unknown_[i] = differential_count_++;
        }
    }

    if (!build_projection_pattern(diagnostics)) {
        last_result_ = {};
        last_result_.status = diagnostics.status;
        last_result_.diagnostics = diagnostics;
        return diagnostics.status;
    }
    if (!build_finite_difference_transpose(diagnostics)) {
        last_result_ = {};
        last_result_.status = diagnostics.status;
        last_result_.diagnostics = diagnostics;
        return diagnostics.status;
    }

    history_capacity_ = options_.maximum_order + 2;
    scan_points_ = options_.event_scan_intervals + 1;
    const Size history_values = detail::checked_product(history_capacity_, n_);
    const Size scan_values = detail::checked_product(scan_points_, problem.event_count);
    if (history_values == npos || scan_values == npos) {
        diagnostics.status = SolveStatus::invalid_configuration;
        diagnostics.message = "workspace dimension product overflow";
        last_result_ = {};
        last_result_.status = diagnostics.status;
        last_result_.diagnostics = diagnostics;
        return diagnostics.status;
    }

    prepare_buffers(workspace);
    const Size factor_capacity =
        workspace.factor_storage_entries != 0
            ? workspace.factor_storage_entries
            : detail::automatic_factor_capacity(n_, nnz_, projection_nnz_);
    lu_.reserve(n_, factor_capacity);
    if (factor_capacity < projection_nnz_ || factor_capacity < nnz_) {
        diagnostics.status = SolveStatus::invalid_configuration;
        diagnostics.message = "factor storage is smaller than the Jacobian pattern";
        last_result_ = {};
        last_result_.status = diagnostics.status;
        last_result_.diagnostics = diagnostics;
        return diagnostics.status;
    }

    event_records_.resize(workspace_.maximum_event_records);
    event_count_total_ = 0;
    configured_ = true;
    last_result_ = {};
    last_result_.status = SolveStatus::ok;
    return SolveStatus::ok;
}

inline void Integrator::prepare_buffers(const WorkspaceOptions& workspace) {
    (void)workspace;
    y_.assign(n_, 0);
    yp_.assign(n_, 0);
    trial_y_.assign(n_, 0);
    trial_yp_.assign(n_, 0);
    predicted_.assign(n_, 0);
    residual_.assign(n_, 0);
    perturbed_residual_.assign(n_, 0);
    delta_.assign(n_, 0);
    dense_y_.assign(history_capacity_ * n_, 0);
    root_y_.assign(n_, 0);
    scan_state_.assign(n_, 0);
    cache_y_.assign(n_, 0);
    cache_yp_.assign(n_, 0);
    residual_hist_.assign(n_, 0);

    history_t_.assign(history_capacity_, 0);
    history_y_.assign(history_capacity_ * n_, 0);
    history_yp_.assign(history_capacity_ * n_, 0);
    dense_t_.assign(history_capacity_, 0);

    df_dy_.assign(nnz_, 0);
    df_dyp_.assign(nnz_, 0);
    jacobian_values_.assign(nnz_, 0);
    projection_values_.assign(projection_nnz_, 0);
    df_dy_cache_.assign(nnz_, 0);
    df_dyp_cache_.assign(nnz_, 0);

    event_previous_.assign(event_specs_.size(), 0);
    event_current_.assign(event_specs_.size(), 0);
    event_scan_.assign(scan_points_ * event_specs_.size(), 0);
    root_event_values_.assign(event_specs_.size(), 0);
    event_last_time_.assign(event_specs_.size(), -infinity);
    event_armed_.assign(event_specs_.size(), 1);
    event_rearm_sign_.assign(event_specs_.size(), 0);

    bdf_weights_.assign(options_.maximum_order + 2, 0);
    predictor_weights_.assign(options_.maximum_order + 2, 0);
    dense_weights_.assign(options_.maximum_order + 2, 0);
}

inline bool Integrator::build_projection_pattern(Diagnostics& diagnostics) {
    struct Temporary {
        Size row;
        Size column;
        Size source;
        std::uint8_t kind;
    };

    std::vector<Temporary> temporary;
    temporary.reserve(nnz_);
    for (Size row = 0; row < n_; ++row) {
        for (Size p = pattern_.row_offsets[row]; p < pattern_.row_offsets[row + 1]; ++p) {
            const Size source_column = pattern_.column_indices[p];
            if (algebraic_[source_column]) {
                temporary.push_back(
                    Temporary{row, algebraic_unknown_[source_column], p, 0});
            } else {
                temporary.push_back(
                    Temporary{row, algebraic_count_ + differential_unknown_[source_column], p, 1});
            }
        }
    }
    std::sort(temporary.begin(), temporary.end(),
              [](const Temporary& a, const Temporary& b) {
                  return a.row < b.row || (a.row == b.row && a.column < b.column);
              });

    projection_row_offsets_.assign(n_ + 1, 0);
    projection_columns_.assign(temporary.size(), 0);
    projection_source_.assign(temporary.size(), 0);
    projection_kind_.assign(temporary.size(), 0);
    Size cursor = 0;
    for (Size row = 0; row < n_; ++row) {
        projection_row_offsets_[row] = cursor;
        while (cursor < temporary.size() && temporary[cursor].row == row) {
            projection_columns_[cursor] = temporary[cursor].column;
            projection_source_[cursor] = temporary[cursor].source;
            projection_kind_[cursor] = temporary[cursor].kind;
            ++cursor;
        }
    }
    projection_row_offsets_[n_] = cursor;
    projection_nnz_ = temporary.size();

    if (projection_nnz_ == 0) {
        diagnostics.status = SolveStatus::invalid_configuration;
        diagnostics.message = "projection Jacobian pattern is empty";
        return false;
    }
    return true;
}

inline bool Integrator::build_finite_difference_transpose(Diagnostics& diagnostics) {
    fd_column_offsets_.clear();
    fd_rows_.clear();
    fd_pattern_indices_.clear();
    if (problem_.callbacks.jacobian) return true;

    struct Temporary {
        Size column;
        Size row;
        Size pattern;
    };
    std::vector<Temporary> entries;
    entries.reserve(nnz_);
    for (Size row = 0; row < n_; ++row) {
        for (Size p = pattern_.row_offsets[row]; p < pattern_.row_offsets[row + 1]; ++p) {
            entries.push_back(Temporary{pattern_.column_indices[p], row, p});
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const Temporary& a, const Temporary& b) {
                  return a.column < b.column ||
                         (a.column == b.column && a.row < b.row);
              });
    fd_column_offsets_.assign(n_ + 1, 0);
    fd_rows_.assign(entries.size(), 0);
    fd_pattern_indices_.assign(entries.size(), 0);
    Size cursor = 0;
    for (Size column = 0; column < n_; ++column) {
        fd_column_offsets_[column] = cursor;
        while (cursor < entries.size() && entries[cursor].column == column) {
            fd_rows_[cursor] = entries[cursor].row;
            fd_pattern_indices_[cursor] = entries[cursor].pattern;
            ++cursor;
        }
    }
    fd_column_offsets_[n_] = cursor;
    if (entries.empty()) {
        diagnostics.status = SolveStatus::invalid_configuration;
        diagnostics.message = "finite-difference Jacobian needs a nonempty pattern";
        return false;
    }
    return true;
}

inline bool Integrator::all_finite(const Real* values, Size count) const noexcept {
    for (Size i = 0; i < count; ++i) {
        if (!detail::finite_value(values[i])) return false;
    }
    return true;
}

inline bool Integrator::evaluate_residual(
    Real t, Real* y, Real* yp, Real* residual, Diagnostics& diagnostics) {
    if (!problem_.callbacks.residual(
            problem_.callbacks.context, t, y, yp, residual, n_)) {
        diagnostics.status = SolveStatus::callback_failure;
        diagnostics.message = "residual callback returned false";
        diagnostics.time = t;
        return false;
    }
    if (!all_finite(residual, n_)) {
        diagnostics.status = SolveStatus::non_finite_callback;
        diagnostics.message = "residual callback produced a non-finite value";
        diagnostics.time = t;
        return false;
    }
    return true;
}

inline bool Integrator::evaluate_jacobian(
    Real t, Real* y, Real* yp, Real* df_dy, Real* df_dyp,
    Diagnostics& diagnostics) {
    if (problem_.callbacks.jacobian) {
        if (!problem_.callbacks.jacobian(
                problem_.callbacks.context, t, y, yp, df_dy, df_dyp, nnz_)) {
            diagnostics.status = SolveStatus::callback_failure;
            diagnostics.message = "Jacobian callback returned false";
            diagnostics.time = t;
            return false;
        }
        if (!all_finite(df_dy, nnz_) || !all_finite(df_dyp, nnz_)) {
            diagnostics.status = SolveStatus::non_finite_callback;
            diagnostics.message = "Jacobian callback produced a non-finite value";
            diagnostics.time = t;
            return false;
        }
        return true;
    }

    if (!evaluate_residual(t, y, yp, residual_hist_.data(), diagnostics)) {
        return false;
    }
    std::fill(df_dy, df_dy + nnz_, static_cast<Real>(0));
    std::fill(df_dyp, df_dyp + nnz_, static_cast<Real>(0));
    const Real epsilon = std::sqrt(std::numeric_limits<Real>::epsilon());

    for (Size column = 0; column < n_; ++column) {
        const Real original_y = y[column];
        Real step = epsilon * (static_cast<Real>(1) + std::abs(original_y));
        Real changed = original_y + step;
        if (changed == original_y) {
            changed = std::nextafter(original_y,
                                     original_y >= 0 ? infinity : -infinity);
        }
        step = changed - original_y;
        y[column] = changed;
        if (!evaluate_residual(t, y, yp, perturbed_residual_.data(), diagnostics)) {
            y[column] = original_y;
            return false;
        }
        y[column] = original_y;
        for (Size q = fd_column_offsets_[column]; q < fd_column_offsets_[column + 1]; ++q) {
            const Size row = fd_rows_[q];
            df_dy[fd_pattern_indices_[q]] =
                (perturbed_residual_[row] - residual_hist_[row]) / step;
        }
    }

    for (Size column = 0; column < n_; ++column) {
        const Real original_yp = yp[column];
        Real step = epsilon * (static_cast<Real>(1) + std::abs(original_yp));
        Real changed = original_yp + step;
        if (changed == original_yp) {
            changed = std::nextafter(original_yp,
                                     original_yp >= 0 ? infinity : -infinity);
        }
        step = changed - original_yp;
        yp[column] = changed;
        if (!evaluate_residual(t, y, yp, perturbed_residual_.data(), diagnostics)) {
            yp[column] = original_yp;
            return false;
        }
        yp[column] = original_yp;
        for (Size q = fd_column_offsets_[column]; q < fd_column_offsets_[column + 1]; ++q) {
            const Size row = fd_rows_[q];
            df_dyp[fd_pattern_indices_[q]] =
                (perturbed_residual_[row] - residual_hist_[row]) / step;
        }
    }
    if (!all_finite(df_dy, nnz_) || !all_finite(df_dyp, nnz_)) {
        diagnostics.status = SolveStatus::non_finite_callback;
        diagnostics.message = "finite-difference Jacobian is non-finite";
        diagnostics.time = t;
        return false;
    }
    return true;
}

inline bool Integrator::evaluate_events(
    Real t, const Real* y, Real* indicators, Diagnostics& diagnostics) {
    if (event_specs_.empty()) return true;
    if (!problem_.callbacks.events(
            problem_.callbacks.context, t, y, indicators, event_specs_.size())) {
        diagnostics.status = SolveStatus::callback_failure;
        diagnostics.message = "event callback returned false";
        diagnostics.time = t;
        return false;
    }
    if (!all_finite(indicators, event_specs_.size())) {
        diagnostics.status = SolveStatus::non_finite_callback;
        diagnostics.message = "event callback produced a non-finite value";
        diagnostics.time = t;
        return false;
    }
    return true;
}

inline Real Integrator::residual_norm(
    const Real* residual, const Real* y, const Real* yp) const noexcept {
    Real maximum = 0;
    for (Size i = 0; i < n_; ++i) {
        Real scale = options_.absolute_tolerance +
                     options_.relative_tolerance * std::abs(y[i]);
        if (!algebraic_[i]) {
            const Real h = std::max(current_step_,
                                    static_cast<Real>(16) *
                                        std::numeric_limits<Real>::min());
            scale += static_cast<Real>(65536) *
                     std::numeric_limits<Real>::epsilon() *
                     (std::abs(y[i]) / h + std::abs(yp[i]));
        }
        const Real normalized = std::abs(residual[i]) / scale;
        if (normalized > maximum) maximum = normalized;
    }
    return maximum;
}

inline Real Integrator::raw_max(const Real* residual) const noexcept {
    Real maximum = 0;
    for (Size i = 0; i < n_; ++i) {
        const Real magnitude = std::abs(residual[i]);
        if (magnitude > maximum) maximum = magnitude;
    }
    return maximum;
}

inline bool Integrator::solve_projection(
    Real t, Real* y, Real* yp, Size result_event,
    SolveStatus& failure_status, Diagnostics& diagnostics) {
    (void)result_event;
    current_step_ = 1;
    std::copy(y, y + n_, cache_y_.begin());
    std::copy(yp, yp + n_, cache_yp_.begin());

    Real previous_norm = infinity;
    for (Size iteration = 0;
         iteration <= options_.maximum_initialization_iterations;
         ++iteration) {
        if (!evaluate_residual(t, cache_y_.data(), cache_yp_.data(),
                               residual_.data(), diagnostics)) {
            failure_status = diagnostics.status;
            return false;
        }
        const Real norm_value =
            residual_norm(residual_.data(), cache_y_.data(), cache_yp_.data());
        if (norm_value <= options_.residual_normalized_tolerance) {
            std::copy(cache_y_.begin(), cache_y_.end(), y);
            std::copy(cache_yp_.begin(), cache_yp_.end(), yp);
            diagnostics.normalized_residual = norm_value;
            return true;
        }
        if (iteration == options_.maximum_initialization_iterations) break;
        if (!evaluate_jacobian(t, cache_y_.data(), cache_yp_.data(),
                               df_dy_.data(), df_dyp_.data(), diagnostics)) {
            failure_status = diagnostics.status;
            return false;
        }
        for (Size p = 0; p < projection_nnz_; ++p) {
            const Size source = projection_source_[p];
            projection_values_[p] =
                projection_kind_[p] != 0 ? df_dyp_[source] : df_dy_[source];
        }
        if (!all_finite(projection_values_.data(), projection_nnz_)) {
            diagnostics.status = SolveStatus::non_finite_callback;
            diagnostics.message = "projection Jacobian is non-finite";
            diagnostics.time = t;
            failure_status = diagnostics.status;
            return false;
        }

        Size failed_column = npos;
        Real failed_pivot = 0;
        if (!lu_.factor(projection_row_offsets_.data(),
                        projection_columns_.data(),
                        projection_values_.data(), n_, projection_nnz_,
                        failed_column, failed_pivot)) {
            failure_status = SolveStatus::singular_jacobian;
            diagnostics.status = failure_status;
            diagnostics.message = "singular projection Jacobian";
            diagnostics.equation = failed_column;
            diagnostics.pivot = failed_pivot;
            diagnostics.time = t;
            return false;
        }
        if (!lu_.solve(residual_.data(), delta_.data())) {
            failure_status = SolveStatus::singular_jacobian;
            diagnostics.status = failure_status;
            diagnostics.message = "projection linear solve failed";
            diagnostics.time = t;
            return false;
        }

        for (Size i = 0; i < n_; ++i) {
            predicted_[i] = algebraic_[i] ? cache_y_[i] : cache_yp_[i];
        }
        Real accepted_lambda = 0;
        Real accepted_norm = norm_value;
        for (Size backtrack = 0; backtrack < 8; ++backtrack) {
            Real lambda = static_cast<Real>(1);
            for (Size q = 0; q < backtrack; ++q) lambda *= static_cast<Real>(0.5);
            for (Size i = 0; i < n_; ++i) {
                const Size unknown =
                    algebraic_[i] ? algebraic_unknown_[i]
                                  : algebraic_count_ + differential_unknown_[i];
                const Real value = predicted_[i] - lambda * delta_[unknown];
                if (algebraic_[i]) {
                    cache_y_[i] = value;
                } else {
                    cache_yp_[i] = value;
                }
            }
            if (!evaluate_residual(t, cache_y_.data(), cache_yp_.data(),
                                   perturbed_residual_.data(), diagnostics)) {
                failure_status = diagnostics.status;
                return false;
            }
            const Real trial_norm = residual_norm(
                perturbed_residual_.data(), cache_y_.data(), cache_yp_.data());
            if (detail::finite_value(trial_norm) &&
                trial_norm <= std::max(previous_norm, norm_value) *
                                  (static_cast<Real>(1) - static_cast<Real>(1e-4) * lambda)) {
                accepted_lambda = lambda;
                accepted_norm = trial_norm;
                std::copy(perturbed_residual_.begin(), perturbed_residual_.end(),
                          residual_.begin());
                break;
            }
        }
        if (accepted_lambda == 0) {
            failure_status = SolveStatus::newton_failure;
            diagnostics.status = failure_status;
            diagnostics.message = "projection Newton line search failed";
            diagnostics.iteration = iteration;
            diagnostics.time = t;
            return false;
        }
        previous_norm = accepted_norm;
        diagnostics.iteration = iteration;
    }

    if (previous_norm <= options_.residual_normalized_tolerance * 10) {
        std::copy(cache_y_.begin(), cache_y_.end(), y);
        std::copy(cache_yp_.begin(), cache_yp_.end(), yp);
        diagnostics.normalized_residual = previous_norm;
        return true;
    }
    failure_status = SolveStatus::initialization_failure;
    diagnostics.status = failure_status;
    diagnostics.message = "projection did not reach algebraic consistency";
    diagnostics.normalized_residual = previous_norm;
    diagnostics.time = t;
    return false;
}

inline bool Integrator::apply_reset(
    Real t, Size event_index, SolveStatus& failure_status,
    Diagnostics& diagnostics) {
    if (problem_.callbacks.reset) {
        if (!problem_.callbacks.reset(problem_.callbacks.context, t,
                                      trial_y_.data(), n_, event_index)) {
            failure_status = SolveStatus::callback_failure;
            diagnostics.status = failure_status;
            diagnostics.message = "reset callback returned false";
            diagnostics.time = t;
            return false;
        }
    }
    if (!all_finite(trial_y_.data(), n_)) {
        failure_status = SolveStatus::non_finite_callback;
        diagnostics.status = failure_status;
        diagnostics.message = "reset callback produced a non-finite state";
        diagnostics.time = t;
        return false;
    }
    return solve_projection(t, trial_y_.data(), trial_yp_.data(), event_index,
                            failure_status, diagnostics);
}

inline bool Integrator::compute_bdf_weights(
    Real t_new, Size order, Size history_count,
    Real* weights, Real& leading_weight) const noexcept {
    if (order < 1 || order > options_.maximum_order || history_count < order) {
        return false;
    }
    const Real h = t_new - history_t_[0];
    if (!(h > 0) || !detail::finite_value(h)) return false;
    Real nodes[8] = {};
    nodes[0] = 0;
    for (Size j = 1; j <= order; ++j) {
        nodes[j] = (history_t_[j - 1] - t_new) / h;
        if (!detail::finite_value(nodes[j]) || nodes[j] >= 0) return false;
        for (Size q = 1; q < j; ++q) {
            if (nodes[q] == nodes[j]) return false;
        }
    }
    if (!detail::vandermonde_weights(order + 1, nodes, 1, weights)) return false;
    for (Size i = 0; i <= order; ++i) {
        weights[i] /= h;
        if (!detail::finite_value(weights[i])) return false;
    }
    leading_weight = weights[0];
    return detail::finite_value(leading_weight);
}

inline bool Integrator::compute_predictor(
    Real t_new, Size history_count, Size order, Real* predicted) const noexcept {
    if (history_count == 0) return false;
    const Size count = std::min(history_count, order + 1);
    const Real h = t_new - history_t_[0];
    if (!(h > 0) || !detail::finite_value(h)) return false;
    Real nodes[8] = {};
    for (Size i = 0; i < count; ++i) {
        nodes[i] = (history_t_[i] - t_new) / h;
        if (!detail::finite_value(nodes[i])) return false;
        for (Size j = 0; j < i; ++j) {
            if (nodes[j] == nodes[i]) return false;
        }
    }
    Real weights[8] = {};
    if (!detail::vandermonde_weights(count, nodes, 0, weights)) return false;
    for (Size i = 0; i < n_; ++i) {
        Real value = 0;
        for (Size j = 0; j < count; ++j) {
            value += weights[j] * history_y_[j * n_ + i];
        }
        predicted[i] = value;
        if (!detail::finite_value(value)) return false;
    }
    return true;
}

inline bool Integrator::compute_dense_weights(
    Real t, Size count, Real* weights) noexcept {
    if (count == 0 || count > history_capacity_) return false;
    Real nodes[8] = {};
    Real scale = 0;
    for (Size i = 0; i < count; ++i) {
        scale = std::max(scale, std::abs(dense_t_[i] - t));
    }
    if (!(scale > 0) || !detail::finite_value(scale)) return false;
    for (Size i = 0; i < count; ++i) {
        nodes[i] = (dense_t_[i] - t) / scale;
        if (!detail::finite_value(nodes[i])) return false;
        for (Size j = 0; j < i; ++j) {
            if (nodes[j] == nodes[i]) return false;
        }
    }
    return detail::vandermonde_weights(count, nodes, 0, weights);
}

inline bool Integrator::evaluate_dense(Real t, Real* y) noexcept {
    if (dense_count_ == 0 ||
        !compute_dense_weights(t, dense_count_, dense_weights_.data())) {
        return false;
    }
    for (Size i = 0; i < n_; ++i) {
        Real value = 0;
        for (Size j = 0; j < dense_count_; ++j) {
            value += dense_weights_[j] * dense_y_[j * n_ + i];
        }
        y[i] = value;
        if (!detail::finite_value(value)) return false;
    }
    return true;
}

inline Integrator::StepProbe Integrator::attempt_step(
    Real t_current, Real h, Size order, Size history_count,
    Real* y_out, Real* yp_out) {
    StepProbe probe;
    const Real t_new = t_current + h;
    current_step_ = h;
    Real leading_weight = 0;
    if (!compute_bdf_weights(t_new, order, history_count,
                             bdf_weights_.data(), leading_weight)) {
        probe.status = SolveStatus::newton_failure;
        probe.diagnostics.status = probe.status;
        probe.diagnostics.message = "failed to construct BDF coefficients";
        probe.diagnostics.time = t_new;
        return probe;
    }
    if (!compute_predictor(t_new, history_count, order, predicted_.data())) {
        probe.status = SolveStatus::newton_failure;
        probe.diagnostics.status = probe.status;
        probe.diagnostics.message = "failed to construct predictor";
        probe.diagnostics.time = t_new;
        return probe;
    }
    std::copy(predicted_.begin(), predicted_.end(), trial_y_.begin());

    const auto update_derivative = [&]() -> bool {
        for (Size i = 0; i < n_; ++i) {
            Real value = bdf_weights_[0] * trial_y_[i];
            for (Size j = 1; j <= order; ++j) {
                value += bdf_weights_[j] * history_y_[(j - 1) * n_ + i];
            }
            trial_yp_[i] = value;
            if (!detail::finite_value(value)) return false;
        }
        return true;
    };
    if (!update_derivative()) {
        probe.status = SolveStatus::newton_failure;
        probe.diagnostics.status = probe.status;
        probe.diagnostics.message = "BDF derivative is non-finite";
        probe.diagnostics.time = t_new;
        return probe;
    }

    bool converged = false;
    Real previous_norm = infinity;
    for (Size iteration = 0; iteration <= options_.maximum_newton_iterations;
         ++iteration) {
        if (!evaluate_residual(t_new, trial_y_.data(), trial_yp_.data(),
                               residual_.data(), probe.diagnostics)) {
            probe.status = probe.diagnostics.status;
            return probe;
        }
        const Real norm_value =
            residual_norm(residual_.data(), trial_y_.data(), trial_yp_.data());
        if (norm_value <= options_.residual_normalized_tolerance) {
            probe.normalized_residual = norm_value;
            converged = true;
            break;
        }
        if (iteration == options_.maximum_newton_iterations) break;

        if (!evaluate_jacobian(t_new, trial_y_.data(), trial_yp_.data(),
                               df_dy_.data(), df_dyp_.data(), probe.diagnostics)) {
            probe.status = probe.diagnostics.status;
            return probe;
        }
        for (Size p = 0; p < nnz_; ++p) {
            jacobian_values_[p] = df_dy_[p] + leading_weight * df_dyp_[p];
        }
        if (!all_finite(jacobian_values_.data(), nnz_)) {
            probe.status = SolveStatus::non_finite_callback;
            probe.diagnostics.status = probe.status;
            probe.diagnostics.message = "BDF Jacobian is non-finite";
            probe.diagnostics.time = t_new;
            return probe;
        }

        Size failed_column = npos;
        Real failed_pivot = 0;
        if (!lu_.factor(pattern_.row_offsets.data(),
                        pattern_.column_indices.data(),
                        jacobian_values_.data(), n_, nnz_,
                        failed_column, failed_pivot)) {
            probe.status = SolveStatus::singular_jacobian;
            probe.diagnostics.status = probe.status;
            probe.diagnostics.message = "singular BDF Jacobian";
            probe.diagnostics.equation = failed_column;
            probe.diagnostics.pivot = failed_pivot;
            probe.diagnostics.time = t_new;
            return probe;
        }
        if (!lu_.solve(residual_.data(), delta_.data())) {
            probe.status = SolveStatus::singular_jacobian;
            probe.diagnostics.status = probe.status;
            probe.diagnostics.message = "BDF linear solve failed";
            probe.diagnostics.time = t_new;
            return probe;
        }

        std::copy(trial_y_.begin(), trial_y_.end(), cache_y_.begin());
        Real accepted_lambda = 0;
        Real accepted_norm = norm_value;
        for (Size backtrack = 0; backtrack < 8; ++backtrack) {
            Real lambda = static_cast<Real>(1);
            for (Size q = 0; q < backtrack; ++q) lambda *= static_cast<Real>(0.5);
            for (Size i = 0; i < n_; ++i) {
                trial_y_[i] = cache_y_[i] - lambda * delta_[i];
            }
            if (!update_derivative()) {
                probe.status = SolveStatus::newton_failure;
                probe.diagnostics.status = probe.status;
                probe.diagnostics.message = "Newton update produced a non-finite derivative";
                probe.diagnostics.iteration = iteration;
                probe.diagnostics.time = t_new;
                return probe;
            }
            if (!evaluate_residual(t_new, trial_y_.data(), trial_yp_.data(),
                                   perturbed_residual_.data(), probe.diagnostics)) {
                probe.status = probe.diagnostics.status;
                return probe;
            }
            const Real trial_norm = residual_norm(
                perturbed_residual_.data(), trial_y_.data(), trial_yp_.data());
            if (detail::finite_value(trial_norm) &&
                (trial_norm <= options_.residual_normalized_tolerance ||
                 trial_norm <=
                     std::max(previous_norm, norm_value) *
                         (static_cast<Real>(1) - static_cast<Real>(1e-4) * lambda))) {
                accepted_lambda = lambda;
                accepted_norm = trial_norm;
                std::copy(perturbed_residual_.begin(), perturbed_residual_.end(),
                          residual_.begin());
                break;
            }
        }
        if (accepted_lambda == 0) {
            probe.status = SolveStatus::newton_failure;
            probe.diagnostics.status = probe.status;
            probe.diagnostics.message = "BDF Newton line search failed";
            probe.diagnostics.iteration = iteration;
            probe.diagnostics.time = t_new;
            return probe;
        }
        previous_norm = accepted_norm;
        probe.newton_iterations = iteration + 1;
        probe.diagnostics.iteration = iteration;
    }
    if (!converged) {
        probe.status = SolveStatus::newton_failure;
        probe.diagnostics.status = probe.status;
        probe.diagnostics.message = "BDF Newton iteration limit";
        probe.diagnostics.normalized_residual = previous_norm;
        probe.diagnostics.time = t_new;
        return probe;
    }

    Real allowed_error =
        event_specs_.empty() ? static_cast<Real>(1)
                             : options_.error_limit_with_events;
    if (roundoff_step_ > 0 && h <= roundoff_step_) {
        allowed_error = std::max(allowed_error, options_.error_roundoff_floor);
    }
    Real error_norm = 0;
    for (Size i = 0; i < n_; ++i) {
        const Real scale =
            options_.absolute_tolerance +
            options_.relative_tolerance *
                std::max(std::abs(trial_y_[i]), std::abs(predicted_[i]));
        const Real difference = std::abs(trial_y_[i] - predicted_[i]);
        const Real roundoff = static_cast<Real>(128) *
                              std::numeric_limits<Real>::epsilon() *
                              std::max(static_cast<Real>(1),
                                       std::max(std::abs(trial_y_[i]),
                                                std::abs(predicted_[i])));
        const Real normalized =
            std::max(static_cast<Real>(0), difference - roundoff) / scale;
        if (normalized > error_norm) error_norm = normalized;
    }
    probe.error_norm = error_norm;
    probe.raw_residual = raw_max(residual_.data());
    probe.normalized_residual = residual_norm(
        residual_.data(), trial_y_.data(), trial_yp_.data());
    if (!detail::finite_value(probe.error_norm) ||
        probe.error_norm > allowed_error) {
        probe.accepted = false;
        probe.status = SolveStatus::ok;
        return probe;
    }

    std::copy(trial_y_.begin(), trial_y_.end(), y_out);
    std::copy(trial_yp_.begin(), trial_yp_.end(), yp_out);
    dense_count_ = std::min(
        history_capacity_,
        std::min(history_count + 1, order + 2));
    dense_t_[0] = t_new;
    std::copy(trial_y_.begin(), trial_y_.end(), dense_y_.begin());
    for (Size j = 1; j < dense_count_; ++j) {
        dense_t_[j] = history_t_[j - 1];
        std::copy(history_y_.begin() + static_cast<std::ptrdiff_t>((j - 1) * n_),
                  history_y_.begin() + static_cast<std::ptrdiff_t>(j * n_),
                  dense_y_.begin() + static_cast<std::ptrdiff_t>(j * n_));
    }
    probe.accepted = true;
    probe.status = SolveStatus::ok;
    return probe;
}

inline bool Integrator::event_crosses(
    Real left, Real right, EventDirection direction) const noexcept {
    if (left == 0 || right == 0) return false;
    switch (direction) {
    case EventDirection::any:
        return (left < 0 && right > 0) || (left > 0 && right < 0);
    case EventDirection::rising:
        return left < 0 && right > 0;
    case EventDirection::falling:
        return left > 0 && right < 0;
    }
    return false;
}

inline Real Integrator::event_closure(Real a, Real b, Real) const noexcept {
    const Real scale = std::max(static_cast<Real>(1),
                                std::max(std::abs(a), std::abs(b)));
    return options_.event_time_tolerance +
           options_.event_time_relative_tolerance * scale;
}

inline bool Integrator::root_value_at(
    Real t, Size event_index, Real& value, Diagnostics& diagnostics) {
    if (!evaluate_dense(t, root_y_.data())) {
        diagnostics.status = SolveStatus::newton_failure;
        diagnostics.message = "dense event interpolation failed";
        diagnostics.time = t;
        return false;
    }
    if (!evaluate_events(t, root_y_.data(), root_event_values_.data(),
                         diagnostics)) {
        return false;
    }
    value = root_event_values_[event_index];
    return true;
}

inline bool Integrator::find_root(
    Real left, Real right, Real g_left, Real g_right, Size event_index,
    Real& root, Real& root_value, Diagnostics& diagnostics) {
    if (!detail::finite_value(g_left) || !detail::finite_value(g_right)) {
        diagnostics.status = SolveStatus::non_finite_callback;
        diagnostics.message = "event bracket contains a non-finite value";
        diagnostics.time = left;
        return false;
    }
    if (g_left == 0) {
        root = left;
        root_value = 0;
        return true;
    }
    if (g_right == 0) {
        root = right;
        root_value = 0;
        return true;
    }
    if (event_crosses(g_left, g_right, event_specs_[event_index].direction) == false) {
        return false;
    }

    Real a = left;
    Real b = right;
    Real fa = g_left;
    Real fb = g_right;
    for (Size iteration = 0; iteration < 128; ++iteration) {
        if (std::abs(b - a) <= event_closure(a, b, b)) {
            root = (a + b) * static_cast<Real>(0.5);
            if (!root_value_at(root, event_index, root_value, diagnostics)) {
                return false;
            }
            return true;
        }
        Real candidate = a - fa * (b - a) / (fb - fa);
        const Real width = b - a;
        if (!detail::finite_value(candidate) ||
            candidate <= a + static_cast<Real>(0.1) * width ||
            candidate >= b - static_cast<Real>(0.1) * width) {
            candidate = a + static_cast<Real>(0.5) * width;
        }
        Real fc = 0;
        if (!root_value_at(candidate, event_index, fc, diagnostics)) return false;
        if (fc == 0) {
            root = candidate;
            root_value = 0;
            return true;
        }
        if ((fa < 0 && fc > 0) || (fa > 0 && fc < 0) || fa == 0) {
            b = candidate;
            fb = fc;
        } else {
            a = candidate;
            fa = fc;
        }
    }
    root = (a + b) * static_cast<Real>(0.5);
    return root_value_at(root, event_index, root_value, diagnostics);
}

inline bool Integrator::scan_and_locate_event(
    Real t_left, Real t_right, Size& event_index, Real& event_time,
    Real& indicator_before, Real& indicator_after, bool& rising,
    Diagnostics& diagnostics) {
    if (event_specs_.empty()) return false;
    if (dense_count_ == 0) {
        diagnostics.status = SolveStatus::newton_failure;
        diagnostics.message = "dense output was not prepared";
        diagnostics.time = t_left;
        return false;
    }

    for (Size point = 0; point < scan_points_; ++point) {
        Real t = 0;
        if (point == 0) {
            t = t_left;
            std::copy(event_previous_.begin(), event_previous_.end(),
                      event_scan_.begin());
            continue;
        }
        const Real fraction =
            static_cast<Real>(point) /
            static_cast<Real>(options_.event_scan_intervals);
        t = t_left + fraction * (t_right - t_left);
        if (!evaluate_dense(t, scan_state_.data())) {
            diagnostics.status = SolveStatus::newton_failure;
            diagnostics.message = "dense event scan interpolation failed";
            diagnostics.time = t;
            return false;
        }
        if (!evaluate_events(t, scan_state_.data(), event_current_.data(),
                             diagnostics)) {
            return false;
        }
        std::copy(event_current_.begin(), event_current_.end(),
                  event_scan_.begin() +
                      static_cast<std::ptrdiff_t>(point * event_specs_.size()));
    }

    bool found = false;
    Real best_time = infinity;
    Size best_index = npos;
    Real best_before = 0;
    bool best_rising = false;
    for (Size e = 0; e < event_specs_.size(); ++e) {
        Real maximum_magnitude = 0;
        for (Size point = 0; point < scan_points_; ++point) {
            maximum_magnitude =
                std::max(maximum_magnitude,
                         std::abs(event_scan_[point * event_specs_.size() + e]));
        }
        const Real zero_band =
            options_.event_zero_tolerance * std::max(static_cast<Real>(1), maximum_magnitude);
        bool armed = event_armed_[e] != 0;
        Real last_value = 0;
        Size last_point = npos;
        for (Size point = 0; point < scan_points_; ++point) {
            const Real value =
                event_scan_[point * event_specs_.size() + e];
            if (!armed) {
                if ((event_rearm_sign_[e] > 0 && value > zero_band) ||
                    (event_rearm_sign_[e] < 0 && value < -zero_band)) {
                    armed = true;
                    last_value = value;
                    last_point = point;
                }
                continue;
            }
            if (value == 0) continue;
            if (last_point != npos) {
                const bool crosses = event_crosses(
                    last_value, value, event_specs_[e].direction);
                if (crosses) {
                    const Real left_time =
                        t_left + static_cast<Real>(last_point) /
                                      static_cast<Real>(options_.event_scan_intervals) *
                                      (t_right - t_left);
                    const Real right_time =
                        t_left + static_cast<Real>(point) /
                                      static_cast<Real>(options_.event_scan_intervals) *
                                      (t_right - t_left);
                    Real candidate_root = 0;
                    Real candidate_value = 0;
                    if (!find_root(left_time, right_time, last_value, value,
                                   e, candidate_root, candidate_value,
                                   diagnostics)) {
                        return false;
                    }
                    const Real closure =
                        event_closure(candidate_root, candidate_root, candidate_root);
                    if (std::isfinite(event_last_time_[e]) &&
                        std::abs(candidate_root - event_last_time_[e]) <= closure) {
                        break;
                    }
                    if (candidate_root < best_time) {
                        best_time = candidate_root;
                        best_index = e;
                        best_before = candidate_value;
                        best_rising = last_value < 0 && value > 0;
                        found = true;
                    }
                    break;
                }
            }
            last_value = value;
            last_point = point;
        }
    }
    if (!found) return false;
    event_index = best_index;
    event_time = best_time;
    indicator_before = best_before;
    indicator_after = 0;
    rising = best_rising;
    return true;
}

inline void Integrator::refresh_event_values(
    Real t, const Real* y, Diagnostics& diagnostics, SolveStatus& status) {
    if (event_specs_.empty()) return;
    if (!evaluate_events(t, y, event_previous_.data(), diagnostics)) {
        status = diagnostics.status;
    }
}

inline void Integrator::shift_history(
    Real t_new, const Real* y_new, const Real* yp_new) noexcept {
    const Size keep = std::min(history_capacity_, history_capacity_);
    (void)keep;
    if (history_capacity_ == 1) {
        history_t_[0] = t_new;
        std::copy(y_new, y_new + n_, history_y_.begin());
        std::copy(yp_new, yp_new + n_, history_yp_.begin());
        return;
    }
    for (Size i = history_capacity_ - 1; i > 0; --i) {
        history_t_[i] = history_t_[i - 1];
        std::copy(history_y_.begin() + static_cast<std::ptrdiff_t>((i - 1) * n_),
                  history_y_.begin() + static_cast<std::ptrdiff_t>(i * n_),
                  history_y_.begin() + static_cast<std::ptrdiff_t>(i * n_));
        std::copy(history_yp_.begin() + static_cast<std::ptrdiff_t>((i - 1) * n_),
                  history_yp_.begin() + static_cast<std::ptrdiff_t>(i * n_),
                  history_yp_.begin() + static_cast<std::ptrdiff_t>(i * n_));
    }
    history_t_[0] = t_new;
    std::copy(y_new, y_new + n_, history_y_.begin());
    std::copy(yp_new, yp_new + n_, history_yp_.begin());
}

inline void Integrator::restart_history(
    Real t, const Real* y, const Real* yp) noexcept {
    history_t_[0] = t;
    std::copy(y, y + n_, history_y_.begin());
    std::copy(yp, yp + n_, history_yp_.begin());
}

inline void Integrator::set_failure(
    IntegrationResult& result, SolveStatus status,
    const Diagnostics& diagnostics) const noexcept {
    result.status = status;
    result.diagnostics = diagnostics;
    result.diagnostics.status = status;
}

inline SolveStatus Integrator::make_consistent(
    Real t, const Real* y0, const Real* yp0, Real* y_out, Real* yp_out) {
    last_result_ = {};
    if (!configured_ || !y0) {
        last_result_.status = SolveStatus::invalid_configuration;
        return last_result_.status;
    }
    if (!detail::finite_value(t)) {
        last_result_.status = SolveStatus::non_finite_input;
        return last_result_.status;
    }
    std::copy(y0, y0 + n_, y_.begin());
    if (yp0) {
        std::copy(yp0, yp0 + n_, yp_.begin());
    } else {
        std::fill(yp_.begin(), yp_.end(), static_cast<Real>(0));
    }
    if (!all_finite(y_.data(), n_) ||
        !all_finite(yp_.data(), n_)) {
        last_result_.status = SolveStatus::non_finite_input;
        last_result_.diagnostics.status = last_result_.status;
        last_result_.diagnostics.message = "initial state is non-finite";
        return last_result_.status;
    }

    SolveStatus failure = SolveStatus::initialization_failure;
    Diagnostics diagnostics;
    if (!solve_projection(t, y_.data(), yp_.data(), npos, failure, diagnostics)) {
        last_result_.status = failure;
        last_result_.diagnostics = diagnostics;
        return failure;
    }
    if (y_out) std::copy(y_.begin(), y_.end(), y_out);
    if (yp_out) std::copy(yp_.begin(), yp_.end(), yp_out);
    last_result_.status = SolveStatus::ok;
    return last_result_.status;
}

inline IntegrationResult Integrator::integrate(
    Real t0, const Real* y0, const Real* yp0,
    Real t_end, Real* y_out, Real* yp_out) {
    IntegrationResult result;
    result.event_records = event_records_.data();
    result.t = t0;
    last_result_ = result;
    event_count_total_ = 0;
    dense_count_ = 0;

    if (!configured_ || !y0) {
        result.status = SolveStatus::invalid_configuration;
        result.diagnostics.message = "integrator is not configured or y0 is null";
        last_result_ = result;
        return result;
    }
    if (!detail::finite_value(t0) || !detail::finite_value(t_end) ||
        !detail::finite_value(t_end - t0)) {
        result.status = SolveStatus::non_finite_input;
        result.diagnostics.message = "integration time is non-finite";
        result.diagnostics.status = result.status;
        last_result_ = result;
        return result;
    }
    if (t_end < t0) {
        result.status = SolveStatus::invalid_configuration;
        result.diagnostics.message = "backward integration is not supported";
        result.diagnostics.status = result.status;
        last_result_ = result;
        return result;
    }

    std::copy(y0, y0 + n_, y_.begin());
    if (yp0) {
        std::copy(yp0, yp0 + n_, yp_.begin());
    } else {
        std::fill(yp_.begin(), yp_.end(), static_cast<Real>(0));
    }
    if (!all_finite(y_.data(), n_) || !all_finite(yp_.data(), n_)) {
        result.status = SolveStatus::non_finite_input;
        result.diagnostics.message = "initial state is non-finite";
        result.diagnostics.status = result.status;
        last_result_ = result;
        return result;
    }

    Diagnostics diagnostics;
    if (options_.project_initial_state) {
        SolveStatus failure = SolveStatus::initialization_failure;
        if (!solve_projection(t0, y_.data(), yp_.data(), npos, failure,
                              diagnostics)) {
            result.status = failure == SolveStatus::initialization_failure
                                ? SolveStatus::initialization_failure
                                : failure;
            result.diagnostics = diagnostics;
            result.diagnostics.status = result.status;
            result.t = t0;
            last_result_ = result;
            return result;
        }
    }
    {
        Diagnostics initial_diag;
        if (!evaluate_residual(t0, y_.data(), yp_.data(), residual_.data(),
                               initial_diag)) {
            result.status = initial_diag.status;
            result.diagnostics = initial_diag;
            result.t = t0;
            last_result_ = result;
            return result;
        }
        result.max_absolute_residual = std::max(result.max_absolute_residual,
                                                raw_max(residual_.data()));
        result.max_normalized_residual = std::max(
            result.max_normalized_residual,
            residual_norm(residual_.data(), y_.data(), yp_.data()));
    }

    if (!event_specs_.empty()) {
        Diagnostics event_diag;
        std::fill(event_armed_.begin(), event_armed_.end(),
                  static_cast<std::uint8_t>(1));
        std::fill(event_rearm_sign_.begin(), event_rearm_sign_.end(),
                  static_cast<std::int8_t>(0));
        std::fill(event_last_time_.begin(), event_last_time_.end(), -infinity);
        if (!evaluate_events(t0, y_.data(), event_previous_.data(), event_diag)) {
            result.status = event_diag.status;
            result.diagnostics = event_diag;
            result.t = t0;
            last_result_ = result;
            return result;
        }
    }

    Real t = t0;
    Size history_count = 1;
    history_t_[0] = t0;
    std::copy(y_.begin(), y_.end(), history_y_.begin());
    std::copy(yp_.begin(), yp_.end(), history_yp_.begin());
    Size current_order = options_.minimum_order;

    const Real time_scale =
        std::max(static_cast<Real>(1), std::max(std::abs(t0), std::abs(t_end)));
    Real minimum_step =
        options_.minimum_step > 0
            ? options_.minimum_step
            : static_cast<Real>(64) * std::numeric_limits<Real>::epsilon() *
                  time_scale;
    if (!(minimum_step > 0)) minimum_step = std::numeric_limits<Real>::denorm_min();
    roundoff_step_ = options_.error_roundoff_step > 0
                         ? options_.error_roundoff_step
                         : static_cast<Real>(1024) * minimum_step;

    const Real span = t_end - t0;
    Real h = options_.initial_step > 0
                 ? options_.initial_step
                 : std::max(minimum_step,
                            static_cast<Real>(0.01) * std::max(span, minimum_step));
    if (options_.maximum_step > 0) h = std::min(h, options_.maximum_step);
    h = std::min(h, std::max(span, minimum_step));

    while (t < t_end) {
        if (result.attempted_steps >= options_.maximum_steps) {
            result.status = SolveStatus::step_limit;
            result.diagnostics.message = "maximum attempted step count reached";
            result.diagnostics.status = result.status;
            result.t = t;
            break;
        }

        Real remaining = t_end - t;
        if (remaining <=
            static_cast<Real>(8) * std::numeric_limits<Real>::epsilon() *
                time_scale) {
            t = t_end;
            break;
        }
        if (h > remaining) h = remaining;
        if (options_.maximum_step > 0) h = std::min(h, options_.maximum_step);
        if (!(h > 0) || !detail::finite_value(h)) {
            result.status = SolveStatus::minimum_step_underflow;
            result.diagnostics.message = "step size became non-positive";
            result.diagnostics.status = result.status;
            result.t = t;
            break;
        }
        if (h < minimum_step) {
            if (remaining <= minimum_step * static_cast<Real>(2)) {
                h = remaining;
            } else {
                result.status = SolveStatus::minimum_step_underflow;
                result.diagnostics.message = "step size fell below the configured minimum";
                result.diagnostics.status = result.status;
                result.diagnostics.time = t;
                result.t = t;
                break;
            }
        }

        Size order = std::min(current_order, history_count);
        order = std::max(options_.minimum_order, std::min(order, options_.maximum_order));
        StepProbe probe = attempt_step(t, h, order, history_count,
                                       trial_y_.data(), trial_yp_.data());
        ++result.attempted_steps;
        result.newton_iterations += probe.newton_iterations;

        if (probe.status != SolveStatus::ok) {
            if (probe.status == SolveStatus::newton_failure) {
                ++result.rejected_steps;
                current_order =
                    std::max(options_.minimum_order, current_order > 1
                                                         ? current_order - 1
                                                         : current_order);
                h *= static_cast<Real>(0.25);
                if (result.rejected_steps > options_.maximum_rejected_steps) {
                    result.status = SolveStatus::rejected_step_limit;
                    result.diagnostics.message = "too many rejected steps";
                    result.diagnostics.status = result.status;
                    result.t = t;
                    break;
                }
                continue;
            }
            result.status = probe.status;
            result.diagnostics = probe.diagnostics;
            result.diagnostics.status = probe.status;
            result.t = t;
            break;
        }

        if (!probe.accepted) {
            ++result.rejected_steps;
            Real allowed =
                event_specs_.empty() ? static_cast<Real>(1)
                                     : options_.error_limit_with_events;
            if (roundoff_step_ > 0 && h <= roundoff_step_) {
                allowed = std::max(allowed, options_.error_roundoff_floor);
            }
            Real ratio = probe.error_norm / allowed;
            if (!(ratio > 1e-12)) ratio = 1e-12;
            Real factor =
                options_.error_safety *
                std::pow(static_cast<Real>(1) / ratio,
                         static_cast<Real>(1) / static_cast<Real>(order + 1));
            factor = std::max(options_.minimum_step_factor,
                              std::min(static_cast<Real>(0.9), factor));
            if (order > options_.minimum_order && factor < static_cast<Real>(0.5)) {
                current_order = order - 1;
            }
            h *= factor;
            if (result.rejected_steps > options_.maximum_rejected_steps) {
                result.status = SolveStatus::rejected_step_limit;
                result.diagnostics.message = "too many rejected steps";
                result.diagnostics.status = result.status;
                result.t = t;
                break;
            }
            continue;
        }

        const Real t_new = t + h;
        bool reset_occurred = false;
        if (!event_specs_.empty()) {
            Diagnostics event_diagnostics;
            Size event_index = npos;
            Real event_time = 0;
            Real indicator_before = 0;
            Real indicator_after = 0;
            bool rising = false;
            const bool event_found = scan_and_locate_event(
                t, t_new, event_index, event_time, indicator_before,
                indicator_after, rising, event_diagnostics);
            if (event_found) {
                if (event_count_total_ >= event_records_.size()) {
                    result.status = SolveStatus::event_limit;
                    result.diagnostics.message = "maximum event record count reached";
                    result.diagnostics.status = result.status;
                    result.t = t;
                    break;
                }
                if (!evaluate_dense(event_time, trial_y_.data())) {
                    result.status = SolveStatus::newton_failure;
                    result.diagnostics.message = "failed to interpolate event state";
                    result.diagnostics.status = result.status;
                    result.diagnostics.time = event_time;
                    result.t = t;
                    break;
                }
                SolveStatus failure = SolveStatus::reset_failure;
                Diagnostics reset_diagnostics;
                if (!apply_reset(event_time, event_index, failure,
                                 reset_diagnostics)) {
                    result.status =
                        (failure == SolveStatus::callback_failure ||
                         failure == SolveStatus::non_finite_callback ||
                         failure == SolveStatus::singular_jacobian)
                            ? failure
                            : SolveStatus::reset_failure;
                    result.diagnostics = reset_diagnostics;
                    result.diagnostics.status = result.status;
                    result.t = t;
                    break;
                }

                t = event_time;
                std::copy(trial_y_.begin(), trial_y_.end(), y_.begin());
                std::copy(trial_yp_.begin(), trial_yp_.end(), yp_.begin());
                restart_history(t, y_.data(), yp_.data());
                history_count = 1;
                current_order = options_.minimum_order;
                event_last_time_[event_index] = event_time;
                event_armed_[event_index] = 0;
                event_rearm_sign_[event_index] =
                    rising ? static_cast<std::int8_t>(-1)
                           : static_cast<std::int8_t>(1);

                Diagnostics refresh_diagnostics;
                SolveStatus refresh_status = SolveStatus::ok;
                refresh_event_values(t, y_.data(), refresh_diagnostics,
                                     refresh_status);
                if (refresh_status != SolveStatus::ok) {
                    result.status = refresh_status;
                    result.diagnostics = refresh_diagnostics;
                    result.t = t;
                    break;
                }
                indicator_after = event_previous_[event_index];
                EventRecord record;
                record.time = event_time;
                record.indicator_before = indicator_before;
                record.indicator_after = indicator_after;
                record.indicator_index = event_index;
                record.sequence = event_count_total_;
                record.terminal = event_specs_[event_index].terminal;
                event_records_[event_count_total_++] = record;
                result.events = event_count_total_;
                result.t = t;

                {
                    Diagnostics residual_diagnostics;
                    if (evaluate_residual(t, y_.data(), yp_.data(),
                                          residual_.data(),
                                          residual_diagnostics)) {
                        result.max_absolute_residual =
                            std::max(result.max_absolute_residual,
                                     raw_max(residual_.data()));
                        result.max_normalized_residual =
                            std::max(result.max_normalized_residual,
                                     residual_norm(residual_.data(), y_.data(),
                                                   yp_.data()));
                    }
                }

                if (record.terminal) {
                    result.status = SolveStatus::terminal_event;
                    result.diagnostics.status = result.status;
                    result.t = t;
                    break;
                }
                h = std::max(minimum_step, h * static_cast<Real>(0.5));
                if (options_.maximum_step > 0) h = std::min(h, options_.maximum_step);
                reset_occurred = true;
            } else if (event_diagnostics.status != SolveStatus::ok) {
                result.status = event_diagnostics.status;
                result.diagnostics = event_diagnostics;
                result.t = t;
                break;
            }
        }

        if (reset_occurred) continue;

        t = t_new;
        std::copy(trial_y_.begin(), trial_y_.end(), y_.begin());
        std::copy(trial_yp_.begin(), trial_yp_.end(), yp_.begin());
        shift_history(t, y_.data(), yp_.data());
        history_count = std::min(history_capacity_, history_count + 1);
        ++result.accepted_steps;
        result.last_step = h;
        result.t = t;
        result.max_absolute_residual =
            std::max(result.max_absolute_residual, probe.raw_residual);
        result.max_normalized_residual =
            std::max(result.max_normalized_residual, probe.normalized_residual);

        Real allowed =
            event_specs_.empty() ? static_cast<Real>(1)
                                 : options_.error_limit_with_events;
        if (roundoff_step_ > 0 && h <= roundoff_step_) {
            allowed = std::max(allowed, options_.error_roundoff_floor);
        }
        Real ratio = probe.error_norm / allowed;
        if (!(ratio > 1e-12)) ratio = 1e-12;
        Real factor =
            options_.error_safety *
            std::pow(static_cast<Real>(1) / ratio,
                     static_cast<Real>(1) / static_cast<Real>(order + 1));
        const Real growth_cap = std::min(
            options_.maximum_step_factor,
            static_cast<Real>(1) + static_cast<Real>(1) / static_cast<Real>(order));
        factor = std::max(static_cast<Real>(1), std::min(factor, growth_cap));
        h *= factor;
        if (options_.maximum_step > 0) h = std::min(h, options_.maximum_step);

        if (current_order < options_.maximum_order &&
            history_count >= current_order + 1) {
            current_order = std::min(options_.maximum_order, current_order + 1);
        }
    }

    if (t >= t_end) {
        t = t_end;
        if (result.status == SolveStatus::invalid_configuration ||
            result.status == SolveStatus::ok) {
            result.status = SolveStatus::reached_final_time;
            result.diagnostics.status = result.status;
            result.diagnostics.message = "";
        }
    }
    if (result.status == SolveStatus::invalid_configuration) {
        result.status = SolveStatus::reached_final_time;
        result.diagnostics.status = result.status;
    }
    result.t = t;
    result.event_records = event_records_.data();
    if (y_out) std::copy(y_.begin(), y_.end(), y_out);
    if (yp_out) std::copy(yp_.begin(), yp_.end(), yp_out);
    last_result_ = result;
    return result;
}

}  // namespace gsb::dae

#endif
