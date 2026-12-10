// Find the first sample row where the optimized engine and the naive
// reference disagree on a dense random scenario.
#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"
#include "ref_engine.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace hfttest;

static std::vector<double> run_direct(const EventColumns &ev, double scale,
                                      int32_t flags) {
    hft::BookEngine<int64_t> engine(scale, flags);
    std::vector<double> out(static_cast<size_t>(ev.n()) * hft::N_COLS, 0.0);
    for (int64_t i = 0; i < ev.n(); ++i) {
        hft::EventView e{};
        e.code = ev.code[i];
        e.order_id = ev.oid[i];
        e.price = ev.price[i];
        e.qty = ev.qty[i];
        e.qty2 = ev.qty2[i];
        engine.handle(e);
        engine.snapshot(out.data() + static_cast<size_t>(i) * hft::N_COLS);
    }
    return out;
}

static std::vector<double> run_ref(const EventColumns &ev, double scale,
                                  int32_t flags) {
    RefEngine ref(scale, flags);
    std::vector<double> out(static_cast<size_t>(ev.n()) * hft::N_COLS, 0.0);
    for (int64_t i = 0; i < ev.n(); ++i) {
        ref.process(ev, i);
        ref.snapshot(out.data() + static_cast<size_t>(i) * hft::N_COLS);
    }
    return out;
}

static const char *names[hft::N_COLS] = {
    "bid_px1", "bid_px2", "bid_px3", "bid_px4", "bid_px5",
    "bid_px6", "bid_px7", "bid_px8", "bid_px9", "bid_px10",
    "bid_sz1", "bid_sz2", "bid_sz3", "bid_sz4", "bid_sz5",
    "bid_sz6", "bid_sz7", "bid_sz8", "bid_sz9", "bid_sz10",
    "ask_px1", "ask_px2", "ask_px3", "ask_px4", "ask_px5",
    "ask_px6", "ask_px7", "ask_px8", "ask_px9", "ask_px10",
    "ask_sz1", "ask_sz2", "ask_sz3", "ask_sz4", "ask_sz5",
    "ask_sz6", "ask_sz7", "ask_sz8", "ask_sz9", "ask_sz10",
    "imb_top10", "micro", "mid", "spread", "imb_best", "vwap"};

int main() {
    const int64_t N = 20000;
    EventColumns ev = generate_day(N, N, 0x123456789abcdef0ULL);
    const double scale = 10000.0;
    auto fast = run_direct(ev, scale, hft::FLAG_ADD_CROSS_MATCH);
    auto slow = run_ref(ev, scale, hft::FLAG_ADD_CROSS_MATCH);

    for (int64_t row = 0; row < N; ++row) {
        double worst = 0.0;
        int worst_col = -1;
        for (int c = 0; c < hft::N_COLS; ++c) {
            double d = std::fabs(fast[row * hft::N_COLS + c] -
                                 slow[row * hft::N_COLS + c]);
            if (d > worst) {
                worst = d;
                worst_col = c;
            }
        }
        if (worst > 1e-12) {
            std::printf("first divergence at row/event %lld col=%s diff=%.6g\n",
                         (long long)row, names[worst_col], worst);
            std::printf("event: code=%u oid=%u price=%d qty=%d q2=%d\n",
                        ev.code[row], ev.oid[row], ev.price[row], ev.qty[row],
                        ev.qty2[row]);
            for (int c = 0; c < hft::N_COLS; ++c) {
                double f = fast[row * hft::N_COLS + c];
                double s = slow[row * hft::N_COLS + c];
                if (std::fabs(f - s) > 1e-12) {
                    std::printf("  %-10s fast=%.17g ref=%.17g\n", names[c], f,
                                s);
                }
            }
            // Also show previous row divergence status.
            if (row > 0) {
                double pw = 0;
                for (int c = 0; c < hft::N_COLS; ++c)
                    pw = std::max(pw, std::fabs(fast[(row - 1) * hft::N_COLS + c] -
                                                 slow[(row - 1) * hft::N_COLS + c]));
                std::printf("prev row worst diff=%.3e\n", pw);
            }
            return 1;
        }
    }
    std::printf("no divergence in first %lld rows\n", (long long)N);
    return 0;
}
