#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>
#define GSB_HAVE_ACCELERATE 1
#endif

namespace gsb::detail {

inline double dense_dot(int n, const double* x, const double* y) {
#if defined(GSB_HAVE_ACCELERATE)
    return cblas_ddot(n, x, 1, y, 1);
#else
    double sum = 0.0;
    for (int i = 0; i < n; ++i) sum += x[i] * y[i];
    return sum;
#endif
}

inline void dense_axpy(int n, double alpha, const double* x, double* y) {
#if defined(GSB_HAVE_ACCELERATE)
    cblas_daxpy(n, alpha, x, 1, y, 1);
#else
    for (int i = 0; i < n; ++i) y[i] += alpha * x[i];
#endif
}

// C = A^T B.  A and B have n rows; A is n x pa with leading dimension n,
// B is n x pb with leading dimension n; C is pa x pb column-major with ldc=pa.
inline void dense_atb(int n, int pa, int pb, const double* a, const double* b,
                      double* c) {
#if defined(GSB_HAVE_ACCELERATE)
    cblas_dgemm(CblasColMajor, CblasTrans, CblasNoTrans, pa, pb, n, 1.0,
                a, n, b, n, 0.0, c, pa);
#else
    for (int j = 0; j < pb; ++j) {
        for (int i = 0; i < pa; ++i) {
            c[i + pa * j] = dense_dot(n, a + n * i, b + n * j);
        }
    }
#endif
}

// Y = X H.  X is n x px with ld=n; H is px x py column-major with ld=px;
// Y is n x py with ld=n.
inline void dense_mm(int n, int px, int py, const double* x, const double* h,
                     double* y) {
#if defined(GSB_HAVE_ACCELERATE)
    cblas_dgemm(CblasColMajor, CblasNoTrans, CblasNoTrans, n, py, px, 1.0,
                x, n, h, px, 0.0, y, n);
#else
    std::fill(y, y + static_cast<size_t>(n) * py, 0.0);
    for (int j = 0; j < py; ++j) {
        for (int k = 0; k < px; ++k) {
            dense_axpy(n, h[k + px * j], x + n * k, y + n * j);
        }
    }
#endif
}

// Overwrite upper triangle of symmetric A with its upper Cholesky factor R,
// A = R^T R.  Returns false when the matrix is not positive definite.
inline bool cholesky_upper(double* a, int m) {
#if defined(GSB_HAVE_ACCELERATE)
    int info = 0;
    char uplo = 'U';
    int n = m;
    dpotrf_(&uplo, &n, a, &n, &info);
    return info == 0;
#else
    for (int j = 0; j < m; ++j) {
        double diagonal = a[j + m * j];
        for (int k = 0; k < j; ++k) {
            const double r_kj = a[k + m * j];
            diagonal -= r_kj * r_kj;
        }
        if (!(diagonal > 0.0) || !std::isfinite(diagonal)) return false;
        const double r_jj = std::sqrt(diagonal);
        a[j + m * j] = r_jj;
        for (int i = 0; i < j; ++i) {
            double value = a[i + m * j];
            for (int k = 0; k < i; ++k) {
                value -= a[k + m * i] * a[k + m * j];
            }
            value /= a[i + m * i];
            a[i + m * j] = value;
        }
    }
    return true;
#endif
}

// Solve Q R = X, where R is the upper Cholesky factor stored in r (m x m).
// Q and X are n x m column-major with leading dimension n.  The result is
// written into q (which may alias x).
inline void solve_right_upper(int n, int m, const double* r, const double* x,
                             double* q) {
    if (q != x) std::copy(x, x + static_cast<size_t>(n) * m, q);
#if defined(GSB_HAVE_ACCELERATE)
    cblas_dtrsm(CblasColMajor, CblasRight, CblasUpper, CblasNoTrans,
                CblasNonUnit, n, m, 1.0, r, m, q, n);
#else
    for (int j = 0; j < m; ++j) {
        double* column = q + static_cast<size_t>(n) * j;
        for (int k = 0; k < j; ++k) {
            dense_axpy(n, -r[k + m * j], q + static_cast<size_t>(n) * k, column);
        }
        const double inverse_diagonal = 1.0 / r[j + m * j];
        for (int i = 0; i < n; ++i) column[i] *= inverse_diagonal;
    }
#endif
}

// Solve R x = b for one vector, where R is upper triangular stored in r.
inline void solve_upper_vector(int m, const double* r, const double* b,
                               double* x) {
    if (x != b) std::copy(b, b + m, x);
    for (int i = m - 1; i >= 0; --i) {
        for (int k = i + 1; k < m; ++k) {
            x[i] -= r[i + m * k] * x[k];
        }
        x[i] /= r[i + m * i];
    }
}

// Symmetric dense eigen decomposition.  On entry a is symmetric column-major
// m x m.  On success eigenvalues are ascending and vectors are column-major
// m x m in eigenvectors.
inline bool symmetric_eigen(double* a, int m, double* eigenvalues,
                            double* eigenvectors) {
#if defined(GSB_HAVE_ACCELERATE)
    char jobz = 'V';
    char uplo = 'L';
    int n = m;
    int lda = m;
    int info = 0;
    double work_query = 0.0;
    int lwork = -1;
    int iwork_query = 0;
    int liwork = -1;
    dsyevd_(&jobz, &uplo, &n, a, &lda, eigenvalues, &work_query, &lwork,
            &iwork_query, &liwork, &info);
    if (info != 0 && !(info > 0)) return false;
    lwork = static_cast<int>(work_query);
    liwork = iwork_query;
    std::vector<double> work(static_cast<size_t>(std::max(1, lwork)));
    std::vector<int> iwork(static_cast<size_t>(std::max(1, liwork)));
    dsyevd_(&jobz, &uplo, &n, a, &lda, eigenvalues, work.data(), &lwork,
            iwork.data(), &liwork, &info);
    if (info != 0) return false;
    std::copy(a, a + static_cast<size_t>(m) * m, eigenvectors);
    return true;
#else
    std::vector<double> v(static_cast<size_t>(m) * m, 0.0);
    for (int i = 0; i < m; ++i) v[i + m * i] = 1.0;
    const double scale = std::max(1.0, [&] {
        double result = 0.0;
        for (int i = 0; i < m; ++i) result = std::max(result, std::abs(a[i + m * i]));
        return result;
    }());
    for (int sweep = 0; sweep < 120; ++sweep) {
        double off_square = 0.0;
        for (int p = 0; p < m; ++p) {
            for (int q = p + 1; q < m; ++q) {
                const double value = a[p + m * q];
                off_square += value * value;
            }
        }
        if (std::sqrt(off_square) <= 1.0e-15 * scale) break;
        for (int p = 0; p < m; ++p) {
            for (int q = p + 1; q < m; ++q) {
                double apq = a[p + m * q];
                if (std::abs(apq) <= 1.0e-18 * scale) continue;
                const double app = a[p + m * p];
                const double aqq = a[q + m * q];
                const double theta = (aqq - app) / (2.0 * apq);
                double t;
                if (theta == 0.0) {
                    t = 1.0;
                } else {
                    t = std::copysign(1.0, theta) /
                        (std::abs(theta) + std::sqrt(1.0 + theta * theta));
                }
                const double c = 1.0 / std::sqrt(1.0 + t * t);
                const double s = t * c;
                for (int i = 0; i < m; ++i) {
                    const double g = a[i + m * p];
                    const double h = a[i + m * q];
                    a[i + m * p] = c * g - s * h;
                    a[i + m * q] = s * g + c * h;
                }
                for (int i = 0; i < m; ++i) {
                    const double g = a[p + m * i];
                    const double h = a[q + m * i];
                    a[p + m * i] = c * g - s * h;
                    a[q + m * i] = s * g + c * h;
                }
                for (int i = 0; i < m; ++i) {
                    const double g = v[i + m * p];
                    const double h = v[i + m * q];
                    v[i + m * p] = c * g - s * h;
                    v[i + m * q] = s * g + c * h;
                }
            }
        }
    }
    std::vector<int> order(m);
    for (int i = 0; i < m; ++i) {
        eigenvalues[i] = a[i + m * i];
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](int lhs, int rhs) {
        return eigenvalues[lhs] < eigenvalues[rhs];
    });
    std::vector<double> sorted_v(static_cast<size_t>(m) * m);
    std::vector<double> sorted_e(m);
    for (int j = 0; j < m; ++j) {
        sorted_e[j] = eigenvalues[order[j]];
        for (int i = 0; i < m; ++i) {
            sorted_v[i + m * j] = v[i + m * order[j]];
        }
    }
    std::copy(sorted_e.begin(), sorted_e.end(), eigenvalues);
    std::copy(sorted_v.begin(), sorted_v.end(), eigenvectors);
    return true;
#endif
}

}  // namespace gsb::detail
