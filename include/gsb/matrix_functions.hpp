#ifndef GSB_MATRIX_FUNCTIONS_HPP
#define GSB_MATRIX_FUNCTIONS_HPP

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

using Complex = std::complex<double>;

enum class Status {
    ok = 0,
    invalid_argument,
    non_square,
    non_finite,
    singular,
    negative_real_eigenvalue,
    branch_unavailable,
    did_not_converge,
    overflow,
    internal_error
};

struct Error {
    Status code = Status::ok;
    std::string message;

    explicit operator bool() const noexcept { return code != Status::ok; }
    void clear() noexcept {
        code = Status::ok;
        message.clear();
    }
};

class MatrixFunctionError : public std::runtime_error {
public:
    MatrixFunctionError(Status status, const std::string& message)
        : std::runtime_error(message), status_(status) {}
    Status status() const noexcept { return status_; }

private:
    Status status_;
};

inline const char* status_name(Status s) noexcept {
    switch (s) {
    case Status::ok: return "ok";
    case Status::invalid_argument: return "invalid_argument";
    case Status::non_square: return "non_square";
    case Status::non_finite: return "non_finite";
    case Status::singular: return "singular";
    case Status::negative_real_eigenvalue: return "negative_real_eigenvalue";
    case Status::branch_unavailable: return "branch_unavailable";
    case Status::did_not_converge: return "did_not_converge";
    case Status::overflow: return "overflow";
    case Status::internal_error: return "internal_error";
    }
    return "unknown";
}

class Matrix {
public:
    Matrix() = default;

    Matrix(std::size_t rows, std::size_t cols)
        : rows_(rows), cols_(cols), data_(rows * cols, Complex(0.0, 0.0)) {}

    static Matrix from_real(std::size_t rows, std::size_t cols,
                            const std::vector<double>& values) {
        if (values.size() != rows * cols) {
            throw std::invalid_argument("real matrix data has the wrong size");
        }
        Matrix m(rows, cols);
        for (std::size_t i = 0; i < values.size(); ++i) {
            m.data_[i] = Complex(values[i], 0.0);
        }
        m.real_ = true;
        return m;
    }

    static Matrix from_complex(std::size_t rows, std::size_t cols,
                               const std::vector<Complex>& values) {
        if (values.size() != rows * cols) {
            throw std::invalid_argument("complex matrix data has the wrong size");
        }
        Matrix m(rows, cols);
        m.data_ = values;
        m.real_ = true;
        for (const Complex& z : values) {
            if (z.imag() != 0.0) {
                m.real_ = false;
                break;
            }
        }
        return m;
    }

    static Matrix identity(std::size_t n) {
        Matrix m(n, n);
        for (std::size_t i = 0; i < n; ++i) {
            m(i, i) = Complex(1.0, 0.0);
        }
        m.real_ = true;
        return m;
    }

    std::size_t rows() const noexcept { return rows_; }
    std::size_t cols() const noexcept { return cols_; }
    bool is_square() const noexcept { return rows_ == cols_; }
    bool is_real() const noexcept {
        for (const Complex& z : data_) {
            if (z.imag() != 0.0) {
                return false;
            }
        }
        return true;
    }

    Complex& operator()(std::size_t i, std::size_t j) noexcept {
        return data_[i * cols_ + j];
    }
    const Complex& operator()(std::size_t i, std::size_t j) const noexcept {
        return data_[i * cols_ + j];
    }

    Complex* data() noexcept { return data_.data(); }
    const Complex* data() const noexcept { return data_.data(); }
    std::size_t size() const noexcept { return data_.size(); }

    void resize(std::size_t rows, std::size_t cols) {
        rows_ = rows;
        cols_ = cols;
        data_.resize(rows * cols, Complex(0.0, 0.0));
    }

    void set_all(Complex z) noexcept {
        std::fill(data_.begin(), data_.end(), z);
    }

    double max_abs() const noexcept {
        double m = 0.0;
        for (const Complex& z : data_) {
            m = std::max(m, std::abs(z));
        }
        return m;
    }

    double frobenius_norm() const noexcept {
        double s = 0.0;
        for (const Complex& z : data_) {
            s += std::norm(z);
        }
        return std::sqrt(s);
    }

    void force_real() noexcept {
        for (Complex& z : data_) {
            z = Complex(z.real(), 0.0);
        }
        real_ = true;
    }

    double max_imaginary_abs() const noexcept {
        double m = 0.0;
        for (const Complex& z : data_) {
            m = std::max(m, std::abs(z.imag()));
        }
        return m;
    }

private:
    std::size_t rows_ = 0;
    std::size_t cols_ = 0;
    std::vector<Complex> data_;
    bool real_ = false;
};

struct Certificate {
    double log_exp_relative_residual = std::numeric_limits<double>::quiet_NaN();
    double log_exp_max_relative_residual = std::numeric_limits<double>::quiet_NaN();
    double inverse_log_residual = std::numeric_limits<double>::quiet_NaN();
    double power_complement_relative_residual = std::numeric_limits<double>::quiet_NaN();
    double power_semigroup_relative_residual = std::numeric_limits<double>::quiet_NaN();
    double frechet_linearity_relative_residual = std::numeric_limits<double>::quiet_NaN();
    double frechet_condition_estimate = std::numeric_limits<double>::quiet_NaN();
    bool real_closure_exact = true;
    bool finite = false;
};

struct EvaluationResult {
    Matrix log = Matrix();
    Matrix power = Matrix();
    Matrix frechet_log = Matrix();
    Matrix frechet_power = Matrix();
    Certificate certificate = Certificate();

    void resize(std::size_t n) {
        log.resize(n, n);
        power.resize(n, n);
        frechet_log.resize(n, n);
        frechet_power.resize(n, n);
    }
};

// All storage needed by the allocation-free evaluator is reserved here.  Once
// reserve(n) has been called, evaluate_into with matrices of size n and an
// EvaluationResult already sized to n performs no dynamic allocation.
class Workspace {
public:
    Workspace() = default;

    explicit Workspace(std::size_t n, bool derivative_capacity = true) {
        reserve(n, derivative_capacity);
    }

    void reserve(std::size_t n, bool derivative_capacity = true) {
        n_ = n;
        max_ = derivative_capacity ? 2 * n : n;
        const std::size_t big = max_ * max_;
        a_.assign(n * n, Complex(0.0, 0.0));
        q_.assign(n * n, Complex(0.0, 0.0));
        t_.assign(n * n, Complex(0.0, 0.0));
        f_.assign(n * n, Complex(0.0, 0.0));
        g_.assign(n * n, Complex(0.0, 0.0));
        c_.assign(n * n, Complex(0.0, 0.0));
        big_t_.assign(big, Complex(0.0, 0.0));
        big_f_.assign(big, Complex(0.0, 0.0));
        scratch0_.assign(big, Complex(0.0, 0.0));
        scratch1_.assign(big, Complex(0.0, 0.0));
        scratch2_.assign(big, Complex(0.0, 0.0));
        scratch3_.assign(big, Complex(0.0, 0.0));
        cluster_.assign(max_, 0);
        ranges_.assign(max_ + 1, 0);
        ready_ = true;
    }

    std::size_t dimension() const noexcept { return n_; }
    bool ready() const noexcept { return ready_; }

private:
    friend struct Backend;

    std::size_t n_ = 0;
    std::size_t max_ = 0;
    bool ready_ = false;

