#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <utility>
#include <vector>

namespace {

using Real = double;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct Data {
    std::vector<double> x;
    std::vector<double> w;
    std::vector<Real> pw;
    std::vector<Real> pxw;
};

Data make_data(u32 n, u64 seed) {
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::lognormal_distribution<double> weight(0.0, 0.8);
    std::vector<std::pair<double, double>> samples(n);
    for (u32 i = 0; i < n; ++i) {
        samples[i] = {static_cast<double>(i) + (unit(rng) - 0.5), weight(rng)};
    }
    std::sort(samples.begin(), samples.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    Data data;
    data.x.resize(n);
    data.w.resize(n);
    data.pw.assign(n + 1, 0.0);
    data.pxw.assign(n + 1, 0.0);
    for (u32 i = 0; i < n; ++i) {
        data.x[i] = samples[i].first;
        data.w[i] = samples[i].second;
        data.pw[i + 1] = data.pw[i] + data.w[i];
        data.pxw[i + 1] = data.pxw[i] + data.w[i] * data.x[i];
    }
    return data;
}

Real segment_cost(const Data& data, u32 l, u32 r) {
    const Real target = data.pw[l] + 0.5 * (data.pw[r] - data.pw[l]);
    u32 lo = l + 1;
    u32 hi = r;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (data.pw[mid] >= target) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    const u32 q = lo;
    const u32 m = q - 1;
    const Real xm = data.x[m];
    const Real left_w = data.pw[q] - data.pw[l];
    const Real left_xw = data.pxw[q] - data.pxw[l];
    const Real right_w = data.pw[r] - data.pw[q];
    const Real right_xw = data.pxw[r] - data.pxw[q];
    Real cost = xm * left_w - left_xw + right_xw - xm * right_w;
    return cost < 0.0 ? 0.0 : cost;
}

}  // namespace

int main(int argc, char** argv) {
    const u32 n = argc > 1 ? static_cast<u32>(std::stoul(argv[1])) : 1000;
    const u32 k = argc > 2 ? static_cast<u32>(std::stoul(argv[2])) : 128;
    const u64 seed = argc > 3 ? std::stoull(argv[3]) : 1;
    Data data = make_data(n, seed);

    const Real inf = std::numeric_limits<Real>::infinity();
    std::vector<Real> previous(n + 1, 0.0);
    std::vector<Real> current(n + 1, inf);
    for (u32 end = 1; end <= n; ++end) {
        previous[end] = segment_cost(data, 0, end);
    }

    const auto start = std::chrono::steady_clock::now();
    for (u32 segments = 2; segments <= k; ++segments) {
        std::fill(current.begin(), current.end(), inf);
        for (u32 end = segments; end <= n; ++end) {
            Real best = inf;
            for (u32 begin = segments - 1; begin < end; ++begin) {
                const Real candidate = previous[begin] + segment_cost(data, begin, end);
                if (candidate < best) {
                    best = candidate;
                }
            }
            current[end] = best;
        }
        previous.swap(current);
    }
    const auto finish = std::chrono::steady_clock::now();
    const double milliseconds =
        std::chrono::duration<double, std::milli>(finish - start).count();
    std::printf("NAIVE n=%u k=%u ms=%.3f total=%.17g\n", n, k, milliseconds,
                previous[n]);
    return 0;
}
