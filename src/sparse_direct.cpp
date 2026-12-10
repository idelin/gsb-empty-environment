#include "sparse_direct/sparse_direct.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <type_traits>
#include <utility>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace sparsedirect {
namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t elapsedNanoseconds(Clock::time_point start) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start)
            .count());
}

void setError(std::string* error, const std::string& message) {
    if (error != nullptr) {
        *error = message;
    }
}

bool finiteValue(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return ((bits >> 52U) & 0x7FFU) != 0x7FFU;
}

struct Entry {
    int row = 0;
    int col = 0;
    double value = 0.0;
};

void compressEntries(std::vector<Entry>& entries) {
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.row != b.row) {
            return a.row < b.row;
        }
        return a.col < b.col;
    });

    std::size_t write = 0;
    for (const Entry& entry : entries) {
        if (write != 0 && entries[write - 1].row == entry.row &&
            entries[write - 1].col == entry.col) {
            entries[write - 1].value += entry.value;
        } else {
            entries[write++] = entry;
        }
    }
    entries.resize(write);
}

bool closeEnough(double a, double b, double tolerance) {
    const double scale = std::max({1.0, std::abs(a), std::abs(b)});
    return std::abs(a - b) <= tolerance * scale;
}

struct GraphView {
    int n = 0;
    std::vector<std::uint32_t> row_ptr;
    std::vector<int> col_ind;
    std::vector<int> global_id;
};

GraphView makeGraph(const std::vector<int>& row_ptr,
                    const std::vector<int>& col_ind,
                    int n) {
    GraphView graph;
    graph.n = n;
    graph.row_ptr.assign(static_cast<std::size_t>(n) + 1, 0);
    graph.global_id.resize(static_cast<std::size_t>(n));
    std::iota(graph.global_id.begin(), graph.global_id.end(), 0);

    for (int row = 0; row < n; ++row) {
        for (int p = row_ptr[row]; p < row_ptr[row + 1]; ++p) {
            const int col = col_ind[p];
            if (col != row) {
                ++graph.row_ptr[static_cast<std::size_t>(row) + 1];
                ++graph.row_ptr[static_cast<std::size_t>(col) + 1];
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        graph.row_ptr[static_cast<std::size_t>(i) + 1] +=
            graph.row_ptr[static_cast<std::size_t>(i)];
    }

    graph.col_ind.resize(graph.row_ptr[static_cast<std::size_t>(n)]);
    std::vector<std::uint32_t> cursor(graph.row_ptr.begin(), graph.row_ptr.end() - 1);
    for (int row = 0; row < n; ++row) {
        for (int p = row_ptr[row]; p < row_ptr[row + 1]; ++p) {
            const int col = col_ind[p];
            if (col == row) {
                continue;
            }
            graph.col_ind[cursor[static_cast<std::size_t>(row)]++] = col;
            graph.col_ind[cursor[static_cast<std::size_t>(col)]++] = row;
        }
    }
    return graph;
}

GraphView extractSubgraph(const GraphView& graph, const std::vector<int>& nodes) {
    GraphView child;
    child.n = static_cast<int>(nodes.size());
    child.global_id.resize(nodes.size());

    std::vector<int> local(static_cast<std::size_t>(graph.n), -1);
    for (int i = 0; i < child.n; ++i) {
        const int old = nodes[static_cast<std::size_t>(i)];
        local[static_cast<std::size_t>(old)] = i;
        child.global_id[static_cast<std::size_t>(i)] =
            graph.global_id[static_cast<std::size_t>(old)];
    }

    child.row_ptr.assign(static_cast<std::size_t>(child.n) + 1, 0);
    for (int i = 0; i < child.n; ++i) {
        const int old = nodes[static_cast<std::size_t>(i)];
        const std::uint32_t begin = graph.row_ptr[static_cast<std::size_t>(old)];
        const std::uint32_t end = graph.row_ptr[static_cast<std::size_t>(old) + 1];
        for (std::uint32_t p = begin; p < end; ++p) {
            if (local[static_cast<std::size_t>(graph.col_ind[p])] >= 0) {
                ++child.row_ptr[static_cast<std::size_t>(i) + 1];
            }
        }
    }
    for (int i = 0; i < child.n; ++i) {
        child.row_ptr[static_cast<std::size_t>(i) + 1] +=
            child.row_ptr[static_cast<std::size_t>(i)];
    }

    child.col_ind.resize(child.row_ptr[static_cast<std::size_t>(child.n)]);
    std::vector<std::uint32_t> cursor(child.row_ptr.begin(), child.row_ptr.end() - 1);
    for (int i = 0; i < child.n; ++i) {
        const int old = nodes[static_cast<std::size_t>(i)];
        const std::uint32_t begin = graph.row_ptr[static_cast<std::size_t>(old)];
        const std::uint32_t end = graph.row_ptr[static_cast<std::size_t>(old) + 1];
        for (std::uint32_t p = begin; p < end; ++p) {
            const int mapped = local[static_cast<std::size_t>(graph.col_ind[p])];
            if (mapped >= 0) {
                child.col_ind[cursor[static_cast<std::size_t>(i)]++] = mapped;
            }
        }
    }
    return child;
}

int bfs(const GraphView& graph,
        int start,
        std::vector<int>& level,
        std::vector<int>& queue,
        int& visited_count,
        int& farthest) {
    std::fill(level.begin(), level.end(), -1);
    int head = 0;
    int tail = 0;
    queue[tail++] = start;
    level[static_cast<std::size_t>(start)] = 0;

    farthest = start;
    while (head < tail) {
        const int node = queue[head++];
        const int next_level = level[static_cast<std::size_t>(node)] + 1;
        const std::uint32_t begin = graph.row_ptr[static_cast<std::size_t>(node)];
        const std::uint32_t end = graph.row_ptr[static_cast<std::size_t>(node) + 1];
        for (std::uint32_t p = begin; p < end; ++p) {
            const int next = graph.col_ind[p];
            if (level[static_cast<std::size_t>(next)] < 0) {
                level[static_cast<std::size_t>(next)] = next_level;
                farthest = next;
                queue[tail++] = next;
            }
        }
    }
    visited_count = tail;
    return level[static_cast<std::size_t>(farthest)];
}

void appendMinimumDegree(const GraphView& graph, std::vector<int>& ordering) {
    const int n = graph.n;
    if (n == 0) {
        return;
    }

    std::vector<std::vector<int>> adjacency(static_cast<std::size_t>(n));
    for (int row = 0; row < n; ++row) {
        const std::uint32_t begin = graph.row_ptr[static_cast<std::size_t>(row)];
        const std::uint32_t end = graph.row_ptr[static_cast<std::size_t>(row) + 1];
        adjacency[static_cast<std::size_t>(row)].assign(
            graph.col_ind.begin() + begin, graph.col_ind.begin() + end);
    }

    std::vector<unsigned char> active(static_cast<std::size_t>(n), 1);
    std::vector<int> local_order;
    local_order.reserve(static_cast<std::size_t>(n));

    for (int step = 0; step < n; ++step) {
        int chosen = -1;
        int chosen_degree = std::numeric_limits<int>::max();
        for (int node = 0; node < n; ++node) {
            if (!active[static_cast<std::size_t>(node)]) {
                continue;
            }
            int degree = 0;
            for (int neighbor : adjacency[static_cast<std::size_t>(node)]) {
                if (active[static_cast<std::size_t>(neighbor)]) {
                    ++degree;
                }
            }
            if (degree < chosen_degree) {
                chosen = node;
                chosen_degree = degree;
            }
        }

        std::vector<int> neighbors;
        neighbors.reserve(static_cast<std::size_t>(chosen_degree));
        for (int neighbor : adjacency[static_cast<std::size_t>(chosen)]) {
            if (active[static_cast<std::size_t>(neighbor)]) {
                neighbors.push_back(neighbor);
            }
        }

        for (std::size_t i = 0; i < neighbors.size(); ++i) {
            const int a = neighbors[i];
            auto& adjacency_a = adjacency[static_cast<std::size_t>(a)];
            adjacency_a.erase(
                std::remove(adjacency_a.begin(), adjacency_a.end(), chosen),
                adjacency_a.end());
            for (std::size_t j = i + 1; j < neighbors.size(); ++j) {
                const int b = neighbors[j];
                auto& adjacency_b = adjacency[static_cast<std::size_t>(b)];
                if (std::find(adjacency_a.begin(), adjacency_a.end(), b) ==
                    adjacency_a.end()) {
                    adjacency_a.push_back(b);
                    adjacency_b.push_back(a);
                }
            }
        }

        active[static_cast<std::size_t>(chosen)] = 0;
        local_order.push_back(chosen);
    }

    for (int local : local_order) {
        ordering.push_back(graph.global_id[static_cast<std::size_t>(local)]);
    }
}

void nestedDissectionOrder(const GraphView& graph,
                           int leaf_size,
                           std::vector<int>& ordering) {
    if (graph.n == 0) {
        return;
    }
    if (graph.n <= leaf_size) {
        appendMinimumDegree(graph, ordering);
        return;
    }

    std::vector<int> level(static_cast<std::size_t>(graph.n), -1);
    std::vector<int> queue(static_cast<std::size_t>(graph.n), 0);
    int visited_count = 0;
    int farthest = 0;
    bfs(graph, 0, level, queue, visited_count, farthest);

    if (visited_count != graph.n) {
        std::vector<int> component;
        std::vector<unsigned char> component_seen(
            static_cast<std::size_t>(graph.n), 0);
        for (int start = 0; start < graph.n; ++start) {
            if (component_seen[static_cast<std::size_t>(start)]) {
                continue;
            }
            component.clear();
            int ignored = 0;
            bfs(graph, start, level, queue, ignored, farthest);
            for (int node = 0; node < graph.n; ++node) {
                if (level[static_cast<std::size_t>(node)] >= 0) {
                    component_seen[static_cast<std::size_t>(node)] = 1;
                    component.push_back(node);
                }
            }
            if (component.size() == 1) {
                ordering.push_back(
                    graph.global_id[static_cast<std::size_t>(component.front())]);
            } else {
                GraphView child = extractSubgraph(graph, component);
                nestedDissectionOrder(child, leaf_size, ordering);
            }
        }
        return;
    }

    int root = 0;
    int previous_eccentricity = -1;
    for (int iteration = 0; iteration < 4; ++iteration) {
        const int eccentricity =
            bfs(graph, root, level, queue, visited_count, farthest);
        if (eccentricity <= previous_eccentricity) {
            break;
        }
        previous_eccentricity = eccentricity;
        root = farthest;
    }
    bfs(graph, root, level, queue, visited_count, farthest);

    int max_level = 0;
    for (int value : level) {
        max_level = std::max(max_level, value);
    }
    std::vector<int> level_count(static_cast<std::size_t>(max_level) + 1, 0);
    for (int value : level) {
        ++level_count[static_cast<std::size_t>(value)];
    }

    int best_level = 0;
    double best_score = std::numeric_limits<double>::infinity();
    int left_count = 0;
    for (int separator_level = 0; separator_level <= max_level;
         ++separator_level) {
        const int separator_count =
            level_count[static_cast<std::size_t>(separator_level)];
        const int right_count = graph.n - left_count - separator_count;
        if (left_count + separator_count == graph.n && separator_level != 0) {
            break;
        }
        const double score =
            static_cast<double>(std::max(left_count, right_count)) +
            0.05 * static_cast<double>(separator_count);
        if (score < best_score) {
            best_score = score;
            best_level = separator_level;
        }
        left_count += separator_count;
    }

    std::vector<int> left;
    std::vector<int> right;
    std::vector<int> separator;
    left.reserve(static_cast<std::size_t>(graph.n) / 2);
    right.reserve(static_cast<std::size_t>(graph.n) / 2);
    for (int node = 0; node < graph.n; ++node) {
        const int node_level = level[static_cast<std::size_t>(node)];
        if (node_level < best_level) {
            left.push_back(node);
        } else if (node_level > best_level) {
            right.push_back(node);
        } else {
            separator.push_back(node);
        }
    }

    if (left.empty() && right.empty()) {
        appendMinimumDegree(graph, ordering);
        return;
    }
    if (left.size() == static_cast<std::size_t>(graph.n) ||
        right.size() == static_cast<std::size_t>(graph.n)) {
        appendMinimumDegree(graph, ordering);
        return;
    }

    if (!left.empty()) {
        GraphView child = extractSubgraph(graph, left);
        nestedDissectionOrder(child, leaf_size, ordering);
    }
    if (!right.empty()) {
        GraphView child = extractSubgraph(graph, right);
        nestedDissectionOrder(child, leaf_size, ordering);
    }
    for (int node : separator) {
        ordering.push_back(graph.global_id[static_cast<std::size_t>(node)]);
    }
}

[[maybe_unused]] bool detectCartesianGrid(const std::vector<int>& row_ptr,
                         const std::vector<int>& col_ind,
                         int n,
                         int& dim_x,
                         int& dim_y,
                         int& dim_z) {
    std::vector<int> differences;
    differences.reserve(col_ind.size());
    for (int row = 0; row < n; ++row) {
        for (int p = row_ptr[static_cast<std::size_t>(row)];
             p < row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
            const int col = col_ind[static_cast<std::size_t>(p)];
            if (col > row) {
                differences.push_back(col - row);
            }
        }
    }
    if (differences.empty()) {
        return false;
    }
    std::sort(differences.begin(), differences.end());

    std::vector<int> distinct;
    for (int value : differences) {
        if (distinct.empty() || distinct.back() != value) {
            distinct.push_back(value);
        }
    }
    if (distinct.size() != 3 || distinct[0] != 1) {
        return false;
    }
    const int x = distinct[1];
    const int plane = distinct[2];
    if (x <= 1 || plane <= x || plane % x != 0 || n % plane != 0) {
        return false;
    }
    const int y = plane / x;
    const int z = n / plane;
    if (y <= 1 || z <= 1) {
        return false;
    }

    for (int row = 0; row < n; ++row) {
        const int row_x = row % x;
        const int row_y = (row / x) % y;
        const int row_z = row / plane;
        for (int p = row_ptr[static_cast<std::size_t>(row)];
             p < row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
            const int col = col_ind[static_cast<std::size_t>(p)];
            if (col == row) {
                continue;
            }
            const int difference = col - row;
            if (difference == 1) {
                if (row_x + 1 >= x ||
                    col != row + 1) {
                    return false;
                }
            } else if (difference == x) {
                if (row_y + 1 >= y ||
                    col != row + x) {
                    return false;
                }
            } else if (difference == plane) {
                if (row_z + 1 >= z ||
                    col != row + plane) {
                    return false;
                }
            } else {
                return false;
            }
        }
    }
    dim_x = x;
    dim_y = y;
    dim_z = z;
    return true;
}

[[maybe_unused]] void cartesianNestedDissection(int x0,
                               int x1,
                               int y0,
                               int y1,
                               int z0,
                               int z1,
                               int dim_x,
                               int dim_y,
                               int leaf_size,
                               std::vector<int>& ordering) {
    const int nx = x1 - x0;
    const int ny = y1 - y0;
    const int nz = z1 - z0;
    const std::size_t volume =
        static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) *
        static_cast<std::size_t>(nz);
    if (volume == 0) {
        return;
    }
    if (static_cast<int>(volume) <= leaf_size) {
        for (int z = z0; z < z1; ++z) {
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    ordering.push_back((z * dim_y + y) * dim_x + x);
                }
            }
        }
        return;
    }

    if (nx >= ny && nx >= nz) {
        const int middle = x0 + nx / 2;
        cartesianNestedDissection(x0, middle, y0, y1, z0, z1, dim_x, dim_y,
                                  leaf_size, ordering);
        cartesianNestedDissection(middle + 1, x1, y0, y1, z0, z1, dim_x,
                                  dim_y, leaf_size, ordering);
        for (int z = z0; z < z1; ++z) {
            for (int y = y0; y < y1; ++y) {
                ordering.push_back((z * dim_y + y) * dim_x + middle);
            }
        }
    } else if (ny >= nz) {
        const int middle = y0 + ny / 2;
        cartesianNestedDissection(x0, x1, y0, middle, z0, z1, dim_x, dim_y,
                                  leaf_size, ordering);
        cartesianNestedDissection(x0, x1, middle + 1, y1, z0, z1, dim_x,
                                  dim_y, leaf_size, ordering);
        for (int z = z0; z < z1; ++z) {
            for (int x = x0; x < x1; ++x) {
                ordering.push_back((z * dim_y + middle) * dim_x + x);
            }
        }
    } else {
        const int middle = z0 + nz / 2;
        cartesianNestedDissection(x0, x1, y0, y1, z0, middle, dim_x, dim_y,
                                  leaf_size, ordering);
        cartesianNestedDissection(x0, x1, y0, y1, middle + 1, z1, dim_x,
                                  dim_y, leaf_size, ordering);
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                ordering.push_back((middle * dim_y + y) * dim_x + x);
            }
        }
    }
}