    std::vector<Complex> a_;
    std::vector<Complex> q_;
    std::vector<Complex> t_;
    std::vector<Complex> f_;
    std::vector<Complex> g_;
    std::vector<Complex> c_;
    std::vector<Complex> big_t_;
    std::vector<Complex> big_f_;
    std::vector<Complex> scratch0_;
    std::vector<Complex> scratch1_;
    std::vector<Complex> scratch2_;
    std::vector<Complex> scratch3_;
    std::vector<int> cluster_;
    std::vector<std::size_t> ranges_;
};

namespace detail {

constexpr double kEps = std::numeric_limits<double>::epsilon();
constexpr double kClusterTolerance = 1.0e-8;
constexpr double kBranchToleranceFactor = 64.0;

inline bool finite_complex(Complex z) noexcept {
    return std::isfinite(z.real()) && std::isfinite(z.imag());
}

inline double fro_norm(const Complex* a, std::size_t n, std::size_t ld) noexcept {
    double s = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            s += std::norm(a[i * ld + j]);
        }
    }
    return std::sqrt(s);
}

inline double max_abs(const Complex* a, std::size_t n, std::size_t ld) noexcept {
    double m = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            m = std::max(m, std::abs(a[i * ld + j]));
        }
    }
    return m;
}

inline double max_row_sum(const Complex* a, std::size_t n, std::size_t ld) noexcept {
    double m = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        double s = 0.0;
        for (std::size_t j = 0; j < n; ++j) {
            s += std::abs(a[i * ld + j]);
        }
        m = std::max(m, s);
    }
    return m;
}

inline Complex principal_sqrt(Complex z) noexcept {
    return std::sqrt(z);
}

inline Complex principal_log(Complex z) noexcept {
    return std::log(z);
}

// Out = A * B, with all matrices stored row-major and contiguous.
inline void dense_mul(const Complex* A, const Complex* B, Complex* C,
                      std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += A[i * n + k] * B[k * n + j];
            }
            C[i * n + j] = sum;
        }
    }
}

// C = A * B where A and B are upper triangular.  Entries below the diagonal
// are never read or written.
inline void upper_mul(const Complex* A, const Complex* B, Complex* C,
                      std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = i; k <= j; ++k) {
                sum += A[i * n + k] * B[k * n + j];
            }
            C[i * n + j] = sum;
        }
    }
}

inline void upper_add_scaled(Complex* A, const Complex* B, Complex scale,
                             std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            A[i * n + j] += scale * B[i * n + j];
        }
    }
}

inline void upper_copy(const Complex* A, Complex* B, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            B[i * n + j] = A[i * n + j];
        }
    }
}

inline void upper_zero(Complex* A, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            A[i * n + j] = Complex(0.0, 0.0);
        }
    }
}

inline void dense_zero(Complex* A, std::size_t n) noexcept {
    std::fill(A, A + n * n, Complex(0.0, 0.0));
}

inline void dense_identity(Complex* A, std::size_t n) noexcept {
    dense_zero(A, n);
    for (std::size_t i = 0; i < n; ++i) {
        A[i * n + i] = Complex(1.0, 0.0);
    }
}

inline void upper_identity(Complex* A, std::size_t n) noexcept {
    upper_zero(A, n);
    for (std::size_t i = 0; i < n; ++i) {
        A[i * n + i] = Complex(1.0, 0.0);
    }
}

inline void givens_zero(Complex x, Complex y, Complex& c, Complex& s) noexcept {
    const double r = std::hypot(std::abs(x), std::abs(y));
    if (r == 0.0) {
        c = Complex(1.0, 0.0);
        s = Complex(0.0, 0.0);
        return;
    }
    c = std::conj(x) / r;
    s = std::conj(y) / r;
}

} // namespace detail

// The actual numerical implementation is kept in a private struct so the
// public surface remains small and stable.
struct Backend {
    using C = Complex;

    static bool validate_input(const Matrix& A, Error* err) {
        if (!A.is_square()) {
            set_error(err, Status::non_square, "matrix must be square");
            return false;
        }
        for (std::size_t i = 0; i < A.size(); ++i) {
            if (!detail::finite_complex(A.data()[i])) {
                set_error(err, Status::non_finite, "matrix contains a non-finite entry");
                return false;
            }
        }
        return true;
    }

    static bool validate_direction(const Matrix& A, const Matrix& E, Error* err) {
        if (E.rows() != A.rows() || E.cols() != A.cols()) {
            set_error(err, Status::invalid_argument, "direction matrix has the wrong shape");
            return false;
        }
        for (std::size_t i = 0; i < E.size(); ++i) {
            if (!detail::finite_complex(E.data()[i])) {
                set_error(err, Status::non_finite, "direction contains a non-finite entry");
                return false;
            }
        }
        return true;
    }

    static void set_error(Error* err, Status code, const char* message) {
        if (err != nullptr) {
            err->code = code;
            err->message = message;
        }
    }

    static bool ensure_workspace(Workspace& ws, std::size_t n, bool derivative,
                                 Error* err) {
        if (!ws.ready() || ws.dimension() < n ||
            (derivative && ws.max_ < 2 * n)) {
            set_error(err, Status::invalid_argument,
                      "workspace is too small; call reserve(n) before evaluation");
            return false;
        }
        return true;
    }

    static bool hessenberg(Complex* H, Complex* Q, std::size_t n,
                           Workspace& ws, Error* err);
    static bool schur(Complex* A, Complex* T, Complex* Q, std::size_t n,
                      Workspace& ws, Error* err);
    static void cluster_diagonals(const Complex* T, std::size_t n, double scale,
                                  int* cluster, std::size_t* ranges,
                                  std::size_t& count) noexcept;
    static bool branch_and_singular_check(const Complex* T, std::size_t n,
                                          bool real_input, Error* err) noexcept;
    static bool sqrt_upper(const Complex* B, Complex* Y, std::size_t n,
                           Complex* scratch0, Complex* scratch1,
                           Error* err) noexcept;
    static bool log_series(const Complex* X, Complex* L, std::size_t n,
                           Complex* scratch0, Complex* scratch1,
                           Error* err) noexcept;
    static bool exp_series(const Complex* X, Complex* E, std::size_t n,
                           Complex* scratch0, Complex* scratch1,
                           Error* err) noexcept;
    static bool log_diagonal_block(const Complex* B, Complex* L,
                                   std::size_t m, Complex* scratch0,
                                   Complex* scratch1, Complex* scratch2,
                                   Complex* scratch3,
                                   Error* err);
    static bool exp_diagonal_block(const Complex* B, Complex* E,
                                   std::size_t m, Complex* scratch0,
                                   Complex* scratch1, Complex* scratch2,
                                   Complex* scratch3,
                                   Error* err);
    static bool triangular_log(const Complex* T, Complex* F, std::size_t n,
                               Workspace& ws, Error* err);
    static bool triangular_exp(const Complex* B, Complex* E, std::size_t n,
                               Workspace& ws, Error* err);
    static bool reconstruct(const Complex* Q, const Complex* F, Complex* out,
                            std::size_t n, Workspace& ws);
    static bool analyze(const Matrix& A, Workspace& ws, Error* err);
    static bool matrix_exp_from_log_triangle(const Complex* logT,
                                             const Complex* Q, Complex* out,
                                             std::size_t n, Workspace& ws,
                                             Error* err);
    static bool compute_log_into(const Matrix& A, Matrix& out, Certificate* cert,
                                 Workspace& ws, Error* err);
    static bool compute_power_into(const Matrix& A, double p, Matrix& out,
                                   Certificate* cert, Workspace& ws, Error* err);
    static bool compute_frechet_log_into(const Matrix& A, const Matrix& E,
                                         Matrix& out, Certificate* cert,
                                         Workspace& ws, Error* err);
    static bool compute_frechet_power_into(const Matrix& A, double p,
                                           const Matrix& E, Matrix& out,
                                           Certificate* cert, Workspace& ws,
                                           Error* err);
    static bool evaluate_into(const Matrix& A, double p, const Matrix& E,
                              EvaluationResult& out, Workspace& ws,
                              Error* err);
};

