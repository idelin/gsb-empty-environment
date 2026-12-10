#include "weighted_kcenter.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <queue>
#include <string>

namespace weighted_kcenter {
namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr std::uint32_t kNoSlot = std::numeric_limits<std::uint32_t>::max();

struct Neighbor {
    double weighted_distance = kInfinity;
    double geometric_distance = kInfinity;
    std::uint32_t slot = kNoSlot;
};

inline bool neighbor_less(const Neighbor& lhs, const Neighbor& rhs) noexcept {
    if (lhs.weighted_distance != rhs.weighted_distance) {
        return lhs.weighted_distance < rhs.weighted_distance;
    }
    if (lhs.geometric_distance != rhs.geometric_distance) {
        return lhs.geometric_distance < rhs.geometric_distance;
    }
    return lhs.slot < rhs.slot;
}

inline bool neighbor_less(double weighted_distance,
                          double geometric_distance,
                          std::uint32_t slot,
                          const Neighbor& rhs) noexcept {
    if (weighted_distance != rhs.weighted_distance) {
        return weighted_distance < rhs.weighted_distance;
    }
    if (geometric_distance != rhs.geometric_distance) {
        return geometric_distance < rhs.geometric_distance;
    }
    return slot < rhs.slot;
}

inline double distance_squared(const double* lhs,
                               const double* rhs,
                               std::size_t dimensions) noexcept {
    if (dimensions == 16) {
        double dx0 = lhs[0] - rhs[0];
        double dx1 = lhs[1] - rhs[1];
        double dx2 = lhs[2] - rhs[2];
        double dx3 = lhs[3] - rhs[3];
        double dx4 = lhs[4] - rhs[4];
        double dx5 = lhs[5] - rhs[5];
        double dx6 = lhs[6] - rhs[6];
        double dx7 = lhs[7] - rhs[7];
        double dx8 = lhs[8] - rhs[8];
        double dx9 = lhs[9] - rhs[9];
        double dx10 = lhs[10] - rhs[10];
        double dx11 = lhs[11] - rhs[11];
        double dx12 = lhs[12] - rhs[12];
        double dx13 = lhs[13] - rhs[13];
        double dx14 = lhs[14] - rhs[14];
        double dx15 = lhs[15] - rhs[15];

        double sum = dx0 * dx0 + dx1 * dx1;
        sum += dx2 * dx2 + dx3 * dx3;
        sum += dx4 * dx4 + dx5 * dx5;
        sum += dx6 * dx6 + dx7 * dx7;
        sum += dx8 * dx8 + dx9 * dx9;
        sum += dx10 * dx10 + dx11 * dx11;
        sum += dx12 * dx12 + dx13 * dx13;
        sum += dx14 * dx14 + dx15 * dx15;
        return sum;
    }

    double sum = 0.0;
    for (std::size_t j = 0; j < dimensions; ++j) {
        double delta = lhs[j] - rhs[j];
        sum += delta * delta;
    }
    return sum;
}

void validate_arguments(const double* point_data,
                        std::size_t point_count,
                        std::size_t dimensions,
                        const double* weights,
                        const Config& config) {
    if (point_count == 0) {
        throw validation_error("point_count must be greater than zero");
    }
    if (dimensions == 0) {
        throw validation_error("dimensions must be greater than zero");
    }
    if (point_data == nullptr) {
        throw validation_error("point_data must not be null");
    }
    if (weights == nullptr) {
        throw validation_error("weights must not be null");
    }
    if (point_count > std::numeric_limits<std::uint32_t>::max()) {
        throw validation_error("point_count exceeds the 32-bit index limit");
    }
    if (dimensions > std::numeric_limits<std::size_t>::max() / point_count) {
        throw validation_error("point_count * dimensions overflows size_t");
    }
    if (config.center_count == 0) {
        throw validation_error("center_count must be greater than zero");
    }
    if (config.center_count > point_count) {
        throw validation_error("center_count must not exceed point_count");
    }
}

struct ScoredSample {
    double weighted_distance = 0.0;
    double geometric_distance = 0.0;
    std::uint32_t index = 0;
};

struct Candidate {
    std::uint32_t slot = 0;
    std::uint32_t point = 0;
};

class Solver {
public:
    Solver(std::size_t point_count,
           std::size_t dimensions,
           const Config& config)
        : point_count_(point_count),
          dimensions_(dimensions),
          config_(config),
          points_(point_count * dimensions),
          normalized_weights_(point_count),
          first_(point_count),
          second_(point_count),
          third_(point_count),
          selected_(point_count, 0) {}

