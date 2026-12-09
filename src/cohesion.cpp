#include "cohesion/cohesion.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <sys/resource.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif
#include <limits>
#include <new>
#include <numeric>

namespace cohesion {
namespace {

constexpr std::size_t kLowBlock = 64;

void release_process_memory() {
#if defined(__APPLE__)
    malloc_zone_pressure_relief(nullptr, 0);
#elif defined(__GLIBC__)
    malloc_trim(0);
#endif
}

std::uint32_t bits_for(std::uint64_t value_count) {
    if (value_count == 0) {
        return 1;
    }
    std::uint64_t x = value_count - 1;
    std::uint32_t bits = 0;
    while (x != 0) {
        ++bits;
        x >>= 1;
    }
    return bits == 0 ? 1 : bits;
}

std::uint64_t value_mask(std::uint32_t bits) {
    return bits >= 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1);
}

class PackedArray {
public:
    PackedArray() = default;

    PackedArray(std::size_t count, std::uint32_t bits)
        : count_(count), bits_(bits), words_(word_count(count, bits), 0) {}

    std::uint64_t get(std::size_t index) const noexcept {
        const std::uint64_t bit = static_cast<std::uint64_t>(index) * bits_;
        const std::size_t word = static_cast<std::size_t>(bit >> 6);
        const std::uint32_t shift = static_cast<std::uint32_t>(bit & 63);
        std::uint64_t value = words_[word] >> shift;
        if (shift + bits_ > 64) {
            value |= words_[word + 1] << (64 - shift);
        }
        return value & value_mask(bits_);
    }

    void set(std::size_t index, std::uint64_t value) noexcept {
        const std::uint64_t bit = static_cast<std::uint64_t>(index) * bits_;
        const std::size_t word = static_cast<std::size_t>(bit >> 6);
        const std::uint32_t shift = static_cast<std::uint32_t>(bit & 63);
        const std::uint64_t mask = value_mask(bits_);
        const std::uint64_t shifted_mask = mask << shift;
        std::uint64_t& first = words_[word];
        first = (first & ~shifted_mask) |
                ((static_cast<std::uint64_t>(value) & mask) << shift);
        if (shift + bits_ > 64) {
            const std::uint32_t remaining = shift + bits_ - 64;
            const std::uint64_t tail_mask = value_mask(remaining);
            std::uint64_t& second = words_[word + 1];
            second = (second & ~tail_mask) |
                     ((static_cast<std::uint64_t>(value) >> (64 - shift)) &
                      tail_mask);
        }
    }

    std::size_t size() const noexcept { return count_; }
    std::uint32_t bits() const noexcept { return bits_; }
    bool empty() const noexcept { return count_ == 0; }

    void swap(PackedArray& other) noexcept {
        std::swap(count_, other.count_);
        std::swap(bits_, other.bits_);
        words_.swap(other.words_);
    }

    void release() {
        count_ = 0;
        bits_ = 0;
        std::vector<std::uint64_t>().swap(words_);
    }

private:
    static std::size_t word_count(std::size_t count, std::uint32_t bits) {
        if (count == 0) {
            return 0;
        }
        return static_cast<std::size_t>(
                   (static_cast<std::uint64_t>(count) * bits + 63) >> 6) +
               1;
    }

    std::size_t count_ = 0;
    std::uint32_t bits_ = 0;
    std::vector<std::uint64_t> words_;
};

struct Graph {
    std::uint32_t vertex_count = 0;
    std::size_t edge_count = 0;
    std::uint32_t vertex_bits = 1;
    std::uint32_t index_bits = 1;

    std::vector<std::uint32_t> low_begin;
    std::vector<std::uint32_t> low_end;
    std::vector<std::uint32_t> block_low;
    std::vector<std::uint32_t> offsets;
    std::vector<std::uint32_t> out_start;

    PackedArray high;
    PackedArray edge_low;
    std::vector<std::uint32_t> adjacency;
    const std::uint32_t* borrowed_endpoints = nullptr;

    std::uint32_t low_of(std::size_t edge) const noexcept {
        return borrowed_endpoints != nullptr
                   ? borrowed_endpoints[2 * edge]
                   : static_cast<std::uint32_t>(edge_low.get(edge));
    }

    std::uint32_t high_of(std::size_t edge) const noexcept {
        return borrowed_endpoints != nullptr
                   ? borrowed_endpoints[2 * edge + 1]
                   : static_cast<std::uint32_t>(high.get(edge));
    }

    std::uint32_t find_low(std::size_t edge) const noexcept {
        if (borrowed_endpoints != nullptr) {
            return borrowed_endpoints[2 * edge];
        }
        if (!edge_low.empty()) {
            return static_cast<std::uint32_t>(edge_low.get(edge));
        }
        const std::size_t block = edge / kLowBlock;
        std::uint32_t low = block_low[block];
        std::uint32_t hi =
            block + 1 < block_low.size()
                ? block_low[block + 1]
                : static_cast<std::uint32_t>(vertex_count - 1);
        while (low < hi) {
            const std::uint32_t mid = low + (hi - low + 1) / 2;
            if (low_begin[mid] <= edge) {
                low = mid;
            } else {
                hi = mid - 1;
            }
        }
        return low;
    }

    std::uint32_t neighbor(std::uint32_t vertex,
                           std::size_t position) const noexcept {
        const std::uint32_t edge = adjacency[position];
        if (borrowed_endpoints != nullptr) {
            const std::uint32_t low = borrowed_endpoints[2 * edge];
            const std::uint32_t high = borrowed_endpoints[2 * edge + 1];
            return low == vertex ? high : low;
        }
        if (position >= out_start[vertex]) {
            return high_of(edge);
        }
        return find_low(edge);
    }

    std::uint32_t find_edge(std::uint32_t a, std::uint32_t b) const noexcept {
        const std::uint32_t low = a < b ? a : b;
        const std::uint32_t high_value = a < b ? b : a;
        std::uint32_t lo = low_begin[low];
        const std::uint32_t range_end = low_end[low];
        std::uint32_t hi = range_end;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo) / 2;
            const std::uint32_t value = high.get(mid);
            if (value < high_value) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        if (lo < range_end && high.get(lo) == high_value) {
            return lo;
        }
        return static_cast<std::uint32_t>(edge_count);
    }

    void release_topology() {
        low_begin.clear();
        low_begin.shrink_to_fit();
        low_end.clear();
        low_end.shrink_to_fit();
        block_low.clear();
        block_low.shrink_to_fit();
        offsets.clear();
        offsets.shrink_to_fit();
        out_start.clear();
        out_start.shrink_to_fit();
        edge_low.release();
        std::vector<std::uint32_t>().swap(adjacency);
    }

    void release_csr() {
        offsets.clear();
        offsets.shrink_to_fit();
        out_start.clear();
        out_start.shrink_to_fit();
        std::vector<std::uint32_t>().swap(adjacency);
    }

    void release_edge_ranges() {
        low_begin.clear();
        low_begin.shrink_to_fit();
        low_end.clear();
        low_end.shrink_to_fit();
        block_low.clear();
        block_low.shrink_to_fit();
    }
};

struct NormalizedEdges {
    std::uint32_t vertex_bits = 1;
    std::size_t count = 0;
    std::vector<std::uint64_t> keys;
    NormalizationStats stats;
};

std::uint32_t low_of_key(std::uint64_t key, std::uint32_t vertex_bits) {
    return static_cast<std::uint32_t>(key >> vertex_bits);
}

