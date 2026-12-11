#include "gsb/weighted_stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <vector>

namespace gsb {

namespace {

double clamp_unit(double value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0;
    }
    return std::max(0.0, std::min(1.0, value));
}

double clamp_symmetric(double value) noexcept {
    if (!std::isfinite(value)) {
        return 0.0;
    }
    return std::max(-1.0, std::min(1.0, value));
}

double safe_alpha(double alpha) noexcept {
    if (std::isfinite(alpha) && alpha > 0.0 && alpha < 1.0) {
        return alpha;
    }
    return kDefaultTailMass;
}

class KahanSum {
public:
    void add(double value) noexcept {
        const double corrected = value - compensation_;
        const double next = sum_ + corrected;
        compensation_ = (next - sum_) - corrected;
        sum_ = next;
    }

    double value() const noexcept { return sum_; }

private:
    double sum_ = 0.0;
    double compensation_ = 0.0;
};

class FenwickSum {
public:
    explicit FenwickSum(std::size_t size) : tree_(size + 1, 0.0) {}

    void add(std::size_t index, double value) noexcept {
        for (std::size_t i = index; i < tree_.size(); i += i & (~i + 1)) {
            tree_[i] += value;
        }
    }

    double prefix(std::size_t index) const noexcept {
        double result = 0.0;
        for (std::size_t i = index; i > 0; i -= i & (~i + 1)) {
            result += tree_[i];
        }
        return result;
    }

private:
    std::vector<double> tree_;
};

double weighted_kendall_tau_b(const std::vector<Sample>& rows,
                             const std::vector<double>& normalized_weights,
                             double total_normalized_weight) {
    const std::size_t n = rows.size();
    if (n < 2 || total_normalized_weight <= 0.0) {
        return 0.0;
    }

    std::vector<std::size_t> x_order(n);
    std::iota(x_order.begin(), x_order.end(), static_cast<std::size_t>(0));
    std::sort(x_order.begin(), x_order.end(), [&](std::size_t left, std::size_t right) {
        const double xl = rows[left].x;
        const double xr = rows[right].x;
        if (xl != xr) {
            return xl < xr;
        }
        return left < right;
    });

    std::vector<double> y_values;
    y_values.reserve(n);
    for (const Sample& sample : rows) {
        y_values.push_back(sample.y);
    }
    std::sort(y_values.begin(), y_values.end());
    y_values.erase(std::unique(y_values.begin(), y_values.end()), y_values.end());

    std::vector<std::size_t> y_rank(n);
    for (std::size_t i = 0; i < n; ++i) {
        y_rank[i] = static_cast<std::size_t>(
            std::lower_bound(y_values.begin(), y_values.end(), rows[i].y) - y_values.begin()) + 1;
    }

    FenwickSum fenwick(y_values.size());
    KahanSum numerator;
    KahanSum prior_weight;
    KahanSum tie_x_weight;
    KahanSum squared_weight_sum;

    for (double weight : normalized_weights) {
        squared_weight_sum.add(weight * weight);
    }

    for (std::size_t start = 0; start < n;) {
        std::size_t end = start + 1;
        const double group_x = rows[x_order[start]].x;
        KahanSum group_weight;
        KahanSum group_squared_weight;
        group_weight.add(normalized_weights[x_order[start]]);
        group_squared_weight.add(
            normalized_weights[x_order[start]] * normalized_weights[x_order[start]]);

        while (end < n && rows[x_order[end]].x == group_x) {
            const std::size_t index = x_order[end];
            group_weight.add(normalized_weights[index]);
            group_squared_weight.add(normalized_weights[index] * normalized_weights[index]);
            ++end;
        }

        for (std::size_t cursor = start; cursor < end; ++cursor) {
            const std::size_t index = x_order[cursor];
            const std::size_t rank = y_rank[index];
            const double lower_y_weight = fenwick.prefix(rank - 1);
            const double through_y_weight = fenwick.prefix(rank);
            const double higher_y_weight = prior_weight.value() - through_y_weight;
            numerator.add(normalized_weights[index] *
                          (lower_y_weight - higher_y_weight));
        }

        for (std::size_t cursor = start; cursor < end; ++cursor) {
            const std::size_t index = x_order[cursor];
            fenwick.add(y_rank[index], normalized_weights[index]);
            prior_weight.add(normalized_weights[index]);
        }

        const double gw = group_weight.value();
        tie_x_weight.add(0.5 * (gw * gw - group_squared_weight.value()));
        start = end;
    }

    std::vector<std::size_t> y_order(n);
    std::iota(y_order.begin(), y_order.end(), static_cast<std::size_t>(0));
    std::sort(y_order.begin(), y_order.end(), [&](std::size_t left, std::size_t right) {
        const double yl = rows[left].y;
        const double yr = rows[right].y;
        if (yl != yr) {
            return yl < yr;
        }
        return left < right;
    });

    KahanSum tie_y_weight;
    for (std::size_t start = 0; start < n;) {
        std::size_t end = start + 1;
        const double group_y = rows[y_order[start]].y;
        KahanSum group_weight;
        KahanSum group_squared_weight;
        group_weight.add(normalized_weights[y_order[start]]);
        group_squared_weight.add(
            normalized_weights[y_order[start]] * normalized_weights[y_order[start]]);

        while (end < n && rows[y_order[end]].y == group_y) {
            const std::size_t index = y_order[end];
            group_weight.add(normalized_weights[index]);
            group_squared_weight.add(normalized_weights[index] * normalized_weights[index]);
            ++end;
        }

        const double gw = group_weight.value();
        tie_y_weight.add(0.5 * (gw * gw - group_squared_weight.value()));
        start = end;
    }

    const double squared_weights = squared_weight_sum.value();
    const double pair_total = 0.5 * (total_normalized_weight * total_normalized_weight - squared_weights);
    const double strict_x_pairs = pair_total - tie_x_weight.value();
    const double strict_y_pairs = pair_total - tie_y_weight.value();
    const double denominator = std::sqrt(std::max(0.0, strict_x_pairs) *
                                         std::max(0.0, strict_y_pairs));

    if (!(denominator > 0.0) || !std::isfinite(denominator)) {
        return 0.0;
    }
    return clamp_symmetric(numerator.value() / denominator);
}

Metrics compute_exact_metrics(const std::vector<Sample>& rows,
                             double requested_alpha,
                             std::size_t state_bytes) {
    const double alpha = safe_alpha(requested_alpha);
    Metrics metrics;
    metrics.tail_mass = alpha;
    metrics.observations = static_cast<std::uint64_t>(rows.size());
    metrics.state_bytes = state_bytes;

    if (rows.empty()) {
        return metrics;
    }

    double maximum_weight = 0.0;
    KahanSum raw_weight_sum;
    for (const Sample& sample : rows) {
        if (std::isfinite(sample.weight) && sample.weight > 0.0) {
            maximum_weight = std::max(maximum_weight, sample.weight);
            raw_weight_sum.add(sample.weight);
        }
    }

    metrics.weight_total = raw_weight_sum.value();
    if (!(maximum_weight > 0.0) || !std::isfinite(maximum_weight)) {
        return metrics;
    }

    const std::size_t n = rows.size();
    std::vector<double> normalized_weights(n, 0.0);
    KahanSum total_weight_sum;
    for (std::size_t i = 0; i < n; ++i) {
        if (std::isfinite(rows[i].weight) && rows[i].weight > 0.0) {
            normalized_weights[i] = rows[i].weight / maximum_weight;
        }
        total_weight_sum.add(normalized_weights[i]);
    }
    const double total_weight = total_weight_sum.value();

    std::vector<double> centered_x_rank(n, 0.0);
    std::vector<double> centered_y_rank(n, 0.0);
    std::vector<unsigned char> lower_x(n, 0);
    std::vector<unsigned char> upper_x(n, 0);
    std::vector<unsigned char> lower_y(n, 0);
    std::vector<unsigned char> upper_y(n, 0);

    auto build_axis = [&](bool use_x) {
        std::vector<std::size_t> order(n);
        std::iota(order.begin(), order.end(), static_cast<std::size_t>(0));
        auto value_of = [&](std::size_t index) {
            return use_x ? rows[index].x : rows[index].y;
        };

        std::sort(order.begin(), order.end(), [&](std::size_t left, std::size_t right) {
            const double left_value = value_of(left);
            const double right_value = value_of(right);
            if (left_value != right_value) {
                return left_value < right_value;
            }
            return left < right;
        });

        KahanSum before_group_weight;
        bool has_lower = false;
        bool has_upper = false;
        std::size_t first_begin = 0;
        std::size_t first_end = 0;
        std::size_t last_begin = 0;
        std::size_t last_end = 0;

        for (std::size_t start = 0; start < n;) {
            std::size_t end = start + 1;
            const double group_value = value_of(order[start]);
            KahanSum group_weight_sum;
            group_weight_sum.add(normalized_weights[order[start]]);

            while (end < n && value_of(order[end]) == group_value) {
                group_weight_sum.add(normalized_weights[order[end]]);
                ++end;
            }

            const double group_weight = group_weight_sum.value();
            const double before_weight = before_group_weight.value();
            const double midpoint_rank = before_weight + 0.5 * group_weight;
            const double centered_rank = midpoint_rank - 0.5 * total_weight;
            const double midpoint_fraction = total_weight > 0.0
                ? midpoint_rank / total_weight
                : 0.0;
            const bool in_lower = midpoint_fraction <= alpha;
            const bool in_upper = midpoint_fraction >= 1.0 - alpha;

            if (start == 0) {
                first_begin = start;
                first_end = end;
            }
            last_begin = start;
            last_end = end;

            for (std::size_t cursor = start; cursor < end; ++cursor) {
                const std::size_t index = order[cursor];
                if (use_x) {
                    centered_x_rank[index] = centered_rank;
                    lower_x[index] = static_cast<unsigned char>(in_lower);
                    upper_x[index] = static_cast<unsigned char>(in_upper);
                } else {
                    centered_y_rank[index] = centered_rank;
                    lower_y[index] = static_cast<unsigned char>(in_lower);
                    upper_y[index] = static_cast<unsigned char>(in_upper);
                }
            }

            has_lower = has_lower || in_lower;
            has_upper = has_upper || in_upper;
            before_group_weight.add(group_weight);
            start = end;
        }

        if (!has_lower) {
            for (std::size_t cursor = first_begin; cursor < first_end; ++cursor) {
                const std::size_t index = order[cursor];
                if (use_x) {
                    lower_x[index] = 1;
                } else {
                    lower_y[index] = 1;
                }
            }
        }
        if (!has_upper) {
            for (std::size_t cursor = last_begin; cursor < last_end; ++cursor) {
                const std::size_t index = order[cursor];
                if (use_x) {
                    upper_x[index] = 1;
                } else {
                    upper_y[index] = 1;
                }
            }
        }
    };

    build_axis(true);
    build_axis(false);

    KahanSum rank_cross;
    KahanSum rank_x_square;
    KahanSum rank_y_square;
    KahanSum lower_x_mass;
    KahanSum lower_y_mass;
    KahanSum lower_joint_mass;
    KahanSum upper_x_mass;
    KahanSum upper_y_mass;
    KahanSum upper_joint_mass;

    for (std::size_t i = 0; i < n; ++i) {
        const double weight = normalized_weights[i];
        const double rx = centered_x_rank[i];
        const double ry = centered_y_rank[i];

        rank_cross.add(weight * rx * ry);
        rank_x_square.add(weight * rx * rx);
        rank_y_square.add(weight * ry * ry);

        if (lower_x[i]) {
            lower_x_mass.add(weight);
        }
        if (lower_y[i]) {
            lower_y_mass.add(weight);
        }
        if (lower_x[i] && lower_y[i]) {
            lower_joint_mass.add(weight);
        }
        if (upper_x[i]) {
            upper_x_mass.add(weight);
        }
        if (upper_y[i]) {
            upper_y_mass.add(weight);
        }
        if (upper_x[i] && upper_y[i]) {
            upper_joint_mass.add(weight);
        }
    }

    const double vx = rank_x_square.value();
    const double vy = rank_y_square.value();
    const double cross = rank_cross.value();
    double spearman = 0.0;
    if (vx > 0.0 && vy > 0.0 && std::isfinite(vx) && std::isfinite(vy)) {
        const double denominator = std::sqrt(vx) * std::sqrt(vy);
        if (denominator > 0.0 && std::isfinite(denominator)) {
            spearman = clamp_symmetric(cross / denominator);
        }
    }
    metrics.spearman = spearman;
    metrics.kendall_tau_b =
        weighted_kendall_tau_b(rows, normalized_weights, total_weight);

    const double lx = lower_x_mass.value();
    const double ly = lower_y_mass.value();
    const double lj = lower_joint_mass.value();
    const double ux = upper_x_mass.value();
    const double uy = upper_y_mass.value();
    const double uj = upper_joint_mass.value();

    metrics.lower_tail_given_x = lx > 0.0 ? clamp_unit(lj / lx) : 0.0;
    metrics.lower_tail_given_y = ly > 0.0 ? clamp_unit(lj / ly) : 0.0;
    metrics.upper_tail_given_x = ux > 0.0 ? clamp_unit(uj / ux) : 0.0;
    metrics.upper_tail_given_y = uy > 0.0 ? clamp_unit(uj / uy) : 0.0;

    const double lower_denominator = lx + ly;
    const double upper_denominator = ux + uy;
    metrics.lower_tail = lower_denominator > 0.0
        ? clamp_unit(2.0 * lj / lower_denominator)
        : 0.0;
    metrics.upper_tail = upper_denominator > 0.0
        ? clamp_unit(2.0 * uj / upper_denominator)
        : 0.0;
    metrics.has_data = true;
    return metrics;
}

}  // namespace