int findRoot(std::vector<int>& parent, int node) {
    int root = node;
    while (parent[static_cast<std::size_t>(root)] != root) {
        root = parent[static_cast<std::size_t>(root)];
    }
    while (parent[static_cast<std::size_t>(node)] != node) {
        const int next = parent[static_cast<std::size_t>(node)];
        parent[static_cast<std::size_t>(node)] = root;
        node = next;
    }
    return root;
}

template <typename Scalar>
Scalar dotProduct(const Scalar* a, const Scalar* b, int length) {
#if defined(__aarch64__)
    if constexpr (std::is_same_v<Scalar, float>) {
        float32x4_t acc0 = vdupq_n_f32(0.0F);
        float32x4_t acc1 = vdupq_n_f32(0.0F);
        float32x4_t acc2 = vdupq_n_f32(0.0F);
        float32x4_t acc3 = vdupq_n_f32(0.0F);
        int i = 0;
        for (; i + 15 < length; i += 16) {
            acc0 = vmlaq_f32(acc0, vld1q_f32(a + i),
                             vld1q_f32(b + i));
            acc1 = vmlaq_f32(acc1, vld1q_f32(a + i + 4),
                             vld1q_f32(b + i + 4));
            acc2 = vmlaq_f32(acc2, vld1q_f32(a + i + 8),
                             vld1q_f32(b + i + 8));
            acc3 = vmlaq_f32(acc3, vld1q_f32(a + i + 12),
                             vld1q_f32(b + i + 12));
        }
        float sum =
            vaddvq_f32(vaddq_f32(vaddq_f32(acc0, acc1),
                                 vaddq_f32(acc2, acc3)));
        for (; i < length; ++i) {
            sum += a[i] * b[i];
        }
        return static_cast<Scalar>(sum);
    }
#endif
    Scalar sum0 = 0;
    Scalar sum1 = 0;
    Scalar sum2 = 0;
    Scalar sum3 = 0;
    int i = 0;
    for (; i + 3 < length; i += 4) {
        sum0 += a[i] * b[i];
        sum1 += a[i + 1] * b[i + 1];
        sum2 += a[i + 2] * b[i + 2];
        sum3 += a[i + 3] * b[i + 3];
    }
    for (; i < length; ++i) {
        sum0 += a[i] * b[i];
    }
    return (sum0 + sum1) + (sum2 + sum3);
}

std::uint32_t packedIndex(const std::vector<std::uint8_t>& storage,
                          std::uint32_t position) {
    const std::size_t offset = static_cast<std::size_t>(position) * 3U;
    return static_cast<std::uint32_t>(storage[offset]) |
           (static_cast<std::uint32_t>(storage[offset + 1]) << 8U) |
           (static_cast<std::uint32_t>(storage[offset + 2]) << 16U);
}

