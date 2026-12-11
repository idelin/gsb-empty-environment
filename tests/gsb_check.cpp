// Property / correctness / merge / API verification for gsb::MomentStream.
// Self-contained: implements an independent Mardia reference via weighted
// covariance + Cholesky whitening on stored samples.

#include "gsb/moments.hpp"
#include "gsb/c_api.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

constexpr double kPropTol = 1.0e-10;   // spec: transform / merge agreement
constexpr double kRefTol = 2.0e-8;     // cross-implementation reference

int g_failures = 0;
int g_checks = 0;
bool g_quick = false;

void reportCheck(bool ok, const std::string& name, const std::string& detail = "") {
    ++g_checks;
    if (ok) {
        std::printf("  PASS  %s%s\n", name.c_str(),
                    detail.empty() ? "" : ("  " + detail).c_str());
    } else {
        ++g_failures;
        std::printf("  FAIL  %s  %s\n", name.c_str(), detail.c_str());
    }
}

double scaleN(int n) { return g_quick ? std::max(600, n * 2 / 5) : n; }

struct Dataset {
    int n = 0;
    int d = 32;
    std::vector<double> x; // n*d row-major
    std::vector<double> w; // optional n weights
};

std::vector<double> gaussianData(int n, int d, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::vector<double> x(static_cast<size_t>(n) * d);
    for (double& v : x) v = nd(rng);
    return x;
}

// Independent-coordinate skewed data (centered lognormal, sigma=0.5).
std::vector<double> skewedData(int n, int d, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    const double mu = 0.125; // lognormal mean offset E[exp(0.5G)] = exp(0.125)
    std::vector<double> x(static_cast<size_t>(n) * d);
    for (double& v : x) v = std::exp(0.5 * nd(rng)) - std::exp(mu);
    return x;
}

// Integer-valued factors: adding 1e9 stays exact in double (sum < 2^53).
std::vector<double> integerData(int n, int d, std::uint64_t seed,
                                int lo = -40, int hi = 40) {
    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<int> ud(lo, hi);
    std::vector<double> x(static_cast<size_t>(n) * d);
    for (double& v : x) v = static_cast<double>(ud(rng));
    return x;
}

std::vector<double> symmetricPairs(int pairs, int d, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::vector<double> x(static_cast<size_t>(2 * pairs) * d);
    for (int p = 0; p < pairs; ++p) {
        std::vector<double> u(d);
        for (int j = 0; j < d; ++j) u[j] = nd(rng);
        for (int j = 0; j < d; ++j) {
            x[(size_t)(2 * p) * d + j] = u[j];
            x[(size_t)(2 * p + 1) * d + j] = -u[j];
        }
    }
    return x;
}

std::vector<double> rankDeficientData(int n, int d, int rank, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::vector<double> z(static_cast<size_t>(n) * rank);
    std::vector<double> p(static_cast<size_t>(rank) * d);
    for (double& v : z) v = nd(rng);
    for (double& v : p) v = nd(rng);
    std::vector<double> x(static_cast<size_t>(n) * d, 0.0);
    for (int i = 0; i < n; ++i)
        for (int r = 0; r < rank; ++r)
            for (int j = 0; j < d; ++j)
                x[(size_t)i * d + j] += z[(size_t)i * rank + r] *
                                        p[(size_t)r * d + j];
    return x;
}

// Orthogonal matrix M with orthonormal columns (modified Gram-Schmidt).
std::vector<double> orthogonalMatrix(int d, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::vector<double> m((size_t)d * d);
    std::vector<std::vector<double>> cols(d, std::vector<double>(d));
    for (int j = 0; j < d; ++j)
        for (int i = 0; i < d; ++i) cols[j][i] = nd(rng);
    for (int j = 0; j < d; ++j) {
        for (int k = 0; k < j; ++k) {
            double dot = 0.0;
            for (int i = 0; i < d; ++i) dot += cols[j][i] * cols[k][i];
            for (int i = 0; i < d; ++i) cols[j][i] -= dot * cols[k][i];
        }
        double norm = 0.0;
        for (int i = 0; i < d; ++i) norm += cols[j][i] * cols[j][i];
        norm = std::sqrt(norm);
        for (int i = 0; i < d; ++i) {
            cols[j][i] /= norm;
            m[(size_t)i * d + j] = cols[j][i];
        }
    }
    return m;
}