ExactPairAccumulator::ExactPairAccumulator() : options_(Options{}) {}

ExactPairAccumulator::ExactPairAccumulator(double tail_mass) {
    options_.tail_mass = tail_mass;
}

ExactPairAccumulator::ExactPairAccumulator(const Options& options) : options_(options) {
    options_.tail_mass = safe_alpha(options_.tail_mass);
    options_.grid_bins = std::max<std::uint32_t>(2, options_.grid_bins);
    if (options_.calibration_samples < 4ULL * options_.grid_bins + 1ULL) {
        options_.calibration_samples = 4ULL * options_.grid_bins + 1ULL;
    }
    options_.calibration_samples |= 1ULL;
}

AddStatus ExactPairAccumulator::add(double x, double y, double weight) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        ++rejected_;
        return AddStatus::InvalidCoordinate;
    }
    if (!std::isfinite(weight) || weight < 0.0) {
        ++rejected_;
        return AddStatus::InvalidWeight;
    }
    samples_.push_back(Sample{x, y, weight});
    return AddStatus::Accepted;
}

AddStatus ExactPairAccumulator::add(const Sample& sample) noexcept {
    return add(sample.x, sample.y, sample.weight);
}

Metrics ExactPairAccumulator::metrics() const {
    Metrics result = compute_exact_metrics(samples_, options_.tail_mass, memory_bytes());
    result.rejected = rejected_;
    return result;
}

