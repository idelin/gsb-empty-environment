// Standalone validation driver for cosjoin core.
//
//   stress correct [--seed S] [--n N]
//       Small deterministic cases checked against an O(n^2) brute-force
//       cosine oracle, including zero rows, exact duplicates, perturbed
//       near-duplicates, signed weights, float32 input and hot dimensions.
//
//   stress full [options]
//       Full-scale single-core run (default 500000 rows / >20M nonzeros)
//       modeled on the acceptance workload; reports timing and peak RSS and
//       verifies every emitted edge plus every injected duplicate/near-dup.

#include "cosjoin.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <sys/resource.h>

namespace {

struct CSR {
    int n = 0;
    int D = 0;
    std::vector<int32_t> indptr;
    std::vector<int32_t> indices;
    std::vector<double> data;
};

struct Edge {
    int32_t i, j;
    double score;
};

double peak_rss_mb() {
    struct rusage ru;
    std::memset(&ru, 0, sizeof(ru));
    getrusage(RUSAGE_SELF, &ru);
#ifdef __APPLE__
    return static_cast<double>(ru.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(ru.ru_maxrss) / 1024.0;
#endif
}

double row_norm2(const CSR &x, int i) {
    double s = 0.0;
    for (int32_t p = x.indptr[i]; p < x.indptr[i + 1]; ++p)
        s += x.data[p] * x.data[p];
    return s;
}

double dot_merge(const CSR &x, int i, int j) {
    int64_t pa = x.indptr[i], ea = x.indptr[i + 1];
    int64_t pb = x.indptr[j], eb = x.indptr[j + 1];
    double dot = 0.0;
    while (pa < ea && pb < eb) {
        int32_t da = x.indices[pa], db = x.indices[pb];
        if (da == db) {
            dot += x.data[pa] * x.data[pb];
            ++pa;
            ++pb;
        } else if (da < db) {
            ++pa;
        } else {
            ++pb;
        }
    }
    return dot;
}

double cosine(const CSR &x, int i, int j, const std::vector<double> &n2) {
    return dot_merge(x, i, j) / std::sqrt(n2[i] * n2[j]);
}

std::vector<Edge> brute_force(const CSR &x, double thr) {
    std::vector<double> n2(x.n);
    for (int i = 0; i < x.n; ++i) n2[i] = row_norm2(x, i);
    std::vector<Edge> out;
    for (int i = 0; i < x.n; ++i) {
        if (n2[i] == 0.0) continue;
        for (int j = i + 1; j < x.n; ++j) {
            if (n2[j] == 0.0) continue;
            double s = cosine(x, i, j, n2);
            if (s >= thr) out.push_back({i, j, s});
        }
    }
    std::sort(out.begin(), out.end(), [](const Edge &a, const Edge &b) {
        if (a.i != b.i) return a.i < b.i;
        return a.j < b.j;
    });
    return out;
}

uint64_t pack_key(int32_t i, int32_t j) {
    if (i > j) std::swap(i, j);
    return (static_cast<uint64_t>(static_cast<uint32_t>(i)) << 32) |
           static_cast<uint32_t>(j);
}

struct GenConfig {
    uint64_t seed = 12345;
    int n = 500000;
    int D = 200000;
    int k = 44;          // base nonzeros per row
    int hot_dims = 5;    // extreme high-frequency dimensions (ids 0..hot_dims-1)
    double hot_prob = 0.9;
    double hot_w_lo = 0.05, hot_w_hi = 0.30;
    double zipf_exp = 1.6;      // skew of base feature sampling
    int n_zero = 300;
    int n_clusters = 400;
    int cluster_size = 4;       // copies per cluster (targets)
    double perturb = 0.03;      // weight jitter for near duplicates
    int drop_lo = 0, drop_hi = 3;
    int add_lo = 0, add_hi = 3;
    bool signed_weights = false;
    double threshold = 0.85;
};

struct Injection {
    int target;
    int seed_row;
    double true_cos;
};

/* Build one normalized row from (dim, raw weight) pairs. */
std::vector<std::pair<int32_t, double>> normalize_row(
    std::vector<std::pair<int32_t, double>> row, std::mt19937_64 &rng,
    bool signed_weights) {
    if (signed_weights) {
        std::uniform_real_distribution<double> sign(0.0, 1.0);
        for (auto &[d, w] : row)
            if (sign(rng) < 0.3) w = -w;
    }
    double norm = 0.0;
    for (auto &[d, w] : row) norm += w * w;
    norm = std::sqrt(norm);
    if (norm > 0.0)
        for (auto &[d, w] : row) w /= norm;
    std::sort(row.begin(), row.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    return row;
}

CSR generate(const GenConfig &cfg, std::vector<Injection> &injections) {
    std::mt19937_64 rng(cfg.seed);
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    std::uniform_real_distribution<double> wdist(0.4, 1.6);
    std::uniform_real_distribution<double> hotwd(cfg.hot_w_lo, cfg.hot_w_hi);

    CSR x;
    x.n = cfg.n;
    x.D = cfg.D;
    x.indptr.assign(static_cast<size_t>(cfg.n + 1), 0);
    x.indices.reserve(static_cast<size_t>(cfg.n) * (cfg.k + cfg.hot_dims + 8));
    x.data.reserve(static_cast<size_t>(cfg.n) * (cfg.k + cfg.hot_dims + 8));

    std::vector<std::vector<std::pair<int32_t, double>>> rows(cfg.n);
    std::vector<int> nonzero_rows;
    nonzero_rows.reserve(cfg.n - cfg.n_zero);

    for (int i = 0; i < cfg.n; ++i) {
        if (i < cfg.n_zero) {
            rows[i].clear();
            continue;
        }
        nonzero_rows.push_back(i);
        std::vector<std::pair<int32_t, double>> row;
        row.reserve(cfg.k + cfg.hot_dims + 8);

        /* Extreme high-frequency dimensions shared by most rows. */
        for (int h = 0; h < cfg.hot_dims; ++h) {
            if (u01(rng) < cfg.hot_prob)
                row.push_back({h, hotwd(rng)});
        }
        /* Skewed sampling of the remaining high-dimensional vocabulary. */
        std::unordered_set<int32_t> used;
        used.reserve(cfg.k * 2 + 4);
        int guard = 0;
        while (static_cast<int>(row.size()) < cfg.hot_dims + cfg.k && guard++ < 10000) {
            double r = std::pow(u01(rng), cfg.zipf_exp);
            int32_t d = cfg.hot_dims +
                        static_cast<int32_t>(r * static_cast<double>(cfg.D - cfg.hot_dims));
            if (d >= cfg.D) d = cfg.D - 1;
            if (used.insert(d).second) row.push_back({d, wdist(rng)});
        }
        rows[i] = normalize_row(std::move(row), rng, cfg.signed_weights);
    }

    /* Inject exact duplicates and perturbed near-duplicates. */
    std::uniform_int_distribution<int> pick_row(0, static_cast<int>(nonzero_rows.size()) - 1);
    std::uniform_int_distribution<int> jitter_pct(-100, 100);
    std::unordered_set<int> used_targets;
    used_targets.reserve(static_cast<size_t>(cfg.n_clusters * cfg.cluster_size * 2 + 16));
    for (int c = 0; c < cfg.n_clusters; ++c) {
        int seed_i = nonzero_rows[pick_row(rng)];
        for (int m = 0; m < cfg.cluster_size; ++m) {
            int target = nonzero_rows[pick_row(rng)];
            int guard = 0;
            while ((target == seed_i || used_targets.count(target)) && guard++ < 64)
                target = nonzero_rows[pick_row(rng)];
            if (target == seed_i || used_targets.count(target)) continue;
            used_targets.insert(target);
            std::vector<std::pair<int32_t, double>> copy = rows[seed_i];
            bool exact = (m == 0 && (c % 3 == 0));
            if (!exact) {
                double delta = cfg.perturb * (0.5 + u01(rng));
                for (auto &[d, w] : copy) {
                    double jf = 1.0 + delta * (static_cast<double>(jitter_pct(rng)) / 100.0);
                    w *= jf;
                }
                int ndrop = cfg.drop_lo + (rng() % (cfg.drop_hi - cfg.drop_lo + 1));
                for (int t = 0; t < ndrop && !copy.empty(); ++t)
                    copy.erase(copy.begin() + (rng() % copy.size()));
                int nadd = cfg.add_lo + (rng() % (cfg.add_hi - cfg.add_lo + 1));
                std::unordered_set<int32_t> have;
                for (auto &[d, w] : copy) have.insert(d);
                for (int t = 0; t < nadd; ++t) {
                    int32_t d = cfg.hot_dims + static_cast<int32_t>(
                        std::pow(u01(rng), 2.0) * (cfg.D - cfg.hot_dims));
                    if (have.insert(d).second) copy.push_back({d, 0.05 + 0.1 * u01(rng)});
                }
                copy = normalize_row(std::move(copy), rng, cfg.signed_weights);
            }
            rows[target] = std::move(copy);
            injections.push_back({target, seed_i, -1.0});
        }
    }

    /* Flatten to CSR. */
    for (int i = 0; i < cfg.n; ++i) {
        x.indptr[i] = static_cast<int32_t>(x.indices.size());
        for (auto &[d, w] : rows[i]) {
            x.indices.push_back(d);
            x.data.push_back(w);
        }
    }
    x.indptr[cfg.n] = static_cast<int32_t>(x.indices.size());
    return x;
}

int run_engine(const CSR &x, double thr, cj_result &res) {
    return cj_run_csr(x.indptr.data(), CJ_DTYPE_INT32, x.indices.data(),
                      CJ_DTYPE_INT32, x.data.data(), CJ_DTYPE_FLOAT64,
                      x.n, x.D, thr, &res);
}

int mode_correct() {
    struct Case {
        GenConfig cfg;
        double thr;
        bool use_float32;
        double score_tol;
        const char *name;
    };
    std::vector<Case> cases;
    {
        GenConfig c;
        c.seed = 1; c.n = 1200; c.D = 2000; c.k = 24; c.hot_dims = 3;
        c.hot_prob = 1.0; c.n_zero = 20; c.n_clusters = 25; c.cluster_size = 3;
        c.perturb = 0.02; c.drop_lo = 0; c.drop_hi = 2; c.add_lo = 0; c.add_hi = 2;
        cases.push_back({c, 0.85, false, 1e-10, "basic-0.85"});
    }
    {
        GenConfig c;
        c.seed = 2; c.n = 800; c.D = 500; c.k = 12; c.hot_dims = 1;
        c.hot_prob = 1.0; c.hot_w_lo = 0.4; c.hot_w_hi = 0.9; // dominant hot dim
        c.n_zero = 10; c.n_clusters = 12; c.cluster_size = 4;
        c.perturb = 0.0; c.drop_lo = 0; c.drop_hi = 0; c.add_lo = 0; c.add_hi = 0;
        cases.push_back({c, 1.0, false, 1e-10, "exact-dup-thr1"});
    }
    {
        GenConfig c;
        c.seed = 3; c.n = 1500; c.D = 4000; c.k = 30; c.hot_dims = 6;
        c.hot_prob = 0.95; c.n_zero = 5; c.n_clusters = 30; c.cluster_size = 2;
        c.perturb = 0.08; c.drop_lo = 1; c.drop_hi = 5; c.add_lo = 1; c.add_hi = 4;
        c.signed_weights = true;
        cases.push_back({c, 0.85, false, 1e-10, "signed-perturbed"});
        cases.push_back({c, 0.9, false, 1e-10, "signed-thr0.9"});
    }
    {
        GenConfig c;
        c.seed = 4; c.n = 600; c.D = 300; c.k = 10; c.hot_dims = 2;
        c.hot_prob = 1.0; c.n_zero = 30; c.n_clusters = 8; c.cluster_size = 5;
        c.perturb = 0.05;
        cases.push_back({c, 0.85, true, 1e-7, "float32-input"});
    }
    {
        /* Pure random sparse data with no injected edges: expect zero edges
         * at high threshold (apart from rare collisions). */
        GenConfig c;
        c.seed = 5; c.n = 2000; c.D = 10000; c.k = 30; c.hot_dims = 0;
        c.n_zero = 50; c.n_clusters = 0; c.cluster_size = 0;
        cases.push_back({c, 0.85, false, 1e-10, "random-no-edges"});
    }

    int failures = 0;
    for (const Case &tc : cases) {
        std::vector<Injection> inj;
        CSR x = generate(tc.cfg, inj);
        std::vector<Edge> expected = brute_force(x, tc.thr);

        cj_result res;
        int rc;
        std::vector<float> f32data;
        if (tc.use_float32) {
            f32data.resize(x.data.size());
            for (size_t p = 0; p < x.data.size(); ++p) f32data[p] = static_cast<float>(x.data[p]);
            rc = cj_run_csr(x.indptr.data(), CJ_DTYPE_INT32, x.indices.data(),
                            CJ_DTYPE_INT32, f32data.data(), CJ_DTYPE_FLOAT32,
                            x.n, x.D, tc.thr, &res);
        } else {
            rc = run_engine(x, tc.thr, res);
        }
        if (rc != 0 || res.error_code != 0) {
            std::printf("[FAIL] %s engine rc=%d err=%s\n", tc.name, rc, res.error_message);
            ++failures;
            cj_free_result(&res);
            continue;
        }
        std::vector<Edge> got;
        got.reserve(static_cast<size_t>(res.count));
        for (int64_t k = 0; k < res.count; ++k)
            got.push_back({res.edges[k].i, res.edges[k].j, res.edges[k].score});
        std::sort(got.begin(), got.end(), [](const Edge &a, const Edge &b) {
            if (a.i != b.i) return a.i < b.i;
            return a.j < b.j;
        });

        bool ok = got.size() == expected.size();
        double maxdiff = 0.0;
        if (ok) {
            for (size_t k = 0; k < got.size(); ++k) {
                if (got[k].i != expected[k].i || got[k].j != expected[k].j) {
                    ok = false;
                    break;
                }
                maxdiff = std::max(maxdiff, std::abs(got[k].score - expected[k].score));
            }
        } else {
            /* Show first mismatch for diagnosis. */
            std::unordered_set<uint64_t> ek, gk;
            for (auto &e : expected) ek.insert(pack_key(e.i, e.j));
            for (auto &e : got) gk.insert(pack_key(e.i, e.j));
            int missing = 0, extra = 0;
            for (auto key : ek) if (!gk.count(key)) {
                if (missing++ < 5) std::printf("    missing key=%llu\n",
                                               (unsigned long long)key);
            }
            for (auto key : gk) if (!ek.count(key)) {
                if (extra++ < 5) std::printf("    extra key=%llu\n",
                                              (unsigned long long)key);
            }
        }
        if (ok && maxdiff <= tc.score_tol) {
            std::printf("[ OK ] %-22s n=%d nnz=%zu edges=%zu maxScoreDiff=%.3e "
                        "cand=%lld touch=%lld build=%.3fs join=%.3fs rss=%.1fMB\n",
                        tc.name, x.n, x.data.size(), expected.size(), maxdiff,
                        (long long)res.candidates, (long long)res.touches,
                        res.build_seconds, res.join_seconds, peak_rss_mb());
        } else {
            std::printf("[FAIL] %-22s expected=%zu got=%zu maxdiff=%.3e tol=%.0e\n",
                        tc.name, expected.size(), got.size(), maxdiff, tc.score_tol);
            ++failures;
        }
        cj_free_result(&res);
    }
    std::printf(failures == 0 ? "CORRECT ALL PASSED\n" : "CORRECT %d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}

int mode_full(int argc, char **argv) {
    GenConfig cfg;
    double thr = 0.85;
    for (int a = 2; a < argc; ++a) {
        auto eq = [&](const char *name) { return std::strcmp(argv[a], name) == 0; };
        auto next = [&]() -> double { return std::atof(argv[++a]); };
        if (eq("--n")) cfg.n = static_cast<int>(next());
        else if (eq("--D")) cfg.D = static_cast<int>(next());
        else if (eq("--k")) cfg.k = static_cast<int>(next());
        else if (eq("--seed")) cfg.seed = static_cast<uint64_t>(next());
        else if (eq("--thr")) thr = next();
        else if (eq("--hot")) cfg.hot_dims = static_cast<int>(next());
        else if (eq("--zero")) cfg.n_zero = static_cast<int>(next());
        else if (eq("--clusters")) cfg.n_clusters = static_cast<int>(next());
        else if (eq("--cluster-size")) cfg.cluster_size = static_cast<int>(next());
        else if (eq("--signed")) cfg.signed_weights = true;
    }
    cfg.threshold = thr;

    std::printf("Generating n=%d D=%d k=%d hot=%d seed=%llu thr=%.3f ...\n",
                cfg.n, cfg.D, cfg.k, cfg.hot_dims, (unsigned long long)cfg.seed, thr);
    std::vector<Injection> inj;
    CSR x = generate(cfg, inj);
    int64_t nnz = static_cast<int64_t>(x.data.size());
    std::printf("Generated nnz=%lld (%.2f per row) rss=%.1fMB\n", (long long)nnz,
                static_cast<double>(nnz) / cfg.n, peak_rss_mb());

    cj_result res;
    int rc = run_engine(x, thr, res);
    if (rc != 0 || res.error_code != 0) {
        std::printf("ENGINE FAIL rc=%d %s\n", rc, res.error_message);
        return 1;
    }
    std::printf("Engine: edges=%lld candidates=%lld touches=%lld prefixKeys=%lld\n",
                (long long)res.count, (long long)res.candidates,
                (long long)res.touches, (long long)res.prefix_keys);
    std::printf("Timing: build=%.3fs join=%.3fs total=%.3fs | peak RSS=%.1f MB\n",
                res.build_seconds, res.join_seconds, res.total_seconds, peak_rss_mb());

    /* Independent re-verification of every reported edge. */
    std::vector<double> n2(x.n);
    for (int i = 0; i < x.n; ++i) n2[i] = row_norm2(x, i);
    std::unordered_map<uint64_t, double> edge_scores;
    edge_scores.reserve(static_cast<size_t>(res.count * 2 + 16));
    double worst = 0.0;
    int bad = 0;
    for (int64_t k = 0; k < res.count; ++k) {
        int32_t i = res.edges[k].i, j = res.edges[k].j;
        double s = dot_merge(x, i, j) / std::sqrt(n2[i] * n2[j]);
        worst = std::max(worst, std::abs(s - res.edges[k].score));
        if (s < thr - 1e-12 || std::abs(s - res.edges[k].score) > 1e-10) ++bad;
        edge_scores[pack_key(i, j)] = res.edges[k].score;
    }
    std::printf("Edge re-verify: bad=%d worstScoreDiff=%.3e\n", bad, worst);

    /* Recall check on every injected duplicate / near-duplicate. */
    int missed = 0, checked = 0, above = 0, score_mismatch = 0;
    for (auto &e : inj) {
        if (e.target == e.seed_row) continue;
        double s = cosine(x, e.target, e.seed_row, n2);
        e.true_cos = s;
        ++checked;
        uint64_t key = pack_key(e.target, e.seed_row);
        if (s >= thr - 1e-12) {
            ++above;
            auto it = edge_scores.find(key);
            if (it == edge_scores.end()) {
                ++missed;
                if (missed <= 10)
                    std::printf("  MISSED injected pair target=%d seed=%d cos=%.6f\n",
                                e.target, e.seed_row, s);
            } else if (std::abs(it->second - s) > 1e-10) {
                ++score_mismatch;
            }
        }
    }
    std::printf("Injected recall: checked=%d aboveThr=%d missed=%d scoreMismatch=%d\n",
                checked, above, missed, score_mismatch);
    cj_free_result(&res);
    return (bad == 0 && missed == 0 && score_mismatch == 0) ? 0 : 1;
}

void write_csr_file(const char *path, const CSR &x) {
    FILE *f = std::fopen(path, "wb");
    if (!f) { std::printf("cannot write %s\n", path); std::exit(2); }
    const char magic[8] = {'C', 'J', 'C', 'S', 'R', '0', '1', '\0'};
    int32_t n = x.n, D = x.D;
    int64_t nnz = static_cast<int64_t>(x.data.size());
    std::fwrite(magic, 1, 8, f);
    std::fwrite(&n, sizeof(int32_t), 1, f);
    std::fwrite(&D, sizeof(int32_t), 1, f);
    std::fwrite(&nnz, sizeof(int64_t), 1, f);
    std::fwrite(x.indptr.data(), sizeof(int32_t), static_cast<size_t>(n + 1), f);
    std::fwrite(x.indices.data(), sizeof(int32_t), static_cast<size_t>(nnz), f);
    std::fwrite(x.data.data(), sizeof(double), static_cast<size_t>(nnz), f);
    std::fclose(f);
}

CSR read_csr_file(const char *path) {
    FILE *f = std::fopen(path, "rb");
    if (!f) { std::printf("cannot open %s\n", path); std::exit(2); }
    char magic[8];
    int32_t n = 0, D = 0;
    int64_t nnz = 0;
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "CJCSR01\0", 8) != 0 ||
        std::fread(&n, sizeof(int32_t), 1, f) != 1 ||
        std::fread(&D, sizeof(int32_t), 1, f) != 1 ||
        std::fread(&nnz, sizeof(int64_t), 1, f) != 1) {
        std::printf("bad csr file %s\n", path);
        std::exit(2);
    }
    CSR x;
    x.n = n; x.D = D;
    x.indptr.resize(static_cast<size_t>(n + 1));
    x.indices.resize(static_cast<size_t>(nnz));
    x.data.resize(static_cast<size_t>(nnz));
    std::fread(x.indptr.data(), sizeof(int32_t), static_cast<size_t>(n + 1), f);
    std::fread(x.indices.data(), sizeof(int32_t), static_cast<size_t>(nnz), f);
    std::fread(x.data.data(), sizeof(double), static_cast<size_t>(nnz), f);
    std::fclose(f);
    return x;
}

GenConfig parse_gen_args(int argc, char **argv, double &thr) {
    GenConfig cfg;
    thr = 0.85;
    for (int a = 2; a < argc; ++a) {
        auto eq = [&](const char *name) { return std::strcmp(argv[a], name) == 0; };
        auto next = [&]() -> double { return std::atof(argv[++a]); };
        if (eq("--n")) cfg.n = static_cast<int>(next());
        else if (eq("--D")) cfg.D = static_cast<int>(next());
        else if (eq("--k")) cfg.k = static_cast<int>(next());
        else if (eq("--seed")) cfg.seed = static_cast<uint64_t>(next());
        else if (eq("--thr")) thr = next();
        else if (eq("--hot")) cfg.hot_dims = static_cast<int>(next());
        else if (eq("--zero")) cfg.n_zero = static_cast<int>(next());
        else if (eq("--clusters")) cfg.n_clusters = static_cast<int>(next());
        else if (eq("--cluster-size")) cfg.cluster_size = static_cast<int>(next());
        else if (eq("--signed")) cfg.signed_weights = true;
        else if (eq("--zipf")) cfg.zipf_exp = next();
    }
    return cfg;
}

int mode_gen(int argc, char **argv) {
    const char *out_path = nullptr;
    double thr;
    GenConfig cfg = parse_gen_args(argc, argv, thr);
    for (int a = 2; a < argc; ++a)
        if (std::strcmp(argv[a], "--out") == 0 && a + 1 < argc) out_path = argv[a + 1];
    if (!out_path) { std::printf("usage: stress gen ... --out FILE\n"); return 2; }
    std::printf("Generating n=%d D=%d k=%d hot=%d seed=%llu ...\n", cfg.n, cfg.D,
                cfg.k, cfg.hot_dims, (unsigned long long)cfg.seed);
    std::vector<Injection> inj;
    CSR x = generate(cfg, inj);
    write_csr_file(out_path, x);
    std::printf("Wrote %s nnz=%lld injections=%zu rss=%.1fMB\n", out_path,
                (long long)x.data.size(), inj.size(), peak_rss_mb());
    return 0;
}

int mode_runfile(int argc, char **argv) {
    const char *in_path = nullptr;
    double thr = 0.85;
    for (int a = 2; a < argc; ++a) {
        if (std::strcmp(argv[a], "--in") == 0 && a + 1 < argc) in_path = argv[++a];
        else if (std::strcmp(argv[a], "--thr") == 0 && a + 1 < argc) thr = std::atof(argv[++a]);
    }
    if (!in_path) { std::printf("usage: stress runfile --in FILE [--thr T]\n"); return 2; }
    CSR x = read_csr_file(in_path);
    std::printf("Loaded n=%d D=%d nnz=%zu rss=%.1fMB\n", x.n, x.D, x.data.size(), peak_rss_mb());
    cj_result res;
    int rc = run_engine(x, thr, res);
    if (rc != 0 || res.error_code != 0) {
        std::printf("ENGINE FAIL rc=%d %s\n", rc, res.error_message);
        return 1;
    }
    std::printf("Engine: edges=%lld candidates=%lld touches=%lld prefixKeys=%lld\n",
                (long long)res.count, (long long)res.candidates,
                (long long)res.touches, (long long)res.prefix_keys);
    std::printf("Bound: rejected=%lld survived=%lld\n",
                (long long)res.bound_rejected, (long long)res.bound_survived);
    std::printf("Timing: build=%.3fs join=%.3fs total=%.3fs | peak RSS=%.1f MB\n",
                res.build_seconds, res.join_seconds, res.total_seconds, peak_rss_mb());
    cj_free_result(&res);
    return 0;
}

int mode_brute(int argc, char **argv) {
    double thr;
    GenConfig cfg = parse_gen_args(argc, argv, thr);
    cfg.threshold = thr;
    std::vector<Injection> inj;
    CSR x = generate(cfg, inj);
    std::printf("Brute check n=%d nnz=%zu thr=%.3f ...\n", x.n, x.data.size(), thr);
    std::vector<Edge> expected = brute_force(x, thr);
    cj_result res;
    int rc = run_engine(x, thr, res);
    if (rc != 0 || res.error_code != 0) {
        std::printf("ENGINE FAIL %s\n", res.error_message);
        return 1;
    }
    std::vector<Edge> got;
    got.reserve(static_cast<size_t>(res.count));
    for (int64_t k = 0; k < res.count; ++k)
        got.push_back({res.edges[k].i, res.edges[k].j, res.edges[k].score});
    std::sort(got.begin(), got.end(), [](const Edge &a, const Edge &b) {
        if (a.i != b.i) return a.i < b.i;
        return a.j < b.j;
    });
    bool ok = got.size() == expected.size();
    double maxdiff = 0.0;
    if (ok) {
        for (size_t k = 0; k < got.size(); ++k) {
            if (got[k].i != expected[k].i || got[k].j != expected[k].j) { ok = false; break; }
            maxdiff = std::max(maxdiff, std::abs(got[k].score - expected[k].score));
        }
    } else {
        std::unordered_set<uint64_t> ek, gk;
        for (auto &e : expected) ek.insert(pack_key(e.i, e.j));
        for (auto &e : got) gk.insert(pack_key(e.i, e.j));
        int missing = 0, extra = 0;
        for (auto key : ek) if (!gk.count(key) && missing++ < 8)
            std::printf("  missing %llu\n", (unsigned long long)key);
        for (auto key : gk) if (!ek.count(key) && extra++ < 8)
            std::printf("  extra %llu\n", (unsigned long long)key);
    }
    std::printf("brute: expected=%zu got=%zu maxdiff=%.3e rejected=%lld survived=%lld "
                "join=%.3fs rss=%.1fMB -> %s\n",
                expected.size(), got.size(), maxdiff,
                (long long)res.bound_rejected, (long long)res.bound_survived,
                res.join_seconds, peak_rss_mb(), ok && maxdiff <= 1e-10 ? "PASS" : "FAIL");
    cj_free_result(&res);
    return (ok && maxdiff <= 1e-10) ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::printf("usage: stress correct|full|gen|runfile [options]\n");
        return 2;
    }
    if (std::strcmp(argv[1], "correct") == 0) return mode_correct();
    if (std::strcmp(argv[1], "full") == 0) return mode_full(argc, argv);
    if (std::strcmp(argv[1], "gen") == 0) return mode_gen(argc, argv);
    if (std::strcmp(argv[1], "runfile") == 0) return mode_runfile(argc, argv);
    if (std::strcmp(argv[1], "brute") == 0) return mode_brute(argc, argv);
    std::printf("unknown mode %s\n", argv[1]);
    return 2;
}