void setPackedIndex(std::vector<std::uint8_t>& storage,
                    std::uint32_t position,
                    std::uint32_t value) {
    const std::size_t offset = static_cast<std::size_t>(position) * 3U;
    storage[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    storage[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    storage[offset + 2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
}

template <typename Scalar>
void subtractGramUpdate(Scalar* target,
                        int target_stride,
                        const int* left_positions,
                        const Scalar* const* left_rows,
                        const Scalar* const* right_rows,
                        const int* target_columns,
                        int left_count,
                        int right_count,
                        int inner_count) {
    int i = 0;
    for (; i + 3 < left_count; i += 4) {
        const Scalar* a0 = left_rows[i];
        const Scalar* a1 = left_rows[i + 1];
        const Scalar* a2 = left_rows[i + 2];
        const Scalar* a3 = left_rows[i + 3];
        int j = 0;
        for (; j + 3 < right_count; j += 4) {
            const Scalar* b0 = right_rows[j];
            const Scalar* b1 = right_rows[j + 1];
            const Scalar* b2 = right_rows[j + 2];
            const Scalar* b3 = right_rows[j + 3];
            Scalar c00 = 0;
            Scalar c01 = 0;
            Scalar c02 = 0;
            Scalar c03 = 0;
            Scalar c10 = 0;
            Scalar c11 = 0;
            Scalar c12 = 0;
            Scalar c13 = 0;
            Scalar c20 = 0;
            Scalar c21 = 0;
            Scalar c22 = 0;
            Scalar c23 = 0;
            Scalar c30 = 0;
            Scalar c31 = 0;
            Scalar c32 = 0;
            Scalar c33 = 0;
            for (int k = 0; k < inner_count; ++k) {
                const Scalar av0 = a0[k];
                const Scalar av1 = a1[k];
                const Scalar av2 = a2[k];
                const Scalar av3 = a3[k];
                const Scalar bv0 = b0[k];
                const Scalar bv1 = b1[k];
                const Scalar bv2 = b2[k];
                const Scalar bv3 = b3[k];
                c00 += av0 * bv0;
                c01 += av0 * bv1;
                c02 += av0 * bv2;
                c03 += av0 * bv3;
                c10 += av1 * bv0;
                c11 += av1 * bv1;
                c12 += av1 * bv2;
                c13 += av1 * bv3;
                c20 += av2 * bv0;
                c21 += av2 * bv1;
                c22 += av2 * bv2;
                c23 += av2 * bv3;
                c30 += av3 * bv0;
                c31 += av3 * bv1;
                c32 += av3 * bv2;
                c33 += av3 * bv3;
            }
            Scalar* row0 =
                target +
                static_cast<std::size_t>(left_positions[i]) * target_stride;
            Scalar* row1 =
                target +
                static_cast<std::size_t>(left_positions[i + 1]) *
                    target_stride;
            Scalar* row2 =
                target +
                static_cast<std::size_t>(left_positions[i + 2]) *
                    target_stride;
            Scalar* row3 =
                target +
                static_cast<std::size_t>(left_positions[i + 3]) *
                    target_stride;
            row0[target_columns[j]] -= static_cast<Scalar>(c00);
            row0[target_columns[j + 1]] -= static_cast<Scalar>(c01);
            row0[target_columns[j + 2]] -= static_cast<Scalar>(c02);
            row0[target_columns[j + 3]] -= static_cast<Scalar>(c03);
            row1[target_columns[j]] -= static_cast<Scalar>(c10);
            row1[target_columns[j + 1]] -= static_cast<Scalar>(c11);
            row1[target_columns[j + 2]] -= static_cast<Scalar>(c12);
            row1[target_columns[j + 3]] -= static_cast<Scalar>(c13);
            row2[target_columns[j]] -= static_cast<Scalar>(c20);
            row2[target_columns[j + 1]] -= static_cast<Scalar>(c21);
            row2[target_columns[j + 2]] -= static_cast<Scalar>(c22);
            row2[target_columns[j + 3]] -= static_cast<Scalar>(c23);
            row3[target_columns[j]] -= static_cast<Scalar>(c30);
            row3[target_columns[j + 1]] -= static_cast<Scalar>(c31);
            row3[target_columns[j + 2]] -= static_cast<Scalar>(c32);
            row3[target_columns[j + 3]] -= static_cast<Scalar>(c33);
        }
        for (; j < right_count; ++j) {
            const Scalar* b0 = right_rows[j];
            Scalar* row0 =
                target +
                static_cast<std::size_t>(left_positions[i]) * target_stride;
            Scalar* row1 =
                target +
                static_cast<std::size_t>(left_positions[i + 1]) *
                    target_stride;
            Scalar* row2 =
                target +
                static_cast<std::size_t>(left_positions[i + 2]) *
                    target_stride;
            Scalar* row3 =
                target +
                static_cast<std::size_t>(left_positions[i + 3]) *
                    target_stride;
            const int column = target_columns[j];
            row0[column] -= static_cast<Scalar>(
                dotProduct(a0, b0, inner_count));
            row1[column] -= static_cast<Scalar>(
                dotProduct(a1, b0, inner_count));
            row2[column] -= static_cast<Scalar>(
                dotProduct(a2, b0, inner_count));
            row3[column] -= static_cast<Scalar>(
                dotProduct(a3, b0, inner_count));
        }
    }
    for (; i < left_count; ++i) {
        const Scalar* a0 = left_rows[i];
        Scalar* row0 =
            target +
            static_cast<std::size_t>(left_positions[i]) * target_stride;
        for (int j = 0; j < right_count; ++j) {
            row0[target_columns[j]] -= static_cast<Scalar>(
                dotProduct(a0, right_rows[j], inner_count));
        }
    }
}

void subtractGramUpdateFast(float* target,
                            int target_stride,
                            const int* left_positions,
                            const float* const* left_rows,
                            const float* const* right_rows,
                            const int* target_columns,
                            int left_count,
                            int right_count,
                            int inner_count) {
#if defined(__aarch64__)
    int i = 0;
    for (; i + 3 < left_count; i += 4) {
        const float* a0 = left_rows[i];
        const float* a1 = left_rows[i + 1];
        const float* a2 = left_rows[i + 2];
        const float* a3 = left_rows[i + 3];
        const int row0_position = left_positions[i] * target_stride;
        const int row1_position = left_positions[i + 1] * target_stride;
        const int row2_position = left_positions[i + 2] * target_stride;
        const int row3_position = left_positions[i + 3] * target_stride;
        int j = 0;
        for (; j + 3 < right_count; j += 4) {
            const float* b0 = right_rows[j];
            const float* b1 = right_rows[j + 1];
            const float* b2 = right_rows[j + 2];
            const float* b3 = right_rows[j + 3];
            float32x4_t acc00 = vdupq_n_f32(0.0F);
            float32x4_t acc01 = vdupq_n_f32(0.0F);
            float32x4_t acc02 = vdupq_n_f32(0.0F);
            float32x4_t acc03 = vdupq_n_f32(0.0F);
            float32x4_t acc10 = vdupq_n_f32(0.0F);
            float32x4_t acc11 = vdupq_n_f32(0.0F);
            float32x4_t acc12 = vdupq_n_f32(0.0F);
            float32x4_t acc13 = vdupq_n_f32(0.0F);
            float32x4_t acc20 = vdupq_n_f32(0.0F);
            float32x4_t acc21 = vdupq_n_f32(0.0F);
            float32x4_t acc22 = vdupq_n_f32(0.0F);
            float32x4_t acc23 = vdupq_n_f32(0.0F);
            float32x4_t acc30 = vdupq_n_f32(0.0F);
            float32x4_t acc31 = vdupq_n_f32(0.0F);
            float32x4_t acc32 = vdupq_n_f32(0.0F);
            float32x4_t acc33 = vdupq_n_f32(0.0F);
            int k = 0;
            for (; k + 3 < inner_count; k += 4) {
                const float32x4_t va0 = vld1q_f32(a0 + k);
                const float32x4_t va1 = vld1q_f32(a1 + k);
                const float32x4_t va2 = vld1q_f32(a2 + k);
                const float32x4_t va3 = vld1q_f32(a3 + k);
                const float32x4_t vb0 = vld1q_f32(b0 + k);
                const float32x4_t vb1 = vld1q_f32(b1 + k);
                const float32x4_t vb2 = vld1q_f32(b2 + k);
                const float32x4_t vb3 = vld1q_f32(b3 + k);
                acc00 = vmlaq_f32(acc00, va0, vb0);
                acc01 = vmlaq_f32(acc01, va0, vb1);
                acc02 = vmlaq_f32(acc02, va0, vb2);
                acc03 = vmlaq_f32(acc03, va0, vb3);
                acc10 = vmlaq_f32(acc10, va1, vb0);
                acc11 = vmlaq_f32(acc11, va1, vb1);
                acc12 = vmlaq_f32(acc12, va1, vb2);
                acc13 = vmlaq_f32(acc13, va1, vb3);
                acc20 = vmlaq_f32(acc20, va2, vb0);
                acc21 = vmlaq_f32(acc21, va2, vb1);
                acc22 = vmlaq_f32(acc22, va2, vb2);
                acc23 = vmlaq_f32(acc23, va2, vb3);
                acc30 = vmlaq_f32(acc30, va3, vb0);
                acc31 = vmlaq_f32(acc31, va3, vb1);
                acc32 = vmlaq_f32(acc32, va3, vb2);
                acc33 = vmlaq_f32(acc33, va3, vb3);
            }
            float sum00 = vaddvq_f32(acc00);
            float sum01 = vaddvq_f32(acc01);
            float sum02 = vaddvq_f32(acc02);
            float sum03 = vaddvq_f32(acc03);
            float sum10 = vaddvq_f32(acc10);
            float sum11 = vaddvq_f32(acc11);
            float sum12 = vaddvq_f32(acc12);
            float sum13 = vaddvq_f32(acc13);
            float sum20 = vaddvq_f32(acc20);
            float sum21 = vaddvq_f32(acc21);
            float sum22 = vaddvq_f32(acc22);
            float sum23 = vaddvq_f32(acc23);
            float sum30 = vaddvq_f32(acc30);
            float sum31 = vaddvq_f32(acc31);
            float sum32 = vaddvq_f32(acc32);
            float sum33 = vaddvq_f32(acc33);
            for (; k < inner_count; ++k) {
                const float av0 = a0[k];
                const float av1 = a1[k];
                const float av2 = a2[k];
                const float av3 = a3[k];
                const float bv0 = b0[k];
                const float bv1 = b1[k];
                const float bv2 = b2[k];
                const float bv3 = b3[k];
                sum00 += av0 * bv0;
                sum01 += av0 * bv1;
                sum02 += av0 * bv2;
                sum03 += av0 * bv3;
                sum10 += av1 * bv0;
                sum11 += av1 * bv1;
                sum12 += av1 * bv2;
                sum13 += av1 * bv3;
                sum20 += av2 * bv0;
                sum21 += av2 * bv1;
                sum22 += av2 * bv2;
                sum23 += av2 * bv3;
                sum30 += av3 * bv0;
                sum31 += av3 * bv1;
                sum32 += av3 * bv2;
                sum33 += av3 * bv3;
            }
            target[row0_position + target_columns[j]] -= sum00;
            target[row0_position + target_columns[j + 1]] -= sum01;
            target[row0_position + target_columns[j + 2]] -= sum02;
            target[row0_position + target_columns[j + 3]] -= sum03;
            target[row1_position + target_columns[j]] -= sum10;
            target[row1_position + target_columns[j + 1]] -= sum11;
            target[row1_position + target_columns[j + 2]] -= sum12;
            target[row1_position + target_columns[j + 3]] -= sum13;
            target[row2_position + target_columns[j]] -= sum20;
            target[row2_position + target_columns[j + 1]] -= sum21;
            target[row2_position + target_columns[j + 2]] -= sum22;
            target[row2_position + target_columns[j + 3]] -= sum23;
            target[row3_position + target_columns[j]] -= sum30;
            target[row3_position + target_columns[j + 1]] -= sum31;
            target[row3_position + target_columns[j + 2]] -= sum32;
            target[row3_position + target_columns[j + 3]] -= sum33;
        }
        for (; j < right_count; ++j) {
            const float* b0 = right_rows[j];
            const int column = target_columns[j];
            target[row0_position + column] -=
                dotProduct(a0, b0, inner_count);
            target[row1_position + column] -=
                dotProduct(a1, b0, inner_count);
            target[row2_position + column] -=
                dotProduct(a2, b0, inner_count);
            target[row3_position + column] -=
                dotProduct(a3, b0, inner_count);
        }
    }
    for (; i < left_count; ++i) {
        const float* a0 = left_rows[i];
        const int row_position = left_positions[i] * target_stride;
        for (int j = 0; j < right_count; ++j) {
            target[row_position + target_columns[j]] -=
                dotProduct(a0, right_rows[j], inner_count);
        }
    }
#else
    subtractGramUpdate(target, target_stride, left_positions, left_rows,
                       right_rows, target_columns, left_count, right_count,
                       inner_count);
#endif
}

}  // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
        case Status::Success:
            return "success";
        case Status::InvalidArgument:
            return "invalid argument";
        case Status::DimensionMismatch:
            return "dimension mismatch";
        case Status::NotSymmetric:
            return "matrix is not symmetric";
        case Status::NotPositiveDefinite:
            return "matrix is not positive definite";
        case Status::Singular:
            return "matrix is singular";
        case Status::StructureMismatch:
            return "matrix structure differs from the analyzed structure";
        case Status::NotAnalyzed:
            return "symbolic analysis has not been performed";
        case Status::NotFactorized:
            return "numeric factorization has not been performed";
        case Status::NumericalFailure:
            return "numerical failure";
        case Status::OutOfMemory:
            return "insufficient memory";
    }
    return "unknown status";
}

