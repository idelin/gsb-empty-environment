#include "gsb/dae/stiff_dae.hpp"

#include <cmath>
#include <cstdio>

namespace {

struct OdeEvent {
    static bool residual(void*, double, const double* y, const double* yp,
                         double* f, std::size_t) {
        f[0] = yp[0] + y[0];
        return true;
    }
    static bool jacobian(void*, double, const double*, const double*,
                         double* dy, double* dyp, std::size_t) {
        dy[0] = 1;
        dyp[0] = 1;
        return true;
    }
    static bool events(void*, double, const double* y, double* g, std::size_t) {
        g[0] = y[0] - 0.5;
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
    problem.callbacks.residual = &OdeEvent::residual;
    problem.callbacks.jacobian = &OdeEvent::jacobian;
    problem.callbacks.events = &OdeEvent::events;
    problem.event_count = 1;
    const gsb::dae::EventSpec event_spec{gsb::dae::EventDirection::falling, false};
    problem.event_specs = &event_spec;

    gsb::dae::SolverOptions options;
    options.relative_tolerance = 1e-10;
    options.absolute_tolerance = 1e-10;

    gsb::dae::Integrator integrator;
    auto status = integrator.configure(problem, options);
    if (!gsb::dae::is_success(status) && status != gsb::dae::SolveStatus::ok) {
        std::printf("configure: %s\n", gsb::dae::status_name(status));
        return 1;
    }
    double y = 1;
    double yp = -1;
    auto result = integrator.integrate(0, &y, &yp, 1, &y, &yp);
    const double exact = std::log(2.0);
    std::printf("status=%s events=%zu steps=%zu attempted=%zu rejected=%zu t_event=%.17g error=%.3g "
                "final=%.17g finalerr=%.3g\n",
                gsb::dae::status_name(result.status), result.events,
                result.accepted_steps, result.attempted_steps,
                result.rejected_steps,
                result.events ? result.event_records[0].time : -1,
                result.events ? std::abs(result.event_records[0].time - exact) : -1,
                y, std::abs(y - std::exp(-1.0)));
    std::printf("diag: %s t=%.17g it=%zu eq=%zu res=%.3g\n",
                result.diagnostics.message, result.diagnostics.time,
                result.diagnostics.iteration, result.diagnostics.equation,
                result.diagnostics.normalized_residual);
    for (size_t i = 0; i < result.events; ++i) {
        std::printf("  event[%zu] t=%.17g idx=%zu before=%.3g after=%.3g\n",
                    i, result.event_records[i].time,
                    result.event_records[i].indicator_index,
                    result.event_records[i].indicator_before,
                    result.event_records[i].indicator_after);
    }
    return result.succeeded() && result.events == 1 ? 0 : 1;
}
