// Minimal embedding example for the ragg dynamic orthogonal range
// aggregation module. Build with the project CMake target `ra_example`, or:
//   clang++ -std=c++17 -O2 -I. examples/example_host.cpp -o ra_example
#include "range_aggregator.hpp"

#include <array>
#include <cstdio>
#include <vector>

using namespace ragg;

int main() {
    // Runtime dimension validation (3D or 4D for this host).
    RangeAggregator index(4, 1'000'000);

    const std::size_t n0 = 100000;
    std::vector<std::uint64_t> ids(n0);
    std::vector<double> coord(n0 * 4);
    std::vector<double> weight(n0);
    for (std::size_t i = 0; i < n0; ++i) {
        ids[i] = i;
        // A tight cluster around (10, -5, 0, 2) with many exact duplicates.
        const bool duplicate = (i % 3 == 0);
        coord[i * 4 + 0] = duplicate ? 10.0 : 10.0 + static_cast<double>(i % 7) * 1e-4;
        coord[i * 4 + 1] = -5.0;
        coord[i * 4 + 2] = 0.0;
        coord[i * 4 + 3] = 2.0;
        weight[i] = (i % 2 == 0 ? 1.0e12 : -1.0e12) * (1.0 + (i % 100) * 1e-12);
    }
    checkStatus(index.bulkLoad(n0, ids.data(), coord.data(), weight.data()));

    // Mixed dynamic operations.
    std::array<double, 4> c{10.0, -5.0, 0.0, 2.0};
    checkStatus(index.insert(900000001ULL, c.data(), 42.0));
    checkStatus(index.addWeight(0, 1.5));
    checkStatus(index.erase(1));

    // Closed rectangle around the cluster.
    const double lo[4] = {9.999, -5.001, -0.001, 1.999};
    const double hi[4] = {10.001, -4.999, 0.001, 2.001};
    Aggregate a = index.query(lo, hi);
    std::printf("cluster query: count=%llu sum=%.6g min=%g max=%g\n",
                static_cast<unsigned long long>(a.count), a.sum,
                a.min_weight, a.max_weight);

    // Empty / inverted boxes are safe.
    const double inv_lo[4] = {1.0, 0.0, 0.0, 0.0};
    const double inv_hi[4] = {0.0, 0.0, 0.0, 0.0};
    std::printf("inverted box count=%llu\n",
                static_cast<unsigned long long>(index.query(inv_lo, inv_hi).count));

    // Error handling: unknown delete and illegal dimension.
    std::printf("delete missing -> status %s\n",
                statusName(index.erase(42424242ULL)));
    try {
        RangeAggregator bad(5);
        (void)bad;
    } catch (const RaggError& e) {
        std::printf("illegal dimension -> %s (%s)\n", e.what(),
                    statusName(e.status()));
    }

    std::printf("example ok: live=%llu tree_height=%d\n",
                static_cast<unsigned long long>(index.size()),
                index.treeHeight());
    return 0;
}