std::uint32_t high_of_key(std::uint64_t key, std::uint32_t vertex_bits) {
    return static_cast<std::uint32_t>(key & value_mask(vertex_bits));
}

void radix_sort_keys(std::vector<std::uint64_t>& keys, std::uint32_t key_bits,
                     std::vector<std::uint64_t>& scratch) {
    if (keys.size() < 4096) {
        std::sort(keys.begin(), keys.end());
        return;
    }
    if (!keys.empty()) {
        scratch.resize(keys.size());
    }
    const std::uint32_t passes = (key_bits + 15) / 16;
    std::uint32_t shift = 0;
    for (std::uint32_t pass = 0; pass < passes; ++pass) {
        std::uint32_t counts[1u << 16] = {};
        for (std::uint64_t key : keys) {
            ++counts[(key >> shift) & 0xFFFFu];
        }
        std::uint32_t position = 0;
        for (std::uint32_t& count : counts) {
            const std::uint32_t start = position;
            position += count;
            count = start;
        }
        for (std::uint64_t key : keys) {
            const std::uint32_t digit = (key >> shift) & 0xFFFFu;
            scratch[counts[digit]++] = key;
        }
        keys.swap(scratch);
        shift += 16;
    }
}

NormalizedEdges normalize_edges(std::uint32_t vertex_count, EdgeList input,
                                const Options& options) {
    if (input.edge_count != 0 && input.endpoints == nullptr) {
        throw CohesionError(ErrorCode::invalid_argument,
                            "edge endpoint buffer is null");
    }
    if (input.stride < 2) {
        throw CohesionError(ErrorCode::invalid_argument,
                            "edge stride must be at least two");
    }

    NormalizedEdges normalized;
    normalized.vertex_bits = bits_for(vertex_count);
    normalized.stats.input_edges = input.edge_count;

    std::vector<std::uint64_t> keys;
    keys.reserve(input.edge_count);

    for (std::size_t i = 0; i < input.edge_count; ++i) {
        const std::uint32_t a = input.endpoints[i * input.stride];
        const std::uint32_t b = input.endpoints[i * input.stride + 1];
        if (a >= vertex_count || b >= vertex_count) {
            if (options.strict_vertex_ids) {
                const std::uint32_t bad = a >= vertex_count ? a : b;
                throw CohesionError(
                    ErrorCode::vertex_out_of_range,
                    "edge " + std::to_string(i) + " references vertex " +
                        std::to_string(bad) + " outside [0, " +
                        std::to_string(vertex_count) + ")");
            }
            ++normalized.stats.invalid_vertex_edges;
            continue;
        }
        if (a == b) {
            ++normalized.stats.ignored_self_loops;
            continue;
        }
        const std::uint32_t low = a < b ? a : b;
        const std::uint32_t high = a < b ? b : a;
        keys.push_back((static_cast<std::uint64_t>(low)
                        << normalized.vertex_bits) |
                       static_cast<std::uint64_t>(high));
    }

    std::vector<std::uint64_t> scratch;
    radix_sort_keys(keys, normalized.vertex_bits * 2, scratch);
    std::vector<std::uint64_t>().swap(scratch);

    if (!keys.empty()) {
        std::size_t unique = 1;
        for (std::size_t i = 1; i < keys.size(); ++i) {
            if (keys[i] != keys[unique - 1]) {
                keys[unique++] = keys[i];
            }
        }
        normalized.stats.duplicate_edges = keys.size() - unique;
        keys.resize(unique);
    }

    normalized.count = keys.size();
    normalized.stats.unique_edges = normalized.count;
    normalized.keys.swap(keys);
    if (normalized.count >= std::numeric_limits<std::uint32_t>::max()) {
        throw CohesionError(ErrorCode::graph_too_large,
                            "the compact graph representation supports fewer "
                            "than 2^32-1 unique edges");
    }

    return normalized;
}

Graph build_graph(const NormalizedEdges& normalized,
                  std::uint32_t vertex_count) {
    Graph graph;
    graph.vertex_count = vertex_count;
    graph.edge_count = normalized.count;
    graph.vertex_bits = normalized.vertex_bits;
    graph.index_bits = bits_for(normalized.count + 1);

    const std::size_t edge_count = normalized.count;
    const std::size_t directed_entries = edge_count * 2;
    if (directed_entries >=
        static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        throw CohesionError(
            ErrorCode::graph_too_large,
            "the compact CSR representation supports fewer than 2^32 directed "
            "incidences");
    }

    graph.low_begin.assign(vertex_count, 0);
    graph.low_end.assign(vertex_count, 0);
    std::size_t edge = 0;
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        graph.low_begin[u] = static_cast<std::uint32_t>(edge);
        while (edge < edge_count &&
               low_of_key(normalized.keys[edge], graph.vertex_bits) == u) {
            ++edge;
        }
        graph.low_end[u] = static_cast<std::uint32_t>(edge);
    }

    graph.block_low.assign((edge_count + kLowBlock - 1) / kLowBlock, 0);
    std::vector<std::uint32_t> degree(vertex_count, 0);
    std::vector<std::uint32_t> incoming(vertex_count, 0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t low =
            low_of_key(normalized.keys[e], graph.vertex_bits);
        const std::uint32_t high =
            high_of_key(normalized.keys[e], graph.vertex_bits);
        ++degree[low];
        ++degree[high];
        ++incoming[high];
        if ((e & (kLowBlock - 1)) == 0) {
            graph.block_low[e / kLowBlock] = low;
        }
    }

    graph.offsets.assign(static_cast<std::size_t>(vertex_count) + 1, 0);
    std::uint64_t total = 0;
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        graph.offsets[u] = static_cast<std::uint32_t>(total);
        total += degree[u];
    }
    graph.offsets[vertex_count] = static_cast<std::uint32_t>(total);

    graph.out_start.assign(vertex_count, 0);
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        graph.out_start[u] = graph.offsets[u] + incoming[u];
    }

    // Reuse degree as the CSR insertion cursor.
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        degree[u] = graph.offsets[u];
    }
    graph.adjacency.assign(directed_entries, 0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t low =
            low_of_key(normalized.keys[e], graph.vertex_bits);
        const std::uint32_t high =
            high_of_key(normalized.keys[e], graph.vertex_bits);
        graph.adjacency[degree[low]++] = static_cast<std::uint32_t>(e);
        graph.adjacency[degree[high]++] = static_cast<std::uint32_t>(e);
    }

    std::vector<std::uint32_t>().swap(degree);
    std::vector<std::uint32_t>().swap(incoming);
    graph.high = PackedArray(edge_count, graph.vertex_bits);
    for (std::size_t e = 0; e < edge_count; ++e) {
        graph.high.set(
            e, high_of_key(normalized.keys[e], graph.vertex_bits));
    }

    return graph;
}

void build_edge_low_values(Graph& graph) {
    graph.edge_low = PackedArray(graph.edge_count, graph.vertex_bits);
    for (std::uint32_t e = 0; e < graph.edge_count; ++e) {
        const std::size_t block = e / kLowBlock;
        std::uint32_t low = graph.block_low[block];
        std::uint32_t hi =
            block + 1 < graph.block_low.size()
                ? graph.block_low[block + 1]
                : static_cast<std::uint32_t>(graph.vertex_count - 1);
        while (low < hi) {
            const std::uint32_t mid = low + (hi - low + 1) / 2;
            if (graph.low_begin[mid] <= e) {
                low = mid;
            } else {
                hi = mid - 1;
            }
        }
        graph.edge_low.set(e, low);
    }
}

