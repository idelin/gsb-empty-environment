#include <cmath>
#include <numeric>
#include <vector>

#include "tspec/tspec.hpp"
#include "test_framework.hpp"

using tspec::SplitMix64Rng;
using tspec::Node;

TEST_CASE("splitmix64 reproducible and roughly uniform") {
    SplitMix64Rng a(0x123456789abcdef0ULL);
    SplitMix64Rng b(0x123456789abcdef0ULL);
    std::uint64_t buckets[8] = {};
    for (int i = 0; i < 80000; ++i) {
        const double x = a.uniform01();
        CHECK(x >= 0.0 && x < 1.0);
        CHECK(x == b.uniform01());
        ++buckets[static_cast<std::size_t>(x * 8.0)];
    }
    for (std::uint64_t count : buckets) {
        CHECK(count > 8000);  // expected ~10000 per bucket
    }
}

TEST_CASE("uniformPositive never returns zero") {
    SplitMix64Rng rng(42ULL);
    for (int i = 0; i < 100000; ++i) {
        CHECK(rng.uniformPositive() > 0.0);
        CHECK(rng.uniformPositive() <= 1.0);
    }
}

TEST_CASE("logSumExp matches direct computation") {
    std::vector<double> logs = {-25.0, -30.0, -100.0, -0.5};
    double direct = 0.0;
    for (double v : logs) {
        direct += std::exp(v);
    }
    CHECK_CLOSE(tspec::logSumExp(logs), std::log(direct), 1e-12);

    std::vector<double> tiny = {-700.0, -701.0, -702.0};
    const double lse = tspec::logSumExp(tiny);
    CHECK(std::isfinite(lse));
    CHECK_CLOSE(lse, -699.5923943, 1e-6);

    std::vector<double> allZero = {tspec::kLogZero, tspec::kLogZero};
    CHECK(tspec::logSumExp(allZero) == tspec::kLogZero);
}

TEST_CASE("normalizeProbs validation") {
    std::vector<double> ok = {0.25, 0.25, 0.5};
    const auto normalized = tspec::normalizeProbs(ok);
    CHECK_CLOSE(std::accumulate(normalized.begin(), normalized.end(), 0.0),
                1.0, 1e-15);

    std::vector<double> drift = {0.5, 0.5, 0.25};
    CHECK_THROWS(tspec::normalizeProbs(drift), std::invalid_argument);

    std::vector<double> bad = {0.5, -0.1, 0.6};
    CHECK_THROWS(tspec::normalizeProbs(bad), std::domain_error);
}

TEST_CASE("logProbs round trip through tiny values") {
    std::vector<double> logs = {-700.0, -705.0, -710.0};
    const auto probs = tspec::logProbsToProbs(logs);
    CHECK_CLOSE(std::accumulate(probs.begin(), probs.end(), 0.0), 1.0,
                1e-12);
    CHECK(probs[0] > probs[1]);
    CHECK(probs[1] > probs[2]);
}

TEST_CASE("sampleCategoricalLog matches categorical weights") {
    SplitMix64Rng rng(7ULL);
    const std::vector<double> weights = {0.1, 0.2, 0.3, 0.4};
    std::vector<std::uint64_t> counts(4, 0);
    constexpr int trials = 200000;
    for (int i = 0; i < trials; ++i) {
        const std::size_t idx =
            tspec::sampleCategoricalLog(tspec::probsToLog(weights), rng);
        ++counts[idx];
    }
    for (std::size_t i = 0; i < weights.size(); ++i) {
        const double empirical =
            static_cast<double>(counts[i]) / static_cast<double>(trials);
        CHECK(std::abs(empirical - weights[i]) < 0.01);
    }
}

TEST_CASE("residual distribution basic identities") {
    const std::vector<double> p = {0.5, 0.3, 0.15, 0.05};
    const std::vector<double> q = {0.4, 0.4, 0.1, 0.1};
    const auto logRes =
        tspec::residualLogDist(tspec::probsToLog(p), tspec::probsToLog(q));
    const auto res = tspec::logProbsToProbs(logRes);
    // max(0, p-q) = {0.1, 0, 0.05, 0}; Z = 0.15
    CHECK_CLOSE(res[0], 0.1 / 0.15, 1e-12);
    CHECK_CLOSE(res[1], 0.0, 1e-15);
    CHECK_CLOSE(res[2], 0.05 / 0.15, 1e-12);
    CHECK_CLOSE(res[3], 0.0, 1e-15);
}