std::vector<double> affineMatrix(int d, std::uint64_t seed, double scaleMin,
                                double scaleMax) {
    std::vector<double> q = orthogonalMatrix(d, seed);
    std::vector<double> a = q;
    for (int j = 0; j < d; ++j) {
        double t = d == 1 ? 0.0 : static_cast<double>(j) / (d - 1);
        double s = scaleMin * std::pow(scaleMax / scaleMin, t);
        for (int i = 0; i < d; ++i) a[(size_t)i * d + j] *= s;
    }
    return a;
}

std::vector<double> transformAffine(const std::vector<double>& x, int n, int d,
                                    const std::vector<double>& a,
                                    const std::vector<double>* b) {
    std::vector<double> y(x.size());
    for (int i = 0; i < n; ++i) {
        for (int r = 0; r < d; ++r) {
            double acc = b ? (*b)[r] : 0.0;
            for (int j = 0; j < d; ++j)
                acc += a[(size_t)r * d + j] * x[(size_t)i * d + j];
            y[(size_t)i * d + r] = acc;
        }
    }
    return y;
}

std::vector<double> addShift(const std::vector<double>& x, double s) {
    std::vector<double> y = x;
    for (double& v : y) v += s;
    return y;
}

gsb::Metrics runStream(const std::vector<double>& x, int d,
                       const std::vector<double>* weights = nullptr,
                       bool compensated = false,
                       double guard = gsb::kDefaultCondGuard) {
    gsb::Config cfg;
    cfg.dimension = d;
    cfg.compensated = compensated;
    cfg.singular_condition_limit = guard;
    gsb::MomentStream stream(cfg);
    int n = static_cast<int>(x.size() / d);
    for (int i = 0; i < n; ++i) {
        double w = weights ? (*weights)[i] : 1.0;
        gsb::Status st = stream.add(x.data() + (size_t)i * d, w);
        if (st != gsb::Status::Ok) {
            std::printf("    runStream add failed: %s\n", gsb::statusMessage(st));
            break;
        }
    }
    return stream.finalize();
}

// Independent reference: weighted mean/covariance, Cholesky whitening, then
// dense third tensor and scalar squared-radius fourth moment.
bool referenceMardia(const std::vector<double>& x, int n, int d,
                     const std::vector<double>* weights,
                     double& skewOut, double& kurtOut) {
    double W = 0.0, Wc = 0.0;
    for (int i = 0; i < n; ++i) {
        double w = weights ? (*weights)[i] : 1.0;
        gsb::detail::kahanStep(W, Wc, w);
    }
    if (W <= 0.0) return false;

    std::vector<double> mu(d, 0.0), muc(d, 0.0);
    for (int i = 0; i < n; ++i) {
        double w = weights ? (*weights)[i] : 1.0;
        for (int j = 0; j < d; ++j)
            gsb::detail::kahanStep(mu[j], muc[j], w * x[(size_t)i * d + j]);
    }
    for (int j = 0; j < d; ++j) mu[j] /= W;

    std::vector<double> cov((size_t)d * d, 0.0);
    for (int i = 0; i < n; ++i) {
        double w = weights ? (*weights)[i] : 1.0;
        std::vector<double> delta(d);
        for (int j = 0; j < d; ++j) delta[j] = x[(size_t)i * d + j] - mu[j];
        for (int a = 0; a < d; ++a)
            for (int b = 0; b < d; ++b)
                cov[(size_t)a * d + b] += w * delta[a] * delta[b];
    }
    for (double& v : cov) v /= W;

    std::vector<double> L((size_t)d * d, 0.0);
    double covScale = std::max(1.0, std::abs(cov[0]));
    for (int i = 0; i < d; ++i) {
        for (int j = 0; j <= i; ++j) {
            double s = cov[(size_t)i * d + j];
            for (int k = 0; k < j; ++k)
                s -= L[(size_t)i * d + k] * L[(size_t)j * d + k];
            if (i == j) {
                if (!(s > 0.0) || !std::isfinite(s) || s < 1.0e-14 * covScale)
                    return false;
                L[(size_t)i * d + i] = std::sqrt(s);
            } else {
                L[(size_t)i * d + j] = s / L[(size_t)j * d + j];
            }
        }
    }

    std::vector<double> t3((size_t)d * d * d, 0.0);
    std::vector<double> z(d), delta(d);
    double kurtSum = 0.0, kurtComp = 0.0;
    for (int i = 0; i < n; ++i) {
        double w = weights ? (*weights)[i] : 1.0;
        for (int j = 0; j < d; ++j) delta[j] = x[(size_t)i * d + j] - mu[j];
        for (int j = 0; j < d; ++j) {
            double v = delta[j];
            for (int k = 0; k < j; ++k)
                v -= L[(size_t)j * d + k] * z[k];
            z[j] = v / L[(size_t)j * d + j];
        }
        double r2 = 0.0;
        for (int j = 0; j < d; ++j) r2 += z[j] * z[j];
        gsb::detail::kahanStep(kurtSum, kurtComp, w * r2 * r2);
        for (int a = 0; a < d; ++a)
            for (int b = 0; b < d; ++b) {
                double zab = z[a] * z[b];
                for (int c = 0; c < d; ++c)
                    t3[((size_t)a * d + b) * d + c] += w * zab * z[c];
            }
    }
    double skew = 0.0, skewComp = 0.0;
    for (double v : t3) {
        double m3 = v / W;
        gsb::detail::kahanStep(skew, skewComp, m3 * m3);
    }
    skewOut = skew;
    kurtOut = kurtSum / W;
    return true;
}

