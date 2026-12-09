#ifndef GSB_PARTIAL_EIGEN_HPP
#define GSB_PARTIAL_EIGEN_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <utility>
#include <vector>

#if defined(GSB_DEBUG_SCHUR)
#include <cstdio>
#endif

#if defined(GSB_DEBUG_TIMING)
#include <chrono>
#include <cstdio>
#endif

namespace gsb {
namespace spectral {

using index_type = std::size_t;
using real_type = double;
using complex_type = std::complex<real_type>;

enum class Status : std::uint8_t {
    success = 0,
    invalid_argument,
    dimension_mismatch,
    non_finite_value,
    out_of_range_index,
    out_of_memory,
    did_not_converge,
    internal_error
};

inline const char* status_message(Status status) noexcept {
    switch (status) {
    case Status::success:
        return "success";
    case Status::invalid_argument:
        return "invalid argument";
    case Status::dimension_mismatch:
        return "matrix dimensions do not match";
    case Status::non_finite_value:
        return "matrix contains a non-finite value";
    case Status::out_of_range_index:
        return "matrix contains an out-of-range column index";
    case Status::out_of_memory:
        return "workspace allocation failed";
    case Status::did_not_converge:
        return "eigensolver did not converge";
    case Status::internal_error:
        return "internal numerical error";
    }
    return "unknown status";
}

enum class EigenSelection : std::uint8_t {
    largest_magnitude = 0,
    largest_real,
    smallest_real
};

using Selection = EigenSelection;
using Which = EigenSelection;

struct SparseMatrixView {
    std::size_t rows = 0;
    std::size_t cols = 0;
    const std::size_t* row_ptr = nullptr;
    const std::size_t* col_ind = nullptr;
    const real_type* values = nullptr;
    std::size_t nnz = 0;

    SparseMatrixView() = default;

    SparseMatrixView(std::size_t n,
                     const std::size_t* row_offsets,
                     const std::size_t* columns,
                     const real_type* entries,
                     std::size_t nonzeros) noexcept
        : rows(n), cols(n), row_ptr(row_offsets), col_ind(columns),
          values(entries), nnz(nonzeros) {}
};

struct SparseMatrix {
    std::size_t rows = 0;
    std::size_t cols = 0;
    std::vector<std::size_t> row_ptr;
    std::vector<std::size_t> col_ind;
    std::vector<real_type> values;

    SparseMatrix() = default;
    explicit SparseMatrix(std::size_t n) : rows(n), cols(n) {}

    std::size_t nnz() const noexcept { return values.size(); }

    void clear_keep_capacity() noexcept {
        row_ptr.clear();
        col_ind.clear();
        values.clear();
    }

    SparseMatrixView view() const noexcept {
        return SparseMatrixView(rows, row_ptr.data(), col_ind.data(),
                                values.data(), values.size());
    }
};

struct SolverConfig {
    std::size_t krylov_dimension = 64;
    std::size_t maximum_krylov_dimension = 128;
    std::size_t max_restarts = 8;
    std::size_t max_polish_steps = 3;
    std::size_t expansion_block = 4;
    real_type residual_tolerance = 1.0e-13;
    real_type orthogonality_tolerance = 2.0e-13;
    std::uint64_t random_seed = 0x9e3779b97f4a7c15ULL;
};

struct EigenSolution {
    std::size_t dimension = 0;
    std::size_t requested = 0;
    std::size_t schur_dimension = 0;

    std::vector<real_type> eigenvalues_real;
    std::vector<real_type> eigenvalues_imag;
    std::vector<std::uint8_t> eigenvalues_are_pair_second;
    std::vector<std::size_t> eigenvalue_block_index;

    std::vector<real_type> schur_basis;
    std::vector<real_type> schur_block;

    std::vector<real_type> right_vectors_real;
    std::vector<real_type> right_vectors_imag;

    real_type max_schur_residual = 0.0;
    real_type orthogonality_residual = 0.0;
    real_type max_eigenpair_residual = 0.0;
    bool conjugate_pairs_closed = true;
    bool converged = false;

    std::size_t num_eigenvalues() const noexcept {
        return eigenvalues_real.size();
    }

    std::size_t num_schur_columns() const noexcept { return schur_dimension; }

    complex_type eigenvalue(std::size_t i) const noexcept {
        return complex_type(eigenvalues_real[i], eigenvalues_imag[i]);
    }

    complex_type right_eigenvector_component(std::size_t which,
                                             std::size_t row) const noexcept {
        return complex_type(right_vectors_real[row + which * dimension],
                            right_vectors_imag[row + which * dimension]);
    }

    real_type schur_q(std::size_t row, std::size_t col) const noexcept {
        return schur_basis[row + col * dimension];
    }

    real_type schur_t(std::size_t row, std::size_t col) const noexcept {
        return schur_block[row + col * schur_dimension];
    }

    void clear_keep_capacity() noexcept {
        dimension = 0;
        requested = 0;
        schur_dimension = 0;
        eigenvalues_real.clear();
        eigenvalues_imag.clear();
        eigenvalues_are_pair_second.clear();
        eigenvalue_block_index.clear();
        schur_basis.clear();
        schur_block.clear();
        right_vectors_real.clear();
        right_vectors_imag.clear();
        max_schur_residual = 0.0;
        orthogonality_residual = 0.0;
        max_eigenpair_residual = 0.0;
        conjugate_pairs_closed = true;
        converged = false;
    }

    void reserve(std::size_t n, std::size_t k) {
        if (n == 0 || k == 0) {
            return;
        }
        eigenvalues_real.reserve(k);
        eigenvalues_imag.reserve(k);
        eigenvalues_are_pair_second.reserve(k);
        eigenvalue_block_index.reserve(k);
        schur_basis.reserve(n * k);
        schur_block.reserve(k * k);
        right_vectors_real.reserve(n * k);
        right_vectors_imag.reserve(n * k);
    }
};

using EigenResult = EigenSolution;
using Result = EigenSolution;

namespace detail {

struct DenseWorkspace;
struct SolverWorkspace;

Status validate(const SparseMatrixView& matrix) noexcept;
real_type frobenius_norm(const SparseMatrixView& matrix) noexcept;
real_type max_row_abs_sum(const SparseMatrixView& matrix) noexcept;
void matrix_vector(const SparseMatrixView& matrix,
                   const real_type* x,
                   real_type* y,
                   std::size_t count) noexcept;

} // namespace detail

class PartialEigensolver {
public:
    PartialEigensolver() = default;
    explicit PartialEigensolver(SolverConfig config);
    PartialEigensolver(std::size_t max_dimension,
                       std::size_t max_eigenvalues,
                       std::size_t krylov_dimension = 0,
                       SolverConfig config = SolverConfig{});
    ~PartialEigensolver();

    PartialEigensolver(const PartialEigensolver&) = delete;
    PartialEigensolver& operator=(const PartialEigensolver&) = delete;
    PartialEigensolver(PartialEigensolver&&) noexcept;
    PartialEigensolver& operator=(PartialEigensolver&&) noexcept;

    void configure(SolverConfig config) noexcept;
    const SolverConfig& config() const noexcept { return config_; }

    bool reserve(std::size_t max_dimension,
                 std::size_t max_eigenvalues,
                 std::size_t krylov_dimension = 0) noexcept;

    std::size_t reserved_dimension() const noexcept;
    std::size_t reserved_eigenvalues() const noexcept;
    std::size_t reserved_krylov_dimension() const noexcept;

    bool solve_into(const SparseMatrixView& matrix,
                    EigenSelection selection,
                    std::size_t count,
                    EigenSolution& out,
                    Status* status = nullptr) noexcept;

    bool solve(const SparseMatrix& matrix,
               EigenSelection selection,
               std::size_t count,
               EigenSolution& out,
               Status* status = nullptr) noexcept {
        return solve_into(matrix.view(), selection, count, out, status);
    }

    const EigenSolution& solve(const SparseMatrixView& matrix,
                               EigenSelection selection,
                               std::size_t count = 16);
    const EigenSolution& solve(const SparseMatrix& matrix,
                               EigenSelection selection,
                               std::size_t count = 16) {
        return solve(matrix.view(), selection, count);
    }

    EigenSolution compute(const SparseMatrixView& matrix,
                          EigenSelection selection,
                          std::size_t count = 16);
    EigenSolution compute(const SparseMatrix& matrix,
                          EigenSelection selection,
                          std::size_t count = 16) {
        return compute(matrix.view(), selection, count);
    }

    const EigenSolution& last_solution() const noexcept { return solution_; }
    Status last_status() const noexcept { return last_status_; }
    const char* last_status_message() const noexcept {
        return status_message(last_status_);
    }

private:
    friend struct detail::SolverWorkspace;

    Status solve_impl(const SparseMatrixView& matrix,
                      EigenSelection selection,
                      std::size_t count,
                      EigenSolution& out) noexcept;

