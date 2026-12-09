#include "gsb/generalized_gain_flow.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>
#include <type_traits>
#include <vector>

namespace gsb::ggf {

namespace {

constexpr double kNegInf = -std::numeric_limits<double>::infinity();

bool finite_positive(double value) noexcept {
    return std::isfinite(value) && value > 0.0;
}

double safe_exp(double log_value) noexcept {
    if (!std::isfinite(log_value)) return 0.0;
    if (log_value >= 709.782712893384) return std::numeric_limits<double>::max();
    if (log_value <= -745.133219101941) return std::numeric_limits<double>::min();
    return std::exp(log_value);
}

struct KahanLogSum {
    long double sum = 0.0L;
    long double correction = 0.0L;

    void add(double value) noexcept {
        long double x = static_cast<long double>(std::log(value));
        add_log(x);
    }

    void add_log(long double value) noexcept {
        long double y = value - correction;
        long double next = sum + y;
        correction = (next - sum) - y;
        sum = next;
    }

    double value() const noexcept { return static_cast<double>(sum); }
};

} // namespace

Workspace::Workspace(int max_nodes, int max_arcs) {
    allocate(max_nodes, max_arcs);
}

void Workspace::allocate(int max_nodes, int max_arcs) {
    if (max_nodes < 0 || max_arcs < 0) return;
    max_nodes_ = std::max(max_nodes_, max_nodes);
    max_arcs_ = std::max(max_arcs_, max_arcs);

    const int n = max_nodes_;
    const int m = max_arcs_;
    const int r = 2 * m;
    const int path_capacity = std::max(n, m);

    edge_to_.assign(r, 0);
    edge_gain_.assign(r, 1.0);
    edge_log_gain_.assign(r, 0.0);
    edge_capacity_.assign(r, 0.0);
    outgoing_adj_.assign(r, 0);
    incoming_adj_.assign(r, 0);
    outgoing_offset_.assign(n + 1, 0);
    incoming_offset_.assign(n + 1, 0);
    arc_from_.assign(m, 0);
    arc_to_.assign(m, 0);
    flow_.assign(m, 0.0);

    label_log_.assign(n, 0.0);
    spfa_distance_.assign(n, 0.0);
    level_.assign(n + 1, 0);
    current_adj_.assign(n, 0);
    parent_edge_.assign(n, -1);
    spfa_parent_.assign(n, -1);
    route_parent_.assign(n, -1);
    queue_.assign(n + 1, 0);
    walk_nodes_.assign(n, 0);
    cycle_edges_.assign(n, 0);
    cycle_nodes_.assign(n, 0);
    path_edges_.assign(path_capacity, 0);
    visit_stamp_.assign(n, 0);
    reachable_to_sink_.assign(n, 0);
    in_queue_.assign(n, 0);
    component_size_.assign(n, 0);
    component_head_.assign(n, -1);
    balance_in_.assign(n, 0.0L);
    balance_out_.assign(n, 0.0L);
}

std::size_t Workspace::bytes() const noexcept {
    std::size_t total = sizeof(*this);
    auto add_vector = [&](const auto& v) { total += v.capacity() * sizeof(typename std::remove_reference_t<decltype(v)>::value_type); };
    add_vector(edge_to_);
    add_vector(edge_gain_);
    add_vector(edge_log_gain_);
    add_vector(edge_capacity_);
    add_vector(outgoing_adj_);
    add_vector(incoming_adj_);
    add_vector(outgoing_offset_);
    add_vector(incoming_offset_);
    add_vector(arc_from_);
    add_vector(arc_to_);
    add_vector(flow_);
    add_vector(label_log_);
    add_vector(spfa_distance_);
    add_vector(level_);
    add_vector(current_adj_);
    add_vector(parent_edge_);
    add_vector(spfa_parent_);
    add_vector(route_parent_);
    add_vector(queue_);
    add_vector(walk_nodes_);
    add_vector(cycle_edges_);
    add_vector(cycle_nodes_);
    add_vector(path_edges_);
    add_vector(visit_stamp_);
    add_vector(reachable_to_sink_);
    add_vector(in_queue_);
    add_vector(component_size_);
    add_vector(component_head_);
    add_vector(balance_in_);
    add_vector(balance_out_);
    return total;
}

const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "ok";
        case Status::InvalidArgument: return "invalid_argument";
        case Status::NumericalFailure: return "numerical_failure";
        case Status::IterationLimit: return "iteration_limit";
    }
    return "unknown";
}

CertificateReport verify_certificate_scratch(
    const ProblemView& problem,
    std::span<const double> flows,
    std::span<const double> prices,
    double tolerance,
    std::span<long double> inflow,
    std::span<long double> outflow);

namespace {

class Engine {
public:
    Engine(Workspace& workspace, const ProblemView& problem,
           std::span<double> flows, std::span<double> prices,
           std::span<double> log_prices, const Options& options, Stats& stats)
        : w_(workspace), p_(problem), flows_(flows), prices_(prices),
          log_prices_(log_prices), opt_(options), st_(stats) {}

