#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace sparse_ba {

/// Result codes are stable across releases.  Zero always means that the
/// requested first-order convergence test was met.
enum class StatusCode : int {
    Success = 0,
    MaxIterations = 1,
    InvalidArgument = 2,
    NonFiniteEvaluation = 3,
    NumericalFailure = 4,
    Stalled = 5
};

enum class RobustKernel : int {
    None = 0,
    Huber = 1,
    Cauchy = 2,
    Tukey = 3,
    PseudoHuber = 4
};

using LossType = RobustKernel;

struct Options {
    int max_iterations = 250;

    /// The solver stops successfully when
    /// ||gradient||_inf <= gradient_tolerance + relative_gradient_tolerance*g0,
    /// where g0 is the initial scaled gradient infinity norm.
    double gradient_tolerance = 1e-12;
    double relative_gradient_tolerance = 1e-13;
    double parameter_tolerance = 1e-13;
    double objective_tolerance = 1e-14;

    double robust_threshold = 1.0;
    RobustKernel robust_kernel = RobustKernel::Huber;

    double initial_damping = 1e-4;
    double min_damping = 1e-15;
    double max_damping = 1e16;
    double damping_increase = 10.0;
    double damping_decrease = 0.3333333333333333;

    /// A hard upper bound for factor storage.  If the exact block Cholesky
    /// would exceed it, the matrix-free preconditioned CG fallback is used.
    std::size_t max_solver_memory_bytes = 300ull * 1024ull * 1024ull;

    bool allow_iterative_fallback = true;
    int max_pcg_iterations = 4000;
    double pcg_relative_tolerance = 1e-11;

    bool verbose = false;
};

struct Result {
    std::vector<double> parameters;
    double objective = 0.0;
    double gradient_inf_norm = 0.0;
    double relative_gradient_norm = 0.0;
    StatusCode status = StatusCode::InvalidArgument;
    int iterations = 0;
    int accepted_steps = 0;
    std::string message;

    bool converged() const noexcept {
        return status == StatusCode::Success;
    }
};

namespace detail {

template <class F, class... Args>
bool invoke_success(F& function, Args&&... args) {
    if constexpr (std::is_void_v<std::invoke_result_t<F&, Args...>>) {
        function(std::forward<Args>(args)...);
        return true;
    } else {
        return static_cast<bool>(function(std::forward<Args>(args)...));
    }
}

template <class F>
std::function<bool(std::span<const double>, std::span<double>)>
make_unary_span_callback(F function) {
    return [function = std::move(function)](
               std::span<const double> input,
               std::span<double> output) mutable -> bool {
        if constexpr (std::is_invocable_v<F&, std::span<const double>, std::span<double>>) {
            return detail::invoke_success(function, input, output);
        } else if constexpr (std::is_invocable_v<F&, const double*, double*>) {
            return detail::invoke_success(function, input.data(), output.data());
        } else {
            static_assert(std::is_invocable_v<F&, std::span<const double>, std::span<double>> ||
                              std::is_invocable_v<F&, const double*, double*>,
                          "callback must accept (span<const double>, span<double>) or "
                          "(const double*, double*) and may return bool or void");
            return false;
        }
    };
}

template <class F>
std::function<bool(std::span<const double>, std::span<double>, std::span<double>)>
make_block_span_callback(F function) {
    return [function = std::move(function)](
               std::span<const double> parameters,
               std::span<double> residuals,
               std::span<double> jacobian) mutable -> bool {
        if constexpr (std::is_invocable_v<F&, std::span<const double>, std::span<double>,
                                          std::span<double>>) {
            return detail::invoke_success(function, parameters, residuals, jacobian);
        } else if constexpr (std::is_invocable_v<F&, const double*, double*, double*>) {
            return detail::invoke_success(function, parameters.data(), residuals.data(),
                                          jacobian.data());
        } else {
            static_assert(
                std::is_invocable_v<F&, std::span<const double>, std::span<double>,
                                    std::span<double>> ||
                    std::is_invocable_v<F&, const double*, double*, double*>,
                "block callback must accept (parameters, residuals, jacobian) as either "
                "spans or raw pointers and may return bool or void");
            return false;
        }
    };
}

}  // namespace detail

/// Adapter that accepts either std::span or raw-pointer callbacks, and either
/// bool-returning or void-returning callbacks.  A false return aborts safely.
class ResidualFunction {
public:
    ResidualFunction() = default;

    template <class F>
    ResidualFunction(F&& function)
        : function_(detail::make_unary_span_callback(std::forward<F>(function))) {}

    template <class F>
    ResidualFunction& operator=(F&& function) {
        function_ = detail::make_unary_span_callback(std::forward<F>(function));
        return *this;
    }

    explicit operator bool() const noexcept {
        return static_cast<bool>(function_);
    }

