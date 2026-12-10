#ifndef SPARSE_DIRECT_SPARSE_DIRECT_HPP
#define SPARSE_DIRECT_SPARSE_DIRECT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sparsedirect {

enum class Status : int {
    Success = 0,
    InvalidArgument = 1,
    DimensionMismatch = 2,
    NotSymmetric = 3,
    NotPositiveDefinite = 4,
    Singular = 5,
    StructureMismatch = 6,
    NotAnalyzed = 7,
    NotFactorized = 8,
    NumericalFailure = 9,
    OutOfMemory = 10
};

const char* status_message(Status status) noexcept;

enum class StorageTriangle {
    Auto,
    Full,
    Lower,
    Upper
};

enum class Ordering {
    Natural,
    NestedDissection
};

struct Options {
    Ordering ordering = Ordering::NestedDissection;
    StorageTriangle triangle = StorageTriangle::Auto;
    int leaf_size = 128;
    double symmetry_tolerance = 1.0e-12;
    double pivot_tolerance = 1.0e-13;
    int refinement_steps = 3;
    double refinement_tolerance = 1.0e-13;
    bool keep_matrix = true;
};

struct SparseMatrix {
    int rows = 0;
    int cols = 0;
    std::vector<std::int64_t> row_ptr;
    std::vector<int> col_ind;
    std::vector<double> values;

    SparseMatrix() = default;

    SparseMatrix(int n,
                 std::vector<std::int64_t> row_offsets,
                 std::vector<int> column_indices,
                 std::vector<double> coefficients);

    int size() const noexcept { return rows; }
    std::int64_t nonzeros() const noexcept;
    void clear() noexcept;
    bool empty() const noexcept { return rows == 0; }

    static SparseMatrix fromTriplets(
        int n,
        const std::vector<int>& row_indices,
        const std::vector<int>& column_indices,
        const std::vector<double>& coefficients,
        StorageTriangle triangle = StorageTriangle::Auto);

    static SparseMatrix fromCsr(
        int n,
        const std::vector<std::int64_t>& row_offsets,
        const std::vector<int>& column_indices,
        const std::vector<double>& coefficients);
};

struct Statistics {
    std::int64_t input_nonzeros = 0;
    std::int64_t factor_nonzeros = 0;
    std::uint64_t ordering_nanoseconds = 0;
    std::uint64_t symbolic_nanoseconds = 0;
    std::uint64_t numeric_nanoseconds = 0;
    std::uint64_t solve_nanoseconds = 0;
    std::uint64_t factor_operations = 0;
    std::uint64_t update_operations = 0;
    std::uint64_t dense_factor_operations = 0;
    std::size_t factor_bytes = 0;
};

struct SupernodeInfo {
    int first_column = 0;
    int last_column = 0;
    int width = 0;
    int row_count = 0;
    std::uint32_t row_offset = 0;
    std::uint64_t value_offset = 0;
    std::uint32_t update_offset = 0;
    int parent = -1;
};

class SparseCholeskySolver {
public:
    explicit SparseCholeskySolver(Options options = {});

    Status analyze(const SparseMatrix& matrix, std::string* error = nullptr);

    Status analyze(const SparseMatrix& matrix,
                   const std::vector<int>& permutation,
                   std::string* error = nullptr);

    Status factorize(const SparseMatrix& matrix, std::string* error = nullptr);

    // Values use the same storage order as upperValues() from the analyzed
    // matrix. This path reuses both the ordering and the symbolic factor.
    Status factorize(const std::vector<double>& canonical_upper_values,
                     std::string* error = nullptr);

    Status solve(const double* rhs,
                 double* solution,
                 int rhs_count = 1,
                 int rhs_leading_dimension = 0,
                 int solution_leading_dimension = 0,
                 std::string* error = nullptr);

    Status solve(const std::vector<double>& rhs,
                 std::vector<double>& solution,
                 int rhs_count = 1,
                 std::string* error = nullptr);

    bool isAnalyzed() const noexcept { return analyzed_; }
    bool isFactorized() const noexcept { return factorized_; }
    int size() const noexcept { return n_; }

    const std::vector<int>& permutation() const noexcept { return permutation_; }
    const std::vector<int>& inversePermutation() const noexcept {
        return inverse_permutation_;
    }
    const std::vector<int>& upperRowPointers() const noexcept {
        return canonical_row_ptr_;
    }
    const std::vector<int>& upperColumnIndices() const noexcept {
        return canonical_col_;
    }
    const std::vector<double>& upperValues() const noexcept {
        return canonical_values_;
    }
    const Statistics& statistics() const noexcept { return statistics_; }

    void reset() noexcept;

private:
    Status normalize(const SparseMatrix& matrix,
                     std::string* error,
                     std::vector<std::int64_t>* out_row_ptr,
                     std::vector<int>* out_col,
                     std::vector<double>* out_values) const;
    Status buildOrdering(std::string* error);
    Status buildSymbolic(std::string* error);
    Status buildSupernodes(std::string* error);
    Status buildNumericValues(const std::vector<double>& canonical_values,
                              std::string* error);
    Status numericFactor(std::string* error);
    Status solveOne(const double* rhs,
                    double* solution,
                    bool refine,
                    std::string* error);
    void clearFactor();

    Options options_;
    int n_ = 0;

    std::vector<int> canonical_row_ptr_;
    std::vector<int> canonical_col_;
    std::vector<double> canonical_values_;

    std::vector<int> permutation_;
    std::vector<int> inverse_permutation_;

    std::vector<std::uint32_t> ordered_row_ptr_;
    std::vector<int> ordered_col_;
    std::vector<std::uint32_t> ordered_source_;

    std::vector<std::uint32_t> factor_row_ptr_;
    std::vector<std::uint8_t> factor_col_packed_;
    std::vector<float> factor_values_;
    std::vector<double> diagonal_;
    std::vector<double> row_workspace_;
    std::vector<double> solve_workspace_;

    std::vector<SupernodeInfo> supernodes_;
    std::vector<int> supernode_of_column_;
    std::vector<int> panel_rows_;
    std::vector<std::uint32_t> update_ptr_;
    std::vector<int> updates_;

    std::vector<int> elimination_tree_;
    std::vector<int> mark_;

    bool analyzed_ = false;
    bool factorized_ = false;
    Statistics statistics_;
};

using SparseDirectSolver = SparseCholeskySolver;
using Solver = SparseCholeskySolver;

}  // namespace sparsedirect

namespace sd = sparsedirect;

#endif  // SPARSE_DIRECT_SPARSE_DIRECT_HPP