inline bool Backend::hessenberg(Complex* H, Complex* Q, std::size_t n,
                                Workspace& ws, Error* err) {
    (void)err;
    detail::upper_zero(Q, n);
    for (std::size_t i = 0; i < n; ++i) {
        Q[i * n + i] = Complex(1.0, 0.0);
    }

    for (std::size_t k = 0; k + 2 < n; ++k) {
        double norm = 0.0;
        for (std::size_t i = k + 1; i < n; ++i) {
            norm += std::norm(H[i * n + k]);
        }
        norm = std::sqrt(norm);
        if (norm == 0.0) {
            continue;
        }

        Complex x0 = H[(k + 1) * n + k];
        Complex phase = std::abs(x0) == 0.0 ? Complex(1.0, 0.0) : x0 / std::abs(x0);
        Complex alpha = -phase * norm;

        // v = x - alpha e_1, stored in workspace scratch because the
        // Householder updates overwrite the source column.
        Complex* v = ws.scratch0_.data();
        v[k + 1] = x0 - alpha;
        double vnorm2 = std::norm(v[k + 1]);
        for (std::size_t i = k + 2; i < n; ++i) {
            v[i] = H[i * n + k];
            vnorm2 += std::norm(v[i]);
        }
        double beta = vnorm2 == 0.0 ? 0.0 : 2.0 / vnorm2;

        for (std::size_t j = k; j < n; ++j) {
            Complex dot(0.0, 0.0);
            dot += std::conj(v[k + 1]) * H[(k + 1) * n + j];
            for (std::size_t i = k + 2; i < n; ++i) {
                dot += std::conj(v[i]) * H[i * n + j];
            }
            Complex w = beta * dot;
            H[(k + 1) * n + j] -= w * v[k + 1];
            for (std::size_t i = k + 2; i < n; ++i) {
                H[i * n + j] -= w * v[i];
            }
        }

        for (std::size_t i = 0; i < n; ++i) {
            Complex dot(0.0, 0.0);
            dot += H[i * n + k + 1] * v[k + 1];
            for (std::size_t j = k + 2; j < n; ++j) {
                dot += H[i * n + j] * v[j];
            }
            Complex w = beta * dot;
            H[i * n + k + 1] -= w * std::conj(v[k + 1]);
            for (std::size_t j = k + 2; j < n; ++j) {
                H[i * n + j] -= w * std::conj(v[j]);
            }
        }

        for (std::size_t i = 0; i < n; ++i) {
            Complex dot(0.0, 0.0);
            dot += Q[i * n + k + 1] * v[k + 1];
            for (std::size_t j = k + 2; j < n; ++j) {
                dot += Q[i * n + j] * v[j];
            }
            Complex w = beta * dot;
            Q[i * n + k + 1] -= w * std::conj(v[k + 1]);
            for (std::size_t j = k + 2; j < n; ++j) {
                Q[i * n + j] -= w * std::conj(v[j]);
            }
        }

        for (std::size_t i = k + 2; i < n; ++i) {
            H[i * n + k] = Complex(0.0, 0.0);
        }
        H[(k + 1) * n + k] = alpha;
    }
    return true;
}

inline bool Backend::schur(Complex* A, Complex* T, Complex* Q, std::size_t n,
                           Workspace& ws, Error* err) {
    for (std::size_t i = 0; i < n * n; ++i) {
        T[i] = A[i];
    }
    if (!hessenberg(T, Q, n, ws, err)) {
        return false;
    }

    const double scale = std::max(1.0, detail::max_abs(T, n, n));
    std::size_t hi = n == 0 ? 0 : n - 1;
    std::size_t total_iters = 0;
    std::size_t stagnation = 0;
    const std::size_t max_iters = std::max<std::size_t>(80, 45 * n);

    while (hi > 0) {
        std::size_t l = hi;
        while (l > 0) {
            const double d = std::abs(T[(l - 1) * n + l - 1]) +
                             std::abs(T[l * n + l]);
            const double floor = scale * 1.0e-14;
            const double tol = 64.0 * detail::kEps * std::max(d, floor);
            if (std::abs(T[l * n + l - 1]) <= tol) {
                T[l * n + l - 1] = Complex(0.0, 0.0);
                break;
            }
            --l;
        }

        if (l == hi) {
            --hi;
            stagnation = 0;
            continue;
        }

        if (total_iters++ > max_iters) {
            set_error(err, Status::did_not_converge,
                      "complex Schur QR iteration did not converge");
            return false;
        }

        Complex mu = T[hi * n + hi];
        if (hi > l) {
            const Complex a = T[(hi - 1) * n + hi - 1];
            const Complex b = T[(hi - 1) * n + hi];
            const Complex c = T[hi * n + hi - 1];
            const Complex d = T[hi * n + hi];
            const Complex tr = a + d;
            const Complex disc = std::sqrt(tr * tr * 0.25 - (a * d - b * c));
            const Complex r1 = tr * 0.5 + disc;
            const Complex r2 = tr * 0.5 - disc;
            mu = std::abs(r1 - d) <= std::abs(r2 - d) ? r1 : r2;
        }

        if ((total_iters % 16) == 0 && stagnation > 3) {
            const double theta = 0.37;
            mu += Complex(theta * scale, theta * scale);
        }
        if ((total_iters % 8) == 0) {
            ++stagnation;
        }

        for (std::size_t k = l; k < hi; ++k) {
            Complex x = (k == l) ? T[k * n + k] - mu : T[k * n + k];
            Complex y = T[(k + 1) * n + k];
            if (std::abs(y) == 0.0) {
                continue;
            }
            Complex cg, sg;
            detail::givens_zero(x, y, cg, sg);

            for (std::size_t j = 0; j < n; ++j) {
                Complex h0 = T[k * n + j];
                Complex h1 = T[(k + 1) * n + j];
                T[k * n + j] = cg * h0 + sg * h1;
                T[(k + 1) * n + j] = -std::conj(sg) * h0 + std::conj(cg) * h1;
            }
            for (std::size_t i = 0; i < n; ++i) {
                Complex h0 = T[i * n + k];
                Complex h1 = T[i * n + k + 1];
                T[i * n + k] = h0 * std::conj(cg) + h1 * std::conj(sg);
                T[i * n + k + 1] = -h0 * sg + h1 * cg;
            }
            for (std::size_t i = 0; i < n; ++i) {
                Complex q0 = Q[i * n + k];
                Complex q1 = Q[i * n + k + 1];
                Q[i * n + k] = q0 * std::conj(cg) + q1 * std::conj(sg);
                Q[i * n + k + 1] = -q0 * sg + q1 * cg;
            }
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < i; ++j) {
            T[i * n + j] = Complex(0.0, 0.0);
        }
    }
    return true;
}