    SolverConfig config_{};
    detail::SolverWorkspace* workspace_ = nullptr;
    EigenSolution solution_{};
    Status last_status_ = Status::success;
};

using SparseEigensolver = PartialEigensolver;
using EigenSolver = PartialEigensolver;
using Solver = PartialEigensolver;

namespace detail {

constexpr real_type machine_epsilon =
    std::numeric_limits<real_type>::epsilon();
constexpr real_type tiny_value = std::numeric_limits<real_type>::min();

inline bool finite_number(real_type value) noexcept {
    return std::isfinite(value);
}

inline Status validate(const SparseMatrixView& matrix) noexcept {
    if (matrix.rows == 0 && matrix.cols == 0) {
        return Status::success;
    }
    if (matrix.rows != matrix.cols) {
        return Status::dimension_mismatch;
    }
    if (matrix.row_ptr == nullptr || matrix.col_ind == nullptr ||
        matrix.values == nullptr) {
        return Status::invalid_argument;
    }
    if (matrix.row_ptr[0] != 0 || matrix.row_ptr[matrix.rows] != matrix.nnz) {
        return Status::invalid_argument;
    }
    for (std::size_t i = 0; i < matrix.rows; ++i) {
        if (matrix.row_ptr[i] > matrix.row_ptr[i + 1]) {
            return Status::invalid_argument;
        }
    }
    for (std::size_t i = 0; i < matrix.nnz; ++i) {
        if (matrix.col_ind[i] >= matrix.cols) {
            return Status::out_of_range_index;
        }
        if (!finite_number(matrix.values[i])) {
            return Status::non_finite_value;
        }
    }
    return Status::success;
}

inline real_type frobenius_norm(const SparseMatrixView& matrix) noexcept {
    real_type scale = 0.0;
    real_type sumsq = 1.0;
    for (std::size_t i = 0; i < matrix.nnz; ++i) {
        const real_type value = matrix.values[i];
        real_type magnitude = std::abs(value);
        if (magnitude != 0.0) {
            if (scale < magnitude) {
                const real_type ratio = scale / magnitude;
                sumsq = 1.0 + sumsq * ratio * ratio;
                scale = magnitude;
            } else {
                const real_type ratio = magnitude / scale;
                sumsq += ratio * ratio;
            }
        }
    }
    if (scale == 0.0) {
        return 0.0;
    }
    return scale * std::sqrt(sumsq);
}

inline real_type max_row_abs_sum(const SparseMatrixView& matrix) noexcept {
    real_type maximum = 0.0;
    for (std::size_t row = 0; row < matrix.rows; ++row) {
        real_type sum = 0.0;
        for (std::size_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1]; ++p) {
            sum += std::abs(matrix.values[p]);
        }
        maximum = std::max(maximum, sum);
    }
    return maximum;
}

inline void matrix_vector(const SparseMatrixView& matrix,
                          const real_type* x,
                          real_type* y,
                          std::size_t count) noexcept {
    for (std::size_t column = 0; column < count; ++column) {
        const real_type* xc = x + column * matrix.cols;
        real_type* yc = y + column * matrix.rows;
        for (std::size_t row = 0; row < matrix.rows; ++row) {
            real_type sum = 0.0;
            const std::size_t begin = matrix.row_ptr[row];
            const std::size_t end = matrix.row_ptr[row + 1];
            for (std::size_t p = begin; p < end; ++p) {
                sum += matrix.values[p] * xc[matrix.col_ind[p]];
            }
            yc[row] = sum;
        }
    }
}

inline void matrix_vector_one(const SparseMatrixView& matrix,
                              const real_type* x,
                              real_type* y) noexcept {
    for (std::size_t row = 0; row < matrix.rows; ++row) {
        real_type sum = 0.0;
        const std::size_t begin = matrix.row_ptr[row];
        const std::size_t end = matrix.row_ptr[row + 1];
        for (std::size_t p = begin; p < end; ++p) {
            sum += matrix.values[p] * x[matrix.col_ind[p]];
        }
        y[row] = sum;
    }
}

inline real_type dot(const real_type* a, const real_type* b, std::size_t n) noexcept {
    real_type sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        sum += a[i] * b[i];
    }
    return sum;
}

inline real_type norm2(const real_type* a, std::size_t n) noexcept {
    real_type scale = 0.0;
    real_type sumsq = 1.0;
    for (std::size_t i = 0; i < n; ++i) {
        const real_type magnitude = std::abs(a[i]);
        if (magnitude != 0.0) {
            if (scale < magnitude) {
                const real_type ratio = scale / magnitude;
                sumsq = 1.0 + sumsq * ratio * ratio;
                scale = magnitude;
            } else {
                const real_type ratio = magnitude / scale;
                sumsq += ratio * ratio;
            }
        }
    }
    return scale == 0.0 ? 0.0 : scale * std::sqrt(sumsq);
}

inline void axpy(real_type alpha, const real_type* x, real_type* y, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        y[i] += alpha * x[i];
    }
}

inline void scale_vector(real_type alpha, real_type* x, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        x[i] *= alpha;
    }
}

inline std::uint64_t next_random(std::uint64_t& state) noexcept {
    state ^= state >> 12U;
    state ^= state << 25U;
    state ^= state >> 27U;
    return state * 0x2545f4914f6cdd1dULL;
}

inline real_type random_unit(std::uint64_t& state) noexcept {
    const std::uint64_t value = next_random(state);
    const std::uint64_t mantissa = value >> 11U;
    return (static_cast<real_type>(mantissa) * 0x1.0p-53) * 2.0 - 1.0;
}

struct SolverWorkspace {
    std::size_t max_n = 0;
    std::size_t max_k = 0;
    std::size_t max_m = 0;
    std::size_t max_block = 0;
    std::size_t max_start = 0;

    std::vector<real_type> q;
    std::vector<real_type> aw;
    std::vector<real_type> start;
    std::vector<real_type> aq;
    std::vector<real_type> evec_real;
    std::vector<real_type> evec_imag;
    std::vector<real_type> vector_work;
    std::vector<real_type> vector_work2;

    std::vector<real_type> hs;
    std::vector<real_type> st;
    std::vector<real_type> sv;
    std::vector<real_type> dense_tmp;
    std::vector<real_type> dense_aux;
    std::vector<real_type> hh;

    std::vector<std::complex<real_type>> cmat;
    std::vector<std::complex<real_type>> cy;
    std::vector<std::complex<real_type>> cy_aux;
    std::vector<std::complex<real_type>> cvec_work;

    std::vector<std::size_t> block_start;
    std::vector<std::size_t> block_size;
    std::vector<std::size_t> group_index;
    std::vector<std::size_t> selected_index;
    std::vector<std::size_t> diagonal_index;
    std::vector<int> pivot_workspace;
    std::vector<int> free_workspace;
    std::vector<real_type> group_key;
    std::vector<real_type> group_imag;
    std::vector<std::uint8_t> group_is_pair;

    void release() noexcept {
        max_n = max_k = max_m = max_block = max_start = 0;
        q.clear();
        aw.clear();
        start.clear();
        aq.clear();
        evec_real.clear();
        evec_imag.clear();
        vector_work.clear();
        vector_work2.clear();
        hs.clear();
        st.clear();
        sv.clear();
        dense_tmp.clear();
        dense_aux.clear();
        hh.clear();
        cy.clear();
        cmat.clear();
        cy_aux.clear();
        cvec_work.clear();
        block_start.clear();
        block_size.clear();
        group_index.clear();
        selected_index.clear();
        diagonal_index.clear();
        pivot_workspace.clear();
        free_workspace.clear();
        group_key.clear();
        group_imag.clear();
        group_is_pair.clear();
    }

    bool allocate(std::size_t n, std::size_t k, std::size_t m, std::size_t block) noexcept {
        if (n <= max_n && k <= max_k && m <= max_m && block <= max_block) {
            return true;
        }
        try {
            const std::size_t new_n = std::max(max_n, n);
            const std::size_t new_k = std::max(max_k, k);
            const std::size_t new_m = std::max(max_m, m);
            const std::size_t new_block = std::max(max_block, block);
            const std::size_t new_start = std::max(max_start, std::max(k + 8, block));

            q.assign(new_n * new_m, 0.0);
            aw.assign(new_n * new_block, 0.0);
            start.assign(new_n * new_start, 0.0);
            aq.assign(new_n * new_k, 0.0);
            evec_real.assign(new_n * new_k, 0.0);
            evec_imag.assign(new_n * new_k, 0.0);
            vector_work.assign(new_n, 0.0);
            vector_work2.assign(new_n, 0.0);

            const std::size_t md = new_m + 2;
            hs.assign(md * md, 0.0);
            st.assign(md * md, 0.0);
            sv.assign(md * md, 0.0);
            dense_tmp.assign(md * md, 0.0);
            dense_aux.assign(md * md, 0.0);
            hh.assign(md, 0.0);

            cy.assign(new_k + 2, {});
            cmat.assign((new_k + 2) * (new_k + 2), {});
            cy_aux.assign(new_k + 2, {});
            cvec_work.assign(new_k + 2, {});

            block_start.assign(md, 0);
            block_size.assign(md, 0);
            group_index.assign(md, 0);
            selected_index.assign(md, 0);
            diagonal_index.assign(md, 0);
            pivot_workspace.assign(new_k + 2, 0);
            free_workspace.assign(new_k + 2, 0);
            group_key.assign(md, 0.0);
            group_imag.assign(md, 0.0);
            group_is_pair.assign(md, 0);

            max_n = new_n;
            max_k = new_k;
            max_m = new_m;
            max_block = new_block;
            max_start = new_start;
            return true;
        } catch (const std::bad_alloc&) {
            return false;
        }
    }
};

inline void hessenberg_reduce(real_type* a,
                              real_type* v,
                              int n,
                              int stride,
                              real_type* reflector) noexcept {
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            v[i * stride + j] = (i == j) ? 1.0 : 0.0;
        }
    }
    for (int k = 0; k + 2 < n; ++k) {
        real_type norm = 0.0;
        for (int i = k + 1; i < n; ++i) {
            const real_type value = a[i * stride + k];
            norm += value * value;
        }
        norm = std::sqrt(norm);
        if (norm <= tiny_value) {
            for (int i = k + 2; i < n; ++i) {
                a[i * stride + k] = 0.0;
            }
            continue;
        }
        for (int i = 0; i < n; ++i) {
            reflector[i] = 0.0;
        }
        for (int i = k + 1; i < n; ++i) {
            reflector[i] = a[i * stride + k];
        }
        const real_type alpha = reflector[k + 1];
        const real_type sign = alpha >= 0.0 ? 1.0 : -1.0;
        reflector[k + 1] += sign * norm;
        real_type length = 0.0;
        for (int i = k + 1; i < n; ++i) {
            length += reflector[i] * reflector[i];
        }
        if (length == 0.0) {
            continue;
        }
        const real_type beta = 2.0 / length;

        for (int j = k; j < n; ++j) {
            real_type sum = 0.0;
            for (int i = k + 1; i < n; ++i) {
                sum += reflector[i] * a[i * stride + j];
            }
            sum *= beta;
            for (int i = k + 1; i < n; ++i) {
                a[i * stride + j] -= sum * reflector[i];
            }
        }
        for (int i = 0; i < n; ++i) {
            real_type sum = 0.0;
            for (int j = k + 1; j < n; ++j) {
                sum += a[i * stride + j] * reflector[j];
            }
            sum *= beta;
            for (int j = k + 1; j < n; ++j) {
                a[i * stride + j] -= sum * reflector[j];
            }
        }
        for (int i = 0; i < n; ++i) {
            real_type sum = 0.0;
            for (int j = k + 1; j < n; ++j) {
                sum += v[i * stride + j] * reflector[j];
            }
            sum *= beta;
            for (int j = k + 1; j < n; ++j) {
                v[i * stride + j] -= sum * reflector[j];
            }
        }
        a[(k + 1) * stride + k] = -sign * norm;
        for (int i = k + 2; i < n; ++i) {
            a[i * stride + k] = 0.0;
        }
    }
}

