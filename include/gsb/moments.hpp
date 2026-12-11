// gsb::MomentStream -- zero-dependency C++20 streaming weighted high-order
// moment statistics for multivariate skewness / kurtosis (Mardia metrics).
//
// Design goals (see README.md):
//   * Stable under huge baseline translations: all moments are accumulated
//     relative to a per-stream vector anchor (the first observed vector or a
//     user supplied anchor), so 1e9-scale shifts never reach moment formulas.
//   * Affine / rotation invariant: finalization whitens the weighted
//     covariance with a symmetric eigendecomposition and evaluates the exact
//     Mardia contractions.
//   * Mergeable shard states: canonical symmetric moment tensors are stored
//     compactly; merging reconciles different anchors with the multivariate
//     binomial shift and uses compensated summation.
//   * Safe degradation: near-singular covariance is reported as a status code
//     with finite (zeroed) metrics instead of NaN/Inf.
//   * Fixed 32-dimension hot kernel for throughput; state is < 2 MiB at d=32.

#ifndef GSB_MOMENTS_HPP_INCLUDED
#define GSB_MOMENTS_HPP_INCLUDED

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace gsb {

inline constexpr int kMaxDimension = 32;
inline constexpr double kDefaultCondGuard = 1.0e12;
inline constexpr int kVersionMajor = 1;
inline constexpr int kVersionMinor = 0;
inline constexpr int kVersionPatch = 0;

// Compiled anchor symbol (the statistics engine itself is header-inline).
int libraryVersion() noexcept;

enum class Status : int {
    Ok = 0,
    InvalidDimension = 1,
    BadPointer = 2,
    NonFiniteInput = 3,
    BadWeight = 4,
    EmptyStream = 5,
    SingularCovariance = 6,
    MomentOverflow = 7,
    MergeDimensionMismatch = 8,
    DeserializationError = 9,
    UnsupportedVersion = 10,
};

inline const char* statusMessage(Status code) noexcept {
    switch (code) {
    case Status::Ok: return "ok";
    case Status::InvalidDimension: return "dimension must be in [1, 32]";
    case Status::BadPointer: return "null data pointer";
    case Status::NonFiniteInput: return "input contains NaN or infinity";
    case Status::BadWeight: return "weight must be finite and non-negative";
    case Status::EmptyStream: return "no vectors were accumulated";
    case Status::SingularCovariance: return "covariance is near-singular; guarded";
    case Status::MomentOverflow: return "moment accumulator overflowed";
    case Status::MergeDimensionMismatch: return "cannot merge streams of different dimension";
    case Status::DeserializationError: return "corrupt or truncated state bytes";
    case Status::UnsupportedVersion: return "unsupported serialization version";
    }
    return "unknown status";
}

struct Config {
    int dimension = kMaxDimension;
    double singular_condition_limit = kDefaultCondGuard;
    // Fast default: fused-multiply-add canonical accumulation.  The anchor
    // design and compensated final reductions keep 1e-10-class accuracy; set
    // true for maximum-safety Kahan accumulation at a throughput cost.
    bool compensated = false;
};

struct Metrics {
    int dimension = 0;
    Status status = Status::Ok;
    double skewness = 0.0;   // Mardia multivariate skewness beta_1,d (>= 0)
    double kurtosis = 0.0;   // Mardia multivariate kurtosis beta_2,d
    double weight_sum = 0.0;
    double vector_count = 0.0;
    double eigen_min = 0.0;  // smallest covariance eigenvalue used
    double eigen_max = 0.0;  // largest covariance eigenvalue
    double condition = 0.0; // eigen_max / eigen_min

    bool finite() const noexcept {
        return std::isfinite(skewness) && std::isfinite(kurtosis) &&
               std::isfinite(weight_sum) && std::isfinite(condition) &&
               std::isfinite(eigen_min) && std::isfinite(eigen_max);
    }
};

namespace detail {

inline int pairCount(int d) noexcept { return d * (d + 1) / 2; }
inline int tripleCount(int d) noexcept { return d * (d + 1) * (d + 2) / 6; }

// Generic canonical pair id for arbitrary d (same enumeration, d independent
// because the block size for fixed i is (d-i), but the formula simplifies).
inline int canonicalPairId(int d, int i, int j) noexcept {
    // number of pairs with first index < i: sum_{a=0}^{i-1} (d-a)
    int before = i * d - i * (i - 1) / 2;
    return before + (j - i);
}

// Canonical triple id for i <= j <= k.
inline int canonicalTripleId(int d, int i, int j, int k) noexcept {
    int id = 0;
    for (int a = 0; a < i; ++a) id += (d - a) * (d - a + 1) / 2;
    for (int b = i; b < j; ++b) id += (d - b);
    id += (k - j);
    return id;
}

inline void kahanStep(double& sum, double& compensation, double value) noexcept {
    double y = value - compensation;
    double t = sum + y;
    compensation = (t - sum) - y;
    sum = t;
}

// Sum a small list of terms with compensated summation.
inline double compensatedSum(const double* terms, int count) noexcept {
    double sum = 0.0, comp = 0.0;
    for (int i = 0; i < count; ++i) kahanStep(sum, comp, terms[i]);
    return sum;
}

inline double dotKahan(const double* a, const double* b, int n) noexcept {
    double sum = 0.0, comp = 0.0;
    for (int i = 0; i < n; ++i) kahanStep(sum, comp, a[i] * b[i]);
    return sum;
}

// Cyclic Jacobi symmetric eigendecomposition.  On output A is destroyed and
// eig contains the diagonal eigenvalues while V columns are eigenvectors.
inline void jacobiEigen(std::vector<double> a, int n,
                        std::vector<double>& eig,
                        std::vector<double>& v) noexcept {
    eig.assign(n, 0.0);
    v.assign((size_t)n * n, 0.0);
    for (int i = 0; i < n; ++i) v[(size_t)i * n + i] = 1.0;

    for (int sweep = 0; sweep < 80; ++sweep) {
        double offSq = 0.0, diagSq = 0.0;
        for (int i = 0; i < n; ++i) {
            diagSq += a[(size_t)i * n + i] * a[(size_t)i * n + i];
            for (int j = i + 1; j < n; ++j)
                offSq += 2.0 * a[(size_t)i * n + j] * a[(size_t)i * n + j];
        }
        if (offSq <= 0.0) break;
        double scale = diagSq > 0.0 ? diagSq : 1.0;
        if (offSq <= 1.0e-26 * scale) break;

        for (int p = 0; p < n; ++p) {
            for (int q = p + 1; q < n; ++q) {
                double apq = a[(size_t)p * n + q];
                if (std::abs(apq) <= 0.0) continue;
                double app = a[(size_t)p * n + p];
                double aqq = a[(size_t)q * n + q];
                // Stable Jacobi angle (Numerical Recipes convention) matching
                // the R A R^T / V <- V R^T updates used below.
                double tau = (aqq - app) / (2.0 * apq);
                double t;
                if (tau >= 0.0) t = 1.0 / (tau + std::sqrt(1.0 + tau * tau));
                else t = -1.0 / (-tau + std::sqrt(1.0 + tau * tau));
                double c = 1.0 / std::sqrt(1.0 + t * t);
                double s = t * c;

                for (int k = 0; k < n; ++k) {
                    if (k == p || k == q) continue;
                    double akp = a[(size_t)k * n + p];
                    double akq = a[(size_t)k * n + q];
                    double nkp = c * akp - s * akq;
                    double nkq = s * akp + c * akq;
                    a[(size_t)k * n + p] = nkp;
                    a[(size_t)k * n + q] = nkq;
                    a[(size_t)p * n + k] = nkp;
                    a[(size_t)q * n + k] = nkq;
                }
                a[(size_t)p * n + p] =
                    c * c * app - 2.0 * s * c * apq + s * s * aqq;
                a[(size_t)q * n + q] =
                    s * s * app + 2.0 * s * c * apq + c * c * aqq;
                a[(size_t)p * n + q] = 0.0;
                a[(size_t)q * n + p] = 0.0;

                for (int k = 0; k < n; ++k) {
                    double vkp = v[(size_t)k * n + p];
                    double vkq = v[(size_t)k * n + q];
                    v[(size_t)k * n + p] = c * vkp - s * vkq;
                    v[(size_t)k * n + q] = s * vkp + c * vkq;
                }
            }
        }
    }
    for (int i = 0; i < n; ++i) eig[i] = a[(size_t)i * n + i];
}

} // namespace detail

class MomentStream {
public:
    MomentStream() : MomentStream(Config{}) {}

    explicit MomentStream(int dimension) : MomentStream(makeConfig(dimension)) {}

    explicit MomentStream(const Config& config) : cfg_(config) {
        int d = cfg_.dimension;
        if (d < 1 || d > kMaxDimension) d = kMaxDimension;
        d_ = d;
        const int t2 = detail::pairCount(d_);
        const int t3 = detail::tripleCount(d_);
        s1_.assign(d_, 0.0); c1_.assign(d_, 0.0);
        s2_.assign(t2, 0.0); c2_.assign(t2, 0.0);
        s3_.assign(t3, 0.0); c3_.assign(t3, 0.0);
        off4_.resize(t3);
        size_t off = 0;
        int t = 0;
        for (int i = 0; i < d_; ++i) {
            for (int j = i; j < d_; ++j) {
                for (int k = j; k < d_; ++k) {
                    off4_[t] = off;
                    off += static_cast<size_t>(d_ - k);
                    ++t;
                }
            }
        }
        t4_ = off;
        s4_.assign(t4_, 0.0); c4_.assign(t4_, 0.0);
        anchor_.fill(0.0);
    }

    int dimension() const noexcept { return d_; }
    const Config& config() const noexcept { return cfg_; }
    double weightSum() const noexcept { return W_; }
    std::uint64_t vectorCount() const noexcept { return count_; }
    bool hasAnchor() const noexcept { return anchored_; }

    // Approximate resident bytes owned by this stream's statistic arrays.
    std::size_t stateBytes() const noexcept {
        std::size_t bytes = sizeof(*this);
        bytes += s1_.capacity() * sizeof(double) + c1_.capacity() * sizeof(double);
        bytes += s2_.capacity() * sizeof(double) + c2_.capacity() * sizeof(double);
        bytes += s3_.capacity() * sizeof(double) + c3_.capacity() * sizeof(double);
        bytes += s4_.capacity() * sizeof(double) + c4_.capacity() * sizeof(double);
        bytes += off4_.capacity() * sizeof(std::size_t);
        return bytes;
    }

    // Fix the translation anchor before feeding vectors.  Normally the first
    // observed vector is adopted automatically.
    Status setAnchor(const double* anchor) noexcept {
        if (anchor == nullptr) return Status::BadPointer;
        for (int i = 0; i < d_; ++i)
            if (!std::isfinite(anchor[i])) return Status::NonFiniteInput;
        for (int i = 0; i < d_; ++i) anchor_[i] = anchor[i];
        anchored_ = true;
        return Status::Ok;
    }

    Status add(std::span<const double> vector, double weight = 1.0) {
        if (static_cast<int>(vector.size()) != d_) return Status::InvalidDimension;
        return add(vector.data(), weight);
    }

    Status add(const double* vector, double weight = 1.0) {
        if (vector == nullptr) return Status::BadPointer;
        if (!std::isfinite(weight) || weight < 0.0) return Status::BadWeight;
        for (int i = 0; i < d_; ++i)
            if (!std::isfinite(vector[i])) return Status::NonFiniteInput;

        if (!anchored_) {
            for (int i = 0; i < d_; ++i) anchor_[i] = vector[i];
            anchored_ = true;
        }

        if (cfg_.compensated) {
            if (d_ == 32) addKernel<32, true>(vector, weight);
            else addKernelDynamic<true>(vector, weight);
        } else {
            if (d_ == 32) addKernel<32, false>(vector, weight);
            else addKernelDynamic<false>(vector, weight);
        }
        ++count_;
        return Status::Ok;
    }

    // Merge a shard state.  Different anchors are reconciled exactly up to
    // floating-point rounding via the binomial moment shift.
    Status merge(const MomentStream& other) {
        if (other.d_ != d_) return Status::MergeDimensionMismatch;
        if (!other.anchored_ || other.count_ == 0) return Status::Ok;
        if (!anchored_ || count_ == 0) {
            anchored_ = true;
            anchor_ = other.anchor_;
            W_ = other.W_; Wc_ = other.Wc_;
            count_ = other.count_;
            s1_ = other.s1_; c1_ = other.c1_;
            s2_ = other.s2_; c2_ = other.c2_;
            s3_ = other.s3_; c3_ = other.c3_;
            s4_ = other.s4_; c4_ = other.c4_;
            return Status::Ok;
        }

        bool sameAnchor = true;
        for (int i = 0; i < d_; ++i)
            if (anchor_[i] != other.anchor_[i]) { sameAnchor = false; break; }

        if (sameAnchor) {
            detail::kahanStep(W_, Wc_, other.W_);
            for (std::size_t i = 0; i < s1_.size(); ++i)
                detail::kahanStep(s1_[i], c1_[i], other.s1_[i]);
            for (std::size_t i = 0; i < s2_.size(); ++i)
                detail::kahanStep(s2_[i], c2_[i], other.s2_[i]);
            for (std::size_t i = 0; i < s3_.size(); ++i)
                detail::kahanStep(s3_[i], c3_[i], other.s3_[i]);
            for (std::size_t i = 0; i < s4_.size(); ++i)
                detail::kahanStep(s4_[i], c4_[i], other.s4_[i]);
        } else {
            mergeWithAnchorShift(other);
            detail::kahanStep(W_, Wc_, other.W_);
        }
        count_ += other.count_;
        return Status::Ok;
    }

    Status compute(Metrics& out) const {
        out = Metrics{};
        out.dimension = d_;
        out.vector_count = static_cast<double>(count_);
        out.weight_sum = W_;

        if (count_ == 0 || W_ <= 0.0 || !std::isfinite(W_)) {
            out.status = Status::EmptyStream;
            return out.status;
        }
        for (double v : s1_) if (!std::isfinite(v)) return fail(out, Status::MomentOverflow);
        for (double v : s2_) if (!std::isfinite(v)) return fail(out, Status::MomentOverflow);
        for (double v : s3_) if (!std::isfinite(v)) return fail(out, Status::MomentOverflow);
        for (double v : s4_) if (!std::isfinite(v)) return fail(out, Status::MomentOverflow);

        const int d = d_;
        const int t2 = detail::pairCount(d);
        const int t3 = detail::tripleCount(d);

        std::vector<double> m1(d);
        for (int i = 0; i < d; ++i) m1[i] = s1_[i] / W_;
        std::vector<double> m2(t2);
        for (int p = 0; p < t2; ++p) m2[p] = s2_[p] / W_;
        std::vector<double> m3(t3);
        for (int t = 0; t < t3; ++t) m3[t] = s3_[t] / W_;
        std::vector<double> m4(t4_);
        for (std::size_t q = 0; q < t4_; ++q) m4[q] = s4_[q] / W_;

        // Central canonical moments about the weighted mean.
        std::vector<double> c2(t2);
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                int p = detail::canonicalPairId(d, i, j);
                c2[p] = m2[p] - m1[i] * m1[j];
            }
        }
        std::vector<double> c3(t3);
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                for (int k = j; k < d; ++k) {
                    int t = detail::canonicalTripleId(d, i, j, k);
                    double terms[7] = {
                        m3[t],
                        -m1[k] * m2[detail::canonicalPairId(d, i, j)],
                        -m1[j] * m2[detail::canonicalPairId(d, i, k)],
                        -m1[i] * m2[detail::canonicalPairId(d, j, k)],
                        2.0 * m1[i] * m1[j] * m1[k],
                        0.0, 0.0
                    };
                    c3[t] = detail::compensatedSum(terms, 5);
                }
            }
        }
        std::vector<double> c4(t4_);
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                for (int k = j; k < d; ++k) {
                    int t = detail::canonicalTripleId(d, i, j, k);
                    int pij = detail::canonicalPairId(d, i, j);
                    int pik = detail::canonicalPairId(d, i, k);
                    int pjk = detail::canonicalPairId(d, j, k);
                    for (int l = k; l < d; ++l) {
                        std::size_t q = off4_[t] + static_cast<std::size_t>(l - k);
                        int qikl = detail::canonicalTripleId(d, i, k, l);
                        int qijl = detail::canonicalTripleId(d, i, j, l);
                        int qjkl = detail::canonicalTripleId(d, j, k, l);
                        double terms[12] = {
                            m4[q],
                            -m1[i] * m3[qjkl],
                            -m1[j] * m3[qikl],
                            -m1[k] * m3[qijl],
                            -m1[l] * m3[t],
                            m1[i] * m1[j] * m2[detail::canonicalPairId(d, k, l)],
                            m1[i] * m1[k] * m2[detail::canonicalPairId(d, j, l)],
                            m1[i] * m1[l] * m2[pjk],
                            m1[j] * m1[k] * m2[detail::canonicalPairId(d, i, l)],
                            m1[j] * m1[l] * m2[pik],
                            m1[k] * m1[l] * m2[pij],
                            -3.0 * m1[i] * m1[j] * m1[k] * m1[l]
                        };
                        c4[q] = detail::compensatedSum(terms, 12);
                    }
                }
            }
        }

        // Dense symmetric covariance.
        std::vector<double> cov((size_t)d * d, 0.0);
        for (int i = 0; i < d; ++i)
            for (int j = i; j < d; ++j) {
                double v = c2[detail::canonicalPairId(d, i, j)];
                cov[(size_t)i * d + j] = v;
                cov[(size_t)j * d + i] = v;
            }

        std::vector<double> eig, vec;
        detail::jacobiEigen(cov, d, eig, vec);

        double emax = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < d; ++i) emax = std::max(emax, eig[i]);
        if (!std::isfinite(emax) || emax <= 0.0) {
            out.status = Status::SingularCovariance;
            return out.status;
        }
        double emin = std::numeric_limits<double>::infinity();
        const double zeroFloor = 1.0e-14 * emax;
        for (int i = 0; i < d; ++i) {
            double e = eig[i];
            if (!std::isfinite(e)) return fail(out, Status::MomentOverflow);
            if (e < 0.0) {
                if (-e > 1.0e-10 * emax) {
                    out.status = Status::SingularCovariance;
                    return out.status;
                }
                e = 0.0;
            }
            if (e <= zeroFloor) e = 0.0;
            eig[i] = e;
            emin = std::min(emin, e);
        }
        double cond = emin > 0.0 ? emax / emin : std::numeric_limits<double>::infinity();
        out.eigen_max = emax;
        out.eigen_min = emin;
        out.condition = std::isfinite(cond) ? cond : 1.0e18;
        if (!(cond <= cfg_.singular_condition_limit)) {
            out.status = Status::SingularCovariance;
            return out.status;
        }

        // Precision matrix A = C^{-1} and whitening L with z = L (x-mu).
        std::vector<double> prec((size_t)d * d, 0.0);
        std::vector<double> linvSqrt(d);
        for (int i = 0; i < d; ++i) linvSqrt[i] = 1.0 / std::sqrt(eig[i]);
        for (int a = 0; a < d; ++a) {
            for (int b = 0; b < d; ++b) {
                double sum = 0.0, comp = 0.0;
                for (int i = 0; i < d; ++i) {
                    double term = vec[(size_t)a * d + i] * linvSqrt[i] *
                                   vec[(size_t)b * d + i] * linvSqrt[i];
                    detail::kahanStep(sum, comp, term);
                }
                prec[(size_t)a * d + b] = sum;
            }
        }
        std::vector<double> L((size_t)d * d);
        for (int i = 0; i < d; ++i)
            for (int a = 0; a < d; ++a)
                L[(size_t)i * d + a] = vec[(size_t)a * d + i] * linvSqrt[i];

        // ---- Mardia skewness: ||whitened third tensor||_F^2 ----
        std::vector<int> canon3((size_t)d * d * d);
        for (int a = 0; a < d; ++a)
            for (int b = 0; b < d; ++b)
                for (int c = 0; c < d; ++c) {
                    int x[3] = {a, b, c};
                    std::sort(x, x + 3);
                    canon3[((size_t)a * d + b) * d + c] =
                        detail::canonicalTripleId(d, x[0], x[1], x[2]);
                }
        std::vector<double> t3dense((size_t)d * d * d);
        for (size_t idx = 0; idx < t3dense.size(); ++idx)
            t3dense[idx] = c3[canon3[idx]];

        std::vector<double> tmp((size_t)d * d * d);
        std::vector<double> kit((size_t)d * d * d);
        // Mode 1 along the fastest index c: T1[i,j,k] = sum_c L[k,c] C[i,j,c].
        for (int i = 0; i < d; ++i) {
            for (int j = 0; j < d; ++j) {
                for (int k = 0; k < d; ++k) {
                    tmp[((size_t)i * d + j) * d + k] = detail::dotKahan(
                        &L[(size_t)k * d], &t3dense[((size_t)i * d + j) * d], d);
                }
            }
        }
        // Mode 2 along j: T2[i,j,k] = sum_b L[j,b] T1[i,b,k].
        for (int i = 0; i < d; ++i) {
            for (int j = 0; j < d; ++j) {
                for (int k = 0; k < d; ++k) {
                    double sum = 0.0, comp = 0.0;
                    for (int b = 0; b < d; ++b)
                        detail::kahanStep(sum, comp,
                            L[(size_t)j * d + b] * tmp[((size_t)i * d + b) * d + k]);
                    kit[((size_t)i * d + j) * d + k] = sum;
                }
            }
        }
        // Mode 3 along i: K[i,j,k] = sum_a L[i,a] T2[a,j,k].  Reuse tmp as T2.
        for (int i = 0; i < d; ++i) {
            for (int j = 0; j < d; ++j) {
                for (int k = 0; k < d; ++k) {
                    double sum = 0.0, comp = 0.0;
                    for (int a = 0; a < d; ++a)
                        detail::kahanStep(sum, comp,
                            L[(size_t)i * d + a] * kit[((size_t)a * d + j) * d + k]);
                    tmp[((size_t)i * d + j) * d + k] = sum;
                }
            }
        }
        double skew = 0.0, skewComp = 0.0;
        for (double k : tmp) detail::kahanStep(skew, skewComp, k * k);
        if (skew < 0.0 && skew > -1.0e-18) skew = 0.0;
        out.skewness = skew;

        // ---- Mardia kurtosis: sum over ordered quadruples A_ab A_cd C4_abcd ----
        double kurt = 0.0, kurtComp = 0.0;
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                for (int k = j; k < d; ++k) {
                    int t = detail::canonicalTripleId(d, i, j, k);
                    for (int l = k; l < d; ++l) {
                        std::size_t q = off4_[t] + static_cast<std::size_t>(l - k);
                        int idx[4] = {i, j, k, l};
                        std::sort(idx, idx + 4);
                        double pairing = 0.0, pairComp = 0.0;
                        do {
                            double wgt = prec[(size_t)idx[0] * d + idx[1]] *
                                          prec[(size_t)idx[2] * d + idx[3]];
                            detail::kahanStep(pairing, pairComp, wgt);
                        } while (std::next_permutation(idx, idx + 4));
                        detail::kahanStep(kurt, kurtComp, c4[q] * pairing);
                    }
                }
            }
        }
        out.kurtosis = kurt;
        out.status = Status::Ok;
        return Status::Ok;
    }

    Metrics finalize() const {
        Metrics m;
        compute(m);
        return m;
    }

    std::vector<std::uint8_t> serialize() const {
        std::vector<std::uint8_t> buf;
        auto writeBytes = [&](const void* p, std::size_t n) {
            const auto* b = static_cast<const std::uint8_t*>(p);
            buf.insert(buf.end(), b, b + n);
        };
        auto writeU32 = [&](std::uint32_t v) { writeBytes(&v, sizeof(v)); };
        auto writeU64 = [&](std::uint64_t v) { writeBytes(&v, sizeof(v)); };
        auto writeF64 = [&](double v) { writeBytes(&v, sizeof(v)); };
        const std::uint32_t magic = 0x4753424Du; // 'GSBM' little-endian order
        const std::uint32_t version = 1u;
        writeU32(magic);
        writeU32(version);
        writeU32(static_cast<std::uint32_t>(d_));
        writeU32(cfg_.compensated ? 1u : 0u);
        writeF64(cfg_.singular_condition_limit);
        writeU32(anchored_ ? 1u : 0u);
        for (int i = 0; i < kMaxDimension; ++i) writeF64(anchor_[i]);
        writeF64(W_); writeF64(Wc_); writeU64(count_);
        auto writeVec = [&](const std::vector<double>& v) {
            writeU64(static_cast<std::uint64_t>(v.size()));
            writeBytes(v.data(), v.size() * sizeof(double));
        };
        writeVec(s1_); writeVec(c1_);
        writeVec(s2_); writeVec(c2_);
        writeVec(s3_); writeVec(c3_);
        writeVec(s4_); writeVec(c4_);
        writeU64(off4_.size());
        writeBytes(off4_.data(), off4_.size() * sizeof(std::size_t));
        return buf;
    }

    static Status deserialize(const std::uint8_t* data, std::size_t size,
                             MomentStream& out) {
        if (data == nullptr) return Status::BadPointer;
        std::size_t pos = 0;
        auto read = [&](void* dst, std::size_t n) -> bool {
            if (pos + n > size) return false;
            std::memcpy(dst, data + pos, n);
            pos += n;
            return true;
        };
        std::uint32_t magic = 0, version = 0, dim = 0, comp = 0;
        double guard = 0.0;
        std::uint32_t anchored = 0;
        if (!read(&magic, 4) || !read(&version, 4) || !read(&dim, 4) ||
            !read(&comp, 4)) return Status::DeserializationError;
        if (magic != 0x4753424Du) return Status::DeserializationError;
        if (version != 1u) return Status::UnsupportedVersion;
        if (dim < 1 || dim > static_cast<std::uint32_t>(kMaxDimension))
            return Status::InvalidDimension;
        if (!read(&guard, 8) || !read(&anchored, 4)) return Status::DeserializationError;
        Config cfg;
        cfg.dimension = static_cast<int>(dim);
        cfg.singular_condition_limit = guard;
        cfg.compensated = comp != 0;
        MomentStream restored(cfg);
        std::array<double, kMaxDimension> anchor{};
        for (int i = 0; i < kMaxDimension; ++i)
            if (!read(&anchor[i], 8)) return Status::DeserializationError;
        restored.anchor_ = anchor;
        restored.anchored_ = anchored != 0;
        if (!read(&restored.W_, 8) || !read(&restored.Wc_, 8))
            return Status::DeserializationError;
        std::uint64_t count = 0;
        if (!read(&count, 8)) return Status::DeserializationError;
        restored.count_ = count;
        auto readVec = [&](std::vector<double>& v, std::size_t expected) -> bool {
            std::uint64_t n = 0;
            if (!read(&n, 8)) return false;
            if (n != expected) return false;
            v.resize(static_cast<std::size_t>(n));
            return read(v.data(), static_cast<std::size_t>(n) * sizeof(double));
        };
        if (!readVec(restored.s1_, restored.s1_.size()) ||
            !readVec(restored.c1_, restored.c1_.size()) ||
            !readVec(restored.s2_, restored.s2_.size()) ||
            !readVec(restored.c2_, restored.c2_.size()) ||
            !readVec(restored.s3_, restored.s3_.size()) ||
            !readVec(restored.c3_, restored.c3_.size()) ||
            !readVec(restored.s4_, restored.s4_.size()) ||
            !readVec(restored.c4_, restored.c4_.size()))
            return Status::DeserializationError;
        std::uint64_t offCount = 0;
        if (!read(&offCount, 8) || offCount != restored.off4_.size())
            return Status::DeserializationError;
        if (!read(restored.off4_.data(), offCount * sizeof(std::size_t)))
            return Status::DeserializationError;
        if (pos != size) return Status::DeserializationError;
        out = std::move(restored);
        return Status::Ok;
    }

    static Status deserialize(const std::vector<std::uint8_t>& bytes,
                             MomentStream& out) {
        return deserialize(bytes.data(), bytes.size(), out);
    }