inline void Backend::cluster_diagonals(const Complex* T, std::size_t n,
                                       double scale, int* cluster,
                                       std::size_t* ranges,
                                       std::size_t& count) noexcept {
    count = 0;
    if (n == 0) {
        ranges[0] = 0;
        return;
    }
    ranges[0] = 0;
    int id = 0;
    cluster[0] = id;
    for (std::size_t i = 1; i < n; ++i) {
        const Complex a = T[(i - 1) * n + i - 1];
        const Complex b = T[i * n + i];
        const double base = std::max({1.0, std::abs(a), std::abs(b), 0.25 * scale});
        const double tol = detail::kClusterTolerance * base;
        if (std::abs(b - a) > tol) {
            ranges[++count] = i;
            ++id;
        }
        cluster[i] = id;
    }
    ranges[++count] = n;
}

inline bool Backend::branch_and_singular_check(const Complex* T, std::size_t n,
                                               bool real_input, Error* err) noexcept {
    const double scale = std::max(1.0, detail::max_abs(T, n, n));
    const double numerical_floor =
        detail::kBranchToleranceFactor * detail::kEps *
        std::max<double>(static_cast<double>(n), 1.0) * scale;
    double min_diag = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < n; ++i) {
        const Complex z = T[i * n + i];
        const double az = std::abs(z);
        min_diag = std::min(min_diag, az);
        if (az <= numerical_floor) {
            set_error(err, Status::singular,
                      "matrix is singular or numerically singular");
            return false;
        }
        if (std::abs(z.imag()) <= numerical_floor && z.real() <= 0.0) {
            (void)real_input;
            set_error(err, Status::negative_real_eigenvalue,
                      "eigenvalue lies on or numerically on the negative real axis");
            return false;
        }
    }
    (void)min_diag;
    return true;
}

inline bool Backend::sqrt_upper(const Complex* B, Complex* Y, std::size_t n,
                                Complex* scratch0, Complex* scratch1,
                                Error* err) noexcept {
    (void)scratch0;
    (void)scratch1;
    if (n == 0) {
        return true;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const Complex z = B[i * n + i];
        if (std::abs(z.imag()) <= detail::kBranchToleranceFactor * detail::kEps *
                                      std::max(1.0, std::abs(z)) &&
            z.real() <= 0.0) {
            set_error(err, Status::branch_unavailable,
                      "principal matrix square root is not unique on the branch cut");
            return false;
        }
        Y[i * n + i] = detail::principal_sqrt(z);
    }
    for (std::size_t d = 1; d < n; ++d) {
        for (std::size_t i = 0; i + d < n; ++i) {
            const std::size_t j = i + d;
            Complex rhs = B[i * n + j];
            for (std::size_t k = i + 1; k < j; ++k) {
                rhs -= Y[i * n + k] * Y[k * n + j];
            }
            const Complex den = Y[i * n + i] + Y[j * n + j];
            if (std::abs(den) == 0.0 || !detail::finite_complex(den)) {
                set_error(err, Status::branch_unavailable,
                          "matrix square root recurrence has a vanishing denominator");
                return false;
            }
            Y[i * n + j] = rhs / den;
        }
    }
    return true;
}

inline bool Backend::log_series(const Complex* X, Complex* L, std::size_t n,
                                Complex* scratch0, Complex* scratch1,
                                Error* err) noexcept {
    if (n == 0) {
        return true;
    }
    detail::upper_copy(X, L, n);
    if (n == 1) {
        return true;
    }

    Complex* power = scratch0;
    Complex* next = scratch1;
    detail::upper_mul(X, X, power, n);
    detail::upper_add_scaled(L, power, Complex(-0.5, 0.0), n);
    const double lscale = std::max(detail::fro_norm(L, n, n), 1.0);

    for (std::size_t k = 3; k <= n + 32; ++k) {
        detail::upper_mul(power, X, next, n);
        const double sign = (k & 1U) != 0U ? 1.0 : -1.0;
        detail::upper_add_scaled(L, next, Complex(sign / static_cast<double>(k), 0.0), n);
        const double tscale = detail::fro_norm(next, n, n);
        std::swap(power, next);
        if (tscale <= 64.0 * detail::kEps * std::max(lscale, 1.0) ||
            !detail::finite_complex(next[0])) {
            break;
        }
    }

    for (std::size_t i = 0; i < n * n; ++i) {
        if (!detail::finite_complex(L[i])) {
            set_error(err, Status::overflow, "matrix logarithm series overflowed");
            return false;
        }
    }
    return true;
}

inline bool Backend::exp_series(const Complex* X, Complex* E, std::size_t n,
                                Complex* scratch0, Complex* scratch1,
                                Error* err) noexcept {
    detail::upper_identity(E, n);
    if (n == 0) {
        return true;
    }
    Complex* term = scratch0;
    Complex* next = scratch1;
    detail::upper_identity(term, n);
    const double scale = std::max(1.0, detail::max_row_sum(X, n, n));
    for (std::size_t k = 1; k <= n + 64; ++k) {
        detail::upper_mul(term, X, next, n);
        const Complex inv(1.0 / static_cast<double>(k), 0.0);
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = i; j < n; ++j) {
                next[i * n + j] *= inv;
            }
        }
        detail::upper_add_scaled(E, next, Complex(1.0, 0.0), n);
        const double tscale = detail::fro_norm(next, n, n);
        std::swap(term, next);
        if (tscale <= 32.0 * detail::kEps * std::max(scale, 1.0)) {
            break;
        }
    }
    for (std::size_t i = 0; i < n * n; ++i) {
        if (!detail::finite_complex(E[i])) {
            set_error(err, Status::overflow, "matrix exponential series overflowed");
            return false;
        }
    }
    return true;
}

inline bool Backend::log_diagonal_block(const Complex* B, Complex* L,
                                        std::size_t m, Complex* scratch0,
                                        Complex* scratch1, Complex* scratch2,
                                        Complex* scratch3, Error* err) {
    if (m == 1) {
        const Complex z = B[0];
        if (z.real() <= 0.0 && std::abs(z.imag()) <=
                                  detail::kBranchToleranceFactor * detail::kEps *
                                      std::max(1.0, std::abs(z))) {
            set_error(err, Status::negative_real_eigenvalue,
                      "principal logarithm is not real on the negative real axis");
            return false;
        }
        L[0] = detail::principal_log(z);
        return true;
    }

    std::size_t len = m * m;
    for (std::size_t i = 0; i < len; ++i) {
        scratch0[i] = B[i];
    }
    detail::upper_zero(scratch0, m);

    std::size_t roots = 0;
    constexpr double root_target = 1.0e-4;
    while (detail::fro_norm(scratch0, m, m) > 0.0) {
        bool close_to_identity = true;
        double dnorm = 0.0;
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i; j < m; ++j) {
                const Complex target = i == j ? Complex(1.0, 0.0)
                                              : Complex(0.0, 0.0);
                dnorm += std::norm(scratch0[i * m + j] - target);
            }
        }
        dnorm = std::sqrt(dnorm);
        close_to_identity = dnorm <= root_target;
        if (close_to_identity) {
            break;
        }
        if (!sqrt_upper(scratch0, scratch1, m, scratch2, scratch3, err)) {
            return false;
        }
        std::swap(scratch0, scratch1);
        ++roots;
        if (roots > 96) {
            set_error(err, Status::did_not_converge,
                      "square-root scaling for logarithm did not converge");
            return false;
        }
    }

    for (std::size_t i = 0; i < m; ++i) {
        scratch0[i * m + i] -= Complex(1.0, 0.0);
    }
    if (!log_series(scratch0, L, m, scratch1, scratch2, err)) {
        return false;
    }
    const double scale_factor = std::ldexp(1.0, static_cast<int>(roots));
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = i; j < m; ++j) {
            L[i * m + j] *= scale_factor;
        }
    }
    return true;
}