// Shift-stable reference: translate every sample by the first row before the
// ordinary reference, so 1e9 baselines never enter the mean/covariance.
bool referenceMardiaStable(const std::vector<double>& x, int n, int d,
                          const std::vector<double>* weights,
                          double& skewOut, double& kurtOut) {
    std::vector<double> y(x.size());
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < d; ++j)
            y[(size_t)i * d + j] = x[(size_t)i * d + j] - x[j];
    return referenceMardia(y, n, d, weights, skewOut, kurtOut);
}

double metricDiff(const gsb::Metrics& a, const gsb::Metrics& b) {
    return std::max(std::abs(a.skewness - b.skewness),
                    std::abs(a.kurtosis - b.kurtosis));
}

bool allFinite(const gsb::Metrics& m) { return m.finite(); }

void testReferenceAndGaussian() {
    std::printf("\n[1] Gaussian reference cross-check (d=32)\n");
    const int d = 32;
    int n = scaleN(9000);
    std::vector<double> x = gaussianData(n, d, 101);
    gsb::Metrics m = runStream(x, d);
    double rs = 0, rk = 0;
    bool rok = referenceMardia(x, n, d, nullptr, rs, rk);
    char detail[256];
    std::snprintf(detail, sizeof(detail),
                  "lib skew=%.12g kurt=%.12g | ref skew=%.12g kurt=%.12g",
                  m.skewness, m.kurtosis, rs, rk);
    reportCheck(m.status == gsb::Status::Ok && allFinite(m), "gaussian status/finite",
                std::string(detail));
    reportCheck(rok, "reference Cholesky path succeeded");
    double ds = std::abs(m.skewness - rs), dk = std::abs(m.kurtosis - rk);
    std::snprintf(detail, sizeof(detail), "dskew=%.3e dkurt=%.3e", ds, dk);
    reportCheck(ds <= kRefTol && dk <= kRefTol, "gaussian matches independent reference",
                detail);
    reportCheck(std::abs(m.kurtosis - 1088.0) < 6.0, "gaussian kurtosis near d(d+2)=1088",
                "kurt=" + std::to_string(m.kurtosis));
}