private:
    static Config makeConfig(int dimension) {
        Config cfg;
        cfg.dimension = dimension;
        return cfg;
    }

    static Status fail(Metrics& out, Status code) noexcept {
        out.skewness = 0.0;
        out.kurtosis = 0.0;
        out.condition = 0.0;
        out.eigen_min = 0.0;
        out.eigen_max = 0.0;
        out.status = code;
        return code;
    }

    template <bool Comp>
    static inline void accProd(double& sum, double& comp, double a, double b) noexcept {
        if constexpr (Comp) detail::kahanStep(sum, comp, a * b);
        else sum = std::fma(a, b, sum);
    }

    template <int D, bool Comp>
    void addKernel(const double* x, double w) noexcept {
        double y[D];
        for (int i = 0; i < D; ++i) y[i] = x[i] - anchor_[i];

        detail::kahanStep(W_, Wc_, w);
        for (int i = 0; i < D; ++i)
            accProd<Comp>(s1_[i], c1_[i], w, y[i]);

        int p = 0;
        for (int i = 0; i < D; ++i)
            for (int j = i; j < D; ++j) {
                accProd<Comp>(s2_[p], c2_[p], w * y[i], y[j]);
                ++p;
            }

        int t = 0;
        for (int i = 0; i < D; ++i)
            for (int j = i; j < D; ++j)
                for (int k = j; k < D; ++k) {
                    accProd<Comp>(s3_[t], c3_[t], w * y[i] * y[j], y[k]);
                    ++t;
                }

        std::size_t off = 0;
        for (int i = 0; i < D; ++i) {
            for (int j = i; j < D; ++j) {
                double wij = w * y[i] * y[j];
                for (int k = j; k < D; ++k) {
                    double p = wij * y[k];
                    double* s = s4_.data() + off;
                    double* cc = c4_.data() + off;
                    const double* yk = y + k;
                    const int len = D - k;
                    if constexpr (Comp) {
#if defined(__clang__)
#pragma clang loop vectorize(enable) vectorize_width(2)
#endif
                        for (int r = 0; r < len; ++r)
                            detail::kahanStep(s[r], cc[r], p * yk[r]);
                    } else {
#if defined(__clang__)
#pragma clang loop vectorize(enable) vectorize_width(2)
#endif
                        for (int r = 0; r < len; ++r)
                            s[r] = std::fma(p, yk[r], s[r]);
                    }
                    off += static_cast<std::size_t>(len);
                }
            }
        }
    }

    template <bool Comp>
    void addKernelDynamic(const double* x, double w) noexcept {
        const int d = d_;
        double y[kMaxDimension];
        for (int i = 0; i < d; ++i) y[i] = x[i] - anchor_[i];

        detail::kahanStep(W_, Wc_, w);
        for (int i = 0; i < d; ++i)
            accProd<Comp>(s1_[i], c1_[i], w, y[i]);

        int p = 0;
        for (int i = 0; i < d; ++i)
            for (int j = i; j < d; ++j) {
                accProd<Comp>(s2_[p], c2_[p], w * y[i], y[j]);
                ++p;
            }

        int t = 0;
        for (int i = 0; i < d; ++i)
            for (int j = i; j < d; ++j)
                for (int k = j; k < d; ++k) {
                    accProd<Comp>(s3_[t], c3_[t], w * y[i] * y[j], y[k]);
                    ++t;
                }

        std::size_t off = 0;
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                double wij = w * y[i] * y[j];
                for (int k = j; k < d; ++k) {
                    double p = wij * y[k];
                    double* s = s4_.data() + off;
                    double* cc = c4_.data() + off;
                    const double* yk = y + k;
                    const int len = d - k;
                    if constexpr (Comp) {
                        for (int r = 0; r < len; ++r)
                            detail::kahanStep(s[r], cc[r], p * yk[r]);
                    } else {
                        for (int r = 0; r < len; ++r)
                            s[r] = std::fma(p, yk[r], s[r]);
                    }
                    off += static_cast<std::size_t>(len);
                }
            }
        }
    }

    void mergeWithAnchorShift(const MomentStream& o) {
        const int d = d_;
        double h[kMaxDimension];
        for (int i = 0; i < d; ++i) h[i] = o.anchor_[i] - anchor_[i];

        std::vector<double> t1(d, 0.0);
        for (int i = 0; i < d; ++i) {
            double terms[2] = {o.s1_[i], o.W_ * h[i]};
            t1[i] = detail::compensatedSum(terms, 2);
        }
        for (int i = 0; i < d; ++i)
            detail::kahanStep(s1_[i], c1_[i], t1[i]);

        int p = 0;
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j, ++p) {
                int pid = detail::canonicalPairId(d, i, j);
                double terms[4] = {
                    o.s2_[pid],
                    h[i] * o.s1_[j],
                    h[j] * o.s1_[i],
                    o.W_ * h[i] * h[j]
                };
                double tv = detail::compensatedSum(terms, 4);
                detail::kahanStep(s2_[p], c2_[p], tv);
            }
        }

        int t = 0;
        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                for (int k = j; k < d; ++k, ++t) {
                    int tid = detail::canonicalTripleId(d, i, j, k);
                    double terms[8] = {
                        o.s3_[tid],
                        h[i] * o.s2_[detail::canonicalPairId(d, j, k)],
                        h[j] * o.s2_[detail::canonicalPairId(d, i, k)],
                        h[k] * o.s2_[detail::canonicalPairId(d, i, j)],
                        h[i] * h[j] * o.s1_[k],
                        h[i] * h[k] * o.s1_[j],
                        h[j] * h[k] * o.s1_[i],
                        o.W_ * h[i] * h[j] * h[k]
                    };
                    double tv = detail::compensatedSum(terms, 8);
                    detail::kahanStep(s3_[t], c3_[t], tv);
                }
            }
        }

        for (int i = 0; i < d; ++i) {
            for (int j = i; j < d; ++j) {
                for (int k = j; k < d; ++k) {
                    int tid = detail::canonicalTripleId(d, i, j, k);
                    for (int l = k; l < d; ++l) {
                        std::size_t q = off4_[tid] + static_cast<std::size_t>(l - k);
                        std::size_t oq = o.off4_[tid] + static_cast<std::size_t>(l - k);
                        double terms[16] = {
                            o.s4_[oq],
                            h[i] * o.s3_[detail::canonicalTripleId(d, j, k, l)],
                            h[j] * o.s3_[detail::canonicalTripleId(d, i, k, l)],
                            h[k] * o.s3_[detail::canonicalTripleId(d, i, j, l)],
                            h[l] * o.s3_[tid],
                            h[i] * h[j] * o.s2_[detail::canonicalPairId(d, k, l)],
                            h[i] * h[k] * o.s2_[detail::canonicalPairId(d, j, l)],
                            h[i] * h[l] * o.s2_[detail::canonicalPairId(d, j, k)],
                            h[j] * h[k] * o.s2_[detail::canonicalPairId(d, i, l)],
                            h[j] * h[l] * o.s2_[detail::canonicalPairId(d, i, k)],
                            h[k] * h[l] * o.s2_[detail::canonicalPairId(d, i, j)],
                            h[i] * h[j] * h[k] * o.s1_[l],
                            h[i] * h[j] * h[l] * o.s1_[k],
                            h[i] * h[k] * h[l] * o.s1_[j],
                            h[j] * h[k] * h[l] * o.s1_[i],
                            o.W_ * h[i] * h[j] * h[k] * h[l]
                        };
                        double tv = detail::compensatedSum(terms, 16);
                        detail::kahanStep(s4_[q], c4_[q], tv);
                    }
                }
            }
        }
    }

    Config cfg_;
    int d_ = kMaxDimension;
    bool anchored_ = false;
    std::array<double, kMaxDimension> anchor_{};
    double W_ = 0.0;
    double Wc_ = 0.0;
    std::uint64_t count_ = 0;
    std::vector<double> s1_, c1_;
    std::vector<double> s2_, c2_;
    std::vector<double> s3_, c3_;
    std::vector<double> s4_, c4_;
    std::vector<std::size_t> off4_;
    std::size_t t4_ = 0;
};

} // namespace gsb

#endif // GSB_MOMENTS_HPP_INCLUDED
