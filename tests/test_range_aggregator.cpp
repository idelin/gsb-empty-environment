// Correctness / precision / edge-case tests for ragg::RangeAggregateIndex.
// Self-contained: no external test framework.
#include "range_aggregator.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace ragg;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("FAIL: %s (line %d)\n", what.c_str(), __LINE__);
    }
}

struct OracleRec {
    std::array<double, 4> c{};
    double w = 0.0;
    bool alive = false;
};

// Brute-force oracle over a dense id-indexed record table. Sum uses an
// independent double-double sequential accumulator (different association
// from the tree reduction) plus exact exponent bins as a third opinion.
struct Oracle {
    std::vector<OracleRec> rec;

    std::uint64_t add(std::uint64_t id, const std::array<double, 4>& c, double w) {
        if (id >= rec.size()) rec.resize(static_cast<std::size_t>(id) + 1);
        rec[id] = OracleRec{c, w, true};
        return id;
    }
    void erase(std::uint64_t id) {
        if (id < rec.size()) rec[id].alive = false;
    }
    void setWeight(std::uint64_t id, double w) {
        if (id < rec.size()) rec[id].w = w;
    }

    Aggregate query(const double* lo, const double* hi, int dim) const {
        Aggregate a;
        detail::DD acc{0.0, 0.0};
        detail::ExactSumAccumulator exact;
        double mn = std::numeric_limits<double>::infinity();
        double mx = -std::numeric_limits<double>::infinity();
        for (std::size_t id = 0; id < rec.size(); ++id) {
            const OracleRec& r = rec[id];
            if (!r.alive) continue;
            bool inside = true;
            for (int d = 0; d < dim; ++d) {
                if (r.c[d] < lo[d] || r.c[d] > hi[d]) { inside = false; break; }
            }
            if (!inside) continue;
            ++a.count;
            acc = detail::ddAddDouble(acc, r.w);
            exact.add(r.w);
            mn = std::min(mn, r.w);
            mx = std::max(mx, r.w);
        }
        a.sum = detail::ddToDouble(acc);
        a.min_weight = a.count ? mn : std::numeric_limits<double>::infinity();
        a.max_weight = a.count ? mx : -std::numeric_limits<double>::infinity();
        oracle_exact_sum = exact.toDouble();
        return a;
    }
    mutable double oracle_exact_sum = 0.0;
};

bool sumsClose(double got, double expected_dd, double exact_bin) {
    // The mandated criterion: relative <= 1e-11, absolute <= 1e-11 near zero.
    const double scale = std::max(1.0, std::fabs(expected_dd));
    if (std::fabs(got - expected_dd) > 1e-12 * scale) return false;
    if (std::fabs(got - exact_bin) > 1e-9 * std::max(1.0, std::fabs(exact_bin))) {
        // Exact-bin assembly is only double precision on this platform; allow
        // a looser cross-check there.
        if (std::fabs(got - exact_bin) > 1e-8) return false;
    }
    const double ref = expected_dd;
    double rel = std::fabs(got - ref) / std::max(std::fabs(ref), 1e-300);
    double abs_err = std::fabs(got - ref);
    if (std::fabs(ref) < 1.0 && abs_err > 1e-11) return false;
    if (std::fabs(ref) >= 1.0 && rel > 1e-11) return false;
    return true;
}

