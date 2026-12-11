#include "signal_monitor.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

using signal_monitor::RangeSignalEngine;
using signal_monitor::sum_type;
using i64 = std::int64_t;

namespace {

bool same(sum_type a, sum_type b) { return a == b; }

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void randomized_against_bruteforce() {
    std::mt19937_64 rng(0x5eed1234ULL);
    for (int test = 0; test < 120; ++test) {
        int n = 1 + static_cast<int>(rng() % 180);
        std::vector<i64> a(n), history(n);
        for (i64& value : a) value = static_cast<i64>(rng() % 4001) - 2000;
        history = a;
        RangeSignalEngine engine(a);
        for (int step = 0; step < 1800; ++step) {
            int op = static_cast<int>(rng() % 5);
            int l = static_cast<int>(rng() % n);
            int r = l + 1 + static_cast<int>(rng() % (n - l));
            i64 x = static_cast<i64>(rng() % 2001) - 1000;
            if (op == 0) {
                engine.range_add(l, r, x);
                for (int i = l; i < r; ++i) a[i] += x;
            } else if (op == 1) {
                engine.range_chmin(l, r, x);
                for (int i = l; i < r; ++i) a[i] = std::min(a[i], x);
            } else if (op == 2) {
                engine.range_chmax(l, r, x);
                for (int i = l; i < r; ++i) a[i] = std::max(a[i], x);
            } else if (op == 3) {
                int ql = static_cast<int>(rng() % n);
                int qr = ql + 1 + static_cast<int>(rng() % (n - ql));
                sum_type expected = 0;
                for (int i = ql; i < qr; ++i) expected += a[i];
                require(same(engine.range_sum(ql, qr), expected), "sum mismatch");
            } else {
                int ql = static_cast<int>(rng() % n);
                int qr = ql + 1 + static_cast<int>(rng() % (n - ql));
                i64 expected = std::numeric_limits<i64>::min();
                for (int i = ql; i < qr; ++i) expected = std::max(expected, history[i]);
                require(engine.range_historical_max(ql, qr) == expected, "history mismatch");
            }
            for (int i = l; i < r; ++i) history[i] = std::max(history[i], a[i]);
        }

        std::vector<i64> snapshot = engine.snapshot();
        require(snapshot == a, "snapshot mismatch");
    }
}

void validation_and_wide_sum() {
    RangeSignalEngine engine(std::vector<i64>{1, 2, 3, 4});
    bool threw = false;
    try {
        (void)engine.range_sum(-1, 2);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    require(threw, "negative index was not rejected");

    threw = false;
    try {
        engine.range_add(2, 1, 5);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    require(threw, "reversed range was not rejected");

    threw = false;
    try {
        engine.range_chmin(0, 5, 0);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    require(threw, "past-the-end range was not rejected");

    const i64 huge = std::numeric_limits<i64>::max() - 3;
    RangeSignalEngine wide(std::vector<i64>{huge, huge, huge, huge});
    require(wide.range_sum(0, 4) == static_cast<sum_type>(huge) * 4, "128-bit sum overflow");
    require(signal_monitor::to_string(wide.range_sum(0, 4)) == "36893488147419103216",
            "128-bit decimal conversion");
}

}  // namespace

int main() {
    std::cout << "randomized\n";
    randomized_against_bruteforce();
    std::cout << "validation\n";
    validation_and_wide_sum();
    std::cout << "signal_monitor tests passed\n";
    return 0;
}
