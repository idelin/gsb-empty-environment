#ifndef WEIGHTED_KCENTER_HPP
#define WEIGHTED_KCENTER_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace weighted_kcenter {

// The weighted radius of a sample is
//     weight[i] * euclidean_distance(points[i], assigned_center).
// The optimizer minimizes the maximum weighted radius over all samples.
struct Config {
    std::size_t center_count = 256;

    // A zero here disables local exchange refinement.
    std::size_t refinement_rounds = 6;

    // Number of current bottleneck samples considered per refinement round.
    std::size_t refinement_candidates = 16;

    bool refine = true;

    // Deterministic farthest-first starts evaluated before refinement.
    // 1 uses the centroid-extreme start only; 2 adds a max-weight start.
    std::size_t start_count = 2;
};

struct Result {
    // Indices into the input point array. Each index is a real input sample.
    std::vector<std::uint32_t> center_indices;

    // Cluster slot for every input sample, in [0, center_indices.size()).
    std::vector<std::uint32_t> assignments;

    // Weighted radius of each cluster, in the coordinate units of the input.
    std::vector<double> cluster_weighted_radii;

    // max_i weight[i] * distance(points[i], assigned_center), in input units.
    double maximum_weighted_radius = 0.0;

    // Unweighted radius accompanying maximum_weighted_radius.
    double maximum_radius = 0.0;

    // Number of accepted local-exchange improvements.
    std::size_t refinement_steps = 0;
};

class validation_error : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

// point_data is a row-major point_count x dimensions array. weights has one
// non-negative finite value per point. The returned center indices and
// assignments are deterministic for the same inputs and configuration.
Result compress(const double* point_data,
                std::size_t point_count,
                std::size_t dimensions,
                const double* weights,
                const Config& config = {});

// Span overload. points must contain at least point_count * dimensions values
// and weights must contain at least point_count values.
Result compress(std::span<const double> points,
                std::size_t point_count,
                std::size_t dimensions,
                std::span<const double> weights,
                const Config& config = {});

}  // namespace weighted_kcenter

#endif
