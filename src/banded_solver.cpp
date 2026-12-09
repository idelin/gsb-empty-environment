#include "banded/banded.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(__APPLE__) && defined(BANDED_USE_ACCELERATE)
#include <Accelerate/Accelerate.h>
#endif

namespace banded {
namespace {

constexpr double kDoubleInf = std::numeric_limits<double>::infinity();

inline bool finite(double v) { return std::isfinite(v); }

// Neumaier compensated summation.  Keeping the correction separate is
// important for very long sums (n up to 5e5) of row-scaled determinants.
struct CompensatedSum {
    double sum = 0.0;
    double correction = 0.0;

    inline void add(double value) {
        const double t = sum + value;
        if (std::fabs(sum) >= std::fabs(value)) {
            correction += (sum - t) + value;
        } else {
            correction += (value - t) + sum;
        }
        sum = t;
    }

    inline double value() const { return sum + correction; }
};

void swap_rows(double* b, int ldb, int i, int j, int nrhs) {
    if (i == j) return;
    double* ri = b + static_cast<std::size_t>(i) * ldb;
    double* rj = b + static_cast<std::size_t>(j) * ldb;
    for (int k = 0; k < nrhs; ++k) std::swap(ri[k], rj[k]);
}

// -------------------------------------------------------------------------
// Small BLAS facade.  Accelerate's BLAS dispatches these to the AMX/NEON
// kernels; the fallback is used only on non-Apple builds.
// -------------------------------------------------------------------------

void gemm_row(int m, int n, int k, double alpha, const double* a, int lda,
              const double* b, int ldb, double beta, double* c, int ldc) {
#if defined(__APPLE__) && defined(BANDED_USE_ACCELERATE)
    cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, m, n, k, alpha, a,
                lda, b, ldb, beta, c, ldc);
#else
    if (beta == 0.0) {
        for (int i = 0; i < m; ++i)
            for (int j = 0; j < n; ++j) c[static_cast<long>(i) * ldc + j] = 0.0;
    } else if (beta != 1.0) {
        for (int i = 0; i < m; ++i)
            for (int j = 0; j < n; ++j) c[static_cast<long>(i) * ldc + j] *= beta;
    }
    for (int i = 0; i < m; ++i) {
        for (int p = 0; p < k; ++p) {
            const double aip = alpha * a[static_cast<long>(i) * lda + p];
            const double* bp = b + static_cast<long>(p) * ldb;
            double* ci = c + static_cast<long>(i) * ldc;
            for (int j = 0; j < n; ++j) ci[j] += aip * bp[j];
        }
    }
#endif
}

void gemm_col(int m, int n, int k, double alpha, const double* a, int lda,
              const double* b, int ldb, double beta, double* c, int ldc) {
#if defined(__APPLE__) && defined(BANDED_USE_ACCELERATE)
    cblas_dgemm(CblasColMajor, CblasNoTrans, CblasNoTrans, m, n, k, alpha, a,
                lda, b, ldb, beta, c, ldc);
#else
    if (beta == 0.0) {
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < m; ++i) c[static_cast<long>(j) * ldc + i] = 0.0;
    } else if (beta != 1.0) {
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < m; ++i) c[static_cast<long>(j) * ldc + i] *= beta;
    }
    for (int p = 0; p < k; ++p) {
        const double* ap = a + static_cast<long>(p) * lda;
        const double* bp = b + static_cast<long>(p) * ldb;
        for (int j = 0; j < n; ++j) {
            const double bpj = alpha * bp[j];
            double* cj = c + static_cast<long>(j) * ldc;
            for (int i = 0; i < m; ++i) cj[i] += ap[i] * bpj;
        }
    }
#endif
}

void trsm_row_lower_unit(int m, int n, const double* a, int lda, double* b,
                         int ldb) {
#if defined(__APPLE__) && defined(BANDED_USE_ACCELERATE)
    cblas_dtrsm(CblasRowMajor, CblasLeft, CblasLower, CblasNoTrans, CblasUnit,
                m, n, 1.0, a, lda, b, ldb);
#else
    for (int i = 0; i < m; ++i) {
        double* bi = b + static_cast<long>(i) * ldb;
        const double* ai = a + static_cast<long>(i) * lda;
        for (int j = 0; j < i; ++j) {
            const double aij = ai[j];
            if (aij == 0.0) continue;
            const double* bj = b + static_cast<long>(j) * ldb;
            for (int k = 0; k < n; ++k) bi[k] -= aij * bj[k];
        }
    }
#endif
}

void trsm_row_upper_nonunit(int m, int n, const double* a, int lda, double* b,
                            int ldb) {
#if defined(__APPLE__) && defined(BANDED_USE_ACCELERATE)
    cblas_dtrsm(CblasRowMajor, CblasLeft, CblasUpper, CblasNoTrans,
                CblasNonUnit, m, n, 1.0, a, lda, b, ldb);
#else
    for (int i = m - 1; i >= 0; --i) {
        double* bi = b + static_cast<long>(i) * ldb;
        const double* ai = a + static_cast<long>(i) * lda;
        const double diag = ai[i];
        for (int j = i + 1; j < m; ++j) {
            const double aij = ai[j];
            if (aij == 0.0) continue;
            const double* bj = b + static_cast<long>(j) * ldb;
            for (int k = 0; k < n; ++k) bi[k] -= aij * bj[k];
        }
        for (int k = 0; k < n; ++k) bi[k] /= diag;
    }
#endif
}

