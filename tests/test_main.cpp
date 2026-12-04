#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <random>
#include <set>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "xlog/ail.hpp"
#include "xlog/cil.hpp"
#include "xlog/circular_log.hpp"
#include "xlog/log_manager.hpp"
#include "xlog/record.hpp"

namespace {

std::atomic<int> g_failures{0};
std::atomic<int> g_checks{0};

#define CHECK(cond)                                                    \
    do {                                                               \
        g_checks.fetch_add(1, std::memory_order_relaxed);              \
        if (!(cond)) {                                                 \
            g_failures.fetch_add(1, std::memory_order_relaxed);        \
            std::cerr << "CHECK failed: " #cond " at " << __FILE__     \
                      << ":" << __LINE__ << std::endl;                \
        }                                                              \
    } while (0)

std::vector<std::uint8_t> makePayload(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<std::uint8_t>(seed + static_cast<int>(i) * 7);
    }
    return data;
}

void testCilMergeAccounting() {
    xlog::CommittedItemList cil(1024);

    auto r1 = cil.commit(7, makePayload(100, 1));
    CHECK(!r1.merged);
    CHECK(r1.reservation_delta == static_cast<std::int64_t>(100));
    CHECK(r1.context_reserved_bytes == 100);

    auto r2 = cil.commit(7, makePayload(140, 2));
    CHECK(r2.merged);
    CHECK(r2.reservation_delta == static_cast<std::int64_t>(40));
    CHECK(r2.context_reserved_bytes == 140);
    CHECK(cil.liveContext()->items.size() == 1);
    CHECK(cil.liveContext()->total_payload_bytes == 140);

    auto r3 = cil.commit(7, makePayload(60, 3));
    CHECK(r3.merged);
    CHECK(r3.reservation_delta == static_cast<std::int64_t>(-80));
    CHECK(r3.context_reserved_bytes == 60);
    CHECK(cil.liveContext()->items.size() == 1);

    cil.commit(9, makePayload(50, 4));
    CHECK(cil.liveContext()->items.size() == 2);
    CHECK(cil.liveContext()->total_reserved_bytes == 110);

    auto frozen = cil.freeze();
    CHECK(frozen->sequence == 1);
    CHECK(cil.liveContext()->sequence == 2);
    CHECK(cil.liveContext()->items.empty());
    CHECK(frozen->items.at(7).payload == makePayload(60, 3));
}

void testAilNoBackwardMovement() {
    xlog::ActiveItemList ail;
    ail.insert(10, {1, 2});
    ail.insert(20, {2, 3});

    CHECK(ail.oldestLsn() == 10);
    CHECK(ail.oldestLsnFor(2) == 10);
    CHECK(ail.size() == 4);

    auto batch = ail.takeUpToLsn(10);
    CHECK(batch.max_lsn == 10);
    CHECK(batch.objects.size() == 2);
    CHECK(ail.oldestLsn() == 20);
    CHECK(ail.oldestLsnFor(2) == 20);
    CHECK(ail.oldestLsnFor(1) == xlog::kInvalidLsn);

    ail.reinsert(batch.entries);
    CHECK(ail.oldestLsn() == 10);
    CHECK(ail.oldestLsnFor(2) == 10);

    CHECK(ail.removeOldest(2) == 10);
    CHECK(ail.oldestLsnFor(2) == 20);
    CHECK(ail.removeOldest(2) == 20);
    CHECK(!ail.contains(2));
}