void ExactPairAccumulator::merge(const ExactPairAccumulator& other) {
    if (this == &other) {
        return;
    }
    reserve(samples_.size() + other.samples_.size());
    samples_.insert(samples_.end(), other.samples_.begin(), other.samples_.end());
    rejected_ += other.rejected_;
}

void ExactPairAccumulator::merge(ExactPairAccumulator&& other) noexcept {
    if (this == &other) {
        return;
    }
    reserve(samples_.size() + other.samples_.size());
    samples_.insert(samples_.end(),
                    std::make_move_iterator(other.samples_.begin()),
                    std::make_move_iterator(other.samples_.end()));
    rejected_ += other.rejected_;
    other.clear();
}

void ExactPairAccumulator::reserve(std::size_t capacity) {
    samples_.reserve(capacity);
}

void ExactPairAccumulator::clear() noexcept {
    samples_.clear();
    rejected_ = 0;
}

std::size_t ExactPairAccumulator::memory_bytes() const noexcept {
    return sizeof(*this) + samples_.capacity() * sizeof(Sample);
}

RankGridMonitor::RankGridMonitor(Options options)
    : options_(options),
      bins_(std::max<std::uint32_t>(3, options_.grid_bins)) {
    options_.tail_mass = safe_alpha(options_.tail_mass);
    if ((bins_ & 1U) == 0U) {
        ++bins_;
    }
    options_.grid_bins = bins_;

    const std::size_t requested = std::max<std::size_t>(
        options_.calibration_samples, static_cast<std::size_t>(4) * bins_);
    std::size_t multiplier = (requested + bins_ - 1) / bins_;
    if ((multiplier & 1ULL) == 0ULL) {
        ++multiplier;
    }
    calibration_target_ = multiplier * static_cast<std::size_t>(bins_);
    options_.calibration_samples = calibration_target_;
    calibration_.reserve(calibration_target_);
}