void trsm_col_lower_unit(int m, int n, const double* a, int lda, double* b,
                         int ldb) {
#if defined(__APPLE__) && defined(BANDED_USE_ACCELERATE)
    cblas_dtrsm(CblasColMajor, CblasLeft, CblasLower, CblasNoTrans, CblasUnit,
                m, n, 1.0, a, lda, b, ldb);
#else
    for (int j = 0; j < n; ++j) {
        double* bj = b + static_cast<long>(j) * ldb;
        for (int i = 0; i < m; ++i) {
            double s = bj[i];
            for (int p = 0; p < i; ++p)
                s -= a[static_cast<long>(p) * lda + i] * bj[p];
            bj[i] = s;
        }
    }
#endif
}

}  // namespace

// -------------------------------------------------------------------------

struct Factorization::Impl {
    int n = 0;
    int kl = 0;
    int ku = 0;
    int ld = 0;
    int width = 0;   // 2*kl+ku+1 combined logical column width
    int compact = 0; // kl+ku+1
    double* data = nullptr;
    std::vector<double> fill;   // top kl logical rows per column
    std::vector<double> whole;  // optional contiguous combined storage
    std::vector<double> original;  // compact original, if retained
    std::vector<double> row_scale;
    std::vector<int> piv;
    std::vector<double> column_sum;
    bool factored = false;
    bool whole_mode = false;
    bool has_original = false;
    Options options;

    double log_abs_det = 0.0;
    int det_sign = 0;
    double norm1_a = 0.0;

    inline double slot(int col, int idx) const {
        if (whole_mode) return whole[static_cast<std::size_t>(col) * width + idx];
        if (idx < kl) return fill[static_cast<std::size_t>(col) * kl + idx];
        return data[static_cast<std::size_t>(col) * ld + (idx - kl)];
    }

    inline void set_slot(int col, int idx, double v) {
        if (whole_mode) {
            whole[static_cast<std::size_t>(col) * width + idx] = v;
        } else if (idx < kl) {
            fill[static_cast<std::size_t>(col) * kl + idx] = v;
        } else {
            data[static_cast<std::size_t>(col) * ld + (idx - kl)] = v;
        }
    }

    Status validate(const BandMatrix& a) {
        if (a.n <= 0) return Status::invalid_dimension;
        if (a.kl < 0 || a.ku < 0 || a.kl >= a.n || a.ku >= a.n)
            return Status::invalid_bandwidth;
        if (a.ld < a.kl + a.ku + 1) return Status::invalid_stride;
        if (a.data == nullptr) return Status::null_pointer;
        return Status::ok;
    }

    // Scan the input once, validating finiteness, computing row scales for
    // scaled partial pivoting, and the exact 1-norm of A.
    Status analyze(const BandMatrix& a) {
        n = a.n;
        kl = a.kl;
        ku = a.ku;
        ld = a.ld;
        compact = kl + ku + 1;
        width = 2 * kl + ku + 1;
        data = a.data;
        row_scale.assign(static_cast<std::size_t>(n), 0.0);
        column_sum.assign(static_cast<std::size_t>(n), 0.0);

        for (int j = 0; j < n; ++j) {
            const double* cptr = data + static_cast<std::size_t>(j) * ld;
            const int i0 = std::max(0, j - ku);
            const int i1 = std::min(n - 1, j + kl);
            CompensatedSum csum;
            for (int i = i0; i <= i1; ++i) {
                const double v = cptr[ku + i - j];
                if (!finite(v)) return Status::non_finite_input;
                const double av = std::fabs(v);
                if (av > row_scale[i]) row_scale[i] = av;
                csum.add(av);
            }
            column_sum[j] = csum.value();
        }
        norm1_a = 0.0;
        for (int j = 0; j < n; ++j)
            if (column_sum[j] > norm1_a) norm1_a = column_sum[j];
        if (!finite(norm1_a)) return Status::non_finite_input;
        return Status::ok;
    }

    void retain_original(const BandMatrix& a) {
        original.resize(static_cast<std::size_t>(n) * compact);
        for (int j = 0; j < n; ++j) {
            std::memcpy(original.data() + static_cast<std::size_t>(j) * compact,
                        a.data + static_cast<std::size_t>(j) * a.ld,
                        static_cast<std::size_t>(compact) * sizeof(double));
        }
        has_original = true;
    }

    // Copy the compact band into contiguous combined storage.  This mode
    // leaves the caller's matrix untouched.
    Status build_whole(const BandMatrix& a) {
        whole.assign(static_cast<std::size_t>(n) * width, 0.0);
        for (int j = 0; j < n; ++j) {
            double* dst = whole.data() + static_cast<std::size_t>(j) * width + kl;
            const double* src = a.data + static_cast<std::size_t>(j) * a.ld;
            std::memcpy(dst, src, static_cast<std::size_t>(compact) * sizeof(double));
        }
        whole_mode = true;
        return Status::ok;
    }

    void gather_column(int col, int jj, int rows, int /*panel_ld*/, double* pcol) {
        const int idx0 = kl + ku - jj;
        int rr0 = std::max(0, -idx0);
        int rr1 = std::min(rows, width - idx0);
        if (rr1 <= rr0) {
            std::memset(pcol, 0, static_cast<std::size_t>(rows) * sizeof(double));
            return;
        }
        std::memset(pcol, 0, static_cast<std::size_t>(rr0) * sizeof(double));
        std::memset(pcol + rr1, 0,
                    static_cast<std::size_t>(rows - rr1) * sizeof(double));

        int idx = idx0 + rr0;
        int dst = rr0;
        int count = rr1 - rr0;
        if (whole_mode) {
            const double* src =
                whole.data() + static_cast<std::size_t>(col) * width + idx;
            for (int k = 0; k < count; ++k) pcol[dst + k] = src[k];
        } else {
            if (idx < kl) {
                const int take = std::min(count, kl - idx);
                const double* src =
                    fill.data() + static_cast<std::size_t>(col) * kl + idx;
                for (int k = 0; k < take; ++k) pcol[dst + k] = src[k];
                dst += take;
                idx += take;
                count -= take;
            }
            if (count > 0) {
                const double* src =
                    data + static_cast<std::size_t>(col) * ld + (idx - kl);
                for (int k = 0; k < count; ++k) pcol[dst + k] = src[k];
            }
        }
    }