    bool operator()(std::span<const double> parameters, std::span<double> residuals) const {
        return function_(parameters, residuals);
    }

private:
    std::function<bool(std::span<const double>, std::span<double>)> function_;
};

class JacobianFunction {
public:
    JacobianFunction() = default;

    template <class F>
    JacobianFunction(F&& function)
        : function_(detail::make_unary_span_callback(std::forward<F>(function))) {}

    template <class F>
    JacobianFunction& operator=(F&& function) {
        function_ = detail::make_unary_span_callback(std::forward<F>(function));
        return *this;
    }

    explicit operator bool() const noexcept {
        return static_cast<bool>(function_);
    }

    bool operator()(std::span<const double> parameters, std::span<double> jacobian) const {
        return function_(parameters, jacobian);
    }

private:
    std::function<bool(std::span<const double>, std::span<double>)> function_;
};

class BlockFunction {
public:
    BlockFunction() = default;

    template <class F>
    BlockFunction(F&& function)
        : function_(detail::make_block_span_callback(std::forward<F>(function))) {}

    template <class F>
    BlockFunction& operator=(F&& function) {
        function_ = detail::make_block_span_callback(std::forward<F>(function));
        return *this;
    }

    explicit operator bool() const noexcept {
        return static_cast<bool>(function_);
    }

    bool operator()(std::span<const double> parameters, std::span<double> residuals,
                    std::span<double> jacobian) const {
        return function_(parameters, residuals, jacobian);
    }

private:
    std::function<bool(std::span<const double>, std::span<double>, std::span<double>)>
        function_;
};

using BlockEvaluation = BlockFunction;

struct ResidualBlock {
    int residual_dimension = 0;
    std::vector<int> parameter_blocks;

    /// Preferred form: one callback fills both residual and row-major Jacobian.
    BlockFunction evaluate;

    /// Alternative form: separate callbacks.  Each Jacobian row contains the
    /// derivatives with respect to the concatenated listed parameter blocks.
    ResidualFunction residual;
    JacobianFunction jacobian;

    ResidualBlock() = default;

    ResidualBlock(int residual_size, std::vector<int> blocks, BlockFunction function)
        : residual_dimension(residual_size),
          parameter_blocks(std::move(blocks)),
          evaluate(std::move(function)) {}

    ResidualBlock(std::vector<int> blocks, int residual_size, BlockFunction function)
        : ResidualBlock(residual_size, std::move(blocks), std::move(function)) {}

    ResidualBlock(int residual_size, std::vector<int> blocks, ResidualFunction residual_function,
                  JacobianFunction jacobian_function)
        : residual_dimension(residual_size),
          parameter_blocks(std::move(blocks)),
          residual(std::move(residual_function)),
          jacobian(std::move(jacobian_function)) {}

    ResidualBlock(std::vector<int> blocks, int residual_size, ResidualFunction residual_function,
                  JacobianFunction jacobian_function)
        : ResidualBlock(residual_size, std::move(blocks), std::move(residual_function),
                        std::move(jacobian_function)) {}
};

struct Problem {
    std::vector<int> parameter_block_sizes;
    std::vector<ResidualBlock> residual_blocks;

    Problem() = default;

    Problem(std::vector<int> block_sizes, std::vector<ResidualBlock> blocks)
        : parameter_block_sizes(std::move(block_sizes)),
          residual_blocks(std::move(blocks)) {}

    std::size_t parameter_count() const noexcept;
};

/// Minimise
///   0.5 * sum_b rho(||r_b||^2; robust_threshold)
/// subject to the supplied analytic block Jacobians.
Result optimize(const Problem& problem, std::span<const double> initial_parameters,
                const Options& options = {});

Result optimize(const Problem& problem, const std::vector<double>& initial_parameters,
                const Options& options = {});

/// Convenience overload that overrides Options::robust_threshold.
Result optimize(const Problem& problem, std::span<const double> initial_parameters,
                double robust_threshold, const Options& options = {});

Result optimize(const Problem& problem, const std::vector<double>& initial_parameters,
                double robust_threshold, const Options& options = {});

inline Result solve(const Problem& problem, std::span<const double> initial_parameters,
                    const Options& options = {}) {
    return optimize(problem, initial_parameters, options);
}

inline Result solve(const Problem& problem,
                    const std::vector<double>& initial_parameters,
                    const Options& options = {}) {
    return optimize(problem, initial_parameters, options);
}

inline Result minimize(const Problem& problem,
                       std::span<const double> initial_parameters,
                       const Options& options = {}) {
    return optimize(problem, initial_parameters, options);
}

}  // namespace sparse_ba

namespace sba = sparse_ba;
namespace robust_ba = sparse_ba;
namespace ba = sparse_ba;
namespace optimization = sparse_ba;
namespace numerical_optimizer = sparse_ba;