    Status run() {
        const auto started = std::chrono::steady_clock::now();
        const Status valid = validate();
        if (valid != Status::Ok) return finish(valid, started);

        n_ = p_.node_count;
        m_ = static_cast<int>(p_.arcs.size());
        t_ = p_.sink;
        s_ = p_.source;

        if (w_.max_nodes_ < n_ || w_.max_arcs_ < m_) {
            w_.allocate(n_, m_);
        }
        build_residual_graph();

        if (p_.mode == Mode::SourceSink && s_ >= 0 && s_ != t_) {
            augment_cycle_structures();
            for (int outer = 0; outer < 64; ++outer) {
                augment_source_blocking();
                const std::uint64_t cycles = augment_cycle_structures();
                if (cycles == 0) break;
                if (st_.source_augmentations + st_.cycle_structures >= opt_.max_structures) {
                    return finish(Status::IterationLimit, started);
                }
            }
            augment_source_blocking();
        } else {
            augment_cycle_structures();
        }

        write_flows();
        build_prices();
        const CertificateReport report = verify_certificate_scratch(
            p_, flows_, prices_, opt_.numeric_tolerance,
            std::span<long double>(w_.balance_in_.data(), static_cast<std::size_t>(n_)),
            std::span<long double>(w_.balance_out_.data(), static_cast<std::size_t>(n_)));
        st_.sink_net_inflow = report.sink_net_inflow;
        st_.dual_upper_bound = report.dual_upper_bound;
        st_.relative_gap = report.relative_gap;
        st_.conservation_error = report.conservation_error;
        st_.capacity_error = report.capacity_error;
        st_.reduced_gain_violation = report.reduced_gain_violation;
        st_.workspace_bytes = w_.bytes();

        Status result = Status::Ok;
        if (!std::isfinite(st_.sink_net_inflow) || !std::isfinite(st_.dual_upper_bound)) {
            result = Status::NumericalFailure;
        }
        return finish(result, started);
    }

private:
    Workspace& w_;
    const ProblemView& p_;
    std::span<double> flows_;
    std::span<double> prices_;
    std::span<double> log_prices_;
    const Options& opt_;
    Stats& st_;

    int n_ = 0;
    int m_ = 0;
    int s_ = -1;
    int t_ = -1;

    Status validate() const {
        if (p_.node_count <= 0 || p_.node_count > std::numeric_limits<int>::max() / 2) {
            return Status::InvalidArgument;
        }
        if (p_.sink < 0 || p_.sink >= p_.node_count) return Status::InvalidArgument;
        if (p_.source != -1 && (p_.source < 0 || p_.source >= p_.node_count)) {
            return Status::InvalidArgument;
        }
        if (p_.arcs.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return Status::InvalidArgument;
        }
        if (flows_.size() < p_.arcs.size() || prices_.size() < static_cast<std::size_t>(p_.node_count)) {
            return Status::InvalidArgument;
        }
        if (!log_prices_.empty() && log_prices_.size() < static_cast<std::size_t>(p_.node_count)) {
            return Status::InvalidArgument;
        }
        for (const Arc& arc : p_.arcs) {
            if (arc.from < 0 || arc.from >= p_.node_count ||
                arc.to < 0 || arc.to >= p_.node_count) {
                return Status::InvalidArgument;
            }
            if (!std::isfinite(arc.capacity) || arc.capacity < 0.0) {
                return Status::InvalidArgument;
            }
            if (!finite_positive(arc.gain)) {
                return Status::InvalidArgument;
            }
        }
        if (!std::isfinite(opt_.numeric_tolerance) || opt_.numeric_tolerance <= 0.0) {
            return Status::InvalidArgument;
        }
        return Status::Ok;
    }

    Status finish(Status status, std::chrono::steady_clock::time_point started) {
        st_.status = status;
        st_.solve_seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        st_.workspace_bytes = w_.bytes();
        return status;
    }

    int arc_tail(int edge) const noexcept {
        const int arc = edge >> 1;
        return (edge & 1) == 0 ? w_.arc_from_[arc] : w_.arc_to_[arc];
    }

    void push_residual(int edge, double requested) noexcept {
        if (!(requested > 0.0) || w_.edge_capacity_[edge] <= 0.0) return;
        double amount = requested;
        if (amount > w_.edge_capacity_[edge]) amount = w_.edge_capacity_[edge];
        const double capacity = w_.edge_capacity_[edge];
        const double rounding_band = 16.0 * std::numeric_limits<double>::epsilon() *
            std::max(1.0, std::abs(capacity));
        if (capacity - amount <= rounding_band) amount = capacity;
        if (!std::isfinite(amount) || amount <= 0.0) return;

        w_.edge_capacity_[edge] -= amount;
        const int reverse = edge ^ 1;
        w_.edge_capacity_[reverse] += w_.edge_gain_[edge] * amount;
        if (!std::isfinite(w_.edge_capacity_[reverse])) {
            w_.edge_capacity_[reverse] = std::numeric_limits<double>::max();
        }
        const int arc = edge >> 1;
        if ((edge & 1) == 0) {
            w_.flow_[arc] += amount;
        } else {
            w_.flow_[arc] -= amount * w_.edge_gain_[edge];
        }
        if (!std::isfinite(w_.flow_[arc])) w_.flow_[arc] = 0.0;
    }