std::vector<std::uint32_t> compute_core_numbers(const Graph& graph,
                                                std::uint32_t& max_core) {
    const std::uint32_t n = graph.vertex_count;
    std::vector<std::uint32_t> core(n, 0);
    if (n == 0) {
        max_core = 0;
        return core;
    }

    std::vector<std::uint32_t> degree(n, 0);
    std::vector<std::uint32_t> next(n, 0);
    std::vector<std::uint32_t> prev(n, 0);
    std::uint32_t max_degree = 0;
    for (std::uint32_t v = 0; v < n; ++v) {
        degree[v] = graph.offsets[v + 1] - graph.offsets[v];
        max_degree = std::max(max_degree, degree[v]);
    }

    std::vector<std::uint32_t> head(
        static_cast<std::size_t>(max_degree) + 1,
        std::numeric_limits<std::uint32_t>::max());

    auto link = [&](std::uint32_t v, std::uint32_t bucket) {
        next[v] = head[bucket];
        prev[v] = std::numeric_limits<std::uint32_t>::max();
        if (head[bucket] != std::numeric_limits<std::uint32_t>::max()) {
            prev[head[bucket]] = v;
        }
        head[bucket] = v;
    };
    auto unlink = [&](std::uint32_t v, std::uint32_t bucket) {
        const std::uint32_t p = prev[v];
        const std::uint32_t q = next[v];
        if (p == std::numeric_limits<std::uint32_t>::max()) {
            head[bucket] = q;
        } else {
            next[p] = q;
        }
        if (q != std::numeric_limits<std::uint32_t>::max()) {
            prev[q] = p;
        }
    };

    for (std::uint32_t v = 0; v < n; ++v) {
        link(v, degree[v]);
    }

    for (std::uint32_t d = 0; d <= max_degree; ++d) {
        while (head[d] != std::numeric_limits<std::uint32_t>::max()) {
            const std::uint32_t v = head[d];
            unlink(v, d);
            core[v] = d;
            for (std::uint32_t p = graph.offsets[v];
                 p < graph.offsets[v + 1]; ++p) {
                const std::uint32_t w = graph.neighbor(v, p);
                if (degree[w] > d) {
                    const std::uint32_t old_bucket = degree[w];
                    unlink(w, old_bucket);
                    degree[w] = old_bucket - 1;
                    link(w, degree[w]);
                }
            }
        }
    }

    max_core = 0;
    for (std::uint32_t value : core) {
        max_core = std::max(max_core, value);
    }
    return core;
}

std::vector<std::uint32_t> make_degree_ranks(const Graph& graph) {
    const std::uint32_t n = graph.vertex_count;
    std::vector<std::uint32_t> order(n);
    std::iota(order.begin(), order.end(), std::uint32_t{0});
    std::sort(order.begin(), order.end(),
              [&](std::uint32_t a, std::uint32_t b) {
                  const std::uint32_t da =
                      graph.offsets[a + 1] - graph.offsets[a];
                  const std::uint32_t db =
                      graph.offsets[b + 1] - graph.offsets[b];
                  return da == db ? a < b : da < db;
              });
    std::vector<std::uint32_t> rank(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        rank[order[i]] = i;
    }
    return rank;
}

struct ForwardGraph {
    bool in_place = false;
    std::vector<std::uint32_t> offsets;
    PackedArray packed_targets;
    PackedArray edges;
};

std::vector<std::uint64_t> build_forward_bloom(
    const ForwardGraph& forward, std::uint32_t vertex_count) {
    std::vector<std::uint64_t> bloom(
        static_cast<std::size_t>(vertex_count) * 2, 0);
    auto hash = [](std::uint32_t value) {
        return (value * 0x9E3779B1u) >> 25;
    };
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        for (std::uint32_t p = forward.offsets[u];
             p < forward.offsets[u + 1]; ++p) {
            const std::uint32_t h = static_cast<std::uint32_t>(
                hash(static_cast<std::uint32_t>(
                    forward.packed_targets.get(p))));
            bloom[static_cast<std::size_t>(u) * 2 + (h >> 6)] |=
                std::uint64_t{1} << (h & 63);
        }
    }
    return bloom;
}

struct TriangleIndex {
    bool sparse = false;
    std::vector<std::uint32_t> keys;
    std::vector<std::uint32_t> starts;
    PackedArray offsets;
    PackedArray pairs;

    bool range(std::uint32_t edge, std::uint32_t& begin,
               std::uint32_t& end) const {
        if (sparse) {
            auto it = std::lower_bound(keys.begin(), keys.end(), edge);
            if (it == keys.end() || *it != edge) {
                return false;
            }
            const std::size_t index = static_cast<std::size_t>(it - keys.begin());
            begin = starts[index];
            end = starts[index + 1];
            return true;
        }
        begin = static_cast<std::uint32_t>(offsets.get(edge));
        end = static_cast<std::uint32_t>(offsets.get(edge + 1));
        return begin != end;
    }

    std::uint32_t count(std::uint32_t edge) const {
        std::uint32_t begin = 0;
        std::uint32_t end = 0;
        return range(edge, begin, end) ? end - begin : 0;
    }
};

ForwardGraph build_forward_graph(const Graph& graph,
                                 const std::vector<std::uint32_t>& rank) {
    ForwardGraph forward;
    const std::uint32_t n = graph.vertex_count;
    forward.offsets.assign(static_cast<std::size_t>(n) + 1, 0);

    std::uint32_t produced = 0;
    for (std::uint32_t u = 0; u < n; ++u) {
        forward.offsets[u] = produced;
        for (std::uint32_t p = graph.offsets[u];
             p < graph.offsets[u + 1]; ++p) {
            if (rank[graph.neighbor(u, p)] > rank[u]) {
                ++produced;
            }
        }
    }
    forward.offsets[n] = produced;
    forward.packed_targets = PackedArray(produced, graph.vertex_bits);
    forward.edges = PackedArray(produced, graph.index_bits);

    for (std::uint32_t u = 0; u < n; ++u) {
        std::uint32_t cursor = forward.offsets[u];
        for (std::uint32_t p = graph.offsets[u];
             p < graph.offsets[u + 1]; ++p) {
            const std::uint32_t target = graph.neighbor(u, p);
            if (rank[target] > rank[u]) {
                const std::uint32_t edge = graph.adjacency[p];
                forward.packed_targets.set(cursor, target);
                forward.edges.set(cursor, edge);
                ++cursor;
            }
        }
    }
    return forward;
}

ForwardGraph build_forward_inplace(Graph& graph,
                                   const std::vector<std::uint32_t>& rank) {
    ForwardGraph forward;
    forward.in_place = true;
    for (std::uint32_t u = 0; u < graph.vertex_count; ++u) {
        std::uint32_t write = graph.offsets[u];
        for (std::uint32_t p = graph.offsets[u];
             p < graph.offsets[u + 1]; ++p) {
            const std::uint32_t edge = graph.adjacency[p];
            const std::uint32_t target = graph.neighbor(u, p);
            if (rank[target] > rank[u]) {
                graph.adjacency[write++] = edge;
            }
        }
        graph.out_start[u] = write;
    }
    return forward;
}