void test_basic_and_edges() {
    RangeAggregateIndex<4> idx(32);
    const std::uint64_t ids[5] = {10, 20, 30, 40, 50};
    const double coords[20] = {
        0, 0, 0, 0,
        1, 0, 0, 0,
        0, 1, 0, 0,
        1, 1, 1, 1,
        5, 5, 5, 5,
    };
    const double weights[5] = {1.0, -2.0, 3.0, -4.0, 100.0};
    check(idx.bulkLoad(ids, coords, weights, 5) == Status::Ok, "bulkLoad ok");
    check(idx.size() == 5, "size 5");
    check(idx.bulkLoad(ids, coords, weights, 5) == Status::DuplicateId,
          "bulkLoad duplicate ids rejected");

    double lo[4] = {-0.5, -0.5, -0.5, -0.5};
    double hi[4] = {0.5, 0.5, 0.5, 0.5};
    Aggregate a = idx.query(lo, hi);
    check(a.count == 1, "origin box count 1");
    check(a.sum == 1.0 && a.min_weight == 1.0 && a.max_weight == 1.0,
          "origin box agg");

    double lo2[4] = {0, 0, 0, 0};
    double hi2[4] = {1, 1, 0, 0};
    a = idx.query(lo2, hi2);
    check(a.count == 3, "three points in xy square z=w=0");
    check(std::fabs(a.sum - (1.0 - 2.0 + 3.0)) < 1e-12, "xy sum");
    check(a.min_weight == -2.0 && a.max_weight == 3.0, "xy min/max");

    // Closed interval includes boundaries.
    double lo3[4] = {1, 1, 1, 1};
    double hi3[4] = {1, 1, 1, 1};
    a = idx.query(lo3, hi3);
    check(a.count == 1 && a.max_weight == -4.0, "point box closed");

    // Empty region.
    double lo4[4] = {100, 100, 100, 100};
    double hi4[4] = {200, 200, 200, 200};
    a = idx.query(lo4, hi4);
    check(a.empty() && a.sum == 0.0, "empty box");

    // Inverted bounds => empty, no throw.
    double inv_lo[4] = {2, 0, 0, 0};
    double inv_hi[4] = {1, 0, 0, 0};
    a = idx.query(inv_lo, inv_hi);
    check(a.empty(), "inverted box empty");

    // Non-finite bounds throw.
    double nan_hi[4] = {0, 0, 0, std::numeric_limits<double>::quiet_NaN()};
    bool threw = false;
    try { idx.query(lo, nan_hi); } catch (const RaggError& e) {
        threw = (e.status() == Status::NonFiniteBounds);
    }
    check(threw, "NaN bounds throw NonFiniteBounds");

    // Delete / update lifecycle and error codes.
    check(idx.erase(999) == Status::UnknownId, "delete unknown");
    check(idx.erase(20) == Status::Ok, "delete 20");
    check(idx.erase(20) == Status::UnknownId, "double delete");
    check(idx.addWeight(20, 1.0) == Status::UnknownId, "update deleted");
    check(idx.addWeight(10, -1.0) == Status::Ok, "delta update");
    a = idx.query(lo3, hi3); // id30 at (0,1,0,0) not in this box; use origin
    a = idx.query(lo, hi);
    check(a.count == 1 && std::fabs(a.sum - 0.0) < 1e-12, "weight delta applied");
    check(idx.setWeight(30, 7.0) == Status::Ok, "set weight");
    a = idx.query(lo2, hi2);
    check(a.count == 2 && a.max_weight == 7.0, "set weight reflected");
    check(idx.insert(777, lo, std::numeric_limits<double>::infinity()) ==
              Status::NonFiniteWeight,
          "inf weight rejected");
    double bad_coord[4] = {0, 0, 0, std::numeric_limits<double>::infinity()};
    check(idx.insert(777, bad_coord, 1.0) == Status::NonFiniteCoordinate,
          "inf coord rejected");
    check(idx.insert(10, lo, 1.0) == Status::DuplicateId, "duplicate id insert");
    check(idx.insert(777, lo, 42.0) == Status::Ok, "new id insert");
    check(idx.size() == 5, "live count after delete+insert");
}

