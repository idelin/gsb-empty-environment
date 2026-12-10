#include "sparse_lp/ipm.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace slp {

namespace {

struct BenchConfig {
    int m = 50000;
    int n = 150000;
    int dense_k = 4;
    int dense_degree = 25000;
    int newton_steps = 20;
    int warmup_steps = 2;
    int ipm_max_iterations = 80;
    double scale_min_log10 = -4.0;
    double scale_max_log10 = 4.0;
    int refinements = 8;
    int ipm_refinements = 8;
    double ipm_newton_failure = 1.0e-4;
    double cholesky_regularization = 0.0;
    double max_reduced_scale = 1.0e5;
    OrderingKind ordering = OrderingKind::MinimumDegree;
    bool verbose_ipm = false;
    bool run_ipm = true;
    bool run_newton_sequence = true;
    std::string json_path;
};

double secondsNow() {
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

long long peakRssBytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return -1;
#if defined(__APPLE__)
    return static_cast<long long>(usage.ru_maxrss);
#else
    return static_cast<long long>(usage.ru_maxrss) * 1024LL;
#endif
}

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

double deterministicUnit(std::uint64_t seed) {
    std::uint64_t state = seed * 0x9e3779b97f4a7c15ULL + 0x1234567ULL;
    return static_cast<double>(splitmix64(state) >> 11) /
           static_cast<double>(1ULL << 53);
}

struct GeneratedModel {
    SparseMatrix A;
    std::vector<int> dense_columns;
    std::vector<double> b;
    std::vector<double> c;
    std::vector<double> lower;
    std::vector<double> upper;
    long long generator_nnz = 0;
    long long branch_nnz = 0;
    long long dense_nnz = 0;
    long long security_nnz = 0;
};

GeneratedModel generateModel(const BenchConfig& config) {
    const int m = config.m;
    const int n = config.n;
    const int dense_k = config.dense_k;
    const int dense_degree = config.dense_degree;
    const int block_rows = 125;
    const int block_count = m / block_rows;

    if (m % block_rows != 0) throw std::invalid_argument("benchmark m must be divisible by 125");
    const int generator_count = m;
    const int branch_count = m;
    const int dense_count = dense_k;
    const int security_count = n - generator_count - branch_count - dense_count;
    if (security_count <= 0) throw std::invalid_argument("benchmark n is too small");

    std::vector<Triplet> trips;
    trips.reserve(static_cast<std::size_t>(n) * 7);

    auto add = [&](int row, int col, double value) {
        trips.push_back({row, col, value});
    };

    // One generator-like variable per constraint row.
    for (int i = 0; i < m; ++i) {
        add(i, i, 1.0 + 0.05 * std::sin(static_cast<double>(i) * 1.7));
    }

    // 49,600 local path branches inside 400 blocks plus 400 inter-block links.
    int branch_col = generator_count;
    for (int block = 0; block < block_count; ++block) {
        const int start = block * block_rows;
        for (int edge = 0; edge + 1 < block_rows; ++edge) {
            const int row_a = start + edge;
            const int row_b = start + edge + 1;
            const double coefficient =
                0.8 + 0.04 * std::cos(static_cast<double>(branch_col) * 0.11);
            add(row_a, branch_col, coefficient);
            add(row_b, branch_col, -coefficient);
            ++branch_col;
        }
    }
    for (int block = 0; block < block_count; ++block) {
        const int row_a = block * block_rows + block_rows - 1;
        const int row_b = (block + 1) % block_count * block_rows;
        const double coefficient =
            0.75 + 0.05 * std::cos(static_cast<double>(branch_col) * 0.07);
        add(row_a, branch_col, coefficient);
        add(row_b, branch_col, -coefficient);
        ++branch_col;
    }
    if (branch_col != generator_count + branch_count) {
        throw std::runtime_error("branch variable count mismatch");
    }

    // Four deliberately dense rank-one columns with exact 25k nonzeros each.
    std::vector<int> dense_columns;
    dense_columns.reserve(dense_k);
    for (int d = 0; d < dense_k; ++d) {
        const int col = generator_count + branch_count + d;
        dense_columns.push_back(col);
        int added = 0;
        for (int i = 0; i < m && added < dense_degree; ++i) {
            bool selected = false;
            if (d == 0) selected = (i % 2 == 0);
            if (d == 1) selected = (i % 2 == 1);
            if (d == 2) selected = (i % 4 == 0 || i % 4 == 1);
            if (d == 3) selected = (i % 4 == 2 || i % 4 == 3);
            if (selected) {
                const double value =
                    0.70 + 0.18 * std::sin(static_cast<double>(i + d * 997) * 0.37);
                add(i, col, value);
                ++added;
            }
        }
        if (added != dense_degree) throw std::runtime_error("dense column degree mismatch");
    }

    // 49,996 local security/redispatch columns.  The first 60 have degree 16;
    // all others have degree 15, giving exactly 750,000 additional nonzeros.
    const int security_base = generator_count + branch_count + dense_count;
    const int vars_per_block = security_count / block_count;
    const int remainder = security_count % block_count;
    int security_index = 0;
    for (int block = 0; block < block_count; ++block) {
        const int count_here = vars_per_block + (block < remainder ? 1 : 0);
        const int row_start = block * block_rows;
        for (int q = 0; q < count_here; ++q) {
            const int col = security_base + security_index;
            const int degree = security_index < 60 ? 16 : 15;
            const int start_span = block_rows - degree + 1;
            const int window_start = (q * 17 + block * 7) % start_span;
            for (int t = 0; t < degree; ++t) {
                const int row = row_start + window_start + t;
                const double value =
                    0.50 + 0.03 * std::sin(static_cast<double>(security_index) * 0.13 + t);
                add(row, col, value);
            }
            ++security_index;
        }
    }
    if (security_index != security_count) throw std::runtime_error("security variable count mismatch");
    if (static_cast<int>(trips.size()) != 1000000) {
        std::cerr << "warning: generated nnz=" << trips.size() << " expected 1000000\n";
    }

    GeneratedModel model;
    model.A = SparseMatrix(m, n, std::move(trips));
    model.dense_columns = std::move(dense_columns);
    model.lower.assign(n, 0.0);
    model.upper.resize(n);
    model.c.resize(n);
    std::vector<double> known_x(n);
    for (int j = 0; j < n; ++j) {
        model.upper[j] = 10.0 + 2.0 * (0.5 + 0.5 * std::sin(j * 0.013));
        model.c[j] = 1.0 + 0.10 * std::cos(j * 0.031);
        known_x[j] = 1.0 + 0.20 * std::sin(j * 0.051);
    }
    model.b = model.A.multiply(known_x);
    model.generator_nnz = generator_count;
    model.branch_nnz = branch_count * 2;
    model.dense_nnz = static_cast<long long>(dense_k) * dense_degree;
    model.security_nnz = 60LL * 16 + static_cast<long long>(security_count - 60) * 15;
    return model;
}

struct StepTiming {
    double total;
    double assembly;
    double factor;
    double woodbury;
    double residual;
    double relative_residual;
    int refinements;
};

void printJson(const BenchConfig& config, const GeneratedModel& model,
               const LpResult* ipm, const std::vector<StepTiming>& timings,
               double setup_seconds, double wall_seconds, long long rss_bytes,
               const std::string& output_path) {
    double sum = 0.0;
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = 0.0;
    for (const auto& t : timings) {
        sum += t.total;
        minimum = std::min(minimum, t.total);
        maximum = std::max(maximum, t.total);
    }
    const double median = [&] {
        std::vector<double> values;
        for (const auto& t : timings) values.push_back(t.total);
        std::sort(values.begin(), values.end());
        if (values.empty()) return 0.0;
        return values[values.size() / 2];
    }();

    std::ofstream out;
    std::ostream* json = &std::cout;
    if (!output_path.empty()) {
        out.open(output_path);
        json = &out;
    }
    std::ostream& o = *json;
    o << "{\n";
    o << "  \"model\": {\"rows\": " << config.m << ", \"cols\": " << config.n
      << ", \"nnz\": " << model.A.nnz() << ", \"dense_columns\": " << config.dense_k
      << ", \"dense_nnz\": " << model.dense_nnz << "},\n";
    o << "  \"memory\": {\"peak_rss_bytes\": " << rss_bytes
      << ", \"peak_rss_mib\": " << std::fixed << std::setprecision(2)
      << rss_bytes / (1024.0 * 1024.0) << "},\n";
    o << "  \"setup_seconds\": " << setup_seconds << ",\n";
    o << "  \"newton_steps\": " << timings.size() << ",\n";
    o << "  \"newton_seconds\": {\"total\": " << sum << ", \"median\": " << median
      << ", \"min\": " << minimum << ", \"max\": " << maximum << ", \"mean\": "
      << (timings.empty() ? 0.0 : sum / timings.size()) << "},\n";
    if (ipm) {
        o << "  \"ipm\": {\"status\": \"" << toString(ipm->status)
          << "\", \"iterations\": " << ipm->iterations
          << ", \"gap\": " << std::scientific << std::setprecision(12) << ipm->duality_gap
          << ", \"primal_residual_inf\": " << ipm->primal_residual_inf
          << ", \"dual_residual_inf\": " << ipm->dual_residual_inf
          << ", \"objective\": " << std::fixed << std::setprecision(6) << ipm->objective
          << ", \"seconds\": " << ipm->solve_seconds << "},\n";
    }
    o << "  \"wall_seconds\": " << wall_seconds << "\n";
    o << "}\n";
}

}  // namespace

}  // namespace slp

