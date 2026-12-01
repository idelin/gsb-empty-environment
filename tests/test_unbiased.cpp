#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "tspec/tspec.hpp"
#include "stats.hpp"
#include "test_framework.hpp"

using tspec::Node;
using tspec::SplitMix64Rng;

namespace {

constexpr int kVocab = 4;
constexpr int kDepth = 3;

// Depth-dependent target distributions p(. | prefix of depth d).
const std::vector<std::vector<double>> kTarget = {
    {0.40, 0.30, 0.20, 0.10},
    {0.10, 0.50, 0.25, 0.15},
    {0.25, 0.15, 0.35, 0.25}};

// Distinct draft distributions q, deliberately different from p.
const std::vector<std::vector<double>> kDraft = {
    {0.55, 0.20, 0.15, 0.10},
    {0.20, 0.30, 0.40, 0.10},
    {0.10, 0.30, 0.20, 0.40}};

// Target with boundary zeros and a deterministic depth-1 slot.
const std::vector<std::vector<double>> kBoundaryTarget = {
    {0.0, 0.5, 0.5, 0.0},
    {1.0, 0.0, 0.0, 0.0},
    {0.0, 0.0, 0.3, 0.7}};

const std::vector<std::vector<double>> kBoundaryDraft = {
    {0.25, 0.25, 0.25, 0.25},
    {0.25, 0.25, 0.25, 0.25},
    {0.25, 0.25, 0.25, 0.25}};

std::size_t encode(const std::vector<int>& tokens) {
    std::size_t code = 0;
    for (int token : tokens) {
        code = code * static_cast<std::size_t>(kVocab) +
               static_cast<std::size_t>(token);
    }
    return code;
}

std::vector<double> expectedJoint(
    const std::vector<std::vector<double>>& marginals) {
    const std::size_t bins = static_cast<std::size_t>(
        std::pow(static_cast<double>(kVocab), kDepth));
    std::vector<double> expected(bins, 0.0);
    for (std::size_t code = 0; code < bins; ++code) {
        std::size_t cursor = code;
        std::vector<int> tokens(static_cast<std::size_t>(kDepth));
        for (int d = kDepth - 1; d >= 0; --d) {
            tokens[static_cast<std::size_t>(d)] =
                static_cast<int>(cursor %
                                 static_cast<std::size_t>(kVocab));
            cursor /= static_cast<std::size_t>(kVocab);
        }
        double mass = 1.0;
        for (int d = 0; d < kDepth; ++d) {
            mass *= marginals[static_cast<std::size_t>(d)]
                          [static_cast<std::size_t>(
                              tokens[static_cast<std::size_t>(d)])];
        }
        expected[code] = mass;
    }
    return expected;
}

// Pure target-model autoregressive baseline over fixed-length sequences.
std::vector<int> targetAutoregressive(
    const std::vector<std::vector<double>>& target,
    SplitMix64Rng& rng) {
    std::vector<int> tokens;
    tokens.reserve(static_cast<std::size_t>(kDepth));
    for (int d = 0; d < kDepth; ++d) {
        tokens.push_back(static_cast<int>(tspec::sampleCategorical(
            target[static_cast<std::size_t>(d)], rng)));
    }
    return tokens;
}

Node makeNode(int token, int parent, const std::vector<double>& q,
              const std::vector<double>& p) {
    Node n;
    n.token_id = token;
    n.parent = parent;
    n.q = q;
    n.p = p;
    return n;
}

// Build a random candidate tree of uniform depth kDepth. Every candidate
// token is drawn from the draft law q at its depth, matching how a draft
// model populates a speculative tree. Each internal node gets between 2 and
// maxBranch children, all expanded to the same final depth.
std::vector<Node> buildDraftTree(
    const std::vector<std::vector<double>>& draft,
    const std::vector<std::vector<double>>& target,
    int maxBranch, SplitMix64Rng& rng) {
    std::vector<Node> nodes;
    nodes.push_back(makeNode(
        static_cast<int>(tspec::sampleCategorical(draft[0], rng)),
        -1, draft[0], target[0]));

    std::size_t layerStart = 0;
    std::size_t layerEnd = nodes.size();
    for (int depth = 0; depth < kDepth - 1; ++depth) {
        for (std::size_t i = layerStart; i < layerEnd; ++i) {
            const int parentId = static_cast<int>(i);
            const int span = maxBranch - 1;
            const int branches =
                2 + static_cast<int>(rng.uniform01() *
                                     static_cast<double>(span));
            for (int b = 0; b < branches; ++b) {
                const int token = static_cast<int>(
                    tspec::sampleCategorical(
                        draft[static_cast<std::size_t>(depth + 1)], rng));
                nodes.push_back(makeNode(
                    token, parentId,
                    draft[static_cast<std::size_t>(depth + 1)],
                    target[static_cast<std::size_t>(depth + 1)]));
            }
        }
        layerStart = layerEnd;
        layerEnd = nodes.size();
    }
    return nodes;
}

// Append target autoregressive draws until a fixed kDepth-length sequence.
std::vector<int> continueToFixedLength(
    const std::vector<int>& emitted, int nextDepth,
    const std::vector<std::vector<double>>& target,
    SplitMix64Rng& rng) {
    std::vector<int> tokens = emitted;
    int depth = nextDepth;
    while (static_cast<int>(tokens.size()) < kDepth) {
        tokens.push_back(static_cast<int>(tspec::sampleCategorical(
            target[static_cast<std::size_t>(depth)], rng)));
        ++depth;
    }
    tokens.resize(static_cast<std::size_t>(kDepth));
    return tokens;
}

const std::size_t kBins = static_cast<std::size_t>(
    std::pow(static_cast<double>(kVocab), kDepth));  // 64

}  // namespace