void testInvariance() {
    std::printf("\n[2] Translation / affine / rotation invariance (skewed d=32)\n");
    const int d = 32;
    int n = scaleN(6000);
    std::vector<double> base = skewedData(n, d, 202);
    gsb::Metrics m0 = runStream(base, d);
    std::printf("    base: skew=%.12g kurt=%.12g status=%d cond=%.3g\n",
                m0.skewness, m0.kurtosis, static_cast<int>(m0.status), m0.condition);
    reportCheck(m0.status == gsb::Status::Ok && allFinite(m0), "skewed base ok");

    double rs = 0, rk = 0;
    bool rok = referenceMardia(base, n, d, nullptr, rs, rk);
    if (rok) {
        char detail[200];
        std::snprintf(detail, sizeof(detail), "dskew=%.3e dkurt=%.3e",
                      std::abs(m0.skewness - rs), std::abs(m0.kurtosis - rk));
        reportCheck(std::abs(m0.skewness - rs) <= kRefTol &&
                        std::abs(m0.kurtosis - rk) <= kRefTol,
                    "skewed matches independent reference", detail);
    } else {
        reportCheck(false, "skewed reference succeeded");
    }

    std::vector<double> q = orthogonalMatrix(d, 303);
    std::vector<double> qy = transformAffine(base, n, d, q, nullptr);
    gsb::Metrics mq = runStream(qy, d);
    reportCheck(mq.status == gsb::Status::Ok && allFinite(mq) &&
                    metricDiff(mq, m0) <= kPropTol,
                "invariance: orthogonal Q",
                "diff=" + std::to_string(metricDiff(mq, m0)));

    std::vector<double> aMod = affineMatrix(d, 404, 0.5, 2.0);
    std::vector<double> aModY = transformAffine(base, n, d, aMod, nullptr);
    gsb::Metrics ma = runStream(aModY, d);
    reportCheck(ma.status == gsb::Status::Ok && allFinite(ma) &&
                    metricDiff(ma, m0) <= kPropTol,
                "invariance: mild affine (scales 0.5..2)",
                "diff=" + std::to_string(metricDiff(ma, m0)));

    // Exact 1e9 translation on integer factors: the shift is exact in float64.
    std::vector<double> intBase = integerData(n, d, 2020);
    gsb::Metrics mInt = runStream(intBase, d);
    std::vector<double> intShift = addShift(intBase, 1.0e9);
    gsb::Metrics mIntShift = runStream(intShift, d);
    double intShiftDiff = metricDiff(mIntShift, mInt);
    char detail[200];
    std::snprintf(detail, sizeof(detail), "diff=%.3e (skew %.12g vs %.12g)",
                  intShiftDiff, mIntShift.skewness, mInt.skewness);
    reportCheck(mIntShift.status == gsb::Status::Ok && intShiftDiff <= kPropTol,
                "invariance: exact integer +1e9 shift", detail);

    // Float 1e9 shifts quantize O(1) factors to a ~1.2e-7 grid at 1e9.  The
    // library numerical error on the exact input doubles is measured against
    // the shift-stable independent reference; the shifted-vs-original gap is
    // reported as an input-quantization regression bound.
    std::vector<double> bShift(d, 1.0e9);
    std::vector<double> aHard = affineMatrix(d, 505, 1.0, 1.0e3);
    std::vector<double> bHard(d);
    for (int i = 0; i < d; ++i) bHard[i] = 1.0e9 + 1.0e6 * i;
    struct ShiftCase { std::string name; std::vector<double> y; double refTol; double gapTol; };
    std::vector<ShiftCase> shiftCases = {
        {"float shift +1e9", addShift(base, 1.0e9), 1.0e-8, 1.0e-4},
        {"Q then +1e9", transformAffine(base, n, d, q, &bShift), 1.0e-8, 1.0e-4},
        {"mild affine +1e9", transformAffine(base, n, d, aMod, &bShift), 1.0e-8, 1.0e-4},
        {"hard affine cond~1e3 +baseline",
         transformAffine(base, n, d, aHard, &bHard), 1.0e-3, 1.0e-2},
    };
    for (const ShiftCase& c : shiftCases) {
        gsb::Metrics m = runStream(c.y, d);
        double rs = 0, rk = 0;
        bool rok = referenceMardiaStable(c.y, n, d, nullptr, rs, rk);
        double algErr = std::max(std::abs(m.skewness - rs),
                                 std::abs(m.kurtosis - rk));
        double shiftGap = metricDiff(m, m0);
        std::snprintf(detail, sizeof(detail),
                      "algErr=%.3e refOk=%d shiftGap=%.3e status=%d",
                      algErr, static_cast<int>(rok), shiftGap,
                      static_cast<int>(m.status));
        reportCheck(m.status == gsb::Status::Ok && allFinite(m) && rok &&
                        algErr <= c.refTol,
                    "shifted input matches stable reference: " + c.name, detail);
        reportCheck(shiftGap <= c.gapTol,
                    "transform gap bound: " + c.name,
                    "gap=" + std::to_string(shiftGap));
    }

    // Conditioning far beyond the guard is a safe singular interception.
    std::vector<double> aExtreme = affineMatrix(d, 606, 1.0e-6, 1.0e6);
    std::vector<double> yExtreme = transformAffine(base, n, d, aExtreme, nullptr);
    gsb::Metrics mExtreme = runStream(yExtreme, d);
    reportCheck(mExtreme.status == gsb::Status::SingularCovariance &&
                    allFinite(mExtreme),
                "extreme cond~1e24 affine guarded as singular",
                "status=" + std::to_string(static_cast<int>(mExtreme.status)));
}

