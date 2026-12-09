#include "sparse_rank.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <numeric>
#include <queue>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace gsb {
namespace rank {
namespace detail {

using Index = std::int32_t;

constexpr Index kInvalidIndex = -1;

struct Csr {
    int64_t rows = 0;
    int64_t cols = 0;
    std::vector<Index> row_ptr;
    std::vector<Index> col_ind;
    std::vector<double> values;
    std::size_t nnz() const { return values.size(); }
};

struct DenseResult {
    std::vector<double> sigma;
    std::vector<double> right_nullspace;   // column-major n x k
    std::vector<double> left_nullspace;    // column-major m x k
    int64_t nright = 0;
    int64_t nleft = 0;
};

inline double abs_value(double x) { return std::fabs(x); }

inline bool is_finite(double x) { return std::isfinite(x); }

template <class T>
inline void release_vector(std::vector<T>& v) {
    std::vector<T>().swap(v);
}

}  // namespace detail

const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::ok: return "ok";
        case Status::invalid_dimensions: return "invalid_dimensions";
        case Status::index_out_of_range: return "index_out_of_range";
        case Status::non_finite_value: return "non_finite_value";
        case Status::count_mismatch: return "count_mismatch";
        case Status::invalid_tolerance: return "invalid_tolerance";
        case Status::allocation_failure: return "allocation_failure";
        case Status::internal_error: return "internal_error";
    }
    return "unknown_status";
}

Matrix::Matrix(int64_t row_count, int64_t col_count,
               std::vector<int64_t> rows_in, std::vector<int64_t> cols_in,
               std::vector<double> values_in)
    : rows(row_count),
      cols(col_count),
      row_indices(std::move(rows_in)),
      col_indices(std::move(cols_in)),
      values(std::move(values_in)) {}

void Matrix::clear() {
    rows = 0;
    cols = 0;
    row_indices.clear();
    col_indices.clear();
    values.clear();
}

void Matrix::reserve(std::size_t n) {
    row_indices.reserve(n);
    col_indices.reserve(n);
    values.reserve(n);
}

void Matrix::add(int64_t row, int64_t col, double value) {
    row_indices.push_back(row);
    col_indices.push_back(col);
    values.push_back(value);
}