using namespace slp;

int main(int argc, char** argv) {
    BenchConfig config;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + arg);
            return argv[++i];
        };
        if (arg == "--m") config.m = std::stoi(next());
        else if (arg == "--n") config.n = std::stoi(next());
        else if (arg == "--dense-k") config.dense_k = std::stoi(next());
        else if (arg == "--dense-degree") config.dense_degree = std::stoi(next());
        else if (arg == "--steps") config.newton_steps = std::stoi(next());
        else if (arg == "--warmup") config.warmup_steps = std::stoi(next());
        else if (arg == "--ipm-iterations") config.ipm_max_iterations = std::stoi(next());
        else if (arg == "--scale-min-log") config.scale_min_log10 = std::stod(next());
        else if (arg == "--scale-max-log") config.scale_max_log10 = std::stod(next());
        else if (arg == "--refinements") config.refinements = std::stoi(next());
        else if (arg == "--ipm-refinements") config.ipm_refinements = std::stoi(next());
        else if (arg == "--ipm-newton-fail") config.ipm_newton_failure = std::stod(next());
        else if (arg == "--regularization") config.cholesky_regularization = std::stod(next());
        else if (arg == "--max-reduced-scale") config.max_reduced_scale = std::stod(next());
        else if (arg == "--ordering") {
            std::string value = next();
            if (value == "natural") config.ordering = OrderingKind::Natural;
            else if (value == "rcm") config.ordering = OrderingKind::ReverseCuthillMcKee;
            else config.ordering = OrderingKind::MinimumDegree;
        }
        else if (arg == "--verbose-ipm") config.verbose_ipm = true;
        else if (arg == "--no-ipm") config.run_ipm = false;
        else if (arg == "--no-newton-sequence") config.run_newton_sequence = false;
        else if (arg == "--json") config.json_path = next();
        else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: benchmark [--m N] [--n N] [--dense-k K] "
                         "[--dense-degree N] [--steps N] [--json PATH]\n";
            return 0;
        } else {
            std::cerr << "unknown argument: " << arg << '\n';
            return 2;
        }
    }

    const double wall_start = secondsNow();
    std::cout << "Generating benchmark model: m=" << config.m << " n=" << config.n << '\n';
    GeneratedModel model = generateModel(config);
    std::cout << "A nnz=" << model.A.nnz()
              << " (generator=" << model.generator_nnz
              << ", branch=" << model.branch_nnz
              << ", dense=" << model.dense_nnz
              << ", security=" << model.security_nnz << ")\n";

    LpResult ipm_result;
    bool have_ipm = false;
    if (config.run_ipm) {
        LpOptions options;
        options.max_iterations = config.ipm_max_iterations;
        options.gap_tolerance = 5.0e-10;
        options.residual_tolerance = 5.0e-10;
        options.normalized_tolerance = 1.0e-13;
        options.centering_factor = 0.15;
        options.step_safety = 0.99995;
        options.verbose = config.verbose_ipm;
        options.newton.ordering = config.ordering;
        options.newton.dense_columns = model.dense_columns;
        options.newton.iterative_refinements = config.ipm_refinements;
        options.newton.refinement_residual_tolerance = 1.0e-13;
        options.newton.pivot_tolerance = 1.0e-14;
        options.newton.failure_relative_tolerance = config.ipm_newton_failure;
        options.newton.cholesky_regularization = config.cholesky_regularization;
        options.max_reduced_scale = config.max_reduced_scale;

        LpProblem problem{model.A, model.b, model.c, model.lower, model.upper};
        std::cout << "Running primal-dual IPM...\n";
        LpSolver solver(options);
        ipm_result = solver.solve(problem);
        have_ipm = true;
        std::cout << "IPM status=" << toString(ipm_result.status)
                  << " iterations=" << ipm_result.iterations
                  << " gap=" << std::scientific << std::setprecision(6)
                  << ipm_result.duality_gap
                  << " rp_inf=" << ipm_result.primal_residual_inf
                  << " rd_inf=" << ipm_result.dual_residual_inf
                  << " seconds=" << std::fixed << std::setprecision(3)
                  << ipm_result.solve_seconds << '\n';
        if (!ipm_result.message.empty()) std::cout << "message: " << ipm_result.message << '\n';
    }

    std::vector<StepTiming> timings;
    double setup_seconds = 0.0;
    if (config.run_newton_sequence) {
        NewtonOptions newton_options;
        newton_options.ordering = config.ordering;
        newton_options.dense_columns = model.dense_columns;
        newton_options.iterative_refinements = config.refinements;
        newton_options.refinement_residual_tolerance = 1.0e-13;
        newton_options.pivot_tolerance = 1.0e-14;
        newton_options.failure_relative_tolerance = 1.0e-7;
        newton_options.cholesky_regularization = config.cholesky_regularization;

        const double setup_start = secondsNow();
        SparseNewtonSolver newton_solver(model.A, newton_options);
        setup_seconds = secondsNow() - setup_start;
        std::cout << "Newton symbolic setup=" << std::fixed << std::setprecision(3)
                  << setup_seconds << "s factor_nnz=" << newton_solver.cholesky().factorNnz()
                  << " dense=" << newton_solver.denseColumns().size() << '\n';

        const int n = config.n;
        std::vector<double> scale(n), rhs(config.m), solution;
        for (int j = 0; j < n; ++j) {
            const double unit = deterministicUnit(static_cast<std::uint64_t>(j) + 17);
            const double log_scale =
                config.scale_min_log10 +
                (config.scale_max_log10 - config.scale_min_log10) * unit;
            scale[j] = std::pow(10.0, log_scale);
        }
        for (int i = 0; i < config.m; ++i) {
            rhs[i] = 2.0 * deterministicUnit(static_cast<std::uint64_t>(i) + 991) - 1.0;
        }

        for (int step = 0; step < config.warmup_steps + config.newton_steps; ++step) {
            // Vary the diagonal scales slightly while retaining the extreme range.
            if (step >= config.warmup_steps) {
                for (int j = 0; j < n; ++j) {
                    const double wave = 1.0 + 0.25 * std::sin(step * 0.7 + j * 0.017);
                    const double unit = deterministicUnit(
                                                        static_cast<std::uint64_t>(j) +
                                                        static_cast<std::uint64_t>(step) * 1000003ULL);
                    const double log_scale = config.scale_min_log10 +
                        (config.scale_max_log10 - config.scale_min_log10) * unit;
                    scale[j] = std::pow(10.0, log_scale) * wave;
                }
            }
            NewtonSolveDiagnostics diag;
            const double start = secondsNow();
            const bool ok = newton_solver.solve(scale, rhs, solution, diag);
            const double total = secondsNow() - start;
            if (!ok) {
                std::cerr << "Newton step " << step << " failed: " << diag.message
                          << " status=" << static_cast<int>(diag.status)
                          << " relres=" << std::scientific << diag.relative_residual
                          << " resinf=" << diag.residual_inf
                          << " refinements=" << diag.refinement_steps
                          << " factor=" << diag.factor_seconds
                          << " minpivot=" << std::scientific << diag.minimum_pivot << '\n';
                return 3;
            }
            if (step >= config.warmup_steps) {
                timings.push_back({total, diag.assembly_seconds, diag.factor_seconds,
                                   diag.woodbury_seconds, diag.residual_inf,
                                   diag.relative_residual, diag.refinement_steps});
                std::cout << "step " << (step - config.warmup_steps + 1)
                          << ": total=" << std::fixed << std::setprecision(4) << total * 1000.0
                          << "ms assembly=" << diag.assembly_seconds * 1000.0
                          << " factor=" << diag.factor_seconds * 1000.0
                          << " woodbury/refine=" << diag.woodbury_seconds * 1000.0
                          << "ms relres=" << std::scientific << diag.relative_residual
                          << " refine=" << diag.refinement_steps << '\n';
            }
        }
    }

    const long long rss = peakRssBytes();
    const double wall = secondsNow() - wall_start;
    printJson(config, model, have_ipm ? &ipm_result : nullptr, timings,
              setup_seconds, wall, rss, config.json_path);
    std::cout << "Peak RSS=" << std::fixed << std::setprecision(1) << rss / (1024.0 * 1024.0)
              << " MiB wall=" << wall << "s\n";

    bool acceptance_ok = true;
    if (have_ipm && ipm_result.status != LpStatus::Optimal) acceptance_ok = false;
    if (have_ipm && (ipm_result.duality_gap > 1.0e-9 ||
                     ipm_result.primal_residual_inf > 1.0e-9 ||
                     ipm_result.dual_residual_inf > 1.0e-9)) {
        acceptance_ok = false;
    }
    if (rss > 420LL * 1024 * 1024) acceptance_ok = false;
    if (!timings.empty()) {
        double mean = 0.0;
        for (const auto& t : timings) mean += t.total;
        mean /= timings.size();
        if (mean > 0.48) acceptance_ok = false;  // 12s baseline / 25x
        std::cout << "Mean Newton step=" << mean * 1000.0 << "ms; "
                     "implied speedup over 12s conventional baseline="
                  << 12.0 / mean << "x\n";
    }
    std::cout << (acceptance_ok ? "ACCEPTANCE CHECKS PASSED\n"
                                : "ACCEPTANCE CHECKS FAILED\n");
    return acceptance_ok ? 0 : 4;
}
