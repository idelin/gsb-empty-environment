// Differential tests: optimized BookEngine vs naive RefEngine, plus the
// compiled dylib ABI via dlopen.
#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"
#include "ref_engine.hpp"

#include <dlfcn.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace hfttest;

static int g_failures = 0;

static void check(bool cond, const std::string &msg) {
    if (!cond) {
        std::printf("  FAIL: %s\n", msg.c_str());
        ++g_failures;
    }
}

static double max_row_diff(const std::vector<double> &a,
                           const std::vector<double> &b, int ncols) {
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        double d = std::fabs(a[i] - b[i]);
        if (d > worst) worst = d;
    }
    (void)ncols;
    return worst;
}

// Run the direct template engine and return the flat output matrix.
static std::vector<double> run_direct(const EventColumns &ev, double scale,
                                      int32_t flags) {
    hft::BookEngine<int64_t> engine(scale, flags);
    std::vector<double> out(static_cast<size_t>(ev.samples.size()) *
                             hft::N_COLS,
                             0.0);
    int64_t cursor = 0;
    for (int64_t i = 0; i < ev.n(); ++i) {
        hft::EventView e{};
        e.code = ev.code[static_cast<size_t>(i)];
        e.order_id = ev.oid[static_cast<size_t>(i)];
        e.price = ev.price[static_cast<size_t>(i)];
        e.qty = ev.qty[static_cast<size_t>(i)];
        e.qty2 = ev.qty2[static_cast<size_t>(i)];
        engine.handle(e);
        while (cursor < static_cast<int64_t>(ev.samples.size()) &&
               ev.samples[static_cast<size_t>(cursor)] == i) {
            engine.snapshot(out.data() +
                             static_cast<size_t>(cursor) * hft::N_COLS);
            ++cursor;
        }
    }
    return out;
}

static std::vector<double> run_ref(const EventColumns &ev, double scale,
                                   int32_t flags) {
    RefEngine ref(scale, flags);
    std::vector<double> out(static_cast<size_t>(ev.samples.size()) *
                             hft::N_COLS,
                             0.0);
    int64_t cursor = 0;
    for (int64_t i = 0; i < ev.n(); ++i) {
        ref.process(ev, i);
        while (cursor < static_cast<int64_t>(ev.samples.size()) &&
               ev.samples[static_cast<size_t>(cursor)] == i) {
            ref.snapshot(out.data() +
                         static_cast<size_t>(cursor) * hft::N_COLS);
            ++cursor;
        }
    }
    return out;
}

using ReplayNarrowFn = int (*)(const uint8_t *, int64_t, const uint32_t *,
                               int64_t, const int32_t *, int64_t,
                               const int32_t *, int64_t, const int32_t *,
                               int64_t, int64_t, const int64_t *, int64_t,
                               int64_t, double *, int64_t, double, int32_t);

static std::vector<double> run_abi_narrow(void *handle,
                                          const EventColumns &ev,
                                          double scale, int32_t flags) {
    auto fn = reinterpret_cast<ReplayNarrowFn>(dlsym(handle, "hft_replay_narrow"));
    check(fn != nullptr, "dlsym hft_replay_narrow");
    std::vector<double> out(static_cast<size_t>(ev.samples.size()) *
                             hft::N_COLS,
                             0.0);
    int rc = fn(ev.code.data(), /*code_stride=*/1, ev.oid.data(), 4,
                ev.price.data(), 4, ev.qty.data(), 4, ev.qty2.data(), 4,
                ev.n(), ev.samples.data(), 8,
                static_cast<int64_t>(ev.samples.size()), out.data(),
                hft::N_COLS, scale, flags);
    check(rc == 0, "ABI narrow returns 0");
    return out;
}

static double col(const std::vector<double> &out, int row, int c) {
    return out[static_cast<size_t>(row) * hft::N_COLS + c];
}

