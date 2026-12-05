#include "cbt/cbt_engine.hpp"
#include "cbt/persistence_format.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace cbt;

namespace {

std::atomic<int> g_failures{0};

void reportFailure(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    g_failures.fetch_add(1, std::memory_order_relaxed);
}

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            ::reportFailure(#condition, __FILE__, __LINE__);                                     \
        }                                                                                        \
    } while (0)

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected,
                 const char* actual_expression, const char* expected_expression,
                 const char* file, int line) {
    if (!(actual == expected)) {
        std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", file, line,
                     actual_expression, expected_expression);
        g_failures.fetch_add(1, std::memory_order_relaxed);
    }
}

#define CHECK_EQ(actual, expected)                                                              \
    ::checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

template <typename Function>
bool throwsCbtError(Function function) {
    try {
        function();
    } catch (const CbtError&) {
        return true;
    }
    return false;
}

#define CHECK_THROWS(expression) CHECK(::throwsCbtError([&]() { expression; }))

bool hasRange(const DiffPlan& plan, uint64_t offset, uint64_t length, bool is_zero) {
    return std::any_of(plan.ranges.begin(), plan.ranges.end(),
                       [&](const ChangeRange& range) {
                           return range.offset == offset && range.length == length &&
                                  range.is_zero == is_zero;
                       });
}

std::string temporaryPath(const std::string& label) {
    const char* temporary_directory = std::getenv("TMPDIR");
    std::string directory =
        (temporary_directory != nullptr && temporary_directory[0] != '\0')
            ? std::string(temporary_directory)
            : std::string(".");
    while (!directory.empty() && directory.back() == '/') {
        directory.pop_back();
    }

    static std::atomic<uint64_t> sequence{0};
    const uint64_t unique_sequence = sequence.fetch_add(1, std::memory_order_relaxed);
    const auto timestamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    return directory + "/cbt_" + label + "_" + std::to_string(timestamp) + "_" +
           std::to_string(unique_sequence) + ".bin";
}

void markInUseMarker(const std::string& path) {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    CHECK(file.is_open());
    uint8_t marker[sizeof(uint32_t)] = {};
    persistence::writeLittleEndian32(marker, persistence::kFlagInUse);
    file.seekp(static_cast<std::streamoff>(persistence::kFlagsOffset));
    file.write(reinterpret_cast<const char*>(marker),
               static_cast<std::streamsize>(sizeof(marker)));
    file.close();
    CHECK(file.good());
}

void flipPayloadByte(const std::string& path, std::size_t offset, uint8_t mask) {
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    CHECK(file.is_open());
    file.seekg(static_cast<std::streamoff>(offset));
    char original = 0;
    file.read(&original, 1);
    CHECK(file.good());
    const char flipped = static_cast<char>(
        static_cast<unsigned char>(original) ^ static_cast<unsigned char>(mask));
    file.seekp(static_cast<std::streamoff>(offset));
    file.write(&flipped, 1);
    file.close();
    CHECK(file.good());
}