    void scatter_column(int col, int jj, int rows, int /*panel_ld*/, const double* pcol) {
        const int idx0 = kl + ku - jj;
        int rr0 = std::max(0, -idx0);
        int rr1 = std::min(rows, width - idx0);
        if (rr1 <= rr0) return;
        int idx = idx0 + rr0;
        int src = rr0;
        int count = rr1 - rr0;
        if (whole_mode) {
            double* dst =
                whole.data() + static_cast<std::size_t>(col) * width + idx;
            for (int k = 0; k < count; ++k) dst[k] = pcol[src + k];
        } else {
            if (idx < kl) {
                const int take = std::min(count, kl - idx);
                double* dst =
                    fill.data() + static_cast<std::size_t>(col) * kl + idx;
                for (int k = 0; k < take; ++k) dst[k] = pcol[src + k];
                src += take;
                idx += take;
                count -= take;
            }
            if (count > 0) {
                double* dst = data + static_cast<std::size_t>(col) * ld + (idx - kl);
                for (int k = 0; k < count; ++k) dst[k] = pcol[src + k];
            }
        }
    }

    Status factor_impl() {
        if (n <= 0) return Status::invalid_dimension;
        piv.assign(static_cast<std::size_t>(n), 0);
        bool singular = false;
        bool numerical = false;
        CompensatedSum logdet;
        int sign = 1;

        const int block = (kl > 0) ? kl : std::min(64, n);
        const int panel_rows = std::min(n, block + kl);
        const int panel_cols = std::min(n, block + kl + ku);
        const int panel_ld = panel_rows;
        std::vector<double> panel(static_cast<std::size_t>(panel_ld) * panel_cols);
        const int sub = std::min(24, block);

        for (int kb = 0; kb < n; kb += block) {
            const int rows = std::min(panel_rows, n - kb);
            const int cols = std::min(panel_cols, n - kb);
            const int active_cols = std::min(block, n - kb);

            for (int jj = 0; jj < cols; ++jj) {
                gather_column(kb + jj, jj, rows, panel_ld,
                              panel.data() + static_cast<std::size_t>(jj) * panel_ld);
            }

            for (int c0 = 0; c0 < active_cols; c0 += sub) {
                const int c1 = std::min(c0 + sub, active_cols);
                for (int j = c0; j < c1; ++j) {
                    const int lim = std::min(j + kl, rows - 1);
                    double best = 0.0;
                    int pivot = -1;
                    for (int i = j; i <= lim; ++i) {
                        const double av = std::fabs(panel[static_cast<std::size_t>(j) * panel_ld + i]);
                        const double scale = row_scale[kb + i];
                        if (scale > 0.0) {
                            const double ratio = av / scale;
                            if (ratio > best) {
                                best = ratio;
                                pivot = i;
                            }
                        }
                    }
                    const double pivot_value =
                        (pivot >= 0) ? panel[static_cast<std::size_t>(j) * panel_ld + pivot] : 0.0;
                    if (pivot < 0 || std::fabs(pivot_value) == 0.0 ||
                        std::fabs(pivot_value) <= options.pivot_floor) {
                        singular = true;
                        goto done;
                    }
                    if (pivot != j) {
                        for (int cc = j; cc < cols; ++cc) {
                            double* colp = panel.data() + static_cast<std::size_t>(cc) * panel_ld;
                            std::swap(colp[j], colp[pivot]);
                        }
                        std::swap(row_scale[kb + j], row_scale[kb + pivot]);
                        sign = -sign;
                    }
                    piv[kb + j] = kb + pivot;

                    const double diag = panel[static_cast<std::size_t>(j) * panel_ld + j];
                    if (!finite(diag)) {
                        numerical = true;
                        goto done;
                    }
                    logdet.add(std::log(std::fabs(diag)));
                    if (diag < 0.0) sign = -sign;

                    double* mul = panel.data() + static_cast<std::size_t>(j) * panel_ld;
                    for (int i = j + 1; i <= lim; ++i) {
                        mul[i] /= diag;
                        if (!finite(mul[i])) {
                            numerical = true;
                            goto done;
                        }
                    }
                    // Rank-1 updates over contiguous row segments vectorize
                    // far better than a strided loop over panel columns.
                    for (int cc = j + 1; cc < c1; ++cc) {
                        double* __restrict cp =
                            panel.data() + static_cast<std::size_t>(cc) * panel_ld;
                        const double* __restrict mp = mul;
                        const double u = cp[j];
                        if (u == 0.0) continue;
#pragma clang loop vectorize(enable)
                        for (int i = j + 1; i <= lim; ++i) cp[i] -= u * mp[i];
                    }
                }

                // Apply the panel elimination to the trailing submatrix.
                // A single triangular solve is exactly the sequence of
                // pivot swaps and rank-1 updates for this panel; it also
                // refreshes the pivot rows' U entries, which a plain GEMM
                // would leave stale.
                const int col0 = c1;
                const int col1 = std::min(cols - 1, c1 - 1 + kl + ku);
                const int mm = std::min(rows, c1 + kl) - c0;
                if (col0 <= col1 && mm > 0) {
                    const int kk = c1 - c0;
                    std::vector<double> lpanel(static_cast<std::size_t>(kk) * mm, 0.0);
                    for (int jj = 0; jj < kk; ++jj) {
                        const double* src = panel.data() +
                                            static_cast<std::size_t>(c0 + jj) * panel_ld;
                        for (int ii = jj + 1; ii < mm; ++ii) {
                            if (ii - jj <= kl)
                                lpanel[static_cast<std::size_t>(jj) * mm + ii] =
                                    src[c0 + ii];
                        }
                    }
                    for (int jj = 0; jj < kk; ++jj) {
                        const int pg = piv[kb + c0 + jj] - kb;
                        const int p = pg - c0;
                        if (p != jj && p >= 0 && p < mm) {
                            for (int col = 0; col < jj; ++col)
                                std::swap(lpanel[static_cast<std::size_t>(col) * mm + jj],
                                          lpanel[static_cast<std::size_t>(col) * mm + p]);
                        }
                    }
                    const int ncols = col1 - col0 + 1;
                    trsm_col_lower_unit(kk, ncols, lpanel.data(), mm,
                                        panel.data() +
                                            static_cast<std::size_t>(col0) * panel_ld + c0,
                                        panel_ld);
                    const int msub = mm - kk;
                    if (msub > 0) {
                        gemm_col(msub, ncols, kk, -1.0, lpanel.data() + kk, mm,
                                 panel.data() +
                                     static_cast<std::size_t>(col0) * panel_ld + c0,
                                 panel_ld, 1.0,
                                 panel.data() +
                                     static_cast<std::size_t>(col0) * panel_ld + c1,
                                 panel_ld);
                    }
                }
            }

            for (int jj = 0; jj < cols; ++jj) {
                scatter_column(kb + jj, jj, rows, panel_ld,
                               panel.data() + static_cast<std::size_t>(jj) * panel_ld);
            }
        }

    done:
        if (singular || numerical) {
            factored = false;
            log_abs_det = -kDoubleInf;
            det_sign = 0;
            return singular ? Status::singular_matrix : Status::numerical_failure;
        }
        factored = true;
        log_abs_det = logdet.value();
        det_sign = sign;
        return Status::ok;
    }