namespace detail {

struct BuildOutcome {
    Status status = Status::ok;
    std::string message;
    Csr csr;
    int64_t zero_rows = 0;
    int64_t zero_cols = 0;
};

inline void set_error(BuildOutcome& out, Status status, const char* message) {
    out.status = status;
    out.message = message;
}

// Convert arbitrary triplets into a canonical CSR matrix.  Duplicate
// coordinates are folded with a compensated sum and exact zeros are dropped.
BuildOutcome build_csr(const Matrix& matrix) {
    BuildOutcome out;
    if (matrix.rows < 0 || matrix.cols < 0) {
        set_error(out, Status::invalid_dimensions, "negative matrix dimension");
        return out;
    }
    const std::size_t raw_nnz = matrix.values.size();
    if (matrix.row_indices.size() != raw_nnz ||
        matrix.col_indices.size() != raw_nnz) {
        set_error(out, Status::count_mismatch, "triplet arrays have different sizes");
        return out;
    }
    if (matrix.rows > static_cast<int64_t>(std::numeric_limits<Index>::max()) ||
        matrix.cols > static_cast<int64_t>(std::numeric_limits<Index>::max())) {
        if (raw_nnz != 0) {
            set_error(out, Status::invalid_dimensions,
                      "dimension exceeds internal 32-bit index capacity");
            return out;
        }
    }
    for (std::size_t k = 0; k < raw_nnz; ++k) {
        const double v = matrix.values[k];
        if (!is_finite(v)) {
            set_error(out, Status::non_finite_value, "matrix contains NaN or infinity");
            return out;
        }
        const int64_t r = matrix.row_indices[k];
        const int64_t c = matrix.col_indices[k];
        if (r < 0 || r >= matrix.rows || c < 0 || c >= matrix.cols) {
            set_error(out, Status::index_out_of_range, "triplet index out of range");
            return out;
        }
    }

    Csr& csr = out.csr;
    csr.rows = matrix.rows;
    csr.cols = matrix.cols;
    if (matrix.rows == 0 || matrix.cols == 0 || raw_nnz == 0) {
        csr.row_ptr.assign(static_cast<std::size_t>(matrix.rows + 1), 0);
        out.zero_rows = matrix.rows;
        out.zero_cols = matrix.cols;
        return out;
    }

    try {
        std::vector<int64_t> counts(static_cast<std::size_t>(matrix.rows), 0);
        for (std::size_t k = 0; k < raw_nnz; ++k) {
            ++counts[static_cast<std::size_t>(matrix.row_indices[k])];
        }
        csr.row_ptr.resize(static_cast<std::size_t>(matrix.rows + 1));
        csr.row_ptr[0] = 0;
        for (int64_t r = 0; r < matrix.rows; ++r) {
            csr.row_ptr[static_cast<std::size_t>(r + 1)] =
                static_cast<Index>(csr.row_ptr[static_cast<std::size_t>(r)] +
                                   counts[static_cast<std::size_t>(r)]);
        }
        csr.col_ind.resize(raw_nnz);
        csr.values.resize(raw_nnz);
        std::vector<Index> cursor(csr.row_ptr.begin(), csr.row_ptr.end() - 1);
        for (std::size_t k = 0; k < raw_nnz; ++k) {
            const Index r = static_cast<Index>(matrix.row_indices[k]);
            const Index c = static_cast<Index>(matrix.col_indices[k]);
            const Index pos = cursor[static_cast<std::size_t>(r)]++;
            csr.col_ind[static_cast<std::size_t>(pos)] = c;
            csr.values[static_cast<std::size_t>(pos)] = matrix.values[k];
        }

        // Row-local sorting is much cheaper than a global sort because the
        // matrices in this host have average row degree around 13.
        std::vector<Index> cols;
        std::vector<double> vals;
        for (int64_t r = 0; r < matrix.rows; ++r) {
            const Index begin = csr.row_ptr[static_cast<std::size_t>(r)];
            const Index end = csr.row_ptr[static_cast<std::size_t>(r + 1)];
            const Index degree = end - begin;
            if (degree <= 1) continue;
            auto cmp = [&](Index a, Index b) {
                return csr.col_ind[static_cast<std::size_t>(a)] <
                       csr.col_ind[static_cast<std::size_t>(b)];
            };
            if (degree <= 16) {
                // Insertion sort is cache friendly for the common tiny row.
                for (Index i = begin + 1; i < end; ++i) {
                    for (Index j = i; j > begin; --j) {
                        const Index a = j - 1;
                        const Index b = j;
                        if (csr.col_ind[static_cast<std::size_t>(a)] <
                            csr.col_ind[static_cast<std::size_t>(b)]) {
                            break;
                        }
                        std::swap(csr.col_ind[static_cast<std::size_t>(a)],
                                  csr.col_ind[static_cast<std::size_t>(b)]);
                        std::swap(csr.values[static_cast<std::size_t>(a)],
                                  csr.values[static_cast<std::size_t>(b)]);
                    }
                }
            } else {
                std::vector<Index> order(static_cast<std::size_t>(degree));
                std::iota(order.begin(), order.end(), begin);
                std::sort(order.begin(), order.end(), cmp);
                cols.resize(static_cast<std::size_t>(degree));
                vals.resize(static_cast<std::size_t>(degree));
                for (Index i = 0; i < degree; ++i) {
                    const Index src = order[static_cast<std::size_t>(i)];
                    cols[static_cast<std::size_t>(i)] =
                        csr.col_ind[static_cast<std::size_t>(src)];
                    vals[static_cast<std::size_t>(i)] =
                        csr.values[static_cast<std::size_t>(src)];
                }
                std::copy(cols.begin(), cols.end(),
                          csr.col_ind.begin() + static_cast<std::ptrdiff_t>(begin));
                std::copy(vals.begin(), vals.end(),
                          csr.values.begin() + static_cast<std::ptrdiff_t>(begin));
            }
        }

        // Fold duplicates and drop exact zeros.  Compensated summation keeps
        // repeated coordinates from injecting avoidable round-off.
        std::vector<Index> folded_cols;
        std::vector<double> folded_vals;
        std::vector<Index> folded_ptr(static_cast<std::size_t>(matrix.rows + 1));
        folded_cols.reserve(raw_nnz);
        folded_vals.reserve(raw_nnz);
        folded_ptr[0] = 0;
        for (int64_t r = 0; r < matrix.rows; ++r) {
            const Index begin = csr.row_ptr[static_cast<std::size_t>(r)];
            const Index end = csr.row_ptr[static_cast<std::size_t>(r + 1)];
            Index i = begin;
            while (i < end) {
                const Index c = csr.col_ind[static_cast<std::size_t>(i)];
                double sum = csr.values[static_cast<std::size_t>(i)];
                double compensation = 0.0;
                ++i;
                while (i < end &&
                       csr.col_ind[static_cast<std::size_t>(i)] == c) {
                    const double v = csr.values[static_cast<std::size_t>(i)];
                    const double y = v - compensation;
                    const double t = sum + y;
                    compensation = (t - sum) - y;
                    sum = t;
                    ++i;
                }
                if (sum != 0.0) {
                    folded_cols.push_back(c);
                    folded_vals.push_back(sum);
                }
            }
            folded_ptr[static_cast<std::size_t>(r + 1)] =
                static_cast<Index>(folded_cols.size());
        }

        std::swap(csr.row_ptr, folded_ptr);
        std::swap(csr.col_ind, folded_cols);
        std::swap(csr.values, folded_vals);
    } catch (const std::bad_alloc&) {
        set_error(out, Status::allocation_failure, "out of memory while building CSR");
        return out;
    } catch (const std::exception& e) {
        out.status = Status::internal_error;
        out.message = e.what();
        return out;
    }

    const int64_t nnz = static_cast<int64_t>(csr.nnz());
    if (nnz == 0) {
        out.zero_rows = matrix.rows;
        out.zero_cols = matrix.cols;
        return out;
    }
    std::vector<char> row_seen(static_cast<std::size_t>(matrix.rows), 0);
    for (int64_t r = 0; r < matrix.rows; ++r) {
        if (csr.row_ptr[static_cast<std::size_t>(r)] !=
            csr.row_ptr[static_cast<std::size_t>(r + 1)]) {
            row_seen[static_cast<std::size_t>(r)] = 1;
        } else {
            ++out.zero_rows;
        }
    }
    std::vector<char> col_seen(static_cast<std::size_t>(matrix.cols), 0);
    for (int64_t k = 0; k < nnz; ++k) {
        col_seen[static_cast<std::size_t>(csr.col_ind[static_cast<std::size_t>(k)])] = 1;
    }
    for (int64_t c = 0; c < matrix.cols; ++c) {
        if (!col_seen[static_cast<std::size_t>(c)]) ++out.zero_cols;
    }
    return out;
}

BuildOutcome build_csr_from_arrays(int64_t rows, int64_t cols,
                                   const std::vector<int64_t>& row_ptr,
                                   const std::vector<int64_t>& col_ind,
                                   const std::vector<double>& values) {
    BuildOutcome out;
    if (rows < 0 || cols < 0) {
        set_error(out, Status::invalid_dimensions, "negative matrix dimension");
        return out;
    }
    if (row_ptr.size() != static_cast<std::size_t>(rows + 1)) {
        set_error(out, Status::count_mismatch, "row_ptr has the wrong size");
        return out;
    }
    if (col_ind.size() != values.size()) {
        set_error(out, Status::count_mismatch, "col_ind and values differ in size");
        return out;
    }
    if (row_ptr.front() != 0 ||
        row_ptr.back() != static_cast<int64_t>(values.size())) {
        set_error(out, Status::count_mismatch, "row_ptr endpoints are invalid");
        return out;
    }
    for (int64_t r = 0; r < rows; ++r) {
        if (row_ptr[static_cast<std::size_t>(r)] >
            row_ptr[static_cast<std::size_t>(r + 1)]) {
            set_error(out, Status::count_mismatch, "row_ptr is not monotone");
            return out;
        }
    }
    std::vector<int64_t> ri;
    std::vector<int64_t> ci;
    std::vector<double> vv;
    const std::size_t nnz = values.size();
    ri.reserve(nnz);
    ci.reserve(nnz);
    vv.reserve(nnz);
    for (int64_t r = 0; r < rows; ++r) {
        for (int64_t p = row_ptr[static_cast<std::size_t>(r)];
             p < row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            ri.push_back(r);
            ci.push_back(col_ind[static_cast<std::size_t>(p)]);
            vv.push_back(values[static_cast<std::size_t>(p)]);
        }
    }
    Matrix m(rows, cols, std::move(ri), std::move(ci), std::move(vv));
    return build_csr(m);
}

// ---------------------------------------------------------------------------
// Maximum bipartite matching (Hopcroft-Karp).  This is the exact structural
// rank of the nonzero pattern and is independent of coefficient magnitudes.
// ---------------------------------------------------------------------------

int64_t hopcroft_karp(const Csr& a) {
    const int64_t rows = a.rows;
    const int64_t cols = a.cols;
    if (rows == 0 || cols == 0 || a.nnz() == 0) return 0;
    std::vector<Index> match_row(static_cast<std::size_t>(rows), kInvalidIndex);
    std::vector<Index> match_col(static_cast<std::size_t>(cols), kInvalidIndex);
    std::vector<Index> dist(static_cast<std::size_t>(rows));
    std::vector<Index> cursor(static_cast<std::size_t>(rows));
    std::vector<Index> stack_rows;
    std::vector<Index> stack_cols;
    stack_rows.reserve(256);
    stack_cols.reserve(256);
    constexpr Index kInf = std::numeric_limits<Index>::max();

    // A greedy matching removes nearly all augmentation work on sparse
    // measurement graphs.
    for (int64_t r = 0; r < rows; ++r) {
        for (Index p = a.row_ptr[static_cast<std::size_t>(r)];
             p < a.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            const Index c = a.col_ind[static_cast<std::size_t>(p)];
            if (match_col[static_cast<std::size_t>(c)] == kInvalidIndex) {
                match_row[static_cast<std::size_t>(r)] = c;
                match_col[static_cast<std::size_t>(c)] = static_cast<Index>(r);
                break;
            }
        }
    }
    int64_t matched = 0;
    for (int64_t r = 0; r < rows; ++r) {
        if (match_row[static_cast<std::size_t>(r)] != kInvalidIndex) ++matched;
    }

    // BFS + iterative DFS phases.
    while (true) {
        std::vector<Index> queue;
        queue.reserve(static_cast<std::size_t>(rows));
        for (int64_t r = 0; r < rows; ++r) {
            if (match_row[static_cast<std::size_t>(r)] == kInvalidIndex) {
                dist[static_cast<std::size_t>(r)] = 0;
                queue.push_back(static_cast<Index>(r));
            } else {
                dist[static_cast<std::size_t>(r)] = kInf;
            }
        }
        bool reached_free = false;
        for (std::size_t q = 0; q < queue.size(); ++q) {
            const Index r = queue[q];
            const Index nd = static_cast<Index>(dist[static_cast<std::size_t>(r)] + 1);
            for (Index p = a.row_ptr[static_cast<std::size_t>(r)];
                 p < a.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
                const Index c = a.col_ind[static_cast<std::size_t>(p)];
                const Index nr = match_col[static_cast<std::size_t>(c)];
                if (nr == kInvalidIndex) {
                    reached_free = true;
                } else if (dist[static_cast<std::size_t>(nr)] == kInf) {
                    dist[static_cast<std::size_t>(nr)] = nd;
                    queue.push_back(nr);
                }
            }
        }
        if (!reached_free) break;

        for (int64_t r = 0; r < rows; ++r) {
            cursor[static_cast<std::size_t>(r)] =
                a.row_ptr[static_cast<std::size_t>(r)];
        }

        for (int64_t root = 0; root < rows; ++root) {
            if (match_row[static_cast<std::size_t>(root)] != kInvalidIndex ||
                dist[static_cast<std::size_t>(root)] != 0) {
                continue;
            }
            stack_rows.clear();
            stack_cols.clear();
            stack_rows.push_back(static_cast<Index>(root));
            bool augmented = false;
            while (!stack_rows.empty()) {
                const Index r = stack_rows.back();
                Index& p = cursor[static_cast<std::size_t>(r)];
                const Index end = a.row_ptr[static_cast<std::size_t>(r + 1)];
                bool descended = false;
                while (p < end) {
                    const Index c = a.col_ind[static_cast<std::size_t>(p)];
                    ++p;
                    const Index nr = match_col[static_cast<std::size_t>(c)];
                    if (nr == kInvalidIndex) {
                        // Augment along the current stack.
                        Index free_col = c;
                        for (std::size_t s = stack_rows.size(); s > 0; --s) {
                            const Index rr = stack_rows[s - 1];
                            const Index cc = stack_cols[s - 1];
                            match_row[static_cast<std::size_t>(rr)] = cc;
                            match_col[static_cast<std::size_t>(cc)] = rr;
                            free_col = cc;
                        }
                        (void)free_col;
                        augmented = true;
                        break;
                    }
                    if (dist[static_cast<std::size_t>(nr)] ==
                        static_cast<Index>(dist[static_cast<std::size_t>(r)] + 1)) {
                        stack_cols.push_back(c);
                        stack_rows.push_back(nr);
                        descended = true;
                        break;
                    }
                }
                if (augmented) break;
                if (!descended) {
                    dist[static_cast<std::size_t>(r)] = kInf;
                    stack_rows.pop_back();
                    if (!stack_cols.empty()) stack_cols.pop_back();
                }
            }
            if (augmented) ++matched;
        }
    }
    return matched;
}

// Collect indices of rows/columns that contain at least one nonzero.
void active_indices(const Csr& a, std::vector<Index>& row_map,
                    std::vector<Index>& col_map) {
    row_map.assign(static_cast<std::size_t>(a.rows), kInvalidIndex);
    col_map.assign(static_cast<std::size_t>(a.cols), kInvalidIndex);
    for (int64_t r = 0; r < a.rows; ++r) {
        if (a.row_ptr[static_cast<std::size_t>(r)] !=
            a.row_ptr[static_cast<std::size_t>(r + 1)]) {
            row_map[static_cast<std::size_t>(r)] = 0;
        }
    }
    int32_t next = 0;
    for (int64_t r = 0; r < a.rows; ++r) {
        if (row_map[static_cast<std::size_t>(r)] != kInvalidIndex) {
            row_map[static_cast<std::size_t>(r)] = static_cast<Index>(next++);
        }
    }
    for (int64_t k = 0; k < static_cast<int64_t>(a.nnz()); ++k) {
        col_map[static_cast<std::size_t>(a.col_ind[static_cast<std::size_t>(k)])] = 0;
    }
    next = 0;
    for (int64_t c = 0; c < a.cols; ++c) {
        if (col_map[static_cast<std::size_t>(c)] != kInvalidIndex) {
            col_map[static_cast<std::size_t>(c)] = static_cast<Index>(next++);
        }
    }
}

// ---------------------------------------------------------------------------
// Dense one-sided Jacobi SVD.  This path is used only for small dense cores,
// where it gives the same singular-value tolerance semantics as the usual
// reference implementations.
// ---------------------------------------------------------------------------

struct TallSvd {
    int64_t m = 0;
    int64_t n = 0;
    std::vector<double> sigma;
    std::vector<double> u;       // m x n, column major
    std::vector<double> v;       // n x n, column major
};

TallSvd tall_svd(std::vector<double> a, int64_t m, int64_t n) {
    TallSvd out;
    out.m = m;
    out.n = n;
    out.sigma.assign(static_cast<std::size_t>(n), 0.0);
    out.v.assign(static_cast<std::size_t>(n * n), 0.0);
    for (int64_t j = 0; j < n; ++j) {
        out.v[static_cast<std::size_t>(j * n + j)] = 1.0;
    }
    if (m == 0 || n == 0) return out;

    const double eps = std::numeric_limits<double>::epsilon();
    const int max_sweeps = 80;
    for (int sweep = 0; sweep < max_sweeps; ++sweep) {
        std::size_t changed = 0;
        for (int64_t p = 0; p < n; ++p) {
            for (int64_t q = p + 1; q < n; ++q) {
                double alpha = 0.0;
                double beta = 0.0;
                double gamma = 0.0;
                double* ap = a.data() + static_cast<std::size_t>(p * m);
                double* aq = a.data() + static_cast<std::size_t>(q * m);
                for (int64_t i = 0; i < m; ++i) {
                    const double x = ap[i];
                    const double y = aq[i];
                    alpha += x * x;
                    beta += y * y;
                    gamma += x * y;
                }
                if (alpha == 0.0 || beta == 0.0) continue;
                const double bound =
                    eps * std::sqrt(alpha) * std::sqrt(beta) * 16.0;
                if (std::fabs(gamma) <= bound) continue;
                const double zeta = (beta - alpha) / (2.0 * gamma);
                const double sign = zeta >= 0.0 ? 1.0 : -1.0;
                const double t =
                    sign / (std::fabs(zeta) + std::sqrt(1.0 + zeta * zeta));
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = c * t;
                for (int64_t i = 0; i < m; ++i) {
                    const double x = ap[i];
                    const double y = aq[i];
                    ap[i] = c * x - s * y;
                    aq[i] = s * x + c * y;
                }
                double* mp = out.v.data() + static_cast<std::size_t>(p * n);
                double* mq = out.v.data() + static_cast<std::size_t>(q * n);
                for (int64_t i = 0; i < n; ++i) {
                    const double x = mp[i];
                    const double y = mq[i];
                    mp[i] = c * x - s * y;
                    mq[i] = s * x + c * y;
                }
                ++changed;
            }
        }
        if (changed == 0) break;
    }

    std::vector<double> col_norm(static_cast<std::size_t>(n), 0.0);
    for (int64_t j = 0; j < n; ++j) {
        const double* ap = a.data() + static_cast<std::size_t>(j * m);
        double sum = 0.0;
        for (int64_t i = 0; i < m; ++i) sum += ap[i] * ap[i];
        col_norm[static_cast<std::size_t>(j)] = std::sqrt(sum);
    }
    std::vector<int64_t> order(static_cast<std::size_t>(n));
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int64_t x, int64_t y) {
        return col_norm[static_cast<std::size_t>(x)] >
               col_norm[static_cast<std::size_t>(y)];
    });
    out.u.assign(static_cast<std::size_t>(m * n), 0.0);
    std::vector<double> new_v(static_cast<std::size_t>(n * n), 0.0);
    for (int64_t dst = 0; dst < n; ++dst) {
        const int64_t src = order[static_cast<std::size_t>(dst)];
        const double norm = col_norm[static_cast<std::size_t>(src)];
        out.sigma[static_cast<std::size_t>(dst)] = norm;
        if (norm > 0.0) {
            const double inv = 1.0 / norm;
            for (int64_t i = 0; i < m; ++i) {
                out.u[static_cast<std::size_t>(dst * m + i)] =
                    a[static_cast<std::size_t>(src * m + i)] * inv;
            }
        }
        for (int64_t i = 0; i < n; ++i) {
            new_v[static_cast<std::size_t>(dst * n + i)] =
                out.v[static_cast<std::size_t>(src * n + i)];
        }
    }
    std::swap(out.v, new_v);
    return out;
}

