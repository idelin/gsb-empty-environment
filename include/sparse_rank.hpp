#ifndef GSB_SPARSE_RANK_HPP
#define GSB_SPARSE_RANK_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb {
namespace rank {

// Relative numerical-rank tolerance.  A singular direction is accepted when
// its magnitude is strictly greater than `tolerance * sigma_max`.
inline constexpr double kDefaultRelativeTolerance = 1.0e-12;

enum class Status {
    ok = 0,
    invalid_dimensions,
    index_out_of_range,
    non_finite_value,
    count_mismatch,
    invalid_tolerance,
    allocation_failure,
    internal_error
};

// A triplet matrix.  Entries are one-based only at the file/CLI boundary;
// the in-memory API uses zero-based indices.
struct Matrix {
    int64_t rows = 0;
    int64_t cols = 0;
    std::vector<int64_t> row_indices;
    std::vector<int64_t> col_indices;
    std::vector<double> values;

    Matrix() = default;
    Matrix(int64_t row_count, int64_t col_count,
           std::vector<int64_t> rows_in, std::vector<int64_t> cols_in,
           std::vector<double> values_in);

    void clear();
    void reserve(std::size_t n);
    void add(int64_t row, int64_t col, double value);
    std::size_t nnz() const { return values.size(); }
};

struct Options {
    double relative_tolerance = kDefaultRelativeTolerance;
    // Dependency witnesses are useful for diagnosis.  Disable this for the
    // fastest "rank only" path.
    bool compute_dependencies = true;
    // A witness larger than this many row/column indices is replaced by a
    // verified, still-dependent superset only when such a compact witness
    // cannot be recovered.  Zero means no limit.
    std::size_t max_witness_size = 0;
    // Matrices whose dense core has at most this many entries use the
    // singular-value based reference path for exact tolerance semantics.
    std::int64_t dense_rank_limit = 250000;
    // Skip the largest-singular-value power iteration when the matrix is
    // already known to be zero or structurally rank deficient by a wide
    // margin.  The estimate is only used to scale the pivot threshold.
    bool use_power_iteration = true;
    // Upper bound on the number of live elimination entries.  Zero selects
    // an automatic bound derived from the input size.  Raise it for matrices
    // where exact fill patterns are more important than peak memory.
    std::int64_t max_fill_entries = 0;
    // Maximum live entries per row after the fill bound is activated.
    std::int64_t max_row_fill = 48;
};

struct Result {
    Status status = Status::ok;
    std::string message;

    int64_t rows = 0;
    int64_t cols = 0;
    int64_t stored_entries = 0;   // valid, coalesced nonzeros
    int64_t input_entries = 0;    // raw triplets before duplicate folding
    int64_t zero_rows = 0;
    int64_t zero_cols = 0;

    int64_t structural_rank = 0;
    int64_t numerical_rank = 0;
    int64_t structural_deficiency = 0;  // min(rows, cols) - structural_rank
    int64_t numerical_deficiency = 0;   // structural_rank - numerical_rank
    bool structurally_full_rank = false;
    bool numerically_full_rank = false;

    double relative_tolerance = 0.0;
    double max_abs_value = 0.0;
    double sigma_max_estimate = 0.0;
    double numerical_threshold = 0.0;

    // A true linear dependency: sum(coeff[i] * A[row_i, :]) ~= 0.
    std::vector<int64_t> dependent_rows;
    std::vector<double> row_coefficients;
    // A true linear dependency: sum(coeff[j] * A[:, col_j]) ~= 0.
    std::vector<int64_t> dependent_columns;
    std::vector<double> column_coefficients;

    bool ok() const { return status == Status::ok; }
};

using RankResult = Result;

const char* status_name(Status status) noexcept;

// Main entry point.  The implementation is single-threaded and never
// modifies the caller's matrix.
Result diagnose(const Matrix& matrix, double relative_tolerance,
                const Options& options = Options{});
Result diagnose(const Matrix& matrix, const Options& options);

// Short aliases used by embedding hosts.
inline Result analyze_rank(const Matrix& matrix, double relative_tolerance,
                           const Options& options = Options{}) {
    return diagnose(matrix, relative_tolerance, options);
}
inline Result rank(const Matrix& matrix, double relative_tolerance,
                   const Options& options = Options{}) {
    return diagnose(matrix, relative_tolerance, options);
}

// CSR convenience overload.  `row_ptr` has rows+1 entries; `col_ind` and
// `values` have row_ptr[rows] entries.  Duplicate coordinates are folded.
Result diagnose_csr(int64_t rows, int64_t cols,
                    const std::vector<int64_t>& row_ptr,
                    const std::vector<int64_t>& col_ind,
                    const std::vector<double>& values,
                    double relative_tolerance,
                    const Options& options = Options{});

}  // namespace rank
}  // namespace gsb

// A small C ABI for hosts that cannot include C++ headers directly.
extern "C" {

typedef struct gsb_sparse_rank_result {
    int status;
    long long rows;
    long long cols;
    long long structural_rank;
    long long numerical_rank;
    double relative_tolerance;
    const char* message;
} gsb_sparse_rank_result;

// Returns 0 on success.  Row/column arrays are zero-based.  The returned
// result and message are owned by the library and remain valid until the next
// call from the same thread.
int gsb_sparse_rank_diagnose(long long rows, long long cols,
                             const long long* row_indices,
                             const long long* col_indices,
                             const double* values, long long nnz,
                             double relative_tolerance,
                             gsb_sparse_rank_result* out);

}  // extern "C"

#endif  // GSB_SPARSE_RANK_HPP
