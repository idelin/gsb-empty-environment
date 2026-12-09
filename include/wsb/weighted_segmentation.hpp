#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace wsb {

class SegmentationError : public std::invalid_argument {
public:
    explicit SegmentationError(const std::string& message)
        : std::invalid_argument(message) {}
};

struct Segment {
    std::size_t begin = 0;
    std::size_t end = 0;
    double median = 0.0;
    double cost = 0.0;
};

enum class Engine {
    auto_ = 0,
    divide_conquer_rolling = 1,
    smawk = 2,
};

struct Options {
    Engine engine = Engine::auto_;
    bool recompute_and_compensate = true;
};

struct Result {
    std::vector<Segment> segments;
    double total_cost = 0.0;
    double elapsed_ms = 0.0;
    std::size_t cost_evaluations = 0;
};

Result solve_weighted_segments(const double* coordinates,
                             const double* weights,
                             std::size_t sample_count,
                             std::size_t segment_count,
                             const Options& options = Options{});

Result solve_weighted_segments(const std::vector<double>& coordinates,
                             const std::vector<double>& weights,
                             std::size_t segment_count,
                             const Options& options = Options{});

double weighted_segment_cost(const double* coordinates,
                            const double* weights,
                            std::size_t begin,
                            std::size_t end,
                            double* median_out = nullptr);

bool is_valid_input(const double* coordinates,
                  const double* weights,
                  std::size_t sample_count,
                  std::size_t segment_count,
                  std::string* error_out = nullptr);

}  // namespace wsb