void testUnalignedWritesAndHoles() {
    std::printf("[run] unaligned writes, cross-block boundaries, TRIM/ZERO\n");
    constexpr uint64_t block_size = 64ULL * 1024ULL;
    constexpr uint64_t volume_size = 4ULL * block_size;

    CbtEngine engine(volume_size, static_cast<uint32_t>(block_size));
    engine.write(10, 10);
    DiffPlan first = engine.diffToActive(0);
    CHECK_EQ(first.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(first, 0, block_size, false));

    engine.write(block_size - 1ULL, 2);
    DiffPlan crossed = engine.diffToActive(0);
    CHECK_EQ(crossed.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(crossed, 0, 2ULL * block_size, false));

    engine.write(2ULL * block_size + 10, 5);
    engine.trim(block_size + 100, 10);
    engine.zeroRange(200000, 1000);

    DiffPlan holes = engine.diffToActive(0);
    CHECK_EQ(holes.ranges.size(), static_cast<std::size_t>(4));
    CHECK(hasRange(holes, 0, block_size, false));
    CHECK(hasRange(holes, block_size, block_size, true));
    CHECK(hasRange(holes, 2ULL * block_size, block_size, false));
    CHECK(hasRange(holes, 3ULL * block_size, block_size, true));

    CbtEngine downAligned(3ULL * block_size, static_cast<uint32_t>(block_size));
    downAligned.write(100, 1);
    DiffPlan down_plan = downAligned.diffToActive(0);
    CHECK_EQ(down_plan.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(down_plan, 0, block_size, false));

    CbtEngine crossAligned(3ULL * block_size, static_cast<uint32_t>(block_size));
    crossAligned.write(2ULL * block_size - 7ULL, 14);
    DiffPlan cross_plan = crossAligned.diffToActive(0);
    CHECK_EQ(cross_plan.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(cross_plan, block_size, 2ULL * block_size, false));

    CbtEngine partialLastBlock(100000, static_cast<uint32_t>(block_size));
    partialLastBlock.write(99990, 10);
    DiffPlan partial_plan = partialLastBlock.diffToActive(0);
    CHECK_EQ(partial_plan.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(partial_plan, block_size, 100000ULL - block_size, false));

    CHECK_THROWS(engine.write(volume_size - 1, 2));
}

void testSnapshotDiffAndDeletionMerge() {
    std::printf("[run] multi-level snapshot diff and deletion consolidation\n");
    constexpr uint64_t block = 4096ULL;
    constexpr uint64_t volume = 8ULL * block;

    CbtEngine engine(volume, static_cast<uint32_t>(block));
    engine.write(0, block);
    const uint64_t s1 = engine.createSnapshot();
    CHECK_EQ(s1, 1ULL);

    engine.write(block, block);
    engine.trim(2ULL * block, block);
    const uint64_t s2 = engine.createSnapshot();
    CHECK_EQ(s2, 2ULL);

    engine.write(3ULL * block, block);
    engine.write(0, 10);
    const uint64_t s3 = engine.createSnapshot();
    CHECK_EQ(s3, 3ULL);

    engine.write(4ULL * block, block);

    DiffPlan d01 = engine.diffSnapshots(0, s1);
    CHECK_EQ(d01.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(d01, 0, block, false));

    DiffPlan d12 = engine.diffSnapshots(s1, s2);
    CHECK_EQ(d12.ranges.size(), static_cast<std::size_t>(2));
    CHECK(hasRange(d12, block, block, false));
    CHECK(hasRange(d12, 2ULL * block, block, true));

    DiffPlan d23 = engine.diffSnapshots(s2, s3);
    CHECK_EQ(d23.ranges.size(), static_cast<std::size_t>(2));
    CHECK(hasRange(d23, 0, block, false));
    CHECK(hasRange(d23, 3ULL * block, block, false));

    DiffPlan d13 = engine.diffSnapshots(s1, s3);
    CHECK_EQ(d13.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(d13, 0, 2ULL * block, false));
    CHECK(hasRange(d13, 2ULL * block, block, true));
    CHECK(hasRange(d13, 3ULL * block, block, false));

    DiffPlan d03 = engine.diffSnapshots(0, s3);
    CHECK_EQ(d03.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(d03, 0, 2ULL * block, false));
    CHECK(hasRange(d03, 2ULL * block, block, true));
    CHECK(hasRange(d03, 3ULL * block, block, false));

    CHECK(engine.deleteSnapshot(s2));
    CHECK_EQ(engine.snapshots().size(), static_cast<std::size_t>(2));

    DiffPlan merged_d13 = engine.diffSnapshots(s1, s3);
    CHECK_EQ(merged_d13.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(merged_d13, 0, 2ULL * block, false));
    CHECK(hasRange(merged_d13, 2ULL * block, block, true));
    CHECK(hasRange(merged_d13, 3ULL * block, block, false));

    DiffPlan merged_d03 = engine.diffSnapshots(0, s3);
    CHECK_EQ(merged_d03.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(merged_d03, 0, 2ULL * block, false));
    CHECK(hasRange(merged_d03, 2ULL * block, block, true));
    CHECK(hasRange(merged_d03, 3ULL * block, block, false));

    DiffPlan unchanged_d01 = engine.diffSnapshots(0, s1);
    CHECK(hasRange(unchanged_d01, 0, block, false));

    CHECK(engine.deleteSnapshot(s1));
    CHECK_EQ(engine.snapshots().size(), static_cast<std::size_t>(1));
    DiffPlan after_older_delete = engine.diffSnapshots(0, s3);
    CHECK_EQ(after_older_delete.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(after_older_delete, 0, 2ULL * block, false));
    CHECK(hasRange(after_older_delete, 2ULL * block, block, true));
    CHECK(hasRange(after_older_delete, 3ULL * block, block, false));

    CHECK(engine.deleteSnapshot(s3));
    CHECK_EQ(engine.snapshots().size(), static_cast<std::size_t>(0));

    DiffPlan active_after_latest_delete = engine.diffToActive(0);
    CHECK_EQ(active_after_latest_delete.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(active_after_latest_delete, 0, 2ULL * block, false));
    CHECK(hasRange(active_after_latest_delete, 2ULL * block, block, true));
    CHECK(hasRange(active_after_latest_delete, 3ULL * block, 2ULL * block, false));

    CHECK(!engine.deleteSnapshot(999));
    CHECK(!engine.deleteSnapshot(0));
    CHECK_THROWS(engine.diffSnapshots(s1, s3));
    CHECK_THROWS(engine.diffSnapshots(0, s1));
}

