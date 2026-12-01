#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace tspec {

constexpr double kLogZero = -std::numeric_limits<double>::infinity();

// Convert a probability to its natural logarithm, mapping p == 0 to -inf.
inline double safeLog(double p) {
    if (p < 0.0) {
        throw std::domain_error("tspec: negative probability in safeLog");
    }
    if (p == 0.0) {
        return kLogZero;
    }
    return std::log(p);
}

// Numerically stable log(sum(exp(logValues))).
// An empty vector evaluates to log(0) = -infinity.
inline double logSumExp(const std::vector<double>& logValues) {
    if (logValues.empty()) {
        return kLogZero;
    }
    double maxLog = kLogZero;
    for (double value : logValues) {
        if (std::isnan(value)) {
            throw std::domain_error("tspec: NaN log-probability in logSumExp");
        }
        if (value > maxLog) {
            maxLog = value;
        }
    }
    if (maxLog == kLogZero) {
        return kLogZero;  // all entries are log(0)
    }
    double sum = 0.0;
    for (double value : logValues) {
        if (value == kLogZero) {
            continue;
        }
        sum += std::exp(value - maxLog);
    }
    return maxLog + std::log(sum);
}

// Validate and normalize a raw probability vector in high precision.
// A tolerance covers harmless floating-point drift from upstream softmax.
inline std::vector<double> normalizeProbs(const std::vector<double>& probs,
                                          double tolerance = 1e-9) {
    if (probs.empty()) {
        throw std::invalid_argument("tspec: empty probability distribution");
    }
    double sum = 0.0;
    for (double p : probs) {
        if (std::isnan(p) || std::isinf(p) || p < 0.0) {
            throw std::domain_error(
                "tspec: invalid probability in normalizeProbs");
        }
        sum += p;
    }
    if (sum <= 0.0 || std::abs(sum - 1.0) > tolerance) {
        throw std::invalid_argument(
            "tspec: probability distribution does not sum to 1, got sum=" +
            std::to_string(sum));
    }
    std::vector<double> normalized;
    normalized.reserve(probs.size());
    for (double p : probs) {
        normalized.push_back(p / sum);
    }
    return normalized;
}

// Convert a probability distribution to log-space.
inline std::vector<double> probsToLog(const std::vector<double>& probs) {
    std::vector<double> logProbs;
    logProbs.reserve(probs.size());
    for (double p : probs) {
        logProbs.push_back(safeLog(p));
    }
    return logProbs;
}

// Convert log-probabilities to normalized probabilities, robust against
// underflow when every entry is extremely small.
inline std::vector<double> logProbsToProbs(
    const std::vector<double>& logProbs) {
    const double maxLog = logSumExp(logProbs);
    if (maxLog == kLogZero) {
        throw std::invalid_argument(
            "tspec: cannot convert all-zero log distribution to probs");
    }
    std::vector<double> probs;
    probs.reserve(logProbs.size());
    double sum = 0.0;
    for (double logP : logProbs) {
        const double p = std::exp(logP - maxLog);
        probs.push_back(p);
        sum += p;
    }
    for (double& p : probs) {
        p /= sum;
    }
 return probs;
}

// Draw one index from a categorical distribution given log-probabilities.
// The vector need not be normalized; only relative weights matter.
// Requires any RNG exposing uniform01().
template <typename Rng>
std::size_t sampleCategoricalLog(const std::vector<double>& logWeights,
                                 Rng& rng) {
    if (logWeights.empty()) {
        throw std::invalid_argument(
            "tspec: sampleCategoricalLog on empty distribution");
    }
    const double logTotal = logSumExp(logWeights);
    if (logTotal == kLogZero) {
        throw std::invalid_argument(
            "tspec: sampleCategoricalLog on all-zero distribution");
    }
    const double target = rng.uniform01();
    double cumulative = 0.0;
    for (std::size_t i = 0; i < logWeights.size(); ++i) {
        if (logWeights[i] == kLogZero) {
            continue;
        }
        cumulative += std::exp(logWeights[i] - logTotal);
        if (target < cumulative) {
            return i;
        }
    }
    // Defensive fallback for rounding at the tail of the CDF.
    for (std::size_t i = logWeights.size(); i-- > 0;) {
        if (logWeights[i] != kLogZero) {
            return i;
        }
    }
    return 0;  // unreachable
}

// Draw one index from a categorical probability distribution.
template <typename Rng>
std::size_t sampleCategorical(const std::vector<double>& probs, Rng& rng) {
    const double target = rng.uniform01();
    double cumulative = 0.0;
    for (std::size_t i = 0; i < probs.size(); ++i) {
        cumulative += probs[i];
        if (target < cumulative) {
            return i;
        }
    }
    for (std::size_t i = probs.size(); i-- > 0;) {
        if (probs[i] > 0.0) {
            return i;
        }
    }
    throw std::invalid_argument("tspec: sampleCategorical on empty support");
}

// Residual distribution in log-space:
//   r(x) = max(0, p(x) - q(x)) / Z,  Z = sum_x max(0, p(x) - q(x)).
// Returned vector is normalized in log-space relative to its own log-sum-exp.
// All-zero residuals (p is covered by q everywhere) return log zeros so the
// caller can detect the degenerate case and fall back to sampling p.
inline std::vector<double> residualLogDist(
    const std::vector<double>& logP,
    const std::vector<double>& logQ) {
    if (logP.size() != logQ.size()) {
        throw std::invalid_argument(
            "tspec: residualLogDist size mismatch between p and q");
    }
    std::vector<double> logResidual(logP.size(), kLogZero);
    for (std::size_t i = 0; i < logP.size(); ++i) {
        if (std::isnan(logP[i]) || std::isnan(logQ[i])) {
            throw std::domain_error("tspec: NaN log-probability in residual");
        }
        if (logP[i] == kLogZero) {
            continue;  // p = 0  =>  residual = 0
        }
        if (logQ[i] == kLogZero) {
            logResidual[i] = logP[i];  // q = 0  =>  residual = p
            continue;
        }
        // log(max(0, p - q)) computed without subtracting tiny probabilities.
        if (logP[i] <= logQ[i]) {
            logResidual[i] = kLogZero;
        } else {
            logResidual[i] =
                logP[i] + std::log1p(-std::exp(logQ[i] - logP[i]));
        }
    }
    const double logNormalizer = logSumExp(logResidual);
    if (logNormalizer == kLogZero) {
        return logResidual;  // all zeros; caller handles the fallback
    }
    for (double& value : logResidual) {
        if (value != kLogZero) {
            value -= logNormalizer;
        }
    }
    return logResidual;
}

// Speculative-sampling acceptance test in log-space:
// accept with probability min(1, p(x)/q(x)).
// Edge cases:
//   q(x) = 0, p(x) > 0  -> always reject (acceptance probability 0)
//   q(x) > 0, p(x) = 0  -> always reject (acceptance probability 0)
//   p(x) = q(x) = 0     -> always reject (token has no target support)
//   p(x) >= q(x)        -> always accept (acceptance probability 1)
template <typename Rng>
bool acceptTestLog(double logPx, double logQx, Rng& rng) {
    if (std::isnan(logPx) || std::isnan(logQx)) {
        throw std::domain_error("tspec: NaN log-probability in acceptTest");
    }
    if (logPx == kLogZero || logQx == kLogZero) {
        return false;
    }
    if (logPx >= logQx) {
        return true;
    }
    // uniformPositive() never returns 0, so logAccept == 0 would accept.
    const double logAccept = logPx - logQx;  // < 0
    return std::log(rng.uniformPositive()) < logAccept;
}

}  // namespace tspec