inline bool Backend::exp_diagonal_block(const Complex* B, Complex* E,
                                        std::size_t m, Complex* scratch0,
                                        Complex* scratch1, Complex* scratch2,
                                        Complex* scratch3, Error* err) {
    if (m == 1) {
        E[0] = std::exp(B[0]);
        if (!detail::finite_complex(E[0])) {
            set_error(err, Status::overflow, "matrix exponential overflowed");
            return false;
        }
        return true;
    }

    Complex center(0.0, 0.0);
    for (std::size_t i = 0; i < m; ++i) {
        center += B[i * m + i];
    }
    center /= static_cast<double>(m);

    const std::size_t len = m * m;
    for (std::size_t i = 0; i < len; ++i) {
        scratch0[i] = B[i];
    }
    for (std::size_t i = 0; i < m; ++i) {
        scratch0[i * m + i] -= center;
    }

    const double cnorm = detail::max_row_sum(scratch0, m, m);
    std::size_t squarings = 0;
    double scaled_norm = cnorm;
    while (scaled_norm > 0.5) {
        scaled_norm *= 0.5;
        ++squarings;
        if (squarings > 1000) {
            set_error(err, Status::overflow, "matrix exponential scaling overflowed");
            return false;
        }
    }
    const double down = squarings == 0 ? 1.0 : std::ldexp(1.0, -static_cast<int>(squarings));
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = i; j < m; ++j) {
            scratch0[i * m + j] *= down;
        }
    }

    Complex* cur = E;
    Complex* other = scratch1;
    if (!exp_series(scratch0, cur, m, scratch2, scratch3, err)) {
        return false;
    }
    for (std::size_t s = 0; s < squarings; ++s) {
        detail::upper_mul(cur, cur, other, m);
        std::swap(cur, other);
        if (!detail::finite_complex(cur[0])) {
            set_error(err, Status::overflow, "matrix exponential squaring overflowed");
            return false;
        }
    }
    if (cur != E) {
        detail::upper_copy(cur, E, m);
    }
    const Complex scalar = std::exp(center);
    if (!detail::finite_complex(scalar)) {
        set_error(err, Status::overflow, "matrix exponential scalar factor overflowed");
        return false;
    }
    for (std::size_t i = 0; i < m; ++i) {
        for (std::size_t j = i; j < m; ++j) {
            E[i * m + j] *= scalar;
        }
    }
    return true;
}

inline bool Backend::triangular_log(const Complex* T, Complex* F, std::size_t n,
                                    Workspace& ws, Error* err) {
    detail::upper_zero(F, n);
    const double scale = detail::max_abs(T, n, n);
    std::size_t nclusters = 0;
    cluster_diagonals(T, n, scale, ws.cluster_.data(), ws.ranges_.data(), nclusters);

    for (std::size_t c = 0; c < nclusters; ++c) {
        const std::size_t s = ws.ranges_[c];
        const std::size_t e = ws.ranges_[c + 1];
        const std::size_t m = e - s;
        if (m == 1) {
            const Complex z = T[s * n + s];
            if (z.real() <= 0.0 &&
                std::abs(z.imag()) <= detail::kBranchToleranceFactor * detail::kEps *
                                          std::max(1.0, std::abs(z))) {
                set_error(err, Status::negative_real_eigenvalue,
                          "principal logarithm is not real on the negative real axis");
                return false;
            }
            F[s * n + s] = detail::principal_log(z);
            continue;
        }
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i; j < m; ++j) {
                ws.scratch0_[i * m + j] = T[(s + i) * n + (s + j)];
            }
            for (std::size_t j = 0; j < i; ++j) {
                ws.scratch0_[i * m + j] = Complex(0.0, 0.0);
            }
        }
        if (!log_diagonal_block(ws.scratch0_.data(), ws.scratch1_.data(), m,
                                ws.scratch2_.data(), ws.scratch3_.data(),
                                ws.scratch0_.data(), ws.scratch0_.data(), err)) {
            return false;
        }
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i; j < m; ++j) {
                F[(s + i) * n + (s + j)] = ws.scratch1_[i * m + j];
            }
        }
    }

    for (std::size_t d = 1; d + 1 <= n; ++d) {
        for (std::size_t i = 0; i + d < n; ++i) {
            const std::size_t j = i + d;
            if (ws.cluster_[i] == ws.cluster_[j]) {
                continue;
            }
            const Complex den = T[j * n + j] - T[i * n + i];
            if (std::abs(den) == 0.0) {
                set_error(err, Status::branch_unavailable,
                          "logarithm recurrence has a vanishing spectral denominator");
                return false;
            }
            Complex rhs = T[i * n + j] * (F[j * n + j] - F[i * n + i]);
            for (std::size_t k = i + 1; k < j; ++k) {
                rhs += F[i * n + k] * T[k * n + j] -
                       T[i * n + k] * F[k * n + j];
            }
            F[i * n + j] = rhs / den;
            if (!detail::finite_complex(F[i * n + j])) {
                set_error(err, Status::overflow,
                          "logarithm recurrence produced a non-finite entry");
                return false;
            }
        }
    }
    return true;
}

inline bool Backend::triangular_exp(const Complex* B, Complex* E, std::size_t n,
                                    Workspace& ws, Error* err) {
    detail::upper_zero(E, n);
    const double scale = detail::max_abs(B, n, n);
    std::size_t nclusters = 0;
    cluster_diagonals(B, n, scale, ws.cluster_.data(), ws.ranges_.data(), nclusters);

    for (std::size_t c = 0; c < nclusters; ++c) {
        const std::size_t s = ws.ranges_[c];
        const std::size_t e = ws.ranges_[c + 1];
        const std::size_t m = e - s;
        if (m == 1) {
            E[s * n + s] = std::exp(B[s * n + s]);
            if (!detail::finite_complex(E[s * n + s])) {
                set_error(err, Status::overflow, "matrix exponential overflowed");
                return false;
            }
            continue;
        }
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i; j < m; ++j) {
                ws.scratch0_[i * m + j] = B[(s + i) * n + (s + j)];
            }
            for (std::size_t j = 0; j < i; ++j) {
                ws.scratch0_[i * m + j] = Complex(0.0, 0.0);
            }
        }
        if (!exp_diagonal_block(ws.scratch0_.data(), ws.scratch1_.data(), m,
                                ws.scratch2_.data(), ws.scratch3_.data(),
                                ws.scratch0_.data(), ws.scratch0_.data(), err)) {
            return false;
        }
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = i; j < m; ++j) {
                E[(s + i) * n + (s + j)] = ws.scratch1_[i * m + j];
            }
        }
    }

    for (std::size_t d = 1; d + 1 <= n; ++d) {
        for (std::size_t i = 0; i + d < n; ++i) {
            const std::size_t j = i + d;
            if (ws.cluster_[i] == ws.cluster_[j]) {
                continue;
            }
            const Complex den = B[j * n + j] - B[i * n + i];
            if (std::abs(den) == 0.0) {
                set_error(err, Status::branch_unavailable,
                          "exponential recurrence has a vanishing spectral denominator");
                return false;
            }
            Complex rhs = B[i * n + j] * (E[j * n + j] - E[i * n + i]);
            for (std::size_t k = i + 1; k < j; ++k) {
                rhs += E[i * n + k] * B[k * n + j] -
                       B[i * n + k] * E[k * n + j];
            }
            E[i * n + j] = rhs / den;
            if (!detail::finite_complex(E[i * n + j])) {
                set_error(err, Status::overflow,
                          "exponential recurrence produced a non-finite entry");
                return false;
            }
        }
    }
    return true;
}