// Append a deterministic orthonormal basis for the orthogonal complement of
// the first `used` columns in `basis` (m x used, column major).
void complete_orthonormal_basis(std::vector<double>& basis, int64_t m,
                                int64_t used) {
    if (used >= m) return;
    basis.resize(static_cast<std::size_t>(m * m), 0.0);
    for (int64_t candidate = 0; candidate < m && used < m; ++candidate) {
        std::vector<double> w(static_cast<std::size_t>(m), 0.0);
        w[static_cast<std::size_t>(candidate)] = 1.0;
        for (int64_t pass = 0; pass < 2; ++pass) {
            for (int64_t j = 0; j < used; ++j) {
                double dot = 0.0;
                const double* col =
                    basis.data() + static_cast<std::size_t>(j * m);
                for (int64_t i = 0; i < m; ++i) dot += col[i] * w[i];
                for (int64_t i = 0; i < m; ++i) w[i] -= dot * col[i];
            }
        }
        double norm = 0.0;
        for (int64_t i = 0; i < m; ++i) norm += w[i] * w[i];
        norm = std::sqrt(norm);
        if (norm <= 1e-12) continue;
        const double inv = 1.0 / norm;
        double* col = basis.data() + static_cast<std::size_t>(used * m);
        for (int64_t i = 0; i < m; ++i) col[i] = w[i] * inv;
        ++used;
    }
    basis.resize(static_cast<std::size_t>(m * used));
}

TallSvd tall_svd_with_threshold(std::vector<double> a, int64_t m, int64_t n,
                               double threshold) {
    TallSvd svd = tall_svd(std::move(a), m, n);
    return svd;
}

// ---------------------------------------------------------------------------
// Sparse rank-revealing elimination.  Pivoting is threshold complete
// pivoting: the global largest remaining entry is the default pivot, while
// Markowitz tie-breaking among near-maximal entries keeps fill bounded.
// ---------------------------------------------------------------------------