inline void rotate_real_pair(real_type* a,
                             real_type* v,
                             int n,
                             int stride,
                             int p) noexcept {
    const real_type aa = a[p * stride + p];
    const real_type bb = a[p * stride + p + 1];
    const real_type cc = a[(p + 1) * stride + p];
    const real_type dd = a[(p + 1) * stride + p + 1];
    const real_type trace = aa + dd;
    const real_type disc = trace * trace - 4.0 * (aa * dd - bb * cc);
    const real_type root = std::sqrt(std::max(real_type(0.0), disc));
    const real_type lambda = 0.5 * (trace + (trace >= 0.0 ? root : -root));

    real_type x = 0.0;
    real_type y = 0.0;
    if (std::abs(bb) >= std::abs(cc)) {
        x = bb;
        y = lambda - aa;
    } else {
        x = lambda - dd;
        y = cc;
    }
    real_type length = std::sqrt(x * x + y * y);
    if (length == 0.0) {
        x = 1.0;
        y = 0.0;
        length = 1.0;
    }
    x /= length;
    y /= length;
    const real_type ux = x;
    const real_type uy = y;
    const real_type wx = -uy;
    const real_type wy = ux;

    for (int j = 0; j < n; ++j) {
        const real_type c0 = a[p * stride + j];
        const real_type c1 = a[(p + 1) * stride + j];
        a[p * stride + j] = ux * c0 + uy * c1;
        a[(p + 1) * stride + j] = wx * c0 + wy * c1;
    }
    for (int i = 0; i < n; ++i) {
        const real_type r0 = a[i * stride + p];
        const real_type r1 = a[i * stride + p + 1];
        a[i * stride + p] = ux * r0 + uy * r1;
        a[i * stride + p + 1] = wx * r0 + wy * r1;
    }
    for (int i = 0; i < n; ++i) {
        const real_type v0 = v[i * stride + p];
        const real_type v1 = v[i * stride + p + 1];
        v[i * stride + p] = ux * v0 + uy * v1;
        v[i * stride + p + 1] = wx * v0 + wy * v1;
    }
    a[(p + 1) * stride + p] = 0.0;
}

inline bool real_schur(real_type* a,
                       real_type* v,
                       int n,
                       int stride,
                       real_type* reflector) noexcept {
    if (n <= 1) {
        if (n == 1) {
            v[0] = 1.0;
        }
        return true;
    }
    hessenberg_reduce(a, v, n, stride, reflector);

    real_type global_scale = 0.0;
    for (int i = 0; i < n; ++i) {
        for (int j = std::max(0, i - 1); j < n; ++j) {
            global_scale = std::max(global_scale, std::abs(a[i * stride + j]));
        }
    }
    if (global_scale == 0.0) {
        return true;
    }

    int high = n - 1;
    int low = 0;
    int iterations = 0;
    const int maximum_iterations = 500 * n + 1000;
    while (high >= low) {
        int l = high;
        while (l > low) {
            real_type scale = std::abs(a[(l - 1) * stride + l - 1]) +
                              std::abs(a[l * stride + l]);
            if (scale == 0.0) {
                scale = global_scale;
            }
            if (std::abs(a[l * stride + l - 1]) <=
                128.0 * machine_epsilon * scale) {
                a[l * stride + l - 1] = 0.0;
                break;
            }
            --l;
        }

        if (l == high) {
#if defined(GSB_DEBUG_SCHUR)
            std::fprintf(stderr, "deflate1 high=%d val=%.17g\n", high, double(a[high * stride + high]));
#endif
            --high;
            continue;
        }

        if (l + 1 == high) {
            const real_type aa = a[l * stride + l];
            const real_type bb = a[l * stride + high];
            const real_type cc = a[high * stride + l];
            const real_type dd = a[high * stride + high];
            const real_type trace = aa + dd;
            const real_type disc = trace * trace - 4.0 * (aa * dd - bb * cc);
            if (disc >= 0.0) {
#if defined(GSB_DEBUG_SCHUR)
                std::fprintf(stderr, "deflate2 real high=%d block %.17g %.17g\n", high, double(aa), double(dd));
#endif
                rotate_real_pair(a, v, n, stride, l);
            }
#if defined(GSB_DEBUG_SCHUR)
            else {
                std::fprintf(stderr, "deflate2 complex high=%d block %.17g %.17g %.17g %.17g\n", high, double(aa), double(bb), double(cc), double(dd));
            }
#endif
            high -= 2;
            continue;
        }

        if (++iterations > maximum_iterations) {
#if defined(GSB_DEBUG_SCHUR)
            std::fprintf(stderr, "FAIL n=%d high=%d l=%d sub=%.17g scale=%.17g\n", n, high, l, double(a[high * stride + high - 1]), double(global_scale));
#endif
            return false;
        }

        const real_type trace = a[high * stride + high] +
                                a[(high - 1) * stride + high - 1];
        const real_type determinant =
            a[high * stride + high] * a[(high - 1) * stride + high - 1] -
            a[high * stride + high - 1] * a[(high - 1) * stride + high];

        real_type p = a[l * stride + l] * a[l * stride + l] +
                      a[l * stride + l + 1] * a[(l + 1) * stride + l] -
                      trace * a[l * stride + l] + determinant;
        real_type q = a[(l + 1) * stride + l] *
                      (a[l * stride + l] + a[(l + 1) * stride + l + 1] - trace);
        real_type r = 0.0;
        if (l + 2 <= high) {
            r = a[(l + 1) * stride + l] * a[(l + 2) * stride + l + 1];
        }

        for (int k = l; k < high; ++k) {
            const bool notlast = (k != high - 1);
            real_type x = 0.0;
            if (k != l) {
                p = a[k * stride + k - 1];
                q = a[(k + 1) * stride + k - 1];
                r = notlast ? a[(k + 2) * stride + k - 1] : 0.0;
                x = std::abs(p) + std::abs(q) + std::abs(r);
                if (x == 0.0) {
                    continue;
                }
                p /= x;
                q /= x;
                r /= x;
            }
            real_type s = std::sqrt(p * p + q * q + r * r);
            if (p < 0.0) {
                s = -s;
            }
            if (s == 0.0) {
                continue;
            }
            if (k != l) {
                a[k * stride + k - 1] = -s * x;
                a[(k + 1) * stride + k - 1] = 0.0;
                if (notlast) {
                    a[(k + 2) * stride + k - 1] = 0.0;
                }
            } else if (l != low) {
                a[l * stride + l - 1] = -a[l * stride + l - 1];
            }
            p += s;
            x = p / s;
            const real_type y = q / s;
            const real_type z = r / s;
            q /= p;
            r /= p;

            for (int j = k; j < n; ++j) {
                real_type sum = a[k * stride + j] + q * a[(k + 1) * stride + j];
                if (notlast) {
                    sum += r * a[(k + 2) * stride + j];
                    a[(k + 2) * stride + j] -= sum * z;
                }
                a[k * stride + j] -= sum * x;
                a[(k + 1) * stride + j] -= sum * y;
            }
            for (int i = 0; i <= high; ++i) {
                real_type sum = x * a[i * stride + k] +
                                y * a[i * stride + k + 1];
                if (notlast) {
                    sum += z * a[i * stride + k + 2];
                    a[i * stride + k + 2] -= sum * r;
                }
                a[i * stride + k] -= sum;
                a[i * stride + k + 1] -= sum * q;
            }
            for (int i = 0; i < n; ++i) {
                real_type sum = x * v[i * stride + k] +
                                y * v[i * stride + k + 1];
                if (notlast) {
                    sum += z * v[i * stride + k + 2];
                    v[i * stride + k + 2] -= sum * r;
                }
                v[i * stride + k] -= sum;
                v[i * stride + k + 1] -= sum * q;
            }
        }
#if defined(GSB_DEBUG_SCHUR)
        if (n == 3 && iterations <= 20) {
            std::fprintf(stderr, "iter=%d high=%d l=%d\n", iterations, high, l);
            for (int ii = 0; ii < n; ++ii) {
                for (int jj = 0; jj < n; ++jj) {
                    std::fprintf(stderr, " %.9g", double(a[ii * stride + jj]));
                }
                std::fprintf(stderr, "\n");
            }
        }
#endif
    }
    return true;
}

inline std::size_t extract_blocks(const real_type* a,
                                  int n,
                                  int stride,
                                  std::size_t* starts,
                                  std::size_t* sizes) noexcept {
    std::size_t count = 0;
    int i = 0;
    while (i < n) {
        starts[count] = static_cast<std::size_t>(i);
        if (i + 1 < n && a[(i + 1) * stride + i] != 0.0) {
            sizes[count] = 2;
            i += 2;
        } else {
            sizes[count] = 1;
            ++i;
        }
        ++count;
    }
    return count;
}