TEST_CASE("chi-square: target autoregressive baseline fits its own law") {
    constexpr std::uint64_t trials = 120000;
    std::vector<std::uint64_t> hist(kBins, 0);
    SplitMix64Rng rng(0xa11ceULL);
    for (std::uint64_t i = 0; i < trials; ++i) {
        ++hist[encode(targetAutoregressive(kTarget, rng))];
    }
    const auto result = tspec_test::chiSquareGof(
        hist, expectedJoint(kTarget), trials);
    CHECK(result.p_value > 0.01);
}

TEST_CASE("chi-square: draft-driven single chain is unbiased (joint)") {
    // Each trial drafts a fresh chain by sampling every candidate from q,
    // then runs the full reject/correct/bonus protocol against p.
    constexpr std::uint64_t trials = 120000;
    std::vector<std::uint64_t> hist(kBins, 0);
    SplitMix64Rng rng(0x5eedULL);
    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        std::vector<Node> chain;
        for (int depth = 0; depth < kDepth; ++depth) {
            const int token = static_cast<int>(tspec::sampleCategorical(
                kDraft[static_cast<std::size_t>(depth)], rng));
            chain.push_back(makeNode(
                token, depth == 0 ? -1 : depth - 1,
                kDraft[static_cast<std::size_t>(depth)],
                kTarget[static_cast<std::size_t>(depth)]));
        }
        const auto sample = tspec::verifyChain(chain, rng);
        const auto fixed = continueToFixedLength(
            sample.tokens, static_cast<int>(sample.tokens.size()),
            kTarget, rng);
        ++hist[encode(fixed)];
    }
    const auto result = tspec_test::chiSquareGof(
        hist, expectedJoint(kTarget), trials);
    CHECK(result.p_value > 0.01);
}

TEST_CASE("chi-square: every leaf of a random draft tree is unbiased (joint)") {
    // Each trial builds one fresh random tree whose candidates are q draws,
    // verifies all leaves, and pools fixed-length completions into one
    // histogram. Every leaf marginal equals target autoregression, so the
    // pooled GOF tests the target joint law.
    constexpr std::uint64_t trials = 30000;
    std::vector<std::uint64_t> hist(kBins, 0);
    SplitMix64Rng rng(0x7ee7ULL);
    std::uint64_t pooled = 0;
    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        const auto tree = buildDraftTree(kDraft, kTarget, 3, rng);
        const auto result = tspec::verifyTree(tree, rng);
        CHECK(result.paths.size() >= 2);
        for (const auto& path : result.paths) {
            const auto fixed = continueToFixedLength(
                path.tokens, static_cast<int>(path.tokens.size()),
                kTarget, rng);
            ++hist[encode(fixed)];
            ++pooled;
        }
    }
    const auto result = tspec_test::chiSquareGof(
        hist, expectedJoint(kTarget), pooled);
    CHECK(result.p_value > 0.01);
}

