#include "msum/exact_minkowski.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

msum::Polygon convex_ngon(int n, double radius) {
    msum::Polygon p;
    for (int i = 0; i < n; ++i) {
        const double a =
            6.2831853071795864769 * static_cast<double>(i) / n;
        p.outer_x.push_back(radius * std::cos(a));
        p.outer_y.push_back(radius * std::sin(a));
    }
    return p;
}

msum::Polygon l_shape(double ox, double oy) {
    msum::Polygon p;
    p.outer_x = {ox, ox + 2, ox + 2, ox + 1, ox + 1, ox};
    p.outer_y = {oy, oy, oy + 2, oy + 2, oy + 3, oy + 3};
    return p;
}

void run(const char* name, const msum::Polygon& a, const msum::Polygon& b,
         int repeats) {
    msum::Solver solver;
    msum::Result result;
    auto status = solver.compute(a, b, result);
    if (status != msum::Status::ok) {
        std::fprintf(stderr, "%s: compute failed: %s\n", name,
                     msum::status_message(status));
        return;
    }
    const auto expansions_before = solver.stats().workspace_expansions;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < repeats; ++i) {
        status = solver.compute(a, b, result);
        if (status != msum::Status::ok) return;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count() / repeats;
    std::printf("%-20s vertices=%zu/%zu conv=%zu loops=%zu area=%.12g "
                "per-call=%.3f ms steady-expansions=%llu\n",
                name, a.outer_x.size(), b.outer_x.size(),
                result.convolution_segments, result.loops.size(), result.area,
                ms,
                static_cast<unsigned long long>(
                    solver.stats().workspace_expansions - expansions_before));
}

} // namespace

int main(int argc, char** argv) {
    const int repeats = argc > 1 ? std::atoi(argv[1]) : 20;
    run("convex-20000", convex_ngon(20000, 100.0),
        convex_ngon(20000, 30.0), repeats);
    run("nonconvex-L", l_shape(0, 0), l_shape(0, 0), repeats);
    return 0;
}
