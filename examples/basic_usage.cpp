#include "gsb/wavelet_index.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
    constexpr unsigned bits = 12;
    std::vector<uint32_t> values = {
        0, 1, 2, 1, 0, 4095, 2, 1, 4095, 0, 3, 2,
    };

    gsb::WaveletIndex index(values, bits);

    const uint32_t zero_count = index.rank_prefix(0, values.size());
    std::printf("rank(0, n) = %u\n", zero_count);

    size_t position = 0;
    const bool selected = index.select(4095, 1, &position);
    std::printf("select(4095, 1) = %s at %zu\n", selected ? "ok" : "fail", position);

    uint32_t fifth_smallest = 0;
    const bool kth_ok = index.range_kth(0, values.size(), 4, &fifth_smallest);
    std::printf("range_kth(0, n, 4) = %u (%s)\n", fifth_smallest,
                kth_ok ? "ok" : "fail");

    const uint32_t rectangle = index.range_value_count(0, values.size(), 0, 2);
    std::printf("count values in [0,2] = %u\n", rectangle);

    std::array<gsb::TopKEntry, 4> top_storage{};
    const size_t top_count = index.range_topk(
        0, values.size(), top_storage.size(), top_storage.data(), top_storage.size());
    std::printf("top-%zu:\n", top_count);
    for (size_t i = 0; i < top_count; ++i) {
        std::printf("  symbol=%u frequency=%u\n", top_storage[i].symbol,
                    top_storage[i].frequency);
    }

    std::printf("footprint ratio = %.4f\n", index.footprint_ratio());
    return 0;
}