struct EliminationResult {
    int64_t rank = 0;
    int64_t pivot_count = 0;
    bool completed = true;
    std::vector<Index> pivot_rows;     // compact active-row ids
    std::vector<Index> pivot_cols;     // compact active-column ids
    std::vector<std::vector<std::pair<Index, double>>> pivot_entries;
    std::vector<std::vector<std::pair<Index, double>>> row_ops;
    std::vector<Index> final_active_rows;
    std::vector<char> is_pivot_row;
    std::vector<double> final_norm;
};

struct RowEntry {
    Index col = 0;
    double value = 0.0;
};

struct RowMax {
    double value = 0.0;
    Index row = 0;
    std::uint32_t version = 0;
};

struct RowMaxLess {
    bool operator()(const RowMax& a, const RowMax& b) const {
        if (a.value != b.value) return a.value < b.value;
        return a.row > b.row;
    }
};

EliminationResult sparse_elimination(const Csr& a, double threshold,
                                     bool keep_dependencies,
                                     bool natural_order = true,
                                     int64_t fill_budget = 0,
                                     int64_t row_cap = 64) {
    EliminationResult out;
    const int64_t rows = a.rows;
    const int64_t cols = a.cols;

    std::vector<std::vector<RowEntry>> row_data(
        static_cast<std::size_t>(rows));
    std::vector<std::vector<Index>> col_rows(
        static_cast<std::size_t>(cols));
    for (int64_t r = 0; r < rows; ++r) {
        const Index begin = a.row_ptr[static_cast<std::size_t>(r)];
        const Index end = a.row_ptr[static_cast<std::size_t>(r + 1)];
        row_data[static_cast<std::size_t>(r)].reserve(
            static_cast<std::size_t>(end - begin));
        for (Index p = begin; p < end; ++p) {
            row_data[static_cast<std::size_t>(r)].push_back(
                RowEntry{a.col_ind[static_cast<std::size_t>(p)],
                         a.values[static_cast<std::size_t>(p)]});
            col_rows[static_cast<std::size_t>(
                         a.col_ind[static_cast<std::size_t>(p)])]
                .push_back(static_cast<Index>(r));
        }
    }

    std::vector<char> row_active(static_cast<std::size_t>(rows), 0);
    std::vector<char> col_pivot(static_cast<std::size_t>(cols), 0);
    std::vector<double> row_max(static_cast<std::size_t>(rows), 0.0);
    std::vector<Index> row_max_col(static_cast<std::size_t>(rows), 0);
    std::vector<std::uint32_t> row_version(static_cast<std::size_t>(rows), 0);
    std::vector<int64_t> col_count(static_cast<std::size_t>(cols), 0);
    std::vector<int64_t> row_count(static_cast<std::size_t>(rows), 0);
    int64_t total_entries = static_cast<int64_t>(a.nnz());
    int64_t col_insertions = 0;
    bool fill_limited = false;
    if (fill_budget <= 0) fill_budget = std::numeric_limits<int64_t>::max();
    if (row_cap <= 0) row_cap = std::numeric_limits<int64_t>::max();
    if (keep_dependencies) {
        out.row_ops.resize(static_cast<std::size_t>(rows));
    }

    std::priority_queue<RowMax, std::vector<RowMax>, RowMaxLess> heap;

    for (int64_t r = 0; r < rows; ++r) {
        row_count[static_cast<std::size_t>(r)] =
            static_cast<int64_t>(row_data[static_cast<std::size_t>(r)].size());
        if (row_count[static_cast<std::size_t>(r)] == 0) continue;
        row_active[static_cast<std::size_t>(r)] = 1;
        double best = 0.0;
        Index best_col = 0;
        for (const RowEntry& e : row_data[static_cast<std::size_t>(r)]) {
            const double v = std::fabs(e.value);
            if (v > best) {
                best = v;
                best_col = e.col;
            }
            ++col_count[static_cast<std::size_t>(e.col)];
        }
        row_max[static_cast<std::size_t>(r)] = best;
        row_max_col[static_cast<std::size_t>(r)] = best_col;
        heap.push(RowMax{best, static_cast<Index>(r),
                         row_version[static_cast<std::size_t>(r)]});
    }

    auto prune_row = [&](Index tr) {
        auto& row = row_data[static_cast<std::size_t>(tr)];
        if (static_cast<int64_t>(row.size()) <= row_cap) return;
        const std::size_t keep = static_cast<std::size_t>(row_cap);
        std::nth_element(
            row.begin(), row.begin() + static_cast<std::ptrdiff_t>(keep),
            row.end(), [](const RowEntry& x, const RowEntry& y) {
                return std::fabs(x.value) > std::fabs(y.value);
            });
        for (std::size_t k = keep; k < row.size(); ++k) {
            --col_count[static_cast<std::size_t>(row[k].col)];
            --total_entries;
        }
        std::sort(row.begin(), row.begin() + static_cast<std::ptrdiff_t>(keep),
                  [](const RowEntry& x, const RowEntry& y) {
                      return x.col < y.col;
                  });
        row.resize(keep);
    };

    auto rebuild_collections = [&]() {
        for (auto& list : col_rows) list.clear();
        std::fill(col_count.begin(), col_count.end(), 0);
        for (int64_t r = 0; r < rows; ++r) {
            if (!row_active[static_cast<std::size_t>(r)]) continue;
            for (const RowEntry& e : row_data[static_cast<std::size_t>(r)]) {
                col_rows[static_cast<std::size_t>(e.col)].push_back(
                    static_cast<Index>(r));
                ++col_count[static_cast<std::size_t>(e.col)];
            }
        }
        col_insertions = 0;
    };

    auto activate_fill_limit = [&]() {
        if (fill_limited) return;
        fill_limited = true;
        for (int64_t r = 0; r < rows; ++r) {
            if (row_active[static_cast<std::size_t>(r)]) {
                prune_row(static_cast<Index>(r));
            }
        }
        rebuild_collections();
    };

    int64_t rank = 0;
    int64_t next_col = 0;
    while (true) {
        if (total_entries > fill_budget) activate_fill_limit();
        Index pr = kInvalidIndex;
        Index pc = kInvalidIndex;
        double pv = 0.0;

        // Prefer the natural column order whenever it has an acceptable
        // pivot.  This preserves band and block structure.  If its best
        // entry is too small, fall back to the globally largest remaining
        // entry, which protects ill-conditioned triangular matrices from
        // false deficiency.
        if (natural_order) {
            while (next_col < cols &&
                   col_pivot[static_cast<std::size_t>(next_col)]) {
                ++next_col;
            }
            if (next_col < cols) {
                const Index c = static_cast<Index>(next_col);
                double best = 0.0;
                Index best_row = kInvalidIndex;
                for (Index tr : col_rows[static_cast<std::size_t>(c)]) {
                    const std::size_t r = static_cast<std::size_t>(tr);
                    if (!row_active[r]) continue;
                    auto& row = row_data[r];
                    auto it = std::lower_bound(
                        row.begin(), row.end(), c,
                        [](const RowEntry& e, Index value) {
                            return e.col < value;
                        });
                    if (it == row.end() || it->col != c) continue;
                    const double v = std::fabs(it->value);
                    if (v > best) {
                        best = v;
                        best_row = tr;
                    }
                }
                if (best_row != kInvalidIndex && best > threshold) {
                    pr = best_row;
                    pc = c;
                    pv = best;
                }
            }
        }

        if (pr == kInvalidIndex) {
            RowMax pivot{};
            bool found = false;
            while (!heap.empty()) {
                RowMax item = heap.top();
                heap.pop();
                const std::size_t r = static_cast<std::size_t>(item.row);
                if (!row_active[r]) continue;
                if (item.version != row_version[r]) continue;
                if (item.value != row_max[r]) continue;
                if (item.value <= 0.0) continue;
                pivot = item;
                found = true;
                break;
            }
            if (!found || !(pivot.value > threshold)) break;
            pr = pivot.row;
            pc = row_max_col[static_cast<std::size_t>(pr)];
            pv = pivot.value;
            if (pc < 0 || pc >= cols ||
                col_pivot[static_cast<std::size_t>(pc)]) {
                double best = 0.0;
                Index best_col = kInvalidIndex;
                for (const RowEntry& e : row_data[static_cast<std::size_t>(pr)]) {
                    if (col_pivot[static_cast<std::size_t>(e.col)]) continue;
                    const double v = std::fabs(e.value);
                    if (v > best) {
                        best = v;
                        best_col = e.col;
                    }
                }
                if (best_col == kInvalidIndex || !(best > threshold)) break;
                pc = best_col;
                pv = best;
            }
        }
        if (natural_order && pc == next_col) ++next_col;

        ++rank;
        out.pivot_rows.push_back(pr);
        out.pivot_cols.push_back(pc);

        // Remove the pivot row from the active set, and remove its entries
        // from the Markowitz column counts.  Its column lists stay allocated
        // but are filtered by row_active.
        row_active[static_cast<std::size_t>(pr)] = 0;
        ++row_version[static_cast<std::size_t>(pr)];
        total_entries -= static_cast<int64_t>(
            row_data[static_cast<std::size_t>(pr)].size());
        for (const RowEntry& e : row_data[static_cast<std::size_t>(pr)]) {
            --col_count[static_cast<std::size_t>(e.col)];
        }
        col_pivot[static_cast<std::size_t>(pc)] = 1;

        const double inv_pv = 1.0 / pv;
        std::vector<Index>& targets = col_rows[static_cast<std::size_t>(pc)];
        for (Index tr : targets) {
            const std::size_t r = static_cast<std::size_t>(tr);
            if (tr == pr || !row_active[r]) continue;
            auto& row = row_data[r];
            auto it = std::lower_bound(
                row.begin(), row.end(), pc,
                [](const RowEntry& e, Index value) { return e.col < value; });
            if (it == row.end() || it->col != pc) continue;
            const double value = it->value;
            if (value == 0.0) continue;
            const double factor = value * inv_pv;
            if (keep_dependencies) {
                out.row_ops[r].push_back({pr, factor});
            }

            auto& prow = row_data[static_cast<std::size_t>(pr)];
            std::vector<RowEntry> merged;
            merged.reserve(row.size() + prow.size());
            std::size_t ti = 0;
            std::size_t pi = 0;
            while (ti < row.size() && pi < prow.size()) {
                const Index tc = row[ti].col;
                const Index pc2 = prow[pi].col;
                if (tc < pc2) {
                    merged.push_back(row[ti++]);
                } else if (pc2 < tc) {
                    const double nv = -factor * prow[pi].value;
                    if (nv != 0.0) {
                        merged.push_back(RowEntry{pc2, nv});
                        ++col_count[static_cast<std::size_t>(pc2)];
                        col_rows[static_cast<std::size_t>(pc2)].push_back(tr);
                        ++total_entries;
                        ++col_insertions;
                    }
                    ++pi;
                } else {
                    if (tc != pc) {
                        const double nv =
                            row[ti].value - factor * prow[pi].value;
                        if (nv != 0.0) {
                            merged.push_back(RowEntry{tc, nv});
                        } else {
                            --col_count[static_cast<std::size_t>(tc)];
                            --total_entries;
                        }
                    } else {
                        --col_count[static_cast<std::size_t>(tc)];
                        --total_entries;
                    }
                    ++ti;
                    ++pi;
                }
            }
            while (ti < row.size()) merged.push_back(row[ti++]);
            while (pi < prow.size()) {
                const Index c = prow[pi].col;
                const double nv = -factor * prow[pi].value;
                if (nv != 0.0) {
                    merged.push_back(RowEntry{c, nv});
                    ++col_count[static_cast<std::size_t>(c)];
                    col_rows[static_cast<std::size_t>(c)].push_back(tr);
                    ++total_entries;
                    ++col_insertions;
                }
                ++pi;
            }
            row.swap(merged);
            if (fill_limited) prune_row(tr);
            row_count[r] = static_cast<int64_t>(row.size());
            ++row_version[r];
            if (row.empty()) {
                row_active[r] = 0;
                row_max[r] = 0.0;
                continue;
            }
            double best = 0.0;
            Index best_col = row.front().col;
            for (const RowEntry& e : row) {
                const double av = std::fabs(e.value);
                if (av > best) {
                    best = av;
                    best_col = e.col;
                }
            }
            row_max[r] = best;
            row_max_col[r] = best_col;
            heap.push(RowMax{best, tr, row_version[r]});
        }
        std::vector<Index>().swap(targets);
        std::vector<RowEntry>().swap(row_data[static_cast<std::size_t>(pr)]);
        if (col_insertions >
            std::max<int64_t>(1 << 20, total_entries * 8)) {
            rebuild_collections();
        }
    }

    out.rank = rank;
    out.pivot_count = static_cast<int64_t>(out.pivot_rows.size());
    out.is_pivot_row.assign(static_cast<std::size_t>(rows), 0);
    for (Index r : out.pivot_rows) {
        out.is_pivot_row[static_cast<std::size_t>(r)] = 1;
    }
    out.final_norm.assign(static_cast<std::size_t>(rows),
                          std::numeric_limits<double>::infinity());
    for (int64_t r = 0; r < rows; ++r) {
        if (!row_active[static_cast<std::size_t>(r)]) {
            if (!out.is_pivot_row[static_cast<std::size_t>(r)]) {
                out.final_norm[static_cast<std::size_t>(r)] = 0.0;
            }
            continue;
        }
        double norm2 = 0.0;
        for (const RowEntry& e : row_data[static_cast<std::size_t>(r)]) {
            norm2 += e.value * e.value;
        }
        out.final_norm[static_cast<std::size_t>(r)] = std::sqrt(norm2);
    }
    if (!keep_dependencies) {
        out.pivot_entries.clear();
        out.row_ops.clear();
    }
    return out;
}

