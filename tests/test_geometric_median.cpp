#include "gsm/geometric_median.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

bool nearly_equal(double actual, double expected, double relative_tolerance,
                  double absolute_tolerance = 1.0e-11) {
    const double scale = std::max({1.0, std::fabs(actual),
                                   std::fabs(expected)});
    return std::fabs(actual - expected) <=
           std::max(absolute_tolerance, relative_tolerance * scale);
}

struct LongPoint {
    long double x;
    long double y;
    long double weight;
};

struct LongResult {
    long double x;
    long double y;
    long double objective;
    int iterations;
};

LongResult reference_weiszfeld(const std::vector<gsm::Point>& input) {
    std::vector<LongPoint> points;
    points.reserve(input.size());
    long double weight_sum = 0.0L;
    long double center_x = 0.0L;
    long double center_y = 0.0L;
    for (const gsm::Point& point : input) {
        LongPoint converted{static_cast<long double>(point.x),
                            static_cast<long double>(point.y),
                            static_cast<long double>(point.weight)};
        points.push_back(converted);
        weight_sum += converted.weight;
        center_x += converted.weight * converted.x;
        center_y += converted.weight * converted.y;
    }

    long double x = center_x / weight_sum;
    long double y = center_y / weight_sum;
    int iterations = 0;

    std::size_t heavy = 0;
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (points[i].weight > points[heavy].weight) {
            heavy = i;
        }
    }
    if (points[heavy].weight >= weight_sum - points[heavy].weight) {
        long double objective = 0.0L;
        for (const LongPoint& point : points) {
            objective += point.weight *
                         std::hypot(point.x - points[heavy].x,
                                     point.y - points[heavy].y);
        }
        return {points[heavy].x, points[heavy].y, objective, 1};
    }

    for (; iterations < 1000; ++iterations) {
        long double numerator_x = 0.0L;
        long double numerator_y = 0.0L;
        long double denominator = 0.0L;

        for (const LongPoint& point : points) {
            const long double dx = point.x - x;
            const long double dy = point.y - y;
            const long double distance = std::sqrt(dx * dx + dy * dy);
            if (distance == 0.0L) {
                continue;
            }
            const long double inverse = point.weight / distance;
            numerator_x += inverse * point.x;
            numerator_y += inverse * point.y;
            denominator += inverse;
        }

        if (denominator == 0.0L) {
            break;
        }
        const long double next_x = numerator_x / denominator;
        const long double next_y = numerator_y / denominator;
        const long double move = std::hypot(next_x - x, next_y - y);
        x = next_x;
        y = next_y;
        const long double coordinate_scale = std::max({
                1.0L, std::fabs(x), std::fabs(y),
                std::fabs(next_x), std::fabs(next_y)});
        if (move < 1.0e-18L * coordinate_scale) {
            ++iterations;
            break;
        }
    }

    long double objective = 0.0L;
    for (const LongPoint& point : points) {
        objective += point.weight *
                     std::hypot(point.x - x, point.y - y);
    }
    return {x, y, objective, iterations};
}

double objective_of(const std::vector<gsm::Point>& points, double x, double y) {
    return gsm::GeometricMedianSolver::weighted_objective(
            std::span<const gsm::Point>{points.data(), points.size()}, x, y);
}