    void build_residual_graph() {
        for (int i = 0; i < m_; ++i) {
            const Arc& arc = p_.arcs[static_cast<std::size_t>(i)];
            w_.arc_from_[i] = arc.from;
            w_.arc_to_[i] = arc.to;

            const int forward = 2 * i;
            const int reverse = forward + 1;
            w_.edge_to_[forward] = arc.to;
            w_.edge_gain_[forward] = arc.gain;
            w_.edge_capacity_[forward] = arc.capacity;
            w_.edge_to_[reverse] = arc.from;
            w_.edge_gain_[reverse] = 1.0 / arc.gain;
            w_.edge_log_gain_[forward] = std::log(arc.gain);
            w_.edge_log_gain_[reverse] = -w_.edge_log_gain_[forward];
            w_.edge_capacity_[reverse] = 0.0;
        }

        for (int v = 0; v <= n_; ++v) w_.level_[v] = 0;
        for (int i = 0; i < m_; ++i) {
            ++w_.level_[w_.arc_from_[i]];
            ++w_.level_[w_.arc_to_[i]];
        }
        w_.outgoing_offset_[0] = 0;
        w_.incoming_offset_[0] = 0;
        for (int v = 0; v < n_; ++v) {
            w_.outgoing_offset_[v + 1] = w_.outgoing_offset_[v] + w_.level_[v];
            w_.incoming_offset_[v + 1] = w_.incoming_offset_[v] + w_.level_[v];
        }
        for (int v = 0; v < n_; ++v) {
            w_.current_adj_[v] = w_.outgoing_offset_[v];
            w_.parent_edge_[v] = w_.incoming_offset_[v];
        }
        for (int i = 0; i < m_; ++i) {
            const int u = w_.arc_from_[i];
            const int v = w_.arc_to_[i];
            const int forward = 2 * i;
            const int reverse = forward + 1;
            w_.outgoing_adj_[w_.current_adj_[u]++] = forward;
            w_.outgoing_adj_[w_.current_adj_[v]++] = reverse;
            w_.incoming_adj_[w_.parent_edge_[v]++] = forward;
            w_.incoming_adj_[w_.parent_edge_[u]++] = reverse;
        }

        for (int v = 0; v < n_; ++v) {
            w_.label_log_[v] = 0.0;
            w_.spfa_distance_[v] = kNegInf;
            w_.parent_edge_[v] = -1;
            w_.spfa_parent_[v] = -1;
            w_.route_parent_[v] = -1;
            w_.reachable_to_sink_[v] = 0;
            w_.in_queue_[v] = 0;
            prices_[v] = 1.0;
            if (!log_prices_.empty()) log_prices_[v] = 0.0;
        }
        for (int i = 0; i < m_; ++i) {
            flows_[i] = 0.0;
            w_.flow_[i] = 0.0;
        }
    }

    bool bfs_source_levels() {
        std::fill(w_.level_.begin(), w_.level_.begin() + n_, -1);
        int qh = 0, qt = 0, count = 0;
        w_.queue_[qt++] = s_;
        count = 1;
        w_.level_[s_] = 0;
        w_.in_queue_[s_] = 1;
        while (count > 0) {
            const int u = w_.queue_[qh++];
            if (qh == n_ + 1) qh = 0;
            --count;
            w_.in_queue_[u] = 0;
            if (u == t_) continue;
            for (int idx = w_.outgoing_offset_[u]; idx < w_.outgoing_offset_[u + 1]; ++idx) {
                const int e = w_.outgoing_adj_[idx];
                if (w_.edge_capacity_[e] <= 0.0) continue;
                const int v = w_.edge_to_[e];
                if (w_.level_[v] != -1) continue;
                w_.level_[v] = w_.level_[u] + 1;
                if (!w_.in_queue_[v]) {
                    w_.queue_[qt++] = v;
                    if (qt == n_ + 1) qt = 0;
                    ++count;
                    w_.in_queue_[v] = 1;
                }
            }
        }
        w_.in_queue_[s_] = 0;
        return w_.level_[t_] != -1;
    }

    bool find_and_augment_source_path() {
        int top = 0;
        w_.walk_nodes_[0] = s_;
        while (top >= 0) {
            const int u = w_.walk_nodes_[top];
            int& cursor = w_.current_adj_[u];
            if (cursor >= w_.outgoing_offset_[u + 1]) {
                --top;
                continue;
            }
            const int e = w_.outgoing_adj_[cursor++];
            if (w_.edge_capacity_[e] <= 0.0) continue;
            const int v = w_.edge_to_[e];
            if (w_.level_[v] != w_.level_[u] + 1) continue;
            w_.path_edges_[top] = e;
            w_.walk_nodes_[top + 1] = v;
            ++top;
            if (v == t_) {
                augment_chain(w_.path_edges_.data(), top);
                ++st_.source_augmentations;
                return true;
            }
        }
        return false;
    }