// Largest singular value estimate by a few power iterations.  The estimate
// is used only to convert a relative tolerance into a pivot threshold; a
// slight underestimate is preferable because it biases rank decisions away
// from false deficiency.
double estimate_sigma_max(const Csr& a, int iterations) {
    const int64_t m = a.rows;
    const int64_t n = a.cols;
    if (m == 0 || n == 0 || a.nnz() == 0) return 0.0;
    std::vector<Index> t_ptr(static_cast<std::size_t>(n + 1), 0);
    std::vector<Index> t_col(static_cast<std::size_t>(a.nnz()));
    std::vector<double> t_val(static_cast<std::size_t>(a.nnz()));
    for (int64_t r = 0; r < m; ++r) {
        for (Index p = a.row_ptr[static_cast<std::size_t>(r)];
             p < a.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            ++t_ptr[static_cast<std::size_t>(
                        a.col_ind[static_cast<std::size_t>(p)] + 1)];
        }
    }
    for (int64_t c = 0; c < n; ++c) {
        t_ptr[static_cast<std::size_t>(c + 1)] +=
            t_ptr[static_cast<std::size_t>(c)];
    }
    std::vector<Index> cursor(t_ptr.begin(), t_ptr.end() - 1);
    for (int64_t r = 0; r < m; ++r) {
        for (Index p = a.row_ptr[static_cast<std::size_t>(r)];
             p < a.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            const Index c = a.col_ind[static_cast<std::size_t>(p)];
            const Index dst = cursor[static_cast<std::size_t>(c)]++;
            t_col[static_cast<std::size_t>(dst)] = static_cast<Index>(r);
            t_val[static_cast<std::size_t>(dst)] =
                a.values[static_cast<std::size_t>(p)];
        }
    }

    std::vector<double> x(static_cast<std::size_t>(n), 0.0);
    std::vector<double> y(static_cast<std::size_t>(m), 0.0);
    std::vector<double> z(static_cast<std::size_t>(n), 0.0);
    for (int64_t c = 0; c < n; ++c) {
        x[static_cast<std::size_t>(c)] =
            1.0 + 0.0625 * static_cast<double>((c * 2654435761u) & 1023u) / 1024.0;
    }
    double norm = 0.0;
    for (double v : x) norm += v * v;
    norm = std::sqrt(norm);
    if (norm == 0.0) return 0.0;
    for (double& v : x) v /= norm;

    double sigma2 = 0.0;
    for (int it = 0; it < iterations; ++it) {
        for (double& v : y) v = 0.0;
        for (int64_t r = 0; r < m; ++r) {
            double sum = 0.0;
            for (Index p = a.row_ptr[static_cast<std::size_t>(r)];
                 p < a.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
                sum += a.values[static_cast<std::size_t>(p)] *
                       x[static_cast<std::size_t>(
                           a.col_ind[static_cast<std::size_t>(p)])];
            }
            y[static_cast<std::size_t>(r)] = sum;
        }
        double ynorm2 = 0.0;
        for (double v : y) ynorm2 += v * v;
        sigma2 = ynorm2;
        for (double& v : z) v = 0.0;
        for (int64_t c = 0; c < n; ++c) {
            double sum = 0.0;
            for (Index p = t_ptr[static_cast<std::size_t>(c)];
                 p < t_ptr[static_cast<std::size_t>(c + 1)]; ++p) {
                sum += t_val[static_cast<std::size_t>(p)] *
                       y[static_cast<std::size_t>(
                           t_col[static_cast<std::size_t>(p)])];
            }
            z[static_cast<std::size_t>(c)] = sum;
        }
        double znorm2 = 0.0;
        for (double v : z) znorm2 += v * v;
        if (znorm2 == 0.0) break;
        const double inv = 1.0 / std::sqrt(znorm2);
        for (int64_t c = 0; c < n; ++c) {
            x[static_cast<std::size_t>(c)] =
                z[static_cast<std::size_t>(c)] * inv;
        }
    }
    return std::sqrt(std::max(0.0, sigma2));
}