TEST_CASE("residual with zero probabilities stays finite") {
    const std::vector<double> p = {0.7, 0.3, 0.0, 0.0};
    const std::vector<double> q = {0.0, 0.3, 0.0, 0.7};
    const auto logRes =
        tspec::residualLogDist(tspec::probsToLog(p), tspec::probsToLog(q));
    const auto res = tspec::logProbsToProbs(logRes);
    // max(0,p-q) = {0.7, 0, 0, 0}; all mass on token 0
    CHECK_CLOSE(res[0], 1.0, 1e-15);
    for (std::size_t i = 1; i < res.size(); ++i) {
        CHECK_CLOSE(res[i], 0.0, 1e-15);
    }
}

TEST_CASE("residual tiny log-space values do not underflow") {
    const std::vector<double> logP = {-690.0, -695.0};
    const std::vector<double> logQ = {-700.0, -693.0};
    const auto logRes = tspec::residualLogDist(logP, logQ);
    const auto res = tspec::logProbsToProbs(logRes);
    CHECK_CLOSE(std::accumulate(res.begin(), res.end(), 0.0), 1.0, 1e-12);
    // token 0: p>q => residual mass; token 1: q>p => zero residual
    CHECK_CLOSE(res[0], 1.0, 1e-12);
    CHECK_CLOSE(res[1], 0.0, 1e-15);
}

TEST_CASE("acceptTest boundary probabilities") {
    SplitMix64Rng rng(99ULL);
    // q = 0, p > 0: always reject
    for (int i = 0; i < 100; ++i) {
        CHECK(!tspec::acceptTestLog(tspec::safeLog(0.5),
                                    tspec::kLogZero, rng));
    }
    // p = 0, q > 0: always reject
    for (int i = 0; i < 100; ++i) {
        CHECK(!tspec::acceptTestLog(tspec::kLogZero,
                                    tspec::safeLog(0.5), rng));
    }
    // p = 1 >= q: always accept
    for (int i = 0; i < 100; ++i) {
        CHECK(tspec::acceptTestLog(tspec::safeLog(1.0),
                                   tspec::safeLog(0.2), rng));
    }
    // p = q > 0: always accept (ratio 1)
    for (int i = 0; i < 100; ++i) {
        CHECK(tspec::acceptTestLog(tspec::safeLog(0.37),
                                   tspec::safeLog(0.37), rng));
    }
}

TEST_CASE("acceptTest empirical acceptance rate") {
    SplitMix64Rng rng(123ULL);
    constexpr int trials = 200000;
    int accepted = 0;
    const double p = 0.3;
    const double q = 0.6;  // acceptance probability p/q = 0.5
    for (int i = 0; i < trials; ++i) {
        if (tspec::acceptTestLog(tspec::safeLog(p), tspec::safeLog(q),
                                 rng)) {
            ++accepted;
        }
    }
    const double rate = static_cast<double>(accepted) /
                        static_cast<double>(trials);
    CHECK(std::abs(rate - 0.5) < 0.01);
}

TEST_CASE("extreme-scale probabilities never underflow or produce NaN") {
    SplitMix64Rng rng(2026ULL);
    const std::vector<double> logP = {-690.0, -692.5, -695.0, -700.0};
    const std::vector<double> logQ = {-691.0, -690.0, -696.0, -699.0};
    const auto p = tspec::logProbsToProbs(logP);
    const auto q = tspec::logProbsToProbs(logQ);

    for (int i = 0; i < 50000; ++i) {
        const int token = static_cast<int>(
            tspec::sampleCategorical(q, rng));
        Node node;
        node.token_id = token;
        node.parent = -1;
        node.q = q;
        node.p = p;
        const auto sample =
            tspec::verifyChain(std::vector<Node>{node}, rng);
        CHECK(!sample.tokens.empty());
    }

    const auto logResidual = tspec::residualLogDist(logP, logQ);
    const auto residual = tspec::logProbsToProbs(logResidual);
    double sum = 0.0;
    for (double value : residual) {
        CHECK(std::isfinite(value));
        sum += value;
    }
    CHECK_CLOSE(sum, 1.0, 1e-9);

    CHECK_THROWS(
        tspec::acceptTestLog(std::nan("x"), -1.0, rng),
        std::domain_error);
}
