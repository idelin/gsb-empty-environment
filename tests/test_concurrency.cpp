#include <atomic>
#include <thread>
#include <vector>

#include "mcbin/store.h"
#include "test_util.h"

using namespace mcbin;
using namespace mctest;

namespace {

// Many writers contend on one key via optimistic CAS: exactly one writer per
// version can win, and the final value must be coherent.
void test_concurrent_cas_writers() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    store.mutate(Mutation::Set, "hot", "0", 0, 0, 0, cas);

    constexpr int kThreads = 8;
    constexpr int kAttempts = 200;
    std::atomic<int> successes{0};
    std::atomic<int> conflicts{0};
    std::atomic<int> unexpected{0};

    auto worker = [&](int worker_id) {
        for (int attempt = 0; attempt < kAttempts; ++attempt) {
            ItemView item;
            if (store.get("hot", item) != StoreError::Ok) continue;
            std::string next =
                std::to_string(worker_id) + ":" + std::to_string(attempt);
            uint64_t new_cas = 0;
            StoreError error = store.mutate(Mutation::Set, "hot", next, 0, 0,
                                            item.cas, new_cas);
            if (error == StoreError::Ok) {
                successes.fetch_add(1);
            } else {
                if (error != StoreError::CasMismatch) unexpected.fetch_add(1);
                conflicts.fetch_add(1);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) threads.emplace_back(worker, t);
    for (auto& thread : threads) thread.join();

    CHECK_EQ(successes.load() + conflicts.load(), kThreads * kAttempts);
    CHECK_EQ(unexpected.load(), 0);
    CHECK(successes.load() > 0);
    CHECK(conflicts.load() > 0); // contention definitely produced conflicts

    ItemView final_item;
    CHECK(store.get("hot", final_item) == StoreError::Ok);
    CHECK(final_item.cas != 0);

    // CAS sequence strictly advances: minted values never repeat.
    CHECK(final_item.cas >= static_cast<uint64_t>(successes.load()));
}

// Concurrent increments and CAS writes must never corrupt stored state.
void test_concurrent_mixed_workload() {
    ManualClock clock(0);
    Store store(clock);
    uint64_t cas = 0;
    store.mutate(Mutation::Set, "counter", "0", 0, 0, 0, cas);

    constexpr int kThreads = 6;
    constexpr int kOps = 500;
    std::atomic<int> arith_ok{0};

    auto worker = [&](bool counter_worker) {
        for (int i = 0; i < kOps; ++i) {
            if (counter_worker) {
                uint64_t value = 0;
                uint64_t new_cas = 0;
                if (store.arithmetic("counter", true, 1, 0, 0, 0, value,
                                     new_cas) == StoreError::Ok) {
                    arith_ok.fetch_add(1);
                }
            } else {
                uint64_t ignored = 0;
                store.mutate(Mutation::Set, "scratch", std::to_string(i), 0, 0, 0,
                             ignored);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) threads.emplace_back(worker, t % 2 == 0);
    for (auto& thread : threads) thread.join();

    ItemView item;
    CHECK(store.get("counter", item) == StoreError::Ok);
    uint64_t final_value = 0;
    for (char c : item.value) {
        CHECK(c >= '0' && c <= '9');
        final_value = final_value * 10 + static_cast<uint64_t>(c - '0');
    }
    CHECK_EQ(final_value, static_cast<uint64_t>(arith_ok.load()));
}

} // namespace

int main() {
    test_concurrent_cas_writers();
    test_concurrent_mixed_workload();
    return mctest::report("concurrency");
}
