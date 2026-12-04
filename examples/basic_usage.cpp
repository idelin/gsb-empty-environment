// Minimal embeddable usage sketch: a 3-frame (3 x 4 KiB) buffer pool driven
// by an explicit millisecond clock. It demonstrates CRP burst merging,
// LRU-K victim selection, RIP promotion and eviction write-back.

#include "lru_k/lru_k.hpp"

#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

struct Page {
    int page_id = 0;
    std::string data;
};

void print_history(const lru_k::LruKCache<int, Page>& cache, int key) {
    const std::vector<lru_k::Time>* history = cache.history(key);
    std::printf("    HIST(page %d) = [", key);
    if (history != nullptr) {
        for (std::size_t i = 0; i < history->size(); ++i) {
            if (i != 0U) {
                std::printf(", ");
            }
            std::printf("%llu", static_cast<unsigned long long>((*history)[i]));
        }
    }
    std::printf("], LAST=%llu\n",
                static_cast<unsigned long long>(cache.last_access(key)));
}

}  // namespace

int main() {
    constexpr lru_k::Weight kPageBytes = 4096;

    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 10;
    config.rip_ms = 200;
    config.capacity_bytes = 3 * kPageBytes;
    config.max_retained_history = 1024;

    lru_k::LruKCache<int, Page> cache(config);
    cache.set_eviction_callback(
        [](const int& key, Page&& page, lru_k::Weight weight, lru_k::Time now) {
            std::printf("  [evict] page %d at t=%llu (%llu bytes, payload=%zu) "
                        "-> write back to disk\n",
                        key, static_cast<unsigned long long>(now),
                        static_cast<unsigned long long>(weight), page.data.size());
        });

    auto load = [&](int page_id, lru_k::Time now) {
        Page page;
        page.page_id = page_id;
        page.data.assign(static_cast<std::size_t>(kPageBytes),
                         static_cast<char>('A' + (page_id % 26)));
        const bool accepted = cache.put(page_id, std::move(page), kPageBytes, now);
        std::printf("[load]  page %d at t=%llu accepted=%d resident=%zu used=%llu\n",
                    page_id, static_cast<unsigned long long>(now),
                    accepted ? 1 : 0, cache.size(),
                    static_cast<unsigned long long>(cache.used_bytes()));
    };
    auto read = [&](int page_id, lru_k::Time now) {
        Page* page = cache.touch(page_id, now);
        std::printf("[read]  page %d at t=%llu hit=%d\n", page_id,
                    static_cast<unsigned long long>(now), page != nullptr ? 1 : 0);
    };

    std::printf("== hot page 1: five reads inside one millisecond ==\n");
    load(1, 1000);
    for (int i = 0; i < 5; ++i) {
        read(1, 1000);  // same millisecond: one correlated burst
    }
    print_history(cache, 1);  // HIST stays [1000, 0]
    read(1, 1030);            // gap > CRP: new independent reference
    print_history(cache, 1);  // HIST becomes [1030, 1000]

    std::printf("== page 2: short burst, scan pressure evicts it ==\n");
    load(2, 1040);
    for (int i = 0; i < 3; ++i) {
        read(2, 1040);
    }
    load(10, 1100);
    load(11, 1200);  // pressure: zero-class page 2 (oldest HIST[0]) evicted
    load(12, 1300);  // scan page 10 churns out next

    std::printf("== page 2 revisited at t=1350, inside RIP (deadline 1400) ==\n");
    load(2, 1350);  // promotion reuses HIST: [1350, 1040]
    print_history(cache, 2);
    load(13, 1400);  // more scan pressure churns zero-class scan pages

    std::printf("== RIP demon purge at t=1600 ==\n");
    const std::size_t purged = cache.purge_expired(1600);
    std::printf("  purged=%zu retained=%zu tracked=%zu\n", purged,
                cache.retained_count(), cache.tracked_count());

    std::printf("== final resident pages ==\n");
    for (int key : cache.resident_keys()) {
        std::printf("  resident page %d\n", key);
    }
    std::printf("== stats: merges=%llu advances=%llu evictions=%llu "
                "promotions=%llu ==\n",
                static_cast<unsigned long long>(cache.stats().correlated_merges),
                static_cast<unsigned long long>(cache.stats().independent_advances),
                static_cast<unsigned long long>(cache.stats().evictions),
                static_cast<unsigned long long>(cache.stats().promotions));
    return 0;
}