    void augment_source_blocking() {
        if (p_.mode != Mode::SourceSink || s_ < 0 || s_ == t_) return;
        for (int phase = 0; phase < opt_.max_dinic_phases; ++phase) {
            if (!bfs_source_levels()) return;
            ++st_.dinic_phases;
            for (int v = 0; v < n_; ++v) w_.current_adj_[v] = w_.outgoing_offset_[v];
            while (st_.source_augmentations + st_.cycle_structures < opt_.max_structures) {
                if (!find_and_augment_source_path()) break;
            }
        }
    }

    void augment_chain(const int* edges, int length) {
        if (length <= 0) return;
        long double prefix_log = 0.0L;
        long double log_scale = std::numeric_limits<long double>::infinity();
        for (int i = 0; i < length; ++i) {
            const int e = edges[i];
            const long double cap_log = std::log(static_cast<long double>(w_.edge_capacity_[e]));
            log_scale = std::min(log_scale, cap_log - prefix_log);
            prefix_log += std::log(static_cast<long double>(w_.edge_gain_[e]));
        }
        // Clamping in push_residual makes the chosen bottleneck exactly tight.
        const double scale_log = static_cast<double>(log_scale);

        prefix_log = 0.0L;
        for (int i = 0; i < length; ++i) {
            const int e = edges[i];
            const double amount_log = scale_log + static_cast<double>(prefix_log);
            const double amount = safe_exp(amount_log);
            push_residual(e, amount);
            prefix_log += std::log(static_cast<long double>(w_.edge_gain_[e]));
        }
    }

    void compute_sink_reachability() {
        std::fill(w_.reachable_to_sink_.begin(), w_.reachable_to_sink_.begin() + n_, 0);
        std::fill(w_.in_queue_.begin(), w_.in_queue_.begin() + n_, 0);
        int qh = 0, qt = 0, count = 0;
        w_.queue_[qt++] = t_;
        count = 1;
        w_.reachable_to_sink_[t_] = 1;
        w_.in_queue_[t_] = 1;
        while (count > 0) {
            const int v = w_.queue_[qh++];
            if (qh == n_ + 1) qh = 0;
            --count;
            w_.in_queue_[v] = 0;
            for (int idx = w_.incoming_offset_[v]; idx < w_.incoming_offset_[v + 1]; ++idx) {
                const int e = w_.incoming_adj_[idx];
                if (w_.edge_capacity_[e] <= 0.0) continue;
                const int u = arc_tail(e);
                if (w_.reachable_to_sink_[u]) continue;
                w_.reachable_to_sink_[u] = 1;
                if (!w_.in_queue_[u]) {
                    w_.queue_[qt++] = u;
                    if (qt == n_ + 1) qt = 0;
                    ++count;
                    w_.in_queue_[u] = 1;
                }
            }
        }
    }

