#ifndef POSET_COVER_POSET_COVER_HPP
#define POSET_COVER_POSET_COVER_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace poset_cover {

enum class Status {
    Success = 0,
    InvalidVertex = 1,
    CyclicGraph = 2,
};

struct Result {
    Status status = Status::Success;
    std::vector<std::vector<int>> chains;
    std::vector<int> antichain;
};

namespace detail {

inline bool fits_int(std::size_t value) noexcept {
    return value <= static_cast<std::size_t>(std::numeric_limits<int>::max());
}

} // namespace detail

inline Result solve(int vertex_count, const std::vector<std::pair<int, int>>& input_edges) {
    Result result;

    if (vertex_count < 0 || !detail::fits_int(input_edges.size())) {
        result.status = Status::InvalidVertex;
        return result;
    }

    for (const auto& [from, to] : input_edges) {
        if (from < 0 || from >= vertex_count || to < 0 || to >= vertex_count) {
            result.status = Status::InvalidVertex;
            return result;
        }
    }

    std::vector<std::pair<int, int>> edges = input_edges;
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());

    const int n = vertex_count;
    std::vector<std::vector<int>> adjacency(static_cast<std::size_t>(n));
    std::vector<int> in_degree(static_cast<std::size_t>(n), 0);

    for (const auto& [from, to] : edges) {
        adjacency[static_cast<std::size_t>(from)].push_back(to);
        ++in_degree[static_cast<std::size_t>(to)];
    }

    std::vector<int> topological_order;
    topological_order.reserve(static_cast<std::size_t>(n));
    std::queue<int> ready;

    for (int vertex = 0; vertex < n; ++vertex) {
        if (in_degree[static_cast<std::size_t>(vertex)] == 0) {
            ready.push(vertex);
        }
    }

    while (!ready.empty()) {
        int vertex = ready.front();
        ready.pop();
        topological_order.push_back(vertex);

        for (int next : adjacency[static_cast<std::size_t>(vertex)]) {
            if (--in_degree[static_cast<std::size_t>(next)] == 0) {
                ready.push(next);
            }
        }
    }

    if (static_cast<int>(topological_order.size()) != n) {
        result.status = Status::CyclicGraph;
        return result;
    }

    std::vector<int> topological_index(static_cast<std::size_t>(n), -1);
    for (int index = 0; index < n; ++index) {
        topological_index[static_cast<std::size_t>(topological_order[static_cast<std::size_t>(index)])] =
            index;
    }

    std::vector<int> reach_min(static_cast<std::size_t>(n));
    std::vector<int> reach_max(static_cast<std::size_t>(n));
    for (int index = 0; index < n; ++index) {
        int vertex = topological_order[static_cast<std::size_t>(index)];
        reach_min[static_cast<std::size_t>(vertex)] = index;
        reach_max[static_cast<std::size_t>(vertex)] = index;
    }

    for (int index = n - 1; index >= 0; --index) {
        int vertex = topological_order[static_cast<std::size_t>(index)];
        for (int next : adjacency[static_cast<std::size_t>(vertex)]) {
            reach_min[static_cast<std::size_t>(vertex)] =
                std::min(reach_min[static_cast<std::size_t>(vertex)],
                         reach_min[static_cast<std::size_t>(next)]);
            reach_max[static_cast<std::size_t>(vertex)] =
                std::max(reach_max[static_cast<std::size_t>(vertex)],
                         reach_max[static_cast<std::size_t>(next)]);
        }
    }

    std::vector<int> match_right(static_cast<std::size_t>(n), -1);
    std::vector<int> match_left(static_cast<std::size_t>(n), -1);
    std::vector<int> left_distance(static_cast<std::size_t>(n), -1);
    std::vector<int> right_distance(static_cast<std::size_t>(n), -1);
    std::vector<int> dead_token(static_cast<std::size_t>(n), 0);
    std::vector<int> traversal_seen(static_cast<std::size_t>(n), 0);
    std::vector<int> traversal_stack;
    traversal_stack.reserve(static_cast<std::size_t>(n));
    std::vector<int> level_queue;
    level_queue.reserve(static_cast<std::size_t>(n));
    std::vector<int> next_level;
    next_level.reserve(static_cast<std::size_t>(n));
    struct KuhnFrame {
        int left;
        int chosen_right;
        int entering_right;
    };
    std::vector<KuhnFrame> call_stack;
    call_stack.reserve(static_cast<std::size_t>(n));
    int traversal_token = 0;
    int dead_phase = 0;

    while (true) {
        std::fill(left_distance.begin(), left_distance.end(), -1);
        std::fill(right_distance.begin(), right_distance.end(), -1);
        level_queue.clear();

        for (int vertex : topological_order) {
            if (match_left[static_cast<std::size_t>(vertex)] == -1) {
                left_distance[static_cast<std::size_t>(vertex)] = 0;
                level_queue.push_back(vertex);
            }
        }

        int shortest_augmenting_distance = -1;
        int current_distance = 0;

        while (!level_queue.empty() && shortest_augmenting_distance == -1) {
            next_level.clear();
            for (int source : level_queue) {
                ++traversal_token;
                traversal_stack.clear();
                traversal_stack.push_back(source);
                traversal_seen[static_cast<std::size_t>(source)] = traversal_token;

                while (!traversal_stack.empty() && shortest_augmenting_distance == -1) {
                    int reached = traversal_stack.back();
                    traversal_stack.pop_back();

                    for (int right : adjacency[static_cast<std::size_t>(reached)]) {
                        if (traversal_seen[static_cast<std::size_t>(right)] ==
                            traversal_token) {
                            continue;
                        }

                        int right_index = topological_index[static_cast<std::size_t>(right)];
                        if (right_index < reach_min[static_cast<std::size_t>(source)] ||
                            right_index > reach_max[static_cast<std::size_t>(source)]) {
                            continue;
                        }

                        traversal_seen[static_cast<std::size_t>(right)] = traversal_token;
                        traversal_stack.push_back(right);

                        if (right_distance[static_cast<std::size_t>(right)] != -1) {
                            continue;
                        }

                        right_distance[static_cast<std::size_t>(right)] = current_distance + 1;
                        int next_left = match_right[static_cast<std::size_t>(right)];

                        if (next_left == -1) {
                            shortest_augmenting_distance = current_distance + 1;
                        } else if (left_distance[static_cast<std::size_t>(next_left)] == -1) {
                            left_distance[static_cast<std::size_t>(next_left)] =
                                current_distance + 1;
                            next_level.push_back(next_left);
                        }
                    }
                }
            }

            level_queue.swap(next_level);
            ++current_distance;
        }

        if (shortest_augmenting_distance == -1) {
            break;
        }

        ++dead_phase;

        auto find_right = [&](int root) {
            call_stack.clear();
            call_stack.push_back({root, -1, -1});
            int augment_right = -1;

            while (!call_stack.empty() && augment_right == -1) {
                int left = call_stack.back().left;

                if (dead_token[static_cast<std::size_t>(left)] == dead_phase) {
                    call_stack.pop_back();
                    continue;
                }

                int target_distance = left_distance[static_cast<std::size_t>(left)] + 1;
                ++traversal_token;
                traversal_stack.clear();
                traversal_stack.push_back(left);
                traversal_seen[static_cast<std::size_t>(left)] = traversal_token;
                bool found_next = false;

                while (!traversal_stack.empty() && !found_next) {
                    int reached = traversal_stack.back();
                    traversal_stack.pop_back();

                    for (int right : adjacency[static_cast<std::size_t>(reached)]) {
                        if (traversal_seen[static_cast<std::size_t>(right)] ==
                            traversal_token) {
                            continue;
                        }

                        int right_index = topological_index[static_cast<std::size_t>(right)];
                        if (right_index < reach_min[static_cast<std::size_t>(left)] ||
                            right_index > reach_max[static_cast<std::size_t>(left)]) {
                            continue;
                        }

                        traversal_seen[static_cast<std::size_t>(right)] = traversal_token;
                        traversal_stack.push_back(right);

                        if (right_distance[static_cast<std::size_t>(right)] != target_distance) {
                            continue;
                        }

                        int next_left = match_right[static_cast<std::size_t>(right)];
                        if (next_left == -1) {
                            if (target_distance != shortest_augmenting_distance) {
                                continue;
                            }

                            augment_right = right;
                            call_stack.back().chosen_right = right;
                            found_next = true;
                            break;
                        }

                        if (left_distance[static_cast<std::size_t>(next_left)] ==
                                target_distance &&
                            dead_token[static_cast<std::size_t>(next_left)] != dead_phase) {
                            call_stack.back().chosen_right = right;
                            call_stack.push_back({next_left, -1, right});
                            found_next = true;
                            break;
                        }
                    }
                }

                if (!found_next) {
                    dead_token[static_cast<std::size_t>(left)] = dead_phase;
                    call_stack.pop_back();
                }
            }

            if (augment_right == -1) {
                return;
            }

            int current_right = augment_right;
            for (std::size_t frame = call_stack.size(); frame-- > 0;) {
                int left = call_stack[frame].left;
                match_right[static_cast<std::size_t>(current_right)] = left;
                match_left[static_cast<std::size_t>(left)] = current_right;
                if (frame > 0) {
                    current_right = call_stack[frame].entering_right;
                }
            }
        };

        for (int root : topological_order) {
            if (match_left[static_cast<std::size_t>(root)] == -1) {
                find_right(root);
                if (result.status != Status::Success) {
                    return result;
                }
            }
        }
    }

    std::vector<char> reachable_left(static_cast<std::size_t>(n), false);
    std::vector<char> reachable_right(static_cast<std::size_t>(n), false);
    std::vector<int> breadth_queue;
    breadth_queue.reserve(static_cast<std::size_t>(n));

    for (int vertex = 0; vertex < n; ++vertex) {
        if (match_left[static_cast<std::size_t>(vertex)] == -1) {
            reachable_left[static_cast<std::size_t>(vertex)] = true;
            breadth_queue.push_back(vertex);
        }
    }

    for (std::size_t head = 0; head < breadth_queue.size(); ++head) {
        int left = breadth_queue[head];

        ++traversal_token;
        traversal_stack.clear();
        traversal_stack.push_back(left);
        traversal_seen[static_cast<std::size_t>(left)] = traversal_token;

        while (!traversal_stack.empty()) {
            int reached = traversal_stack.back();
            traversal_stack.pop_back();

            for (int right : adjacency[static_cast<std::size_t>(reached)]) {
                if (traversal_seen[static_cast<std::size_t>(right)] == traversal_token) {
                    continue;
                }

                traversal_seen[static_cast<std::size_t>(right)] = traversal_token;
                traversal_stack.push_back(right);

                if (!reachable_right[static_cast<std::size_t>(right)]) {
                    reachable_right[static_cast<std::size_t>(right)] = true;
                    int next_left = match_right[static_cast<std::size_t>(right)];

                    if (next_left != -1 && !reachable_left[static_cast<std::size_t>(next_left)]) {
                        reachable_left[static_cast<std::size_t>(next_left)] = true;
                        breadth_queue.push_back(next_left);
                    }
                }
            }
        }
    }

    result.antichain.reserve(static_cast<std::size_t>(n));
    for (int vertex = 0; vertex < n; ++vertex) {
        if (reachable_left[static_cast<std::size_t>(vertex)] &&
            !reachable_right[static_cast<std::size_t>(vertex)]) {
            result.antichain.push_back(vertex);
        }
    }

    result.chains.reserve(result.antichain.size());
    for (int start = 0; start < n; ++start) {
        if (match_right[static_cast<std::size_t>(start)] != -1) {
            continue;
        }

        std::vector<int> chain;
        for (int vertex = start; vertex != -1;
             vertex = match_left[static_cast<std::size_t>(vertex)]) {
            chain.push_back(vertex);
        }
        result.chains.push_back(std::move(chain));
    }

    result.status = Status::Success;
    return result;
}

} // namespace poset_cover

#endif