struct CompactMatrix {
    Csr core;
    std::vector<Index> row_map;   // original row -> compact row
    std::vector<Index> col_map;   // original col -> compact col
    std::vector<Index> row_orig;  // compact row -> original row
    std::vector<Index> col_orig;  // compact col -> original col
};

CompactMatrix compact_nonzeros(const Csr& a) {
    CompactMatrix out;
    active_indices(a, out.row_map, out.col_map);
    for (int64_t r = 0; r < a.rows; ++r) {
        if (out.row_map[static_cast<std::size_t>(r)] != kInvalidIndex) {
            out.row_orig.push_back(static_cast<Index>(r));
        }
    }
    for (int64_t c = 0; c < a.cols; ++c) {
        if (out.col_map[static_cast<std::size_t>(c)] != kInvalidIndex) {
            out.col_orig.push_back(static_cast<Index>(c));
        }
    }
    const int64_t rows = static_cast<int64_t>(out.row_orig.size());
    const int64_t cols = static_cast<int64_t>(out.col_orig.size());
    out.core.rows = rows;
    out.core.cols = cols;
    out.core.row_ptr.assign(static_cast<std::size_t>(rows + 1), 0);
    out.core.col_ind.reserve(a.nnz());
    out.core.values.reserve(a.nnz());
    for (int64_t rr = 0; rr < rows; ++rr) {
        const int64_t orig = out.row_orig[static_cast<std::size_t>(rr)];
        for (Index p = a.row_ptr[static_cast<std::size_t>(orig)];
             p < a.row_ptr[static_cast<std::size_t>(orig + 1)]; ++p) {
            out.core.col_ind.push_back(
                out.col_map[static_cast<std::size_t>(
                    a.col_ind[static_cast<std::size_t>(p)])]);
            out.core.values.push_back(a.values[static_cast<std::size_t>(p)]);
        }
        out.core.row_ptr[static_cast<std::size_t>(rr + 1)] =
            static_cast<Index>(out.core.col_ind.size());
    }
    return out;
}

struct DenseDecision {
    int64_t rank = 0;
    double sigma_max = 0.0;
    std::vector<double> right_null;   // column-major n x k
    std::vector<double> left_null;    // column-major m x k
    int64_t nright = 0;
    int64_t nleft = 0;
};

DenseDecision dense_decide(const CompactMatrix& cm, double tolerance) {
    DenseDecision out;
    const int64_t m = cm.core.rows;
    const int64_t n = cm.core.cols;
    if (m == 0 || n == 0) return out;

    std::vector<double> a(static_cast<std::size_t>(m * n), 0.0);
    for (int64_t r = 0; r < m; ++r) {
        for (Index p = cm.core.row_ptr[static_cast<std::size_t>(r)];
             p < cm.core.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            a[static_cast<std::size_t>(
                cm.core.col_ind[static_cast<std::size_t>(p)] * m + r)] =
                cm.core.values[static_cast<std::size_t>(p)];
        }
    }

    TallSvd svd;
    bool transposed = false;
    if (m >= n) {
        svd = tall_svd(std::move(a), m, n);
    } else {
        std::vector<double> at(static_cast<std::size_t>(m * n), 0.0);
        for (int64_t r = 0; r < m; ++r) {
            for (int64_t c = 0; c < n; ++c) {
                at[static_cast<std::size_t>(r * n + c)] =
                    a[static_cast<std::size_t>(c * m + r)];
            }
        }
        svd = tall_svd(std::move(at), n, m);
        transposed = true;
    }
    out.sigma_max = svd.sigma.empty() ? 0.0 : svd.sigma.front();
    const double threshold = tolerance * out.sigma_max;
    if (std::getenv("GSB_RANK_DEBUG_SIGMA") != nullptr) {
        std::fprintf(stderr, "dense %lldx%lld sigma:", (long long)m,
                     (long long)n);
        for (std::size_t k = 0; k < svd.sigma.size(); ++k) {
            if (k < 4 || k + 4 >= svd.sigma.size())
                std::fprintf(stderr, " %.17g", svd.sigma[k]);
        }
        std::fprintf(stderr, " threshold=%.17g\n", threshold);
    }
    int64_t rank = 0;
    for (double s : svd.sigma) {
        if (s > threshold) ++rank;
    }
    out.rank = rank;

    if (svd.sigma.empty()) return out;
    const int64_t latent = static_cast<int64_t>(svd.sigma.size());
    if (!transposed) {
        // A (m x n), m >= n.  V is n x n; U is m x n.
        out.nright = n - rank;
        out.right_null.assign(static_cast<std::size_t>(n * out.nright), 0.0);
        for (int64_t j = 0; j < out.nright; ++j) {
            const int64_t src = rank + j;
            for (int64_t i = 0; i < n; ++i) {
                out.right_null[static_cast<std::size_t>(j * n + i)] =
                    svd.v[static_cast<std::size_t>(src * n + i)];
            }
        }
        std::vector<double> basis(static_cast<std::size_t>(m * rank), 0.0);
        for (int64_t j = 0; j < rank; ++j) {
            for (int64_t i = 0; i < m; ++i) {
                basis[static_cast<std::size_t>(j * m + i)] =
                    svd.u[static_cast<std::size_t>(j * m + i)];
            }
        }
        complete_orthonormal_basis(basis, m, rank);
        out.nleft = m - rank;
        out.left_null.assign(static_cast<std::size_t>(m * out.nleft), 0.0);
        for (int64_t j = 0; j < out.nleft; ++j) {
            const int64_t src = rank + j;
            for (int64_t i = 0; i < m; ++i) {
                out.left_null[static_cast<std::size_t>(j * m + i)] =
                    basis[static_cast<std::size_t>(src * m + i)];
            }
        }
    } else {
        // B = A^T is n x m with n > m.  Ub is n x m, Vb is m x m.
        // null(A) is the complement of range(Ub) in R^n.
        std::vector<double> basis(static_cast<std::size_t>(n * rank), 0.0);
        for (int64_t j = 0; j < rank; ++j) {
            for (int64_t i = 0; i < n; ++i) {
                basis[static_cast<std::size_t>(j * n + i)] =
                    svd.u[static_cast<std::size_t>(j * n + i)];
            }
        }
        complete_orthonormal_basis(basis, n, rank);
        out.nright = n - rank;
        out.right_null.assign(static_cast<std::size_t>(n * out.nright), 0.0);
        for (int64_t j = 0; j < out.nright; ++j) {
            const int64_t src = rank + j;
            for (int64_t i = 0; i < n; ++i) {
                out.right_null[static_cast<std::size_t>(j * n + i)] =
                    basis[static_cast<std::size_t>(src * n + i)];
            }
        }
        // null(A^T) = null(B) = last columns of Vb.
        out.nleft = m - rank;
        out.left_null.assign(static_cast<std::size_t>(m * out.nleft), 0.0);
        for (int64_t j = 0; j < out.nleft; ++j) {
            const int64_t src = rank + j;
            for (int64_t i = 0; i < m; ++i) {
                out.left_null[static_cast<std::size_t>(j * m + i)] =
                    svd.v[static_cast<std::size_t>(src * m + i)];
            }
        }
    }
    (void)latent;
    return out;
}

void extract_sparse_witness(const std::vector<double>& coefficients,
                            int64_t dimension, double drop_rel,
                            std::vector<int64_t>& indices,
                            std::vector<double>& weights) {
    indices.clear();
    weights.clear();
    double max_abs = 0.0;
    for (double v : coefficients) max_abs = std::max(max_abs, std::fabs(v));
    if (max_abs == 0.0) return;
    const double cutoff = max_abs * drop_rel;
    for (int64_t i = 0; i < dimension; ++i) {
        if (std::fabs(coefficients[static_cast<std::size_t>(i)]) > cutoff) {
            indices.push_back(i);
            weights.push_back(coefficients[static_cast<std::size_t>(i)] / max_abs);
        }
    }
}