void testCircularRingWrapAndReclaim() {
    xlog::CircularLog ring(1024);

    auto r1 = ring.tryReserve(500);
    CHECK(r1.ok && r1.offset == 0);
    ring.tagLatest(1);

    auto r2 = ring.tryReserve(500);
    CHECK(r2.ok);
    CHECK(r2.offset == 500);  // fits contiguously, no wrap yet
    ring.tagLatest(2);
    CHECK(ring.usedBytes() == 1000);

    // A 64-byte request must wrap: 24 padding + 64 = 88, but only 24 free.
    auto r_wrap = ring.tryReserve(64);
    CHECK(!r_wrap.ok);
    CHECK(ring.neededReclaimLsn(64) == 1);

    ring.reclaim(1);  // frees the first 500-byte record
    auto r_after = ring.tryReserve(500);
    CHECK(r_after.ok);
    CHECK(r_after.offset == 0);  // now wraps with 24-byte padding
    ring.tagLatest(3);
    CHECK(ring.usedBytes() == 1024);

    auto r3 = ring.tryReserve(64);
    CHECK(!r3.ok);
    CHECK(ring.neededReclaimLsn(64) == 2);

    ring.reclaim(2);
    auto r4 = ring.tryReserve(64);
    CHECK(r4.ok);
    ring.tagLatest(4);

    ring.reclaim(xlog::kMaxLsn);
    CHECK(ring.empty());
    CHECK(ring.tailLsn() == xlog::kInvalidLsn);
    auto r5 = ring.tryReserve(1024);
    CHECK(r5.ok && r5.offset == 0);
}

void testRecordFraming() {
    std::vector<xlog::CilItemView> views;
    auto payload_a = makePayload(16, 5);
    auto payload_b = makePayload(8, 9);
    views.push_back(xlog::CilItemView{42, &payload_a});
    views.push_back(xlog::CilItemView{43, &payload_b});

    auto block = xlog::buildCheckpointBlock(77, 3, views);
    const std::size_t expected = xlog::kCheckpointHeaderSize * 2 +
                                 views.size() * xlog::kItemHeaderSize + 24;
    CHECK(block.size() == expected);

    const std::uint8_t* p = block.data();
    CHECK(xlog::readU32(p) == xlog::kRecordStartMagic);
    CHECK(xlog::readU32(p + 4) == xlog::kRecordTypeStart);
    CHECK(xlog::readU64(p + 8) == 77);
    CHECK(xlog::readU64(p + 16) == 3);
    CHECK(xlog::readU32(p + 24) == 2);

    const std::uint8_t* commit =
        block.data() + block.size() - xlog::kCheckpointHeaderSize;
    CHECK(xlog::readU32(commit) == xlog::kRecordCommitMagic);
    CHECK(xlog::readU64(commit + 8) == 77);

    const std::uint8_t* item = p + xlog::kCheckpointHeaderSize;
    CHECK(xlog::readU64(item) == 42);
    CHECK(xlog::readU32(item + 8) == 16);
    CHECK(std::equal(item + 12, item + 12 + 16, payload_a.begin(),
                     payload_a.end()));
}

struct RecordingSink {
    std::mutex mutex;
    std::vector<std::pair<xlog::ObjectId, std::vector<std::uint8_t>>> writes;

    bool operator()(xlog::ObjectId id,
                    const std::vector<std::uint8_t>& payload) {
        std::lock_guard<std::mutex> guard(mutex);
        writes.emplace_back(id, payload);
        return true;
    }
};

// Sink whose disk writes are gated by the test, so background writeback stays
// alive (preventing ring-full self-deadlock) while ordering stays deterministic.
struct GatedSink {
    std::mutex mutex;
    std::condition_variable cv;
    bool open = false;
    RecordingSink recording;

    bool operator()(xlog::ObjectId id,
                    const std::vector<std::uint8_t>& payload) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return open; });
        return recording(id, payload);
    }

    void release() {
        std::lock_guard<std::mutex> guard(mutex);
        open = true;
        cv.notify_all();
    }
};

