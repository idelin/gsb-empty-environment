// Full-scale benchmark + optional differential verification and naive
// reference for ragg::RangeAggregateIndex<4>.
//
// Default (canonical) workload mirrors the task statement:
//   - 800,000 initial 4D points with highly clustered coordinates, many
//     exact duplicates, and double weights spanning 12 decimal orders with
//     strong +/- cancellation;
//   - 400,000 interleaved mixed operations in a deterministic round-robin of
//     insert / delete / weight-delta / range-query (about 100k each);
//   - query boxes are axis-aligned closed rectangles sampled around the
//     clustered/hot coordinate scale, plus broad and inverted cases.
//
// Modes:
//   ra_bench                       canonical timed run + metrics
//   ra_bench --mix harsh           query-heavy large-box stress profile
//   ra_bench --quick               200k initial / 100k ops
//   ra_bench --verify              replay with a brute-force oracle and
//                                  check sampled queries (DD + exact bins)
//   ra_bench --verify-all          check every query
//   ra_bench --reference           time a naive linear-scan engine and
//                                  report the speedup
//   ra_bench --seed N
#include "range_aggregator.hpp"

#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace ragg;
using Clock = std::chrono::steady_clock;

namespace {

double nowMs() {
    return std::chrono::duration<double, std::milli>(
               Clock::now().time_since_epoch())
        .count();
}

double cpuMs() {
    return static_cast<double>(std::clock()) * 1000.0 / CLOCKS_PER_SEC;
}

std::size_t peakRssMiB() {
    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return static_cast<std::size_t>(usage.ru_maxrss) / (1024ULL * 1024ULL);
#else
    return static_cast<std::size_t>(usage.ru_maxrss) / 1024ULL;
#endif
}

class Rng {
public:
    explicit Rng(std::uint64_t seed) : state_(seed) {}
    std::uint64_t nextU64() {
        std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    double unit() { return (nextU64() >> 11) * (1.0 / 9007199254740992.0); }
    double range(double lo, double hi) { return lo + (hi - lo) * unit(); }
    std::size_t index(std::size_t n) { return static_cast<std::size_t>(nextU64() % n); }
private:
    std::uint64_t state_;
};

enum OpType : int { kInsert = 0, kErase = 1, kAddWeight = 2, kQuery = 3 };

struct Op {
    int type = kQuery;
    std::uint64_t id = 0;
    std::array<double, 4> a{}; // insert coordinate / query lower bound
    std::array<double, 4> b{}; // query upper bound
    double value = 0.0;        // insert weight / weight delta
    std::uint8_t verify = 0;
};

struct Workload {
    std::size_t n0 = 0;
    std::vector<std::uint64_t> init_ids;
    std::vector<double> init_coord; // n0 * 4 row major
    std::vector<double> init_weight;
    std::vector<Op> ops;
    std::size_t n_insert = 0, n_erase = 0, n_add = 0, n_query = 0;
    std::size_t n_verify = 0;
};

enum class Mix { Canonical, Harsh };

struct Generator {
    Rng rng;
    std::array<std::array<double, 4>, 24> centers{};
    std::vector<std::array<double, 4>> hot;
    std::vector<std::array<double, 4>> mega;
    std::vector<double> mega_pending;
    std::vector<double> cur_weight;
    Mix mix;

    Generator(std::uint64_t seed, Mix m) : rng(seed), mix(m) {
        for (auto& c : centers)
            for (int d = 0; d < 4; ++d) c[d] = rng.range(-300.0, 300.0);
        for (int m = 0; m < 10; ++m) {
            std::array<double, 4> t{};
            for (int d = 0; d < 4; ++d) t[d] = rng.range(-80.0, 80.0);
            mega.push_back(t);
            mega_pending.push_back(0.0);
        }
        hot.reserve(1500);
        for (int h = 0; h < 1500; ++h) {
            std::array<double, 4> t{};
            const auto& center = centers[rng.index(centers.size())];
            for (int d = 0; d < 4; ++d) t[d] = center[d] + rng.range(-2.0, 2.0);
            hot.push_back(t);
        }
    }