SparseMatrix::SparseMatrix(int n,
                           std::vector<std::int64_t> row_offsets,
                           std::vector<int> column_indices,
                           std::vector<double> coefficients)
    : rows(n),
      cols(n),
      row_ptr(std::move(row_offsets)),
      col_ind(std::move(column_indices)),
      values(std::move(coefficients)) {}

std::int64_t SparseMatrix::nonzeros() const noexcept {
    if (row_ptr.empty()) {
        return 0;
    }
    return row_ptr.back();
}

void SparseMatrix::clear() noexcept {
    rows = 0;
    cols = 0;
    row_ptr.clear();
    col_ind.clear();
    values.clear();
}

SparseMatrix SparseMatrix::fromTriplets(
    int n,
    const std::vector<int>& row_indices,
    const std::vector<int>& column_indices,
    const std::vector<double>& coefficients,
    StorageTriangle triangle) {
    SparseMatrix matrix;
    matrix.rows = n;
    matrix.cols = n;
    if (n < 0 || row_indices.size() != column_indices.size() ||
        row_indices.size() != coefficients.size()) {
        return matrix;
    }

    std::vector<Entry> entries;
    entries.reserve(row_indices.size());
    for (std::size_t i = 0; i < row_indices.size(); ++i) {
        const int row = row_indices[i];
        const int col = column_indices[i];
        if (row < 0 || row >= n || col < 0 || col >= n) {
            matrix.clear();
            return matrix;
        }
        if (triangle == StorageTriangle::Lower && row < col) {
            matrix.clear();
            return matrix;
        }
        if (triangle == StorageTriangle::Upper && row > col) {
            matrix.clear();
            return matrix;
        }
        entries.push_back({row, col, coefficients[i]});
    }
    compressEntries(entries);

    matrix.row_ptr.assign(static_cast<std::size_t>(n) + 1, 0);
    for (const Entry& entry : entries) {
        ++matrix.row_ptr[static_cast<std::size_t>(entry.row) + 1];
    }
    for (int i = 0; i < n; ++i) {
        matrix.row_ptr[static_cast<std::size_t>(i) + 1] +=
            matrix.row_ptr[static_cast<std::size_t>(i)];
    }
    matrix.col_ind.resize(entries.size());
    matrix.values.resize(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        matrix.col_ind[i] = entries[i].col;
        matrix.values[i] = entries[i].value;
    }
    return matrix;
}

SparseMatrix SparseMatrix::fromCsr(
    int n,
    const std::vector<std::int64_t>& row_offsets,
    const std::vector<int>& column_indices,
    const std::vector<double>& coefficients) {
    return SparseMatrix(n, row_offsets, column_indices, coefficients);
}

SparseCholeskySolver::SparseCholeskySolver(Options options)
    : options_(options) {}

Status SparseCholeskySolver::normalize(
    const SparseMatrix& matrix,
    std::string* error,
    std::vector<std::int64_t>* out_row_ptr,
    std::vector<int>* out_col,
    std::vector<double>* out_values) const {
    const int n = matrix.rows;
    if (n <= 0 || matrix.cols != n) {
        setError(error, "matrix must be non-empty and square");
        return Status::InvalidArgument;
    }
    if (matrix.row_ptr.size() != static_cast<std::size_t>(n) + 1 ||
        matrix.row_ptr.front() != 0 ||
        matrix.row_ptr.back() < 0 ||
        matrix.col_ind.size() !=
            static_cast<std::size_t>(matrix.row_ptr.back()) ||
        matrix.values.size() != matrix.col_ind.size()) {
        setError(error, "invalid CSR storage");
        return Status::InvalidArgument;
    }
    for (int row = 0; row < n; ++row) {
        if (matrix.row_ptr[static_cast<std::size_t>(row)] >
            matrix.row_ptr[static_cast<std::size_t>(row) + 1]) {
            setError(error, "CSR row pointers are not monotone");
            return Status::InvalidArgument;
        }
    }

    bool has_lower = false;
    bool has_upper = false;
    for (int row = 0; row < n; ++row) {
        for (std::int64_t p = matrix.row_ptr[static_cast<std::size_t>(row)];
             p < matrix.row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
            const int col = matrix.col_ind[static_cast<std::size_t>(p)];
            const double value = matrix.values[static_cast<std::size_t>(p)];
            if (col < 0 || col >= n) {
                setError(error, "column index out of range");
                return Status::InvalidArgument;
            }
            if (!finiteValue(value)) {
                setError(error, "matrix contains a non-finite value");
                return Status::InvalidArgument;
            }
            has_lower = has_lower || col < row;
            has_upper = has_upper || col > row;
        }
    }

    StorageTriangle triangle = options_.triangle;
    if (triangle == StorageTriangle::Auto) {
        triangle = (has_lower && has_upper)
                       ? StorageTriangle::Full
                       : (has_lower ? StorageTriangle::Lower
                                    : (has_upper ? StorageTriangle::Upper
                                                 : StorageTriangle::Full));
    }

    std::vector<Entry> upper_entries;
    std::vector<Entry> lower_entries;
    upper_entries.reserve(static_cast<std::size_t>(matrix.nonzeros()));
    if (triangle == StorageTriangle::Full) {
        lower_entries.reserve(static_cast<std::size_t>(matrix.nonzeros()));
    }

    for (int row = 0; row < n; ++row) {
        for (std::int64_t p = matrix.row_ptr[static_cast<std::size_t>(row)];
             p < matrix.row_ptr[static_cast<std::size_t>(row) + 1]; ++p) {
            const int col = matrix.col_ind[static_cast<std::size_t>(p)];
            const double value = matrix.values[static_cast<std::size_t>(p)];
            if (triangle == StorageTriangle::Lower) {
                if (col > row) {
                    setError(error, "lower-triangular input contains an upper entry");
                    return Status::InvalidArgument;
                }
                upper_entries.push_back({col, row, value});
            } else if (triangle == StorageTriangle::Upper) {
                if (col < row) {
                    setError(error, "upper-triangular input contains a lower entry");
                    return Status::InvalidArgument;
                }
                upper_entries.push_back({row, col, value});
            } else {
                if (col >= row) {
                    upper_entries.push_back({row, col, value});
                } else {
                    lower_entries.push_back({col, row, value});
                }
            }
        }
    }

    compressEntries(upper_entries);

    if (triangle == StorageTriangle::Full) {
        compressEntries(lower_entries);
        std::size_t lower_index = 0;
        for (const Entry& upper : upper_entries) {
            if (upper.row == upper.col) {
                continue;
            }
            while (lower_index < lower_entries.size() &&
                   (lower_entries[lower_index].row < upper.row ||
                    (lower_entries[lower_index].row == upper.row &&
                     lower_entries[lower_index].col < upper.col))) {
                setError(error, "matrix pattern is not symmetric");
                return Status::NotSymmetric;
            }
            if (lower_index == lower_entries.size() ||
                lower_entries[lower_index].row != upper.row ||
                lower_entries[lower_index].col != upper.col) {
                setError(error, "matrix pattern is not symmetric");
                return Status::NotSymmetric;
            }
            if (!closeEnough(upper.value,
                             lower_entries[lower_index].value,
                             options_.symmetry_tolerance)) {
                setError(error, "matrix values are not symmetric");
                return Status::NotSymmetric;
            }
            ++lower_index;
        }
        if (lower_index != lower_entries.size()) {
            setError(error, "matrix pattern is not symmetric");
            return Status::NotSymmetric;
        }
    }

    bool found_diagonal = false;
    for (const Entry& entry : upper_entries) {
        if (entry.row == entry.col) {
            found_diagonal = true;
            break;
        }
    }

    std::vector<Entry> canonical;
    canonical.reserve(upper_entries.size() + (found_diagonal ? 0 : 1));
    std::size_t upper_index = 0;
    for (int row = 0; row < n; ++row) {
        bool row_has_diagonal = false;
        while (upper_index < upper_entries.size() &&
               upper_entries[upper_index].row == row) {
            const Entry& entry = upper_entries[upper_index++];
            row_has_diagonal = row_has_diagonal || entry.col == row;
            canonical.push_back(entry);
        }
        if (!row_has_diagonal) {
            canonical.push_back({row, row, 0.0});
        }
    }
    std::sort(canonical.begin(), canonical.end(), [](const Entry& a, const Entry& b) {
        if (a.row != b.row) {
            return a.row < b.row;
        }
        return a.col < b.col;
    });

    out_row_ptr->assign(static_cast<std::size_t>(n) + 1, 0);
    out_col->resize(canonical.size());
    out_values->resize(canonical.size());
    for (std::size_t i = 0; i < canonical.size(); ++i) {
        ++(*out_row_ptr)[static_cast<std::size_t>(canonical[i].row) + 1];
        (*out_col)[i] = canonical[i].col;
        (*out_values)[i] = canonical[i].value;
    }
    for (int i = 0; i < n; ++i) {
        (*out_row_ptr)[static_cast<std::size_t>(i) + 1] +=
            (*out_row_ptr)[static_cast<std::size_t>(i)];
    }
    return Status::Success;
}

