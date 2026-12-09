#include "gsb/dae/stiff_dae.hpp"

#include <cmath>
#include <cstdio>

namespace {

struct Ode {
    static bool residual(void*, double, const double* y, const double* yp,
                         double* f, std::size_t n) {
        f[0] = yp[0] + y[0];
        (void)n;
        return true;
    }
    static bool jacobian(void*, double, const double*, const double*,
                         double* dy, double* dyp, std::size_t) {
        dy[0] = 1;
        dyp[0] = 1;
        return true;
    }
};

}  // namespace

int main() {
    gsb::dae::JacobianPattern pattern;
    pattern.dimension = 1;
    pattern.row_offsets = {0, 1};
    pattern.column_indices = {0};

    gsb::dae::Problem problem;
    problem.dimension = 1;
    problem.jacobian_pattern = pattern;
    problem.callbacks.residual = &Ode::residual;
    problem.callbacks.jacobian = &Ode::jacobian;

    gsb::dae::SolverOptions options;
    options.relative_tolerance = 1e-10;
    options.absolute_tolerance = 1e-10;
    options.initial_step = 1e-6;

    gsb::dae::Integrator integrator;
    const auto status = integrator.configure(problem, options);
    std::printf("configure: %s\n", gsb::dae::status_name(status));
    double y = 1;
    double yp = -1;
    gsb::dae::IntegrationResult result =
        integrator.integrate(0, &y, &yp, 1, &y, &yp);
    std::printf("integrate: %s t=%.17g y=%.17g events=%zu steps=%zu rej=%zu err=%.3g res=%.3g\n",
                gsb::dae::status_name(result.status), result.t, y,
                result.events, result.accepted_steps, result.rejected_steps,
                std::abs(y - std::exp(-1.0)), result.max_absolute_residual);
    return result.succeeded() ? 0 : 1;
}