void test_coincident_points() {
    constexpr int N = 60000;
    RangeAggregateIndex<4> idx(static_cast<std::size_t>(N + 1000));
    std::mt19937_64 rng(12345);
    std::vector<std::uint64_t> ids(N);
    std::vector<double> coords(static_cast<std::size_t>(N) * 4);
    std::vector<double> weights(N);
    for (int i = 0; i < N; ++i) {
        ids[i] = 1000000ULL + i;
        // Every point shares ONE exact coordinate tuple.
        coords[4 * i + 0] = 3.5;
        coords[4 * i + 1] = -2.25;
        coords[4 * i + 2] = 7.0;
        coords[4 * i + 3] = 0.125;
        double sign = (rng() & 1) ? 1.0 : -1.0;
        double mag = std::pow(10.0, -6.0 + 12.0 * (rng() / (double)UINT64_MAX));
        weights[i] = sign * mag;
    }
    check(idx.bulkLoad(ids.data(), coords.data(), weights.data(), N) == Status::Ok,
          "coincident bulk load");

    double lo[4] = {3.5, -2.25, 7.0, 0.125};
    double hi[4] = {3.5, -2.25, 7.0, 0.125};
    Aggregate a = idx.query(lo, hi);
    check(a.count == static_cast<std::uint64_t>(N), "all coincident counted");

    Oracle orc;
    for (int i = 0; i < N; ++i) {
        std::array<double, 4> c{3.5, -2.25, 7.0, 0.125};
        orc.add(ids[i], c, weights[i]);
    }
    Aggregate expected = orc.query(lo, hi, 4);
    check(a.min_weight == expected.min_weight && a.max_weight == expected.max_weight,
          "coincident min/max exact");
    check(sumsClose(a.sum, expected.sum, orc.oracle_exact_sum),
          "coincident wide-range sum precision");

    // Delete half the points in a shuffled order, checking after every batch.
    std::vector<int> order(N);
    for (int i = 0; i < N; ++i) order[i] = i;
    std::shuffle(order.begin(), order.end(), rng);
    int deleted = 0;
    for (int k = 0; k < N / 2; ++k) {
        int i = order[k];
        check(idx.erase(ids[i]) == Status::Ok, "coincident delete");
        orc.erase(ids[i]);
        ++deleted;
        if ((k + 1) % 5000 == 0) {
            a = idx.query(lo, hi);
            expected = orc.query(lo, hi, 4);
            check(a.count == expected.count, "coincident count after batch delete");
            check(a.min_weight == expected.min_weight && a.max_weight == expected.max_weight,
                  "coincident extrema after batch delete (no stale values)");
            check(sumsClose(a.sum, expected.sum, orc.oracle_exact_sum),
                  "coincident sum after deletes");
        }
    }
    a = idx.query(lo, hi);
    expected = orc.query(lo, hi, 4);
    check(a.count == static_cast<std::uint64_t>(N - deleted), "final coincident count");
    check(a.min_weight == expected.min_weight && a.max_weight == expected.max_weight,
          "final coincident extrema");

    // Insert a fresh coincident cluster one-by-one (dynamic duplicate path,
    // exercises scapegoat rebuilding on identical coordinates).
    constexpr int M = 20000;
    for (int i = 0; i < M; ++i) {
        std::array<double, 4> c{3.5, -2.25, 7.0, 0.125};
        double w = (i % 2 == 0 ? 1e12 : -1e12) + (i % 7) * 1e-9;
        check(idx.insert(5000000ULL + i, c.data(), w) == Status::Ok,
              "dynamic coincident insert");
        orc.add(5000000ULL + i, c, w);
    }
    check(idx.treeHeight() < 80, "duplicate-cluster tree stays balanced");
    a = idx.query(lo, hi);
    expected = orc.query(lo, hi, 4);
    check(a.count == expected.count, "after dynamic dup inserts count");
    check(a.min_weight == expected.min_weight && a.max_weight == expected.max_weight,
          "after dynamic dup inserts extrema");
    check(sumsClose(a.sum, expected.sum, orc.oracle_exact_sum),
          "after dynamic dup inserts sum");
}