Status SparseCholeskySolver::buildOrdering(std::string* error) {
    permutation_.clear();
    inverse_permutation_.clear();

    const Clock::time_point start = Clock::now();
    if (options_.ordering == Ordering::Natural) {
        permutation_.resize(static_cast<std::size_t>(n_));
        std::iota(permutation_.begin(), permutation_.end(), 0);
    } else {
        GraphView graph = makeGraph(canonical_row_ptr_, canonical_col_, n_);
        nestedDissectionOrder(graph, std::max(1, options_.leaf_size),
                              permutation_);
    }
    statistics_.ordering_nanoseconds = elapsedNanoseconds(start);

    if (static_cast<int>(permutation_.size()) != n_) {
        setError(error, "ordering did not produce a complete permutation");
        return Status::NumericalFailure;
    }
    std::vector<unsigned char> seen(static_cast<std::size_t>(n_), 0);
    for (int index : permutation_) {
        if (index < 0 || index >= n_ || seen[static_cast<std::size_t>(index)]) {
            setError(error, "ordering is not a permutation");
            return Status::NumericalFailure;
        }
        seen[static_cast<std::size_t>(index)] = 1;
    }
    inverse_permutation_.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i) {
        inverse_permutation_[static_cast<std::size_t>(
            permutation_[static_cast<std::size_t>(i)])] = i;
    }
    return Status::Success;
}

Status SparseCholeskySolver::analyze(const SparseMatrix& matrix,
                                     std::string* error) {
    reset();
    try {
        std::vector<std::int64_t> row_ptr;
        std::vector<int> col;
        std::vector<double> values;
        Status status = normalize(matrix, error, &row_ptr, &col, &values);
        if (status != Status::Success) {
            return status;
        }

        statistics_.input_nonzeros = matrix.nonzeros();
        canonical_row_ptr_.assign(row_ptr.begin(), row_ptr.end());
        canonical_col_ = std::move(col);
        canonical_values_ = std::move(values);
        n_ = matrix.rows;
        statistics_.factor_nonzeros = 0;
        statistics_.factor_bytes = 0;

        status = buildOrdering(error);
        if (status != Status::Success) {
            reset();
            return status;
        }

        const Clock::time_point ordering_end = Clock::now();
        std::vector<std::uint32_t> count(static_cast<std::size_t>(n_) + 1, 0);
        const int nnz = canonical_col_.size();
        for (int row = 0; row < n_; ++row) {
            for (int p = canonical_row_ptr_[static_cast<std::size_t>(row)];
                 p < canonical_row_ptr_[static_cast<std::size_t>(row) + 1];
                 ++p) {
                const int col = canonical_col_[static_cast<std::size_t>(p)];
                const int ordered_row =
                    row == col
                        ? inverse_permutation_[static_cast<std::size_t>(row)]
                        : std::max(
                              inverse_permutation_[static_cast<std::size_t>(row)],
                              inverse_permutation_[static_cast<std::size_t>(col)]);
                ++count[static_cast<std::size_t>(ordered_row) + 1];
            }
        }
        for (int i = 0; i < n_; ++i) {
            count[static_cast<std::size_t>(i) + 1] +=
                count[static_cast<std::size_t>(i)];
        }
        if (count.back() > std::numeric_limits<std::uint32_t>::max()) {
            setError(error, "matrix has too many nonzeros for 32-bit indexing");
            reset();
            return Status::OutOfMemory;
        }

        ordered_row_ptr_ = count;
        ordered_col_.resize(static_cast<std::size_t>(nnz));
        ordered_source_.resize(static_cast<std::size_t>(nnz));
        std::vector<std::uint32_t> cursor(count.begin(), count.end() - 1);
        std::vector<std::uint64_t> keys(static_cast<std::size_t>(nnz));
        for (int row = 0; row < n_; ++row) {
            for (int p = canonical_row_ptr_[static_cast<std::size_t>(row)];
                 p < canonical_row_ptr_[static_cast<std::size_t>(row) + 1];
                 ++p) {
                const int col = canonical_col_[static_cast<std::size_t>(p)];
                const int ordered_row =
                    row == col
                        ? inverse_permutation_[static_cast<std::size_t>(row)]
                        : std::max(
                              inverse_permutation_[static_cast<std::size_t>(row)],
                              inverse_permutation_[static_cast<std::size_t>(col)]);
                const int ordered_col =
                    row == col
                        ? ordered_row
                        : std::min(
                              inverse_permutation_[static_cast<std::size_t>(row)],
                              inverse_permutation_[static_cast<std::size_t>(col)]);
                const std::uint32_t position =
                    cursor[static_cast<std::size_t>(ordered_row)]++;
                ordered_col_[position] = ordered_col;
                ordered_source_[position] = static_cast<std::uint32_t>(p);
                keys[position] = (static_cast<std::uint64_t>(
                                      static_cast<std::uint32_t>(ordered_col))
                                  << 32U) |
                                 static_cast<std::uint32_t>(p);
            }
        }
        for (int row = 0; row < n_; ++row) {
            const std::uint32_t begin =
                ordered_row_ptr_[static_cast<std::size_t>(row)];
            const std::uint32_t end =
                ordered_row_ptr_[static_cast<std::size_t>(row) + 1];
            std::sort(keys.begin() + begin, keys.begin() + end);
            for (std::uint32_t p = begin; p < end; ++p) {
                ordered_col_[p] =
                    static_cast<int>(keys[p] >> 32U);
                ordered_source_[p] =
                    static_cast<std::uint32_t>(keys[p] & 0xffffffffU);
            }
        }

        status = buildSymbolic(error);
        if (status != Status::Success) {
            reset();
            return status;
        }
        (void)ordering_end;
        analyzed_ = true;
        factorized_ = false;
        return Status::Success;
    } catch (const std::bad_alloc&) {
        setError(error, "out of memory during sparse analysis");
        reset();
        return Status::OutOfMemory;
    } catch (const std::exception& exception) {
        setError(error, exception.what());
        reset();
        return Status::NumericalFailure;
    }
}

Status SparseCholeskySolver::analyze(const SparseMatrix& matrix,
                                     const std::vector<int>& permutation,
                                     std::string* error) {
    reset();
    if (static_cast<int>(permutation.size()) != matrix.rows) {
        setError(error, "custom ordering has the wrong dimension");
        return Status::DimensionMismatch;
    }
    try {
        std::vector<std::int64_t> row_ptr;
        std::vector<int> col;
        std::vector<double> values;
        Status status = normalize(matrix, error, &row_ptr, &col, &values);
        if (status != Status::Success) {
            return status;
        }
        canonical_row_ptr_.assign(row_ptr.begin(), row_ptr.end());
        canonical_col_ = std::move(col);
        canonical_values_ = std::move(values);
        n_ = matrix.rows;
        permutation_ = permutation;
        statistics_.input_nonzeros = matrix.nonzeros();
        statistics_.ordering_nanoseconds = 0;
        statistics_.factor_nonzeros = 0;
        statistics_.factor_bytes = 0;

        std::vector<unsigned char> seen(static_cast<std::size_t>(n_), 0);
        for (int index : permutation_) {
            if (index < 0 || index >= n_ ||
                seen[static_cast<std::size_t>(index)]) {
                setError(error, "custom ordering is not a permutation");
                reset();
                return Status::InvalidArgument;
            }
            seen[static_cast<std::size_t>(index)] = 1;
        }
        inverse_permutation_.resize(static_cast<std::size_t>(n_));
        for (int i = 0; i < n_; ++i) {
            inverse_permutation_[static_cast<std::size_t>(
                permutation_[static_cast<std::size_t>(i)])] = i;
        }

        std::vector<std::uint32_t> count(static_cast<std::size_t>(n_) + 1, 0);
        const int nnz = canonical_col_.size();
        for (int row = 0; row < n_; ++row) {
            for (int p = canonical_row_ptr_[static_cast<std::size_t>(row)];
                 p < canonical_row_ptr_[static_cast<std::size_t>(row) + 1];
                 ++p) {
                const int col = canonical_col_[static_cast<std::size_t>(p)];
                const int ordered_row =
                    std::max(
                        inverse_permutation_[static_cast<std::size_t>(row)],
                        inverse_permutation_[static_cast<std::size_t>(col)]);
                ++count[static_cast<std::size_t>(ordered_row) + 1];
            }
        }
        for (int i = 0; i < n_; ++i) {
            count[static_cast<std::size_t>(i) + 1] +=
                count[static_cast<std::size_t>(i)];
        }
        ordered_row_ptr_ = count;
        ordered_col_.resize(static_cast<std::size_t>(nnz));
        ordered_source_.resize(static_cast<std::size_t>(nnz));
        std::vector<std::uint32_t> cursor(count.begin(), count.end() - 1);
        std::vector<std::uint64_t> keys(static_cast<std::size_t>(nnz));
        for (int row = 0; row < n_; ++row) {
            for (int p = canonical_row_ptr_[static_cast<std::size_t>(row)];
                 p < canonical_row_ptr_[static_cast<std::size_t>(row) + 1];
                 ++p) {
                const int col = canonical_col_[static_cast<std::size_t>(p)];
                const int ordered_row =
                    std::max(
                        inverse_permutation_[static_cast<std::size_t>(row)],
                        inverse_permutation_[static_cast<std::size_t>(col)]);
                const int ordered_col =
                    std::min(
                        inverse_permutation_[static_cast<std::size_t>(row)],
                        inverse_permutation_[static_cast<std::size_t>(col)]);
                const std::uint32_t position =
                    cursor[static_cast<std::size_t>(ordered_row)]++;
                ordered_col_[position] = ordered_col;
                ordered_source_[position] = static_cast<std::uint32_t>(p);
                keys[position] =
                    (static_cast<std::uint64_t>(
                         static_cast<std::uint32_t>(ordered_col))
                     << 32U) |
                    static_cast<std::uint32_t>(p);
            }
        }
        for (int row = 0; row < n_; ++row) {
            const std::uint32_t begin =
                ordered_row_ptr_[static_cast<std::size_t>(row)];
            const std::uint32_t end =
                ordered_row_ptr_[static_cast<std::size_t>(row) + 1];
            std::sort(keys.begin() + begin, keys.begin() + end);
            for (std::uint32_t p = begin; p < end; ++p) {
                ordered_col_[p] = static_cast<int>(keys[p] >> 32U);
                ordered_source_[p] =
                    static_cast<std::uint32_t>(keys[p] & 0xffffffffU);
            }
        }

        status = buildSymbolic(error);
        if (status != Status::Success) {
            reset();
            return status;
        }
        analyzed_ = true;
        factorized_ = false;
        return Status::Success;
    } catch (const std::bad_alloc&) {
        setError(error, "out of memory during sparse analysis");
        reset();
        return Status::OutOfMemory;
    } catch (const std::exception& exception) {
        setError(error, exception.what());
        reset();
        return Status::NumericalFailure;
    }
}

