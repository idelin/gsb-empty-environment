#include "sparse_lp/ordering.hpp"

#include <algorithm>
#include <queue>
#include <stdexcept>
#include <utility>
#include <vector>

namespace slp {

namespace {

std::vector<int> naturalOrder(int n) {
    std::vector<int> order(n);
    for (int i = 0; i < n; ++i) order[i] = i;
    return order;
}

std::vector<std::vector<int>> buildAdjacency(
    int n, const std::vector<int>& col_ptr, const std::vector<int>& row_ind) {
    std::vector<std::vector<int>> adj(n);
    for (int col = 0; col < n; ++col) {
        for (int p = col_ptr[col]; p < col_ptr[col + 1]; ++p) {
            const int row = row_ind[p];
            if (row == col) continue;
            adj[col].push_back(row);
            adj[row].push_back(col);
        }
    }
    for (auto& list : adj) {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    return adj;
}

std::vector<int> minimumDegreeOrdering(
    int n, const std::vector<int>& col_ptr, const std::vector<int>& row_ind) {
    std::vector<std::vector<int>> adj = buildAdjacency(n, col_ptr, row_ind);
    std::vector<unsigned char> active(n, 1);
    std::vector<int> degree(n);
    using QueueEntry = std::pair<int, int>;
    std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> queue;

    for (int i = 0; i < n; ++i) {
        degree[i] = static_cast<int>(adj[i].size());
        queue.emplace(degree[i], i);
    }

    std::vector<int> order;
    order.reserve(n);
    std::vector<int> mark(n, 0);
    int stamp = 0;

    while (static_cast<int>(order.size()) < n) {
        int vertex = -1;
        while (!queue.empty()) {
            const auto [stored_degree, candidate] = queue.top();
            queue.pop();
            if (active[candidate] && stored_degree == degree[candidate]) {
                vertex = candidate;
                break;
            }
        }

        if (vertex == -1) {
            int best_degree = std::numeric_limits<int>::max();
            for (int i = 0; i < n; ++i) {
                if (active[i] && degree[i] < best_degree) {
                    best_degree = degree[i];
                    vertex = i;
                }
            }
        }
        if (vertex == -1) throw std::runtime_error("ordering failed to select a vertex");

        active[vertex] = 0;
        order.push_back(vertex);

        ++stamp;
        std::vector<int> neighbors;
        neighbors.reserve(adj[vertex].size());
        for (int neighbor : adj[vertex]) {
            if (active[neighbor] && mark[neighbor] != stamp) {
                mark[neighbor] = stamp;
                neighbors.push_back(neighbor);
            }
        }

        // Eliminating vertex makes its remaining neighbor set a clique.
        for (int a : neighbors) {
            ++stamp;
            for (int existing : adj[a]) mark[existing] = stamp;
            for (int b : neighbors) {
                if (a != b && mark[b] != stamp) {
                    adj[a].push_back(b);
                    mark[b] = stamp;
                }
            }
        }

        for (int a : neighbors) {
            int current_degree = 0;
            for (int neighbor : adj[a]) {
                if (active[neighbor]) ++current_degree;
            }
            degree[a] = current_degree;
            queue.emplace(current_degree, a);
        }
    }
    return order;
}

std::vector<int> rcmOrdering(
    int n, const std::vector<int>& col_ptr, const std::vector<int>& row_ind) {
    std::vector<std::vector<int>> adj = buildAdjacency(n, col_ptr, row_ind);
    int start = 0;
    int best_degree = std::numeric_limits<int>::max();
    for (int i = 0; i < n; ++i) {
        if (static_cast<int>(adj[i].size()) < best_degree) {
            best_degree = static_cast<int>(adj[i].size());
            start = i;
        }
    }

    std::vector<int> order;
    order.reserve(n);
    std::vector<unsigned char> visited(n, 0);
    std::vector<int> current_level{start};
    visited[start] = 1;

    while (!current_level.empty()) {
        std::sort(current_level.begin(), current_level.end(), [&](int a, int b) {
            return adj[a].size() < adj[b].size();
        });
        std::vector<int> next_level;
        for (int v : current_level) {
            order.push_back(v);
            for (int u : adj[v]) {
                if (!visited[u]) {
                    visited[u] = 1;
                    next_level.push_back(u);
                }
            }
        }
        std::sort(next_level.begin(), next_level.end());
        next_level.erase(std::unique(next_level.begin(), next_level.end()), next_level.end());
        current_level.swap(next_level);
    }

    // Add any isolated vertices missed by the BFS start component.
    if (static_cast<int>(order.size()) != n) {
        for (int i = 0; i < n; ++i) {
            if (!visited[i]) order.push_back(i);
        }
    }
    std::reverse(order.begin(), order.end());
    return order;
}

}  // namespace

std::vector<int> computeOrdering(int n, const std::vector<int>& h_col_ptr,
                                const std::vector<int>& h_row_ind,
                                OrderingKind kind) {
    if (n == 0) return {};
    switch (kind) {
        case OrderingKind::Natural:
            return naturalOrder(n);
        case OrderingKind::MinimumDegree:
            return minimumDegreeOrdering(n, h_col_ptr, h_row_ind);
        case OrderingKind::ReverseCuthillMcKee:
            return rcmOrdering(n, h_col_ptr, h_row_ind);
    }
    throw std::invalid_argument("unknown ordering kind");
}

}  // namespace slp
