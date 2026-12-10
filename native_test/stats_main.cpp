#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"
#include <cstdio>

using namespace hfttest;

int main() {
    EventColumns ev = generate_day(10'000'000, 2000);
    hft::BookEngine<int64_t> eng(10000.0, hft::FLAG_ADD_CROSS_MATCH);
    std::vector<double> out(2000 * hft::N_COLS);
    int64_t cursor = 0;
    for (int64_t i = 0; i < ev.n(); ++i) {
        hft::EventView e{};
        e.code = ev.code[i];
        e.order_id = ev.oid[i];
        e.price = ev.price[i];
        e.qty = ev.qty[i];
        e.qty2 = ev.qty2[i];
        eng.handle(e);
        while (cursor < 2000 && ev.samples[cursor] == i) {
            eng.snapshot(out.data() + cursor * hft::N_COLS);
            ++cursor;
        }
    }
    std::printf("oid_map size=%zu cap=%zu (%.1f MB keys+vals)\n",
                eng.oid_map_size(), eng.oid_map_capacity(),
                eng.oid_map_capacity() * 12.0 / 1e6);
    std::printf("order slots high-water=%zu (%.1f MB Order + oid)\n",
                eng.order_slots(), eng.order_slots() * 32.0 / 1e6);
    std::printf("level slots bid=%zu ask=%zu\n", eng.level_slots(0),
                eng.level_slots(1));
    return 0;
}