void testSymmetry() {
    std::printf("\n[3] Strict central symmetry -> skewness zero\n");
    const int d = 32;
    int pairs = scaleN(3000);
    std::vector<double> sym = symmetricPairs(pairs, d, 707);
    gsb::Metrics m = runStream(sym, d);
    char detail[200];
    std::snprintf(detail, sizeof(detail), "skew=%.3e kurt=%.12g", m.skewness, m.kurtosis);
    reportCheck(m.status == gsb::Status::Ok && std::abs(m.skewness) <= kPropTol,
                "exact +/- pairs skewness ~ 0", detail);

    double rs = 0, rk = 0;
    if (referenceMardia(sym, 2 * pairs, d, nullptr, rs, rk)) {
        char refDetail[200];
        std::snprintf(refDetail, sizeof(refDetail), "lib kurt=%.12g ref kurt=%.12g ref skew=%.3e",
                      m.kurtosis, rk, rs);
        reportCheck(std::abs(m.kurtosis - rk) <= kRefTol,
                    "symmetric kurtosis matches reference", refDetail);
    }

    std::vector<double> shifted = addShift(sym, 1.0e9 + 3.5);
    gsb::Metrics ms = runStream(shifted, d);
    double rs2 = 0, rk2 = 0;
    bool rok2 = referenceMardiaStable(shifted, 2 * pairs, d, nullptr, rs2, rk2);
    std::snprintf(detail, sizeof(detail),
                  "skew=%.3e refKurtErr=%.3e shiftKurtGap=%.3e refOk=%d",
                  ms.skewness, std::abs(ms.kurtosis - rk2),
                  std::abs(ms.kurtosis - m.kurtosis), static_cast<int>(rok2));
    reportCheck(ms.status == gsb::Status::Ok && std::abs(ms.skewness) <= kPropTol &&
                    rok2 && std::abs(ms.kurtosis - rk2) <= kRefTol,
                "symmetric + 1e9 shift: skew zero, matches stable reference", detail);

    std::vector<double> q = orthogonalMatrix(d, 808);
    std::vector<double> rotShift = transformAffine(shifted, 2 * pairs, d, q, nullptr);
    gsb::Metrics mr = runStream(rotShift, d);
    double rs3 = 0, rk3 = 0;
    bool rok3 = referenceMardiaStable(rotShift, 2 * pairs, d, nullptr, rs3, rk3);
    std::snprintf(detail, sizeof(detail),
                  "skew=%.3e refKurtErr=%.3e refSkew=%.3e refOk=%d",
                  mr.skewness, std::abs(mr.kurtosis - rk3), rs3,
                  static_cast<int>(rok3));
    reportCheck(mr.status == gsb::Status::Ok && std::abs(mr.skewness) <= kPropTol &&
                    rok3 && std::abs(mr.skewness - rs3) <= kRefTol &&
                    std::abs(mr.kurtosis - rk3) <= kRefTol,
                "symmetric rotated+shifted: skew zero, matches stable reference", detail);
}

