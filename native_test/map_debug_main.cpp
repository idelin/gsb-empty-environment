#include "../hftbook/native/hft_core.hpp"
#include "gen.hpp"

#include <cstdio>

using namespace hfttest;

int main() {
    const int64_t N = 20000;
    EventColumns ev = generate_day(N, N, 0x123456789abcdef0ULL);
    hft::BookEngine<int64_t> engine(10000.0, hft::FLAG_ADD_CROSS_MATCH);
    char err[512];
    for (int64_t i = 0; i < N; ++i) {
        hft::EventView e{};
        e.code = ev.code[i];
        e.order_id = ev.oid[i];
        e.price = ev.price[i];
        e.qty = ev.qty[i];
        e.qty2 = ev.qty2[i];
        engine.handle(e);
        if (i >= 6090 && i <= 6110) {
            std::printf("i=%lld code=%u oid=%u slot2456=%d mapSize=%zu cap=%zu\n",
                        (long long)i, ev.code[i], ev.oid[i],
                        engine.debug_oid_slot(2456), engine.oid_map_size(),
                        engine.oid_map_capacity());
        }
        if (!engine.debug_validate_oid_map(err, sizeof(err))) {
            std::printf("MAP INVARIANT BROKEN after event %lld: %s\n",
                        (long long)i, err);
            std::printf("event: code=%u oid=%u price=%d qty=%d q2=%d\n",
                        ev.code[i], ev.oid[i], ev.price[i], ev.qty[i],
                        ev.qty2[i]);
            return 1;
        }
    }
    std::printf("map invariants OK for %lld events\n", (long long)N);
    return 0;
}
