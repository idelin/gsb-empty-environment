#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gsb {

inline constexpr double kDefaultTailMass = 0.05;
inline constexpr std::uint32_t kDefaultGridBins = 1024;
inline constexpr std::size_t kDefaultCalibrationSamples = 65537;
inline constexpr std::size_t kMiB = 1024ULL * 1024ULL;

struct Sample {
    double x = 0.0;
    double y = 0.0;
    double weight = 1.0;
};

struct Options {
    // Target lower/upper rank mass in (0, 1).  0.05 means the extreme 5%.
    double tail_mass = kDefaultTailMass;

    // Number of rank cells on each marginal axis for RankGridMonitor.
    std::uint32_t grid_bins = kDefaultGridBins;

    // First odd calibration block used to build order-preserving grid edges.
    std::size_t calibration_samples = kDefaultCalibrationSamples;
};

enum class AddStatus : std::uint8_t {
    Accepted = 0,
    InvalidCoordinate = 1,
    InvalidWeight = 2,
};

struct Metrics {
    // Symmetric weighted tail co-dependence in [0, 1].
    // For equal tail masses this equals the usual conditional tail coefficient.
    double lower_tail = 0.0;
    double upper_tail = 0.0;

    // Weighted tie-aware Spearman rank correlation in [-1, 1].
    double spearman = 0.0;

    // Weighted Kendall tau-b in [-1, 1].  RankGridMonitor reports the
    // corresponding binned grid tau-b; ExactPairAccumulator reports the
    // observation-level weighted tau-b.
    double kendall_tau_b = 0.0;

    // Directional conditional estimates J / A_x and J / A_y.
    double lower_tail_given_x = 0.0;
    double lower_tail_given_y = 0.0;
    double upper_tail_given_x = 0.0;
    double upper_tail_given_y = 0.0;

    double tail_mass = kDefaultTailMass;
    double weight_total = 0.0;

    std::uint64_t observations = 0;
    std::uint64_t rejected = 0;
    std::size_t state_bytes = 0;
    bool has_data = false;
};

// Exact, tie-aware streaming accumulator.  It retains compact sample records
// and recomputes all rank statistics at metrics()/merge time.  Merging two
// accumulators preserves the complete observation order and gives the same
// result as feeding the concatenated stream to one accumulator.
class ExactPairAccumulator {
public:
    ExactPairAccumulator();
    explicit ExactPairAccumulator(double tail_mass);
    explicit ExactPairAccumulator(const Options& options);

    AddStatus add(double x, double y, double weight = 1.0) noexcept;
    AddStatus add(const Sample& sample) noexcept;

    Metrics metrics() const;

    void merge(const ExactPairAccumulator& other);
    void merge(ExactPairAccumulator&& other) noexcept;

    void reserve(std::size_t capacity);
    void clear() noexcept;

    std::size_t size() const noexcept { return samples_.size(); }
    std::uint64_t rejected_count() const noexcept { return rejected_; }
    std::size_t memory_bytes() const noexcept;
    const std::vector<Sample>& samples() const noexcept { return samples_; }
    const Options& options() const noexcept { return options_; }

private:
    Options options_;
    std::vector<Sample> samples_;
    std::uint64_t rejected_ = 0;
};

// Fixed-state, order-preserving rank-cell copula monitor.  Its resident state
// is O(grid_bins^2) and independent of the number of arrivals.  The grid is
// indexed by comparisons to symmetric order-statistic edges, so strictly
// increasing marginal transformations and simultaneous sign reversal map
// cells by the expected identity/reversal permutation.
class RankGridMonitor {
public:
    explicit RankGridMonitor(Options options = Options{});

    AddStatus add(double x, double y, double weight = 1.0) noexcept;
    AddStatus add(const Sample& sample) noexcept;

    Metrics metrics() const;

    std::size_t state_bytes() const noexcept;
    std::uint64_t count() const noexcept { return count_; }
    std::uint64_t rejected_count() const noexcept { return rejected_; }
    std::uint32_t grid_bins() const noexcept { return bins_; }
    const std::vector<double>& grid() const noexcept { return grid_; }
    const std::vector<double>& edges_x() const noexcept { return edges_x_; }
    const std::vector<double>& edges_y() const noexcept { return edges_y_; }

private:
    void calibrate();
    std::size_t classify(const std::vector<double>& edges, double value) const noexcept;
    Metrics grid_metrics() const;
    Metrics exact_calibration_metrics() const;

    Options options_;
    std::vector<Sample> calibration_;
    std::vector<double> edges_x_;
    std::vector<double> edges_y_;
    std::vector<double> grid_;
    std::uint32_t bins_ = kDefaultGridBins;
    std::size_t calibration_target_ = kDefaultCalibrationSamples;
    double max_weight_ = 0.0;
    std::uint64_t count_ = 0;
    std::uint64_t rejected_ = 0;
    bool calibrated_ = false;
};

// Convenience one-shot exact evaluation.
Metrics evaluate_exact(const std::vector<Sample>& samples,
                       double tail_mass = kDefaultTailMass);

}  // namespace gsb