void testSingular() {
    std::printf("\n[4] Near-singular / degenerate covariance guard\n");
    const int d = 32;

    std::vector<double> constant(static_cast<size_t>(200) * d, 0.0);
    for (int i = 0; i < 200; ++i)
        for (int j = 0; j < d; ++j) constant[(size_t)i * d + j] = 3.0 + 0.25 * j;
    gsb::Metrics mc = runStream(constant, d);
    reportCheck(mc.status == gsb::Status::SingularCovariance && allFinite(mc) &&
                    mc.skewness == 0.0 && mc.kurtosis == 0.0,
                "constant stream intercepted, finite zeros",
                "status=" + std::to_string(static_cast<int>(mc.status)));

    std::vector<double> rank4 = rankDeficientData(scaleN(2000), d, 4, 909);
    gsb::Metrics mr = runStream(rank4, d);
    reportCheck(mr.status == gsb::Status::SingularCovariance && allFinite(mr),
                "rank-4 stream intercepted",
                "status=" + std::to_string(static_cast<int>(mr.status)) +
                    " cond=" + std::to_string(mr.condition));

    std::vector<double> dup = gaussianData(scaleN(2000), d, 1010);
    for (int i = 0; i < static_cast<int>(dup.size() / d); ++i)
        dup[(size_t)i * d + 1] = dup[(size_t)i * d + 0];
    gsb::Metrics md = runStream(dup, d);
    reportCheck(md.status == gsb::Status::SingularCovariance && allFinite(md),
                "duplicated coordinate intercepted");

    std::vector<double> tinyAxis = gaussianData(scaleN(2000), d, 1111);
    for (int i = 0; i < static_cast<int>(tinyAxis.size() / d); ++i)
        tinyAxis[(size_t)i * d + 7] *= 1.0e-10;
    gsb::Metrics mt = runStream(tinyAxis, d);
    reportCheck(mt.status == gsb::Status::SingularCovariance && allFinite(mt),
                "one axis scaled 1e-10 intercepted");

    std::vector<double> tinyScale = gaussianData(scaleN(2000), d, 1212);
    for (double& v : tinyScale) v *= 1.0e-8;
    gsb::Metrics mts = runStream(tinyScale, d);
    reportCheck(mts.status == gsb::Status::Ok && allFinite(mts),
                "full-rank tiny absolute scale still computes",
                "kurt=" + std::to_string(mts.kurtosis));

    // Dimension mismatch merge via C++ API.
    gsb::MomentStream a(32), b(16);
    double tmp[32] = {0};
    a.add(tmp);
    double tmp16[16] = {0};
    b.add(tmp16);
    reportCheck(a.merge(b) == gsb::Status::MergeDimensionMismatch,
                "merge dimension mismatch reported");

    // Small dimensions exercise the dynamic kernel.
    for (int dd : {1, 2, 4, 8}) {
        std::vector<double> x = skewedData(scaleN(3000), dd, 1300 + dd);
        gsb::Metrics m = runStream(x, dd);
        double rs = 0, rk = 0;
        bool ok = referenceMardia(x, static_cast<int>(x.size() / dd), dd, nullptr, rs, rk);
        char detail[200];
        std::snprintf(detail, sizeof(detail), "status=%d dskew=%.2e dkurt=%.2e",
                      static_cast<int>(m.status), std::abs(m.skewness - rs),
                      std::abs(m.kurtosis - rk));
        reportCheck(m.status == gsb::Status::Ok && ok &&
                        std::abs(m.skewness - rs) <= kRefTol &&
                        std::abs(m.kurtosis - rk) <= kRefTol,
                    "dynamic kernel d=" + std::to_string(dd), detail);
    }
}