Status SparseCholeskySolver::buildSymbolic(std::string* error) {
    const Clock::time_point start = Clock::now();
    factor_row_ptr_.clear();
    factor_col_packed_.clear();
    factor_values_.clear();
    diagonal_.clear();
    elimination_tree_.clear();
    mark_.clear();

    elimination_tree_.assign(static_cast<std::size_t>(n_), -1);
    std::vector<int> dsu(static_cast<std::size_t>(n_));
    std::iota(dsu.begin(), dsu.end(), 0);

    for (int row = 0; row < n_; ++row) {
        const std::uint32_t begin =
            ordered_row_ptr_[static_cast<std::size_t>(row)];
        const std::uint32_t end =
            ordered_row_ptr_[static_cast<std::size_t>(row) + 1];
        for (std::uint32_t p = begin; p < end; ++p) {
            const int col = ordered_col_[p];
            if (col >= row) {
                continue;
            }
            const int root = findRoot(dsu, col);
            if (root < row) {
                elimination_tree_[static_cast<std::size_t>(root)] = row;
                dsu[static_cast<std::size_t>(root)] = row;
            }
        }
    }

    factor_row_ptr_.resize(static_cast<std::size_t>(n_) + 1, 0);
    mark_.assign(static_cast<std::size_t>(n_), 0);
    std::vector<int> pattern;
    int stamp = 0;
    std::uint64_t factor_nnz = 0;
    for (int row = 0; row < n_; ++row) {
        ++stamp;
        pattern.clear();
        mark_[static_cast<std::size_t>(row)] = stamp;
        const std::uint32_t begin =
            ordered_row_ptr_[static_cast<std::size_t>(row)];
        const std::uint32_t end =
            ordered_row_ptr_[static_cast<std::size_t>(row) + 1];
        for (std::uint32_t p = begin; p < end; ++p) {
            int node = ordered_col_[p];
            if (node >= row) {
                continue;
            }
            while (node >= 0 && node < row &&
                   mark_[static_cast<std::size_t>(node)] != stamp) {
                mark_[static_cast<std::size_t>(node)] = stamp;
                pattern.push_back(node);
                node = elimination_tree_[static_cast<std::size_t>(node)];
            }
        }
        std::sort(pattern.begin(), pattern.end());
        factor_nnz += pattern.size();
        if (factor_nnz > std::numeric_limits<std::uint32_t>::max()) {
            setError(error, "fill-in exceeds 32-bit sparse indexing capacity");
            return Status::OutOfMemory;
        }
        factor_row_ptr_[static_cast<std::size_t>(row) + 1] =
            static_cast<std::uint32_t>(factor_nnz);
    }

    if (n_ > 0x00FFFFFF) {
        setError(error,
                 "matrix order exceeds the 24-bit symbolic index capacity");
        return Status::OutOfMemory;
    }
    factor_col_packed_.resize(static_cast<std::size_t>(factor_nnz) * 3U);
    std::uint32_t write = 0;
    for (int row = 0; row < n_; ++row) {
        ++stamp;
        pattern.clear();
        mark_[static_cast<std::size_t>(row)] = stamp;
        const std::uint32_t begin =
            ordered_row_ptr_[static_cast<std::size_t>(row)];
        const std::uint32_t end =
            ordered_row_ptr_[static_cast<std::size_t>(row) + 1];
        for (std::uint32_t p = begin; p < end; ++p) {
            int node = ordered_col_[p];
            if (node >= row) {
                continue;
            }
            while (node >= 0 && node < row &&
                   mark_[static_cast<std::size_t>(node)] != stamp) {
                mark_[static_cast<std::size_t>(node)] = stamp;
                pattern.push_back(node);
                node = elimination_tree_[static_cast<std::size_t>(node)];
            }
        }
        std::sort(pattern.begin(), pattern.end());
        for (int column : pattern) {
            setPackedIndex(factor_col_packed_, write++,
                           static_cast<std::uint32_t>(column));
        }
    }

    const Status status = buildSupernodes(error);
    if (status != Status::Success) {
        return status;
    }
    statistics_.factor_nonzeros =
        static_cast<std::int64_t>(factor_nnz) + static_cast<std::int64_t>(n_);
    statistics_.symbolic_nanoseconds = elapsedNanoseconds(start);
    return Status::Success;
}

Status SparseCholeskySolver::buildSupernodes(std::string* error) {
    supernodes_.clear();
    supernode_of_column_.clear();
    panel_rows_.clear();
    update_ptr_.clear();
    updates_.clear();
    factor_values_.clear();

    const std::uint32_t strict_nnz = factor_row_ptr_.empty()
                                         ? 0U
                                         : factor_row_ptr_.back();
    std::vector<std::uint32_t> column_count(static_cast<std::size_t>(n_), 0);
    for (std::uint32_t p = 0; p < strict_nnz; ++p) {
        ++column_count[static_cast<std::size_t>(
            packedIndex(factor_col_packed_, p))];
    }

    std::vector<int> first_columns;
    int first = 0;
    for (int column = 1; column < n_; ++column) {
        const bool merge =
            elimination_tree_[static_cast<std::size_t>(column - 1)] ==
                column &&
            column_count[static_cast<std::size_t>(column - 1)] ==
                column_count[static_cast<std::size_t>(column)] + 1;
        if (!merge) {
            first_columns.push_back(first);
            first = column;
        }
    }
    first_columns.push_back(first);

    supernodes_.resize(first_columns.size());
    supernode_of_column_.resize(static_cast<std::size_t>(n_));
    for (std::size_t index = 0; index < first_columns.size(); ++index) {
        const int first_column = first_columns[index];
        const int last_column =
            index + 1 < first_columns.size()
                ? first_columns[index + 1] - 1
                : n_ - 1;
        SupernodeInfo& supernode = supernodes_[index];
        supernode.first_column = first_column;
        supernode.last_column = last_column;
        supernode.width = last_column - first_column + 1;
        for (int column = first_column; column <= last_column; ++column) {
            supernode_of_column_[static_cast<std::size_t>(column)] =
                static_cast<int>(index);
        }
    }
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        const int parent_column = elimination_tree_[static_cast<std::size_t>(
            supernodes_[index].last_column)];
        supernodes_[index].parent =
            parent_column < 0
                ? -1
                : supernode_of_column_[static_cast<std::size_t>(parent_column)];
    }

    std::vector<std::uint32_t> row_counts(supernodes_.size(), 0);
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        row_counts[index] =
            static_cast<std::uint32_t>(supernodes_[index].width);
    }
    for (int row = 0; row < n_; ++row) {
        const std::uint32_t begin =
            factor_row_ptr_[static_cast<std::size_t>(row)];
        const std::uint32_t end =
            factor_row_ptr_[static_cast<std::size_t>(row) + 1];
        int previous_supernode = -1;
        for (std::uint32_t p = begin; p < end; ++p) {
            const int supernode =
                supernode_of_column_[static_cast<std::size_t>(
                    packedIndex(factor_col_packed_, p))];
            if (row > supernodes_[static_cast<std::size_t>(supernode)]
                          .last_column &&
                supernode != previous_supernode) {
                ++row_counts[static_cast<std::size_t>(supernode)];
                previous_supernode = supernode;
            }
        }
    }

    std::size_t total_rows = 0;
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        if (total_rows > std::numeric_limits<std::uint32_t>::max()) {
            setError(error, "supernode row index exceeds 32-bit capacity");
            return Status::OutOfMemory;
        }
        supernodes_[index].row_offset =
            static_cast<std::uint32_t>(total_rows);
        supernodes_[index].row_count =
            static_cast<int>(row_counts[index]);
        total_rows += static_cast<std::size_t>(row_counts[index]);
    }
    panel_rows_.assign(total_rows, 0);
    std::vector<std::uint32_t> row_cursor(supernodes_.size(), 0);
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        row_cursor[index] = supernodes_[index].row_offset;
        for (int column = supernodes_[index].first_column;
             column <= supernodes_[index].last_column; ++column) {
            panel_rows_[row_cursor[index]++] = column;
        }
    }
    for (int row = 0; row < n_; ++row) {
        const std::uint32_t begin =
            factor_row_ptr_[static_cast<std::size_t>(row)];
        const std::uint32_t end =
            factor_row_ptr_[static_cast<std::size_t>(row) + 1];
        int previous_supernode = -1;
        for (std::uint32_t p = begin; p < end; ++p) {
            const int supernode =
                supernode_of_column_[static_cast<std::size_t>(
                    packedIndex(factor_col_packed_, p))];
            if (row > supernodes_[static_cast<std::size_t>(supernode)]
                          .last_column &&
                supernode != previous_supernode) {
                panel_rows_[row_cursor[static_cast<std::size_t>(supernode)]++] =
                    row;
                previous_supernode = supernode;
            }
        }
    }

    factor_col_packed_.clear();
    factor_col_packed_.shrink_to_fit();
    factor_row_ptr_.clear();
    factor_row_ptr_.shrink_to_fit();
    elimination_tree_.clear();
    elimination_tree_.shrink_to_fit();
    mark_.clear();
    mark_.shrink_to_fit();
    column_count.clear();
    column_count.shrink_to_fit();
    row_counts.clear();
    row_counts.shrink_to_fit();

    std::size_t total_values = 0;
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        SupernodeInfo& supernode = supernodes_[index];
        supernode.value_offset = total_values;
        total_values += static_cast<std::size_t>(supernode.row_count) *
                        static_cast<std::size_t>(supernode.width);
    }

    std::vector<std::uint32_t> update_count(supernodes_.size(), 0);
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        const SupernodeInfo& supernode = supernodes_[index];
        int previous_supernode = -1;
        for (int local_row = supernode.width;
             local_row < supernode.row_count; ++local_row) {
            const int row =
                panel_rows_[supernode.row_offset +
                            static_cast<std::uint32_t>(local_row)];
            const int target =
                supernode_of_column_[static_cast<std::size_t>(row)];
            if (target != previous_supernode) {
                ++update_count[static_cast<std::size_t>(target)];
                previous_supernode = target;
            }
        }
    }
    update_ptr_.assign(supernodes_.size() + 1, 0);
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        update_ptr_[index + 1] =
            update_ptr_[index] + update_count[index];
    }
    updates_.resize(update_ptr_.back());
    std::vector<std::uint32_t> update_cursor(update_ptr_.begin(),
                                             update_ptr_.end() - 1);
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        const SupernodeInfo& supernode = supernodes_[index];
        int previous_supernode = -1;
        for (int local_row = supernode.width;
             local_row < supernode.row_count; ++local_row) {
            const int row =
                panel_rows_[supernode.row_offset +
                            static_cast<std::uint32_t>(local_row)];
            const int target =
                supernode_of_column_[static_cast<std::size_t>(row)];
            if (target != previous_supernode) {
                updates_[update_cursor[static_cast<std::size_t>(target)]++] =
                    static_cast<int>(index);
                previous_supernode = target;
            }
        }
    }
    for (std::size_t index = 0; index < supernodes_.size(); ++index) {
        supernodes_[index].update_offset = update_ptr_[index];
    }

    factor_values_.assign(total_values, 0.0);
    solve_workspace_.assign(static_cast<std::size_t>(n_), 0.0);
    diagonal_.clear();
    row_workspace_.clear();
    statistics_.factor_bytes =
        factor_values_.capacity() * sizeof(float) +
        panel_rows_.capacity() * sizeof(int) +
        updates_.capacity() * sizeof(int) +
        supernodes_.capacity() * sizeof(SupernodeInfo);
    return Status::Success;
}