    Result run(const double* point_data, const double* weights) {
        validate_and_normalize(point_data, weights);
        choose_centers();
        refine_centers();
        return make_result();
    }

private:
    void validate_and_normalize(const double* point_data, const double* weights) {
        std::vector<double> all_minimum(dimensions_, kInfinity);
        std::vector<double> all_maximum(dimensions_, -kInfinity);
        std::vector<double> positive_minimum(dimensions_, kInfinity);
        std::vector<double> positive_maximum(dimensions_, -kInfinity);

        double maximum_weight = 0.0;
        std::size_t positive_weights = 0;

        for (std::size_t i = 0; i < point_count_; ++i) {
            const double* point = point_data + i * dimensions_;
            for (std::size_t j = 0; j < dimensions_; ++j) {
                const double value = point[j];
                if (!std::isfinite(value)) {
                    throw validation_error(
                        "point coordinate is not finite at sample " +
                        std::to_string(i) + ", dimension " + std::to_string(j));
                }
                all_minimum[j] = std::min(all_minimum[j], value);
                all_maximum[j] = std::max(all_maximum[j], value);
            }

            const double weight = weights[i];
            if (!std::isfinite(weight) || weight < 0.0) {
                throw validation_error(
                    "weight must be finite and non-negative at sample " +
                    std::to_string(i));
            }
            if (weight > 0.0) {
                ++positive_weights;
                for (std::size_t j = 0; j < dimensions_; ++j) {
                    positive_minimum[j] =
                        std::min(positive_minimum[j], point[j]);
                    positive_maximum[j] =
                        std::max(positive_maximum[j], point[j]);
                }
            }
            maximum_weight = std::max(maximum_weight, weight);
        }

        positive_weights_ = positive_weights;
        maximum_weight_ = maximum_weight;

        const std::vector<double>& minimum =
            positive_weights != 0 ? positive_minimum : all_minimum;
        const std::vector<double>& maximum =
            positive_weights != 0 ? positive_maximum : all_maximum;
        std::vector<double> origin(dimensions_, 0.0);
        double coordinate_scale = 0.0;
        for (std::size_t j = 0; j < dimensions_; ++j) {
            origin[j] = 0.5 * minimum[j] + 0.5 * maximum[j];
            const double low_delta = minimum[j] - origin[j];
            const double high_delta = maximum[j] - origin[j];
            coordinate_scale =
                std::max(coordinate_scale,
                         std::max(std::abs(low_delta), std::abs(high_delta)));
        }
        coordinate_scale_ = coordinate_scale;

        for (std::size_t i = 0; i < point_count_; ++i) {
            const double* source = point_data + i * dimensions_;
            double* destination = points_.data() + i * dimensions_;
            for (std::size_t j = 0; j < dimensions_; ++j) {
                destination[j] =
                    coordinate_scale > 0.0
                        ? (source[j] - origin[j]) / coordinate_scale
                        : 0.0;
            }
            normalized_weights_[i] =
                maximum_weight > 0.0 ? weights[i] / maximum_weight : 0.0;
        }
    }

    std::size_t weighted_center_limit() const {
        if (positive_weights_ == 0) {
            return config_.center_count;
        }
        return std::min(config_.center_count, positive_weights_);
    }