inline void block_eigenvalues(const real_type* a,
                              int stride,
                              std::size_t start,
                              std::size_t size,
                              real_type& real_part,
                              real_type& imag_part,
                              real_type& second_real,
                              real_type& second_imag) noexcept {
    const real_type aa = a[start * stride + start];
    if (size == 1) {
        real_part = aa;
        imag_part = 0.0;
        second_real = aa;
        second_imag = 0.0;
        return;
    }
    const real_type bb = a[start * stride + start + 1];
    const real_type cc = a[(start + 1) * stride + start];
    const real_type dd = a[(start + 1) * stride + start + 1];
    const real_type center = 0.5 * (aa + dd);
    const real_type half_difference = 0.5 * (aa - dd);
    const real_type discriminant = half_difference * half_difference + bb * cc;
    if (discriminant >= 0.0) {
        const real_type root = std::sqrt(discriminant);
        real_part = center + root;
        second_real = center - root;
        imag_part = 0.0;
        second_imag = 0.0;
    } else {
        const real_type root = std::sqrt(-discriminant);
        real_part = center;
        second_real = center;
        imag_part = root;
        second_imag = -root;
    }
}

inline real_type selection_key(real_type re,
                               real_type im,
                               real_type second_re,
                               real_type second_im,
                               EigenSelection selection) noexcept {
    if (selection == EigenSelection::largest_magnitude) {
        const real_type first = std::hypot(re, im);
        const real_type second = std::hypot(second_re, second_im);
        return std::max(first, second);
    }
    if (selection == EigenSelection::largest_real) {
        return std::max(re, second_re);
    }
    return std::min(re, second_re);
}

inline bool selection_precedes(real_type lhs,
                               real_type rhs,
                               EigenSelection selection) noexcept {
    if (selection == EigenSelection::smallest_real) {
        return lhs < rhs;
    }
    return lhs > rhs;
}

inline std::size_t select_blocks(const real_type* a,
                                 int n,
                                 int stride,
                                 EigenSelection selection,
                                 std::size_t requested,
                                 std::size_t* starts,
                                 std::size_t* sizes,
                                 std::size_t* order,
                                 std::size_t* selected_columns,
                                 real_type* keys,
                                 real_type* imag_keys,
                                 std::uint8_t* is_pair) noexcept {
    const std::size_t blocks = extract_blocks(a, n, stride, starts, sizes);
    for (std::size_t b = 0; b < blocks; ++b) {
        real_type re = 0.0;
        real_type im = 0.0;
        real_type re2 = 0.0;
        real_type im2 = 0.0;
        block_eigenvalues(a, stride, starts[b], sizes[b], re, im, re2, im2);
        keys[b] = selection_key(re, im, re2, im2, selection);
        imag_keys[b] = std::abs(im);
        is_pair[b] = static_cast<std::uint8_t>(sizes[b] == 2 &&
                                               imag_keys[b] != 0.0);
        order[b] = b;
    }

    for (std::size_t i = 1; i < blocks; ++i) {
        const std::size_t value = order[i];
        std::size_t j = i;
        while (j > 0 && selection_precedes(keys[value], keys[order[j - 1]], selection)) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = value;
    }

    std::size_t selected_dimension = 0;
    std::size_t selected_blocks = 0;
    for (std::size_t i = 0; i < blocks; ++i) {
        const std::size_t b = order[i];
        if (selected_dimension >= requested) {
            break;
        }
        if (selected_blocks > 0 && selected_dimension + sizes[b] > requested &&
            is_pair[b]) {
            continue;
        }
        for (std::size_t j = 0; j < sizes[b]; ++j) {
            selected_columns[selected_dimension++] = starts[b] + j;
        }
        ++selected_blocks;
    }
    return selected_dimension;
}

inline void build_restart_basis(const real_type* q,
                                std::size_t n,
                                std::size_t q_columns,
                                const real_type* schur_vectors,
                                std::size_t schur_stride,
                                const std::size_t* selected_columns,
                                std::size_t selected_dimension,
                                std::size_t keep_dimension,
                                real_type* start) noexcept {
    const std::size_t keep = std::min(selected_dimension, keep_dimension);
    for (std::size_t c = 0; c < keep; ++c) {
        const std::size_t source = selected_columns[c];
        for (std::size_t row = 0; row < n; ++row) {
            real_type sum = 0.0;
            for (std::size_t j = 0; j < q_columns; ++j) {
                sum += q[row + j * n] * schur_vectors[j * schur_stride + source];
            }
            start[row + c * n] = sum;
        }
    }
}

inline void fill_random_vector(real_type* destination,
                               std::size_t n,
                               std::uint64_t& state) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        destination[i] = random_unit(state);
    }
}

inline void orthonormalize_new_column(real_type* w,
                                      const real_type* q,
                                      std::size_t n,
                                      std::size_t columns,
                                      std::uint64_t& random_state,
                                      real_type* destination,
                                      std::size_t destination_column) noexcept {
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < columns; ++i) {
            const real_type coefficient = dot(q + i * n, w, n);
            if (coefficient != 0.0) {
                axpy(-coefficient, q + i * n, w, n);
            }
        }
    }
    real_type length = norm2(w, n);
    if (length <= 32.0 * machine_epsilon) {
        fill_random_vector(w, n, random_state);
        for (int pass = 0; pass < 2; ++pass) {
            for (std::size_t i = 0; i < columns; ++i) {
                const real_type coefficient = dot(q + i * n, w, n);
                axpy(-coefficient, q + i * n, w, n);
            }
        }
        length = norm2(w, n);
    }
    if (length <= tiny_value) {
        std::size_t pivot = destination_column % n;
        for (std::size_t i = 0; i < n; ++i) {
            w[i] = (i == pivot) ? 1.0 : 0.0;
        }
        for (int pass = 0; pass < 2; ++pass) {
            for (std::size_t i = 0; i < columns; ++i) {
                const real_type coefficient = dot(q + i * n, w, n);
                axpy(-coefficient, q + i * n, w, n);
            }
        }
        length = norm2(w, n);
    }
    if (length <= tiny_value) {
        std::fill(destination, destination + n, 0.0);
        return;
    }
    const real_type inverse = 1.0 / length;
    for (std::size_t i = 0; i < n; ++i) {
        destination[i] = w[i] * inverse;
    }
}

inline real_type finalize_new_column(real_type* w,
                                     const real_type* q,
                                     std::size_t n,
                                     std::size_t columns,
                                     std::uint64_t& random_state,
                                     real_type* destination,
                                     std::size_t destination_column) noexcept {
    real_type length = norm2(w, n);
    if (length > 32.0 * machine_epsilon) {
        const real_type inverse = 1.0 / length;
        for (std::size_t i = 0; i < n; ++i) {
            destination[i] = w[i] * inverse;
        }
        return length;
    }
    fill_random_vector(destination, n, random_state);
    for (int pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < columns; ++i) {
            const real_type coefficient = dot(q + i * n, destination, n);
            axpy(-coefficient, q + i * n, destination, n);
        }
    }
    length = norm2(destination, n);
    if (length <= tiny_value) {
        std::size_t pivot = destination_column % n;
        for (std::size_t i = 0; i < n; ++i) {
            destination[i] = (i == pivot) ? 1.0 : 0.0;
        }
        for (int pass = 0; pass < 2; ++pass) {
            for (std::size_t i = 0; i < columns; ++i) {
                const real_type coefficient = dot(q + i * n, destination, n);
                axpy(-coefficient, q + i * n, destination, n);
            }
        }
        length = norm2(destination, n);
    }
    if (length <= tiny_value) {
        std::fill(destination, destination + n, 0.0);
        return 0.0;
    }
    const real_type inverse = 1.0 / length;
    for (std::size_t i = 0; i < n; ++i) {
        destination[i] *= inverse;
    }
    return dot(destination, w, n);
}

inline bool block_arnoldi(const SparseMatrixView& matrix,
                          SolverWorkspace& ws,
                          std::size_t n,
                          std::size_t m,
                          std::size_t initial_columns,
                          std::size_t regular_block,
                          std::uint64_t& random_state,
                          real_type* h,
                          std::size_t h_stride,
                          real_type matrix_scale) noexcept {
    if (n == 0 || m == 0) {
        return true;
    }
    const std::size_t initial = std::min(initial_columns, m);
    for (std::size_t column = 0; column < initial; ++column) {
        std::copy(ws.start.begin() + column * n,
                  ws.start.begin() + (column + 1) * n,
                  ws.q.begin() + column * n);
        orthonormalize_new_column(ws.q.data() + column * n,
                                  ws.q.data(), n, column,
                                  random_state,
                                  ws.q.data() + column * n,
                                  column);
    }
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = 0; j < m; ++j) {
            h[i * h_stride + j] = 0.0;
        }
    }

    std::size_t block_start_column = 0;
    std::size_t block_length = initial == 0 ? 1 : initial;
    const real_type breakdown_threshold =
        std::max(real_type(1.0), matrix_scale) * 64.0 * machine_epsilon;
    while (block_start_column < m) {
        const std::size_t block_end =
            std::min(m, block_start_column + block_length);
        const std::size_t residual_count = block_end - block_start_column;
        for (std::size_t r = 0; r < residual_count; ++r) {
            const std::size_t column = block_start_column + r;
            real_type* w = ws.aw.data() + r * n;
            matrix_vector_one(matrix, ws.q.data() + column * n, w);
            for (int pass = 0; pass < 2; ++pass) {
                for (std::size_t i = 0; i < block_end; ++i) {
                    const real_type coefficient = dot(ws.q.data() + i * n, w, n);
                    h[i * h_stride + column] += coefficient;
                    axpy(-coefficient, ws.q.data() + i * n, w, n);
                }
            }
        }
        const std::size_t new_start = block_end;
        const std::size_t new_end = std::min(m, block_end + residual_count);
        for (std::size_t r = 0; r < residual_count && new_start + r < new_end; ++r) {
            real_type* w = ws.aw.data() + r * n;
            const std::size_t column = block_start_column + r;
            for (std::size_t previous = 0; previous < r; ++previous) {
                const std::size_t previous_column = new_start + previous;
                for (int pass = 0; pass < 2; ++pass) {
                    const real_type coefficient = dot(ws.q.data() + previous_column * n, w, n);
                    h[previous_column * h_stride + column] += coefficient;
                    axpy(-coefficient, ws.q.data() + previous_column * n, w, n);
                }
            }
            real_type* destination = ws.q.data() + (new_start + r) * n;
            (void)finalize_new_column(w, ws.q.data(), n, new_start + r,
                                      random_state, destination, new_start + r);
            (void)breakdown_threshold;
        }
        const std::size_t stored_new_columns = new_end - new_start;
        for (std::size_t r = 0; r < residual_count; ++r) {
            real_type* w = ws.aw.data() + r * n;
            const std::size_t column = block_start_column + r;
            for (std::size_t previous = 0; previous < stored_new_columns; ++previous) {
                const std::size_t previous_column = new_start + previous;
                for (int pass = 0; pass < 2; ++pass) {
                    const real_type coefficient =
                        dot(ws.q.data() + previous_column * n, w, n);
                    h[previous_column * h_stride + column] += coefficient;
                    axpy(-coefficient, ws.q.data() + previous_column * n, w, n);
                }
            }
        }
        block_start_column = block_end;
        block_length =
            new_end > block_end ? new_end - block_end : regular_block;
    }
    return true;
}