inline bool Backend::reconstruct(const Complex* Q, const Complex* F, Complex* out,
                                 std::size_t n, Workspace& ws) {
    detail::dense_mul(Q, F, ws.scratch0_.data(), n);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += ws.scratch0_[i * n + k] * std::conj(Q[j * n + k]);
            }
            out[i * n + j] = sum;
        }
    }
    return true;
}

inline bool Backend::analyze(const Matrix& A, Workspace& ws, Error* err) {
    const std::size_t n = A.rows();
    if (!validate_input(A, err)) {
        return false;
    }
    if (!ensure_workspace(ws, n, false, err)) {
        return false;
    }
    for (std::size_t i = 0; i < n * n; ++i) {
        ws.a_[i] = A.data()[i];
    }
    if (!schur(ws.a_.data(), ws.t_.data(), ws.q_.data(), n, ws, err)) {
        return false;
    }
    if (!branch_and_singular_check(ws.t_.data(), n, A.is_real(), err)) {
        return false;
    }
    return triangular_log(ws.t_.data(), ws.f_.data(), n, ws, err);
}

inline bool Backend::matrix_exp_from_log_triangle(const Complex* logT,
                                                  const Complex* Q, Complex* out,
                                                  std::size_t n, Workspace& ws,
                                                  Error* err) {
    if (!triangular_exp(logT, ws.g_.data(), n, ws, err)) {
        return false;
    }
    reconstruct(Q, ws.g_.data(), out, n, ws);
    return true;
}

inline bool Backend::compute_log_into(const Matrix& A, Matrix& out,
                                      Certificate* cert, Workspace& ws,
                                      Error* err) {
    if (err) {
        err->clear();
    }
    const std::size_t n = A.rows();
    if (!validate_input(A, err)) {
        return false;
    }
    if (!ensure_workspace(ws, n, false, err)) {
        return false;
    }
    if (out.rows() != n || out.cols() != n) {
        out.resize(n, n);
    }
    if (!analyze(A, ws, err)) {
        return false;
    }
    reconstruct(ws.q_.data(), ws.f_.data(), out.data(), n, ws);
    if (A.is_real()) {
        out.force_real();
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (!detail::finite_complex(out.data()[i])) {
            set_error(err, Status::overflow, "matrix logarithm was not finite");
            return false;
        }
    }

    if (cert != nullptr) {
        cert->finite = true;
        cert->real_closure_exact = !A.is_real() || out.max_imaginary_abs() == 0.0;
        if (!matrix_exp_from_log_triangle(ws.f_.data(), ws.q_.data(),
                                          ws.c_.data(), n, ws, err)) {
            return false;
        }
        const double anorm = A.frobenius_norm();
        const double denom = std::max(anorm, std::numeric_limits<double>::min());
        double diff2 = 0.0;
        double maxdiff = 0.0;
        double maxa = 0.0;
        for (std::size_t i = 0; i < n * n; ++i) {
            diff2 += std::norm(ws.c_[i] - A.data()[i]);
            maxdiff = std::max(maxdiff, std::abs(ws.c_[i] - A.data()[i]));
            maxa = std::max(maxa, std::abs(A.data()[i]));
        }
        cert->log_exp_relative_residual = std::sqrt(diff2) / denom;
        cert->log_exp_max_relative_residual =
            maxdiff / std::max(maxa, std::numeric_limits<double>::min());

        cert->inverse_log_residual = cert->log_exp_relative_residual;
    }
    return true;
}

inline bool Backend::compute_power_into(const Matrix& A, double p, Matrix& out,
                                        Certificate* cert, Workspace& ws,
                                        Error* err) {
    if (err) {
        err->clear();
    }
    const std::size_t n = A.rows();
    if (!validate_input(A, err)) {
        return false;
    }
    if (!std::isfinite(p)) {
        set_error(err, Status::invalid_argument, "real exponent must be finite");
        return false;
    }
    if (!ensure_workspace(ws, n, false, err)) {
        return false;
    }
    if (out.rows() != n || out.cols() != n) {
        out.resize(n, n);
    }
    if (p == 0.0) {
        for (std::size_t i = 0; i < n * n; ++i) {
            out.data()[i] = Complex(0.0, 0.0);
        }
        for (std::size_t i = 0; i < n; ++i) {
            out(i, i) = Complex(1.0, 0.0);
        }
        out.force_real();
        if (cert != nullptr) {
            cert->finite = true;
            cert->real_closure_exact = true;
            cert->power_complement_relative_residual = 0.0;
            cert->power_semigroup_relative_residual = 0.0;
        }
        return true;
    }
    if (p == 1.0) {
        for (std::size_t i = 0; i < n * n; ++i) {
            out.data()[i] = A.data()[i];
        }
        if (cert != nullptr) {
            cert->finite = true;
            cert->real_closure_exact = !A.is_real() || out.max_imaginary_abs() == 0.0;
            cert->power_complement_relative_residual = 0.0;
            cert->power_semigroup_relative_residual = 0.0;
        }
        return true;
    }
    if (!analyze(A, ws, err)) {
        return false;
    }

    for (std::size_t i = 0; i < n * n; ++i) {
        ws.c_[i] = Complex(p, 0.0) * ws.f_[i];
    }
    if (!triangular_exp(ws.c_.data(), ws.g_.data(), n, ws, err)) {
        return false;
    }
    reconstruct(ws.q_.data(), ws.g_.data(), out.data(), n, ws);
    if (A.is_real()) {
        out.force_real();
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (!detail::finite_complex(out.data()[i])) {
            set_error(err, Status::overflow, "matrix power was not finite");
            return false;
        }
    }

    if (cert != nullptr) {
        cert->finite = true;
        cert->real_closure_exact = !A.is_real() || out.max_imaginary_abs() == 0.0;

        // exp(p log A) exp((1-p) log A) must reproduce A.  The certificate is
        // evaluated in Schur coordinates, which is invariant under Q.
        for (std::size_t i = 0; i < n * n; ++i) {
            ws.c_[i] = Complex(1.0 - p, 0.0) * ws.f_[i];
        }
        if (!triangular_exp(ws.c_.data(), ws.a_.data(), n, ws, err)) {
            return false;
        }
        detail::upper_mul(ws.g_.data(), ws.a_.data(), ws.scratch0_.data(), n);
        double diff2 = 0.0;
        double t2 = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = i; j < n; ++j) {
                diff2 += std::norm(ws.scratch0_[i * n + j] - ws.t_[i * n + j]);
                t2 += std::norm(ws.t_[i * n + j]);
            }
        }
        cert->power_complement_relative_residual =
            std::sqrt(diff2) / std::max(std::sqrt(t2), std::numeric_limits<double>::min());

        for (std::size_t i = 0; i < n * n; ++i) {
            ws.c_[i] = Complex(2.0 * p, 0.0) * ws.f_[i];
        }
        if (!triangular_exp(ws.c_.data(), ws.a_.data(), n, ws, err)) {
            return false;
        }
        detail::upper_mul(ws.g_.data(), ws.g_.data(), ws.scratch0_.data(), n);
        double diff3 = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = i; j < n; ++j) {
                diff3 += std::norm(ws.scratch0_[i * n + j] - ws.a_[i * n + j]);
            }
        }
        cert->power_semigroup_relative_residual =
            std::sqrt(diff3) / std::max(std::sqrt(t2), std::numeric_limits<double>::min());
    }
    return true;
}