    int find_positive_cycle(int* cycle_edges_out, int max_cycle) {
        // Kosaraju SCC decomposition on the residual subgraph that can reach t.
        const std::uint64_t dfs_stamp = w_.next_visit_stamp();
        for (int v = 0; v < n_; ++v) w_.current_adj_[v] = w_.outgoing_offset_[v];
        int order_len = 0;
        for (int root = 0; root < n_; ++root) {
            if (!w_.reachable_to_sink_[root] || w_.visit_stamp_[root] == dfs_stamp) continue;
            int top = 0;
            w_.walk_nodes_[0] = root;
            w_.visit_stamp_[root] = dfs_stamp;
            while (top >= 0) {
                const int u = w_.walk_nodes_[top];
                int& cursor = w_.current_adj_[u];
                if (cursor >= w_.outgoing_offset_[u + 1]) {
                    w_.cycle_nodes_[order_len++] = u;
                    --top;
                    continue;
                }
                const int e = w_.outgoing_adj_[cursor++];
                if (w_.edge_capacity_[e] <= 0.0) continue;
                const int v = w_.edge_to_[e];
                if (!w_.reachable_to_sink_[v] || w_.visit_stamp_[v] == dfs_stamp) continue;
                w_.visit_stamp_[v] = dfs_stamp;
                w_.walk_nodes_[++top] = v;
            }
        }

        std::fill(w_.route_parent_.begin(), w_.route_parent_.begin() + n_, -1);
        std::fill(w_.component_head_.begin(), w_.component_head_.begin() + n_, -1);
        int component_count = 0;
        for (int order = order_len - 1; order >= 0; --order) {
            const int root = w_.cycle_nodes_[order];
            if (w_.route_parent_[root] != -1) continue;
            const int component = component_count++;
            int stack_size = 1;
            w_.walk_nodes_[0] = root;
            w_.route_parent_[root] = component;
            while (stack_size > 0) {
                const int u = w_.walk_nodes_[--stack_size];
                for (int idx = w_.incoming_offset_[u]; idx < w_.incoming_offset_[u + 1]; ++idx) {
                    const int e = w_.incoming_adj_[idx];
                    if (w_.edge_capacity_[e] <= 0.0) continue;
                    const int predecessor = arc_tail(e);
                    if (!w_.reachable_to_sink_[predecessor] ||
                        w_.route_parent_[predecessor] != -1) {
                        continue;
                    }
                    w_.route_parent_[predecessor] = component;
                    w_.walk_nodes_[stack_size++] = predecessor;
                }
            }
        }

        std::fill(w_.spfa_parent_.begin(), w_.spfa_parent_.begin() + n_, -1);
        for (int v = 0; v < n_; ++v) {
            if (!w_.reachable_to_sink_[v]) continue;
            const int component = w_.route_parent_[v];
            w_.spfa_parent_[v] = w_.component_head_[component];
            w_.component_head_[component] = v;
        }

        for (int component = 0; component < component_count; ++component) {
            int size = 0;
            for (int v = w_.component_head_[component]; v != -1; v = w_.spfa_parent_[v]) ++size;
            w_.component_size_[component] = size;
            w_.path_edges_[component] = component;
        }
        std::sort(w_.path_edges_.begin(), w_.path_edges_.begin() + component_count,
                  [&](int left, int right) {
                      const int left_multi = w_.component_size_[left] > 1 ? 1 : 0;
                      const int right_multi = w_.component_size_[right] > 1 ? 1 : 0;
                      if (left_multi != right_multi) return left_multi > right_multi;
                      return w_.component_size_[left] < w_.component_size_[right];
                  });

        for (int order_index = 0; order_index < component_count; ++order_index) {
            const int component = w_.path_edges_[order_index];
            const int head = w_.component_head_[component];
            if (head < 0) continue;
            int members = 0;
            int internal_edges = 0;
            for (int v = head; v != -1; ) {
                const int next_member = w_.spfa_parent_[v];
                ++members;
                for (int idx = w_.outgoing_offset_[v]; idx < w_.outgoing_offset_[v + 1]; ++idx) {
                    const int e = w_.outgoing_adj_[idx];
                    const int to = w_.edge_to_[e];
                    if (w_.edge_capacity_[e] > 0.0 && w_.route_parent_[to] == component) {
                        ++internal_edges;
                    }
                }
                v = next_member;
            }

            int qh = 0, qt = 0, queued = 0;
            for (int v = head; v != -1; ) {
                const int next_member = w_.spfa_parent_[v];
                w_.queue_[qt++] = v;
                if (qt == n_ + 1) qt = 0;
                ++queued;
                w_.in_queue_[v] = 1;
                w_.label_log_[v] = 0.0;
                w_.level_[v] = 0;
                w_.spfa_parent_[v] = -1;
                v = next_member;
            }

            long long scans = 0;
            const long long scan_budget = std::max<long long>(
                20000, 32LL * static_cast<long long>(internal_edges) + 4096);
            bool component_failed = false;
            while (queued > 0) {
                const int u = w_.queue_[qh++];
                if (qh == n_ + 1) qh = 0;
                --queued;
                w_.in_queue_[u] = 0;

                for (int idx = w_.outgoing_offset_[u]; idx < w_.outgoing_offset_[u + 1]; ++idx) {
                    const int e = w_.outgoing_adj_[idx];
                    if (w_.edge_capacity_[e] <= 0.0) continue;
                    const int v = w_.edge_to_[e];
                    if (w_.route_parent_[v] != component) continue;
                    ++scans;
                    const double candidate = w_.label_log_[u] + w_.edge_log_gain_[e];
                    if (candidate > w_.label_log_[v]) {
                        w_.label_log_[v] = candidate;
                        w_.spfa_parent_[v] = e;
                        w_.level_[v] = w_.level_[u] + 1;
                        if (w_.level_[v] >= members) {
                            const int found = extract_cycle(v, cycle_edges_out, max_cycle);
                            if (found > 0) return found;
                            component_failed = true;
                            break;
                        }
                        if (!w_.in_queue_[v]) {
                            w_.queue_[qt++] = v;
                            if (qt == n_ + 1) qt = 0;
                            ++queued;
                            w_.in_queue_[v] = 1;
                        }
                    }
                    if (scans > scan_budget) {
                        component_failed = true;
                        break;
                    }
                }
                if (component_failed) break;
            }
        }
        return 0;
    }

    int extract_cycle(int start, int* cycle_out, int max_cycle) {
        const std::uint64_t stamp = w_.next_visit_stamp();
        int walk_len = 0;
        int x = start;
        while (x >= 0 && x < n_ && w_.visit_stamp_[x] != stamp) {
            w_.visit_stamp_[x] = stamp;
            w_.walk_nodes_[walk_len] = x;
            w_.cycle_edges_[walk_len] = w_.spfa_parent_[x];
            ++walk_len;
            if (walk_len > n_ || w_.spfa_parent_[x] < 0) return 0;
            x = arc_tail(w_.spfa_parent_[x]);
        }
        if (x < 0 || x >= n_) return 0;
        int repeated_index = 0;
        while (repeated_index < walk_len && w_.walk_nodes_[repeated_index] != x) ++repeated_index;
        if (repeated_index >= walk_len) return 0;

        const int cycle_len = walk_len - repeated_index;
        if (cycle_len <= 0 || cycle_len > max_cycle) return 0;
        int out = 0;
        for (int p = walk_len - 1; p >= repeated_index; --p) {
            const int e = w_.cycle_edges_[p];
            if (e < 0) return 0;
            w_.cycle_nodes_[out] = e;
            ++out;
        }
        for (int i = 0; i < cycle_len; ++i) {
            cycle_out[i] = w_.cycle_nodes_[i];
        }
        KahanLogSum log_gain;
        for (int i = 0; i < cycle_len; ++i) log_gain.add(w_.edge_gain_[cycle_out[i]]);
        if (!(log_gain.value() > 0.0)) return 0;
        return cycle_len;
    }