std::uint64_t count_triangles(const Graph& graph,
                              const std::vector<std::uint32_t>& rank,
                              const ForwardGraph& forward,
                              PackedArray& support,
                              std::vector<std::uint32_t>* triangle_edges,
                              PackedArray* edge_triangle_counts) {
    std::uint64_t triangle_count = 0;
    std::uint64_t comparisons = 0;
    const std::vector<std::uint64_t> bloom =
        build_forward_bloom(forward, graph.vertex_count);

    auto increment = [&](std::uint32_t edge) {
        support.set(edge, support.get(edge) + 1);
    };
    auto record_triangle = [&](std::uint32_t edge, std::uint32_t e1,
                               std::uint32_t e2) {
        increment(edge);
        increment(e1);
        increment(e2);
        if (triangle_edges != nullptr) {
            triangle_edges->push_back(edge);
            triangle_edges->push_back(e1);
            triangle_edges->push_back(e2);
        }
        if (edge_triangle_counts != nullptr) {
            edge_triangle_counts->set(
                edge, edge_triangle_counts->get(edge) + 1);
            edge_triangle_counts->set(
                e1, edge_triangle_counts->get(e1) + 1);
            edge_triangle_counts->set(
                e2, edge_triangle_counts->get(e2) + 1);
        }
        ++triangle_count;
    };

    for (std::uint32_t edge = 0; edge < graph.edge_count; ++edge) {
        const std::uint32_t low = graph.low_of(edge);
        const std::uint32_t high = graph.high_of(edge);
        std::uint32_t u = low;
        std::uint32_t v = high;
        if (rank[u] > rank[v]) {
            std::swap(u, v);
        }

        std::uint32_t start_u = forward.offsets[u];
        std::uint32_t start_v = forward.offsets[v];
        const std::uint32_t end_u = forward.offsets[u + 1];
        const std::uint32_t end_v = forward.offsets[v + 1];
        const std::uint32_t len_u = end_u - start_u;
        const std::uint32_t len_v = end_v - start_v;
        if (len_u == 0 || len_v == 0) {
            continue;
        }

        if (std::min(len_u, len_v) <= 24) {
            std::uint32_t probe = u;
            std::uint32_t other = v;
            std::uint32_t probe_start = start_u;
            std::uint32_t probe_end = end_u;
            std::uint32_t other_start = start_v;
            std::uint32_t other_end = end_v;
            if (len_u > len_v) {
                std::swap(probe, other);
                std::swap(probe_start, other_start);
                std::swap(probe_end, other_end);
            }
            const std::uint64_t* other_bloom =
                &bloom[static_cast<std::size_t>(other) * 2];
            for (std::uint32_t p = probe_start; p < probe_end; ++p) {
                const std::uint32_t target = static_cast<std::uint32_t>(
                    forward.packed_targets.get(p));
                const std::uint32_t hash =
                    (target * 0x9E3779B1u) >> 25;
                ++comparisons;
                if ((other_bloom[hash >> 6] &
                     (std::uint64_t{1} << (hash & 63))) == 0) {
                    continue;
                }
                std::uint32_t lo = other_start;
                std::uint32_t hi = other_end;
                while (lo < hi) {
                    const std::uint32_t mid = lo + (hi - lo) / 2;
                    if (static_cast<std::uint32_t>(
                            forward.packed_targets.get(mid)) < target) {
                        lo = mid + 1;
                    } else {
                        hi = mid;
                    }
                }
                if (lo < other_end &&
                    static_cast<std::uint32_t>(
                        forward.packed_targets.get(lo)) == target) {
                    record_triangle(
                        edge,
                        static_cast<std::uint32_t>(forward.edges.get(p)),
                        static_cast<std::uint32_t>(forward.edges.get(lo)));
                }
            }
        } else {
            std::uint32_t i = start_u;
            std::uint32_t j = start_v;
            while (i < end_u && j < end_v) {
                ++comparisons;
                const std::uint32_t tu = static_cast<std::uint32_t>(
                    forward.packed_targets.get(i));
                const std::uint32_t tv = static_cast<std::uint32_t>(
                    forward.packed_targets.get(j));
                if (tu < tv) {
                    ++i;
                } else if (tv < tu) {
                    ++j;
                } else {
                    record_triangle(
                        edge,
                        static_cast<std::uint32_t>(forward.edges.get(i)),
                        static_cast<std::uint32_t>(forward.edges.get(j)));
                    ++i;
                    ++j;
                }
            }
        }
    }
    if (std::getenv("COHESION_PROFILE") != nullptr) {
        std::fprintf(stderr, "profile forward-edges=%u comparisons=%llu\n",
                     forward.offsets[graph.vertex_count],
                     static_cast<unsigned long long>(comparisons));
    }
    return triangle_count;
}