    std::uint32_t choose_initial_sample(bool weighted_mode) const {
        double centroid_x = 0.0;
        double centroid_weight = 0.0;
        for (std::size_t i = 0; i < point_count_; ++i) {
            double membership =
                weighted_mode ? normalized_weights_[i] : 1.0;
            if (!(membership > 0.0)) {
                continue;
            }
            centroid_weight += membership;
            const double* point = points_.data() + i * dimensions_;
            for (std::size_t j = 0; j < dimensions_; ++j) {
                centroid_x += membership * point[j];
            }
        }

        const double center_of_mass_x = centroid_x / centroid_weight;
        std::uint32_t best_index = 0;
        double best_score = -1.0;

        for (std::size_t i = 0; i < point_count_; ++i) {
            if (weighted_mode && !(normalized_weights_[i] > 0.0)) {
                continue;
            }
            const double* point = points_.data() + i * dimensions_;
            double distance_squared_sum = 0.0;
            for (std::size_t j = 0; j < dimensions_; ++j) {
                const double delta =
                    point[j] - center_of_mass_x;
                distance_squared_sum += delta * delta;
            }
            const double geometric_distance =
                std::sqrt(distance_squared_sum);
            const double score =
                weighted_mode
                    ? normalized_weights_[i] * geometric_distance
                    : geometric_distance;
            const auto index = static_cast<std::uint32_t>(i);
            if (score > best_score ||
                (score == best_score && index < best_index)) {
                best_score = score;
                best_index = index;
            }
        }
        return best_index;
    }

    std::uint32_t choose_max_weight_sample() const {
        std::uint32_t best_index = kNoSlot;
        double best_weight = -1.0;
        for (std::size_t i = 0; i < point_count_; ++i) {
            const double weight = normalized_weights_[i];
            if (!(weight > 0.0)) {
                continue;
            }
            const auto index = static_cast<std::uint32_t>(i);
            if (weight > best_weight ||
                (weight == best_weight &&
                 (best_index == kNoSlot || index < best_index))) {
                best_weight = weight;
                best_index = index;
            }
        }
        return best_index;
    }

    std::uint32_t choose_next_sample(bool weighted_mode) const {
        std::uint32_t best_index = kNoSlot;
        double best_score = -1.0;

        for (std::size_t i = 0; i < point_count_; ++i) {
            const auto index = static_cast<std::uint32_t>(i);
            if (selected_[i] != 0 ||
                (weighted_mode && !(normalized_weights_[i] > 0.0))) {
                continue;
            }
            const double score = weighted_mode
                                     ? first_[i].weighted_distance
                                     : first_[i].geometric_distance;
            if (best_index == kNoSlot || score > best_score ||
                (score == best_score && index < best_index)) {
                best_score = score;
                best_index = index;
            }
        }
        return best_index;
    }

    void add_center(std::uint32_t slot, std::uint32_t center_point) {
        const double* center = points_.data() +
                               static_cast<std::size_t>(center_point) *
                                   dimensions_;
        for (std::size_t i = 0; i < point_count_; ++i) {
            const double* point = points_.data() + i * dimensions_;
            const double geometric_distance =
                std::sqrt(distance_squared(point, center, dimensions_));
            const double weighted_distance =
                normalized_weights_[i] == 0.0
                    ? 0.0
                    : normalized_weights_[i] * geometric_distance;

            if (neighbor_less(weighted_distance,
                              geometric_distance,
                              slot,
                              first_[i])) {
                third_[i] = second_[i];
                second_[i] = first_[i];
                first_[i] = Neighbor{weighted_distance,
                                     geometric_distance,
                                     slot};
            } else if (neighbor_less(weighted_distance,
                                     geometric_distance,
                                     slot,
                                     second_[i])) {
                third_[i] = second_[i];
                second_[i] = Neighbor{weighted_distance,
                                      geometric_distance,
                                      slot};
            } else if (neighbor_less(weighted_distance,
                                     geometric_distance,
                                     slot,
                                     third_[i])) {
                third_[i] = Neighbor{weighted_distance,
                                     geometric_distance,
                                     slot};
            }
        }
    }

    void reset_center_state() {
        centers_.clear();
        std::fill(first_.begin(), first_.end(), Neighbor{});
        std::fill(second_.begin(), second_.end(), Neighbor{});
        std::fill(third_.begin(), third_.end(), Neighbor{});
        std::fill(selected_.begin(), selected_.end(), 0);
    }

