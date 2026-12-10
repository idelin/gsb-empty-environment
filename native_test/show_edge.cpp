#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"
#include <cstdio>
#include <vector>

using namespace hfttest;

int main() {
    EventColumns ev = make_edge_scenario();
    hft::BookEngine<int64_t> eng(10000.0, hft::FLAG_ADD_CROSS_MATCH);
    std::vector<double> row(hft::N_COLS);
    for (int64_t i = 0; i < ev.n(); ++i) {
        hft::EventView e{};
        e.code = ev.code[i];
        e.order_id = ev.oid[i];
        e.price = ev.price[i];
        e.qty = ev.qty[i];
        e.qty2 = ev.qty2[i];
        eng.handle(e);
        eng.snapshot(row.data());
        if (i == 14 || i == 19 || i == ev.n() - 1) {
            std::printf("=== row %lld (event code=%u oid=%u px=%d q=%d) ===\n",
                        (long long)i, ev.code[i], ev.oid[i], ev.price[i],
                        ev.qty[i]);
            for (int c = 0; c < hft::N_COLS; ++c) {
                if (row[c] != 0.0)
                    std::printf("  col %2d = %.17g\n", c, row[c]);
            }
        }
    }
    return 0;
}