void test_precision_history() {
    // Simulate hundreds of thousands of +/- large add/delete/modify operations
    // with 12-order weight span and severe cancellation, then compare the
    // full-range aggregate against the independent exact/DD oracle.
    constexpr int N = 120000;
    constexpr int OPS = 300000;
    RangeAggregateIndex<4> idx(static_cast<std::size_t>(N + OPS / 2));
    std::mt19937_64 rng(999);
    Oracle orc;
    std::vector<std::uint64_t> live_ids;
    live_ids.reserve(N + OPS);
    for (int i = 0; i < N; ++i) {
        std::array<double, 4> c{
            (double)(rng() % 1000) / 10.0,
            (double)(rng() % 1000) / 10.0,
            (double)(rng() % 1000) / 10.0,
            (double)(rng() % 1000) / 10.0};
        double mag = std::pow(10.0, -12.0 + 24.0 * (rng() / (double)UINT64_MAX));
        double w = (rng() & 1) ? mag : -mag;
        std::uint64_t id = i + 1;
        check(idx.insert(id, c.data(), w) == Status::Ok, "precision init insert");
        orc.add(id, c, w);
        live_ids.push_back(id);
    }

    std::uint64_t next_id = N + 1;
    std::uint64_t sink_count = 0;
    for (int op = 0; op < OPS; ++op) {
        const int kind = op % 4;
        if (kind == 0 && !live_ids.empty()) {
            const std::size_t k = rng() % live_ids.size();
            const std::uint64_t id = live_ids[k];
            check(idx.erase(id) == Status::Ok, "precision delete");
            orc.erase(id);
            live_ids[k] = live_ids.back();
            live_ids.pop_back();
        } else if (kind == 1) {
            std::array<double, 4> c{
                (double)(rng() % 1000) / 10.0,
                (double)(rng() % 1000) / 10.0,
                (double)(rng() % 1000) / 10.0,
                (double)(rng() % 1000) / 10.0};
            double mag = std::pow(10.0, -12.0 + 24.0 * (rng() / (double)UINT64_MAX));
            double w = (rng() & 1) ? mag : -mag;
            const std::uint64_t id = next_id++;
            check(idx.insert(id, c.data(), w) == Status::Ok, "precision insert");
            orc.add(id, c, w);
            live_ids.push_back(id);
        } else if (kind == 2 && !live_ids.empty()) {
            const std::uint64_t id = live_ids[rng() % live_ids.size()];
            double delta;
            if ((op & 7) == 0) {
                // Drive the weight toward cancellation with its negation.
                delta = -orc.rec[id].w + (rng() % 1000) * 1e-12;
            } else {
                double mag = std::pow(10.0, -12.0 + 24.0 * (rng() / (double)UINT64_MAX));
                delta = (rng() & 1) ? mag : -mag;
            }
            check(idx.addWeight(id, delta) == Status::Ok, "precision delta");
            orc.setWeight(id, orc.rec[id].w + delta);
        } else {
            double lo[4] = {-1e9, -1e9, -1e9, -1e9};
            double hi[4] = {1e9, 1e9, 1e9, 1e9};
            Aggregate got = idx.query(lo, hi);
            sink_count += got.count;
            // Full brute-force comparison is expensive; sample it periodically.
            if (op % 4000 == 3) {
                Aggregate exp = orc.query(lo, hi, 4);
                check(got.count == exp.count, "precision full count");
                check(got.min_weight == exp.min_weight && got.max_weight == exp.max_weight,
                      "precision full extrema");
                check(sumsClose(got.sum, exp.sum, orc.oracle_exact_sum),
                      "precision full sum tolerance 1e-11 after history");
            }
        }
    }
    std::printf("precision sink_count=%llu\n", (unsigned long long)sink_count);
    double lo[4] = {-1e9, -1e9, -1e9, -1e9};
    double hi[4] = {1e9, 1e9, 1e9, 1e9};
    Aggregate got = idx.query(lo, hi);
    Aggregate exp = orc.query(lo, hi, 4);
    std::printf("precision final: count=%llu sum=%.17g oracleDD=%.17g exactBin=%.17g "
                "height=%d\n",
                (unsigned long long)got.count, got.sum, exp.sum,
                orc.oracle_exact_sum, idx.treeHeight());
    check(got.count == exp.count, "precision final count");
    check(sumsClose(got.sum, exp.sum, orc.oracle_exact_sum),
          "precision final sum");
    check(idx.treeHeight() < 96, "precision tree balanced");
}