    bool find_exit_path(int attach, const int* cycle_nodes, int cycle_len,
                        int* tail_out, int max_tail, int* tail_len_out) {
        std::fill(w_.in_queue_.begin(), w_.in_queue_.begin() + n_, 0);
        for (int i = 0; i < cycle_len; ++i) w_.in_queue_[cycle_nodes[i]] = 1;
        const std::uint64_t stamp = w_.next_visit_stamp();
        std::fill(w_.parent_edge_.begin(), w_.parent_edge_.begin() + n_, -1);

        int qh = 0, qt = 0, count = 0;
        w_.queue_[qt++] = attach;
        count = 1;
        w_.visit_stamp_[attach] = stamp;
        while (count > 0) {
            const int u = w_.queue_[qh++];
            if (qh == n_ + 1) qh = 0;
            --count;
            if (u == t_) break;
            for (int idx = w_.outgoing_offset_[u]; idx < w_.outgoing_offset_[u + 1]; ++idx) {
                const int e = w_.outgoing_adj_[idx];
                if (w_.edge_capacity_[e] <= 0.0) continue;
                const int v = w_.edge_to_[e];
                if (w_.in_queue_[v] && v != attach) continue;
                if (w_.visit_stamp_[v] == stamp) continue;
                w_.visit_stamp_[v] = stamp;
                w_.parent_edge_[v] = e;
                w_.queue_[qt++] = v;
                if (qt == n_ + 1) qt = 0;
                ++count;
            }
        }
        if (w_.visit_stamp_[t_] != stamp) return false;

        int backward_len = 0;
        int x = t_;
        while (x != attach) {
            const int e = w_.parent_edge_[x];
            if (e < 0 || backward_len >= max_tail) return false;
            w_.path_edges_[backward_len++] = e;
            x = arc_tail(e);
        }
        *tail_len_out = backward_len;
        for (int i = 0; i < backward_len; ++i) {
            tail_out[i] = w_.path_edges_[backward_len - 1 - i];
        }
        return true;
    }

    std::uint64_t augment_cycle_structures() {
        std::uint64_t made = 0;
        while (st_.source_augmentations + st_.cycle_structures < opt_.max_structures) {
            compute_sink_reachability();
            int cycle_len = find_positive_cycle(w_.cycle_edges_.data(), n_);
            if (cycle_len == 0) break;

            for (int i = 0; i < cycle_len; ++i) {
                w_.cycle_nodes_[i] = arc_tail(w_.cycle_edges_[i]);
            }

            bool augmented = false;
            for (int rotation = 0; rotation < cycle_len && !augmented; ++rotation) {
                const int attach = w_.cycle_nodes_[rotation];
                int tail_len = 0;
                if (attach == t_) {
                    tail_len = 0;
                } else if (!find_exit_path(attach, w_.cycle_nodes_.data(), cycle_len,
                                           w_.queue_.data(), n_, &tail_len)) {
                    continue;
                }

                // Rotate the cycle into path_edges_; find_exit_path has already
                // copied its result into queue_, so this scratch is reusable.
                for (int i = 0; i < cycle_len; ++i) {
                    w_.path_edges_[i] = w_.cycle_edges_[(rotation + i) % cycle_len];
                }
                if (augment_cycle_chain(w_.path_edges_.data(), cycle_len,
                                       w_.queue_.data(), tail_len)) {
                    ++st_.cycle_structures;
                    ++made;
                    augmented = true;
                }
            }
            if (!augmented) break;
        }
        return made;
    }

    bool augment_cycle_chain(const int* cycle, int cycle_len,
                              const int* tail, int tail_len) {
        KahanLogSum cycle_prefix;
        long double log_a = std::numeric_limits<long double>::infinity();
        for (int i = 0; i < cycle_len; ++i) {
            const int e = cycle[i];
            if (w_.edge_capacity_[e] <= 0.0) return false;
            const long double cap_log = std::log(static_cast<long double>(w_.edge_capacity_[e]));
            log_a = std::min(log_a, cap_log - cycle_prefix.sum);
            cycle_prefix.add(w_.edge_gain_[e]);
        }
        const long double log_gain_cycle = cycle_prefix.sum;
        if (!(log_gain_cycle > 0.0L)) return false;
        const long double surplus = std::expm1(log_gain_cycle);
        if (!(surplus > 0.0L)) return false;
        const long double log_surplus = std::log(surplus);

        KahanLogSum tail_prefix;
        long double log_y0 = std::numeric_limits<long double>::infinity();
        for (int j = 0; j < tail_len; ++j) {
            const int e = tail[j];
            if (w_.edge_capacity_[e] <= 0.0) return false;
            const long double cap_log = std::log(static_cast<long double>(w_.edge_capacity_[e]));
            log_y0 = std::min(log_y0, cap_log - tail_prefix.sum);
            tail_prefix.add(w_.edge_gain_[e]);
        }
        if (tail_len > 0) {
            log_a = std::min(log_a, log_y0 - log_surplus);
        }
        // Clamping in push_residual makes the chosen bottleneck exactly tight.
        if (!std::isfinite(log_a)) return false;

        KahanLogSum prefix;
        for (int i = 0; i < cycle_len; ++i) {
            const int e = cycle[i];
            const double amount = safe_exp(static_cast<double>(log_a + prefix.sum));
            push_residual(e, amount);
            prefix.add(w_.edge_gain_[e]);
        }

        KahanLogSum tail_log_prefix;
        for (int j = 0; j < tail_len; ++j) {
            const int e = tail[j];
            const double amount = safe_exp(static_cast<double>(log_a + log_surplus + tail_log_prefix.sum));
            push_residual(e, amount);
            tail_log_prefix.add(w_.edge_gain_[e]);
        }
        return true;
    }