inline bool right_null_vector(const real_type* t,
                              int n,
                              int stride,
                              complex_type eigenvalue,
                              int preferred_free_column,
                              complex_type* matrix,
                              complex_type* vector,
                              int* pivots,
                              int* free_columns) noexcept {
    if (n <= 0) {
        return false;
    }
    real_type largest = 0.0;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            const complex_type value =
                complex_type(t[i * stride + j], 0.0) -
                (i == j ? eigenvalue : complex_type(0.0, 0.0));
            matrix[i * n + j] = value;
            largest = std::max(largest, std::abs(value));
        }
    }
    const real_type pivot_tolerance =
        std::max(real_type(1.0), largest) * 256.0 * machine_epsilon * n;
    for (int i = 0; i < n; ++i) {
        pivots[i] = -1;
        free_columns[i] = -1;
    }

    int pivot_row = 0;
    int free_count = 0;
    for (int column = 0; column < n && pivot_row < n; ++column) {
        int best_row = pivot_row;
        real_type best = std::abs(matrix[pivot_row * n + column]);
        for (int row = pivot_row + 1; row < n; ++row) {
            const real_type magnitude = std::abs(matrix[row * n + column]);
            if (magnitude > best) {
                best = magnitude;
                best_row = row;
            }
        }
        if (best <= pivot_tolerance) {
            free_columns[free_count++] = column;
            continue;
        }
        if (best_row != pivot_row) {
            for (int j = 0; j < n; ++j) {
                std::swap(matrix[pivot_row * n + j], matrix[best_row * n + j]);
            }
        }
        const complex_type pivot = matrix[pivot_row * n + column];
        for (int row = pivot_row + 1; row < n; ++row) {
            const complex_type factor = matrix[row * n + column] / pivot;
            matrix[row * n + column] = complex_type(0.0, 0.0);
            if (factor != complex_type(0.0, 0.0)) {
                for (int j = column + 1; j < n; ++j) {
                    matrix[row * n + j] -= factor * matrix[pivot_row * n + j];
                }
            }
        }
        pivots[pivot_row] = column;
        ++pivot_row;
    }
    for (int column = pivot_row; column < n; ++column) {
        free_columns[free_count++] = column;
    }
    if (free_count == 0) {
        return false;
    }
    for (int i = 0; i < n; ++i) {
        vector[i] = complex_type(0.0, 0.0);
    }
    int chosen_free = free_columns[0];
    for (int i = 0; i < free_count; ++i) {
        if (free_columns[i] == preferred_free_column) {
            chosen_free = preferred_free_column;
            break;
        }
    }
    vector[chosen_free] = complex_type(1.0, 0.0);
    for (int row = pivot_row - 1; row >= 0; --row) {
        const int column = pivots[row];
        complex_type sum(0.0, 0.0);
        for (int j = column + 1; j < n; ++j) {
            sum += matrix[row * n + j] * vector[j];
        }
        vector[column] = -sum / matrix[row * n + column];
    }
    real_type length = 0.0;
    for (int i = 0; i < n; ++i) {
        length += std::norm(vector[i]);
    }
    length = std::sqrt(length);
    if (length == 0.0 || !std::isfinite(length)) {
        return false;
    }
    const real_type inverse = 1.0 / length;
    for (int i = 0; i < n; ++i) {
        vector[i] *= inverse;
    }
    return true;
}

inline bool fill_diagonal_entries(const SparseMatrixView& matrix,
                                  real_type* diagonal) noexcept {
    for (std::size_t i = 0; i < matrix.rows; ++i) {
        diagonal[i] = 0.0;
    }
    bool is_diagonal = true;
    for (std::size_t row = 0; row < matrix.rows; ++row) {
        for (std::size_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1]; ++p) {
            const std::size_t column = matrix.col_ind[p];
            if (column == row) {
                diagonal[row] += matrix.values[p];
            } else if (matrix.values[p] != 0.0) {
                is_diagonal = false;
            }
        }
    }
    return is_diagonal;
}

inline std::size_t select_top_diagonal(const real_type* diagonal,
                                       std::size_t n,
                                       EigenSelection selection,
                                       std::size_t count,
                                       real_type* keys,
                                       std::size_t* indices) noexcept {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const real_type value = diagonal[i];
        real_type key = value;
        if (selection == EigenSelection::largest_magnitude) {
            key = std::abs(value);
        }
        std::size_t position = kept;
        while (position > 0 &&
               selection_precedes(key, keys[position - 1], selection)) {
            --position;
        }
        if (kept < count) {
            for (std::size_t j = kept; j > position; --j) {
                keys[j] = keys[j - 1];
                indices[j] = indices[j - 1];
            }
            keys[position] = key;
            indices[position] = i;
            ++kept;
        } else if (position < count) {
            for (std::size_t j = count - 1; j > position; --j) {
                keys[j] = keys[j - 1];
                indices[j] = indices[j - 1];
            }
            keys[position] = key;
            indices[position] = i;
        }
    }
    return kept;
}

inline int triangularity(const SparseMatrixView& matrix) noexcept {
    bool upper = true;
    bool lower = true;
    for (std::size_t row = 0; row < matrix.rows; ++row) {
        for (std::size_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1]; ++p) {
            const std::size_t column = matrix.col_ind[p];
            if (matrix.values[p] == 0.0) {
                continue;
            }
            if (column < row) {
                upper = false;
            }
            if (column > row) {
                lower = false;
            }
        }
    }
    if (upper && lower) {
        return 0;
    }
    return upper ? 1 : (lower ? -1 : 0);
}

inline bool triangular_eigenvectors(const SparseMatrixView& matrix,
                                    const real_type* diagonal,
                                    const std::size_t* selected,
                                    std::size_t count,
                                    bool upper,
                                    real_type* vectors,
                                    real_type denominator_tolerance) noexcept {
    const std::size_t n = matrix.rows;
    for (std::size_t c = 0; c < count; ++c) {
        const std::size_t pivot = selected[c];
        const real_type eigenvalue = diagonal[pivot];
        real_type* x = vectors + c * n;
        std::fill(x, x + n, 0.0);
        x[pivot] = 1.0;
        if (upper) {
            for (std::size_t row_plus = pivot; row_plus > 0; --row_plus) {
                const std::size_t row = row_plus - 1;
                real_type sum = 0.0;
                for (std::size_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1];
                     ++p) {
                    const std::size_t column = matrix.col_ind[p];
                    if (column > row && column <= pivot) {
                        sum += matrix.values[p] * x[column];
                    }
                }
                const real_type denominator = diagonal[row] - eigenvalue;
                if (std::abs(denominator) <= denominator_tolerance) {
                    if (std::abs(sum) > denominator_tolerance *
                                            std::max(real_type(1.0), std::abs(eigenvalue))) {
                        return false;
                    }
                    x[row] = 0.0;
                } else {
                    x[row] = -sum / denominator;
                }
            }
        } else {
            for (std::size_t row = pivot + 1; row < n; ++row) {
                real_type sum = 0.0;
                for (std::size_t p = matrix.row_ptr[row]; p < matrix.row_ptr[row + 1];
                     ++p) {
                    const std::size_t column = matrix.col_ind[p];
                    if (column >= pivot && column < row) {
                        sum += matrix.values[p] * x[column];
                    }
                }
                const real_type denominator = diagonal[row] - eigenvalue;
                if (std::abs(denominator) <= denominator_tolerance) {
                    if (std::abs(sum) > denominator_tolerance *
                                            std::max(real_type(1.0), std::abs(eigenvalue))) {
                        return false;
                    }
                    x[row] = 0.0;
                } else {
                    x[row] = -sum / denominator;
                }
            }
        }
        const real_type length = norm2(x, n);
        if (!(length > 0.0) || !std::isfinite(length)) {
            return false;
        }
        scale_vector(1.0 / length, x, n);
    }
    return true;
}