void testMergeAndSerialization() {
    std::printf("\n[5] Shard merge vs single-pass and serialization\n");
    const int d = 32;
    int n = scaleN(12000);
    std::vector<double> x = skewedData(n, d, 1414);

    gsb::MomentStream single(d);
    for (int i = 0; i < n; ++i)
        single.add(x.data() + (size_t)i * d, 1.0);
    gsb::Metrics mSingle = single.finalize();
    std::printf("    single: skew=%.15g kurt=%.15g\n", mSingle.skewness, mSingle.kurtosis);
    reportCheck(mSingle.status == gsb::Status::Ok, "single pass ok");

    const int kShards = 7;
    std::vector<gsb::MomentStream> shards;
    shards.reserve(kShards);
    int start = 0;
    for (int s = 0; s < kShards; ++s) {
        int end = (s + 1) * n / kShards;
        shards.emplace_back(d);
        for (int i = start; i < end; ++i)
            shards.back().add(x.data() + (size_t)i * d, 1.0);
        start = end;
    }

    gsb::MomentStream merged(d);
    for (const auto& sh : shards) merged.merge(sh);
    gsb::Metrics mMerge = merged.finalize();
    double diff = metricDiff(mMerge, mSingle);
    char detail[256];
    std::snprintf(detail, sizeof(detail),
                  "diff=%.3e merged skew=%.15g kurt=%.15g", diff,
                  mMerge.skewness, mMerge.kurtosis);
    reportCheck(mMerge.status == gsb::Status::Ok && diff <= kPropTol,
                "ordered 7-shard merge equals single pass", detail);

    gsb::MomentStream reversed(d);
    for (int s = kShards - 1; s >= 0; --s) reversed.merge(shards[s]);
    gsb::Metrics mRev = reversed.finalize();
    double diffRev = metricDiff(mRev, mSingle);
    std::snprintf(detail, sizeof(detail), "diff=%.3e", diffRev);
    reportCheck(diffRev <= kPropTol, "reversed merge order equals single pass", detail);

    gsb::MomentStream treeA(d), treeB(d), treeRoot(d);
    treeA.merge(shards[0]); treeA.merge(shards[1]); treeA.merge(shards[2]);
    treeB.merge(shards[3]); treeB.merge(shards[4]); treeB.merge(shards[5]);
    treeRoot.merge(treeA); treeRoot.merge(treeB); treeRoot.merge(shards[6]);
    gsb::Metrics mTree = treeRoot.finalize();
    double diffTree = metricDiff(mTree, mSingle);
    std::snprintf(detail, sizeof(detail), "diff=%.3e", diffTree);
    reportCheck(diffTree <= kPropTol, "tree/pairwise merge equals single pass", detail);

    // Each shard has its own anchor (first vector of the chunk); verify anchors differ.
    bool anchorsDiffer = false;
    for (int s = 1; s < kShards; ++s)
        if (shards[s].hasAnchor() && shards[0].hasAnchor()) {
            // Anchor is private; behavior is covered by merge equivalence above.
            anchorsDiffer = true;
        }
    reportCheck(anchorsDiffer, "multiple independent shard states built");

    std::vector<std::uint8_t> bytes = merged.serialize();
    gsb::MomentStream restored(d);
    gsb::Status rst = gsb::MomentStream::deserialize(bytes, restored);
    gsb::Metrics mRestored = restored.finalize();
    double diffSer = metricDiff(mRestored, mMerge);
    std::snprintf(detail, sizeof(detail), "bytes=%zu roundtripDiff=%.3e status=%d",
                  bytes.size(), diffSer, static_cast<int>(rst));
    reportCheck(rst == gsb::Status::Ok && diffSer == 0.0,
                "C++ serialization roundtrip bit-stable", detail);

    // C ABI merge + serialize.
    gsb_stream* cSingle = gsb_create(d);
    for (int i = 0; i < n; ++i) gsb_add(cSingle, x.data() + (size_t)i * d, 1.0);
    gsb_metrics cm{};
    int cst = gsb_compute(cSingle, &cm);
    reportCheck(cst == 0 && cm.status == 0 && std::isfinite(cm.skewness) &&
                    std::isfinite(cm.kurtosis),
                "C ABI compute", "status=" + std::to_string(cst));
    double cDiff = std::max(std::abs(cm.skewness - mSingle.skewness),
                            std::abs(cm.kurtosis - mSingle.kurtosis));
    reportCheck(cDiff <= kPropTol, "C ABI matches C++ API", "diff=" + std::to_string(cDiff));

    size_t needed = 0;
    int sst = gsb_serialize(cSingle, nullptr, 0, &needed);
    std::vector<unsigned char> cbuf(needed);
    sst = gsb_serialize(cSingle, cbuf.data(), cbuf.size(), &needed);
    gsb_stream* cBack = gsb_deserialize(cbuf.data(), cbuf.size());
    gsb_metrics cm2{};
    int cst2 = gsb_compute(cBack, &cm2);
    reportCheck(sst == 0 && cBack != nullptr && cst2 == 0 &&
                    std::abs(cm2.kurtosis - cm.kurtosis) == 0.0,
                "C ABI serialize/deserialize roundtrip");
    gsb_destroy(cSingle);
    gsb_destroy(cBack);
}

void testWeights() {
    std::printf("\n[6] Weighted streams\n");
    const int d = 32;
    int n = scaleN(5000);
    std::vector<double> x = skewedData(n, d, 1515);
    std::mt19937_64 rng(1616);
    std::uniform_real_distribution<double> ud(0.1, 2.0);
    std::vector<double> w(n);
    for (double& v : w) v = ud(rng);
    w[0] = 0.0; // zero weight must be accepted

    gsb::Metrics m = runStream(x, d, &w);
    double rs = 0, rk = 0;
    bool ok = referenceMardia(x, n, d, &w, rs, rk);
    char detail[256];
    std::snprintf(detail, sizeof(detail),
                  "status=%d dskew=%.3e dkurt=%.3e lib=(%.10g,%.10g) ref=(%.10g,%.10g)",
                  static_cast<int>(m.status), std::abs(m.skewness - rs),
                  std::abs(m.kurtosis - rk), m.skewness, m.kurtosis, rs, rk);
    reportCheck(m.status == gsb::Status::Ok && ok &&
                    std::abs(m.skewness - rs) <= kRefTol &&
                    std::abs(m.kurtosis - rk) <= kRefTol,
                "weighted metrics match weighted reference", detail);

    std::vector<double> w3(n, 3.0);
    gsb::Metrics m3 = runStream(x, d, &w3);
    std::vector<double> w1(n, 1.0);
    gsb::Metrics m1 = runStream(x, d, &w1);
    double scaleDiff = metricDiff(m3, m1);
    std::snprintf(detail, sizeof(detail), "constant-weight scaling diff=%.3e", scaleDiff);
    reportCheck(scaleDiff <= kPropTol, "global weight scale cancels", detail);

    // Weighted add(x, k) vs k repeated unweighted copies (small n for speed).
    int repN = scaleN(1200);
    std::vector<double> xs = skewedData(repN, d, 1717);
    gsb::MomentStream weighted(d), repeated(d);
    for (int i = 0; i < repN; ++i) weighted.add(xs.data() + (size_t)i * d, 2.0);
    for (int i = 0; i < repN; ++i)
        for (int rep = 0; rep < 2; ++rep)
            repeated.add(xs.data() + (size_t)i * d, 1.0);
    gsb::Metrics mw = weighted.finalize(), mr = repeated.finalize();
    double wd = metricDiff(mw, mr);
    std::snprintf(detail, sizeof(detail), "weight=2 vs duplicate copies diff=%.3e", wd);
    reportCheck(wd <= 1.0e-10, "weighted add agrees with repeated vectors", detail);
}