void testDeleteMergeKindPrecedence() {
    std::printf("[run] ordered zero/data kind composition during deletion\n");
    constexpr uint64_t block = 4096ULL;
    CbtEngine engine(4ULL * block, static_cast<uint32_t>(block));

    engine.write(0, block);
    const uint64_t s1 = engine.createSnapshot();

    engine.trim(0, block);
    engine.write(block, block);
    const uint64_t s2 = engine.createSnapshot();

    engine.write(2ULL * block, block);
    const uint64_t s3 = engine.createSnapshot();

    CHECK(engine.deleteSnapshot(s2));
    CHECK(engine.deleteSnapshot(s1));

    DiffPlan plan = engine.diffSnapshots(0, s3);
    CHECK_EQ(plan.ranges.size(), static_cast<std::size_t>(2));
    CHECK(hasRange(plan, 0, block, true));
    CHECK(hasRange(plan, block, 2ULL * block, false));
}

void testOnlineResizeDiff() {
    std::printf("[run] online expansion and resize-aware diffs\n");
    constexpr uint64_t block_size = 64ULL * 1024ULL;

    CbtEngine engine(2ULL * block_size, static_cast<uint32_t>(block_size));
    engine.write(0, block_size);
    const uint64_t s1 = engine.createSnapshot();

    engine.resizeVolume(4ULL * block_size);
    engine.write(3ULL * block_size + 10, 100);

    DiffPlan after_resize_active = engine.diffToActive(s1);
    CHECK_EQ(after_resize_active.ranges.size(), static_cast<std::size_t>(2));
    CHECK(hasRange(after_resize_active, 2ULL * block_size, block_size, true));
    CHECK(hasRange(after_resize_active, 3ULL * block_size, block_size, false));

    const uint64_t s2 = engine.createSnapshot();
    DiffPlan resize_interval = engine.diffSnapshots(s1, s2);
    CHECK_EQ(resize_interval.ranges.size(), static_cast<std::size_t>(2));
    CHECK(hasRange(resize_interval, 2ULL * block_size, block_size, true));
    CHECK(hasRange(resize_interval, 3ULL * block_size, block_size, false));

    DiffPlan before_resize = engine.diffSnapshots(0, s1);
    CHECK_EQ(before_resize.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(before_resize, 0, block_size, false));

    DiffPlan across_resize = engine.diffSnapshots(0, s2);
    CHECK_EQ(across_resize.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(across_resize, 0, block_size, false));
    CHECK(hasRange(across_resize, 2ULL * block_size, block_size, true));
    CHECK(hasRange(across_resize, 3ULL * block_size, block_size, false));

    engine.resizeVolume(300000);
    DiffPlan non_aligned_tail = engine.diffToActive(s2);
    CHECK_EQ(non_aligned_tail.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(non_aligned_tail, 4ULL * block_size, 300000ULL - 4ULL * block_size, true));
    CHECK_EQ(engine.status().volume_size, 300000ULL);

    CHECK_THROWS(engine.resizeVolume(300000));
    CHECK_THROWS(engine.resizeVolume(1000));

    CbtEngine partial_boundary(100000, static_cast<uint32_t>(block_size));
    partial_boundary.resizeVolume(120000);
    DiffPlan boundary_plan = partial_boundary.diffToActive(0);
    CHECK_EQ(boundary_plan.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(boundary_plan, block_size, 120000ULL - block_size, false));
}

