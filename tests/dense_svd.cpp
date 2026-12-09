#include "sparse_rank.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    for (int64_t n : {2, 13, 50, 130, 300}) {
        gsb::rank::Matrix m;
        m.rows = n;
        m.cols = n;
        for (int64_t i = 0; i < n; ++i) m.add(i, i, 1.0);
        auto r = gsb::rank::diagnose(m, 1e-12);
        std::printf("identity %lld -> struct=%lld num=%lld\n", (long long)n,
                    (long long)r.structural_rank, (long long)r.numerical_rank);
    }
    for (int64_t n : {13, 26, 130}) {
        gsb::rank::Matrix m;
        m.rows = n;
        m.cols = n;
        int64_t bs = 13;
        for (int64_t r0 = 0; r0 < n; ++r0) {
            int64_t base = (r0 / bs) * bs;
            for (int64_t c = base; c < std::min(n, base + bs); ++c) {
                double v = std::sin(0.1 + (double)(r0 * 17 + c * 31));
                m.add(r0, c, v == 0.0 ? 1.0 : v);
            }
        }
        auto r = gsb::rank::diagnose(m, 1e-12);
        std::printf("blocks %lld -> struct=%lld num=%lld\n", (long long)n,
                    (long long)r.structural_rank, (long long)r.numerical_rank);
    }
    {
        std::uint64_t state = 0x9e3779b97f4a7c15ULL;
        auto next_u64 = [&]() {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return state;
        };
        auto next_unit = [&]() {
            return static_cast<double>(next_u64() >> 11) *
                   (1.0 / 9007199254740992.0);
        };
        gsb::rank::Matrix m;
        m.rows = 13;
        m.cols = 13;
        for (int64_t r = 0; r < 13; ++r) {
            for (int64_t c = 0; c < 13; ++c) {
                m.add(r, c, next_unit() < 0.5 ? -1.0 : 1.0);
            }
        }
        auto r = gsb::rank::diagnose(m, 1e-12);
        std::printf("rng block 13 -> struct=%lld num=%lld\n",
                    (long long)r.structural_rank,
                    (long long)r.numerical_rank);
        gsb::rank::Matrix big;
        big.rows = 130;
        big.cols = 130;
        for (int64_t b = 0; b < 10; ++b) {
            for (int64_t r = 0; r < 13; ++r) {
                for (int64_t c = 0; c < 13; ++c) {
                    std::uint64_t s = state;
                    s ^= s << 13;
                    s ^= s >> 7;
                    s ^= s << 17;
                    state = s;
                    double v = static_cast<double>(s >> 11) *
                               (1.0 / 9007199254740992.0);
                    big.add(b * 13 + r, b * 13 + c,
                            v < 0.5 ? -1.0 : 1.0);
                }
            }
        }
        auto rb = gsb::rank::diagnose(big, 1e-12);
        std::printf("rng blocks10 -> struct=%lld num=%lld\n",
                    (long long)rb.structural_rank,
                    (long long)rb.numerical_rank);
    }
    return 0;
}