inline std::size_t order_all_blocks(const real_type* a,
                                    int n,
                                    int stride,
                                    EigenSelection selection,
                                    std::size_t* starts,
                                    std::size_t* sizes,
                                    std::size_t* order,
                                    real_type* keys,
                                    real_type* imaginary_keys) noexcept {
    const std::size_t blocks = extract_blocks(a, n, stride, starts, sizes);
    for (std::size_t b = 0; b < blocks; ++b) {
        real_type re = 0.0;
        real_type im = 0.0;
        real_type re2 = 0.0;
        real_type im2 = 0.0;
        block_eigenvalues(a, stride, starts[b], sizes[b], re, im, re2, im2);
        keys[b] = selection_key(re, im, re2, im2, selection);
        imaginary_keys[b] = std::abs(im);
        order[b] = b;
    }
    for (std::size_t i = 1; i < blocks; ++i) {
        const std::size_t value = order[i];
        std::size_t j = i;
        while (j > 0 && selection_precedes(keys[value], keys[order[j - 1]], selection)) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = value;
    }
    return blocks;
}

} // namespace detail

inline bool solve_partial_eigen(const SparseMatrixView& matrix,
                                EigenSelection selection,
                                std::size_t count,
                                EigenSolution& out,
                                SolverConfig config = SolverConfig{}) {
    PartialEigensolver solver(std::move(config));
    return solver.solve_into(matrix, selection, count, out);
}

inline EigenSolution partial_eigen(const SparseMatrixView& matrix,
                                   EigenSelection selection,
                                   std::size_t count = 16,
                                   SolverConfig config = SolverConfig{}) {
    PartialEigensolver solver(std::move(config));
    return solver.compute(matrix, selection, count);
}

inline PartialEigensolver::PartialEigensolver(SolverConfig config) {
    config_ = config;
}

inline PartialEigensolver::PartialEigensolver(std::size_t max_dimension,
                                              std::size_t max_eigenvalues,
                                              std::size_t krylov_dimension,
                                              SolverConfig config)
    : config_(config) {
    reserve(max_dimension, max_eigenvalues, krylov_dimension);
}

inline PartialEigensolver::~PartialEigensolver() {
    delete workspace_;
}

inline PartialEigensolver::PartialEigensolver(PartialEigensolver&& other) noexcept
    : config_(other.config_),
      workspace_(other.workspace_),
      solution_(std::move(other.solution_)),
      last_status_(other.last_status_) {
    other.workspace_ = nullptr;
    other.last_status_ = Status::success;
}

inline PartialEigensolver& PartialEigensolver::operator=(
    PartialEigensolver&& other) noexcept {
    if (this != &other) {
        delete workspace_;
        config_ = other.config_;
        workspace_ = other.workspace_;
        solution_ = std::move(other.solution_);
        last_status_ = other.last_status_;
        other.workspace_ = nullptr;
        other.last_status_ = Status::success;
    }
    return *this;
}

inline void PartialEigensolver::configure(SolverConfig config) noexcept {
    config_ = config;
}

inline bool PartialEigensolver::reserve(std::size_t max_dimension,
                                        std::size_t max_eigenvalues,
                                        std::size_t krylov_dimension) noexcept {
    if (max_dimension == 0 || max_eigenvalues == 0) {
        return true;
    }
    std::size_t m = krylov_dimension;
    if (m == 0) {
        m = config_.krylov_dimension;
    }
    if (m == 0) {
        m = std::max<std::size_t>(48, 4 * max_eigenvalues);
    }
    if (config_.maximum_krylov_dimension != 0) {
        m = std::min(m, config_.maximum_krylov_dimension);
    }
    m = std::max<std::size_t>(m, std::min(max_dimension, max_eigenvalues + 8));
    m = std::min(m, max_dimension);
    if (m == 0) {
        m = 1;
    }
    const std::size_t block = std::max<std::size_t>(
        config_.expansion_block,
        std::min(m, 2 * max_eigenvalues + 8));
    if (workspace_ == nullptr) {
        workspace_ = new (std::nothrow) detail::SolverWorkspace();
        if (workspace_ == nullptr) {
            return false;
        }
    }
    if (!workspace_->allocate(max_dimension, max_eigenvalues + 2, m, block)) {
        return false;
    }
    try {
        solution_.reserve(max_dimension, max_eigenvalues + 2);
    } catch (const std::bad_alloc&) {
        return false;
    }
    return true;
}

inline std::size_t PartialEigensolver::reserved_dimension() const noexcept {
    return workspace_ == nullptr ? 0 : workspace_->max_n;
}

inline std::size_t PartialEigensolver::reserved_eigenvalues() const noexcept {
    return workspace_ == nullptr || workspace_->max_k < 2 ? 0 : workspace_->max_k - 2;
}

inline std::size_t PartialEigensolver::reserved_krylov_dimension() const noexcept {
    return workspace_ == nullptr ? 0 : workspace_->max_m;
}

inline bool PartialEigensolver::solve_into(const SparseMatrixView& matrix,
                                           EigenSelection selection,
                                           std::size_t count,
                                           EigenSolution& out,
                                           Status* status) noexcept {
    last_status_ = solve_impl(matrix, selection, count, out);
    if (status != nullptr) {
        *status = last_status_;
    }
    return last_status_ == Status::success;
}

inline const EigenSolution& PartialEigensolver::solve(
    const SparseMatrixView& matrix,
    EigenSelection selection,
    std::size_t count) {
    last_status_ = solve_impl(matrix, selection, count, solution_);
    return solution_;
}

inline EigenSolution PartialEigensolver::compute(const SparseMatrixView& matrix,
                                                 EigenSelection selection,
                                                 std::size_t count) {
    solve_impl(matrix, selection, count, solution_);
    return solution_;
}