inline bool Backend::compute_frechet_log_into(const Matrix& A, const Matrix& E,
                                              Matrix& out, Certificate* cert,
                                              Workspace& ws, Error* err) {
    if (err) {
        err->clear();
    }
    const std::size_t n = A.rows();
    if (!validate_input(A, err) || !validate_direction(A, E, err)) {
        return false;
    }
    if (!ensure_workspace(ws, n, true, err)) {
        return false;
    }
    if (out.rows() != n || out.cols() != n) {
        out.resize(n, n);
    }
    if (!analyze(A, ws, err)) {
        return false;
    }

    // Etr = Q^H E Q.
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += std::conj(ws.q_[k * n + i]) * E.data()[k * n + j];
            }
            ws.c_[i * n + j] = sum;
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += ws.c_[i * n + k] * ws.q_[k * n + j];
            }
            ws.scratch0_[i * n + j] = sum;
        }
    }

    const std::size_t nn = 2 * n;
    std::fill(ws.big_t_.begin(), ws.big_t_.begin() + nn * nn, Complex(0.0, 0.0));
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            ws.big_t_[i * nn + j] = ws.t_[i * n + j];
            ws.big_t_[(n + i) * nn + (n + j)] = ws.t_[i * n + j];
            ws.big_t_[i * nn + (n + j)] = ws.scratch0_[i * n + j];
        }
    }
    if (!triangular_log(ws.big_t_.data(), ws.big_f_.data(), nn, ws, err)) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            ws.f_[i * n + j] = ws.big_f_[i * nn + (n + j)];
        }
    }
    reconstruct(ws.q_.data(), ws.f_.data(), out.data(), n, ws);
    if (A.is_real()) {
        out.force_real();
    }

    if (cert != nullptr) {
        cert->finite = true;
        cert->real_closure_exact = !A.is_real() || out.max_imaginary_abs() == 0.0;
        const double enorm = E.frobenius_norm();
        const double lnum = detail::fro_norm(ws.f_.data(), n, n);
        const double anorm = A.frobenius_norm();
        if (enorm == 0.0) {
            cert->frechet_condition_estimate = 0.0;
        } else {
            cert->frechet_condition_estimate =
                (lnum / enorm) * (anorm / std::max(1.0, anorm));
        }
    }
    return true;
}

inline bool Backend::compute_frechet_power_into(const Matrix& A, double p,
                                                const Matrix& E, Matrix& out,
                                                Certificate* cert, Workspace& ws,
                                                Error* err) {
    if (err) {
        err->clear();
    }
    const std::size_t n = A.rows();
    if (!validate_input(A, err) || !validate_direction(A, E, err)) {
        return false;
    }
    if (!std::isfinite(p)) {
        set_error(err, Status::invalid_argument, "real exponent must be finite");
        return false;
    }
    if (!ensure_workspace(ws, n, true, err)) {
        return false;
    }
    if (out.rows() != n || out.cols() != n) {
        out.resize(n, n);
    }
    if (p == 0.0) {
        for (std::size_t i = 0; i < n * n; ++i) {
            out.data()[i] = Complex(0.0, 0.0);
        }
        out.force_real();
        if (cert != nullptr) {
            cert->finite = true;
            cert->real_closure_exact = true;
            cert->frechet_condition_estimate = 0.0;
        }
        return true;
    }
    if (p == 1.0) {
        for (std::size_t i = 0; i < n * n; ++i) {
            out.data()[i] = E.data()[i];
        }
        if (A.is_real()) {
            out.force_real();
        }
        if (cert != nullptr) {
            cert->finite = true;
            cert->real_closure_exact = true;
        }
        return true;
    }
    if (!analyze(A, ws, err)) {
        return false;
    }

    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += std::conj(ws.q_[k * n + i]) * E.data()[k * n + j];
            }
            ws.c_[i * n + j] = sum;
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += ws.c_[i * n + k] * ws.q_[k * n + j];
            }
            ws.scratch0_[i * n + j] = sum;
        }
    }

    const std::size_t nn = 2 * n;

    // D exp(B)[p D log(A)[E]] is evaluated from two structured triangular
    // functions.  The first block gives D log(A)[E] in its (1,2) block; the
    // second block applies the Frechet derivative of exp at B = p log(A).
    std::fill(ws.big_t_.begin(), ws.big_t_.begin() + nn * nn, Complex(0.0, 0.0));
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            ws.big_t_[i * nn + j] = ws.t_[i * n + j];
            ws.big_t_[(n + i) * nn + (n + j)] = ws.t_[i * n + j];
            ws.big_t_[i * nn + (n + j)] = ws.scratch0_[i * n + j];
        }
    }
    if (!triangular_log(ws.big_t_.data(), ws.big_f_.data(), nn, ws, err)) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            ws.c_[i * n + j] = ws.big_f_[i * nn + (n + j)];
        }
    }

    std::fill(ws.big_t_.begin(), ws.big_t_.begin() + nn * nn, Complex(0.0, 0.0));
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i; j < n; ++j) {
            const Complex z = Complex(p, 0.0) * ws.f_[i * n + j];
            ws.big_t_[i * nn + j] = z;
            ws.big_t_[(n + i) * nn + (n + j)] = z;
            ws.big_t_[i * nn + (n + j)] = Complex(p, 0.0) * ws.c_[i * n + j];
        }
    }
    if (!triangular_exp(ws.big_t_.data(), ws.big_f_.data(), nn, ws, err)) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            ws.c_[i * n + j] = ws.big_f_[i * nn + (n + j)];
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            ws.f_[i * n + j] = ws.c_[i * n + j];
        }
    }
    reconstruct(ws.q_.data(), ws.f_.data(), out.data(), n, ws);
    if (A.is_real()) {
        out.force_real();
    }

    if (cert != nullptr) {
        cert->finite = true;
        cert->real_closure_exact = !A.is_real() || out.max_imaginary_abs() == 0.0;
        const double enorm = E.frobenius_norm();
        cert->frechet_condition_estimate =
            enorm == 0.0 ? 0.0 : detail::fro_norm(ws.f_.data(), n, n) / enorm;
    }
    return true;
}