void testPersistenceRoundTrip() {
    std::printf("[run] persistence round trip with deleted snapshot merge\n");
    const std::string path = temporaryPath("roundtrip");
    uint64_t s1 = 0;
    uint64_t s2 = 0;

    {
        CbtEngine engine(65536, 4096);
        engine.write(0, 4096);
        s1 = engine.createSnapshot();
        engine.trim(4096, 4096);
        s2 = engine.createSnapshot();
        engine.write(8192, 4096);
        CHECK(engine.save(path));
    }

    RecoveryStatus status = RecoveryStatus::CleanShutdown;
    std::unique_ptr<CbtEngine> loaded = CbtEngine::load(path, &status);
    CHECK(status == RecoveryStatus::CleanShutdown);
    CHECK_EQ(loaded->snapshots().size(), static_cast<std::size_t>(2));

    DiffPlan loaded_snapshot_diff = loaded->diffSnapshots(0, s2);
    CHECK(hasRange(loaded_snapshot_diff, 0, 4096, false));
    CHECK(hasRange(loaded_snapshot_diff, 4096, 4096, true));

    DiffPlan loaded_active = loaded->diffToActive(0);
    CHECK(hasRange(loaded_active, 8192, 4096, false));

    CHECK(loaded->deleteSnapshot(s1));
    CHECK(loaded->deleteSnapshot(s2));
    DiffPlan consolidated = loaded->diffToActive(0);
    CHECK_EQ(consolidated.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(consolidated, 0, 4096, false));
    CHECK(hasRange(consolidated, 4096, 4096, true));
    CHECK(hasRange(consolidated, 8192, 4096, false));

    CHECK(loaded->save(path));
    std::unique_ptr<CbtEngine> reloaded = CbtEngine::load(path);
    CHECK_EQ(reloaded->snapshots().size(), static_cast<std::size_t>(0));
    DiffPlan reloaded_plan = reloaded->diffToActive(0);
    CHECK_EQ(reloaded_plan.ranges.size(), static_cast<std::size_t>(3));
    CHECK(hasRange(reloaded_plan, 0, 4096, false));
    CHECK(hasRange(reloaded_plan, 4096, 4096, true));
    CHECK(hasRange(reloaded_plan, 8192, 4096, false));

    std::remove(path.c_str());
}

