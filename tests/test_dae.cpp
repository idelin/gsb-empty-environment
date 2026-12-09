#include "gsb/dae/stiff_dae.hpp"

#include <cmath>
#include <cstdio>

namespace {

struct Dae {
    static bool residual(void*, double, const double* y, const double* yp,
                         double* f, std::size_t) {
        constexpr double lambda = 1.0;
        f[0] = yp[0] + lambda * (y[0] - y[1]);
        f[1] = y[1] - std::tanh(y[0]);
        return true;
    }
    static bool jacobian(void*, double, const double* y, const double*,
                         double* dy, double* dyp, std::size_t n) {
        constexpr double lambda = 1.0;
        const double sech2 = 1.0 - std::tanh(y[0]) * std::tanh(y[0]);
        dy[0] = lambda;
        dy[1] = -lambda;
        dyp[0] = 1;
        dyp[1] = 0;
        dy[2] = -sech2;
        dy[3] = 1;
        dyp[2] = 0;
        dyp[3] = 0;
        (void)n;
        return true;
    }
};

}  // namespace

int main() {
    gsb::dae::JacobianPattern pattern;
    pattern.dimension = 2;
    pattern.row_offsets = {0, 2, 4};
    pattern.column_indices = {0, 1, 0, 1};

    gsb::dae::Problem problem;
    problem.dimension = 2;
    problem.jacobian_pattern = pattern;
    problem.callbacks.residual = &Dae::residual;
    problem.callbacks.jacobian = &Dae::jacobian;
    const std::uint8_t mask[2] = {0, 1};
    problem.algebraic_mask = mask;

    gsb::dae::SolverOptions options;
    options.relative_tolerance = 1e-10;
    options.absolute_tolerance = 1e-10;

    gsb::dae::Integrator integrator;
    auto status = integrator.configure(problem, options);
    double y[2] = {1.0, 0.0};
    double yp[2] = {0.0, 0.0};
    double consistent_y[2] = {};
    double consistent_yp[2] = {};
    status = integrator.make_consistent(0, y, yp, consistent_y, consistent_yp);
    std::printf("consistent: %s y=[%.17g %.17g] yp=[%.17g %.17g] residual=%.3g\n",
                gsb::dae::status_name(status), consistent_y[0], consistent_y[1],
                consistent_yp[0], consistent_yp[1],
                std::abs(consistent_y[1] - std::tanh(consistent_y[0])));

    y[0] = 1.0;
    y[1] = 0.0;
    yp[0] = 0.0;
    yp[1] = 0.0;
    auto result = integrator.integrate(0, y, yp, 1, y, yp);
    const double constraint = std::abs(y[1] - std::tanh(y[0]));
    std::printf("integrate: %s t=%.17g y=[%.17g %.17g] constraint=%.3g "
                "steps=%zu rejected=%zu maxres=%.3g\n",
                gsb::dae::status_name(result.status), result.t, y[0], y[1],
                constraint, result.accepted_steps, result.rejected_steps,
                result.max_absolute_residual);
    const bool ok = consistent_y[0] == y[0] ||
                    (std::abs(consistent_y[0] - 1.0) < 1e-15 &&
                     std::abs(consistent_y[1] - std::tanh(1.0)) < 1e-12);
    return result.succeeded() && constraint <= 1e-12 && ok ? 0 : 1;
}