void test_known_cases() {
    {
        std::vector<gsm::Point> points{{3.0, -4.0, 2.0}};
        gsm::GeometricMedianSolver solver;
        gsm::Result result = solver.solve(points);
        check(result.status == gsm::Status::Ok, "single point status");
        check(nearly_equal(result.x, 3.0, 0.0, 1e-14), "single x");
        check(nearly_equal(result.y, -4.0, 0.0, 1e-14), "single y");
        check(nearly_equal(result.objective, 0.0, 0.0, 1e-12),
              "single objective");
    }

    {
        std::vector<gsm::Point> points{
                {0.0, 0.0, 1.0}, {1.0, 0.0, 1.0}, {2.0, 0.0, 1.0}};
        gsm::Result result = gsm::geometric_median(points);
        check(result.status == gsm::Status::Ok, "collinear odd status");
        check(result.collinear, "collinear odd flag");
        check(result.active_sample, "collinear odd active sample");
        check(nearly_equal(result.x, 1.0, 1e-14), "collinear odd x");
        check(nearly_equal(result.y, 0.0, 1e-14), "collinear odd y");
    }

    {
        std::vector<gsm::Point> points;
        for (int i = 0; i < 101; ++i) {
            const double t = static_cast<double>(i - 50);
            points.push_back({1.0e9 + t, 2.0e9 + 3.0 * t, 1.0});
        }
        gsm::Options options;
        gsm::Result result = gsm::geometric_median(points, options);
        check(result.status == gsm::Status::Ok, "translated line status");
        check(result.collinear, "translated line detected");
        check(nearly_equal(result.x, 1.0e9, 1e-12, 1e-9),
              "translated line x");
        check(nearly_equal(result.y, 2.0e9, 1e-12, 1e-9),
              "translated line y");
    }

    {
        std::vector<gsm::Point> points;
        for (int i = 0; i < 101; ++i) {
            const double t = static_cast<double>(i - 50);
            points.push_back({1.0e15 + t, 2.0e15 + 3.0 * t, 1.0});
        }
        gsm::Result result = gsm::geometric_median(points);
        check(result.status == gsm::Status::Ok, "extreme translation status");
        check(result.active_sample, "extreme translation active median");
        check(result.x == 1.0e15 && result.y == 2.0e15,
              "extreme translation exact sample coordinates");
    }

    {
        std::vector<gsm::Point> points{{0.0, 0.0, 10.0}};
        for (int i = 0; i < 47; ++i) {
            points.push_back({-1.0, 0.0, 1.0});
            points.push_back({1.0, 0.0, 1.0});
        }
        for (int i = 0; i < 5; ++i) {
            points.push_back({1.0, 0.0, 1.0});
        }
        gsm::Result result = gsm::geometric_median(points);
        check(result.status == gsm::Status::Ok, "balanced singular line");
        check(result.active_sample, "balanced singular line active");
        check(nearly_equal(result.x, 0.0, 1e-13), "balanced singular x");
        check(nearly_equal(result.y, 0.0, 1e-13), "balanced singular y");
    }

    {
        std::vector<gsm::Point> points{{0.0, 0.0, 10.0}};
        for (int i = 0; i < 20; ++i) {
            const double angle = 2.0 * std::numbers::pi * i / 20.0;
            points.push_back({std::cos(angle), std::sin(angle), 1.0});
        }
        for (int i = 0; i < 5; ++i) {
            points.push_back({1.0, 0.0, 1.0});
        }
        gsm::Result result = gsm::geometric_median(points);
        check(result.status == gsm::Status::Ok, "general singular status");
        check(nearly_equal(result.x, 0.0, 1e-10, 1e-10),
              "general singular x");
        check(nearly_equal(result.y, 0.0, 1e-10, 1e-10),
              "general singular y");
        const double expected_objective = objective_of(points, 0.0, 0.0);
        check(nearly_equal(result.objective, expected_objective, 1e-12),
              "general singular objective");
    }

    {
        std::vector<gsm::Point> points{
                {0.0, 0.0, 1.0}, {1.0, 0.0, 1.0}};
        gsm::Result result = gsm::geometric_median(points);
        const double expected = objective_of(points, 0.0, 0.0);
        check(result.status == gsm::Status::Ok, "tie segment status");
        check(nearly_equal(result.objective, expected, 1e-14),
              "tie segment objective");
        check(result.x >= -1e-12 && result.x <= 1.0 + 1e-12 &&
                  std::fabs(result.y) <= 1e-12,
              "tie segment coordinates");
    }

    {
        std::vector<gsm::Point> empty;
        gsm::Result result = gsm::geometric_median(empty);
        check(result.status == gsm::Status::EmptyInput, "empty input status");
    }

    {
        std::vector<gsm::Point> invalid{{0.0, 0.0, -1.0}};
        gsm::Result result = gsm::geometric_median(invalid);
        check(result.status == gsm::Status::InvalidPoint,
              "negative weight status");
    }

    {
        std::vector<gsm::Point> zero_weights{
                {1.0, 2.0, 0.0}, {3.0, 4.0, 0.0}};
        gsm::Result result = gsm::geometric_median(zero_weights);
        check(result.status == gsm::Status::ZeroTotalWeight,
              "all zero weights status");
        check(result.x == 1.0 && result.y == 2.0 && result.objective == 0.0,
              "all zero weights result");
    }

    {
        std::vector<gsm::Point> mixed_zero{
                {0.0, 0.0, 0.0}, {1.0, 0.0, 1.0}, {2.0, 0.0, 1.0}};
        gsm::Result result = gsm::geometric_median(mixed_zero);
        check(result.status == gsm::Status::Ok, "mixed zero weights status");
        check(result.x >= 1.0 - 1e-12 && result.x <= 2.0 + 1e-12 &&
                  std::fabs(result.y) <= 1e-12,
              "mixed zero weights minimizer segment");
    }
}