    // ---------------------------- solves ---------------------------------

    // Forward substitution with pivoting.  A panel is represented by a dense
    // local unit-lower-triangular matrix whose rows are replayed through the
    // same pivots as the factor.  This turns the otherwise latency-bound
    // band AXPY chain into one TRSM per panel.
    void forward_solve(double* b, int nrhs, int ldb) const {
        const int block = (kl > 0) ? kl : std::min(64, n);
        const int sub = block;
        std::vector<double> lpanel;
        std::vector<double> lkk;
        std::vector<double> lsub;
        for (int c0 = 0; c0 < n; c0 += sub) {
            const int scols = std::min(sub, n - c0);
            const int arows = std::min(sub + kl, n - c0);
            const int msub = arows - scols;
            lpanel.assign(static_cast<std::size_t>(scols) * arows, 0.0);
            for (int j = 0; j < scols; ++j) {
                const int i1 = std::min(arows - 1, j + kl);
                const int col = c0 + j;
                for (int i = j + 1; i <= i1; ++i) {
                    const int off = ku + i - j;
                    lpanel[static_cast<std::size_t>(j) * arows + i] =
                        whole_mode
                            ? whole[static_cast<std::size_t>(col) * width + kl + off]
                            : data[static_cast<std::size_t>(col) * ld + off];
                }
            }

            for (int j = 0; j < scols; ++j) {
                const int pg = piv[c0 + j];
                const int p = pg - c0;
                if (p != j && p >= 0 && p < arows) {
                    for (int col = 0; col < j; ++col) {
                        std::swap(lpanel[static_cast<std::size_t>(col) * arows + j],
                                  lpanel[static_cast<std::size_t>(col) * arows + p]);
                    }
                    swap_rows(b, ldb, c0 + j, pg, nrhs);
                }
            }

            lkk.assign(static_cast<std::size_t>(scols) * scols, 0.0);
            for (int i = 0; i < scols; ++i)
                lkk[static_cast<std::size_t>(i) * scols + i] = 1.0;
            for (int j = 0; j < scols; ++j)
                for (int i = j + 1; i < scols; ++i)
                    lkk[static_cast<std::size_t>(i) * scols + j] =
                        lpanel[static_cast<std::size_t>(j) * arows + i];

            trsm_row_lower_unit(scols, nrhs, lkk.data(), scols,
                                b + static_cast<std::size_t>(c0) * ldb, ldb);

            if (msub > 0) {
                lsub.assign(static_cast<std::size_t>(msub) * scols, 0.0);
                for (int rr = 0; rr < msub; ++rr)
                    for (int j = 0; j < scols; ++j)
                        lsub[static_cast<std::size_t>(rr) * scols + j] =
                            lpanel[static_cast<std::size_t>(j) * arows + scols + rr];
                gemm_row(msub, nrhs, scols, -1.0, lsub.data(), scols,
                         b + static_cast<std::size_t>(c0) * ldb, ldb, 1.0,
                         b + static_cast<std::size_t>(c0 + scols) * ldb, ldb);
            }
        }
    }