    void build_centers_from(std::uint32_t first_point, bool weighted_mode) {
        if (first_point == kNoSlot) {
            return;
        }
        const std::size_t limit =
            weighted_mode ? weighted_center_limit() : config_.center_count;

        centers_.push_back(first_point);
        selected_[first_point] = 1;
        add_center(0, first_point);

        while (centers_.size() < limit) {
            const std::uint32_t next = choose_next_sample(weighted_mode);
            if (next == kNoSlot) {
                break;
            }
            const auto slot = static_cast<std::uint32_t>(centers_.size());
            centers_.push_back(next);
            selected_[next] = 1;
            add_center(slot, next);
        }

        // Zero-weight samples are needed only when there are fewer positive
        // samples than requested centers. They cannot improve the weighted
        // objective, so deterministic index order is sufficient.
        while (centers_.size() < config_.center_count) {
            std::uint32_t next = kNoSlot;
            for (std::size_t i = 0; i < point_count_; ++i) {
                if (selected_[i] == 0) {
                    next = static_cast<std::uint32_t>(i);
                    break;
                }
            }
            if (next == kNoSlot) {
                break;
            }
            const auto slot = static_cast<std::uint32_t>(centers_.size());
            centers_.push_back(next);
            selected_[next] = 1;
            add_center(slot, next);
        }
    }

    void choose_centers() {
        centers_.reserve(config_.center_count);
        const bool weighted_mode = positive_weights_ != 0;
        if (!weighted_mode) {
            reset_center_state();
            build_centers_from(choose_initial_sample(false), false);
            return;
        }

        std::vector<std::uint32_t> starts;
        starts.reserve(3);
        const auto add_start = [&starts](std::uint32_t sample) {
            if (sample != kNoSlot &&
                std::find(starts.begin(), starts.end(), sample) ==
                    starts.end()) {
                starts.push_back(sample);
            }
        };
        add_start(choose_initial_sample(true));
        if (config_.start_count > 1) {
            add_start(choose_max_weight_sample());
        }
        if (config_.start_count > 2) {
            for (std::size_t i = 0; i < point_count_; ++i) {
                if (normalized_weights_[i] > 0.0) {
                    add_start(static_cast<std::uint32_t>(i));
                    break;
                }
            }
        }

        double best_objective = kInfinity;
        std::vector<std::uint32_t> best_centers;
        std::vector<Neighbor> best_first;
        std::vector<Neighbor> best_second;
        std::vector<Neighbor> best_third;

        for (std::uint32_t start : starts) {
            reset_center_state();
            build_centers_from(start, true);
            const double objective = current_objective();
            if (objective < best_objective) {
                best_objective = objective;
                best_centers = centers_;
                best_first = first_;
                best_second = second_;
                best_third = third_;
            }
        }

        reset_center_state();
        centers_ = std::move(best_centers);
        first_ = std::move(best_first);
        second_ = std::move(best_second);
        third_ = std::move(best_third);
        for (std::uint32_t center : centers_) {
            selected_[center] = 1;
        }
    }

    double current_objective() const {
        double objective = 0.0;
        for (std::size_t i = 0; i < point_count_; ++i) {
            objective = std::max(objective, first_[i].weighted_distance);
        }
        return objective;
    }

    double evaluate_swap(std::uint32_t removed_slot,
                         std::uint32_t new_point) const {
        const double* center = points_.data() +
                               static_cast<std::size_t>(new_point) *
                                   dimensions_;
        double objective = 0.0;

        for (std::size_t i = 0; i < point_count_; ++i) {
            const double* point = points_.data() + i * dimensions_;
            const double geometric_distance =
                std::sqrt(distance_squared(point, center, dimensions_));
            const double weighted_distance =
                normalized_weights_[i] == 0.0
                    ? 0.0
                    : normalized_weights_[i] * geometric_distance;

            double best_distance =
                first_[i].slot == removed_slot
                    ? second_[i].weighted_distance
                    : first_[i].weighted_distance;
            best_distance = std::min(best_distance, weighted_distance);
            objective = std::max(objective, best_distance);
        }
        return objective;
    }