std::uint64_t count_triangles_inplace(
    const Graph& graph, PackedArray& support,
    std::vector<std::uint32_t>* triangle_edges) {
    std::vector<std::uint64_t> bloom(graph.vertex_count, 0);
    for (std::uint32_t u = 0; u < graph.vertex_count; ++u) {
        for (std::uint32_t p = graph.offsets[u];
             p < graph.out_start[u]; ++p) {
            const std::uint32_t target = graph.neighbor(u, p);
            const std::uint32_t hash = (target * 0x9E3779B1u) >> 26;
            bloom[u] |= std::uint64_t{1} << hash;
        }
    }

    std::uint64_t common_count = 0;
    std::uint64_t comparisons = 0;
    for (std::uint32_t edge = 0; edge < graph.edge_count; ++edge) {
        const std::uint32_t low = graph.low_of(edge);
        const std::uint32_t high = graph.high_of(edge);
        std::uint32_t probe = low;
        std::uint32_t other = high;
        std::uint32_t probe_start = graph.offsets[low];
        std::uint32_t probe_end = graph.out_start[low];
        std::uint32_t other_start = graph.offsets[high];
        std::uint32_t other_end = graph.out_start[high];
        if (probe_end - probe_start > other_end - other_start) {
            std::swap(probe, other);
            std::swap(probe_start, other_start);
            std::swap(probe_end, other_end);
        }
        for (std::uint32_t p = probe_start; p < probe_end; ++p) {
            const std::uint32_t target = graph.neighbor(probe, p);
            const std::uint32_t hash = (target * 0x9E3779B1u) >> 26;
            ++comparisons;
            if ((bloom[other] & (std::uint64_t{1} << hash)) == 0) {
                continue;
            }
            std::uint32_t lo = other_start;
            std::uint32_t hi = other_end;
            while (lo < hi) {
                const std::uint32_t mid = lo + (hi - lo) / 2;
                if (graph.neighbor(other, mid) < target) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            if (lo < other_end && graph.neighbor(other, lo) == target) {
                const std::uint32_t e1 = graph.adjacency[p];
                const std::uint32_t e2 = graph.adjacency[lo];
                support.set(edge, support.get(edge) + 1);
                support.set(e1, support.get(e1) + 1);
                support.set(e2, support.get(e2) + 1);
                ++common_count;
                if (triangle_edges != nullptr) {
                    triangle_edges->push_back(edge);
                    triangle_edges->push_back(e1);
                    triangle_edges->push_back(e2);
                }
            }
        }
    }
    if (std::getenv("COHESION_PROFILE") != nullptr) {
        std::fprintf(stderr, "profile edge-comparisons=%llu\n",
                     static_cast<unsigned long long>(comparisons));
    }
    return common_count;
}

std::uint64_t count_triangles_by_edges(
    const Graph& graph, PackedArray& support,
    std::vector<std::uint32_t>* triangle_edges) {
    std::vector<std::uint64_t> bloom(
        static_cast<std::size_t>(graph.vertex_count) * 2, 0);
    for (std::uint32_t u = 0; u < graph.vertex_count; ++u) {
        std::uint64_t* bits =
            &bloom[static_cast<std::size_t>(u) * 2];
        for (std::uint32_t p = graph.offsets[u];
             p < graph.offsets[u + 1]; ++p) {
            const std::uint32_t target = graph.neighbor(u, p);
            const std::uint32_t hash = (target * 0x9E3779B1u) >> 25;
            bits[hash >> 6] |= std::uint64_t{1} << (hash & 63);
        }
    }

    std::uint64_t common_count = 0;
    std::uint64_t comparisons = 0;
    for (std::uint32_t edge = 0; edge < graph.edge_count; ++edge) {
        const std::uint32_t low = graph.low_of(edge);
        const std::uint32_t high = graph.high_of(edge);
        std::uint32_t probe = low;
        std::uint32_t other = high;
        std::uint32_t probe_start = graph.offsets[low];
        std::uint32_t probe_end = graph.offsets[low + 1];
        std::uint32_t other_start = graph.offsets[high];
        std::uint32_t other_end = graph.offsets[high + 1];
        if (probe_end - probe_start > other_end - other_start) {
            std::swap(probe, other);
            std::swap(probe_start, other_start);
            std::swap(probe_end, other_end);
        }
        const std::uint64_t* other_bloom =
            &bloom[static_cast<std::size_t>(other) * 2];
        for (std::uint32_t p = probe_start; p < probe_end; ++p) {
            const std::uint32_t target = graph.neighbor(probe, p);
            const std::uint32_t hash = (target * 0x9E3779B1u) >> 25;
            ++comparisons;
            if ((other_bloom[hash >> 6] &
                 (std::uint64_t{1} << (hash & 63))) == 0) {
                continue;
            }
            std::uint32_t lo = other_start;
            std::uint32_t hi = other_end;
            while (lo < hi) {
                const std::uint32_t mid = lo + (hi - lo) / 2;
                const std::uint32_t value = graph.neighbor(other, mid);
                if (value < target) {
                    lo = mid + 1;
                } else {
                    hi = mid;
                }
            }
            if (lo < other_end && graph.neighbor(other, lo) == target) {
                support.set(edge, support.get(edge) + 1);
                ++common_count;
                if (triangle_edges != nullptr && target > high) {
                    triangle_edges->push_back(edge);
                    triangle_edges->push_back(graph.adjacency[p]);
                    triangle_edges->push_back(graph.adjacency[lo]);
                }
            }
        }
    }
    if (std::getenv("COHESION_PROFILE") != nullptr) {
        std::fprintf(stderr, "profile edge-comparisons=%llu\n",
                     static_cast<unsigned long long>(comparisons));
    }
    return common_count / 3;
}

TriangleIndex build_triangle_index(
    const Graph& graph, std::vector<std::uint32_t>& triangle_edges,
    PackedArray& counts) {
    TriangleIndex index;
    const std::size_t triangle_count = triangle_edges.size() / 3;
    const std::size_t pair_count = triangle_count * 6;
    const std::size_t sparse_limit =
        std::max<std::size_t>(64, graph.edge_count / 32);
    std::size_t nonzero_edges = 0;
    for (std::uint32_t e = 0; e < graph.edge_count; ++e) {
        if (counts.get(e) != 0) {
            ++nonzero_edges;
        }
    }
    index.sparse = nonzero_edges <= sparse_limit;
    const std::uint32_t offset_bits = bits_for(pair_count + 1);
    index.pairs = PackedArray(pair_count, graph.index_bits);

    std::uint32_t running = 0;
    PackedArray cursor;
    if (index.sparse) {
        index.keys.reserve(nonzero_edges);
        for (std::uint32_t e = 0; e < graph.edge_count; ++e) {
            if (counts.get(e) != 0) {
                index.keys.push_back(e);
            }
        }
        index.starts.assign(index.keys.size() + 1, 0);
        for (std::size_t i = 0; i < index.keys.size(); ++i) {
            index.starts[i] = running;
            running += static_cast<std::uint32_t>(
                counts.get(index.keys[i]));
        }
        index.starts[index.keys.size()] = running;
        cursor = PackedArray(index.keys.size(), offset_bits);
        for (std::size_t i = 0; i < index.keys.size(); ++i) {
            cursor.set(i, index.starts[i]);
        }
    } else {
        index.offsets = PackedArray(graph.edge_count + 1, offset_bits);
        for (std::uint32_t e = 0; e < graph.edge_count; ++e) {
            index.offsets.set(e, running);
            running += static_cast<std::uint32_t>(counts.get(e));
        }
        index.offsets.set(graph.edge_count, running);
        cursor = index.offsets;
    }

    auto cursor_get = [&](std::uint32_t edge) -> std::uint32_t {
        if (index.sparse) {
            auto it =
                std::lower_bound(index.keys.begin(), index.keys.end(), edge);
            return cursor.get(static_cast<std::size_t>(
                it - index.keys.begin()));
        }
        return static_cast<std::uint32_t>(cursor.get(edge));
    };
    auto cursor_set = [&](std::uint32_t edge, std::uint32_t value) {
        if (index.sparse) {
            auto it =
                std::lower_bound(index.keys.begin(), index.keys.end(), edge);
            cursor.set(static_cast<std::size_t>(
                it - index.keys.begin()), value);
        } else {
            cursor.set(edge, value);
        }
    };
    for (std::size_t t = 0; t < triangle_count; ++t) {
        const std::uint32_t a = triangle_edges[3 * t];
        const std::uint32_t b = triangle_edges[3 * t + 1];
        const std::uint32_t c = triangle_edges[3 * t + 2];
        std::uint32_t position = cursor_get(a);
        index.pairs.set(2 * position, b);
        index.pairs.set(2 * position + 1, c);
        cursor_set(a, position + 1);
        position = cursor_get(b);
        index.pairs.set(2 * position, a);
        index.pairs.set(2 * position + 1, c);
        cursor_set(b, position + 1);
        position = cursor_get(c);
        index.pairs.set(2 * position, a);
        index.pairs.set(2 * position + 1, b);
        cursor_set(c, position + 1);
    }

    std::vector<std::uint32_t>().swap(triangle_edges);
    return index;
}

struct TrussResult {
    PackedArray trussness;
    std::uint32_t max_truss = 0;
};

TrussResult peel_truss(const Graph& graph, PackedArray& support,
                       std::uint32_t max_support,
                       const TriangleIndex& triangle_index) {
    const std::size_t edge_count = graph.edge_count;
    const std::uint32_t index_bits = graph.index_bits;
    const std::uint32_t truss_bits =
        bits_for(static_cast<std::uint64_t>(graph.vertex_count) + 1);
    const std::uint32_t link_bits = std::max(index_bits, truss_bits);

    PackedArray next(edge_count, index_bits);
    PackedArray prev(edge_count, link_bits);
    const std::uint32_t empty = static_cast<std::uint32_t>(edge_count);
    std::vector<std::uint32_t> head(
        static_cast<std::size_t>(max_support) + 1, empty);
    std::vector<std::uint64_t> removed((edge_count + 63) / 64, 0);

    auto is_removed = [&](std::uint32_t edge) {
        return (removed[edge >> 6] >> (edge & 63)) & 1u;
    };
    auto mark_removed = [&](std::uint32_t edge) {
        removed[edge >> 6] |= std::uint64_t{1} << (edge & 63);
    };
    auto link = [&](std::uint32_t edge, std::uint32_t bucket) {
        next.set(edge, head[bucket]);
        prev.set(edge, empty);
        if (head[bucket] != empty) {
            prev.set(head[bucket], edge);
        }
        head[bucket] = edge;
    };
    auto unlink = [&](std::uint32_t edge, std::uint32_t bucket) {
        const std::uint32_t p = prev.get(edge);
        const std::uint32_t q = next.get(edge);
        if (p == empty) {
            head[bucket] = q;
        } else {
            next.set(p, q);
        }
        if (q != empty) {
            prev.set(q, p);
        }
    };

    for (std::uint32_t e = 0; e < edge_count; ++e) {
        const std::uint32_t value = support.get(e);
        link(e, value);
    }

    std::size_t active = edge_count;
    std::uint32_t max_truss = 0;

    for (std::uint32_t threshold = 1;
         active != 0 && threshold <= max_support + 2; ++threshold) {
        const std::uint32_t bucket = threshold - 1;
        while (head[bucket] != empty) {
            const std::uint32_t edge = head[bucket];
            const std::uint32_t value = support.get(edge);
            unlink(edge, bucket);
            mark_removed(edge);
            --active;

            const std::uint32_t truss = threshold + 1;
            prev.set(edge, truss);
            max_truss = std::max(max_truss, truss);

            // A zero-support edge has no triangle to decrement.  This is the
            // common case in sparse, heavy-tailed graphs and avoids scanning
            // both endpoint lists for every peeled edge.
            if (value == 0) {
                continue;
            }

            std::uint32_t triangle_begin = 0;
            std::uint32_t triangle_end = 0;
            triangle_index.range(edge, triangle_begin, triangle_end);
            for (std::uint32_t t = triangle_begin; t < triangle_end; ++t) {
                const std::uint32_t e1 =
                    triangle_index.pairs.get(2 * t);
                const std::uint32_t e2 =
                    triangle_index.pairs.get(2 * t + 1);
                if (is_removed(e1) || is_removed(e2)) {
                    continue;
                }
                const std::uint32_t old1 = support.get(e1);
                if (old1 != 0) {
                    const std::uint32_t old_bucket =
                        old1 < threshold ? bucket : old1;
                    unlink(e1, old_bucket);
                    const std::uint32_t fresh = old1 - 1;
                    support.set(e1, fresh);
                    const std::uint32_t target =
                        fresh < threshold ? bucket : fresh;
                    link(e1, target);
                }
                const std::uint32_t old2 = support.get(e2);
                if (old2 != 0) {
                    const std::uint32_t old_bucket =
                        old2 < threshold ? bucket : old2;
                    unlink(e2, old_bucket);
                    const std::uint32_t fresh = old2 - 1;
                    support.set(e2, fresh);
                    const std::uint32_t target =
                        fresh < threshold ? bucket : fresh;
                    link(e2, target);
                }
            }
        }
    }

    TrussResult result;
    result.trussness = std::move(prev);
    result.max_truss = max_truss;
    return result;
}

struct Dsu {
    explicit Dsu(std::uint32_t n)
        : parent(n), size(n, 0), component_edges(n, 0), active((n + 63) / 64, 0) {
        std::iota(parent.begin(), parent.end(), std::uint32_t{0});
    }

    bool is_active(std::uint32_t v) const {
        return (active[v >> 6] >> (v & 63)) & 1u;
    }

    std::uint32_t find(std::uint32_t v) {
        std::uint32_t root = v;
        while (parent[root] != root) {
            root = parent[root];
        }
        while (parent[v] != v) {
            const std::uint32_t next = parent[v];
            parent[v] = root;
            v = next;
        }
        return root;
    }

    void activate(std::uint32_t v) {
        if (is_active(v)) {
            return;
        }
        active[v >> 6] |= std::uint64_t{1} << (v & 63);
        parent[v] = v;
        size[v] = 1;
        component_edges[v] = 0;
        ++active_vertices;
        ++components;
        largest_vertices = std::max<std::uint64_t>(largest_vertices, 1);
    }

    void add_edge(std::uint32_t a, std::uint32_t b) {
        activate(a);
        activate(b);
        std::uint32_t ra = find(a);
        std::uint32_t rb = find(b);
        ++total_edges;
        if (ra == rb) {
            ++component_edges[ra];
            largest_edges =
                std::max<std::uint64_t>(largest_edges, component_edges[ra]);
            return;
        }
        if (size[ra] < size[rb]) {
            std::swap(ra, rb);
        }
        parent[rb] = ra;
        const std::uint32_t merged_edges =
            component_edges[ra] + component_edges[rb] + 1;
        size[ra] += size[rb];
        component_edges[ra] = merged_edges;
        --components;
        largest_vertices =
            std::max<std::uint64_t>(largest_vertices, size[ra]);
        largest_edges = std::max<std::uint64_t>(largest_edges, merged_edges);
    }

    LevelStats snapshot(std::uint32_t level) const {
        LevelStats stats;
        stats.level = level;
        stats.vertex_count = active_vertices;
        stats.edge_count = total_edges;
        stats.component_count = components;
        stats.largest_component_vertices = largest_vertices;
        stats.largest_component_edges = largest_edges;
        return stats;
    }

    std::vector<std::uint32_t> parent;
    std::vector<std::uint32_t> size;
    std::vector<std::uint32_t> component_edges;
    std::vector<std::uint64_t> active;
    std::uint64_t active_vertices = 0;
    std::uint64_t components = 0;
    std::uint64_t total_edges = 0;
    std::uint64_t largest_vertices = 0;
    std::uint64_t largest_edges = 0;
};

std::vector<LevelStats> compute_core_levels(
    const Graph& graph,
    const std::vector<std::uint32_t>& core, std::uint32_t max_core) {
    std::vector<LevelStats> levels;
    if (graph.vertex_count == 0) {
        return levels;
    }

    const std::uint32_t n = graph.vertex_count;
    const std::size_t e_count = graph.edge_count;
    const std::uint32_t empty = static_cast<std::uint32_t>(e_count);

    PackedArray edge_next(e_count, graph.index_bits);
    std::vector<std::uint32_t> edge_head(
        static_cast<std::size_t>(max_core) + 1, empty);
    for (std::uint32_t e = 0; e < e_count; ++e) {
        const std::uint32_t a = graph.low_of(e);
        const std::uint32_t b = graph.high_of(e);
        const std::uint32_t key = std::min(core[a], core[b]);
        edge_next.set(e, edge_head[key]);
        edge_head[key] = e;
    }

    std::vector<std::uint32_t> vertex_next(n);
    const std::uint32_t vertex_empty =
        std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> vertex_head(
        static_cast<std::size_t>(max_core) + 1, vertex_empty);
    for (std::uint32_t v = 0; v < n; ++v) {
        const std::uint32_t key = core[v];
        vertex_next[v] = vertex_head[key];
        vertex_head[key] = v;
    }

    Dsu dsu(n);
    for (std::uint32_t level = max_core + 1; level-- > 0;) {
        for (std::uint32_t v = vertex_head[level]; v != vertex_empty;
             v = vertex_next[v]) {
            dsu.activate(v);
        }
        for (std::uint32_t e = edge_head[level]; e != empty;
             e = edge_next.get(e)) {
            dsu.add_edge(graph.low_of(e), graph.high_of(e));
        }
        levels.push_back(dsu.snapshot(level));
    }
    std::reverse(levels.begin(), levels.end());
    return levels;
}

std::vector<LevelStats> compute_truss_levels(
    const Graph& graph,
    const PackedArray& trussness, std::uint32_t max_truss) {
    std::vector<LevelStats> levels;
    if (graph.vertex_count == 0 || graph.edge_count == 0) {
        return levels;
    }

    const std::size_t e_count = graph.edge_count;
    const std::uint32_t empty = static_cast<std::uint32_t>(e_count);
    PackedArray edge_next(e_count, graph.index_bits);
    std::vector<std::uint32_t> edge_head(
        static_cast<std::size_t>(max_truss) + 1, empty);
    for (std::uint32_t e = 0; e < e_count; ++e) {
        const std::uint32_t key = trussness.get(e);
        edge_next.set(e, edge_head[key]);
        edge_head[key] = e;
    }

    Dsu dsu(graph.vertex_count);
    const std::uint32_t first_level = max_truss >= 2 ? 2 : max_truss;
    for (std::uint32_t level = max_truss + 1; level-- > first_level;) {
        for (std::uint32_t e = edge_head[level]; e != empty;
             e = edge_next.get(e)) {
            dsu.add_edge(graph.low_of(e), graph.high_of(e));
        }
        levels.push_back(dsu.snapshot(level));
    }
    std::reverse(levels.begin(), levels.end());
    return levels;
}

struct OwnedNormalized {
    std::uint32_t vertex_bits = 1;
    std::size_t count = 0;
    NormalizationStats stats;
};

Result finish_analysis(Graph& graph, std::uint32_t vertex_count,
                       const NormalizationStats& normalization,
                       const Options& options,
                       const EdgeBatchVisitor& visitor);

void radix_sort_pairs(std::uint32_t* pairs, std::size_t count,
                      std::uint32_t vertex_bits) {
    std::vector<std::uint32_t> scratch(count * 2);
    std::uint32_t* source = pairs;
    std::uint32_t* destination = scratch.data();
    for (std::uint32_t pass = 0; pass < 4; ++pass) {
        const std::uint32_t component = pass < 2 ? 1 : 0;
        const std::uint32_t shift = (pass & 1) * 16;
        std::uint32_t counts[1u << 16] = {};
        for (std::size_t i = 0; i < count; ++i) {
            ++counts[(source[2 * i + component] >> shift) & 0xFFFFu];
        }
        std::uint32_t position = 0;
        for (std::uint32_t& value : counts) {
            const std::uint32_t start = position;
            position += value;
            value = start;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint32_t digit =
                (source[2 * i + component] >> shift) & 0xFFFFu;
            const std::uint32_t index = counts[digit]++;
            destination[2 * index] = source[2 * i];
            destination[2 * index + 1] = source[2 * i + 1];
        }
        std::swap(source, destination);
    }
    (void)vertex_bits;
}

OwnedNormalized normalize_owned(std::uint32_t vertex_count,
                                std::uint32_t* endpoints,
                                std::size_t edge_count,
                                const Options& options) {
    if (edge_count != 0 && endpoints == nullptr) {
        throw CohesionError(ErrorCode::invalid_argument,
                            "edge endpoint buffer is null");
    }
    OwnedNormalized normalized;
    normalized.vertex_bits = bits_for(vertex_count);
    normalized.stats.input_edges = edge_count;

    std::size_t kept = 0;
    for (std::size_t i = 0; i < edge_count; ++i) {
        const std::uint32_t a = endpoints[2 * i];
        const std::uint32_t b = endpoints[2 * i + 1];
        if (a >= vertex_count || b >= vertex_count) {
            if (options.strict_vertex_ids) {
                const std::uint32_t bad = a >= vertex_count ? a : b;
                throw CohesionError(
                    ErrorCode::vertex_out_of_range,
                    "edge " + std::to_string(i) + " references vertex " +
                        std::to_string(bad) + " outside [0, " +
                        std::to_string(vertex_count) + ")");
            }
            ++normalized.stats.invalid_vertex_edges;
            continue;
        }
        if (a == b) {
            ++normalized.stats.ignored_self_loops;
            continue;
        }
        endpoints[2 * kept] = a < b ? a : b;
        endpoints[2 * kept + 1] = a < b ? b : a;
        ++kept;
    }

    if (kept != 0) {
        radix_sort_pairs(endpoints, kept, normalized.vertex_bits);
        std::size_t unique = 1;
        for (std::size_t i = 1; i < kept; ++i) {
            if (endpoints[2 * i] != endpoints[2 * unique - 2] ||
                endpoints[2 * i + 1] != endpoints[2 * unique - 1]) {
                endpoints[2 * unique] = endpoints[2 * i];
                endpoints[2 * unique + 1] = endpoints[2 * i + 1];
                ++unique;
            }
        }
        normalized.stats.duplicate_edges = kept - unique;
        kept = unique;
    }
    normalized.count = kept;
    normalized.stats.unique_edges = kept;
    if (kept >= std::numeric_limits<std::uint32_t>::max()) {
        throw CohesionError(ErrorCode::graph_too_large,
                            "the compact graph representation supports fewer "
                            "than 2^32-1 unique edges");
    }
    release_process_memory();
    return normalized;
}

Graph build_borrowed_graph(const std::uint32_t* endpoints,
                           std::uint32_t vertex_count, std::size_t edge_count,
                           std::uint32_t vertex_bits) {
    Graph graph;
    graph.vertex_count = vertex_count;
    graph.edge_count = edge_count;
    graph.vertex_bits = vertex_bits;
    graph.index_bits = bits_for(edge_count + 1);
    graph.borrowed_endpoints = endpoints;

    const std::size_t directed = edge_count * 2;
    if (directed >=
        static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        throw CohesionError(ErrorCode::graph_too_large,
                            "too many directed incidences");
    }

    std::vector<std::uint32_t> degree(vertex_count, 0);
    std::vector<std::uint32_t> incoming(vertex_count, 0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t low = endpoints[2 * e];
        const std::uint32_t high = endpoints[2 * e + 1];
        ++degree[low];
        ++degree[high];
        ++incoming[high];
    }
    graph.offsets.assign(static_cast<std::size_t>(vertex_count) + 1, 0);
    std::uint64_t total = 0;
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        graph.offsets[u] = static_cast<std::uint32_t>(total);
        total += degree[u];
    }
    graph.offsets[vertex_count] = static_cast<std::uint32_t>(total);
    graph.out_start.assign(vertex_count, 0);
    for (std::uint32_t u = 0; u < vertex_count; ++u) {
        graph.out_start[u] = graph.offsets[u] + incoming[u];
        degree[u] = graph.offsets[u];
    }
    graph.adjacency.assign(directed, 0);
    for (std::size_t e = 0; e < edge_count; ++e) {
        const std::uint32_t low = endpoints[2 * e];
        const std::uint32_t high = endpoints[2 * e + 1];
        graph.adjacency[degree[low]++] = static_cast<std::uint32_t>(e);
        graph.adjacency[degree[high]++] = static_cast<std::uint32_t>(e);
    }
    return graph;
}