    void backward_solve(double* b, int nrhs, int ldb) const {
        const int block = (kl > 0) ? kl : std::min(64, n);
        const int sub = block;
        std::vector<double> udiag;
        std::vector<double> uprev;
        int c0 = ((n - 1) / sub) * sub;
        for (;;) {
            const int scols = std::min(sub, n - c0);
            const int arows = scols;
            udiag.assign(static_cast<std::size_t>(arows) * arows, 0.0);
            for (int r = 0; r < arows; ++r) {
                for (int cc = r; cc < arows; ++cc) {
                    const int off = ku + r - cc;
                    const int col = c0 + cc;
                    if (off >= 0) {
                        udiag[static_cast<std::size_t>(r) * arows + cc] =
                            whole_mode
                                ? whole[static_cast<std::size_t>(col) * width + kl + off]
                                : data[static_cast<std::size_t>(col) * ld + off];
                    } else {
                        udiag[static_cast<std::size_t>(r) * arows + cc] =
                            slot(col, kl + off);
                    }
                }
            }
            trsm_row_upper_nonunit(arows, nrhs, udiag.data(), arows,
                                   b + static_cast<std::size_t>(c0) * ldb, ldb);

            const int q = kl + ku;
            const int count = std::min(q, c0);
            if (count > 0) {
                uprev.assign(static_cast<std::size_t>(count) * scols, 0.0);
                for (int rr = 0; rr < count; ++rr) {
                    // C and A are traversed top-to-bottom; dd is the
                    // distance above the panel, so it decreases as rr grows.
                    const int dd = count - rr;
                    double* dst = uprev.data() + static_cast<std::size_t>(rr) * scols;
                    const int base = kl + ku - dd;
                    const int lim = std::min(scols - 1, base);
                    int data_lim = (dd <= ku) ? std::min(lim, ku - dd) : -1;
                    if (whole_mode) {
                        for (int cc = 0; cc <= lim; ++cc) {
                            const int idx = base - cc;
                            dst[cc] = whole[static_cast<std::size_t>(c0 + cc) * width + idx];
                        }
                    } else {
                        for (int cc = 0; cc <= data_lim; ++cc) {
                            const int off = ku - dd - cc;
                            dst[cc] = data[static_cast<std::size_t>(c0 + cc) * ld + off];
                        }
                        for (int cc = data_lim + 1; cc <= lim; ++cc) {
                            const int idx = base - cc;
                            dst[cc] = fill[static_cast<std::size_t>(c0 + cc) * kl + idx];
                        }
                    }
                }
                gemm_row(count, nrhs, scols, -1.0, uprev.data(), scols,
                         b + static_cast<std::size_t>(c0) * ldb, ldb, 1.0,
                         b + static_cast<std::size_t>(c0 - count) * ldb, ldb);
            }
            if (c0 == 0) break;
            c0 -= sub;
            if (c0 < 0) c0 = 0;
        }
    }

    Status solve_raw(double* b, int nrhs, int ldb) const {
        if (!factored) return Status::singular_matrix;
        forward_solve(b, nrhs, ldb);
        backward_solve(b, nrhs, ldb);
        return Status::ok;
    }

    std::size_t workspace_bytes() const {
        std::size_t bytes = fill.capacity() * sizeof(double);
        bytes += whole.capacity() * sizeof(double);
        bytes += original.capacity() * sizeof(double);
        bytes += row_scale.capacity() * sizeof(double);
        bytes += column_sum.capacity() * sizeof(double);
        bytes += piv.capacity() * sizeof(int);
        // One factor panel plus one solve panel at most.
        bytes += static_cast<std::size_t>(2 * kl + ku + 1) * sizeof(double) * 2;
        return bytes;
    }

    Status estimate_condition(double& inv_norm1, int& solves, Diagnostics* diag) {
        const int qlimit = std::max(1, std::min(options.condition_vectors, 64));
        const int qcap = (n <= 4096) ? std::min(64, n) : qlimit;
        std::vector<double> rhs(static_cast<std::size_t>(n) * qcap);
        std::vector<double> y(static_cast<std::size_t>(n) * qcap);

        // For modest matrices the exact inverse column norms are cheap and
        // remove any estimator ambiguity from the result.
        if (n <= 4096) {
            double best = 0.0;
            for (int base = 0; base < n; base += qcap) {
                const int q = std::min(qcap, n - base);
                std::fill(rhs.begin(), rhs.end(), 0.0);
                for (int i = 0; i < n; ++i)
                    for (int k = 0; k < q; ++k)
                        rhs[static_cast<std::size_t>(i) * qcap + k] =
                            (i == base + k) ? 1.0 : 0.0;
                std::memcpy(y.data(), rhs.data(),
                            static_cast<std::size_t>(n) * qcap * sizeof(double));
                Status st = solve_raw(y.data(), q, qcap);
                if (st != Status::ok) return st;
                solves += q;
                for (int k = 0; k < q; ++k) {
                    CompensatedSum s;
                    for (int i = 0; i < n; ++i)
                        s.add(std::fabs(y[static_cast<std::size_t>(i) * qcap + k]));
                    best = std::max(best, s.value());
                }
            }
            inv_norm1 = best;
            if (diag) diag->condition_solves = solves;
            return Status::ok;
        }

        const int q = qlimit;
        double best = 0.0;
        double best_norm = 0.0;
        std::vector<double> best_y(static_cast<std::size_t>(n), 0.0);
        double xnorm_best = 0.0;

        // Deterministic mixed starting vectors: the uniform vector is the
        // canonical Hager start, the sign patterns guard against the known
        // adversarial cases for single-vector estimators.
        for (int i = 0; i < n; ++i) {
            for (int k = 0; k < q; ++k) {
                double v;
                if (k == 0) {
                    v = 1.0 / static_cast<double>(n);
                } else if (k == 1) {
                    v = (i & 1) ? -1.0 : 1.0;
                } else {
                    const std::uint64_t z = (static_cast<std::uint64_t>(i) + 1) *
                                            (0x9e3779b97f4a7c15ULL + k * 0x100000001b3ULL);
                    v = ((z >> 63) & 1ULL) ? 1.0 : -1.0;
                }
                rhs[static_cast<std::size_t>(i) * q + k] = v;
            }
        }

        for (int round = 0; round < std::max(1, options.condition_iterations); ++round) {
            std::memcpy(y.data(), rhs.data(),
                        static_cast<std::size_t>(n) * q * sizeof(double));
            Status st = solve_raw(y.data(), q, q);
            if (st != Status::ok) return st;
            solves += q;

            for (int k = 0; k < q; ++k) {
                CompensatedSum ysum;
                for (int i = 0; i < n; ++i)
                    ysum.add(std::fabs(y[static_cast<std::size_t>(i) * q + k]));
                const double yn = ysum.value();
                CompensatedSum xsum;
                for (int i = 0; i < n; ++i)
                    xsum.add(std::fabs(rhs[static_cast<std::size_t>(i) * q + k]));
                const double xn = xsum.value();
                const double ratio = (xn > 0.0) ? yn / xn : 0.0;
                if (ratio > best) {
                    best = ratio;
                    best_norm = yn;
                    xnorm_best = xn;
                    for (int i = 0; i < n; ++i)
                        best_y[i] = y[static_cast<std::size_t>(i) * q + k];
                }
            }

            if (round + 1 >= options.condition_iterations) break;
            for (int i = 0; i < n; ++i) {
                rhs[static_cast<std::size_t>(i) * q] =
                    (best_y[i] < 0.0) ? -1.0 : (best_y[i] > 0.0 ? 1.0 : 1.0);
                for (int k = 1; k < q; ++k) {
                    const int kk = (k * 7 + round * 3) % q;
                    if (kk == 0) {
                        const std::uint64_t z = (static_cast<std::uint64_t>(i) + 1) *
                                                (0x9e3779b97f4a7c15ULL + (round + k) * 0x100000001b3ULL);
                        rhs[static_cast<std::size_t>(i) * q + k] =
                            ((z >> 63) & 1ULL) ? 1.0 : -1.0;
                    } else {
                        rhs[static_cast<std::size_t>(i) * q + k] =
                            (y[static_cast<std::size_t>(i) * q + (k - 1)] < 0.0) ? -1.0 : 1.0;
                    }
                }
            }
        }
        (void)best_norm;
        (void)xnorm_best;
        inv_norm1 = best;
        if (diag) diag->condition_solves = solves;
        return Status::ok;
    }