void test_random_against_reference() {
    std::mt19937_64 rng(987654321ULL);
    std::normal_distribution<double> normal(0.0, 1.0);
    std::uniform_real_distribution<double> uniform(-10.0, 10.0);

    for (int case_index = 0; case_index < 24; ++case_index) {
        const std::size_t count = 1200 + (case_index % 5) * 300;
        std::vector<gsm::Point> points(count);
        const int kind = case_index % 4;

        for (std::size_t i = 0; i < count; ++i) {
            double x = uniform(rng);
            double y = uniform(rng);
            double weight = std::max(0.0, normal(rng) + 1.0);

            if (kind == 1) {
                const double t = 100.0 * static_cast<double>(i) /
                                 static_cast<double>(count - 1);
                x = 1.0e7 + t;
                y = -3.0e7 + 2.0 * t;
                weight = std::max(0.0, normal(rng) + 1.0);
            } else if (kind == 2) {
                const double translation_x = 1.0e12;
                const double translation_y = -1.0e12;
                x = translation_x + normal(rng) * 3.0;
                y = translation_y + normal(rng) * 3.0;
                if (i == count / 2) {
                    x = translation_x;
                    y = translation_y;
                    weight = 1.0e9;
                }
            } else if (kind == 3) {
                x = uniform(rng) * 1.0e5 + 1.0e9;
                y = uniform(rng) * 1.0e5 - 1.0e9;
                weight = std::pow(10.0, uniform(rng) * 3.0);
            }
            points[i] = {x, y, weight};
        }

        gsm::Options options;
        options.max_newton_iterations = 24;
        gsm::Result result = gsm::geometric_median(points, options);
        LongResult reference = reference_weiszfeld(points);

        check(result.status == gsm::Status::Ok,
              "random case " + std::to_string(case_index) + " status=" +
                      gsm::status_name(result.status));

        const double coordinate_scale = std::max({
                1.0, std::fabs(static_cast<double>(reference.x)),
                std::fabs(static_cast<double>(reference.y))});
        const double x_error =
                std::fabs(result.x - static_cast<double>(reference.x)) /
                coordinate_scale;
        const double y_error =
                std::fabs(result.y - static_cast<double>(reference.y)) /
                coordinate_scale;

        check(x_error <= 1.0e-10,
              "random case " + std::to_string(case_index) +
                      " x relative error=" + std::to_string(x_error));
        check(y_error <= 1.0e-10,
              "random case " + std::to_string(case_index) +
                      " y relative error=" + std::to_string(y_error));

        const double objective_error =
                std::fabs(result.objective -
                         static_cast<double>(reference.objective)) /
                std::max(1.0, static_cast<double>(reference.objective));
        check(objective_error <= 1.0e-10,
              "random case " + std::to_string(case_index) +
                      " objective relative error=" +
                      std::to_string(objective_error));

        const double reference_objective =
                objective_of(points, static_cast<double>(reference.x),
                             static_cast<double>(reference.y));
        check(result.objective <= reference_objective * (1.0 + 1e-12) +
                                      1.0e-12,
              "solver objective is no worse than reference");
    }
}

void test_batch_reuse() {
    std::vector<gsm::Point> first{{0, 0, 1}, {3, 4, 1}};
    std::vector<gsm::Point> second{{10, 10, 1}, {10, 10, 2}};
    std::vector<gsm::GroupView> groups{
            gsm::GroupView{std::span<const gsm::Point>{first.data(),
                                                        first.size()}},
            gsm::GroupView{std::span<const gsm::Point>{second.data(),
                                                        second.size()}}};
    gsm::GeometricMedianSolver solver(16);
    std::vector<gsm::Result> results = solver.solve_batch(groups);
    check(results.size() == 2, "batch result count");
    check(results[0].status == gsm::Status::Ok, "batch first status");
    check(results[1].active_sample && nearly_equal(results[1].x, 10.0, 1e-14),
          "batch reused solver second dominant point");
    check(solver.working_memory_bytes() > 0, "working memory reported");
}

}  // namespace

int main() {
    test_known_cases();
    test_random_against_reference();
    test_batch_reuse();

    std::cout << "checks=" << checks << " failures=" << failures << '\n';
    if (failures != 0) {
        return 1;
    }
    std::cout << "all geometric median tests passed\n";
    return 0;
}