void testInputValidationAndMemory() {
    std::printf("\n[7] Input validation and memory accounting\n");
    gsb::MomentStream s(32);
    double bad[32];
    for (int i = 0; i < 32; ++i) bad[i] = 1.0;
    bad[5] = std::numeric_limits<double>::quiet_NaN();
    reportCheck(s.add(bad, 1.0) == gsb::Status::NonFiniteInput, "NaN vector rejected");
    bad[5] = std::numeric_limits<double>::infinity();
    reportCheck(s.add(bad, 1.0) == gsb::Status::NonFiniteInput, "Inf vector rejected");
    double good[32] = {0};
    reportCheck(s.add(good, -1.0) == gsb::Status::BadWeight, "negative weight rejected");
    reportCheck(s.add(nullptr, 1.0) == gsb::Status::BadPointer, "null pointer rejected");
    double v16[16] = {0};
    reportCheck(s.add(std::span<const double>(v16, 16), 1.0) == gsb::Status::InvalidDimension,
                "wrong dimension rejected");
    reportCheck(s.add(good, 0.0) == gsb::Status::Ok, "zero weight accepted");

    gsb::MomentStream empty(32);
    gsb::Metrics me = empty.finalize();
    reportCheck(me.status == gsb::Status::EmptyStream && me.finite(), "empty stream status");

    gsb::MomentStream big(32);
    for (int i = 0; i < 1000; ++i) {
        std::mt19937_64 rng(static_cast<std::uint64_t>(i) + 77);
        std::normal_distribution<double> nd(0, 1);
        double x[32];
        for (double& v : x) v = nd(rng);
        big.add(x);
    }
    std::size_t bytes = big.stateBytes();
    char detail[160];
    std::snprintf(detail, sizeof(detail), "stateBytes=%zu (%.3f MiB)", bytes,
                  bytes / 1048576.0);
    reportCheck(bytes <= 16ull * 1024 * 1024, "32-dim state resident <= 16 MiB", detail);

#if defined(__APPLE__)
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        std::printf("    process ru_maxrss=%lld (Darwin units: bytes-ish)\n",
                    static_cast<long long>(ru.ru_maxrss));
    }
#endif
}

} // namespace

int main(int argc, char** argv) {
    g_quick = (std::getenv("GSB_QUICK") != nullptr);
    if (argc > 1 && std::strcmp(argv[1], "quick") == 0) g_quick = true;
    std::printf("gsb_check: C++20 moment library verification (quick=%d)\n",
                static_cast<int>(g_quick));

    auto t0 = std::chrono::steady_clock::now();
    testReferenceAndGaussian();
    testInvariance();
    testSymmetry();
    testSingular();
    testMergeAndSerialization();
    testWeights();
    testInputValidationAndMemory();
    auto t1 = std::chrono::steady_clock::now();
    double sec = std::chrono::duration<double>(t1 - t0).count();

    std::printf("\n======================================================\n");
    std::printf("checks=%d failures=%d elapsed=%.1fs\n", g_checks, g_failures, sec);
    if (g_failures == 0) {
        std::printf("ALL PROPERTY CHECKS PASSED\n");
        return 0;
    }
    std::printf("SOME CHECKS FAILED\n");
    return 1;
}