    void replace_center(std::uint32_t slot, std::uint32_t new_point) {
        const double* center = points_.data() +
                               static_cast<std::size_t>(new_point) *
                                   dimensions_;

        for (std::size_t i = 0; i < point_count_; ++i) {
            const double* point = points_.data() + i * dimensions_;
            const double geometric_distance =
                std::sqrt(distance_squared(point, center, dimensions_));
            const Neighbor replacement{
                normalized_weights_[i] == 0.0
                    ? 0.0
                    : normalized_weights_[i] * geometric_distance,
                geometric_distance,
                slot};

            Neighbor retained[4] = {};
            std::size_t count = 0;
            const Neighbor existing[3] = {
                first_[i], second_[i], third_[i]};
            for (const Neighbor& candidate : existing) {
                if (candidate.slot != kNoSlot && candidate.slot != slot) {
                    retained[count++] = candidate;
                }
            }
            retained[count++] = replacement;

            std::sort(std::begin(retained),
                      std::begin(retained) +
                          static_cast<std::ptrdiff_t>(count),
                      [](const Neighbor& lhs, const Neighbor& rhs) {
                          return neighbor_less(lhs, rhs);
                      });

            first_[i] = retained[0];
            second_[i] =
                count > 1 ? retained[1] : Neighbor{};
            third_[i] =
                count > 2 ? retained[2] : Neighbor{};
        }
    }