    std::array<double, 4> coord(int* mega_out) {
        const double mode = rng.unit();
        std::array<double, 4> c{};
        if (mode < 0.12) {
            const int m = static_cast<int>(rng.index(mega.size()));
            *mega_out = m;
            return mega[m];
        }
        *mega_out = -1;
        if (mode < 0.45) return hot[rng.index(hot.size())];
        if (mode < 0.95) {
            const auto& center = centers[rng.index(centers.size())];
            for (int d = 0; d < 4; ++d) {
                const double noise = (rng.unit() + rng.unit() + rng.unit() - 1.5) * 0.12;
                c[d] = center[d] + noise;
            }
            return c;
        }
        for (int d = 0; d < 4; ++d) c[d] = rng.range(-400.0, 400.0);
        return c;
    }

    double weight(int mega_idx) {
        const double magnitude = std::pow(10.0, rng.range(-6.0, 6.0));
        if (mega_idx >= 0) {
            if (mega_pending[mega_idx] == 0.0) {
                mega_pending[mega_idx] = magnitude;
                return magnitude;
            }
            const double paired = -mega_pending[mega_idx];
            mega_pending[mega_idx] = 0.0;
            return paired;
        }
        return (rng.nextU64() & 1ULL) ? magnitude : -magnitude;
    }

    std::array<double, 4> box_lo{};
    std::array<double, 4> box_hi{};

    void makeBox() {
        if (mix == Mix::Harsh) {
            makeHarshBox();
        } else {
            makeCanonicalBox();
        }
        if (rng.unit() < 0.005) std::swap(box_lo[0], box_hi[0]);
    }

    void makeCanonicalBox() {
        const int mode = static_cast<int>(rng.index(100));
        if (mode < 45) {
            // Tight box around an exact hot/mega tuple; 25% are exact points.
            const auto& h = (rng.nextU64() & 1) ? mega[rng.index(mega.size())]
                                                : hot[rng.index(hot.size())];
            const double radius = rng.unit() < 0.30 ? 0.0
                                                  : std::pow(10.0, rng.range(-4.0, -0.3));
            for (int d = 0; d < 4; ++d) {
                box_lo[d] = h[d] - radius;
                box_hi[d] = h[d] + radius;
            }
        } else if (mode < 72) {
            // Small cluster-neighborhood rectangle (clusters are ~0.2 wide).
            const auto& center = centers[rng.index(centers.size())];
            for (int d = 0; d < 4; ++d) {
                const double r = std::pow(10.0, rng.range(-2.0, 0.5));
                box_lo[d] = center[d] - r;
                box_hi[d] = center[d] + r;
            }
        } else if (mode < 92) {
            // Moderate random rectangle.
            for (int d = 0; d < 4; ++d) {
                const double a = rng.range(-300.0, 300.0);
                const double b = a + std::pow(10.0, rng.range(-0.5, 1.2));
                box_lo[d] = a;
                box_hi[d] = b;
            }
        } else {
            // Broad / whole-domain box.
            for (int d = 0; d < 4; ++d) {
                box_lo[d] = -1e9;
                box_hi[d] = 1e9;
            }
        }
    }