void test_fuzz_differential(int dim, std::uint64_t seed, int steps) {
    std::mt19937_64 rng(seed);
    const int D = dim;
    // Runtime facade coverage for dimensions 3 and 4.
    RangeAggregator idx(D, 40000);
    Oracle orc;
    std::vector<std::uint64_t> live;
    std::uint64_t next_id = 1;
    auto randCoord = [&](int d) -> double {
        // Mix tight clusters, exact duplicates and spread values.
        const int mode = rng() % 10;
        if (mode < 3) {
            static const double centers[5] = {-10.0, -1.0, 0.0, 2.0, 15.0};
            double center = centers[rng() % 5];
            return center + (rng() / (double)UINT64_MAX - 0.5) * 0.02;
        }
        if (mode < 5) {
            static const double hot[4] = {0.0, 1.0, -1.0, 7.5};
            return hot[d % 4];
        }
        return (rng() / (double)UINT64_MAX - 0.5) * 200.0;
    };

    for (int step = 0; step < steps; ++step) {
        const int op = rng() % 10;
        if (op < 3 || live.empty()) {
            std::array<double, 4> c{};
            for (int d = 0; d < D; ++d) c[d] = randCoord(d);
            double w = (rng() & 1 ? 1.0 : -1.0) *
                       std::pow(10.0, -8.0 + 16.0 * (rng() / (double)UINT64_MAX));
            const std::uint64_t id = next_id++;
            std::vector<double> cv(c.begin(), c.begin() + D);
            check(idx.insert(id, cv, w) == Status::Ok, "fuzz insert");
            orc.add(id, c, w);
            live.push_back(id);
        } else if (op < 5 && !live.empty()) {
            const std::size_t k = rng() % live.size();
            const std::uint64_t id = live[k];
            check(idx.erase(id) == Status::Ok, "fuzz erase");
            orc.erase(id);
            live[k] = live.back();
            live.pop_back();
        } else if (op < 7 && !live.empty()) {
            const std::uint64_t id = live[rng() % live.size()];
            double delta = (rng() & 1 ? 1.0 : -1.0) *
                           std::pow(10.0, -8.0 + 16.0 * (rng() / (double)UINT64_MAX));
            check(idx.addWeight(id, delta) == Status::Ok, "fuzz delta");
            orc.setWeight(id, orc.rec[id].w + delta);
        } else {
            double lo[4], hi[4];
            const int box_mode = rng() % 4;
            for (int d = 0; d < D; ++d) {
                if (box_mode == 0) { // tiny box around a hot coordinate
                    double center = (rng() % 2 ? 0.0 : 1.0);
                    lo[d] = center - 0.01;
                    hi[d] = center + 0.01;
                } else if (box_mode == 1) { // random rectangle
                    double a = (rng() / (double)UINT64_MAX - 0.5) * 60.0;
                    double b = a + (rng() / (double)UINT64_MAX) * 40.0;
                    lo[d] = std::min(a, b);
                    hi[d] = std::max(a, b);
                } else if (box_mode == 2) { // whole domain
                    lo[d] = -1e12;
                    hi[d] = 1e12;
                } else { // exact point box
                    double v = (rng() % 4 == 0) ? 0.0 : (rng() / (double)UINT64_MAX * 20.0 - 10.0);
                    lo[d] = hi[d] = v;
                }
            }
            Aggregate got = idx.query(lo, hi);
            Aggregate exp = orc.query(lo, hi, D);
            if (got.count != exp.count || got.min_weight != exp.min_weight ||
                got.max_weight != exp.max_weight ||
                !sumsClose(got.sum, exp.sum, orc.oracle_exact_sum)) {
                std::printf("FUZZ MISMATCH dim=%d seed=%llu step=%d got(c=%llu,sum=%.17g,mn=%g,mx=%g) "
                            "exp(c=%llu,sum=%.17g,mn=%g,mx=%g)\n",
                            D, (unsigned long long)seed, step,
                            (unsigned long long)got.count, got.sum, got.min_weight, got.max_weight,
                            (unsigned long long)exp.count, exp.sum, exp.min_weight, exp.max_weight);
                check(false, "fuzz query match");
                return;
            }
        }
    }
    check(idx.size() == live.size(), "fuzz final size");
    check(idx.treeHeight() < 120, "fuzz height bounded");
}