AddStatus RankGridMonitor::add(double x, double y, double weight) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        ++rejected_;
        return AddStatus::InvalidCoordinate;
    }
    if (!std::isfinite(weight) || weight < 0.0) {
        ++rejected_;
        return AddStatus::InvalidWeight;
    }

    ++count_;
    max_weight_ = std::max(max_weight_, weight);

    if (!calibrated_) {
        calibration_.push_back(Sample{x, y, weight});
        if (calibration_.size() >= calibration_target_) {
            calibrate();
        }
        return AddStatus::Accepted;
    }

    const std::size_t bx = classify(edges_x_, x);
    const std::size_t by = classify(edges_y_, y);
    grid_[static_cast<std::size_t>(bins_) * bx + by] += weight;
    return AddStatus::Accepted;
}

AddStatus RankGridMonitor::add(const Sample& sample) noexcept {
    return add(sample.x, sample.y, sample.weight);
}

std::size_t RankGridMonitor::classify(const std::vector<double>& edges,
                                      double value) const noexcept {
    return static_cast<std::size_t>(
        std::upper_bound(edges.begin(), edges.end(), value) - edges.begin());
}

void RankGridMonitor::calibrate() {
    const std::size_t count = calibration_.size();
    const std::size_t bins = bins_;
    const std::size_t edge_count = bins - 1;

    std::vector<std::size_t> positions(edge_count);
    const std::size_t paired_edges = edge_count / 2;
    for (std::size_t k = 0; k < paired_edges; ++k) {
        positions[k] = (k + 1) * count / bins;
    }
    for (std::size_t k = 0; k < paired_edges; ++k) {
        positions[edge_count - 1 - k] = count - 1 - positions[k];
    }
    if (edge_count % 2 == 1) {
        positions[edge_count / 2] = (count - 1) / 2;
    }

    std::vector<std::size_t> order_x(count);
    std::vector<std::size_t> order_y(count);
    std::iota(order_x.begin(), order_x.end(), static_cast<std::size_t>(0));
    std::iota(order_y.begin(), order_y.end(), static_cast<std::size_t>(0));
    std::sort(order_x.begin(), order_x.end(), [&](std::size_t left, std::size_t right) {
        const double left_value = calibration_[left].x;
        const double right_value = calibration_[right].x;
        if (left_value != right_value) {
            return left_value < right_value;
        }
        return left < right;
    });
    std::sort(order_y.begin(), order_y.end(), [&](std::size_t left, std::size_t right) {
        const double left_value = calibration_[left].y;
        const double right_value = calibration_[right].y;
        if (left_value != right_value) {
            return left_value < right_value;
        }
        return left < right;
    });

    edges_x_.resize(edge_count);
    edges_y_.resize(edge_count);
    for (std::size_t k = 0; k < edge_count; ++k) {
        edges_x_[k] = calibration_[order_x[positions[k]]].x;
        edges_y_[k] = calibration_[order_y[positions[k]]].y;
    }

    const std::size_t block_size = count / bins;
    std::vector<std::size_t> calibration_bin_x(count);
    std::vector<std::size_t> calibration_bin_y(count);
    for (std::size_t rank = 0; rank < count; ++rank) {
        calibration_bin_x[order_x[rank]] = rank / block_size;
        calibration_bin_y[order_y[rank]] = rank / block_size;
    }

    grid_.assign(bins * bins, 0.0);
    for (std::size_t index = 0; index < calibration_.size(); ++index) {
        const Sample& sample = calibration_[index];
        const std::size_t bx = calibration_bin_x[index];
        const std::size_t by = calibration_bin_y[index];
        grid_[bins * bx + by] += sample.weight;
    }

    std::vector<Sample> empty;
    calibration_.swap(empty);
    calibrated_ = true;
}