    void makeHarshBox() {
        const int mode = static_cast<int>(rng.index(100));
        if (mode < 35) {
            const auto& h = (rng.nextU64() & 1) ? mega[rng.index(mega.size())]
                                                : hot[rng.index(hot.size())];
            const double radius = rng.unit() < 0.25 ? 0.0 : std::pow(10.0, rng.range(-4.0, 0.5));
            for (int d = 0; d < 4; ++d) {
                box_lo[d] = h[d] - radius;
                box_hi[d] = h[d] + radius;
            }
        } else if (mode < 65) {
            const auto& center = centers[rng.index(centers.size())];
            for (int d = 0; d < 4; ++d) {
                const double r = std::pow(10.0, rng.range(-1.3, 1.3));
                box_lo[d] = center[d] - r;
                box_hi[d] = center[d] + r;
            }
        } else if (mode < 90) {
            for (int d = 0; d < 4; ++d) {
                const double a = rng.range(-450.0, 450.0);
                const double b = a + std::pow(10.0, rng.range(-0.3, 2.3));
                box_lo[d] = a;
                box_hi[d] = b;
            }
        } else {
            for (int d = 0; d < 4; ++d) {
                box_lo[d] = -1e9;
                box_hi[d] = 1e9;
            }
        }
    }
};

Workload generateWorkload(std::uint64_t seed, std::size_t n0, std::size_t nop, Mix mix) {
    Workload wl;
    wl.n0 = n0;
    wl.init_ids.resize(n0);
    wl.init_coord.resize(n0 * 4);
    wl.init_weight.resize(n0);
    Generator gen(seed, mix);
    gen.cur_weight.assign(n0, 0.0);

    std::vector<std::uint64_t> live;
    live.reserve(n0 + nop / 2);
    for (std::size_t i = 0; i < n0; ++i) {
        wl.init_ids[i] = static_cast<std::uint64_t>(i);
        int mega = -1;
        const auto c = gen.coord(&mega);
        const double w = gen.weight(mega);
        for (int d = 0; d < 4; ++d) wl.init_coord[i * 4 + d] = c[d];
        wl.init_weight[i] = w;
        gen.cur_weight[i] = w;
        live.push_back(static_cast<std::uint64_t>(i));
    }

    wl.ops.reserve(nop);
    std::size_t insert_count = 0;
    std::size_t query_count = 0;
    std::size_t verify_stride = (nop >= 400000) ? 200 : 50;

    auto build_insert = [&](Op& op) {
        op.type = kInsert;
        op.id = n0 + insert_count++;
        int mega = -1;
        op.a = gen.coord(&mega);
        op.value = gen.weight(mega);
        if (gen.cur_weight.size() <= op.id) gen.cur_weight.resize(op.id + 1, 0.0);
        gen.cur_weight[op.id] = op.value;
        live.push_back(op.id);
        ++wl.n_insert;
    };
    auto build_erase = [&](Op& op) -> bool {
        if (live.empty()) return false;
        op.type = kErase;
        const std::size_t k = gen.rng.index(live.size());
        op.id = live[k];
        live[k] = live.back();
        live.pop_back();
        ++wl.n_erase;
        return true;
    };
    auto build_add = [&](Op& op) -> bool {
        if (live.empty()) return false;
        op.type = kAddWeight;
        op.id = live[gen.rng.index(live.size())];
        const double current = gen.cur_weight[op.id];
        const double pick = gen.rng.unit();
        if (pick < 0.12) {
            op.value = -current;
        } else if (pick < 0.17) {
            op.value = (gen.rng.nextU64() & 1)
                           ? static_cast<double>(gen.rng.nextU64() % 1000) * 1e-12
                           : -static_cast<double>(gen.rng.nextU64() % 1000) * 1e-12;
        } else {
            const double mag = std::pow(10.0, gen.rng.range(-6.0, 6.0));
            op.value = (gen.rng.nextU64() & 1) ? mag : -mag;
        }
        gen.cur_weight[op.id] = current + op.value;
        ++wl.n_add;
        return true;
    };
    auto build_query = [&](Op& op) {
        op.type = kQuery;
        gen.makeBox();
        op.a = gen.box_lo;
        op.b = gen.box_hi;
        if (query_count % verify_stride == 0) {
            op.verify = 1;
            ++wl.n_verify;
        }
        ++query_count;
        ++wl.n_query;
    };

    for (std::size_t i = 0; i < nop; ++i) {
        Op op;
        bool ok = true;
        if (mix == Mix::Canonical) {
            // Deterministic interleaving: insert, erase, add, query.
            switch (i % 4) {
                case 0: build_insert(op); break;
                case 1: ok = build_erase(op); break;
                case 2: ok = build_add(op); break;
                default: build_query(op); break;
            }
        } else {
            const double r = gen.rng.unit();
            if (r < 0.22) build_insert(op);
            else if (r < 0.45) ok = build_erase(op);
            else if (r < 0.70) ok = build_add(op);
            else build_query(op);
        }
        if (ok) wl.ops.push_back(op);
    }
    return wl;
}

struct FastMetrics {
    double build_wall_ms = 0, build_cpu_ms = 0;
    double ops_wall_ms = 0, ops_cpu_ms = 0;
    double total_wall_ms = 0, total_cpu_ms = 0;
    int height = 0;
    std::size_t nodes = 0;
    std::size_t rss_mib = 0;
    std::uint64_t query_count = 0;
    std::uint64_t result_count_sum = 0;
    double result_sum_sink = 0.0;
};

FastMetrics runFast(const Workload& wl) {
    RangeAggregateIndex<4> idx(1'400'000);
    const double w0 = nowMs(), c0 = cpuMs();
    Status status = idx.bulkLoad(wl.init_ids.data(), wl.init_coord.data(),
                                wl.init_weight.data(), wl.n0);
    if (status != Status::Ok) {
        std::fprintf(stderr, "bulkLoad failed: %s\n", statusName(status));
        std::exit(2);
    }
    const double w_build = nowMs(), c_build = cpuMs();

    FastMetrics m;
    for (const Op& op : wl.ops) {
        switch (op.type) {
            case kInsert:
                checkStatus(idx.insert(op.id, op.a.data(), op.value));
                break;
            case kErase:
                checkStatus(idx.erase(op.id));
                break;
            case kAddWeight:
                checkStatus(idx.addWeight(op.id, op.value));
                break;
            case kQuery: {
                Aggregate a = idx.query(op.a.data(), op.b.data());
                ++m.query_count;
                m.result_count_sum += a.count;
                m.result_sum_sink += a.sum;
                break;
            }
        }
    }
    const double w_end = nowMs(), c_end = cpuMs();
    m.build_wall_ms = w_build - w0;
    m.build_cpu_ms = c_build - c0;
    m.ops_wall_ms = w_end - w_build;
    m.ops_cpu_ms = c_end - c_build;
    m.total_wall_ms = w_end - w0;
    m.total_cpu_ms = c_end - c0;
    m.height = idx.treeHeight();
    m.nodes = idx.nodeCount();
    m.rss_mib = peakRssMiB();
    return m;
}

struct VRec {
    std::array<double, 4> c{};
    double w = 0.0;
    bool alive = false;
};

class VerifyOracle {
public:
    void ensure(std::uint64_t id) {
        if (id >= rec_.size()) rec_.resize(static_cast<std::size_t>(id) + 1);
    }
    void insert(std::uint64_t id, const std::array<double, 4>& c, double w) {
        ensure(id);
        rec_[id] = VRec{c, w, true};
    }
    void erase(std::uint64_t id) { ensure(id); rec_[id].alive = false; }
    void add(std::uint64_t id, double delta) { ensure(id); rec_[id].w += delta; }
    Aggregate query(const double* lo, const double* hi) const {
        Aggregate a;
        detail::DD acc{0.0, 0.0};
        double mn = std::numeric_limits<double>::infinity();
        double mx = -std::numeric_limits<double>::infinity();
        for (const VRec& r : rec_) {
            if (!r.alive) continue;
            bool inside = true;
            for (int d = 0; d < 4; ++d) {
                if (r.c[d] < lo[d] || r.c[d] > hi[d]) { inside = false; break; }
            }
            if (!inside) continue;
            ++a.count;
            acc = detail::ddAddDouble(acc, r.w);
            mn = std::min(mn, r.w);
            mx = std::max(mx, r.w);
        }
        a.sum = detail::ddToDouble(acc);
        if (a.count) { a.min_weight = mn; a.max_weight = mx; }
        return a;
    }
private:
    std::vector<VRec> rec_;
};

struct VerifyReport {
    std::size_t checked = 0;
    double max_rel_err = 0.0;
    double max_abs_err = 0.0;
    std::size_t mismatches = 0;
};

VerifyReport runVerify(const Workload& wl, bool all_queries) {
    RangeAggregateIndex<4> idx(1'400'000);
    checkStatus(idx.bulkLoad(wl.init_ids.data(), wl.init_coord.data(),
                             wl.init_weight.data(), wl.n0));
    VerifyOracle oracle;
    for (std::size_t i = 0; i < wl.n0; ++i) {
        std::array<double, 4> c{};
        for (int d = 0; d < 4; ++d) c[d] = wl.init_coord[i * 4 + d];
        oracle.insert(wl.init_ids[i], c, wl.init_weight[i]);
    }
    VerifyReport rep;
    for (const Op& op : wl.ops) {
        switch (op.type) {
            case kInsert:
                checkStatus(idx.insert(op.id, op.a.data(), op.value));
                oracle.insert(op.id, op.a, op.value);
                break;
            case kErase:
                checkStatus(idx.erase(op.id));
                oracle.erase(op.id);
                break;
            case kAddWeight:
                checkStatus(idx.addWeight(op.id, op.value));
                oracle.add(op.id, op.value);
                break;
            case kQuery: {
                const bool should_check = all_queries || op.verify != 0;
                Aggregate got = idx.query(op.a.data(), op.b.data());
                if (!should_check) break;
                Aggregate exp = oracle.query(op.a.data(), op.b.data());
                ++rep.checked;
                const double abs_err = std::fabs(got.sum - exp.sum);
                const double rel_err = abs_err / std::max(std::fabs(exp.sum), 1e-300);
                rep.max_abs_err = std::max(rep.max_abs_err, abs_err);
                rep.max_rel_err = std::max(rep.max_rel_err, rel_err);
                const bool sum_ok = (std::fabs(exp.sum) < 1.0)
                                        ? (abs_err <= 1e-11)
                                        : (rel_err <= 1e-11);
                if (got.count != exp.count || got.min_weight != exp.min_weight ||
                    got.max_weight != exp.max_weight || !sum_ok) {
                    ++rep.mismatches;
                    if (rep.mismatches <= 5) {
                        std::fprintf(stderr,
                                     "MISMATCH query: got(c=%llu sum=%.17g mn=%g mx=%g) "
                                     "exp(c=%llu sum=%.17g mn=%g mx=%g)\n",
                                     (unsigned long long)got.count, got.sum,
                                     got.min_weight, got.max_weight,
                                     (unsigned long long)exp.count, exp.sum,
                                     exp.min_weight, exp.max_weight);
                    }
                }
                break;
            }
        }
    }
    return rep;
}

class NaiveEngine {
public:
    void bulkLoad(const Workload& wl) {
        rec_.resize(wl.n0);
        for (std::size_t i = 0; i < wl.n0; ++i) {
            for (int d = 0; d < 4; ++d) rec_[i].c[d] = wl.init_coord[i * 4 + d];
            rec_[i].w = wl.init_weight[i];
            rec_[i].alive = true;
        }
    }
    void insert(std::uint64_t id, const std::array<double, 4>& c, double w) {
        if (id >= rec_.size()) rec_.resize(static_cast<std::size_t>(id) + 1);
        rec_[id] = VRec{c, w, true};
    }
    void erase(std::uint64_t id) { if (id < rec_.size()) rec_[id].alive = false; }
    void add(std::uint64_t id, double delta) {
        if (id < rec_.size()) rec_[id].w += delta;
    }
    Aggregate query(const double* lo, const double* hi) const {
        Aggregate a;
        double sum = 0.0;
        double mn = std::numeric_limits<double>::infinity();
        double mx = -std::numeric_limits<double>::infinity();
        for (const auto& r : rec_) {
            if (!r.alive) continue;
            bool inside = true;
            for (int d = 0; d < 4; ++d)
                if (r.c[d] < lo[d] || r.c[d] > hi[d]) { inside = false; break; }
            if (!inside) continue;
            ++a.count;
            sum += r.w;
            mn = std::min(mn, r.w);
            mx = std::max(mx, r.w);
        }
        a.sum = sum;
        if (a.count) { a.min_weight = mn; a.max_weight = mx; }
        return a;
    }
private:
    std::vector<VRec> rec_;
};

double runNaive(const Workload& wl) {
    NaiveEngine engine;
    const double t0 = nowMs();
    engine.bulkLoad(wl);
    const double t_load = nowMs();
    std::uint64_t sink = 0;
    for (const Op& op : wl.ops) {
        switch (op.type) {
            case kInsert: engine.insert(op.id, op.a, op.value); break;
            case kErase: engine.erase(op.id); break;
            case kAddWeight: engine.add(op.id, op.value); break;
            case kQuery: {
                Aggregate a = engine.query(op.a.data(), op.b.data());
                sink += a.count;
                break;
            }
        }
    }
    const double t1 = nowMs();
    std::printf("naive: load=%.1f ms total=%.1f ms sink=%llu rss=%zu MiB\n",
                t_load - t0, t1 - t0, (unsigned long long)sink, peakRssMiB());
    return t1 - t0;
}

void printUsage() {
    std::printf("usage: ra_bench [--seed N] [--quick] [--mix canonical|harsh] "
                "[--verify] [--verify-all] [--reference]\n");
}

} // namespace

int main(int argc, char** argv) {
    std::uint64_t seed = 20261210ULL;
    bool quick = false;
    bool verify = false;
    bool verify_all = false;
    bool reference = false;
    Mix mix = Mix::Canonical;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 10);
        else if (arg == "--quick") quick = true;
        else if (arg == "--verify") verify = true;
        else if (arg == "--verify-all") { verify = true; verify_all = true; }
        else if (arg == "--reference") reference = true;
        else if (arg == "--mix" && i + 1 < argc) {
            const std::string m = argv[++i];
            mix = (m == "harsh") ? Mix::Harsh : Mix::Canonical;
        }
        else if (arg == "-h" || arg == "--help") { printUsage(); return 0; }
        else { std::fprintf(stderr, "unknown argument: %s\n", arg.c_str()); printUsage(); return 1; }
    }

    const std::size_t n0 = quick ? 200000ULL : 800000ULL;
    const std::size_t nop = quick ? 100000ULL : 400000ULL;

    std::printf("ragg benchmark: dim=4 mix=%s seed=%llu initial=%zu ops=%zu\n",
                mix == Mix::Canonical ? "canonical" : "harsh",
                (unsigned long long)seed, n0, nop);
    const double t_gen0 = nowMs();
    Workload wl = generateWorkload(seed, n0, nop, mix);
    const double t_gen1 = nowMs();
    std::printf("workload generated in %.1f ms; ops insert/erase/add/query = "
                "%zu/%zu/%zu/%zu (sampled verify queries=%zu)\n",
                t_gen1 - t_gen0, wl.n_insert, wl.n_erase, wl.n_add, wl.n_query,
                wl.n_verify);

    if (verify) {
        const double t0 = nowMs();
        VerifyReport rep = runVerify(wl, verify_all);
        const double t1 = nowMs();
        std::printf("verify%s: checked=%zu mismatches=%zu max_abs_err=%.3g "
                    "max_rel_err=%.3g time=%.1f ms\n",
                    verify_all ? "-all" : "-sampled", rep.checked, rep.mismatches,
                    rep.max_abs_err, rep.max_rel_err, t1 - t0);
        if (rep.mismatches != 0) return 1;
        if (!reference) return 0;
    }

    FastMetrics m = runFast(wl);
    const double dynamic_per_op_cpu_ns = m.ops_cpu_ms * 1e6 / static_cast<double>(wl.ops.size());
    std::printf("fast index: build wall=%.1f cpu=%.1f ms | ops wall=%.1f cpu=%.1f ms\n",
                m.build_wall_ms, m.build_cpu_ms, m.ops_wall_ms, m.ops_cpu_ms);
    std::printf("TOTAL wall=%.3f ms cpu=%.3f ms; %.1f ns cpu per op; queries=%llu\n",
                m.total_wall_ms, m.total_cpu_ms, dynamic_per_op_cpu_ns,
                (unsigned long long)m.query_count);
    std::printf("structure: height=%d nodes=%zu  peakRSS=%zu MiB; "
                "sinks count_sum=%llu sum_sink=%.6g\n",
                m.height, m.nodes, m.rss_mib,
                (unsigned long long)m.result_count_sum, m.result_sum_sink);

    const bool time_ok = m.total_wall_ms <= 560.0;
    const bool cpu_ok = m.total_cpu_ms <= 560.0;
    const bool mem_ok = m.rss_mib <= 360ULL;
    std::printf("thresholds: wall<=560ms %s (%.1f); cpu<=560ms %s (%.1f); "
                "rss<=360MiB %s (%zu)\n",
                time_ok ? "PASS" : "FAIL", m.total_wall_ms,
                cpu_ok ? "PASS" : "FAIL", m.total_cpu_ms,
                mem_ok ? "PASS" : "FAIL", m.rss_mib);
    std::printf("RA_BENCH_METRICS mix=%s total_wall_ms=%.3f total_cpu_ms=%.3f "
                "build_cpu_ms=%.3f ops_cpu_ms=%.3f ns_per_op_cpu=%.1f "
                "rss_mib=%zu height=%d wall_pass=%d cpu_pass=%d mem_pass=%d\n",
                mix == Mix::Canonical ? "canonical" : "harsh",
                m.total_wall_ms, m.total_cpu_ms, m.build_cpu_ms, m.ops_cpu_ms,
                dynamic_per_op_cpu_ns, m.rss_mib, m.height,
                time_ok ? 1 : 0, cpu_ok ? 1 : 0, mem_ok ? 1 : 0);

    if (reference) {
        const double naive_ms = runNaive(wl);
        const double speedup_cpu = naive_ms / m.total_cpu_ms;
        const double speedup_wall = naive_ms / m.total_wall_ms;
        std::printf("reference naive wall=%.1f ms; speedup vs fast cpu=%.1fx "
                    "(wall %.1fx); target >=30x: %s\n",
                    naive_ms, speedup_cpu, speedup_wall,
                    speedup_cpu >= 30.0 ? "PASS" : "FAIL");
        std::printf("RA_BENCH_SPEEDUP naive_ms=%.1f speedup_cpu=%.2f pass=%d\n",
                    naive_ms, speedup_cpu, speedup_cpu >= 30.0 ? 1 : 0);
    }

    return (time_ok && mem_ok) ? 0 : 3;
}