Status SparseCholeskySolver::buildNumericValues(
    const std::vector<double>& canonical_values,
    std::string* error) {
    if (canonical_values.size() != canonical_col_.size()) {
        setError(error, "numeric value array has the wrong length");
        return Status::DimensionMismatch;
    }
    canonical_values_ = canonical_values;
    return Status::Success;
}

Status SparseCholeskySolver::numericFactor(std::string* error) {
    const Clock::time_point start = Clock::now();
    const double zero_tolerance = options_.pivot_tolerance;
    std::uint64_t operation_count = 0;
    std::uint64_t update_operation_count = 0;
    std::uint64_t dense_operation_count = 0;
    std::vector<int> left_positions;
    std::vector<int> right_positions;
    std::vector<int> update_column_positions;
    std::vector<int> update_target_columns;
    std::vector<const float*> update_left_rows;
    std::vector<const float*> update_right_rows;

    for (std::size_t snode_index = 0; snode_index < supernodes_.size();
         ++snode_index) {
        const SupernodeInfo& supernode = supernodes_[snode_index];
        const int width = supernode.width;
        const int row_count = supernode.row_count;
        float* values = factor_values_.data() + supernode.value_offset;
        std::fill(values, values + static_cast<std::size_t>(row_count) * width,
                  0.0);

        for (int local_row = 0; local_row < row_count; ++local_row) {
            const int row =
                panel_rows_[supernode.row_offset +
                            static_cast<std::uint32_t>(local_row)];
            const std::uint32_t begin =
                ordered_row_ptr_[static_cast<std::size_t>(row)];
            const std::uint32_t end =
                ordered_row_ptr_[static_cast<std::size_t>(row) + 1];
            for (std::uint32_t p = begin; p < end; ++p) {
                const int column = ordered_col_[p];
                if (column < supernode.first_column) {
                    continue;
                }
                if (column > supernode.last_column) {
                    break;
                }
                values[static_cast<std::size_t>(local_row) * width +
                       static_cast<std::size_t>(column -
                                                supernode.first_column)] +=
                    canonical_values_[ordered_source_[p]];
            }
        }

        for (std::uint32_t update_index = supernode.update_offset;
             update_index < update_ptr_[snode_index + 1]; ++update_index) {
            const SupernodeInfo& source =
                supernodes_[static_cast<std::size_t>(updates_[update_index])];
            const float* source_values =
                factor_values_.data() + source.value_offset;
            const int* source_rows =
                panel_rows_.data() + source.row_offset;

            update_column_positions.assign(static_cast<std::size_t>(width),
                                           -1);
            update_target_columns.clear();
            update_right_rows.clear();
            for (int column = 0; column < width; ++column) {
                const int global_column = supernode.first_column + column;
                const int* lower =
                    std::lower_bound(source_rows,
                                     source_rows + source.row_count,
                                     global_column);
                if (lower != source_rows + source.row_count &&
                    *lower == global_column) {
                    update_column_positions[static_cast<std::size_t>(column)] =
                        static_cast<int>(lower - source_rows);
                    update_target_columns.push_back(column);
                    update_right_rows.push_back(
                        source_values +
                        static_cast<std::size_t>(lower - source_rows) *
                            source.width);
                }
            }

            left_positions.clear();
            right_positions.clear();
            int left = 0;
            int right = 0;
            const int* target_rows =
                panel_rows_.data() + supernode.row_offset;
            while (left < row_count && right < source.row_count) {
                if (target_rows[left] < source_rows[right]) {
                    ++left;
                } else if (target_rows[left] > source_rows[right]) {
                    ++right;
                } else {
                    left_positions.push_back(left);
                    right_positions.push_back(right);
                    ++left;
                    ++right;
                }
            }

            if (update_target_columns.empty()) {
                continue;
            }
            update_left_rows.clear();
            update_left_rows.reserve(left_positions.size());
            for (std::size_t intersection = 0;
                 intersection < left_positions.size(); ++intersection) {
                update_left_rows.push_back(
                    source_values +
                    static_cast<std::size_t>(right_positions[intersection]) *
                        source.width);
            }
            subtractGramUpdateFast(
                values, width, left_positions.data(),
                update_left_rows.data(), update_right_rows.data(),
                update_target_columns.data(),
                static_cast<int>(update_left_rows.size()),
                static_cast<int>(update_target_columns.size()),
                source.width);
            operation_count +=
                static_cast<std::uint64_t>(update_left_rows.size()) *
                static_cast<std::uint64_t>(update_target_columns.size()) *
                static_cast<std::uint64_t>(source.width);
            update_operation_count +=
                static_cast<std::uint64_t>(update_left_rows.size()) *
                static_cast<std::uint64_t>(update_target_columns.size()) *
                static_cast<std::uint64_t>(source.width);
        }

        for (int column = 0; column < width; ++column) {
            float* diagonal_row =
                values + static_cast<std::size_t>(column) * width;
            double pivot =
                diagonal_row[column] -
                dotProduct(diagonal_row, diagonal_row, column);
            operation_count += static_cast<std::uint64_t>(column);
            dense_operation_count += static_cast<std::uint64_t>(column);
            if (!finiteValue(pivot)) {
                setError(error, "non-finite pivot encountered");
                return Status::NumericalFailure;
            }
            const double scale = std::max(1.0, std::abs(pivot));
            const double threshold = zero_tolerance * scale;
            if (pivot < -threshold) {
                setError(error, "negative pivot encountered");
                return Status::NotPositiveDefinite;
            }
            if (pivot <= threshold) {
                setError(error, "zero or near-zero pivot encountered");
                return Status::Singular;
            }
            const double diagonal = std::sqrt(pivot);
            diagonal_row[column] = diagonal;
            const double inverse_diagonal = 1.0 / diagonal;
            for (int row = column + 1; row < width; ++row) {
                float* target_row =
                    values + static_cast<std::size_t>(row) * width;
                target_row[column] =
                    (target_row[column] -
                     dotProduct(target_row, diagonal_row, column)) *
                    inverse_diagonal;
                operation_count += static_cast<std::uint64_t>(column);
                dense_operation_count += static_cast<std::uint64_t>(column);
            }
        }

        for (int local_row = width; local_row < row_count; ++local_row) {
            float* target_row =
                values + static_cast<std::size_t>(local_row) * width;
            for (int column = 0; column < width; ++column) {
                const float* diagonal_row =
                    values + static_cast<std::size_t>(column) * width;
                target_row[column] =
                    (target_row[column] -
                     dotProduct(target_row, diagonal_row, column)) /
                    diagonal_row[column];
                operation_count += static_cast<std::uint64_t>(column);
                dense_operation_count += static_cast<std::uint64_t>(column);
            }
        }
    }

    statistics_.numeric_nanoseconds = elapsedNanoseconds(start);
    statistics_.factor_operations = operation_count;
    statistics_.update_operations = update_operation_count;
    statistics_.dense_factor_operations = dense_operation_count;
    factorized_ = true;
    return Status::Success;
}