std::size_t RankGridMonitor::state_bytes() const noexcept {
    return sizeof(*this) + grid_.capacity() * sizeof(double) +
           edges_x_.capacity() * sizeof(double) +
           edges_y_.capacity() * sizeof(double) +
           calibration_.capacity() * sizeof(Sample);
}

Metrics RankGridMonitor::exact_calibration_metrics() const {
    Metrics result = compute_exact_metrics(calibration_, options_.tail_mass, state_bytes());
    result.observations = count_;
    result.rejected = rejected_;
    return result;
}

Metrics RankGridMonitor::grid_metrics() const {
    const double alpha = safe_alpha(options_.tail_mass);
    Metrics metrics;
    metrics.tail_mass = alpha;
    metrics.observations = count_;
    metrics.rejected = rejected_;
    metrics.state_bytes = state_bytes();
    metrics.has_data = count_ > 0 && max_weight_ > 0.0 && !grid_.empty();
    if (!metrics.has_data) {
        return metrics;
    }

    const std::size_t bins = bins_;
    const double scale = max_weight_;
    std::vector<double> row_mass(bins, 0.0);
    std::vector<double> column_mass(bins, 0.0);
    std::vector<double> row_cell_square(bins, 0.0);
    std::vector<double> column_cell_square(bins, 0.0);

    for (std::size_t b = 0; b < bins; ++b) {
        KahanSum row_sum;
        for (std::size_t c = 0; c < bins; ++c) {
            const double normalized = grid_[bins * b + c] / scale;
            row_sum.add(normalized);
            row_cell_square[b] += normalized * normalized;
        }
        row_mass[b] = row_sum.value();
    }
    for (std::size_t c = 0; c < bins; ++c) {
        KahanSum column_sum;
        for (std::size_t b = 0; b < bins; ++b) {
            const double normalized = grid_[bins * b + c] / scale;
            column_sum.add(normalized);
            column_cell_square[c] += normalized * normalized;
        }
        column_mass[c] = column_sum.value();
    }

    KahanSum total_sum;
    for (double mass : row_mass) {
        total_sum.add(mass);
    }
    const double total_weight = total_sum.value();
    if (!(total_weight > 0.0) || !std::isfinite(total_weight)) {
        return metrics;
    }
    metrics.weight_total = max_weight_ * total_weight;

    std::vector<double> center_x(bins, 0.0);
    std::vector<double> center_y(bins, 0.0);
    std::vector<unsigned char> lower_x(bins, 0);
    std::vector<unsigned char> upper_x(bins, 0);
    std::vector<unsigned char> lower_y(bins, 0);
    std::vector<unsigned char> upper_y(bins, 0);

    auto build_bin_axis = [&](const std::vector<double>& mass,
                              std::vector<double>& center,
                              std::vector<unsigned char>& lower,
                              std::vector<unsigned char>& upper) {
        KahanSum before;
        bool has_lower = false;
        bool has_upper = false;
        std::size_t first_positive = bins;
        std::size_t last_positive = bins;

        for (std::size_t index = 0; index < bins; ++index) {
            const double group_mass = mass[index];
            if (!(group_mass > 0.0)) {
                continue;
            }
            first_positive = std::min(first_positive, index);
            last_positive = index;

            const double midpoint = before.value() + 0.5 * group_mass;
            center[index] = midpoint - 0.5 * total_weight;
            const double fraction = midpoint / total_weight;
            lower[index] = static_cast<unsigned char>(fraction <= alpha);
            upper[index] = static_cast<unsigned char>(fraction >= 1.0 - alpha);
            has_lower = has_lower || static_cast<bool>(lower[index]);
            has_upper = has_upper || static_cast<bool>(upper[index]);
            before.add(group_mass);
        }

        if (!has_lower && first_positive < bins) {
            lower[first_positive] = 1;
        }
        if (!has_upper && last_positive < bins) {
            upper[last_positive] = 1;
        }
    };

    build_bin_axis(row_mass, center_x, lower_x, upper_x);
    build_bin_axis(column_mass, center_y, lower_y, upper_y);

    KahanSum rank_cross;
    KahanSum rank_x_square;
    KahanSum rank_y_square;
    KahanSum lower_x_mass;
    KahanSum lower_y_mass;
    KahanSum lower_joint;
    KahanSum upper_x_mass;
    KahanSum upper_y_mass;
    KahanSum upper_joint;
    KahanSum cell_square_sum;
    KahanSum grid_kendall_numerator;
    KahanSum tie_x;
    KahanSum tie_y;

    for (std::size_t b = 0; b < bins; ++b) {
        for (std::size_t c = 0; c < bins; ++c) {
            const double normalized = grid_[bins * b + c] / scale;
            rank_cross.add(normalized * center_x[b] * center_y[c]);
            cell_square_sum.add(normalized * normalized);

            if (lower_x[b] && lower_y[c]) {
                lower_joint.add(normalized);
            }
            if (upper_x[b] && upper_y[c]) {
                upper_joint.add(normalized);
            }
        }
    }

    for (std::size_t b = 0; b < bins; ++b) {
        rank_x_square.add(row_mass[b] * center_x[b] * center_x[b]);
        tie_x.add(0.5 * (row_mass[b] * row_mass[b] - row_cell_square[b]));
    }
    for (std::size_t c = 0; c < bins; ++c) {
        rank_y_square.add(column_mass[c] * center_y[c] * center_y[c]);
        tie_y.add(0.5 * (column_mass[c] * column_mass[c] - column_cell_square[c]));
    }
    for (std::size_t b = 0; b < bins; ++b) {
        if (lower_x[b]) {
            lower_x_mass.add(row_mass[b]);
        }
        if (upper_x[b]) {
            upper_x_mass.add(row_mass[b]);
        }
    }
    for (std::size_t c = 0; c < bins; ++c) {
        if (lower_y[c]) {
            lower_y_mass.add(column_mass[c]);
        }
        if (upper_y[c]) {
            upper_y_mass.add(column_mass[c]);
        }
    }

    FenwickSum y_prefix(bins);
    KahanSum previous_row_mass;
    for (std::size_t b = 0; b < bins; ++b) {
        for (std::size_t c = 0; c < bins; ++c) {
            const double cell_mass = grid_[bins * b + c] / scale;
            if (!(cell_mass > 0.0)) {
                continue;
            }
            const double lower_y_quadrant = y_prefix.prefix(c);
            const double through_y_quadrant = y_prefix.prefix(c + 1);
            const double higher_y_quadrant =
                previous_row_mass.value() - through_y_quadrant;
            grid_kendall_numerator.add(
                cell_mass * (lower_y_quadrant - higher_y_quadrant));
        }
        for (std::size_t c = 0; c < bins; ++c) {
            const double cell_mass = grid_[bins * b + c] / scale;
            if (cell_mass > 0.0) {
                y_prefix.add(c + 1, cell_mass);
                previous_row_mass.add(cell_mass);
            }
        }
    }

    const double vx = rank_x_square.value();
    const double vy = rank_y_square.value();
    const double cross = rank_cross.value();
    if (vx > 0.0 && vy > 0.0 && std::isfinite(vx) && std::isfinite(vy)) {
        const double denominator = std::sqrt(vx) * std::sqrt(vy);
        if (denominator > 0.0 && std::isfinite(denominator)) {
            metrics.spearman = clamp_symmetric(cross / denominator);
        }
    }

    const double cell_pair_total =
        0.5 * (total_weight * total_weight - cell_square_sum.value());
    const double strict_x = cell_pair_total - tie_x.value();
    const double strict_y = cell_pair_total - tie_y.value();
    const double kendall_denominator =
        std::sqrt(std::max(0.0, strict_x) * std::max(0.0, strict_y));
    if (kendall_denominator > 0.0 && std::isfinite(kendall_denominator)) {
        metrics.kendall_tau_b =
            clamp_symmetric(grid_kendall_numerator.value() / kendall_denominator);
    }

    const double lx = lower_x_mass.value();
    const double ly = lower_y_mass.value();
    const double lj = lower_joint.value();
    const double ux = upper_x_mass.value();
    const double uy = upper_y_mass.value();
    const double uj = upper_joint.value();

    metrics.lower_tail_given_x = lx > 0.0 ? clamp_unit(lj / lx) : 0.0;
    metrics.lower_tail_given_y = ly > 0.0 ? clamp_unit(lj / ly) : 0.0;
    metrics.upper_tail_given_x = ux > 0.0 ? clamp_unit(uj / ux) : 0.0;
    metrics.upper_tail_given_y = uy > 0.0 ? clamp_unit(uj / uy) : 0.0;
    metrics.lower_tail = lx + ly > 0.0 ? clamp_unit(2.0 * lj / (lx + ly)) : 0.0;
    metrics.upper_tail = ux + uy > 0.0 ? clamp_unit(2.0 * uj / (ux + uy)) : 0.0;

    return metrics;
}

Metrics RankGridMonitor::metrics() const {
    if (!calibrated_) {
        return exact_calibration_metrics();
    }
    return grid_metrics();
}

Metrics evaluate_exact(const std::vector<Sample>& samples, double tail_mass) {
    ExactPairAccumulator accumulator(tail_mass);
    accumulator.reserve(samples.size());
    for (const Sample& sample : samples) {
        accumulator.add(sample);
    }
    return accumulator.metrics();
}

}  // namespace gsb