    void write_flows() {
        for (int i = 0; i < m_; ++i) {
            const double initial_capacity = p_.arcs[static_cast<std::size_t>(i)].capacity;
            double flow = w_.flow_[i];
            if (!std::isfinite(flow) || flow < 0.0) flow = 0.0;
            if (flow > initial_capacity) flow = initial_capacity;
            flows_[i] = flow;
        }
    }

    bool solve_label_constraints() {
        std::fill(w_.label_log_.begin(), w_.label_log_.begin() + n_, 0.0);
        std::fill(w_.spfa_parent_.begin(), w_.spfa_parent_.begin() + n_, -1);
        std::fill(w_.level_.begin(), w_.level_.begin() + n_, 0);
        std::fill(w_.in_queue_.begin(), w_.in_queue_.begin() + n_, 0);

        int qh = 0, qt = 0, count = 0;
        for (int v = 0; v < n_; ++v) {
            w_.queue_[qt++] = v;
            if (qt == n_ + 1) qt = 0;
            ++count;
            w_.in_queue_[v] = 1;
        }
        long long relaxations = 0;
        const long long limit = 30LL * static_cast<long long>(m_) + 500000LL;
        while (count > 0) {
            const int u = w_.queue_[qh++];
            if (qh == n_ + 1) qh = 0;
            --count;
            w_.in_queue_[u] = 0;
            for (int idx = w_.outgoing_offset_[u]; idx < w_.outgoing_offset_[u + 1]; ++idx) {
                const int e = w_.outgoing_adj_[idx];
                if (w_.edge_capacity_[e] <= 0.0) continue;
                const int v = w_.edge_to_[e];
                const double candidate = w_.label_log_[u] + w_.edge_log_gain_[e];
                ++relaxations;
                if (candidate <= w_.label_log_[v]) continue;
                w_.label_log_[v] = candidate;
                w_.spfa_parent_[v] = e;
                w_.level_[v] = w_.level_[u] + 1;
                if (w_.level_[v] >= n_) return false;
                if (!w_.in_queue_[v]) {
                    w_.queue_[qt++] = v;
                    if (qt == n_ + 1) qt = 0;
                    ++count;
                    w_.in_queue_[v] = 1;
                }
            }
            if (relaxations > limit) return false;
        }
        st_.relaxations += static_cast<std::uint64_t>(relaxations);
        return true;
    }

    void build_prices() {
        const bool feasible = solve_label_constraints();
        double anchor_log = w_.label_log_[t_];
        double max_abs = 0.0;
        for (int v = 0; v < n_; ++v) {
            double log_price = w_.label_log_[v] - anchor_log;
            if (!feasible) log_price = std::max(-700.0, std::min(700.0, log_price));
            max_abs = std::max(max_abs, std::abs(log_price));
            prices_[v] = safe_exp(log_price);
            if (prices_[v] == 0.0) prices_[v] = std::numeric_limits<double>::min();
            if (prices_[v] == std::numeric_limits<double>::max()) prices_[v] = 1.0e308;
            if (!log_prices_.empty()) log_prices_[v] = log_price;
        }
        st_.max_log_price = max_abs;
        if (!feasible) st_.reduced_gain_violation = 1.0;
    }
};

} // namespace

Status Solver::solve(const ProblemView& problem, std::span<double> flows,
                     std::span<double> prices, std::span<double> log_prices,
                     const Options& options, Stats* stats) {
    Stats local;
    Stats& out = stats != nullptr ? *stats : local;
    out = Stats{};
    Engine engine(ws_, problem, flows, prices, log_prices, options, out);
    return engine.run();
}