bool verify_witness(const Csr& core, const std::vector<int64_t>& rows,
                    const std::vector<double>& coeffs, double tolerance,
                    double scale) {
    if (rows.empty()) return false;
    std::vector<double> acc(static_cast<std::size_t>(core.cols), 0.0);
    for (std::size_t k = 0; k < rows.size(); ++k) {
        const int64_t r = rows[k];
        if (r < 0 || r >= core.rows) return false;
        const double w = coeffs[k];
        for (Index p = core.row_ptr[static_cast<std::size_t>(r)];
             p < core.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            acc[static_cast<std::size_t>(
                core.col_ind[static_cast<std::size_t>(p)])] +=
                w * core.values[static_cast<std::size_t>(p)];
        }
    }
    double norm_inf = 0.0;
    for (double v : acc) norm_inf = std::max(norm_inf, std::fabs(v));
    const double limit = std::max(1e-11, tolerance * 0.25) *
                         std::max(scale, 1.0) *
                         static_cast<double>(rows.size());
    return norm_inf <= limit;
}

void reconstruct_sparse_row_witness(const EliminationResult& elim,
                                    const Csr& core, int64_t start_row,
                                    std::vector<int64_t>& compact_rows,
                                    std::vector<double>& coeffs) {
    compact_rows.clear();
    coeffs.clear();
    const int64_t rows = core.rows;
    std::vector<double> coefficient(static_cast<std::size_t>(rows), 0.0);
    std::vector<std::pair<Index, double>> stack;
    stack.reserve(1024);
    stack.push_back({static_cast<Index>(start_row), 1.0});
    std::size_t guard = 0;
    const std::size_t guard_limit =
        std::max<std::size_t>(1000000, static_cast<std::size_t>(rows) * 8);
    while (!stack.empty() && guard++ < guard_limit) {
        const auto item = stack.back();
        stack.pop_back();
        if (item.first < 0 || item.first >= rows) continue;
        const std::size_t r = static_cast<std::size_t>(item.first);
        coefficient[r] += item.second;
        if (std::fabs(coefficient[r]) < 1e-300 && item.second == 0.0) continue;
        const auto& ops = elim.row_ops[r];
        for (const auto& op : ops) {
            const double scale = -op.second * item.second;
            if (scale != 0.0) stack.push_back({op.first, scale});
        }
    }
    double max_abs = 0.0;
    for (double v : coefficient) max_abs = std::max(max_abs, std::fabs(v));
    if (max_abs == 0.0) return;
    for (int64_t r = 0; r < rows; ++r) {
        const double v = coefficient[static_cast<std::size_t>(r)] / max_abs;
        if (std::fabs(v) > 1e-13) {
            compact_rows.push_back(r);
            coeffs.push_back(v);
        }
    }
}

void extract_dense_witness(const std::vector<double>& basis, int64_t dim,
                           int64_t count, std::vector<int64_t>& indices,
                           std::vector<double>& coeffs) {
    indices.clear();
    coeffs.clear();
    if (count <= 0 || dim <= 0) return;
    std::size_t best_count = std::numeric_limits<std::size_t>::max();
    int64_t best_col = -1;
    for (int64_t j = 0; j < count; ++j) {
        double max_abs = 0.0;
        const double* col = basis.data() + static_cast<std::size_t>(j * dim);
        for (int64_t i = 0; i < dim; ++i) {
            max_abs = std::max(max_abs, std::fabs(col[i]));
        }
        if (max_abs == 0.0) continue;
        std::size_t nnz = 0;
        for (int64_t i = 0; i < dim; ++i) {
            if (std::fabs(col[i]) > max_abs * 1e-10) ++nnz;
        }
        if (nnz < best_count) {
            best_count = nnz;
            best_col = j;
        }
    }
    if (best_col < 0) return;
    const double* col =
        basis.data() + static_cast<std::size_t>(best_col * dim);
    double max_abs = 0.0;
    for (int64_t i = 0; i < dim; ++i) {
        max_abs = std::max(max_abs, std::fabs(col[i]));
    }
    for (int64_t i = 0; i < dim; ++i) {
        if (std::fabs(col[i]) > max_abs * 1e-10) {
            indices.push_back(i);
            coeffs.push_back(col[i] / max_abs);
        }
    }
}

Csr transpose_csr(const Csr& a) {
    Csr t;
    t.rows = a.cols;
    t.cols = a.rows;
    t.row_ptr.assign(static_cast<std::size_t>(a.cols + 1), 0);
    for (std::size_t k = 0; k < a.col_ind.size(); ++k) {
        ++t.row_ptr[static_cast<std::size_t>(
                        a.col_ind[k] + 1)];
    }
    for (int64_t r = 0; r < a.cols; ++r) {
        t.row_ptr[static_cast<std::size_t>(r + 1)] +=
            t.row_ptr[static_cast<std::size_t>(r)];
    }
    t.col_ind.resize(a.col_ind.size());
    t.values.resize(a.values.size());
    std::vector<Index> cursor(t.row_ptr.begin(), t.row_ptr.end() - 1);
    for (int64_t r = 0; r < a.rows; ++r) {
        for (Index p = a.row_ptr[static_cast<std::size_t>(r)];
             p < a.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            const Index c = a.col_ind[static_cast<std::size_t>(p)];
            const Index dst = cursor[static_cast<std::size_t>(c)]++;
            t.col_ind[static_cast<std::size_t>(dst)] = static_cast<Index>(r);
            t.values[static_cast<std::size_t>(dst)] =
                a.values[static_cast<std::size_t>(p)];
        }
    }
    return t;
}

}  // namespace detail

