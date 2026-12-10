#include "cosjoin.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace {

using clock_type = std::chrono::steady_clock;

double seconds_since(clock_type::time_point t0) {
    return std::chrono::duration<double>(clock_type::now() - t0).count();
}

/*
 * Find q in (0, ~0.544] such that f(q) = q * (1 + sqrt(1 - q*q)) == target.
 * f is strictly increasing on [0, 1/sqrt(2)] and the join proof only needs
 * the small root, so bisection on [0, 0.6] is unambiguous.
 */
double prefix_q_cap(double target) {
    if (target <= 0.0) return 0.0;
    double lo = 0.0;
    double hi = 0.6;
    for (int it = 0; it < 80; ++it) {
        double mid = 0.5 * (lo + hi);
        double f = mid * (1.0 + std::sqrt(1.0 - mid * mid));
        if (f < target) lo = mid;
        else hi = mid;
    }
    double root = 0.5 * (lo + hi);
    /* Stay strictly below the root so the disjoint-prefix bound is strict
     * with a margin far larger than float64 accumulation rounding. */
    double cap = root - 1e-10;
    if (cap < 0.0) cap = 0.0;
    return cap;
}

template <class PtrT, class IdxT, class DataT>
int run_impl(const PtrT *indptr, const IdxT *indices, const DataT *data,
             int64_t n_in, int64_t nfeat_in, double threshold,
             cj_result *out) {
    const auto t_start = clock_type::now();
    std::memset(out, 0, sizeof(*out));
    out->threshold = threshold;

    if (n_in <= 0) {
        out->n = 0;
        out->n_features = 0;
        out->total_seconds = seconds_since(t_start);
        return 0;
    }
    if (!indptr || !indices || !data || threshold <= 0.0 || threshold > 1.0) {
        out->error_code = 1;
        std::snprintf(out->error_message, sizeof(out->error_message),
                      "invalid arguments (null arrays or threshold outside (0,1])");
        return 1;
    }

    const int32_t n = static_cast<int32_t>(n_in);
    const int64_t nnz64 = static_cast<int64_t>(indptr[n]);
    if (nnz64 < 0 || nnz64 > static_cast<int64_t>(INT32_MAX)) {
        out->error_code = 2;
        std::snprintf(out->error_message, sizeof(out->error_message),
                      "nnz too large for int32 posting offsets");
        return 2;
    }
    const int32_t nnz = static_cast<int32_t>(nnz64);

    int32_t D = 0;
    if (nfeat_in > 0) {
        if (nfeat_in > static_cast<int64_t>(INT32_MAX)) {
            out->error_code = 2;
            std::snprintf(out->error_message, sizeof(out->error_message),
                          "n_features too large");
            return 2;
        }
        D = static_cast<int32_t>(nfeat_in);
    }
    /* The declared feature count is a lower bound; never index past it. */
    for (int32_t p = 0; p < nnz; ++p) {
        int32_t d = static_cast<int32_t>(indices[p]);
        if (d >= D) D = d + 1;
    }
    if (D <= 0) D = 1;
    out->n = n;
    out->n_features = D;

    const auto t_build0 = clock_type::now();

    /* Row squared norms and per-dimension non-zero document frequencies. */
    std::vector<double> norm2(static_cast<size_t>(n), 0.0);
    std::vector<int32_t> df(static_cast<size_t>(D), 0);
    for (int32_t i = 0; i < n; ++i) {
        int64_t b = static_cast<int64_t>(indptr[i]);
        int64_t e = static_cast<int64_t>(indptr[i + 1]);
        double s = 0.0;
        for (int64_t p = b; p < e; ++p) {
            double w = static_cast<double>(data[p]);
            s += w * w;
            if (w != 0.0) {
                int32_t d = static_cast<int32_t>(indices[p]);
                if (d >= 0 && d < D) ++df[static_cast<size_t>(d)];
            }
        }
        norm2[static_cast<size_t>(i)] = s;
    }

    /* Global maximum absolute normalized weight per dimension, used by the
     * weight-aware prefix bound (L2AP-style Cauchy/weight pruning). */
    std::vector<double> maxw(static_cast<size_t>(D), 0.0);
    for (int32_t i = 0; i < n; ++i) {
        double inv_ni = 1.0 / std::sqrt(norm2[static_cast<size_t>(i)]);
        int64_t b = static_cast<int64_t>(indptr[i]);
        int64_t e = static_cast<int64_t>(indptr[i + 1]);
        for (int64_t p = b; p < e; ++p) {
            double w = static_cast<double>(data[p]);
            if (w == 0.0) continue;
            int32_t d = static_cast<int32_t>(indices[p]);
            double wn = std::abs(w) * inv_ni;
            if (wn > maxw[static_cast<size_t>(d)]) maxw[static_cast<size_t>(d)] = wn;
        }
    }

    /* Prefix sums turn df into posting-list offsets.  Release df before the
     * heavier index buffers are allocated to keep peak RSS low. */
    std::vector<int32_t> off(static_cast<size_t>(D) + 1, 0);
    for (int32_t d = 0; d < D; ++d)
        off[static_cast<size_t>(d + 1)] = off[static_cast<size_t>(d)] + df[static_cast<size_t>(d)];
    std::vector<int32_t>().swap(df);

    /* Counting-sort inverted lists: off[d] .. off[d+1] is the sorted list
     * of row ids containing dimension d (rows are appended in id order). */
    std::vector<int32_t> post(static_cast<size_t>(off[D]));
    std::vector<int32_t> cur(static_cast<size_t>(D));
    for (int32_t d = 0; d < D; ++d) cur[static_cast<size_t>(d)] = off[static_cast<size_t>(d)];
    for (int32_t i = 0; i < n; ++i) {
        int64_t b = static_cast<int64_t>(indptr[i]);
        int64_t e = static_cast<int64_t>(indptr[i + 1]);
        for (int64_t p = b; p < e; ++p) {
            double w = static_cast<double>(data[p]);
            if (w == 0.0) continue;
            int32_t d = static_cast<int32_t>(indices[p]);
            post[static_cast<size_t>(cur[static_cast<size_t>(d)]++)] = i;
        }
    }
    std::vector<int32_t>().swap(cur);

    out->build_seconds = seconds_since(t_build0);
    const auto t_join0 = clock_type::now();

    const double qcap = prefix_q_cap(threshold);
    const double qcap2 = qcap * qcap;
    const char *rule_env = std::getenv("CJ_PREFIX_RULE");
    const bool weight_rule = (rule_env != nullptr && std::strcmp(rule_env, "weight") == 0);
    const bool progress_env = (std::getenv("CJ_PROGRESS") != nullptr);
    const double bcap = threshold * 0.5 - 1e-9;

    std::vector<int32_t> mark(static_cast<size_t>(n), 0);
    std::vector<double> ub(static_cast<size_t>(n), 0.0);
    std::vector<int32_t> cands;
    cands.reserve(256);
    struct Key {
        int32_t df;
        int32_t dim;
        int32_t pos;
    };
    std::vector<Key> keys;
    keys.reserve(64);
    std::vector<cj_edge> edges;
    edges.reserve(4096);

    int32_t stamp = 0;
    int64_t candidates = 0;
    int64_t touches = 0;
    int64_t prefix_keys = 0;
    int64_t bound_rejected = 0;
    int64_t bound_survived = 0;
    const bool bound_env = (std::getenv("CJ_BOUND") == nullptr ||
                           std::strcmp(std::getenv("CJ_BOUND"), "1") == 0);

    auto dot_merge = [&](int32_t a, int32_t b) -> double {
        int64_t pa = static_cast<int64_t>(indptr[a]);
        int64_t ea = static_cast<int64_t>(indptr[a + 1]);
        int64_t pb = static_cast<int64_t>(indptr[b]);
        int64_t eb = static_cast<int64_t>(indptr[b + 1]);
        double dot = 0.0;
        while (pa < ea && pb < eb) {
            int32_t da = static_cast<int32_t>(indices[pa]);
            int32_t db = static_cast<int32_t>(indices[pb]);
            if (da == db) {
                double wa = static_cast<double>(data[pa]);
                double wb = static_cast<double>(data[pb]);
                if (wa != 0.0 && wb != 0.0) dot += wa * wb;
                ++pa;
                ++pb;
            } else if (da < db) {
                ++pa;
            } else {
                ++pb;
            }
        }
        return dot;
    };

    for (int32_t i = 0; i < n; ++i) {
        const double n2i = norm2[static_cast<size_t>(i)];
        if (n2i == 0.0) continue; /* zero vector: no positive-threshold edges */

        int64_t b = static_cast<int64_t>(indptr[i]);
        int64_t e = static_cast<int64_t>(indptr[i + 1]);
        keys.clear();
        for (int64_t p = b; p < e; ++p) {
            double w = static_cast<double>(data[p]);
            if (w == 0.0) continue;
            int32_t d = static_cast<int32_t>(indices[p]);
            int32_t df_d = off[static_cast<size_t>(d) + 1] - off[static_cast<size_t>(d)];
            keys.push_back(Key{df_d, d, static_cast<int32_t>(p)});
        }
        if (keys.empty()) continue;

        /* Global rare-first order (frequency, then dimension id).  Select the
         * longest contiguous suffix whose normalized L2 norm is <= qcap.
         * Everything before it is this query's prefix. */
        std::sort(keys.begin(), keys.end(), [](const Key &a, const Key &b) {
            if (a.df != b.df) return a.df < b.df;
            return a.dim < b.dim;
        });

        const double inv_ni = 1.0 / std::sqrt(n2i);
        int32_t pfx = static_cast<int32_t>(keys.size());
        if (weight_rule) {
            /* Under disjoint prefixes the dot is bounded by B_i + B_j,
             * B_v = sum over the suffix of |w_v,d| * M_d, with M_d the
             * global maximum normalized weight in dimension d.  Keep the
             * longest suffix with B_v <= threshold/2 - margin. */
            double tailb = 0.0;
            for (int32_t r = static_cast<int32_t>(keys.size()) - 1; r >= 0; --r) {
                int32_t d = keys[static_cast<size_t>(r)].dim;
                double wn = std::abs(static_cast<double>(
                    data[static_cast<size_t>(keys[r].pos)])) * inv_ni;
                double term = wn * maxw[static_cast<size_t>(d)];
                if (tailb + term <= bcap) {
                    tailb += term;
                    pfx = r;
                } else {
                    break;
                }
            }
        } else {
            double tail2 = 0.0;
            for (int32_t r = static_cast<int32_t>(keys.size()) - 1; r >= 0; --r) {
                double wn = static_cast<double>(
                    data[static_cast<size_t>(keys[r].pos)]) * inv_ni;
                double w2 = wn * wn;
                if (tail2 + w2 <= qcap2) {
                    tail2 += w2;
                    pfx = r;
                } else {
                    break;
                }
            }
        }
        prefix_keys += pfx;

        /* Query-wide M-bound budget of the un-enumerated suffix. */
        double suffix_budget = 0.0;
        for (int32_t r = pfx; r < static_cast<int32_t>(keys.size()); ++r) {
            int32_t d = keys[static_cast<size_t>(r)].dim;
            double wn = std::abs(static_cast<double>(
                data[static_cast<size_t>(keys[r].pos)])) * inv_ni;
            suffix_budget += wn * maxw[static_cast<size_t>(d)];
        }

        ++stamp;
        cands.clear();
        const int32_t base_stamp = stamp;
        for (int32_t r = 0; r < pfx; ++r) {
            int32_t d = keys[static_cast<size_t>(r)].dim;
            double wn_i = std::abs(static_cast<double>(
                data[static_cast<size_t>(keys[r].pos)])) * inv_ni;
            int32_t L = off[static_cast<size_t>(d)];
            int32_t R = off[static_cast<size_t>(d) + 1];
            const int32_t *first = post.data() + L;
            const int32_t *last = post.data() + R;
            const int32_t *it = std::upper_bound(first, last, i);
            for (; it != last; ++it) {
                int32_t j = *it;
                ++touches;
                if (mark[static_cast<size_t>(j)] != base_stamp) {
                    mark[static_cast<size_t>(j)] = base_stamp;
                    ub[static_cast<size_t>(j)] = 0.0;
                    cands.push_back(j);
                }
                ub[static_cast<size_t>(j)] += wn_i * maxw[static_cast<size_t>(d)];
            }
        }

        for (int32_t j : cands) {
            ++candidates;
            const double n2j = norm2[static_cast<size_t>(j)];
            if (n2j == 0.0) continue;
            if (bound_env) {
                double upper = ub[static_cast<size_t>(j)] + suffix_budget;
                if (upper < threshold - 1e-12) {
                    ++bound_rejected;
                    continue;
                }
                ++bound_survived;
            }
            double dot = dot_merge(i, j);
            double sim = dot / std::sqrt(n2i * n2j);
            if (sim >= threshold) {
                edges.push_back(cj_edge{i, j, sim});
            }
        }
        if (progress_env && (i % 50000 == 0)) {
            std::fprintf(stderr,
                         "[cj] i=%d/%d candidates=%lld touches=%lld elapsed=%.1fs\n",
                         i, n, (long long)candidates, (long long)touches,
                         seconds_since(t_join0));
        }
    }

    out->join_seconds = seconds_since(t_join0);
    out->candidates = candidates;
    out->touches = touches;
    out->prefix_keys = prefix_keys;
    out->bound_rejected = bound_rejected;
    out->bound_survived = bound_survived;

    if (!edges.empty()) {
        cj_edge *arr = static_cast<cj_edge *>(std::malloc(edges.size() * sizeof(cj_edge)));
        if (!arr) {
            out->error_code = 3;
            std::snprintf(out->error_message, sizeof(out->error_message), "out of memory for edges");
            return 3;
        }
        std::memcpy(arr, edges.data(), edges.size() * sizeof(cj_edge));
        out->edges = arr;
        out->count = static_cast<int64_t>(edges.size());
    }
    out->total_seconds = seconds_since(t_start);
    return 0;
}