CertificateReport verify_certificate_scratch(const ProblemView& problem,
                                             std::span<const double> flows,
                                             std::span<const double> prices,
                                             double tolerance,
                                             std::span<long double> inflow,
                                             std::span<long double> outflow) {
    CertificateReport report;
    const int n = problem.node_count;
    const int m = static_cast<int>(problem.arcs.size());
    if (n <= 0 || problem.sink < 0 || problem.sink >= n ||
        flows.size() < static_cast<std::size_t>(m) ||
        prices.size() < static_cast<std::size_t>(n) ||
        inflow.size() < static_cast<std::size_t>(n) ||
        outflow.size() < static_cast<std::size_t>(n) ||
        !std::isfinite(tolerance) || tolerance <= 0.0) {
        return report;
    }

    std::fill(inflow.begin(), inflow.end(), 0.0L);
    std::fill(outflow.begin(), outflow.end(), 0.0L);
    long double sink_in = 0.0L;
    long double sink_out = 0.0L;
    long double capacity_error = 0.0L;

    for (int i = 0; i < m; ++i) {
        const Arc& arc = problem.arcs[static_cast<std::size_t>(i)];
        const double f = flows[static_cast<std::size_t>(i)];
        if (!std::isfinite(f)) {
            report.capacity_error = 1.0;
            return report;
        }
        const long double fl = static_cast<long double>(f);
        const long double gain = static_cast<long double>(arc.gain);
        inflow[arc.to] += gain * fl;
        outflow[arc.from] += fl;
        if (arc.to == problem.sink) sink_in += gain * fl;
        if (arc.from == problem.sink) sink_out += fl;

        const long double cap_scale = std::max({1.0L, static_cast<long double>(arc.capacity), std::abs(fl)});
        const long double over = std::max(0.0L, fl - static_cast<long double>(arc.capacity));
        const long double negative = std::max(0.0L, -fl);
        capacity_error = std::max(capacity_error, std::max(over, negative) / cap_scale);
    }

    long double conservation_error = 0.0L;
    const int exempt_source = (problem.mode == Mode::SourceSink && problem.source >= 0 &&
                               problem.source != problem.sink) ? problem.source : -1;
    for (int v = 0; v < n; ++v) {
        if (v == problem.sink || v == exempt_source) continue;
        const long double scale = std::max({1.0L, std::abs(inflow[v]), std::abs(outflow[v])});
        conservation_error = std::max(conservation_error, std::abs(inflow[v] - outflow[v]) / scale);
    }

    const long double objective = sink_in - sink_out;

    long double dual_sum = 0.0L;
    long double reduced_violation = 0.0L;
    std::size_t residual_count = 0;

    for (int i = 0; i < m; ++i) {
        const Arc& arc = problem.arcs[static_cast<std::size_t>(i)];
        const double f = flows[static_cast<std::size_t>(i)];
        const double c = arc.capacity;
        const double g = arc.gain;
        const double mu_u = prices[static_cast<std::size_t>(arc.from)];
        const double mu_v = prices[static_cast<std::size_t>(arc.to)];
        if (!std::isfinite(mu_u) || !std::isfinite(mu_v) || mu_u <= 0.0 || mu_v <= 0.0) {
            report.reduced_gain_violation = 1.0;
            return report;
        }

        const long double r_original = static_cast<long double>(g) *
            static_cast<long double>(mu_u) / static_cast<long double>(mu_v);
        if (c > 0.0) {
            dual_sum += static_cast<long double>(c) *
                std::max(0.0L, r_original - 1.0L) / static_cast<long double>(mu_u);
        }

        auto check_residual = [&](int tail, int head, double residual_gain, double residual_capacity) {
            if (!(residual_capacity > 0.0) || !std::isfinite(residual_gain)) return;
            ++residual_count;
            const long double rho = static_cast<long double>(residual_gain) *
                static_cast<long double>(prices[static_cast<std::size_t>(tail)]) /
                static_cast<long double>(prices[static_cast<std::size_t>(head)]);
            reduced_violation = std::max(reduced_violation, std::max(0.0L, rho - 1.0L));
        };

        if (f < c) check_residual(arc.from, arc.to, g, c - f);
        if (f > 0.0) check_residual(arc.to, arc.from, 1.0 / g, g * f);
    }

    long double dual_bound = static_cast<long double>(prices[problem.sink]) * dual_sum;
    if (exempt_source >= 0) {
        const long double source_balance = inflow[exempt_source] - outflow[exempt_source];
        dual_bound -= static_cast<long double>(prices[problem.sink]) * source_balance /
            static_cast<long double>(prices[exempt_source]);
    }
    const long double gap_scale = std::max({1.0L, std::abs(objective), std::abs(dual_bound)});
    const long double gap = std::abs(dual_bound - objective) / gap_scale;

    report.valid = std::isfinite(objective) && std::isfinite(dual_bound) &&
        conservation_error <= tolerance && capacity_error <= tolerance &&
        reduced_violation <= tolerance && gap <= 1.0e-10L;
    report.sink_net_inflow = static_cast<double>(objective);
    report.dual_upper_bound = static_cast<double>(dual_bound);
    report.relative_gap = static_cast<double>(gap);
    report.conservation_error = static_cast<double>(conservation_error);
    report.capacity_error = static_cast<double>(capacity_error);
    report.reduced_gain_violation = static_cast<double>(reduced_violation);
    report.residual_arc_count = residual_count;
    return report;
}

CertificateReport verify_certificate(const ProblemView& problem,
                                     std::span<const double> flows,
                                     std::span<const double> prices,
                                     double tolerance) {
    std::vector<long double> inflow(static_cast<std::size_t>(problem.node_count), 0.0L);
    std::vector<long double> outflow(static_cast<std::size_t>(problem.node_count), 0.0L);
    return verify_certificate_scratch(problem, flows, prices, tolerance, inflow, outflow);
}

} // namespace gsb::ggf