    double residual_max(const double* b, const double* x, int nrhs, int ldb) const {
        if (!has_original) return 0.0;
        BandMatrix orig;
        orig.n = n;
        orig.kl = kl;
        orig.ku = ku;
        orig.ld = compact;
        orig.data = const_cast<double*>(original.data());

        std::vector<double> ax(static_cast<std::size_t>(n));
        std::vector<double> comp(static_cast<std::size_t>(n));
        std::vector<double> bnorm(static_cast<std::size_t>(nrhs));
        std::vector<double> xnorm(static_cast<std::size_t>(nrhs));
        for (int k = 0; k < nrhs; ++k) {
            CompensatedSum bs, xs;
            for (int i = 0; i < n; ++i) {
                bs.add(std::fabs(b[static_cast<std::size_t>(i) * ldb + k]));
                xs.add(std::fabs(x[static_cast<std::size_t>(i) * ldb + k]));
            }
            bnorm[k] = bs.value();
            xnorm[k] = xs.value();
        }

        double maxrel = 0.0;
        for (int k = 0; k < nrhs; ++k) {
            std::fill(ax.begin(), ax.end(), 0.0);
            std::fill(comp.begin(), comp.end(), 0.0);
            for (int j = 0; j < n; ++j) {
                const double xj = x[static_cast<std::size_t>(j) * ldb + k];
                const double* cptr = original.data() + static_cast<std::size_t>(j) * compact;
                const int i0 = std::max(0, j - ku);
                const int i1 = std::min(n - 1, j + kl);
                for (int i = i0; i <= i1; ++i) {
                    const double t = std::fma(cptr[ku + i - j], xj, ax[i]);
                    if (std::fabs(t) >= std::fabs(ax[i])) {
                        comp[i] += (ax[i] - t) + (cptr[ku + i - j] * xj);
                    } else {
                        comp[i] += (cptr[ku + i - j] * xj - t) + ax[i];
                    }
                    ax[i] = t;
                }
            }
            CompensatedSum rsum;
            for (int i = 0; i < n; ++i) {
                const double a = ax[i] + comp[i];
                rsum.add(std::fabs(b[static_cast<std::size_t>(i) * ldb + k] - a));
            }
            const double denom = norm1_a * xnorm[k] + bnorm[k];
            const double rel = (denom > 0.0) ? rsum.value() / denom : 0.0;
            maxrel = std::max(maxrel, rel);
        }
        return maxrel;
    }
};

// -------------------------------------------------------------------------

const char* status_message(Status s) noexcept {
    switch (s) {
        case Status::ok: return "ok";
        case Status::invalid_dimension: return "invalid dimension";
        case Status::invalid_bandwidth: return "invalid bandwidth";
        case Status::invalid_stride: return "invalid stride";
        case Status::null_pointer: return "null pointer";
        case Status::non_finite_input: return "non-finite input";
        case Status::singular_matrix: return "singular matrix";
        case Status::numerical_failure: return "numerical failure";
        case Status::out_of_memory: return "out of memory";
    }
    return "unknown status";
}

Factorization::Factorization() : impl_(std::make_unique<Impl>()) {}
Factorization::~Factorization() = default;
Factorization::Factorization(Factorization&&) noexcept = default;
Factorization& Factorization::operator=(Factorization&&) noexcept = default;

Status Factorization::factorize_in_place(const BandMatrix& a, const Options& options) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->options = options;
    impl_->factored = false;
    impl_->whole_mode = false;
    impl_->has_original = false;
    impl_->whole.clear();
    impl_->original.clear();
    impl_->fill.clear();
    Status st = impl_->validate(a);
    if (st != Status::ok) return st;
    st = impl_->analyze(a);
    if (st != Status::ok) return st;

    if (options.keep_original) {
        try {
            impl_->retain_original(a);
        } catch (const std::bad_alloc&) {
            return Status::out_of_memory;
        }
    }
    try {
        impl_->fill.assign(static_cast<std::size_t>(impl_->n) * impl_->kl, 0.0);
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }
    impl_->data = a.data;
    impl_->ld = a.ld;

    try {
        return impl_->factor_impl();
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }
}

