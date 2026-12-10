#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace lpsens {

using Index = std::int32_t;

// A sparse matrix in compressed sparse column (CSC) or row (CSR) form.
//
// CSC: outer has size (cols + 1), inner contains row indices.
// CSR: outer has size (rows + 1), inner contains column indices.
struct SparseMatrix {
    enum class Storage { Csc, Csr };

    Index rows = 0;
    Index cols = 0;
    Storage storage = Storage::Csc;
    std::vector<Index> outer;
    std::vector<Index> inner;
    std::vector<double> values;

    static SparseMatrix csc(Index rows,
                            Index cols,
                            std::vector<Index> col_ptr,
                            std::vector<Index> row_idx,
                            std::vector<double> vals);

    static SparseMatrix csr(Index rows,
                            Index cols,
                            std::vector<Index> row_ptr,
                            std::vector<Index> col_idx,
                            std::vector<double> vals);

    // Builds a canonical CSC matrix from triplets. Duplicate entries are summed.
    static SparseMatrix triplets(Index rows,
                                 Index cols,
                                 const std::vector<Index>& row_idx,
                                 const std::vector<Index>& col_idx,
                                 const std::vector<double>& vals);
};

// Standard-form LP:
//   minimize    c^T x
//   subject to  A x = b
//               lower <= x <= upper
//
// lower may contain -infinity and upper may contain +infinity. Fixed
// variables have lower == upper.
struct LPModel {
    SparseMatrix A;
    std::vector<double> b;
    std::vector<double> c;
    std::vector<double> lower;
    std::vector<double> upper;
};

enum class ErrorCode {
    DimensionMismatch,
    InvalidBasisSize,
    InvalidBasisIndex,
    DuplicateBasisIndex,
    SingularBasis,
    InvalidBounds,
    NonFiniteCoefficient,
    InvalidArgument,
    InternalError
};

class LPSensitivityError : public std::runtime_error {
public:
    LPSensitivityError(ErrorCode code, const std::string& what_arg)
        : std::runtime_error(what_arg), code_(code) {}
    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

class DimensionMismatchError : public LPSensitivityError {
public:
    explicit DimensionMismatchError(const std::string& what_arg)
        : LPSensitivityError(ErrorCode::DimensionMismatch, what_arg) {}
};

class SingularBasisError : public LPSensitivityError {
public:
    explicit SingularBasisError(const std::string& what_arg)
        : LPSensitivityError(ErrorCode::SingularBasis, what_arg) {}
};

class InvalidBoundsError : public LPSensitivityError {
public:
    explicit InvalidBoundsError(const std::string& what_arg)
        : LPSensitivityError(ErrorCode::InvalidBounds, what_arg) {}
};

class NonFiniteCoefficientError : public LPSensitivityError {
public:
    explicit NonFiniteCoefficientError(const std::string& what_arg)
        : LPSensitivityError(ErrorCode::NonFiniteCoefficient, what_arg) {}
};

enum class VariableStatus : std::int8_t {
    Basic = 0,
    AtLower = 1,
    AtUpper = 2,
    Free = 3,
    Fixed = 4
};

// Allowed interval for one coefficient while the supplied basis remains
// primal and dual feasible. Infinite endpoints are represented by +/-inf.
struct SensitivityInterval {
    double lower = -std::numeric_limits<double>::infinity();
    double upper = std::numeric_limits<double>::infinity();

    bool lower_is_infinite() const noexcept;
    bool upper_is_infinite() const noexcept;
    bool is_zero_range() const noexcept;
};

struct FeasibilityReport {
    bool primal_feasible = false;
    bool dual_feasible = false;
    bool complementary_slackness = false;
    double primal_residual_norm = 0.0;
    double dual_residual_norm = 0.0;
    double primal_violation = 0.0;
    double dual_violation = 0.0;
    double complementarity_violation = 0.0;
};

struct SolveOptions {
    // Relative pivot threshold used to declare a candidate basis singular.
    double pivot_tolerance = 1e-13;
    // Iterative refinement stops when residual <= refinement_tolerance,
    // or when no further meaningful improvement is obtained.
    double refinement_tolerance = 1e-12;
    int max_refinement_iterations = 8;
    // Tolerances used only for the feasibility/certificate report.
    double primal_tolerance = 1e-9;
    double dual_tolerance = 1e-9;
    double complementarity_tolerance = 1e-9;
    // Protect against pathological accumulated roundoff in ratio tests.
    double sensitivity_ratio_tolerance = 1e-13;
};

struct Timings {
    double validation_ms = 0.0;
    double factorization_ms = 0.0;
    double primal_ms = 0.0;
    double dual_ms = 0.0;
    double reduced_cost_ms = 0.0;
    double objective_sensitivity_ms = 0.0;
    double rhs_sensitivity_ms = 0.0;
    double total_ms = 0.0;
};

struct BasisSolution {
    // Full primal solution, dual solution, and reduced costs.
    std::vector<double> primal;          // size n
    std::vector<double> dual;            // size m
    std::vector<double> reduced_costs;   // size n

    // Basis ordered basic values and a map from variable index to basis
    // position (-1 for nonbasic variables).
    std::vector<double> basic_values;    // size m
    std::vector<Index> basis;            // size m
    std::vector<Index> basic_position;   // size n
    std::vector<VariableStatus> status;  // size n

    double objective_value = 0.0;
    FeasibilityReport feasibility;

    // Size n (objective coefficients) and size m (constraint right-hand sides).
    std::vector<SensitivityInterval> objective_ranges;
    std::vector<SensitivityInterval> rhs_ranges;

    Timings timings;
};

// Main entry point: validate the model and basis, factor the basis, compute
// the primal/dual solution with iterative refinement, build the feasibility
// certificate, and compute all objective and RHS sensitivity intervals.
BasisSolution solve_basis_with_sensitivity(const LPModel& model,
                                           const std::vector<Index>& basis,
                                           const SolveOptions& options = {});

// Convenience wrapper with the same semantics.
BasisSolution analyze_basis(const LPModel& model,
                            const std::vector<Index>& basis,
                            const SolveOptions& options = {});

// Basis-only solve (no sensitivity intervals are filled).
BasisSolution solve_basis(const LPModel& model,
                          const std::vector<Index>& basis,
                          const SolveOptions& options = {});

// 0-based basis indices. Variables not present in the basis are treated as
// nonbasic and placed at the lower or upper bound consistent with their
// reduced-cost sign.
using BasisIndex = Index;

}  // namespace lpsens