void testCrashRecoveryProtection() {
    std::printf("[run] IN_USE crash marker and checksum invalidation\n");
    const std::string clean_path = temporaryPath("clean");
    const std::string crash_path = temporaryPath("crash");
    const std::string corrupt_path = temporaryPath("corrupt");

    {
        CbtEngine engine(65536, 4096);
        engine.write(0, 4096);
        engine.createSnapshot();
        engine.trim(4096, 4096);
        engine.createSnapshot();
        engine.write(8192, 4096);
        CHECK(engine.save(clean_path));
        CHECK(engine.save(crash_path));
        CHECK(engine.save(corrupt_path));
    }

    RecoveryStatus clean_status = RecoveryStatus::ChecksumInvalidated;
    std::unique_ptr<CbtEngine> clean_engine = CbtEngine::load(clean_path, &clean_status);
    CHECK(clean_status == RecoveryStatus::CleanShutdown);
    CHECK(!clean_engine->isInvalidated());

    markInUseMarker(crash_path);
    RecoveryStatus crash_status = RecoveryStatus::CleanShutdown;
    std::unique_ptr<CbtEngine> crash_engine = CbtEngine::load(crash_path, &crash_status);
    CHECK(crash_status == RecoveryStatus::UnsafeInUseInvalidated);
    CHECK(crash_engine->isInvalidated());
    CHECK_EQ(crash_engine->snapshots().size(), static_cast<std::size_t>(0));

    DiffPlan crash_plan = crash_engine->diffToActive(0);
    CHECK(crash_plan.full_sync_required);
    CHECK_EQ(crash_plan.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(crash_plan, 0, 65536, false));
    CHECK(crash_engine->fullSyncPlan().full_sync_required);

    crash_engine->acknowledgeFullSync();
    CHECK(!crash_engine->isInvalidated());
    CHECK_EQ(crash_engine->diffToActive(0).ranges.size(), static_cast<std::size_t>(0));

    flipPayloadByte(corrupt_path, 128, 0xff);
    RecoveryStatus corrupt_status = RecoveryStatus::CleanShutdown;
    std::unique_ptr<CbtEngine> corrupt_engine =
        CbtEngine::load(corrupt_path, &corrupt_status);
    CHECK(corrupt_status == RecoveryStatus::ChecksumInvalidated);
    CHECK(corrupt_engine->isInvalidated());
    DiffPlan corrupt_plan = corrupt_engine->diffToActive(0);
    CHECK(corrupt_plan.full_sync_required);
    CHECK(hasRange(corrupt_plan, 0, 65536, false));

    std::remove(clean_path.c_str());
    std::remove(crash_path.c_str());
    std::remove(corrupt_path.c_str());
}

void testConcurrentSnapshotSwitch() {
    std::printf("[run] concurrent writes and atomic snapshot switching\n");
    constexpr uint64_t block = 4096ULL;
    constexpr uint64_t block_count = 256ULL;
    CbtEngine engine(block_count * block, static_cast<uint32_t>(block));

    std::atomic<bool> stop_snapshotter{false};
    std::thread snapshotter([&]() {
        while (!stop_snapshotter.load(std::memory_order_relaxed)) {
            engine.createSnapshot();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    std::vector<std::thread> writers;
    writers.reserve(4);
    for (int thread_index = 0; thread_index < 4; ++thread_index) {
        writers.emplace_back([&, thread_index]() {
            for (int operation = 0; operation < 128; ++operation) {
                const uint64_t local_block = static_cast<uint64_t>(operation % 64);
                const uint64_t tracked_block =
                    static_cast<uint64_t>(thread_index) * 64ULL + local_block;
                engine.write(tracked_block * block, block);
            }
        });
    }

    for (std::thread& writer : writers) {
        writer.join();
    }
    stop_snapshotter.store(true, std::memory_order_relaxed);
    snapshotter.join();

    DiffPlan plan = engine.diffToActive(0);
    CHECK_EQ(plan.ranges.size(), static_cast<std::size_t>(1));
    CHECK(hasRange(plan, 0, block_count * block, false));
}

} // namespace

int main() {
    testUnalignedWritesAndHoles();
    testSnapshotDiffAndDeletionMerge();
    testDeleteMergeKindPrecedence();
    testOnlineResizeDiff();
    testPersistenceRoundTrip();
    testCrashRecoveryProtection();
    testConcurrentSnapshotSwitch();

    const int failures = g_failures.load(std::memory_order_relaxed);
    std::printf("CBT test suite finished: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
