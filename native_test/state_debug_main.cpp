// Step both engines event-by-event and compare full book dumps to locate the
// first state divergence.
#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"
#include "ref_engine.hpp"

#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

using namespace hfttest;
using Dump =
    std::vector<std::tuple<int, int64_t, int64_t, std::vector<uint64_t>>>;

static std::string qstr(const std::vector<uint64_t> &q) {
    std::string s = "[";
    for (size_t i = 0; i < q.size(); ++i) {
        if (i) s += ",";
        s += std::to_string(q[i]);
    }
    s += "]";
    return s;
}

int main() {
    const int64_t N = 20000;
    EventColumns ev = generate_day(N, N, 0x123456789abcdef0ULL);
    const double scale = 10000.0;
    const int32_t flags = hft::FLAG_ADD_CROSS_MATCH;
    hft::BookEngine<int64_t> fast(scale, flags);
    RefEngine slow(scale, flags);

    Dump df, ds;
    for (int64_t i = 0; i < N; ++i) {
        hft::EventView e{};
        e.code = ev.code[i];
        e.order_id = ev.oid[i];
        e.price = ev.price[i];
        e.qty = ev.qty[i];
        e.qty2 = ev.qty2[i];
        fast.handle(e);
        slow.process(ev, i);
        fast.debug_dump(df);
        slow.debug_dump(ds);
        if (df != ds) {
            std::printf("first STATE divergence after event %lld\n",
                        (long long)i);
            std::printf("event: code=%u oid=%u price=%d qty=%d q2=%d\n",
                        ev.code[i], ev.oid[i], ev.price[i], ev.qty[i],
                        ev.qty2[i]);
            std::printf("dump sizes fast=%zu ref=%zu\n", df.size(), ds.size());
            size_t m = std::min(df.size(), ds.size());
            for (size_t k = 0; k < m; ++k) {
                const auto &[fs, fp, fz, fq] = df[k];
                const auto &[rs, rp, rz, rq] = ds[k];
                if (std::make_tuple(fs, fp, fz, fq) !=
                    std::make_tuple(rs, rp, rz, rq)) {
                    std::printf("first differing level index %zu:\n", k);
                    std::printf("  fast side=%d px=%lld size=%lld q=%s\n", fs,
                                (long long)fp, (long long)fz, qstr(fq).c_str());
                    std::printf("  ref  side=%d px=%lld size=%lld q=%s\n", rs,
                                (long long)rp, (long long)rz, qstr(rq).c_str());
                    break;
                }
            }
            if (df.size() != ds.size()) {
                std::printf("level count differs; extra fast/ref tails\n");
            }
            // Print previous event for context.
            if (i > 0) {
                std::printf("prev event: code=%u oid=%u price=%d qty=%d q2=%d\n",
                            ev.code[i - 1], ev.oid[i - 1], ev.price[i - 1],
                            ev.qty[i - 1], ev.qty2[i - 1]);
            }
            return 1;
        }
    }
    std::printf("full dumps identical for %lld events\n", (long long)N);
    return 0;
}