int dispatch(const void *indptr, int ptr_dtype, const void *indices, int idx_dtype,
             const void *data, int data_dtype, int64_t n, int64_t nfeat,
             double threshold, cj_result *out) {
    if (ptr_dtype == CJ_DTYPE_INT32 && idx_dtype == CJ_DTYPE_INT32 &&
        data_dtype == CJ_DTYPE_FLOAT64) {
        return run_impl<const int32_t, const int32_t, const double>(
            static_cast<const int32_t *>(indptr), static_cast<const int32_t *>(indices),
            static_cast<const double *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT32 && idx_dtype == CJ_DTYPE_INT32 &&
        data_dtype == CJ_DTYPE_FLOAT32) {
        return run_impl<const int32_t, const int32_t, const float>(
            static_cast<const int32_t *>(indptr), static_cast<const int32_t *>(indices),
            static_cast<const float *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT64 && idx_dtype == CJ_DTYPE_INT32 &&
        data_dtype == CJ_DTYPE_FLOAT64) {
        return run_impl<const int64_t, const int32_t, const double>(
            static_cast<const int64_t *>(indptr), static_cast<const int32_t *>(indices),
            static_cast<const double *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT64 && idx_dtype == CJ_DTYPE_INT32 &&
        data_dtype == CJ_DTYPE_FLOAT32) {
        return run_impl<const int64_t, const int32_t, const float>(
            static_cast<const int64_t *>(indptr), static_cast<const int32_t *>(indices),
            static_cast<const float *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT32 && idx_dtype == CJ_DTYPE_INT64 &&
        data_dtype == CJ_DTYPE_FLOAT64) {
        return run_impl<const int32_t, const int64_t, const double>(
            static_cast<const int32_t *>(indptr), static_cast<const int64_t *>(indices),
            static_cast<const double *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT64 && idx_dtype == CJ_DTYPE_INT64 &&
        data_dtype == CJ_DTYPE_FLOAT64) {
        return run_impl<const int64_t, const int64_t, const double>(
            static_cast<const int64_t *>(indptr), static_cast<const int64_t *>(indices),
            static_cast<const double *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT32 && idx_dtype == CJ_DTYPE_INT64 &&
        data_dtype == CJ_DTYPE_FLOAT32) {
        return run_impl<const int32_t, const int64_t, const float>(
            static_cast<const int32_t *>(indptr), static_cast<const int64_t *>(indices),
            static_cast<const float *>(data), n, nfeat, threshold, out);
    }
    if (ptr_dtype == CJ_DTYPE_INT64 && idx_dtype == CJ_DTYPE_INT64 &&
        data_dtype == CJ_DTYPE_FLOAT32) {
        return run_impl<const int64_t, const int64_t, const float>(
            static_cast<const int64_t *>(indptr), static_cast<const int64_t *>(indices),
            static_cast<const float *>(data), n, nfeat, threshold, out);
    }
    /* Remaining combinations (int64 indices with float32 etc.) fall back to
     * the most common canonical path after the Python adapter canonicalizes
     * arrays; reject explicitly rather than misread memory. */
    if (out) {
        std::memset(out, 0, sizeof(*out));
        out->error_code = 4;
        std::snprintf(out->error_message, sizeof(out->error_message),
                      "unsupported dtype combination ptr=%d idx=%d data=%d",
                      ptr_dtype, idx_dtype, data_dtype);
    }
    return 4;
}

} // namespace

extern "C" int cj_run_csr(const void *indptr, int ptr_dtype,
                          const void *indices, int idx_dtype,
                          const void *data, int data_dtype,
                          int64_t n, int64_t n_features,
                          double threshold, cj_result *out) {
    if (!out) return -1;
    try {
        return dispatch(indptr, ptr_dtype, indices, idx_dtype, data, data_dtype,
                        n, n_features, threshold, out);
    } catch (const std::exception &ex) {
        std::memset(out, 0, sizeof(*out));
        out->error_code = 99;
        std::snprintf(out->error_message, sizeof(out->error_message),
                      "exception: %s", ex.what());
        return 99;
    } catch (...) {
        std::memset(out, 0, sizeof(*out));
        out->error_code = 98;
        std::snprintf(out->error_message, sizeof(out->error_message), "unknown exception");
        return 98;
    }
}

extern "C" void cj_free_result(cj_result *result) {
    if (result && result->edges) {
        std::free(result->edges);
        result->edges = nullptr;
        result->count = 0;
    }
}

extern "C" const char *cj_version(void) {
    return "cosjoin-native 1.0.0";
}
