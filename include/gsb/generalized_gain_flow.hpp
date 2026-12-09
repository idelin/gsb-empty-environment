#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace gsb::ggf {

inline constexpr int kInvalidNode = -1;
inline constexpr double kDefaultRelativeTolerance = 1.0e-12;

enum class Status : std::int32_t {
    Ok = 0,
    InvalidArgument = 1,
    NumericalFailure = 2,
    IterationLimit = 3,
};

enum class Mode : std::int32_t {
    /// Conservation is enforced at every node except source and sink.
    SourceSink = 0,
    /// Conservation is enforced at every node except sink; gain cycles may
    /// feed an outgoing chain to the sink.
    SinkConservation = 1,
};

struct Arc {
    int from = 0;
    int to = 0;
    double capacity = 0.0;
    double gain = 1.0;
};

struct ProblemView {
    int node_count = 0;
    int sink = -1;
    int source = -1;
    Mode mode = Mode::SourceSink;
    std::span<const Arc> arcs;
};

struct Options {
    double numeric_tolerance = 1.0e-12;
    std::uint64_t max_structures = 2'000'000;
    int max_dinic_phases = 256;
    bool build_certificate = true;
};

struct Stats {
    Status status = Status::InvalidArgument;
    double sink_net_inflow = 0.0;
    double dual_upper_bound = 0.0;
    double relative_gap = 1.0;
    double conservation_error = 0.0;
    double capacity_error = 0.0;
    double reduced_gain_violation = 1.0;
    double max_log_price = 0.0;
    std::uint64_t source_augmentations = 0;
    std::uint64_t cycle_structures = 0;
    std::uint64_t relaxations = 0;
    int dinic_phases = 0;
    double solve_seconds = 0.0;
    std::size_t workspace_bytes = 0;
};

struct CertificateReport {
    bool valid = false;
    double sink_net_inflow = 0.0;
    double dual_upper_bound = 0.0;
    double relative_gap = 1.0;
    double conservation_error = 0.0;
    double capacity_error = 0.0;
    double reduced_gain_violation = 1.0;
    std::size_t residual_arc_count = 0;
};

/// Preallocated, reusable scratch storage.  Construct once for the largest
/// expected n/m; repeated Solver::solve calls do not grow these arrays.
class Workspace {
public:
    Workspace() = default;
    Workspace(int max_nodes, int max_arcs);

    void allocate(int max_nodes, int max_arcs);
    [[nodiscard]] std::size_t bytes() const noexcept;
    [[nodiscard]] int max_nodes() const noexcept { return max_nodes_; }
    [[nodiscard]] int max_arcs() const noexcept { return max_arcs_; }
    [[nodiscard]] std::uint64_t next_visit_stamp() noexcept {
        return ++visit_stamp_counter_;
    }

public:
    int max_nodes_ = 0;
    int max_arcs_ = 0;

    std::vector<int> edge_to_;
    std::vector<double> edge_gain_;
    std::vector<double> edge_log_gain_;
    std::vector<double> edge_capacity_;
    std::vector<int> outgoing_adj_;
    std::vector<int> outgoing_offset_;
    std::vector<int> incoming_adj_;
    std::vector<int> incoming_offset_;
    std::vector<int> arc_from_;
    std::vector<int> arc_to_;
    std::vector<double> flow_;

    std::vector<double> label_log_;
    std::vector<double> spfa_distance_;
    std::vector<int> level_;
    std::vector<int> current_adj_;
    std::vector<int> parent_edge_;
    std::vector<int> spfa_parent_;
    std::vector<int> route_parent_;
    std::vector<int> queue_;
    std::vector<int> walk_nodes_;
    std::vector<int> cycle_edges_;
    std::vector<int> cycle_nodes_;
    std::vector<int> path_edges_;
    std::vector<std::uint64_t> visit_stamp_;
    std::vector<unsigned char> reachable_to_sink_;
    std::vector<unsigned char> in_queue_;
    std::vector<int> component_size_;
    std::vector<int> component_head_;
    std::vector<long double> balance_in_;
    std::vector<long double> balance_out_;
    std::uint64_t visit_stamp_counter_ = 0;
};

class Solver {
public:
    explicit Solver(Workspace& workspace) noexcept : ws_(workspace) {}

    Status solve(const ProblemView& problem,
                 std::span<double> flows,
                 std::span<double> prices,
                 std::span<double> log_prices = {},
                 const Options& options = {},
                 Stats* stats = nullptr);

private:
    Workspace& ws_;
};

/// Independent checker used by tests and the benchmark.  It reconstructs the
/// residual graph from f and prices and evaluates the certificate directly.
CertificateReport verify_certificate(const ProblemView& problem,
                                     std::span<const double> flows,
                                     std::span<const double> prices,
                                     double tolerance = kDefaultRelativeTolerance);

[[nodiscard]] const char* status_name(Status status) noexcept;

} // namespace gsb::ggf
