#include "extsort/block_store.hpp"
#include "extsort/sorter.hpp"
#include "extsort/source_sink.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <string>

// Minimal end-to-end demonstration: stream 100k random variable-length
// records through a 64 KiB memory budget using real temporary files.
int main() {
    using namespace extsort;

    constexpr std::size_t kCount = 100000;
    std::mt19937_64 rng(42);
    std::uniform_int_distribution<int> key_dist(0, 999);
    std::uniform_int_distribution<std::int64_t> val_dist(1, 100);

    std::size_t index = 0;
    CallbackSource source([&](Record& out) {
        if (index >= kCount) return false;
        out.key = "key-" + std::to_string(key_dist(rng));
        out.value = encode_i64(val_dist(rng));
        index++;
        return true;
    });

    TempFileBlockStore store;
    SortConfig cfg;
    cfg.memory_budget = 64 * 1024;
    cfg.page_size = 4096;
    cfg.aggregate = Aggregate::Sum;
    cfg.top_n = 10;

    std::size_t emitted = 0;
    CallbackSink sink([&](const Record& r) {
        std::cout << r.key << '\t' << decode_i64(r.value) << '\n';
        ++emitted;
        return true;
    });

    ExternalSorter sorter(store, cfg);
    SortStats stats;
    sorter.sort(source, sink, &stats);

    std::cerr << "records in   : " << stats.records_in << '\n'
              << "initial runs : " << stats.initial_runs << '\n'
              << "merge rounds : " << stats.merge_rounds << '\n'
              << "fan-in       : " << stats.merge_fan_in << '\n'
              << "records out  : " << emitted << '\n'
              << "peak engine  : " << stats.peak_engine_bytes << " bytes\n";
    return 0;
}