    void refine_centers() {
        if (!config_.refine || config_.refinement_rounds == 0 ||
            config_.refinement_candidates == 0 ||
            config_.center_count <= 1 || maximum_weight_ == 0.0) {
            return;
        }

        const std::size_t candidate_limit =
            std::min(config_.refinement_candidates, point_count_);

        for (std::size_t round = 0; round < config_.refinement_rounds; ++round) {
            const double objective = current_objective();
            if (!(objective > 0.0)) {
                break;
            }

            const auto less_bad = [](const ScoredSample& lhs,
                                     const ScoredSample& rhs) {
                if (lhs.weighted_distance != rhs.weighted_distance) {
                    return lhs.weighted_distance < rhs.weighted_distance;
                }
                if (lhs.geometric_distance != rhs.geometric_distance) {
                    return lhs.geometric_distance < rhs.geometric_distance;
                }
                return lhs.index > rhs.index;
            };
            std::priority_queue<ScoredSample,
                                std::vector<ScoredSample>,
                                decltype(less_bad)>
                bottleneck(less_bad);
            std::vector<double> cluster_radius(centers_.size(), 0.0);

            for (std::size_t i = 0; i < point_count_; ++i) {
                if (!(normalized_weights_[i] > 0.0)) {
                    continue;
                }
                const std::uint32_t slot = first_[i].slot;
                if (slot < cluster_radius.size()) {
                    cluster_radius[slot] =
                        std::max(cluster_radius[slot],
                                 first_[i].weighted_distance);
                }
                ScoredSample scored{
                    first_[i].weighted_distance,
                    first_[i].geometric_distance,
                    static_cast<std::uint32_t>(i)};
                if (bottleneck.size() < candidate_limit) {
                    bottleneck.push(scored);
                } else if (less_bad(scored, bottleneck.top())) {
                    bottleneck.pop();
                    bottleneck.push(scored);
                }
            }

            std::vector<ScoredSample> ranked;
            ranked.reserve(bottleneck.size());
            while (!bottleneck.empty()) {
                ranked.push_back(bottleneck.top());
                bottleneck.pop();
            }
            std::sort(ranked.begin(),
                      ranked.end(),
                      [](const ScoredSample& lhs, const ScoredSample& rhs) {
                          if (lhs.weighted_distance != rhs.weighted_distance) {
                              return lhs.weighted_distance >
                                     rhs.weighted_distance;
                          }
                          if (lhs.geometric_distance !=
                              rhs.geometric_distance) {
                              return lhs.geometric_distance >
                                     rhs.geometric_distance;
                          }
                          return lhs.index < rhs.index;
                      });

            std::vector<Candidate> candidates;
            candidates.reserve(ranked.size() + 4);
            const auto append_candidate =
                [&candidates](std::uint32_t slot, std::uint32_t point) {
                    for (const Candidate& existing : candidates) {
                        if (existing.point == point) {
                            return;
                        }
                    }
                    candidates.push_back(Candidate{slot, point});
                };
            for (const ScoredSample& scored : ranked) {
                const std::size_t sample = scored.index;
                if (selected_[sample] != 0 ||
                    !(normalized_weights_[sample] > 0.0)) {
                    continue;
                }
                const std::uint32_t slot = first_[sample].slot;
                if (slot == kNoSlot || slot >= centers_.size()) {
                    continue;
                }
                append_candidate(slot, scored.index);
            }

            // Farthest-first centers often sit on a cluster boundary. Also try
            // the unselected sample nearest the weighted centroid of each of
            // the worst clusters; a swap is accepted only if it lowers the
            // global bottleneck objective.
            std::vector<std::uint32_t> worst_slots(centers_.size());
            for (std::size_t slot = 0; slot < centers_.size(); ++slot) {
                worst_slots[slot] =
                    static_cast<std::uint32_t>(slot);
            }
            const std::size_t central_slots =
                std::min<std::size_t>(4, centers_.size());
            std::partial_sort(
                worst_slots.begin(),
                worst_slots.begin() +
                    static_cast<std::ptrdiff_t>(central_slots),
                worst_slots.end(),
                [&cluster_radius](std::uint32_t lhs, std::uint32_t rhs) {
                    if (cluster_radius[lhs] != cluster_radius[rhs]) {
                        return cluster_radius[lhs] > cluster_radius[rhs];
                    }
                    return lhs < rhs;
                });

            std::vector<std::int32_t> top_index(centers_.size(), -1);
            for (std::size_t rank = 0; rank < central_slots; ++rank) {
                top_index[worst_slots[rank]] =
                    static_cast<std::int32_t>(rank);
            }

            std::vector<double> centroid(
                central_slots * dimensions_, 0.0);
            std::vector<double> centroid_weight(central_slots, 0.0);
            for (std::size_t i = 0; i < point_count_; ++i) {
                if (!(normalized_weights_[i] > 0.0)) {
                    continue;
                }
                const std::uint32_t slot = first_[i].slot;
                if (slot >= top_index.size() || top_index[slot] < 0) {
                    continue;
                }
                const std::size_t rank =
                    static_cast<std::size_t>(top_index[slot]);
                const double weight = normalized_weights_[i];
                centroid_weight[rank] += weight;
                const double* point = points_.data() + i * dimensions_;
                for (std::size_t j = 0; j < dimensions_; ++j) {
                    centroid[rank * dimensions_ + j] += weight * point[j];
                }
            }

            std::vector<double> best_centroid_distance(
                central_slots, kInfinity);
            std::vector<std::uint32_t> best_centroid_sample(
                central_slots, kNoSlot);
            for (std::size_t i = 0; i < point_count_; ++i) {
                if (selected_[i] != 0 ||
                    !(normalized_weights_[i] > 0.0)) {
                    continue;
                }
                const std::uint32_t slot = first_[i].slot;
                if (slot >= top_index.size() || top_index[slot] < 0) {
                    continue;
                }
                const std::size_t rank =
                    static_cast<std::size_t>(top_index[slot]);
                if (!(centroid_weight[rank] > 0.0)) {
                    continue;
                }
                const double* point = points_.data() + i * dimensions_;
                double distance = 0.0;
                for (std::size_t j = 0; j < dimensions_; ++j) {
                    const double delta =
                        point[j] -
                        centroid[rank * dimensions_ + j] /
                            centroid_weight[rank];
                    distance += delta * delta;
                }
                const auto sample = static_cast<std::uint32_t>(i);
                if (distance < best_centroid_distance[rank] ||
                    (distance == best_centroid_distance[rank] &&
                     sample < best_centroid_sample[rank])) {
                    best_centroid_distance[rank] = distance;
                    best_centroid_sample[rank] = sample;
                }
            }
            for (std::size_t rank = 0; rank < central_slots; ++rank) {
                if (best_centroid_sample[rank] != kNoSlot) {
                    append_candidate(worst_slots[rank],
                                     best_centroid_sample[rank]);
                }
            }

            double best_objective = objective;
            Candidate best_candidate{};
            bool found = false;

            for (const Candidate& candidate : candidates) {
                const double candidate_objective =
                    evaluate_swap(candidate.slot, candidate.point);
                if (candidate_objective < best_objective) {
                    best_objective = candidate_objective;
                    best_candidate = candidate;
                    found = true;
                }
            }

            if (!found) {
                break;
            }

            const std::uint32_t old_point = centers_[best_candidate.slot];
            selected_[old_point] = 0;
            selected_[best_candidate.point] = 1;
            replace_center(best_candidate.slot, best_candidate.point);
            centers_[best_candidate.slot] = best_candidate.point;
            ++refinement_steps_;
        }
    }