void testConcurrentSameObjectMerge() {
    xlog::Options options;
    options.ring_capacity_bytes = 1 << 16;
    options.cil_push_threshold_bytes = 512;

    RecordingSink sink;
    xlog::LogManager log(options,
                         [&sink](xlog::ObjectId id,
                                 const std::vector<std::uint8_t>& p) {
                             return sink(id, p);
                         });

    constexpr int kThreads = 8;
    constexpr int kPerThread = 500;
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&log, t] {
            for (int i = 0; i < kPerThread; ++i) {
                xlog::Transaction txn;
                txn.object_id = 1;
                txn.payload = makePayload(
                    32, static_cast<std::uint8_t>(t * 31 + i));
                CHECK(log.commit(std::move(txn)));
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    CHECK(log.forceSync());
    const xlog::Stats stats = log.stats();
    CHECK(stats.total_commits ==
          static_cast<std::uint64_t>(kThreads * kPerThread));
    CHECK(stats.total_merges ==
          static_cast<std::uint64_t>(kThreads * kPerThread) -
              stats.checkpoints_pushed);

    while (log.flushOldest() != xlog::kInvalidLsn) {
    }
    // The background flush thread may concurrently hold a detached batch;
    // wait until it finishes reclaiming the corresponding log prefix.
    const auto drain_deadline = xlog::Clock::now() + std::chrono::seconds(10);
    while (log.stats().ring_used_bytes != 0) {
        CHECK(xlog::Clock::now() < drain_deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const xlog::Stats drained = log.stats();
    CHECK(drained.ail_entry_count == 0);
    CHECK(drained.ring_used_bytes == 0);

    std::set<xlog::ObjectId> observed;
    for (const auto& write : sink.writes) {
        observed.insert(write.first);
        CHECK(write.second.size() == 32);
    }
    CHECK(observed == std::set<xlog::ObjectId>{1});
}

void testTailMonotonicSafety() {
    xlog::Options options;
    options.ring_capacity_bytes = 1 << 16;
    options.cil_push_threshold_bytes = 4096;

    GatedSink sink;
    xlog::LogManager log(options,
                         [&sink](xlog::ObjectId id,
                                 const std::vector<std::uint8_t>& p) {
                             return sink(id, p);
                         });

    // Phase 1: with the writeback gate closed, several checkpoints accumulate
    // in the AIL; object 5 is present at every checkpoint LSN.
    for (int round = 0; round < 3; ++round) {
        xlog::Transaction shared;
        shared.object_id = 5;
        shared.payload = makePayload(200, static_cast<std::uint8_t>(round));
        CHECK(log.commit(std::move(shared)));
        const xlog::ObjectId base =
            static_cast<xlog::ObjectId>(10 + round * 10);
        for (xlog::ObjectId id = base; id < base + 5; ++id) {
            xlog::Transaction txn;
            txn.object_id = id;
            txn.payload = makePayload(200, static_cast<std::uint8_t>(round));
            CHECK(log.commit(std::move(txn)));
        }
        CHECK(log.forceSync());
    }

    const xlog::Lsn last = log.lastCommitLsn();
    CHECK(last == 3);
    const xlog::Stats before = log.stats();
    // The flush thread is parked inside the closed gate: no writeback has
    // happened, so no log prefix could be reclaimed even though entries may
    // already have been detached for the in-flight batch.
    CHECK(sink.recording.writes.empty());
    CHECK(before.ring_used_bytes > 0);
    CHECK(log.tailLsn() == xlog::kInvalidLsn);

    // Phase 2: open the gate; background writeback drains everything. The
    // tail must advance monotonically and never overtake the oldest AIL LSN.
    sink.release();
    const auto deadline = xlog::Clock::now() + std::chrono::seconds(10);
    xlog::Lsn previous_tail = xlog::kInvalidLsn;
    while (log.stats().ail_entry_count > 0) {
        CHECK(xlog::Clock::now() < deadline);
        const xlog::Lsn now_tail = log.tailLsn();
        CHECK(now_tail >= previous_tail);
        previous_tail = now_tail;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    const xlog::Stats done = log.stats();
    CHECK(done.ail_entry_count == 0);
    CHECK(done.ring_used_bytes == 0);
    CHECK(log.tailLsn() == last);

    // Every observed writeback payload is the object's latest dirty vector.
    std::set<xlog::ObjectId> objects;
    for (const auto& write : sink.recording.writes) {
        objects.insert(write.first);
        CHECK(write.second.size() == 200);
    }
    CHECK(objects.size() == 16);  // object 5 plus 15 round-specific objects
}

void testRingFullDeadlockImmunity() {
    xlog::Options options;
    options.ring_capacity_bytes = 4096;
    options.cil_push_threshold_bytes = 1024;

    GatedSink sink;  // closed initially: flush thread parks inside the sink
    xlog::LogManager log(
        options, [&sink](xlog::ObjectId id,
                         const std::vector<std::uint8_t>& p) {
            return sink(id, p);
        });

    constexpr int kCommits = 400;
    std::atomic<bool> producer_done{false};
    std::thread producer([&] {
        for (int i = 0; i < kCommits; ++i) {
            xlog::Transaction txn;
            txn.object_id = static_cast<xlog::ObjectId>(100 + (i % 25));
            txn.payload = makePayload(256, static_cast<std::uint8_t>(i));
            CHECK(log.commit(std::move(txn)));
        }
        producer_done = true;
    });

    // Phase 1: with writeback blocked, the ring fills and pushes must block on
    // space. Wait until at least one precise full-ring wait is recorded; the
    // producer keeps running only after the gate opens below.
    const auto block_deadline =
        xlog::Clock::now() + std::chrono::seconds(5);
    while (log.stats().full_wait_events == 0) {
        CHECK(xlog::Clock::now() < block_deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    // Phase 2: release the gate; target-LSN batch writebacks must wake every
    // blocked push and let the producer finish without any deadlock.
    sink.release();
    const auto deadline =
        xlog::Clock::now() + std::chrono::seconds(20);
    while (!producer_done.load()) {
        if (xlog::Clock::now() > deadline) {
            CHECK(false && "deadlock: producer did not finish in time");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    producer.join();

    CHECK(log.forceSync());
    const auto drain_deadline =
        xlog::Clock::now() + std::chrono::seconds(10);
    while (log.stats().ail_entry_count > 0) {
        if (xlog::Clock::now() > drain_deadline) {
            CHECK(false && "deadlock: AIL did not drain in time");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const xlog::Stats stats = log.stats();
    CHECK(stats.total_commits == static_cast<std::uint64_t>(kCommits));
    CHECK(stats.ail_entry_count == 0);
    CHECK(stats.ring_used_bytes == 0);
    CHECK(stats.full_wait_events > 0);
    CHECK(stats.writebacks > 0);

    xlog::Lsn previous = xlog::kInvalidLsn;
    for (int i = 0; i < 5; ++i) {
        xlog::Transaction txn;
        txn.object_id = static_cast<xlog::ObjectId>(900 + i);
        txn.payload = makePayload(128, static_cast<std::uint8_t>(i));
        CHECK(log.commit(std::move(txn)));
        CHECK(log.forceSync());
        const xlog::Lsn now_tail = log.tailLsn();
        if (previous != xlog::kInvalidLsn) {
            CHECK(now_tail >= previous);
        }
        previous = now_tail;
    }
}


}  // namespace

int main() {
    struct Case {
        const char* name;
        void (*fn)();
    };
    const Case cases[] = {
        {"cil_merge", testCilMergeAccounting},
        {"ail_no_backward", testAilNoBackwardMovement},
        {"ring_wrap", testCircularRingWrapAndReclaim},
        {"record_framing", testRecordFraming},
        {"concurrent_merge", testConcurrentSameObjectMerge},
        {"tail_monotonic", testTailMonotonicSafety},
        {"ring_full_deadlock", testRingFullDeadlockImmunity},
    };
    const char* filter = std::getenv("XLOG_ONLY");
    for (const Case& test_case : cases) {
        if (filter != nullptr && std::string(filter) != test_case.name) {
            continue;
        }
        std::cout << "[run] " << test_case.name << std::endl;
        test_case.fn();
    }

    std::cout << g_checks.load() - g_failures.load() << "/"
              << g_checks.load()
              << " checks passed" << std::endl;
    if (g_failures.load() != 0) {
        std::cout << g_failures.load() << " FAILURES" << std::endl;
        return 1;
    }
    std::cout << "ALL TESTS PASSED" << std::endl;
    return 0;
}
