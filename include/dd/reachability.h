#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "dd/diff.h"
#include "dd/join.h"
#include "dd/trace.h"
#include "dd/types.h"
#include "dd/zset.h"

namespace dd {

struct EdgeDelta {
    int from;
    int to;
    Diff diff;
};

// Recursive reachability over a dynamically changing graph.
//
// Edges live at (epoch, 0).  Every epoch recomputes BFS layers from the roots
// using the cumulative edge trace.  Layered discoveries are emitted at
// (epoch, layer), and a final correction at (epoch, stable_iter) retracts
// stale reachable nodes after edge deletion and inserts newly reachable
// nodes.  Queries at (epoch, stable_iter) therefore equal a batch BFS on the
// graph visible at that epoch.
class ReachabilityEngine {
public:
    using Node = int;
    using Update = Trace<Node, Node>::Update;

    explicit ReachabilityEngine(std::vector<Node> roots)
        : roots_(std::move(roots)) {
        for (const Node root : roots_) {
            roots_set_.insert(root);
        }
    }

    static constexpr std::uint64_t StableIter() {
        return std::numeric_limits<std::uint64_t>::max();
    }

    std::vector<Update> ApplyEdgeBatch(std::uint64_t epoch,
                                      const std::vector<EdgeDelta>& deltas) {
        for (const auto& delta : deltas) {
            edges_.Add(delta.from, delta.to, Timestamp{epoch, 0}, delta.diff);
        }

        const ZSet<Node, Node> visible_edges =
            edges_.Prefix(Timestamp{epoch, StableIter()});

        DifferentialJoin<Node, Node, Node> step;
        for (const auto& edge : visible_edges) {
            if (edge.second > 0) {
                step.AddRight(edge.first.first, edge.first.second,
                              Timestamp{epoch, 0}, edge.second);
            }
        }

        std::set<Node> reached = roots_set_;
        std::set<Node> frontier = roots_set_;
        std::vector<Update> raw;
        for (const Node node : roots_set_) {
            raw.push_back(Update{node, node, Timestamp{epoch, 0}, 1});
        }
        for (const auto& update : raw) {
            output_.Add(update.key, update.value, update.time, update.diff);
        }

        std::uint64_t layer = 1;
        while (!frontier.empty()) {
            ZSet<Node, Node> neighbor_weights;
            for (const Node node : frontier) {
                const auto produced =
                    step.AddLeft(node, node, Timestamp{epoch, layer - 1}, 1);
                for (const auto& update : produced) {
                    // update.value is (source, destination).
                    ZSetAdd(neighbor_weights, update.value.second,
                            update.value.second, update.diff);
                }
            }

            const ZSet<Node, Node> neighbors =
                ZSetDistinct(neighbor_weights);
            std::set<Node> next;
            for (const auto& neighbor : neighbors) {
                if (neighbor.second > 0 &&
                    reached.find(neighbor.first.first) == reached.end()) {
                    next.insert(neighbor.first.first);
                }
            }
            if (next.empty()) {
                break;
            }
            for (const Node node : next) {
                reached.insert(node);
                const Update update{node, node, Timestamp{epoch, layer}, 1};
                raw.push_back(update);
                output_.Add(update.key, update.value, update.time, update.diff);
            }
            frontier = std::move(next);
            ++layer;
        }

        std::map<Node, Diff> current =
            OutputWeights(Timestamp{epoch, StableIter()});
        std::map<Node, Diff> desired;
        for (const Node node : reached) {
            desired.emplace(node, 1);
        }
        for (const auto& item : desired) {
            const auto position = current.find(item.first);
            const Diff old = position == current.end() ? 0 : position->second;
            const Diff correction = SubDiff(item.second, old);
            if (correction != 0) {
                const Update update{item.first, item.first,
                                    Timestamp{epoch, StableIter()}, correction};
                raw.push_back(update);
                output_.Add(update.key, update.value, update.time, update.diff);
            }
        }
        for (const auto& item : current) {
            if (desired.find(item.first) == desired.end()) {
                const Update update{item.first, item.first,
                                    Timestamp{epoch, StableIter()},
                                    SubDiff(0, item.second)};
                raw.push_back(update);
                output_.Add(update.key, update.value, update.time, update.diff);
            }
        }

        current_reachable_ = std::move(reached);
        return ConsolidateUpdates(std::move(raw));
    }

    const std::set<Node>& CurrentReachable() const noexcept {
        return current_reachable_;
    }

    std::set<Node> ReachableAt(std::uint64_t epoch,
                               std::uint64_t iter) const {
        std::set<Node> result;
        const std::map<Node, Diff> weights =
            OutputWeights(Timestamp{epoch, iter});
        for (const auto& item : weights) {
            if (item.second > 0) {
                result.insert(item.first);
            }
        }
        return result;
    }

    std::set<Node> ReachableAtStable(std::uint64_t epoch) const {
        return ReachableAt(epoch, StableIter());
    }

    const Trace<Node, Node>& EdgeTrace() const noexcept { return edges_; }
    const Trace<Node, Node>& OutputTrace() const noexcept { return output_; }

private:
    std::map<Node, Diff> OutputWeights(const Timestamp& time) const {
        const ZSet<Node, Node> prefix = output_.Prefix(time);
        std::map<Node, Diff> weights;
        for (const auto& item : prefix) {
            const auto position = weights.find(item.first.first);
            const Diff old =
                position == weights.end() ? 0 : position->second;
            const Diff total = AddDiff(old, item.second);
            if (total == 0) {
                if (position != weights.end()) {
                    weights.erase(position);
                }
            } else if (position == weights.end()) {
                weights.emplace(item.first.first, total);
            } else {
                position->second = total;
            }
        }
        return weights;
    }

    std::vector<Node> roots_;
    std::set<Node> roots_set_;
    std::set<Node> current_reachable_;
    Trace<Node, Node> edges_;
    Trace<Node, Node> output_;
};

}  // namespace dd