static void test_edge_scenario(void *dylib) {
    std::printf("[1] handcrafted edge scenario\n");
    EventColumns ev = make_edge_scenario();
    const double scale = 10000.0;
    for (int32_t flags : {static_cast<int32_t>(hft::FLAG_ADD_CROSS_MATCH),
                          int32_t{0}}) {
        std::vector<double> fast = run_direct(ev, scale, flags);
        std::vector<double> slow = run_ref(ev, scale, flags);
        double diff = max_row_diff(fast, slow, hft::N_COLS);
        std::printf("  flags=%d rows=%zu max_abs_diff=%.3e\n", flags,
                    ev.samples.size(), diff);
        check(diff <= 1e-12, "edge direct-vs-ref within 1e-12");

        if (dylib && flags == hft::FLAG_ADD_CROSS_MATCH) {
            std::vector<double> abi = run_abi_narrow(dylib, ev, scale, flags);
            double adiff = max_row_diff(abi, fast, hft::N_COLS);
            std::printf("  abi-vs-direct max_abs_diff=%.3e\n", adiff);
            check(adiff == 0.0, "ABI output bit-identical to direct engine");
        }
    }

    // Semantic spot checks on the default (cross-match) run, row = event idx.
    std::vector<double> out = run_direct(ev, scale, hft::FLAG_ADD_CROSS_MATCH);
    const double tol = 1e-12;
    check(std::fabs(col(out, 5, hft::BID_PX0) - 100.0) < tol, "row5 bid1 px");
    check(std::fabs(col(out, 5, hft::BID_SZ0) - 300.0) < tol, "row5 bid1 sz");
    check(std::fabs(col(out, 5, hft::BID_PX0 + 1) - 99.9990) < tol,
          "row5 bid2 px");
    check(std::fabs(col(out, 5, hft::BID_SZ0 + 1) - 50.0) < tol,
          "row5 bid2 sz");
    check(std::fabs(col(out, 5, hft::ASK_PX0) - 100.0010) < tol, "row5 ask1 px");
    check(std::fabs(col(out, 5, hft::ASK_SZ0) - 200.0) < tol, "row5 ask1 sz");
    check(std::fabs(col(out, 5, hft::ASK_PX0 + 1) - 100.0020) < tol,
          "row5 ask2 px");
    check(std::fabs(col(out, 5, hft::ASK_SZ0 + 1) - 70.0) < tol,
          "row5 ask2 sz");
    check(std::fabs(col(out, 5, hft::IMB_TOP10) - (80.0 / 620.0)) < tol,
          "row5 imbalance");
    check(std::fabs(col(out, 5, hft::MICROPRICE) - 100.0006) < 1e-10,
          "row5 microprice");

    check(std::fabs(col(out, 7, hft::BID_SZ0) - 60.0) < tol,
          "row7 partial+overflow cancel leaves 60");
    check(std::fabs(col(out, 7, hft::BID_SZ0 + 1) - 50.0) < tol,
          "row7 bid2 untouched");

    check(std::fabs(col(out, 10, hft::ASK_PX0) - 100.0020) < tol,
          "row10 trade stops at price limit");
    check(std::fabs(col(out, 10, hft::ASK_SZ0) - 70.0) < tol,
          "row10 ask best is id6");
    check(std::fabs(col(out, 10, hft::VWAP) - 100.001) < 1e-12,
          "row10 vwap");

    check(std::fabs(col(out, 11, hft::BID_PX0) - 100.0020) < tol,
          "row11 crossing add matches touch ask");
    check(std::fabs(col(out, 11, hft::BID_SZ0) - 230.0) < tol,
          "row11 remainder 230");
    check(col(out, 11, hft::ASK_SZ0) == 0.0, "row11 ask book empty");

    check(std::fabs(col(out, 12, hft::BID_SZ0) - 130.0) < tol,
          "row12 crossing ask fills 100");
    check(std::fabs(col(out, 13, hft::BID_PX0) - 100.0005) < tol,
          "row13 modify re-prices");
    check(std::fabs(col(out, 13, hft::BID_SZ0) - 80.0) < tol,
          "row13 modify qty");
    // After cancelling modified id7, early bids id1 (rem 60 @1000000) and
    // id3 (50 @999990) still rest; the ask side is empty.
    check(std::fabs(col(out, 14, hft::BID_PX0) - 100.0) < tol,
          "row14 surviving bid1 price");
    check(std::fabs(col(out, 14, hft::BID_SZ0) - 60.0) < tol,
          "row14 surviving bid1 size (id1 remainder)");
    check(std::fabs(col(out, 14, hft::BID_PX0 + 1) - 99.9990) < tol,
          "row14 bid2 is id3");
    check(std::fabs(col(out, 14, hft::BID_SZ0 + 1) - 50.0) < tol,
          "row14 bid2 size");
    check(col(out, 14, hft::ASK_SZ0) == 0.0, "row14 ask side empty");
    check(std::fabs(col(out, 14, hft::IMB_TOP10) - 1.0) < tol,
          "row14 imbalance with one-sided book");
    check(std::fabs(col(out, 14, hft::MICROPRICE) - 100.0) < tol,
          "row14 micro falls back to best bid");
    check(std::fabs(col(out, 19, hft::BID_PX0) - 100.0) < tol,
          "row19 final bid price");
    // The sell trade trimmed id1 to 10; after id9 is removed the @1000000
    // level holds id1 (10) + id10 (35). The unknown modify is ignored.
    check(std::fabs(col(out, 19, hft::BID_SZ0) - 45.0) < tol,
          "row19 aggregated bid1 size 10+35");

    // After the cleanup cancels the last orders, the final row is a fully
    // empty book: every level and every ratio feature must be zero/finite.
    const int last = static_cast<int>(ev.samples.size()) - 1;
    bool all_levels_zero = true;
    for (int c = 0; c < hft::N_COLS; ++c) {
        if (c == hft::VWAP) continue; // cumulative trade history persists
        if (std::fabs(col(out, last, c)) > 0.0) all_levels_zero = false;
    }
    check(all_levels_zero, "final row all book/derived features zero");
    check(std::isfinite(col(out, last, hft::VWAP)), "final vwap finite");
}