inline Status PartialEigensolver::solve_impl(const SparseMatrixView& matrix,
                                             EigenSelection selection,
                                             std::size_t count,
                                             EigenSolution& out) noexcept {
    const Status validation = detail::validate(matrix);
    if (validation != Status::success) {
        out = EigenSolution{};
        return validation;
    }
    out.clear_keep_capacity();
    out.dimension = matrix.rows;
    out.requested = count;
    if (matrix.rows == 0 || count == 0) {
        out.converged = true;
        return Status::success;
    }

    const std::size_t n = matrix.rows;
    const std::size_t target = std::min(count, n);
    std::size_t m = config_.krylov_dimension;
    if (m == 0) {
        m = std::max<std::size_t>(48, 4 * target);
    }
    if (config_.maximum_krylov_dimension != 0) {
        m = std::min(m, config_.maximum_krylov_dimension);
    }
    m = std::max<std::size_t>(m, std::min(n, target + 8));
    m = std::min(m, n);
    if (m == 0) {
        m = 1;
    }
    const std::size_t regular_block =
        std::min(std::max<std::size_t>(1, config_.expansion_block), m);
    const std::size_t block_capacity = std::max<std::size_t>(
        regular_block, std::min(m, 2 * target + 8));

    if (workspace_ == nullptr) {
        workspace_ = new (std::nothrow) detail::SolverWorkspace();
        if (workspace_ == nullptr) {
            return Status::out_of_memory;
        }
    }
    if (!workspace_->allocate(n, target + 2, m, block_capacity)) {
        return Status::out_of_memory;
    }
    detail::SolverWorkspace& ws = *workspace_;
    try {
        out.reserve(n, target + 2);
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }

    const real_type matrix_norm = detail::frobenius_norm(matrix);
    const real_type matrix_scale = std::isfinite(matrix_norm)
                                       ? std::max(real_type(1.0), matrix_norm)
                                       : std::numeric_limits<real_type>::max();

    const bool diagonal =
        detail::fill_diagonal_entries(matrix, ws.vector_work.data());
    if (diagonal) {
        const std::size_t kept = detail::select_top_diagonal(
            ws.vector_work.data(), n, selection, target,
            ws.group_key.data(), ws.group_index.data());
        if (kept == 0) {
            return Status::internal_error;
        }
        out.schur_dimension = kept;
        out.eigenvalues_real.resize(kept);
        out.eigenvalues_imag.resize(kept);
        out.eigenvalues_are_pair_second.resize(kept);
        out.eigenvalue_block_index.resize(kept);
        out.schur_basis.resize(n * kept);
        out.schur_block.resize(kept * kept);
        out.right_vectors_real.resize(n * kept);
        out.right_vectors_imag.resize(n * kept);
        std::fill(out.schur_basis.begin(), out.schur_basis.end(), 0.0);
        std::fill(out.right_vectors_real.begin(), out.right_vectors_real.end(), 0.0);
        std::fill(out.right_vectors_imag.begin(), out.right_vectors_imag.end(), 0.0);
        std::fill(out.schur_block.begin(), out.schur_block.end(), 0.0);
        for (std::size_t c = 0; c < kept; ++c) {
            const std::size_t index = ws.group_index[c];
            const real_type value = ws.vector_work[index];
            out.eigenvalues_real[c] = value;
            out.eigenvalues_imag[c] = 0.0;
            out.eigenvalues_are_pair_second[c] = 0;
            out.eigenvalue_block_index[c] = c;
            out.schur_basis[index + c * n] = 1.0;
            out.right_vectors_real[index + c * n] = 1.0;
            out.schur_block[c + c * kept] = value;
        }
        out.max_schur_residual = 0.0;
        out.orthogonality_residual = 0.0;
        out.max_eigenpair_residual = 0.0;
        out.conjugate_pairs_closed = true;
        out.converged = true;
        return Status::success;
    }

    const std::size_t dense_stride = ws.max_m + 2;
    const int triangular_direction = detail::triangularity(matrix);
    if (triangular_direction != 0) {
        const std::size_t kept = detail::select_top_diagonal(
            ws.vector_work.data(), n, selection, target,
            ws.group_key.data(), ws.group_index.data());
        if (kept > 0 &&
            detail::triangular_eigenvectors(
                matrix, ws.vector_work.data(), ws.group_index.data(),
                kept, triangular_direction > 0, ws.evec_real.data(),
                1.0e-12 * matrix_scale)) {
            std::uint64_t local_state = config_.random_seed;
            for (std::size_t c = 0; c < kept; ++c) {
                std::copy(ws.evec_real.begin() + c * n,
                          ws.evec_real.begin() + (c + 1) * n,
                          ws.start.begin() + c * n);
                detail::orthonormalize_new_column(
                    ws.start.data() + c * n, ws.start.data(), n, c,
                    local_state, ws.start.data() + c * n, c);
            }
            detail::matrix_vector(matrix, ws.start.data(), ws.aq.data(), kept);
            for (std::size_t i = 0; i < kept; ++i) {
                for (std::size_t j = 0; j < kept; ++j) {
                    ws.st[i * dense_stride + j] =
                        detail::dot(ws.start.data() + i * n,
                                    ws.aq.data() + j * n, n);
                }
            }
            const bool schur_ok = detail::real_schur(
                ws.st.data(), ws.sv.data(), static_cast<int>(kept),
                static_cast<int>(dense_stride), ws.hh.data());
            if (schur_ok) {
                out.schur_dimension = kept;
                out.eigenvalues_real.resize(kept);
                out.eigenvalues_imag.resize(kept);
                out.eigenvalues_are_pair_second.resize(kept);
                out.eigenvalue_block_index.resize(kept);
                out.schur_basis.resize(n * kept);
                out.schur_block.resize(kept * kept);
                out.right_vectors_real.resize(n * kept);
                out.right_vectors_imag.resize(n * kept);
                std::fill(out.right_vectors_imag.begin(),
                          out.right_vectors_imag.end(), 0.0);
                for (std::size_t c = 0; c < kept; ++c) {
                    const std::size_t source = ws.group_index[c];
                    const real_type eigenvalue = ws.vector_work[source];
                    out.eigenvalues_real[c] = eigenvalue;
                    out.eigenvalues_imag[c] = 0.0;
                    out.eigenvalues_are_pair_second[c] = 0;
                    out.eigenvalue_block_index[c] = c;
                    std::copy(ws.evec_real.begin() + c * n,
                              ws.evec_real.begin() + (c + 1) * n,
                              out.right_vectors_real.begin() + c * n);
                    std::fill(out.schur_basis.begin() + c * n,
                              out.schur_basis.begin() + (c + 1) * n, 0.0);
                    for (std::size_t j = 0; j < kept; ++j) {
                        const real_type coefficient = ws.sv[j * dense_stride + c];
                        if (coefficient != 0.0) {
                            detail::axpy(coefficient, ws.start.data() + j * n,
                                         out.schur_basis.data() + c * n, n);
                        }
                    }
                }
                for (std::size_t col = 0; col < kept; ++col) {
                    for (std::size_t row = 0; row < kept; ++row) {
                        out.schur_block[row + col * kept] =
                            ws.st[row * dense_stride + col];
                    }
                }
                detail::matrix_vector(matrix, out.schur_basis.data(),
                                      ws.aw.data(), kept);
                real_type schur_squared = 0.0;
                for (std::size_t col = 0; col < kept; ++col) {
                    std::copy(ws.aw.begin() + col * n,
                              ws.aw.begin() + (col + 1) * n,
                              ws.aq.begin() + col * n);
                    for (std::size_t i = 0; i < kept; ++i) {
                        const real_type coefficient = ws.st[i * dense_stride + col];
                        if (coefficient != 0.0) {
                            detail::axpy(-coefficient,
                                         out.schur_basis.data() + i * n,
                                         ws.aq.data() + col * n, n);
                        }
                    }
                    const real_type column_norm =
                        detail::norm2(ws.aq.data() + col * n, n);
                    schur_squared += column_norm * column_norm;
                }
                out.max_schur_residual =
                    std::sqrt(schur_squared) /
                    std::max(matrix_norm * std::sqrt(static_cast<real_type>(kept)),
                             real_type(1.0e-300));
                real_type orthogonality_squared = 0.0;
                for (std::size_t i = 0; i < kept; ++i) {
                    for (std::size_t j = 0; j < kept; ++j) {
                        real_type value = 0.0;
                        for (std::size_t row = 0; row < n; ++row) {
                            value += out.schur_basis[row + i * n] *
                                     out.schur_basis[row + j * n];
                        }
                        value -= (i == j) ? 1.0 : 0.0;
                        orthogonality_squared += value * value;
                    }
                }
                out.orthogonality_residual = std::sqrt(orthogonality_squared);
                real_type max_residual = 0.0;
                for (std::size_t c = 0; c < kept; ++c) {
                    const real_type eigenvalue = out.eigenvalues_real[c];
                    detail::matrix_vector_one(
                        matrix, out.right_vectors_real.data() + c * n,
                        ws.vector_work.data());
                    real_type squared = 0.0;
                    for (std::size_t row = 0; row < n; ++row) {
                        const real_type value =
                            ws.vector_work[row] -
                            eigenvalue * out.right_vectors_real[row + c * n];
                        squared += value * value;
                    }
                    max_residual = std::max(
                        max_residual,
                        std::sqrt(squared) /
                            std::max(matrix_scale, std::abs(eigenvalue)));
                }
                out.max_eigenpair_residual = max_residual;
                out.conjugate_pairs_closed = true;
                out.converged =
                    out.max_eigenpair_residual <= config_.residual_tolerance &&
                    out.max_schur_residual <= config_.residual_tolerance &&
                    out.orthogonality_residual <= config_.orthogonality_tolerance;
                if (out.converged) {
                    return Status::success;
                }
            }
        }
        out.clear_keep_capacity();
        out.dimension = n;
        out.requested = count;
    }

    std::uint64_t random_state = config_.random_seed;
    std::size_t initial_columns = std::min(
        m, std::max(regular_block, std::min(target + 4, m)));
    if (initial_columns == 0) {
        initial_columns = 1;
    }
    for (std::size_t c = 0; c < initial_columns; ++c) {
        detail::fill_random_vector(ws.start.data() + c * n, n, random_state);
        detail::orthonormalize_new_column(ws.start.data() + c * n,
                                          ws.start.data(), n, c,
                                          random_state,
                                          ws.start.data() + c * n,
                                          c);
    }

    std::size_t restart_count = 0;
    for (; restart_count <= config_.max_restarts; ++restart_count) {
#if defined(GSB_DEBUG_TIMING)
        auto cycle_t0 = std::chrono::steady_clock::now();
#endif
        if (!detail::block_arnoldi(matrix, ws, n, m, initial_columns,
                                   regular_block, random_state,
                                   ws.hs.data(), dense_stride,
                                   matrix_scale)) {
            return Status::internal_error;
        }
#if defined(GSB_DEBUG_TIMING)
        auto cycle_t1 = std::chrono::steady_clock::now();
#endif
        if (!detail::real_schur(ws.hs.data(), ws.sv.data(),
                                static_cast<int>(m), static_cast<int>(dense_stride),
                                ws.hh.data())) {
            return Status::internal_error;
        }
#if defined(GSB_DEBUG_TIMING)
        auto cycle_t2 = std::chrono::steady_clock::now();
#endif
        const std::size_t selected_dimension = detail::select_blocks(
            ws.hs.data(), static_cast<int>(m), static_cast<int>(dense_stride),
            selection, target, ws.block_start.data(), ws.block_size.data(),
            ws.group_index.data(), ws.selected_index.data(),
            ws.group_key.data(), ws.group_imag.data(), ws.group_is_pair.data());
        if (selected_dimension == 0) {
            return Status::internal_error;
        }

        for (std::size_t c = 0; c < selected_dimension; ++c) {
            const std::size_t source = ws.selected_index[c];
            std::fill(ws.start.begin() + c * n,
                      ws.start.begin() + (c + 1) * n, 0.0);
            for (std::size_t j = 0; j < m; ++j) {
                const real_type coefficient = ws.sv[j * dense_stride + source];
                if (coefficient != 0.0) {
                    detail::axpy(coefficient, ws.q.data() + j * n,
                                 ws.start.data() + c * n, n);
                }
            }
        }
        detail::matrix_vector(matrix, ws.start.data(), ws.aq.data(),
                              selected_dimension);
        for (std::size_t i = 0; i < selected_dimension; ++i) {
            for (std::size_t j = 0; j < selected_dimension; ++j) {
                ws.st[i * dense_stride + j] =
                    detail::dot(ws.start.data() + i * n,
                                ws.aq.data() + j * n, n);
            }
        }
        if (!detail::real_schur(ws.st.data(), ws.sv.data(),
                                static_cast<int>(selected_dimension),
                                static_cast<int>(dense_stride),
                                ws.hh.data())) {
            return Status::internal_error;
        }
#if defined(GSB_DEBUG_TIMING)
        auto cycle_t3 = std::chrono::steady_clock::now();
#endif

        out.schur_dimension = selected_dimension;
        out.schur_basis.resize(n * selected_dimension);
        for (std::size_t col = 0; col < selected_dimension; ++col) {
            std::fill(out.schur_basis.begin() + col * n,
                      out.schur_basis.begin() + (col + 1) * n, 0.0);
            for (std::size_t j = 0; j < selected_dimension; ++j) {
                const real_type coefficient = ws.sv[j * dense_stride + col];
                if (coefficient != 0.0) {
                    detail::axpy(coefficient, ws.start.data() + j * n,
                                 out.schur_basis.data() + col * n, n);
                }
            }
        }
        out.schur_block.resize(selected_dimension * selected_dimension);
        for (std::size_t col = 0; col < selected_dimension; ++col) {
            for (std::size_t row = 0; row < selected_dimension; ++row) {
                out.schur_block[row + col * selected_dimension] =
                    ws.st[row * dense_stride + col];
            }
        }
        detail::matrix_vector(matrix, out.schur_basis.data(),
                              ws.aw.data(), selected_dimension);

        const std::size_t final_blocks = detail::order_all_blocks(
            ws.st.data(), static_cast<int>(selected_dimension),
            static_cast<int>(dense_stride), selection,
            ws.block_start.data(), ws.block_size.data(),
            ws.group_index.data(), ws.group_key.data(), ws.group_imag.data());
        out.eigenvalues_real.resize(selected_dimension);
        out.eigenvalues_imag.resize(selected_dimension);
        out.eigenvalues_are_pair_second.resize(selected_dimension);
        out.eigenvalue_block_index.resize(selected_dimension);
        out.right_vectors_real.resize(n * selected_dimension);
        out.right_vectors_imag.resize(n * selected_dimension);
        std::fill(out.right_vectors_imag.begin(), out.right_vectors_imag.end(), 0.0);

        real_type max_eigenvector_residual = 0.0;
        bool pair_closed = true;
        std::size_t output_position = 0;
        real_type previous_pair_residual = 0.0;
        auto emit_pair = [&](real_type lambda_real,
                             real_type lambda_imag,
                             std::size_t block_column,
                             bool conjugate_copy,
                             std::uint8_t pair_second) -> bool {
            if (output_position >= selected_dimension) {
                return false;
            }
            real_type residual_value = 0.0;
            if (conjugate_copy) {
                if (output_position == 0) {
                    return false;
                }
                const std::size_t previous = output_position - 1;
                for (std::size_t row = 0; row < n; ++row) {
                    out.right_vectors_real[row + output_position * n] =
                        out.right_vectors_real[row + previous * n];
                    out.right_vectors_imag[row + output_position * n] =
                        -out.right_vectors_imag[row + previous * n];
                }
                residual_value = previous_pair_residual;
            } else {
                if (!detail::right_null_vector(
                        ws.st.data(), static_cast<int>(selected_dimension),
                        static_cast<int>(dense_stride),
                        complex_type(lambda_real, lambda_imag),
                        static_cast<int>(block_column),
                        ws.cmat.data(), ws.cy.data(),
                        ws.pivot_workspace.data(), ws.free_workspace.data())) {
                    return false;
                }
                real_type length_squared = 0.0;
                std::fill(out.right_vectors_real.begin() + output_position * n,
                          out.right_vectors_real.begin() + (output_position + 1) * n,
                          0.0);
                std::fill(out.right_vectors_imag.begin() + output_position * n,
                          out.right_vectors_imag.begin() + (output_position + 1) * n,
                          0.0);
                std::fill(ws.vector_work.begin(), ws.vector_work.end(), 0.0);
                std::fill(ws.vector_work2.begin(), ws.vector_work2.end(), 0.0);
                for (std::size_t j = 0; j < selected_dimension; ++j) {
                    const real_type yr = ws.cy[j].real();
                    const real_type yi = ws.cy[j].imag();
                    if (yr != 0.0) {
                        detail::axpy(yr, out.schur_basis.data() + j * n,
                                     out.right_vectors_real.data() + output_position * n, n);
                        detail::axpy(yr, ws.aw.data() + j * n,
                                     ws.vector_work.data(), n);
                    }
                    if (yi != 0.0) {
                        detail::axpy(yi, out.schur_basis.data() + j * n,
                                     out.right_vectors_imag.data() + output_position * n, n);
                        detail::axpy(yi, ws.aw.data() + j * n,
                                     ws.vector_work2.data(), n);
                    }
                }
                for (std::size_t row = 0; row < n; ++row) {
                    const real_type xr =
                        out.right_vectors_real[row + output_position * n];
                    const real_type xi =
                        out.right_vectors_imag[row + output_position * n];
                    length_squared += xr * xr + xi * xi;
                }
                if (!(length_squared > 0.0)) {
                    return false;
                }
                const real_type inverse_length = 1.0 / std::sqrt(length_squared);
                real_type residual_squared = 0.0;
                for (std::size_t row = 0; row < n; ++row) {
                    const real_type xr =
                        out.right_vectors_real[row + output_position * n] *
                        inverse_length;
                    const real_type xi =
                        out.right_vectors_imag[row + output_position * n] *
                        inverse_length;
                    const real_type axr = ws.vector_work[row] * inverse_length;
                    const real_type axi = ws.vector_work2[row] * inverse_length;
                    const real_type rr =
                        axr - lambda_real * xr + lambda_imag * xi;
                    const real_type ri =
                        axi - lambda_imag * xr - lambda_real * xi;
                    out.right_vectors_real[row + output_position * n] = xr;
                    out.right_vectors_imag[row + output_position * n] = xi;
                    residual_squared += rr * rr + ri * ri;
                }
                residual_value =
                    std::sqrt(residual_squared) /
                    std::max(matrix_scale,
                             std::hypot(lambda_real, lambda_imag));
                previous_pair_residual = residual_value;
            }
            out.eigenvalues_real[output_position] = lambda_real;
            out.eigenvalues_imag[output_position] = lambda_imag;
            out.eigenvalues_are_pair_second[output_position] = pair_second;
            out.eigenvalue_block_index[output_position] = block_column;
            if (residual_value > max_eigenvector_residual) {
                max_eigenvector_residual = residual_value;
            }
            ++output_position;
            return true;
        };

        for (std::size_t group = 0; group < final_blocks; ++group) {
            const std::size_t b = ws.group_index[group];
            const std::size_t start_column = ws.block_start[b];
            const std::size_t block_size = ws.block_size[b];
            real_type re = 0.0;
            real_type im = 0.0;
            real_type re2 = 0.0;
            real_type im2 = 0.0;
            detail::block_eigenvalues(ws.st.data(),
                                      static_cast<int>(dense_stride),
                                      start_column, block_size,
                                      re, im, re2, im2);
            if (block_size == 2 && im > 0.0) {
                if (!emit_pair(re, im, start_column, false, 0)) {
                    return Status::internal_error;
                }
                if (!emit_pair(re, -im, start_column, true, 1)) {
                    return Status::internal_error;
                }
            } else if (block_size == 2) {
                if (!emit_pair(re, 0.0, start_column, false, 0)) {
                    return Status::internal_error;
                }
                if (!emit_pair(re2, 0.0, start_column, false, 0)) {
                    return Status::internal_error;
                }
            } else {
                if (!emit_pair(re, 0.0, start_column, false, 0)) {
                    return Status::internal_error;
                }
            }
        }
        if (output_position != selected_dimension) {
            return Status::internal_error;
        }
        for (std::size_t i = 0; i < selected_dimension; ++i) {
            if (out.eigenvalues_imag[i] != 0.0) {
                if (i + 1 >= selected_dimension ||
                    out.eigenvalues_real[i + 1] != out.eigenvalues_real[i] ||
                    out.eigenvalues_imag[i + 1] != -out.eigenvalues_imag[i]) {
                    pair_closed = false;
                    break;
                }
                ++i;
            }
        }

        real_type schur_residual_squared = 0.0;
        for (std::size_t col = 0; col < selected_dimension; ++col) {
            std::copy(ws.aw.begin() + col * n,
                      ws.aw.begin() + (col + 1) * n,
                      ws.aq.begin() + col * n);
            for (std::size_t i = 0; i < selected_dimension; ++i) {
                const real_type coefficient = ws.st[i * dense_stride + col];
                if (coefficient != 0.0) {
                    detail::axpy(-coefficient, out.schur_basis.data() + i * n,
                                 ws.aq.data() + col * n, n);
                }
            }
            const real_type column_norm =
                detail::norm2(ws.aq.data() + col * n, n);
            schur_residual_squared += column_norm * column_norm;
        }
        const real_type schur_denominator =
            std::max(matrix_norm * std::sqrt(static_cast<real_type>(selected_dimension)),
                     real_type(1.0e-300));
        out.max_schur_residual =
            std::sqrt(schur_residual_squared) / schur_denominator;

        real_type orthogonality_squared = 0.0;
        for (std::size_t i = 0; i < selected_dimension; ++i) {
            for (std::size_t j = 0; j < selected_dimension; ++j) {
                real_type value = 0.0;
                for (std::size_t row = 0; row < n; ++row) {
                    value += out.schur_basis[row + i * n] *
                             out.schur_basis[row + j * n];
                }
                value -= (i == j) ? 1.0 : 0.0;
                orthogonality_squared += value * value;
            }
        }
        out.orthogonality_residual = std::sqrt(orthogonality_squared);
        out.max_eigenpair_residual = max_eigenvector_residual;
        out.conjugate_pairs_closed = pair_closed;
        out.converged =
            pair_closed &&
            out.max_eigenpair_residual <= config_.residual_tolerance &&
            out.max_schur_residual <= config_.residual_tolerance &&
            out.orthogonality_residual <= config_.orthogonality_tolerance;

#if defined(GSB_DEBUG_TIMING)
        {
            auto cycle_t4 = std::chrono::steady_clock::now();
            std::fprintf(stderr,
                         "cycle %zu: arnoldi %.1fms hschur %.1fms tschur %.1fms out %.1fms eig %.3e schur %.3e\\n",
                         restart_count,
                         std::chrono::duration<double, std::milli>(cycle_t1 - cycle_t0).count(),
                         std::chrono::duration<double, std::milli>(cycle_t2 - cycle_t1).count(),
                         std::chrono::duration<double, std::milli>(cycle_t3 - cycle_t2).count(),
                         std::chrono::duration<double, std::milli>(cycle_t4 - cycle_t3).count(),
                         double(out.max_eigenpair_residual), double(out.max_schur_residual));
        }
#endif

        if (out.converged || restart_count == config_.max_restarts) {
            break;
        }

        const std::size_t residual_extra =
            std::min(selected_dimension, m - selected_dimension);
        if (residual_extra == 0) {
            break;
        }
        initial_columns = selected_dimension + residual_extra;
        for (std::size_t c = selected_dimension; c < initial_columns; ++c) {
            const std::size_t residual_column = c - selected_dimension;
            std::copy(ws.aq.begin() + residual_column * n,
                      ws.aq.begin() + (residual_column + 1) * n,
                      ws.vector_work.begin());
            detail::orthonormalize_new_column(ws.vector_work.data(),
                                              ws.start.data(), n, c,
                                              random_state,
                                              ws.start.data() + c * n,
                                              c);
        }
    }
    if (!out.converged) {
        return Status::did_not_converge;
    }
    return Status::success;
}

} // namespace spectral
} // namespace gsb

#endif