Result analyze_impl(std::uint32_t vertex_count, EdgeList input,
                    const Options& options,
                    const EdgeBatchVisitor& visitor) {
    NormalizedEdges normalized = normalize_edges(vertex_count, input, options);
    Graph graph = build_graph(normalized, vertex_count);
    std::vector<std::uint64_t>().swap(normalized.keys);
    return finish_analysis(graph, vertex_count, normalized.stats, options,
                           visitor);
}

Result analyze_owned_impl(std::uint32_t vertex_count, std::uint32_t* endpoints,
                          std::size_t edge_count, const Options& options,
                          const EdgeBatchVisitor& visitor) {
    OwnedNormalized normalized =
        normalize_owned(vertex_count, endpoints, edge_count, options);
    Graph graph =
        build_borrowed_graph(endpoints, vertex_count, normalized.count,
                             normalized.vertex_bits);
    return finish_analysis(graph, vertex_count, normalized.stats, options,
                           visitor);
}

Result finish_analysis(Graph& graph, std::uint32_t vertex_count,
                       const NormalizationStats& normalization,
                       const Options& options,
                       const EdgeBatchVisitor& visitor) {
    const bool profile = std::getenv("COHESION_PROFILE") != nullptr;
    auto profile_start = std::chrono::steady_clock::now();
    auto profile_mark = [&](const char* name) {
        if (!profile) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        struct rusage usage {};
        getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
        const double rss_mib =
            static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
        const double rss_mib =
            static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
        std::fprintf(stderr, "profile %-12s %.1f ms\n", name,
                     std::chrono::duration<double, std::milli>(
                         now - profile_start)
                         .count());
        std::fprintf(stderr, "profile %-12s peak %.1f MiB\n", name,
                     rss_mib);
        profile_start = now;
    };
    Result result;
    result.vertex_count = vertex_count;
    result.normalization = normalization;
    result.edge_count = graph.edge_count;
    result.core_numbers.assign(vertex_count, 0);

    if (graph.borrowed_endpoints == nullptr) {
        build_edge_low_values(graph);
        profile_mark("edge-low");
    }

    result.core_numbers = compute_core_numbers(graph, result.max_core);
    profile_mark("core");
    graph.release_edge_ranges();
    release_process_memory();

    std::vector<std::uint32_t> rank = make_degree_ranks(graph);
    ForwardGraph forward;
    if (graph.borrowed_endpoints != nullptr) {
        forward = build_forward_inplace(graph, rank);
    } else {
        forward = build_forward_graph(graph, rank);
        graph.release_csr();
        release_process_memory();
    }
    PackedArray support(graph.edge_count, graph.vertex_bits);
    std::vector<std::uint32_t> triangle_edges;
    if (graph.borrowed_endpoints != nullptr) {
        result.triangle_count =
            count_triangles_inplace(graph, support, &triangle_edges);
        graph.release_csr();
        release_process_memory();
    } else {
        result.triangle_count = count_triangles(
            graph, rank, forward, support, &triangle_edges, nullptr);
    }
    forward.offsets.clear();
    forward.offsets.shrink_to_fit();
    forward.packed_targets.release();
    forward.edges.release();
    std::vector<std::uint32_t>().swap(rank);
    release_process_memory();
    profile_mark("triangles");

    std::uint32_t max_support = 0;
    for (std::uint32_t e = 0; e < graph.edge_count; ++e) {
        max_support = std::max(
            max_support, static_cast<std::uint32_t>(support.get(e)));
    }

    profile_mark("initial");

    graph.release_csr();
    TriangleIndex triangle_index =
        build_triangle_index(graph, triangle_edges, support);
    profile_mark("triangle-index");

    TrussResult peeled =
        peel_truss(graph, support, max_support, triangle_index);
    profile_mark("peel");
    result.max_truss = peeled.max_truss;
    if (options.include_initial_triangle_support) {
        support.release();
    } else {
        triangle_index.offsets.release();
        triangle_index.pairs.release();
    }

    if (options.compute_level_statistics) {
        result.core_levels = compute_core_levels(
            graph, result.core_numbers, result.max_core);
        result.truss_levels = compute_truss_levels(
            graph, peeled.trussness, result.max_truss);
        profile_mark("stats");
    }

    const std::size_t edge_count = graph.edge_count;
    if (options.include_edge_results || visitor) {
        const std::size_t batch_limit =
            std::min<std::size_t>(4096, std::max<std::size_t>(edge_count, 1));
        std::vector<EdgeCohesion> batch;
        batch.reserve(batch_limit);
        if (options.include_edge_results) {
            result.edges.reserve(edge_count);
        }

        auto flush = [&]() {
            if (batch.empty()) {
                return;
            }
            if (visitor) {
                visitor(batch.data(), batch.size());
            }
            if (options.include_edge_results) {
                result.edges.insert(result.edges.end(), batch.begin(),
                                    batch.end());
            }
            batch.clear();
        };

        for (std::uint32_t e = 0; e < edge_count; ++e) {
            const std::uint32_t support_value =
                options.include_initial_triangle_support
                    ? triangle_index.count(e)
                    : support.get(e);
            batch.emplace_back(graph.low_of(e), graph.high_of(e),
                               support_value, peeled.trussness.get(e));
            if (batch.size() == batch_limit) {
                flush();
            }
        }
        flush();
    }
    triangle_index.offsets.release();
    triangle_index.pairs.release();
    profile_mark("output");

    return result;
}

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::invalid_argument:
            return "invalid_argument";
        case ErrorCode::vertex_out_of_range:
            return "vertex_out_of_range";
        case ErrorCode::graph_too_large:
            return "graph_too_large";
        case ErrorCode::allocation_failure:
            return "allocation_failure";
    }
    return "unknown";
}