Status Factorization::factorize_copy(const BandMatrix& a, const Options& options) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->options = options;
    impl_->factored = false;
    impl_->has_original = false;
    Status st = impl_->validate(a);
    if (st != Status::ok) return st;
    st = impl_->analyze(a);
    if (st != Status::ok) return st;
    try {
        impl_->build_whole(a);
        impl_->retain_original(a);
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }
    impl_->fill.clear();
    try {
        return impl_->factor_impl();
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }
}

Status Factorization::solve(double* b, int nrhs, int ldb, Diagnostics* diagnostics) const {
    if (!impl_ || !impl_->factored) return Status::singular_matrix;
    if (b == nullptr) return Status::null_pointer;
    if (nrhs <= 0) return Status::invalid_dimension;
    if (ldb < nrhs) return Status::invalid_stride;

    Diagnostics out;
    out.norm1_A = impl_->norm1_a;
    out.log_abs_det = impl_->log_abs_det;
    out.det_sign = impl_->det_sign;

    if (impl_->options.check_finite_rhs) {
        for (int i = 0; i < impl_->n; ++i) {
            const double* row = b + static_cast<std::size_t>(i) * ldb;
            for (int k = 0; k < nrhs; ++k) {
                if (!finite(row[k])) {
                    if (diagnostics) *diagnostics = out;
                    return Status::non_finite_input;
                }
            }
        }
    }

    std::vector<double> bcopy;
    if (impl_->has_original) {
        try {
            bcopy.assign(b, b + static_cast<std::size_t>(impl_->n) * ldb);
        } catch (const std::bad_alloc&) {
            return Status::out_of_memory;
        }
    }

    Status st;
    try {
        st = impl_->solve_raw(b, nrhs, ldb);
    } catch (const std::bad_alloc&) {
        if (diagnostics) *diagnostics = out;
        return Status::out_of_memory;
    }
    if (st != Status::ok) {
        if (diagnostics) *diagnostics = out;
        return st;
    }

    if (impl_->options.estimate_condition) {
        int solves = 0;
        double inv = kDoubleInf;
        try {
            st = impl_->estimate_condition(inv, solves, &out);
        } catch (const std::bad_alloc&) {
            if (diagnostics) *diagnostics = out;
            return Status::out_of_memory;
        }
        if (st == Status::ok) {
            out.inv_norm1_estimate = inv;
            out.cond1_estimate = (impl_->norm1_a * inv);
        } else {
            out.inv_norm1_estimate = kDoubleInf;
            out.cond1_estimate = kDoubleInf;
        }
    }

    if (impl_->has_original && !bcopy.empty()) {
        out.max_rel_residual =
            impl_->residual_max(bcopy.data(), b, nrhs, ldb);
        out.residual_checked = true;
    }
    out.workspace_bytes = impl_->workspace_bytes() +
                          static_cast<std::size_t>(impl_->n) * 2 *
                              static_cast<std::size_t>(std::max(1, std::min(impl_->options.condition_vectors, 64))) *
                              sizeof(double);
    if (diagnostics) *diagnostics = out;
    return Status::ok;
}

Status Factorization::solve_refined(double* b, int nrhs, int ldb, Diagnostics* diagnostics) {
    if (!impl_ || !impl_->factored) return Status::singular_matrix;
    if (!impl_->has_original) return solve(b, nrhs, ldb, diagnostics);
    if (b == nullptr) return Status::null_pointer;
    if (nrhs <= 0) return Status::invalid_dimension;
    if (ldb < nrhs) return Status::invalid_stride;

    const int n = impl_->n;
    std::vector<double> b0, r, ax, comp, bnorm, xnorm;
    try {
        b0.resize(static_cast<std::size_t>(n) * ldb);
        r.resize(static_cast<std::size_t>(n) * ldb);
        ax.resize(static_cast<std::size_t>(n));
        comp.resize(static_cast<std::size_t>(n));
        bnorm.resize(static_cast<std::size_t>(nrhs));
        xnorm.resize(static_cast<std::size_t>(nrhs));
        std::memcpy(b0.data(), b, b0.size() * sizeof(double));
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }

    Status st;
    try {
        st = impl_->solve_raw(b, nrhs, ldb);
    } catch (const std::bad_alloc&) {
        return Status::out_of_memory;
    }
    if (st != Status::ok) return st;
    int steps = 0;
    for (; steps < impl_->options.max_refinement_steps; ++steps) {
        for (int k = 0; k < nrhs; ++k) {
            CompensatedSum bs, xs;
            for (int i = 0; i < n; ++i) {
                bs.add(std::fabs(b0[static_cast<std::size_t>(i) * ldb + k]));
                xs.add(std::fabs(b[static_cast<std::size_t>(i) * ldb + k]));
            }
            bnorm[k] = bs.value();
            xnorm[k] = xs.value();
        }
        double maxrel = 0.0;
        for (int k = 0; k < nrhs; ++k) {
            std::fill(ax.begin(), ax.end(), 0.0);
            std::fill(comp.begin(), comp.end(), 0.0);
            for (int j = 0; j < n; ++j) {
                const double xj = b[static_cast<std::size_t>(j) * ldb + k];
                const double* cptr =
                    impl_->original.data() + static_cast<std::size_t>(j) * impl_->compact;
                const int i0 = std::max(0, j - impl_->ku);
                const int i1 = std::min(n - 1, j + impl_->kl);
                for (int i = i0; i <= i1; ++i) {
                    const double aij = cptr[impl_->ku + i - j];
                    const double prod = aij * xj;
                    const double t = std::fma(aij, xj, ax[i]);
                    if (std::fabs(t) >= std::fabs(ax[i])) {
                        comp[i] += (ax[i] - t) + prod;
                    } else {
                        comp[i] += (prod - t) + ax[i];
                    }
                    ax[i] = t;
                }
            }
            CompensatedSum rsum;
            for (int i = 0; i < n; ++i) {
                const double a = ax[i] + comp[i];
                const double ri = b0[static_cast<std::size_t>(i) * ldb + k] - a;
                r[static_cast<std::size_t>(i) * ldb + k] = ri;
                rsum.add(std::fabs(ri));
            }
            const double denom = impl_->norm1_a * xnorm[k] + bnorm[k];
            maxrel = std::max(maxrel, (denom > 0.0) ? rsum.value() / denom : 0.0);
        }
        if (maxrel <= impl_->options.refinement_target) break;
        try {
            st = impl_->solve_raw(r.data(), nrhs, ldb);
        } catch (const std::bad_alloc&) {
            return Status::out_of_memory;
        }
        if (st != Status::ok) return st;
        for (int i = 0; i < n; ++i) {
            double* xi = b + static_cast<std::size_t>(i) * ldb;
            const double* di = r.data() + static_cast<std::size_t>(i) * ldb;
            for (int k = 0; k < nrhs; ++k) xi[k] += di[k];
        }
    }

    Diagnostics out;
    out.norm1_A = impl_->norm1_a;
    out.log_abs_det = impl_->log_abs_det;
    out.det_sign = impl_->det_sign;
    out.refinement_steps = steps;
    if (impl_->options.estimate_condition) {
        int solves = 0;
        double inv = kDoubleInf;
        st = impl_->estimate_condition(inv, solves, &out);
        if (st == Status::ok) {
            out.inv_norm1_estimate = inv;
            out.cond1_estimate = impl_->norm1_a * inv;
        }
    }
    out.max_rel_residual = impl_->residual_max(b0.data(), b, nrhs, ldb);
    out.residual_checked = true;
    out.workspace_bytes = impl_->workspace_bytes();
    if (diagnostics) *diagnostics = out;
    return Status::ok;
}