void test_flat_hash() {
    detail::FlatIdMap map(1000);
    std::unordered_map<std::uint64_t, std::uint32_t> ref;
    std::mt19937_64 rng(7);
    for (int i = 0; i < 200000; ++i) {
        const int op = rng() % 3;
        std::uint64_t key = rng() % 50000; // heavy collisions
        if (op == 0) {
            const std::uint32_t val = static_cast<std::uint32_t>(i);
            const bool ins = map.insert(key, val);
            if (ref.find(key) == ref.end()) {
                check(ins, "hash insert new");
                ref[key] = val;
            } else {
                check(!ins, "hash insert duplicate");
            }
        } else if (op == 1) {
            const bool erased = map.erase(key);
            const bool ref_erased = ref.erase(key) > 0;
            check(erased == ref_erased, "hash erase parity");
        } else {
            bool found = false;
            std::uint32_t v = map.get(key, found);
            auto it = ref.find(key);
            check(found == (it != ref.end()), "hash lookup presence");
            if (found) check(v == it->second, "hash lookup value");
        }
        if (i % 5000 == 0) check(map.size() == ref.size(), "hash size parity");
    }
    check(map.size() == ref.size(), "hash final size");
    // Extreme id values.
    check(map.insert(UINT64_MAX, 123) == true, "hash insert UINT64_MAX");
    bool found = false;
    check(map.get(UINT64_MAX, found) == 123 && found, "hash get UINT64_MAX");
    check(map.erase(UINT64_MAX), "hash erase UINT64_MAX");
}

void test_runtime_dimensions() {
    for (int dim = 1; dim <= 4; ++dim) {
        RangeAggregator idx(dim, 64);
        std::vector<double> coords(dim, 0.0);
        std::vector<double> lo(dim, -1.0), hi(dim, 1.0);
        for (int i = 0; i < 100; ++i) {
            for (int d = 0; d < dim; ++d) coords[d] = (i % 7) * 0.1 - 0.3;
            check(idx.insert(1000 + i, coords, (i % 2 ? 1.0 : -1.0)) == Status::Ok,
                  "runtime dim insert");
        }
        Aggregate a = idx.query(lo, hi);
        check(a.count == 100, "runtime dim query count");
        check(idx.erase(1000) == Status::Ok, "runtime dim erase");
        a = idx.query(lo, hi);
        check(a.count == 99, "runtime dim after erase");
        bool threw = false;
        try { RangeAggregator bad(0); } catch (const RaggError&) { threw = true; }
        check(threw, "dim 0 rejected");
        threw = false;
        try { RangeAggregator bad(9); } catch (const RaggError&) { threw = true; }
        check(threw, "dim 9 rejected");
    }
}

} // namespace

int main() {
    test_basic_and_edges();
    test_coincident_points();
    test_precision_history();
    test_fuzz_differential(3, 0x1234, 6000);
    test_fuzz_differential(4, 0x5678, 8000);
    test_fuzz_differential(4, 0xABCD, 4000);
    test_flat_hash();
    test_runtime_dimensions();
    std::printf("\n=== ragg tests: %d checks, %d failures ===\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