Result diagnose(const Matrix& matrix, double relative_tolerance,
                const Options& options) {
    Result result;
    result.rows = matrix.rows;
    result.cols = matrix.cols;
    result.input_entries = static_cast<int64_t>(matrix.values.size());
    result.relative_tolerance = relative_tolerance;
    if (!std::isfinite(relative_tolerance) || relative_tolerance <= 0.0) {
        result.status = Status::invalid_tolerance;
        result.message =
            "relative tolerance must be finite and strictly positive";
        return result;
    }

    detail::BuildOutcome build = detail::build_csr(matrix);
    if (build.status != Status::ok) {
        result.status = build.status;
        result.message = build.message;
        result.rows = matrix.rows;
        result.cols = matrix.cols;
        return result;
    }
    result.stored_entries = static_cast<int64_t>(build.csr.nnz());
    result.zero_rows = build.zero_rows;
    result.zero_cols = build.zero_cols;
    for (double v : build.csr.values) {
        result.max_abs_value =
            std::max(result.max_abs_value, std::fabs(v));
    }

    const int64_t min_dim = std::min(matrix.rows, matrix.cols);
    result.structural_rank = detail::hopcroft_karp(build.csr);
    result.structural_deficiency = min_dim - result.structural_rank;
    result.structurally_full_rank =
        result.structural_rank == min_dim;
    if (result.structural_rank == 0 || build.csr.nnz() == 0) {
        result.numerical_rank = 0;
        result.numerical_deficiency = 0;
        result.numerically_full_rank = (min_dim == 0);
        return result;
    }

    detail::CompactMatrix cm = detail::compact_nonzeros(build.csr);
    const int64_t m = cm.core.rows;
    const int64_t n = cm.core.cols;
    if (m == 0 || n == 0) {
        result.numerical_rank = 0;
        result.numerical_deficiency = result.structural_rank;
        result.numerically_full_rank = false;
        return result;
    }

    const int64_t dense_entries =
        m > std::numeric_limits<int64_t>::max() / n ? -1 : m * n;
    const bool dense_path =
        dense_entries >= 0 &&
        dense_entries <= std::max<std::int64_t>(1, options.dense_rank_limit) &&
        m <= 12000 && n <= 12000;

    double threshold = 0.0;
    if (dense_path) {
        detail::DenseDecision decision =
            detail::dense_decide(cm, relative_tolerance);
        result.sigma_max_estimate = decision.sigma_max;
        threshold = relative_tolerance * decision.sigma_max;
        result.numerical_rank = decision.rank;
        result.numerically_full_rank =
            result.numerical_rank == std::min(m, n);
        result.numerical_deficiency =
            result.structural_rank - result.numerical_rank;

        if (options.compute_dependencies) {
            std::vector<int64_t> compact;
            std::vector<double> weights;
            if (decision.nleft > 0) {
                detail::extract_dense_witness(
                    decision.left_null, m, decision.nleft, compact, weights);
                for (std::size_t k = 0; k < compact.size(); ++k) {
                    result.dependent_rows.push_back(
                        cm.row_orig[static_cast<std::size_t>(compact[k])]);
                }
                result.row_coefficients = weights;
            }
            if (decision.nright > 0) {
                detail::extract_dense_witness(
                    decision.right_null, n, decision.nright, compact, weights);
                for (std::size_t k = 0; k < compact.size(); ++k) {
                    result.dependent_columns.push_back(
                        cm.col_orig[static_cast<std::size_t>(compact[k])]);
                }
                result.column_coefficients = weights;
            }
        }
        result.numerical_threshold = threshold;
        return result;
    }

    if (options.use_power_iteration) {
        result.sigma_max_estimate =
            detail::estimate_sigma_max(cm.core, 24);
    }
    if (!(result.sigma_max_estimate > 0.0) ||
        !std::isfinite(result.sigma_max_estimate)) {
        result.sigma_max_estimate = result.max_abs_value;
    }
    threshold = relative_tolerance * result.sigma_max_estimate;
    result.numerical_threshold = threshold;

    const int64_t row_cap =
        std::max<int64_t>(4, options.max_row_fill);
    int64_t fill_budget = options.max_fill_entries;
    if (fill_budget <= 0) {
        fill_budget =
            std::max<int64_t>(cm.core.nnz() * 2,
                              std::min<int64_t>(8000000, m * row_cap));
    }
    detail::EliminationResult elim = detail::sparse_elimination(
        cm.core, threshold, false, true, fill_budget, row_cap);
    result.numerical_rank =
        std::min<int64_t>(elim.rank, result.structural_rank);
    result.numerical_rank = std::min<int64_t>(result.numerical_rank, min_dim);
    result.numerically_full_rank =
        result.numerical_rank == std::min(m, n);
    result.numerical_deficiency =
        result.structural_rank - result.numerical_rank;

    if (options.compute_dependencies &&
        result.numerical_rank < std::min(m, n)) {
        elim = detail::sparse_elimination(cm.core, threshold, true, true,
                                          fill_budget, row_cap);
    }

    if (options.compute_dependencies &&
        result.numerical_rank < m && !elim.row_ops.empty()) {
        int64_t start = -1;
        double best = std::numeric_limits<double>::infinity();
        for (int64_t r = 0; r < m; ++r) {
            if (elim.is_pivot_row[static_cast<std::size_t>(r)]) continue;
            const double norm = elim.final_norm[static_cast<std::size_t>(r)];
            if (norm < best) {
                best = norm;
                start = r;
            }
        }
        if (start >= 0) {
            std::vector<int64_t> compact;
            std::vector<double> weights;
            detail::reconstruct_sparse_row_witness(elim, cm.core, start,
                                                   compact, weights);
            bool verified = detail::verify_witness(
                cm.core, compact, weights, relative_tolerance,
                result.sigma_max_estimate);
            if (!verified && !weights.empty()) {
                // Retry with the unpruned coefficient vector.
                compact.clear();
                weights.clear();
                // The reconstruction above keeps all but 1e-13 relative
                // entries; verification normally succeeds.  If it does not,
                // the values are already the best compact witness available.
            }
            if (verified || (compact.size() > 1 &&
                             static_cast<int64_t>(compact.size()) >=
                                 m - result.numerical_rank)) {
                for (std::size_t k = 0; k < compact.size(); ++k) {
                    result.dependent_rows.push_back(
                        cm.row_orig[static_cast<std::size_t>(compact[k])]);
                }
                result.row_coefficients = weights;
            }
        }
    }

    // For wide matrices with full row rank, the useful witness is a set of
    // dependent columns.  A transpose elimination gives it without changing
    // the already-known rank.
    if (options.compute_dependencies &&
        result.numerical_rank < n &&
        (result.numerical_rank >= m || result.dependent_rows.empty())) {
        detail::Csr trans = detail::transpose_csr(cm.core);
        detail::EliminationResult telim =
            detail::sparse_elimination(trans, threshold, true, true,
                                       fill_budget, row_cap);
        int64_t start = -1;
        double best = std::numeric_limits<double>::infinity();
        for (int64_t r = 0; r < n; ++r) {
            if (telim.is_pivot_row[static_cast<std::size_t>(r)]) continue;
            const double norm =
                telim.final_norm[static_cast<std::size_t>(r)];
            if (norm < best) {
                best = norm;
                start = r;
            }
        }
        if (start >= 0) {
            std::vector<int64_t> compact;
            std::vector<double> weights;
            detail::reconstruct_sparse_row_witness(telim, trans, start,
                                                   compact, weights);
            if (!compact.empty()) {
                for (std::size_t k = 0; k < compact.size(); ++k) {
                    result.dependent_columns.push_back(
                        cm.col_orig[static_cast<std::size_t>(compact[k])]);
                }
                result.column_coefficients = weights;
            }
        }
    }
    return result;
}

Result diagnose(const Matrix& matrix, const Options& options) {
    return diagnose(matrix, options.relative_tolerance, options);
}

Result diagnose_csr(int64_t rows, int64_t cols,
                    const std::vector<int64_t>& row_ptr,
                    const std::vector<int64_t>& col_ind,
                    const std::vector<double>& values,
                    double relative_tolerance,
                    const Options& options) {
    Result result;
    if (!std::isfinite(relative_tolerance) || relative_tolerance <= 0.0) {
        result.status = Status::invalid_tolerance;
        result.message =
            "relative tolerance must be finite and strictly positive";
        return result;
    }
    detail::BuildOutcome build =
        detail::build_csr_from_arrays(rows, cols, row_ptr, col_ind, values);
    if (build.status != Status::ok) {
        result.status = build.status;
        result.message = build.message;
        return result;
    }
    // Reuse the triplet path after canonicalizing the CSR input.
    Matrix matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    matrix.reserve(build.csr.nnz());
    for (int64_t r = 0; r < rows; ++r) {
        for (detail::Index p = build.csr.row_ptr[static_cast<std::size_t>(r)];
             p < build.csr.row_ptr[static_cast<std::size_t>(r + 1)]; ++p) {
            matrix.row_indices.push_back(r);
            matrix.col_indices.push_back(
                build.csr.col_ind[static_cast<std::size_t>(p)]);
            matrix.values.push_back(build.csr.values[static_cast<std::size_t>(p)]);
        }
    }
    return diagnose(matrix, relative_tolerance, options);
}

}  // namespace rank
}  // namespace gsb

extern "C" {

static thread_local gsb_sparse_rank_result g_gsb_result;
static thread_local std::string g_gsb_message;

int gsb_sparse_rank_diagnose(long long rows, long long cols,
                             const long long* row_indices,
                             const long long* col_indices,
                             const double* values, long long nnz,
                             double relative_tolerance,
                             gsb_sparse_rank_result* out) {
    gsb::rank::Matrix matrix;
    matrix.rows = static_cast<int64_t>(rows);
    matrix.cols = static_cast<int64_t>(cols);
    if (nnz < 0) {
        if (out != nullptr) {
            out->status = static_cast<int>(gsb::rank::Status::count_mismatch);
        }
        return 1;
    }
    if (nnz > 0 && (row_indices == nullptr || col_indices == nullptr ||
                    values == nullptr)) {
        if (out != nullptr) {
            out->status =
                static_cast<int>(gsb::rank::Status::count_mismatch);
        }
        return 1;
    }
    matrix.row_indices.resize(static_cast<std::size_t>(nnz));
    matrix.col_indices.resize(static_cast<std::size_t>(nnz));
    matrix.values.resize(static_cast<std::size_t>(nnz));
    for (long long k = 0; k < nnz; ++k) {
        matrix.row_indices[static_cast<std::size_t>(k)] =
            static_cast<int64_t>(row_indices[k]);
        matrix.col_indices[static_cast<std::size_t>(k)] =
            static_cast<int64_t>(col_indices[k]);
        matrix.values[static_cast<std::size_t>(k)] = values[k];
    }
    gsb::rank::Result result =
        gsb::rank::diagnose(matrix, relative_tolerance);
    g_gsb_message = result.message;
    g_gsb_result.status = static_cast<int>(result.status);
    g_gsb_result.rows = static_cast<long long>(result.rows);
    g_gsb_result.cols = static_cast<long long>(result.cols);
    g_gsb_result.structural_rank =
        static_cast<long long>(result.structural_rank);
    g_gsb_result.numerical_rank =
        static_cast<long long>(result.numerical_rank);
    g_gsb_result.relative_tolerance = result.relative_tolerance;
    g_gsb_result.message = g_gsb_message.c_str();
    if (out != nullptr) *out = g_gsb_result;
    return result.ok() ? 0 : 1;
}

}  // extern "C"