Status Factorization::true_relative_residual(const BandMatrix& original, const double* b,
                                             int ldb, const double* x, int ldx,
                                             int nrhs, double* out_max_rel) {
    if (b == nullptr || x == nullptr || out_max_rel == nullptr) return Status::null_pointer;
    if (nrhs <= 0) return Status::invalid_dimension;
    if (ldb < nrhs || ldx < nrhs) return Status::invalid_stride;
    if (original.n <= 0 || original.kl < 0 || original.ku < 0)
        return Status::invalid_dimension;
    if (original.ld < original.kl + original.ku + 1) return Status::invalid_stride;
    if (original.data == nullptr) return Status::null_pointer;

    const int n = original.n;
    std::vector<double> ax(static_cast<std::size_t>(n));
    std::vector<double> comp(static_cast<std::size_t>(n));
    double norm1 = 0.0;
    for (int j = 0; j < n; ++j) {
        CompensatedSum cs;
        const double* cptr = original.data + static_cast<std::size_t>(j) * original.ld;
        const int i0 = std::max(0, j - original.ku);
        const int i1 = std::min(n - 1, j + original.kl);
        for (int i = i0; i <= i1; ++i) cs.add(std::fabs(cptr[original.ku + i - j]));
        norm1 = std::max(norm1, cs.value());
    }

    double maxrel = 0.0;
    for (int k = 0; k < nrhs; ++k) {
        std::fill(ax.begin(), ax.end(), 0.0);
        std::fill(comp.begin(), comp.end(), 0.0);
        for (int j = 0; j < n; ++j) {
            const double xj = x[static_cast<std::size_t>(j) * ldx + k];
            const double* cptr = original.data + static_cast<std::size_t>(j) * original.ld;
            const int i0 = std::max(0, j - original.ku);
            const int i1 = std::min(n - 1, j + original.kl);
            for (int i = i0; i <= i1; ++i) {
                const double aij = cptr[original.ku + i - j];
                const double prod = aij * xj;
                const double t = std::fma(aij, xj, ax[i]);
                if (std::fabs(t) >= std::fabs(ax[i])) {
                    comp[i] += (ax[i] - t) + prod;
                } else {
                    comp[i] += (prod - t) + ax[i];
                }
                ax[i] = t;
            }
        }
        CompensatedSum rs, bs, xs;
        for (int i = 0; i < n; ++i) {
            rs.add(std::fabs(b[static_cast<std::size_t>(i) * ldb + k] -
                             (ax[i] + comp[i])));
            bs.add(std::fabs(b[static_cast<std::size_t>(i) * ldb + k]));
            xs.add(std::fabs(x[static_cast<std::size_t>(i) * ldx + k]));
        }
        const double denom = norm1 * xs.value() + bs.value();
        maxrel = std::max(maxrel, (denom > 0.0) ? rs.value() / denom : 0.0);
    }
    *out_max_rel = maxrel;
    return Status::ok;
}

Status banded_solve_in_place(const BandMatrix& a, double* b, int nrhs, int ldb,
                             Diagnostics* diagnostics, const Options& options) {
    Factorization f;
    Status st = f.factorize_in_place(a, options);
    if (st != Status::ok) {
        if (diagnostics) {
            Diagnostics d;
            d.log_abs_det = -kDoubleInf;
            d.det_sign = 0;
            if (st == Status::singular_matrix || st == Status::numerical_failure)
                d.cond1_estimate = kDoubleInf;
            *diagnostics = d;
        }
        return st;
    }
    return f.solve(b, nrhs, ldb, diagnostics);
}

bool Factorization::valid() const noexcept { return impl_ && impl_->factored; }
int Factorization::order() const noexcept { return impl_ ? impl_->n : 0; }
int Factorization::lower_bandwidth() const noexcept { return impl_ ? impl_->kl : 0; }
int Factorization::upper_bandwidth() const noexcept { return impl_ ? impl_->ku : 0; }

}  // namespace banded
