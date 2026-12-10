#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace nearest_pair {

struct Point {
    double x = 0.0;
    double y = 0.0;
};

struct Rectangle {
    double xmin = 0.0;
    double ymin = 0.0;
    double xmax = 0.0;
    double ymax = 0.0;
};

struct QueryCandidate {
    double x = 0.0;
    double y = 0.0;
    std::uint32_t id = 0;
};

struct PairResult {
    // Rounded to double. It is +infinity when the squared distance exceeds
    // the finite double range; distance_sq_precise retains the wider value.
    double distance_sq = 0.0;
    long double distance_sq_precise = 0.0L;
    std::size_t first = 0;
    std::size_t second = 0;
};

class InvalidInput : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

class InvalidRectangle : public InvalidInput {
public:
    using InvalidInput::InvalidInput;
};

bool is_finite_point(const Point& point) noexcept;
bool is_valid_rectangle(const Rectangle& rectangle) noexcept;
void validate_points(std::span<const Point> points);
void validate_rectangle(const Rectangle& rectangle);

// Overflow-aware squared distance. The long double result is used by the
// engine's exact pruning comparisons; the double helper never performs a
// multiplying overflow into an undefined result.
long double precise_squared_distance(const Point& lhs, const Point& rhs) noexcept;
double safe_squared_distance(const Point& lhs, const Point& rhs) noexcept;

// Reusable scratch storage. Reusing one context across a query loop avoids
// repeated vector allocations in the ten-thousand-query benchmark.
class QueryContext {
public:
    std::vector<std::uint32_t> candidate_ids;
    std::vector<QueryCandidate> candidates;
    std::vector<std::uint32_t> y_order;
    std::vector<std::uint32_t> y_rank;
    std::vector<std::uint64_t> active_bits;

    void clear() noexcept {
        candidate_ids.clear();
        candidates.clear();
        y_order.clear();
        y_rank.clear();
        active_bits.clear();
    }
};

class Engine {
public:
    explicit Engine(std::span<const Point> points);
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    std::size_t size() const noexcept;
    std::size_t memory_bytes() const noexcept;

    // Returns std::nullopt for zero or one input point.
    std::optional<PairResult> nearest() const;

    // The rectangle is inclusive and must contain only finite bounds with
    // xmin <= xmax and ymin <= ymax.
    std::optional<PairResult> nearest_in_rectangle(const Rectangle& rectangle) const;
    std::optional<PairResult> nearest_in_rectangle(
        const Rectangle& rectangle, QueryContext& context) const;

    // Returns the k lexicographically smallest (distance, first, second) pairs.
    // Ties are therefore deterministic. k == 0 returns an empty vector.
    std::vector<PairResult> top_k(std::size_t k) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One-shot convenience wrappers. They build an index and are intended for
// small inputs or callers that do not issue repeated queries.
std::optional<PairResult> find_nearest(std::span<const Point> points);
std::optional<PairResult> find_nearest_in_rectangle(
    std::span<const Point> points, const Rectangle& rectangle);
std::vector<PairResult> find_top_k(std::span<const Point> points, std::size_t k);

// Straightforward long-double references used by tests and the benchmark.
std::optional<PairResult> brute_nearest(std::span<const Point> points);
std::optional<PairResult> brute_nearest_in_rectangle(
    std::span<const Point> points, const Rectangle& rectangle);
std::vector<PairResult> brute_top_k(std::span<const Point> points, std::size_t k);

}  // namespace nearest_pair