Status SparseCholeskySolver::factorize(const SparseMatrix& matrix,
                                       std::string* error) {
    try {
        if (!analyzed_) {
            const Status status = analyze(matrix, error);
            if (status != Status::Success) {
                return status;
            }
        }
        if (matrix.rows != n_ || matrix.cols != n_) {
            setError(error, "factorization matrix has the wrong dimension");
            return Status::DimensionMismatch;
        }

        std::vector<std::int64_t> row_ptr;
        std::vector<int> col;
        std::vector<double> values;
        Status status = normalize(matrix, error, &row_ptr, &col, &values);
        if (status != Status::Success) {
            return status;
        }
        if (row_ptr.size() != canonical_row_ptr_.size() ||
            !std::equal(row_ptr.begin(), row_ptr.end(),
                        canonical_row_ptr_.begin()) ||
            col != canonical_col_) {
            setError(error, "factorization structure does not match analysis");
            return Status::StructureMismatch;
        }

        canonical_values_ = std::move(values);
        statistics_.input_nonzeros = matrix.nonzeros();
        factorized_ = false;
        return numericFactor(error);
    } catch (const std::bad_alloc&) {
        setError(error, "out of memory during numeric factorization");
        factorized_ = false;
        return Status::OutOfMemory;
    } catch (const std::exception& exception) {
        setError(error, exception.what());
        factorized_ = false;
        return Status::NumericalFailure;
    }
}

Status SparseCholeskySolver::factorize(
    const std::vector<double>& canonical_upper_values,
    std::string* error) {
    if (!analyzed_) {
        setError(error, "symbolic analysis is required before factorization");
        return Status::NotAnalyzed;
    }
    try {
        const Status status = buildNumericValues(canonical_upper_values, error);
        if (status != Status::Success) {
            return status;
        }
        factorized_ = false;
        return numericFactor(error);
    } catch (const std::bad_alloc&) {
        setError(error, "out of memory during numeric factorization");
        factorized_ = false;
        return Status::OutOfMemory;
    } catch (const std::exception& exception) {
        setError(error, exception.what());
        factorized_ = false;
        return Status::NumericalFailure;
    }
}

Status SparseCholeskySolver::solveOne(const double* rhs,
                                      double* solution,
                                      bool refine,
                                      std::string* error) {
    if (!factorized_) {
        setError(error, "numeric factorization is required before solving");
        return Status::NotFactorized;
    }
    double* work = solve_workspace_.data();
    for (int row = 0; row < n_; ++row) {
        work[row] =
            rhs[permutation_[static_cast<std::size_t>(row)]];
    }

    for (std::size_t snode_index = 0;
         snode_index < supernodes_.size(); ++snode_index) {
        const SupernodeInfo& supernode = supernodes_[snode_index];
        const float* values =
            factor_values_.data() + supernode.value_offset;
        const int* rows = panel_rows_.data() + supernode.row_offset;
        const int width = supernode.width;
        for (int column = 0; column < width; ++column) {
            const int global_column = supernode.first_column + column;
            const double value =
                work[global_column] /
                values[static_cast<std::size_t>(column) * width + column];
            work[global_column] = value;
            for (int local_row = column + 1;
                 local_row < supernode.row_count; ++local_row) {
                work[rows[local_row]] -=
                    values[static_cast<std::size_t>(local_row) * width +
                           column] *
                    value;
            }
        }
    }

    for (std::size_t reverse = supernodes_.size(); reverse > 0; --reverse) {
        const SupernodeInfo& supernode = supernodes_[reverse - 1];
        const float* values =
            factor_values_.data() + supernode.value_offset;
        const int* rows = panel_rows_.data() + supernode.row_offset;
        const int width = supernode.width;
        for (int local_row = width;
             local_row < supernode.row_count; ++local_row) {
            const double value = work[rows[local_row]];
            const float* source_row =
                values + static_cast<std::size_t>(local_row) * width;
            for (int column = 0; column < width; ++column) {
                work[supernode.first_column + column] -=
                    source_row[column] * value;
            }
        }
        for (int column = width - 1; column >= 0; --column) {
            const int global_column = supernode.first_column + column;
            const float* diagonal_row =
                values + static_cast<std::size_t>(column) * width;
            const double value =
                work[global_column] /
                diagonal_row[column];
            work[global_column] = value;
            for (int local_row = 0; local_row < column; ++local_row) {
                work[supernode.first_column + local_row] -=
                    diagonal_row[local_row] * value;
            }
        }
    }

    for (int row = 0; row < n_; ++row) {
        solution[permutation_[static_cast<std::size_t>(row)]] = work[row];
    }

    if (!refine || options_.refinement_steps <= 0) {
        return Status::Success;
    }

    std::vector<long double> residual(static_cast<std::size_t>(n_));
    long double rhs_norm_squared = 0.0L;
    for (int i = 0; i < n_; ++i) {
        residual[static_cast<std::size_t>(i)] =
            static_cast<long double>(rhs[i]);
        rhs_norm_squared +=
            static_cast<long double>(rhs[i]) * static_cast<long double>(rhs[i]);
    }

    auto compute_residual = [&]() {
        std::fill(residual.begin(), residual.end(), 0.0L);
        for (int row = 0; row < n_; ++row) {
            for (int p = canonical_row_ptr_[static_cast<std::size_t>(row)];
                 p < canonical_row_ptr_[static_cast<std::size_t>(row) + 1];
                 ++p) {
                const int col = canonical_col_[static_cast<std::size_t>(p)];
                const long double a =
                    static_cast<long double>(canonical_values_[static_cast<std::size_t>(p)]);
                if (row == col) {
                    residual[static_cast<std::size_t>(row)] +=
                        a * static_cast<long double>(solution[row]);
                } else {
                    residual[static_cast<std::size_t>(row)] +=
                        a * static_cast<long double>(solution[col]);
                    residual[static_cast<std::size_t>(col)] +=
                        a * static_cast<long double>(solution[row]);
                }
            }
        }
    };

    compute_residual();
    long double previous_norm = 0.0L;
    for (int iteration = 0; iteration < options_.refinement_steps;
         ++iteration) {
        long double norm_squared = 0.0L;
        for (int i = 0; i < n_; ++i) {
            const long double value =
                static_cast<long double>(rhs[i]) -
                residual[static_cast<std::size_t>(i)];
            residual[static_cast<std::size_t>(i)] = value;
            norm_squared += value * value;
        }
        const long double norm = std::sqrt(norm_squared);
        const long double denominator =
            rhs_norm_squared > 0.0L ? std::sqrt(rhs_norm_squared) : 1.0L;
        if (norm / denominator <= options_.refinement_tolerance) {
            break;
        }
        if (iteration != 0 && norm >= previous_norm) {
            break;
        }
        previous_norm = norm;

        std::vector<double> correction_rhs(static_cast<std::size_t>(n_));
        for (int i = 0; i < n_; ++i) {
            correction_rhs[static_cast<std::size_t>(i)] =
                static_cast<double>(residual[static_cast<std::size_t>(i)]);
        }
        double* correction = solution;
        std::vector<double> correction_storage;
        if (options_.refinement_steps > 0) {
            correction_storage.resize(static_cast<std::size_t>(n_));
            correction = correction_storage.data();
        }
        const Status status = solveOne(correction_rhs.data(), correction, false,
                                       error);
        if (status != Status::Success) {
            return status;
        }
        for (int i = 0; i < n_; ++i) {
            solution[i] = static_cast<double>(
                static_cast<long double>(solution[i]) +
                static_cast<long double>(correction[i]));
        }
        compute_residual();
    }
    return Status::Success;
}

Status SparseCholeskySolver::solve(const double* rhs,
                                   double* solution,
                                   int rhs_count,
                                   int rhs_leading_dimension,
                                   int solution_leading_dimension,
                                   std::string* error) {
    if (!factorized_) {
        setError(error, "numeric factorization is required before solving");
        return Status::NotFactorized;
    }
    if (rhs == nullptr || solution == nullptr || rhs_count <= 0) {
        setError(error, "invalid right-hand side arguments");
        return Status::InvalidArgument;
    }
    if (rhs_leading_dimension == 0) {
        rhs_leading_dimension = n_;
    }
    if (solution_leading_dimension == 0) {
        solution_leading_dimension = n_;
    }
    if (rhs_leading_dimension < n_ || solution_leading_dimension < n_) {
        setError(error, "leading dimension is smaller than the matrix order");
        return Status::DimensionMismatch;
    }

    const Clock::time_point start = Clock::now();
    try {
        for (int rhs_index = 0; rhs_index < rhs_count; ++rhs_index) {
            const Status status =
                solveOne(rhs + static_cast<std::size_t>(rhs_index) *
                                   static_cast<std::size_t>(rhs_leading_dimension),
                         solution +
                             static_cast<std::size_t>(rhs_index) *
                                 static_cast<std::size_t>(
                                     solution_leading_dimension),
                         true, error);
            if (status != Status::Success) {
                statistics_.solve_nanoseconds += elapsedNanoseconds(start);
                return status;
            }
        }
    } catch (const std::bad_alloc&) {
        setError(error, "out of memory during solve");
        statistics_.solve_nanoseconds += elapsedNanoseconds(start);
        return Status::OutOfMemory;
    }
    statistics_.solve_nanoseconds += elapsedNanoseconds(start);
    return Status::Success;
}

Status SparseCholeskySolver::solve(const std::vector<double>& rhs,
                                   std::vector<double>& solution,
                                   int rhs_count,
                                   std::string* error) {
    if (rhs_count <= 0 ||
        rhs.size() != static_cast<std::size_t>(n_) *
                           static_cast<std::size_t>(rhs_count)) {
        setError(error, "right-hand side vector has the wrong length");
        return Status::DimensionMismatch;
    }
    solution.resize(rhs.size());
    return solve(rhs.data(), solution.data(), rhs_count, n_, n_, error);
}

void SparseCholeskySolver::clearFactor() {
    factor_row_ptr_.clear();
    factor_col_packed_.clear();
    factor_values_.clear();
    diagonal_.clear();
    row_workspace_.clear();
    solve_workspace_.clear();
    supernodes_.clear();
    supernode_of_column_.clear();
    panel_rows_.clear();
    update_ptr_.clear();
    updates_.clear();
    elimination_tree_.clear();
    mark_.clear();
    factorized_ = false;
}

void SparseCholeskySolver::reset() noexcept {
    n_ = 0;
    canonical_row_ptr_.clear();
    canonical_col_.clear();
    canonical_values_.clear();
    permutation_.clear();
    inverse_permutation_.clear();
    ordered_row_ptr_.clear();
    ordered_col_.clear();
    ordered_source_.clear();
    clearFactor();
    analyzed_ = false;
    statistics_ = Statistics{};
}

}  // namespace sparsedirect