Result analyze(std::uint32_t vertex_count, EdgeList edges,
               const Options& options, const EdgeBatchVisitor& visitor) {
    try {
        return analyze_impl(vertex_count, edges, options, visitor);
    } catch (const CohesionError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw CohesionError(ErrorCode::allocation_failure,
                            "unable to allocate cohesion work memory");
    }
}

Result analyze(std::uint32_t vertex_count, const std::uint32_t* endpoints,
               std::size_t edge_count, const Options& options,
               const EdgeBatchVisitor& visitor) {
    return analyze(vertex_count, EdgeList{endpoints, edge_count, 2}, options,
                   visitor);
}

Result analyze(
    std::uint32_t vertex_count,
    const std::vector<std::array<std::uint32_t, 2>>& edges,
    const Options& options, const EdgeBatchVisitor& visitor) {
    const std::uint32_t* data =
        edges.empty() ? nullptr : edges.front().data();
    return analyze(vertex_count, EdgeList{data, edges.size(), 2}, options,
                   visitor);
}

Result analyze(
    std::uint32_t vertex_count,
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& edges,
    const Options& options, const EdgeBatchVisitor& visitor) {
    std::vector<std::uint32_t> endpoints;
    endpoints.resize(edges.size() * 2);
    for (std::size_t i = 0; i < edges.size(); ++i) {
        endpoints[2 * i] = edges[i].first;
        endpoints[2 * i + 1] = edges[i].second;
    }
    return analyze(vertex_count,
                   EdgeList{endpoints.empty() ? nullptr : endpoints.data(),
                            edges.size(), 2},
                   options, visitor);
}

Result analyze_owned(std::uint32_t vertex_count, std::uint32_t* endpoints,
                     std::size_t edge_count, const Options& options,
                     const EdgeBatchVisitor& visitor) {
    try {
        return analyze_owned_impl(vertex_count, endpoints, edge_count, options,
                                  visitor);
    } catch (const CohesionError&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw CohesionError(ErrorCode::allocation_failure,
                            "unable to allocate owned cohesion work memory");
    }
}

Result analyze_owned(std::uint32_t vertex_count,
                     std::vector<std::uint32_t>& endpoints,
                     const Options& options,
                     const EdgeBatchVisitor& visitor) {
    return analyze_owned(vertex_count,
                         endpoints.empty() ? nullptr : endpoints.data(),
                         endpoints.size() / 2, options, visitor);
}

}  // namespace cohesion