inline bool Backend::evaluate_into(const Matrix& A, double p, const Matrix& E,
                                   EvaluationResult& out, Workspace& ws,
                                   Error* err) {
    const std::size_t n = A.rows();
    if (!validate_input(A, err) || !validate_direction(A, E, err)) {
        return false;
    }
    if (!std::isfinite(p)) {
        set_error(err, Status::invalid_argument, "real exponent must be finite");
        return false;
    }
    out.resize(n);
    bool ok = compute_log_into(A, out.log, &out.certificate, ws, err);
    if (!ok) {
        return false;
    }
    ok = compute_power_into(A, p, out.power, &out.certificate, ws, err);
    if (!ok) {
        return false;
    }
    ok = compute_frechet_log_into(A, E, out.frechet_log, &out.certificate, ws, err);
    if (!ok) {
        return false;
    }
    return compute_frechet_power_into(A, p, E, out.frechet_power,
                                      &out.certificate, ws, err);
}

inline bool matrix_log_into(const Matrix& A, Matrix& out, Workspace& ws,
                            Certificate* cert, Error* err) {
    if (err) {
        err->clear();
    }
    return Backend::compute_log_into(A, out, cert, ws, err);
}

inline bool matrix_power_into(const Matrix& A, double p, Matrix& out,
                              Workspace& ws, Certificate* cert, Error* err) {
    if (err) {
        err->clear();
    }
    return Backend::compute_power_into(A, p, out, cert, ws, err);
}

inline bool frechet_log_into(const Matrix& A, const Matrix& E, Matrix& out,
                             Workspace& ws, Certificate* cert, Error* err) {
    if (err) {
        err->clear();
    }
    return Backend::compute_frechet_log_into(A, E, out, cert, ws, err);
}

inline bool frechet_power_into(const Matrix& A, double p, const Matrix& E,
                               Matrix& out, Workspace& ws, Certificate* cert,
                               Error* err) {
    if (err) {
        err->clear();
    }
    return Backend::compute_frechet_power_into(A, p, E, out, cert, ws, err);
}

inline bool evaluate_into(const Matrix& A, double p, const Matrix& E,
                          EvaluationResult& out, Workspace& ws, Error* err) {
    if (err) {
        err->clear();
    }
    return Backend::evaluate_into(A, p, E, out, ws, err);
}

namespace detail {

[[noreturn]] inline void throw_error(const Error& err) {
    throw MatrixFunctionError(err.code, err.message);
}

} // namespace detail

inline Matrix matrix_log(const Matrix& A) {
    Workspace ws(A.rows(), false);
    Error err;
    Matrix out;
    if (!matrix_log_into(A, out, ws, nullptr, &err)) {
        detail::throw_error(err);
    }
    return out;
}

inline Matrix matrix_power(const Matrix& A, double p) {
    Workspace ws(A.rows(), false);
    Error err;
    Matrix out;
    Certificate cert;
    if (!matrix_power_into(A, p, out, ws, &cert, &err)) {
        detail::throw_error(err);
    }
    return out;
}

inline Matrix frechet_log(const Matrix& A, const Matrix& E) {
    Workspace ws(A.rows(), true);
    Error err;
    Matrix out;
    if (!frechet_log_into(A, E, out, ws, nullptr, &err)) {
        detail::throw_error(err);
    }
    return out;
}

inline Matrix frechet_power(const Matrix& A, double p, const Matrix& E) {
    Workspace ws(A.rows(), true);
    Error err;
    Matrix out;
    if (!frechet_power_into(A, p, E, out, ws, nullptr, &err)) {
        detail::throw_error(err);
    }
    return out;
}

inline EvaluationResult evaluate(const Matrix& A, double p, const Matrix& E) {
    Workspace ws(A.rows(), true);
    Error err;
    EvaluationResult out;
    if (!evaluate_into(A, p, E, out, ws, &err)) {
        detail::throw_error(err);
    }
    return out;
}

inline double certify_frechet_log_linearity(const Matrix& A, const Matrix& E1,
                                             const Matrix& E2, Workspace& ws,
                                             Error* err) {
    if (err) {
        err->clear();
    }
    Matrix sum(A.rows(), A.cols());
    for (std::size_t i = 0; i < sum.size(); ++i) {
        sum.data()[i] = E1.data()[i] + E2.data()[i];
    }
    Matrix l1, l2, ls;
    if (!frechet_log_into(A, E1, l1, ws, nullptr, err) ||
        !frechet_log_into(A, E2, l2, ws, nullptr, err) ||
        !frechet_log_into(A, sum, ls, ws, nullptr, err)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    double d2 = 0.0;
    double n2 = 0.0;
    for (std::size_t i = 0; i < ls.size(); ++i) {
        d2 += std::norm(ls.data()[i] - l1.data()[i] - l2.data()[i]);
        n2 += std::norm(ls.data()[i]);
    }
    return std::sqrt(d2) / std::max(std::sqrt(n2), std::numeric_limits<double>::min());
}

inline double certify_frechet_power_linearity(const Matrix& A, double p,
                                               const Matrix& E1,
                                               const Matrix& E2, Workspace& ws,
                                               Error* err) {
    if (err) {
        err->clear();
    }
    Matrix sum(A.rows(), A.cols());
    for (std::size_t i = 0; i < sum.size(); ++i) {
        sum.data()[i] = E1.data()[i] + E2.data()[i];
    }
    Matrix l1, l2, ls;
    if (!frechet_power_into(A, p, E1, l1, ws, nullptr, err) ||
        !frechet_power_into(A, p, E2, l2, ws, nullptr, err) ||
        !frechet_power_into(A, p, sum, ls, ws, nullptr, err)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    double d2 = 0.0;
    double n2 = 0.0;
    for (std::size_t i = 0; i < ls.size(); ++i) {
        d2 += std::norm(ls.data()[i] - l1.data()[i] - l2.data()[i]);
        n2 += std::norm(ls.data()[i]);
    }
    return std::sqrt(d2) / std::max(std::sqrt(n2), std::numeric_limits<double>::min());
}

inline double certify_power_semigroup(const Matrix& A, double p, double q,
                                      Workspace& ws, Error* err) {
    if (err) {
        err->clear();
    }
    Matrix ap, aq, apq, prod;
    if (!matrix_power_into(A, p, ap, ws, nullptr, err) ||
        !matrix_power_into(A, q, aq, ws, nullptr, err) ||
        !matrix_power_into(A, p + q, apq, ws, nullptr, err)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const std::size_t n = A.rows();
    prod.resize(n, n);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < n; ++j) {
            Complex sum(0.0, 0.0);
            for (std::size_t k = 0; k < n; ++k) {
                sum += ap(i, k) * aq(k, j);
            }
            prod(i, j) = sum;
        }
    }
    double d2 = 0.0;
    double n2 = 0.0;
    for (std::size_t i = 0; i < apq.size(); ++i) {
        d2 += std::norm(prod.data()[i] - apq.data()[i]);
        n2 += std::norm(apq.data()[i]);
    }
    return std::sqrt(d2) / std::max(std::sqrt(n2), std::numeric_limits<double>::min());
}

// Familiar aliases for scientific-computing callers.
inline Matrix logm(const Matrix& A) { return matrix_log(A); }
inline Matrix powm(const Matrix& A, double p) { return matrix_power(A, p); }
inline Matrix frechet_logm(const Matrix& A, const Matrix& E) {
    return frechet_log(A, E);
}
inline Matrix frechet_powm(const Matrix& A, double p, const Matrix& E) {
    return frechet_power(A, p, E);
}

} // namespace gsb

#endif
