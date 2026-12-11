#ifndef SPARSE_PRESOLVE_PRESOLVE_HPP
#define SPARSE_PRESOLVE_PRESOLVE_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sparse_presolve {

using Index = std::uint32_t;
using Offset = std::uint64_t;

inline constexpr double kInf = std::numeric_limits<double>::infinity();

// Compressed sparse row matrix.  Column indices inside each row are sorted and
// unique after Matrix::from_triplets() or Matrix::normalized().
struct Matrix {
    Index rows = 0;
    Index cols = 0;
    std::vector<Offset> row_ptr;
    std::vector<Index> col_ind;
    std::vector<double> value;

    Matrix() = default;
    Matrix(Index rows, Index cols, std::vector<Offset> row_ptr,
           std::vector<Index> col_ind, std::vector<double> value);

    [[nodiscard]] Offset nnz() const { return static_cast<Offset>(col_ind.size()); }
    [[nodiscard]] bool structurally_valid(std::string* why = nullptr) const;

    // Builds a CSR matrix from coordinate triplets.  Duplicate entries are
    // summed, zeros are dropped, and each row is sorted by column.
    static Matrix from_triplets(Index rows, Index cols,
                                const std::vector<Index>& row_ind,
                                const std::vector<Index>& col_ind,
                                const std::vector<double>& value);

    // Returns a validated, sorted, duplicate-free copy.
    [[nodiscard]] Matrix normalized(std::string* why = nullptr) const;
};

enum class RowSense { LessEqual, GreaterEqual, Equal };

// Linear program:
//     minimize or maximize objective^T x + objective_offset
//     row_lower <= A x <= row_upper
//     col_lower <= x <= col_upper
// Infinite bounds are represented by +/- kInf.
struct Model {
    Matrix A;
    std::vector<double> row_lower;
    std::vector<double> row_upper;
    std::vector<double> col_lower;
    std::vector<double> col_upper;
    std::vector<double> objective;
    double objective_offset = 0.0;
    bool minimize = true;

    // Convenience constructor for one-sided/equality rows.
    static Model from_rows(Index rows, Index cols,
                           const std::vector<Index>& row_ind,
                           const std::vector<Index>& col_ind,
                           const std::vector<double>& value,
                           const std::vector<RowSense>& sense,
                           const std::vector<double>& rhs,
                           const std::vector<double>& col_lower,
                           const std::vector<double>& col_upper,
                           const std::vector<double>& objective,
                           bool minimize = true);
};

using SparseLp = Model;

enum class Status {
    Reduced,      // A non-trivial reduced model is available.
    Optimal,      // Presolve proved optimality and removed every variable.
    Infeasible,   // A certificate/contradiction was found.
    Unbounded,    // An improving ray was constructed.
    InvalidInput  // Malformed matrix or non-finite input.
};

[[nodiscard]] const char* to_string(Status status) noexcept;

struct Options {
    // Absolute feasibility tolerance used by conservative reduction rules.
    // The final validation reports raw violations as well.
    double feasibility_tolerance = 1e-12;

    // Exact power-of-two row scaling improves the conditioning of badly
    // scaled rows without changing the feasible set.
    bool row_scaling = true;

    // Tighten variable bounds from matrix rows and remove rows implied by the
    // current variable bounds.
    bool bound_tightening = true;
    bool remove_redundant_rows = true;

    // Fixed columns and columns with no active matrix entries are removed.
    bool remove_fixed_columns = true;
    bool remove_empty_columns = true;

    // Certify coupled equality systems with a bounded sparse elimination
    // pass.  It never guesses: the pass aborts safely if its work limit is hit.
    bool detect_coupled_equalities = true;

    // Safety valve for pathological input.  Reductions normally converge in
    // a handful of queue events.
    std::size_t max_passes = 64;
};

struct Stats {
    Offset input_rows = 0;
    Offset input_cols = 0;
    Offset input_nnz = 0;
    Offset output_rows = 0;
    Offset output_cols = 0;
    Offset output_nnz = 0;
    std::uint64_t fixed_columns = 0;
    std::uint64_t empty_columns = 0;
    std::uint64_t free_columns = 0;
    std::uint64_t singleton_rows = 0;
    std::uint64_t redundant_rows = 0;
    std::uint64_t empty_rows = 0;
    std::uint64_t bound_tightenings = 0;
};

struct PostsolveResult {
    bool valid_input = false;
    std::vector<double> x;
    double objective = 0.0;
    double max_absolute_row_violation = 0.0;
    double max_relative_row_violation = 0.0;
    double max_bound_violation = 0.0;

    [[nodiscard]] bool feasible(double tolerance = 1e-9) const
    {
        return valid_input && max_absolute_row_violation <= tolerance &&
               max_bound_violation <= tolerance;
    }
};

struct PostsolvePlan;

struct Result {
    Status status = Status::InvalidInput;
    Model reduced;
    // reduced row/column i came from original row/column row_map[i]/col_map[i].
    std::vector<Index> row_map;
    std::vector<Index> col_map;
    // objective_original = objective_reduced + objective_offset
    double objective_offset = 0.0;
    Stats stats;
    std::optional<Index> witness_row;
    std::optional<Index> witness_col;
    std::optional<Index> unbounded_column;
    std::vector<double> unbounded_ray;
    std::string message;
    std::shared_ptr<const PostsolvePlan> postsolve_plan;

    [[nodiscard]] bool has_reduced_model() const
    {
        return status == Status::Reduced || status == Status::Optimal;
    }

    // Maps a solution in reduced column order back to the original column
    // order, fills all eliminated variables, and checks the ORIGINAL model.
    [[nodiscard]] PostsolveResult postsolve(
        const std::vector<double>& reduced_x) const;
};

class Presolver {
public:
    explicit Presolver(Options options = {});

    [[nodiscard]] Result run(const Model& model) const;
    [[nodiscard]] Result presolve(const Model& model) const { return run(model); }

    [[nodiscard]] const Options& options() const noexcept { return options_; }

private:
    Options options_;
};

[[nodiscard]] Result presolve(const Model& model, Options options = {});

}  // namespace sparse_presolve

#endif
