#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace mincut {

using vertex_id = int;
using exact_capacity = unsigned __int128;

/**
 * A capacity value.  Graphs whose capacities are supplied exclusively through
 * the integral add_edge overload are evaluated with exact unsigned 128-bit
 * arithmetic.  Graphs containing a floating-point capacity are evaluated in
 * long-double arithmetic and are flagged non-exact.
 */
class CutValue {
public:
    CutValue() = default;
    CutValue(double value);
    CutValue(long double value);
    CutValue(std::uint64_t value);
    CutValue(unsigned __int128 value);

    bool is_exact_integer() const noexcept { return exact_integer_; }

    unsigned __int128 exact_value() const noexcept { return integer_value_; }
    long double approx_value() const noexcept { return approx_value_; }
    double to_double() const noexcept {
        return static_cast<double>(approx_value_);
    }

    uint64_t checked_uint64() const;
    std::string to_string() const;

    operator long double() const noexcept { return approx_value_; }

    CutValue& operator+=(const CutValue& other);
    CutValue& operator-=(const CutValue& other);

    friend CutValue operator+(CutValue lhs, const CutValue& rhs) {
        lhs += rhs;
        return lhs;
    }
    friend CutValue operator-(CutValue lhs, const CutValue& rhs) {
        lhs -= rhs;
        return lhs;
    }

    friend bool operator==(const CutValue& lhs, const CutValue& rhs);
    friend bool operator!=(const CutValue& lhs, const CutValue& rhs) {
        return !(lhs == rhs);
    }
    friend bool operator<(const CutValue& lhs, const CutValue& rhs);
    friend bool operator<=(const CutValue& lhs, const CutValue& rhs) {
        return !(rhs < lhs);
    }
    friend bool operator>(const CutValue& lhs, const CutValue& rhs) {
        return rhs < lhs;
    }
    friend bool operator>=(const CutValue& lhs, const CutValue& rhs) {
        return !(lhs < rhs);
    }

private:
    bool exact_integer_ = true;
    unsigned __int128 integer_value_ = 0;
    long double approx_value_ = 0;
};

std::ostream& operator<<(std::ostream& os, const CutValue& value);

struct CutEdge {
    vertex_id u = 0;
    vertex_id v = 0;
    CutValue capacity;

    CutValue weight() const noexcept { return capacity; }
};

struct GlobalMinCut {
    CutValue value;
    CutValue min_cut_value;

    // partition[v] is 0 or 1.  All vertices in one part have one value.
    std::vector<std::uint8_t> partition;
    std::vector<std::uint8_t> side;

    // Every edge has one endpoint in partition 0 and one in partition 1.
    std::vector<CutEdge> cut_edges;
    std::vector<CutEdge> edges;

    bool empty() const noexcept { return partition.empty(); }
    operator long double() const noexcept { return value.approx_value(); }
};

struct PairMinCut {
    CutValue value;
    CutValue min_cut_value;

    // Filled by min_cut_edges()/min_cuts(); empty for a disconnected pair.
    std::vector<std::uint8_t> partition;
    std::vector<CutEdge> cut_edges;
    std::vector<CutEdge> edges;

    operator long double() const noexcept { return value.approx_value(); }
};

/**
 * Exact global and pairwise minimum cuts of an undirected capacity graph.
 *
 * The graph is immutable once build() (or the first query) has been called.
 * Parallel edges are merged, self loops are ignored, and disconnected
 * components are handled independently.  Internally a Gomory-Hu tree is
 * constructed, so all pair capacities and all minimum-cut edge sets are exact
 * consequences of the same cut tree.
 */
class MinCutGraph {
public:
    explicit MinCutGraph(int vertex_count = 0);
    ~MinCutGraph();
    MinCutGraph(MinCutGraph&&) noexcept;
    MinCutGraph& operator=(MinCutGraph&&) noexcept;
    MinCutGraph(const MinCutGraph&);
    MinCutGraph& operator=(const MinCutGraph&);

    int vertex_count() const noexcept;
    std::size_t edge_count() const;
    void reserve_edges(std::size_t count);

    void add_edge(vertex_id u, vertex_id v, double capacity);
    void add_edge(vertex_id u, vertex_id v, long double capacity);
    void add_edge(vertex_id u, vertex_id v, std::uint64_t capacity);

    template <typename T,
              std::enable_if_t<std::is_integral<T>::value &&
                                   !std::is_same<T, std::uint64_t>::value,
                               int> = 0>
    void add_edge(vertex_id u, vertex_id v, T capacity) {
        if constexpr (std::is_signed<T>::value) {
            if (capacity < 0) {
                throw std::invalid_argument(
                    "mincut: edge capacity must not be negative");
            }
        }
        add_edge_integer(u, v, static_cast<std::uint64_t>(capacity));
    }

    template <typename T,
              std::enable_if_t<std::is_integral<T>::value &&
                                   !std::is_same<T, std::uint64_t>::value,
                               int> = 0>
    void addEdge(vertex_id u, vertex_id v, T capacity) {
        add_edge(u, v, capacity);
    }
    void addEdge(vertex_id u, vertex_id v, double capacity) {
        add_edge(u, v, capacity);
    }
    void addEdge(vertex_id u, vertex_id v, long double capacity) {
        add_edge(u, v, capacity);
    }
    void addEdge(vertex_id u, vertex_id v, std::uint64_t capacity) {
        add_edge(u, v, capacity);
    }

    void build();

    GlobalMinCut global_min_cut();
    GlobalMinCut globalMinCut() { return global_min_cut(); }

    CutValue min_cut(vertex_id s, vertex_id t);
    CutValue minCutValue(vertex_id s, vertex_id t) { return min_cut(s, t); }

    PairMinCut min_cut_edges(vertex_id s, vertex_id t);
    PairMinCut minCutEdges(vertex_id s, vertex_id t) {
        return min_cut_edges(s, t);
    }
    PairMinCut minimum_cut(vertex_id s, vertex_id t) {
        return min_cut_edges(s, t);
    }

    std::vector<CutValue> min_cut_values(
        const std::vector<std::pair<vertex_id, vertex_id>>& pairs);
    std::vector<CutValue> minCutValues(
        const std::vector<std::pair<vertex_id, vertex_id>>& pairs) {
        return min_cut_values(pairs);
    }

    std::vector<PairMinCut> min_cut_edges(
        const std::vector<std::pair<vertex_id, vertex_id>>& pairs);
    std::vector<PairMinCut> minCutEdges(
        const std::vector<std::pair<vertex_id, vertex_id>>& pairs) {
        return min_cut_edges(pairs);
    }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void add_edge_integer(vertex_id u, vertex_id v, std::uint64_t capacity);
    void ensure_built() const;
};

using UndirectedMinCut = MinCutGraph;
using MinCutSolver = MinCutGraph;

}  // namespace mincut