    Result make_result() const {
        Result result;
        result.center_indices = centers_;
        result.assignments.resize(point_count_);
        result.cluster_weighted_radii.assign(centers_.size(), 0.0);

        double maximum_objective = 0.0;
        double maximum_radius = 0.0;

        for (std::size_t i = 0; i < point_count_; ++i) {
            const std::uint32_t slot = first_[i].slot;
            if (slot == kNoSlot || slot >= centers_.size()) {
                throw std::logic_error("internal error: unassigned sample");
            }
            result.assignments[i] = slot;

            const long double original_weight =
                static_cast<long double>(normalized_weights_[i]) *
                static_cast<long double>(maximum_weight_);
            const long double weighted_radius =
                normalized_weights_[i] == 0.0
                    ? 0.0L
                    : original_weight *
                          static_cast<long double>(
                              first_[i].geometric_distance) *
                          static_cast<long double>(coordinate_scale_);
            const long double geometric_radius =
                static_cast<long double>(coordinate_scale_) *
                static_cast<long double>(first_[i].geometric_distance);

            const double weighted_radius_double =
                static_cast<double>(weighted_radius);
            const double geometric_radius_double =
                static_cast<double>(geometric_radius);

            if (weighted_radius_double >
                result.cluster_weighted_radii[slot]) {
                result.cluster_weighted_radii[slot] =
                    weighted_radius_double;
            }
            maximum_objective =
                std::max(maximum_objective, weighted_radius_double);
            maximum_radius =
                std::max(maximum_radius, geometric_radius_double);
        }

        result.maximum_weighted_radius = maximum_objective;
        result.maximum_radius = maximum_radius;
        result.refinement_steps = refinement_steps_;
        return result;
    }

    std::size_t point_count_;
    std::size_t dimensions_;
    Config config_;

    std::vector<double> points_;
    std::vector<double> normalized_weights_;
    std::vector<Neighbor> first_;
    std::vector<Neighbor> second_;
    std::vector<Neighbor> third_;
    std::vector<std::uint8_t> selected_;
    std::vector<std::uint32_t> centers_;

    double maximum_weight_ = 0.0;
    double coordinate_scale_ = 0.0;
    std::size_t positive_weights_ = 0;
    std::size_t refinement_steps_ = 0;
};

}  // namespace

Result compress(const double* point_data,
                std::size_t point_count,
                std::size_t dimensions,
                const double* weights,
                const Config& config) {
    validate_arguments(
        point_data, point_count, dimensions, weights, config);
    Solver solver(point_count, dimensions, config);
    return solver.run(point_data, weights);
}

Result compress(std::span<const double> points,
                std::size_t point_count,
                std::size_t dimensions,
                std::span<const double> weights,
                const Config& config) {
    if (dimensions != 0 &&
        point_count > std::numeric_limits<std::size_t>::max() / dimensions) {
        throw validation_error("point_count * dimensions overflows size_t");
    }
    const std::size_t required_values = point_count * dimensions;
    if (points.size() < required_values) {
        throw validation_error("points span is too small");
    }
    if (weights.size() < point_count) {
        throw validation_error("weights span is too small");
    }
    return compress(
        points.data(), point_count, dimensions, weights.data(), config);
}

}  // namespace weighted_kcenter