TEST_CASE("chi-square: tree per-depth marginals match p") {
    constexpr std::uint64_t trials = 30000;
    std::vector<std::vector<std::uint64_t>> hist(
        static_cast<std::size_t>(kDepth),
        std::vector<std::uint64_t>(
            static_cast<std::size_t>(kVocab), 0));
    std::vector<std::uint64_t> counts(
        static_cast<std::size_t>(kDepth), 0);
    SplitMix64Rng rng(0x4b1dULL);

    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        const auto tree = buildDraftTree(kDraft, kTarget, 2, rng);
        const auto result = tspec::verifyTree(tree, rng);
        for (const auto& path : result.paths) {
            for (int depth = 0;
                 depth < static_cast<int>(path.tokens.size()) &&
                 depth < kDepth;
                 ++depth) {
                const int token =
                    path.tokens[static_cast<std::size_t>(depth)];
                ++hist[static_cast<std::size_t>(depth)]
                     [static_cast<std::size_t>(token)];
                ++counts[static_cast<std::size_t>(depth)];
            }
        }
    }

    for (int depth = 0; depth < kDepth; ++depth) {
        const auto gof = tspec_test::chiSquareGof(
            hist[static_cast<std::size_t>(depth)],
            kTarget[static_cast<std::size_t>(depth)],
            counts[static_cast<std::size_t>(depth)]);
        CHECK(gof.p_value > 0.01);
    }
}

TEST_CASE("chi-square: boundary 0/1 distributions remain unbiased") {
    constexpr std::uint64_t trials = 80000;
    std::vector<std::uint64_t> hist(kBins, 0);
    SplitMix64Rng rng(0xb0daULL);
    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        std::vector<Node> chain;
        for (int depth = 0; depth < kDepth; ++depth) {
            const int token = static_cast<int>(tspec::sampleCategorical(
                kBoundaryDraft[static_cast<std::size_t>(depth)], rng));
            chain.push_back(makeNode(
                token, depth == 0 ? -1 : depth - 1,
                kBoundaryDraft[static_cast<std::size_t>(depth)],
                kBoundaryTarget[static_cast<std::size_t>(depth)]));
        }
        const auto sample = tspec::verifyChain(chain, rng);
        const auto fixed = continueToFixedLength(
            sample.tokens, static_cast<int>(sample.tokens.size()),
            kBoundaryTarget, rng);
        ++hist[encode(fixed)];
    }
    const auto result = tspec_test::chiSquareGof(
        hist, expectedJoint(kBoundaryTarget), trials);
    CHECK(result.p_value > 0.01);

    // Structural guarantees of the boundary target law.
    SplitMix64Rng checkRng(0x5151ULL);
    for (int i = 0; i < 5000; ++i) {
        const auto seq =
            targetAutoregressive(kBoundaryTarget, checkRng);
        CHECK(seq[0] != 0);
        CHECK(seq[1] == 0);
        CHECK(seq[2] == 2 || seq[2] == 3);
    }
}

TEST_CASE("chi-square: negative control detects a deliberately biased sampler") {
    // Sample from q while testing against p: the GOF test must reject,
    // demonstrating that the harness can actually detect bias.
    constexpr std::uint64_t trials = 100000;
    std::vector<std::uint64_t> hist(kBins, 0);
    SplitMix64Rng rng(0xfaceULL);
    for (std::uint64_t i = 0; i < trials; ++i) {
        std::vector<int> tokens;
        for (int d = 0; d < kDepth; ++d) {
            tokens.push_back(static_cast<int>(tspec::sampleCategorical(
                kDraft[static_cast<std::size_t>(d)], rng)));
        }
        ++hist[encode(tokens)];
    }
    const auto result = tspec_test::chiSquareGof(
        hist, expectedJoint(kTarget), trials);
    CHECK(result.p_value < 0.01);
}