static void test_random_medium(void *dylib) {
    std::printf("[2] random medium differential (200k events, every sample)\n");
    EventColumns ev = generate_day(200'000, 200'000, 0x123456789abcdef0ULL);
    const double scale = 10000.0;
    std::vector<double> fast = run_direct(ev, scale, hft::FLAG_ADD_CROSS_MATCH);
    std::vector<double> slow = run_ref(ev, scale, hft::FLAG_ADD_CROSS_MATCH);
    double diff = max_row_diff(fast, slow, hft::N_COLS);
    std::printf("  rows=%zu max_abs_diff=%.3e\n", ev.samples.size(), diff);
    check(diff <= 1e-12, "medium direct-vs-ref within 1e-12");
    if (dylib) {
        std::vector<double> abi =
            run_abi_narrow(dylib, ev, scale, hft::FLAG_ADD_CROSS_MATCH);
        double adiff = max_row_diff(abi, fast, hft::N_COLS);
        std::printf("  abi-vs-direct max_abs_diff=%.3e\n", adiff);
        check(adiff == 0.0, "medium ABI bit-identical");
    }
}

static void test_full_day(void) {
    std::printf("[3] full 10M-day differential (2000 samples)\n");
    EventColumns ev = generate_day(10'000'000, 2000);
    const double scale = 10000.0;
    auto t0 = std::chrono::steady_clock::now();
    std::vector<double> fast = run_direct(ev, scale, hft::FLAG_ADD_CROSS_MATCH);
    auto t1 = std::chrono::steady_clock::now();
    std::vector<double> slow = run_ref(ev, scale, hft::FLAG_ADD_CROSS_MATCH);
    auto t2 = std::chrono::steady_clock::now();
    double diff = max_row_diff(fast, slow, hft::N_COLS);
    double fast_ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count();
    double ref_ms =
        std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::printf("  max_abs_diff=%.3e  fast=%.1f ms  ref=%.1f ms\n", diff,
                fast_ms, ref_ms);
    check(diff <= 1e-12, "full-day direct-vs-ref within 1e-12");
}

int main(int argc, char **argv) {
    const char *dylib_path =
        argc > 1 ? argv[1] : "hftbook/libhftbook.dylib";
    void *dylib = dlopen(dylib_path, RTLD_NOW | RTLD_LOCAL);
    if (!dylib) {
        std::printf("note: could not dlopen %s: %s\n", dylib_path, dlerror());
    } else {
        std::printf("loaded ABI dylib: %s\n", dylib_path);
    }

    test_edge_scenario(dylib);
    test_random_medium(dylib);
    if (argc > 2 && std::string(argv[2]) == "full") test_full_day();
    else std::printf("[3] full-day skipped (pass 'full' as second arg)\n");

    std::printf(g_failures == 0 ? "\nALL DIFF TESTS PASSED\n"
                                : "\n%d CHECK(S) FAILED\n",
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
