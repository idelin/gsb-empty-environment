#include <vhost_blk.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

class TestFailure final : public std::runtime_error {
 public:
    explicit TestFailure(const std::string& message)
        : std::runtime_error(message) {}
};

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::ostringstream check_stream;                                  \
            check_stream << __FILE__ << ":" << __LINE__ << ": check failed: " \
                         << #condition;                                       \
            throw TestFailure(check_stream.str());                           \
        }                                                                    \
    } while (false)

std::array<std::uint8_t, vhost_blk::kSectorSize> pattern(std::uint8_t seed) {
    std::array<std::uint8_t, vhost_blk::kSectorSize> value{};
    for (std::size_t i = 0U; i < value.size(); ++i) {
        value[i] = static_cast<std::uint8_t>(
            (static_cast<std::size_t>(seed) + i * 17U) % 251U);
    }
    return value;
}

std::vector<std::uint8_t> payload_for(std::uint32_t sectors, std::uint8_t seed) {
    std::vector<std::uint8_t> result(
        static_cast<std::size_t>(sectors) *
        static_cast<std::size_t>(vhost_blk::kSectorSize));
    const auto sector_pattern = pattern(seed);
    for (std::uint32_t sector = 0U; sector < sectors; ++sector) {
        const std::size_t offset =
            static_cast<std::size_t>(sector) *
            static_cast<std::size_t>(vhost_blk::kSectorSize);
        std::memcpy(result.data() + offset, sector_pattern.data(),
                    sector_pattern.size());
    }
    return result;
}

std::vector<std::uint8_t> read_sectors(vhost_blk::VirtualBlockDevice& device,
                                       std::uint64_t sector,
                                       std::uint32_t count) {
    auto future = device.read(0U, 0U, sector, count);
    vhost_blk::Completion completion = future.get();
    CHECK(completion.status == vhost_blk::Status::Ok);
    return std::move(completion.data);
}

vhost_blk::Status write_sectors(vhost_blk::VirtualBlockDevice& device,
                                std::uint64_t sector,
                                std::uint32_t count,
                                std::uint8_t seed,
                                std::uint16_t queue = 0U,
                                std::uint16_t descriptor = 0U,
                                std::uint64_t id = 0U) {
    auto future = device.write(queue, descriptor, sector, count,
                               payload_for(count, seed), id);
    return future.get().status;
}

void check_sector_equals(const std::vector<std::uint8_t>& data,
                         std::uint32_t sector_index,
                         std::uint8_t seed) {
    const auto expected = pattern(seed);
    const std::size_t offset =
        static_cast<std::size_t>(sector_index) *
        static_cast<std::size_t>(vhost_blk::kSectorSize);
    CHECK(offset + expected.size() <= data.size());
    CHECK(std::memcmp(data.data() + offset, expected.data(), expected.size()) ==
          0);
}

void check_sector_is_zero(const std::vector<std::uint8_t>& data,
                          std::uint32_t sector_index) {
    const std::size_t offset =
        static_cast<std::size_t>(sector_index) *
        static_cast<std::size_t>(vhost_blk::kSectorSize);
    CHECK(offset + static_cast<std::size_t>(vhost_blk::kSectorSize) <=
          data.size());
    for (std::size_t i = 0U; i < static_cast<std::size_t>(vhost_blk::kSectorSize);
         ++i) {
        CHECK(data[offset + i] == 0U);
    }
}

vhost_blk::DeviceConfig make_config(std::uint64_t capacity_sectors,
                                    std::uint16_t queues,
                                    std::uint16_t queue_size,
                                    std::size_t workers,
                                    std::uint32_t max_segments = 1U,
                                    std::uint32_t alignment = 1U,
                                    bool read_only = false) {
    vhost_blk::DeviceConfig config;
    config.limits.capacity_sectors = capacity_sectors;
    config.limits.queue_count = queues;
    config.limits.queue_size = queue_size;
    config.limits.max_segments = max_segments;
    config.limits.alignment_sectors = alignment;
    config.limits.read_only = read_only;
    config.worker_threads = workers;
    return config;
}

class InstrumentedStore final : public vhost_blk::BlockStore {
 public:
    explicit InstrumentedStore(std::uint64_t blocked_id,
                               std::size_t expected_parallel = 0U)
        : blocked_id_(blocked_id), expected_parallel_(expected_parallel) {}

    vhost_blk::Completion execute(const vhost_blk::Request& request) override {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ++active_;
            if (active_ > peak_) {
                peak_ = active_;
            }
            starts_.push_back(request.id);
            if (expected_parallel_ != 0U && active_ == expected_parallel_) {
                parallel_reached_ = true;
                parallel_cv_.notify_all();
            }
            start_cv_.notify_all();
        }

        if (blocked_id_ != 0U && request.id == blocked_id_) {
            std::unique_lock<std::mutex> lock(mutex_);
            start_cv_.notify_all();
            release_cv_.wait(lock, [this]() { return released_; });
        }

        if (expected_parallel_ != 0U) {
            std::unique_lock<std::mutex> lock(mutex_);
            const bool reached = parallel_cv_.wait_for(
                lock, 3s, [this]() { return parallel_reached_; });
            if (!reached) {
                parallel_timeout_ = true;
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            --active_;
            ends_.push_back(request.id);
        }
        end_cv_.notify_all();

        vhost_blk::Completion completion;
        completion.id = request.id;
        completion.status = vhost_blk::Status::Ok;
        return completion;
    }

    void simulate_power_loss() override {}

    bool wait_until_started(std::uint64_t id) {
        std::unique_lock<std::mutex> lock(mutex_);
        return start_cv_.wait_for(lock, 3s, [this, id]() {
            return std::find(starts_.begin(), starts_.end(), id) !=
                   starts_.end();
        });
    }

    bool wait_until_finished(std::uint64_t id) {
        std::unique_lock<std::mutex> lock(mutex_);
        return end_cv_.wait_for(lock, 3s, [this, id]() {
            return std::find(ends_.begin(), ends_.end(), id) != ends_.end();
        });
    }

    bool has_started(std::uint64_t id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::find(starts_.begin(), starts_.end(), id) != starts_.end();
    }

    std::size_t active() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_;
    }

    std::size_t peak() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return peak_;
    }

    bool parallel_timeout() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return parallel_timeout_;
    }

    std::vector<std::uint64_t> starts() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return starts_;
    }

    void release_blocked() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ = true;
        }
        release_cv_.notify_all();
    }

 private:
    std::uint64_t blocked_id_;
    std::size_t expected_parallel_;

    mutable std::mutex mutex_;
    std::condition_variable start_cv_;
    std::condition_variable end_cv_;
    std::condition_variable release_cv_;
    std::condition_variable parallel_cv_;
    std::size_t active_ = 0U;
    std::size_t peak_ = 0U;
    bool released_ = false;
    bool parallel_timeout_ = false;
    bool parallel_reached_ = false;
    std::vector<std::uint64_t> starts_;
    std::vector<std::uint64_t> ends_;
};

void test_validation_and_read_only() {
    auto validation_device =
        std::make_shared<vhost_blk::VirtualBlockDevice>(
            make_config(64U, 2U, 8U, 2U, 4U, 8U));

    vhost_blk::Request bad_queue;
    bad_queue.queue_index = 2U;
    bad_queue.operation = vhost_blk::Operation::Read;
    bad_queue.ranges.emplace_back(0U, 1U);
    CHECK(validation_device->submit_and_wait(bad_queue).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request bad_descriptor;
    bad_descriptor.descriptor_index = 8U;
    bad_descriptor.operation = vhost_blk::Operation::Read;
    bad_descriptor.ranges.emplace_back(0U, 1U);
    CHECK(validation_device->submit_and_wait(bad_descriptor).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request out_of_range;
    out_of_range.operation = vhost_blk::Operation::Read;
    out_of_range.ranges.emplace_back(64U, 1U);
    CHECK(validation_device->submit_and_wait(out_of_range).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request wrong_payload;
    wrong_payload.operation = vhost_blk::Operation::Write;
    wrong_payload.ranges.emplace_back(0U, 2U);
    wrong_payload.payload = payload_for(1U, 3U);
    CHECK(validation_device->submit_and_wait(wrong_payload).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request too_many_segments;
    too_many_segments.operation = vhost_blk::Operation::Discard;
    for (std::uint32_t i = 0U; i < 5U; ++i) {
        too_many_segments.ranges.emplace_back(
            static_cast<std::uint64_t>(i) * 8U, 8U);
    }
    CHECK(validation_device->submit_and_wait(too_many_segments).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request unaligned_start;
    unaligned_start.operation = vhost_blk::Operation::Discard;
    unaligned_start.ranges.emplace_back(1U, 8U);
    CHECK(validation_device->submit_and_wait(unaligned_start).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request unaligned_count;
    unaligned_count.operation = vhost_blk::Operation::WriteZeroes;
    unaligned_count.ranges.emplace_back(0U, 7U);
    CHECK(validation_device->submit_and_wait(unaligned_count).status ==
          vhost_blk::Status::Invalid);

    vhost_blk::Request bad_zero_flags;
    bad_zero_flags.operation = vhost_blk::Operation::WriteZeroes;
    bad_zero_flags.ranges.emplace_back(0U, 8U);
    bad_zero_flags.write_zeroes_flags = 2U;
    CHECK(validation_device->submit_and_wait(bad_zero_flags).status ==
          vhost_blk::Status::Invalid);

    auto read_only_device =
        std::make_shared<vhost_blk::VirtualBlockDevice>(
            make_config(64U, 1U, 8U, 2U, 4U, 1U, true));

    CHECK(write_sectors(*read_only_device, 0U, 1U, 9U) ==
          vhost_blk::Status::ReadOnly);

    vhost_blk::Request discard;
    discard.operation = vhost_blk::Operation::Discard;
    discard.ranges.emplace_back(0U, 1U);
    CHECK(read_only_device->submit_and_wait(discard).status ==
          vhost_blk::Status::ReadOnly);

    vhost_blk::Request zeroes;
    zeroes.operation = vhost_blk::Operation::WriteZeroes;
    zeroes.ranges.emplace_back(0U, 1U);
    CHECK(read_only_device->submit_and_wait(zeroes).status ==
          vhost_blk::Status::ReadOnly);

    CHECK(read_sectors(*read_only_device, 0U, 1U).size() ==
          static_cast<std::size_t>(vhost_blk::kSectorSize));
    CHECK(read_only_device->flush().get().status == vhost_blk::Status::Ok);
}

void test_disjoint_parallelism() {
    auto store = std::make_shared<InstrumentedStore>(0U, 8U);
    auto config = make_config(256U, 4U, 16U, 8U);
    config.store = store;
    vhost_blk::VirtualBlockDevice device(config);

    std::vector<std::future<vhost_blk::Completion>> futures;
    for (std::uint64_t i = 0U; i < 8U; ++i) {
        vhost_blk::Request request;
        request.id = i;
        request.queue_index = static_cast<std::uint16_t>(i % 4U);
        request.descriptor_index = static_cast<std::uint16_t>(i);
        request.operation = vhost_blk::Operation::Write;
        request.ranges.emplace_back(i * 8U, 1U);
        request.payload = payload_for(1U, static_cast<std::uint8_t>(i));
        futures.push_back(device.submit(std::move(request)));
    }

    for (auto& future : futures) {
        CHECK(future.get().status == vhost_blk::Status::Ok);
    }
    if (store->parallel_timeout()) {
        std::ostringstream message;
        message << "parallel execution timed out, peak=" << store->peak()
                << " starts=";
        for (std::uint64_t id : store->starts()) {
            message << id << ',';
        }
        throw TestFailure(message.str());
    }
    CHECK(store->peak() == 8U);
    CHECK(device.stats().max_parallel == 8U);
}

void test_overlap_barrier() {
    auto store = std::make_shared<InstrumentedStore>(10U, 0U);
    auto config = make_config(256U, 2U, 16U, 4U);
    config.store = store;
    vhost_blk::VirtualBlockDevice device(config);

    vhost_blk::Request first;
    first.id = 10U;
    first.queue_index = 0U;
    first.descriptor_index = 1U;
    first.operation = vhost_blk::Operation::Write;
    first.ranges.emplace_back(16U, 8U);
    first.payload = payload_for(8U, 1U);
    auto first_future = device.submit(std::move(first));
    CHECK(store->wait_until_started(10U));

    vhost_blk::Request overlapping;
    overlapping.id = 20U;
    overlapping.queue_index = 1U;
    overlapping.descriptor_index = 2U;
    overlapping.operation = vhost_blk::Operation::Write;
    overlapping.ranges.emplace_back(20U, 8U);
    overlapping.payload = payload_for(8U, 2U);
    auto overlapping_future = device.submit(std::move(overlapping));

    vhost_blk::Request disjoint;
    disjoint.id = 30U;
    disjoint.queue_index = 1U;
    disjoint.descriptor_index = 3U;
    disjoint.operation = vhost_blk::Operation::Read;
    disjoint.ranges.emplace_back(100U, 8U);
    auto disjoint_future = device.submit(std::move(disjoint));

    vhost_blk::Request flush_request;
    flush_request.id = 90U;
    flush_request.queue_index = 0U;
    flush_request.descriptor_index = 4U;
    flush_request.operation = vhost_blk::Operation::Flush;
    auto flush_future = device.submit(std::move(flush_request));

    CHECK(store->wait_until_started(30U));
    std::this_thread::sleep_for(20ms);
    CHECK(!store->has_started(20U));
    CHECK(!store->has_started(90U));

    store->release_blocked();
    CHECK(first_future.get().status == vhost_blk::Status::Ok);
    CHECK(overlapping_future.get().status == vhost_blk::Status::Ok);
    CHECK(disjoint_future.get().status == vhost_blk::Status::Ok);
    CHECK(flush_future.get().status == vhost_blk::Status::Ok);
    CHECK(store->has_started(20U));
    CHECK(store->has_started(90U));
    CHECK(store->wait_until_finished(20U));

    // The overlapping request must begin only after the first request ended.
    // The disjoint read may run while the first write is blocked.
    CHECK(store->peak() >= 2U);
}

void test_overlap_commit_order() {
    auto config = make_config(128U, 4U, 32U, 8U);
    vhost_blk::VirtualBlockDevice device(config);

    std::vector<std::future<vhost_blk::Completion>> futures;
    for (std::uint32_t i = 0U; i < 100U; ++i) {
        vhost_blk::Request request;
        request.id = i;
        request.queue_index = static_cast<std::uint16_t>(i % 4U);
        request.descriptor_index = static_cast<std::uint16_t>(i % 32U);
        request.operation = vhost_blk::Operation::Write;
        request.ranges.emplace_back(16U, 4U);
        request.payload = payload_for(4U, static_cast<std::uint8_t>(i));
        futures.push_back(device.submit(std::move(request)));
    }
    for (auto& future : futures) {
        CHECK(future.get().status == vhost_blk::Status::Ok);
    }

    const auto data = read_sectors(device, 16U, 4U);
    for (std::uint32_t sector = 0U; sector < 4U; ++sector) {
        check_sector_equals(data, sector, static_cast<std::uint8_t>(99U));
    }
}

void test_multithreaded_submitters() {
    auto config = make_config(256U, 4U, 32U, 8U);
    vhost_blk::VirtualBlockDevice device(config);
    std::atomic<bool> failed{false};

    std::vector<std::thread> submitters;
    for (std::uint16_t thread_index = 0U; thread_index < 4U;
         ++thread_index) {
        submitters.emplace_back([&device, &failed, thread_index]() {
            std::vector<std::future<vhost_blk::Completion>> futures;
            for (std::uint32_t iteration = 0U; iteration < 32U;
                 ++iteration) {
                vhost_blk::Request request;
                request.id = static_cast<std::uint64_t>(
                    thread_index) * 1000U + iteration;
                request.queue_index = thread_index;
                request.descriptor_index =
                    static_cast<std::uint16_t>(iteration % 32U);
                request.operation = vhost_blk::Operation::Write;
                request.ranges.emplace_back(
                    static_cast<std::uint64_t>(thread_index) * 16U, 4U);
                request.payload = payload_for(
                    4U, static_cast<std::uint8_t>(iteration));
                futures.push_back(device.submit(std::move(request)));
            }
            for (auto& future : futures) {
                if (future.get().status != vhost_blk::Status::Ok) {
                    failed.store(true, std::memory_order_relaxed);
                }
            }
        });
    }
    for (std::thread& thread : submitters) {
        thread.join();
    }
    CHECK(!failed.load(std::memory_order_relaxed));

    for (std::uint16_t thread_index = 0U; thread_index < 4U;
         ++thread_index) {
        const auto data = read_sectors(
            device, static_cast<std::uint64_t>(thread_index) * 16U, 4U);
        for (std::uint32_t sector = 0U; sector < 4U; ++sector) {
            check_sector_equals(data, sector, 31U);
        }
    }
}

void test_discard_and_write_zeroes() {
    auto config = make_config(128U, 1U, 32U, 4U, 4U, 8U);
    vhost_blk::VirtualBlockDevice device(config);

    CHECK(write_sectors(device, 8U, 32U, 7U) == vhost_blk::Status::Ok);
    CHECK(device.flush().get().status == vhost_blk::Status::Ok);

    vhost_blk::Request discard;
    discard.operation = vhost_blk::Operation::Discard;
    discard.ranges.emplace_back(8U, 8U);
    discard.ranges.emplace_back(24U, 8U);
    CHECK(device.submit_and_wait(discard).status == vhost_blk::Status::Ok);

    auto before_flush = read_sectors(device, 8U, 32U);
    check_sector_is_zero(before_flush, 0U);
    check_sector_is_zero(before_flush, 16U);
    check_sector_equals(before_flush, 8U, 7U);

    device.simulate_power_loss();
    auto after_loss = read_sectors(device, 8U, 32U);
    for (std::uint32_t sector = 0U; sector < 32U; ++sector) {
        check_sector_equals(after_loss, sector, 7U);
    }

    CHECK(write_sectors(device, 8U, 32U, 7U) == vhost_blk::Status::Ok);
    CHECK(device.flush().get().status == vhost_blk::Status::Ok);

    discard.ranges.clear();
    discard.ranges.emplace_back(8U, 8U);
    discard.ranges.emplace_back(24U, 8U);
    CHECK(device.submit_and_wait(discard).status == vhost_blk::Status::Ok);
    CHECK(device.flush().get().status == vhost_blk::Status::Ok);
    device.simulate_power_loss();

    auto durable_discard = read_sectors(device, 8U, 32U);
    check_sector_is_zero(durable_discard, 0U);
    check_sector_is_zero(durable_discard, 16U);
    check_sector_equals(durable_discard, 8U, 7U);

    CHECK(write_sectors(device, 32U, 16U, 9U) == vhost_blk::Status::Ok);
    CHECK(device.flush().get().status == vhost_blk::Status::Ok);

    vhost_blk::Request zeroes;
    zeroes.operation = vhost_blk::Operation::WriteZeroes;
    zeroes.ranges.emplace_back(32U, 8U);
    zeroes.ranges.emplace_back(40U, 8U);
    zeroes.write_zeroes_flags = 1U;
    CHECK(device.submit_and_wait(zeroes).status == vhost_blk::Status::Ok);
    auto volatile_zeroes = read_sectors(device, 32U, 16U);
    for (std::uint32_t sector = 0U; sector < 16U; ++sector) {
        check_sector_is_zero(volatile_zeroes, sector);
    }
    CHECK(device.flush().get().status == vhost_blk::Status::Ok);
    device.simulate_power_loss();

    auto durable_zeroes = read_sectors(device, 32U, 16U);
    for (std::uint32_t sector = 0U; sector < 16U; ++sector) {
        check_sector_is_zero(durable_zeroes, sector);
    }
}

void test_write_back_flush_and_power_loss() {
    auto config = make_config(64U, 2U, 16U, 4U);
    config.store = std::make_shared<vhost_blk::MemoryBlockStore>(
        vhost_blk::MemoryStoreOptions{64U, true, 64U});
    vhost_blk::VirtualBlockDevice device(config);
    auto memory_store =
        std::dynamic_pointer_cast<vhost_blk::MemoryBlockStore>(device.store());
    CHECK(memory_store != nullptr);

    auto initial = read_sectors(device, 0U, 3U);
    CHECK(initial.size() ==
          static_cast<std::size_t>(3U * vhost_blk::kSectorSize));
    for (std::uint32_t sector = 0U; sector < 3U; ++sector) {
        check_sector_is_zero(initial, sector);
    }

    CHECK(write_sectors(device, 0U, 3U, 11U) == vhost_blk::Status::Ok);
    CHECK(memory_store->dirty_sector_count() == 3U);
    auto volatile_view = read_sectors(device, 0U, 3U);
    for (std::uint32_t sector = 0U; sector < 3U; ++sector) {
        check_sector_equals(volatile_view, sector, 11U);
    }
    device.simulate_power_loss();
    CHECK(memory_store->dirty_sector_count() == 0U);
    auto lost_view = read_sectors(device, 0U, 3U);
    for (std::uint32_t sector = 0U; sector < 3U; ++sector) {
        check_sector_is_zero(lost_view, sector);
    }

    CHECK(write_sectors(device, 0U, 3U, 21U) == vhost_blk::Status::Ok);
    CHECK(device.flush().get().status == vhost_blk::Status::Ok);
    CHECK(memory_store->dirty_sector_count() == 0U);
    device.simulate_power_loss();
    auto durable_view = read_sectors(device, 0U, 3U);
    for (std::uint32_t sector = 0U; sector < 3U; ++sector) {
        check_sector_equals(durable_view, sector, 21U);
    }

    CHECK(write_sectors(device, 0U, 1U, 31U) == vhost_blk::Status::Ok);
    CHECK(write_sectors(device, 2U, 1U, 32U) == vhost_blk::Status::Ok);
    device.simulate_power_loss();
    auto mixed_view = read_sectors(device, 0U, 3U);
    check_sector_equals(mixed_view, 0U, 21U);
    check_sector_equals(mixed_view, 1U, 21U);
    check_sector_equals(mixed_view, 2U, 21U);
}

void test_flush_fault_injection() {
    const std::array<vhost_blk::FlushFaultPoint, 5U> points{
        vhost_blk::FlushFaultPoint::AfterDirtySnapshot,
        vhost_blk::FlushFaultPoint::AfterDirtyCapture,
        vhost_blk::FlushFaultPoint::BeforeDurablePublish,
        vhost_blk::FlushFaultPoint::AfterDurablePublish,
        vhost_blk::FlushFaultPoint::AfterDirtyCleanup,
    };

    for (vhost_blk::FlushFaultPoint point : points) {
        auto config = make_config(32U, 1U, 16U, 1U);
        auto store = std::make_shared<vhost_blk::MemoryBlockStore>(
            vhost_blk::MemoryStoreOptions{32U, true, 32U});
        config.store = store;
        vhost_blk::VirtualBlockDevice device(config);

        CHECK(write_sectors(device, 0U, 3U, 41U) == vhost_blk::Status::Ok);
        CHECK(device.flush().get().status == vhost_blk::Status::Ok);

        CHECK(write_sectors(device, 0U, 1U, 51U) == vhost_blk::Status::Ok);
        store->set_fault_injection(
            [point](vhost_blk::FlushFaultPoint current) {
                return current == point;
            });
        CHECK(device.flush().get().status == vhost_blk::Status::IoError);
        store->reset_fault_injection();
        device.simulate_power_loss();

        auto data = read_sectors(device, 0U, 3U);
        // The old FLUSH remains valid for the sectors that were already
        // durable. The overwriting sector may be old or new depending on
        // whether the injected crash happened before or after publication.
        if (point == vhost_blk::FlushFaultPoint::AfterDurablePublish ||
            point == vhost_blk::FlushFaultPoint::AfterDirtyCleanup) {
            check_sector_equals(data, 0U, 51U);
        } else {
            check_sector_equals(data, 0U, 41U);
        }
        check_sector_equals(data, 1U, 41U);
        check_sector_equals(data, 2U, 41U);
    }
}

struct SimulatedRequest {
    vhost_blk::Request request;
    std::uint8_t value = 0U;
};

struct CrashCase {
    std::uint32_t crash_request = 0U;
    std::uint32_t phase = 0U;
};

struct ExecutionCounter {
    std::uint32_t executions = 0U;
};

void run_crash_case(const CrashCase& crash_case,
                    std::uint16_t queues,
                    std::uint16_t queue_size,
                    std::uint32_t request_count) {
    auto store = std::make_shared<vhost_blk::MemoryBlockStore>(
        vhost_blk::MemoryStoreOptions{128U, true, 32U});
    vhost_blk::InflightBuffer inflight(queues, queue_size);
    vhost_blk::MemoryUsedRing used_ring(queues, queue_size);

    std::vector<SimulatedRequest> requests;
    requests.reserve(request_count);
    std::map<std::pair<std::uint16_t, std::uint16_t>, vhost_blk::Request>
        registry;
    std::unordered_map<std::uint64_t, ExecutionCounter> execution_counts;

    for (std::uint32_t i = 0U; i < request_count; ++i) {
        SimulatedRequest item;
        item.value = static_cast<std::uint8_t>(100U + i);
        item.request.id = static_cast<std::uint64_t>(i);
        item.request.queue_index = static_cast<std::uint16_t>(i % queues);
        item.request.descriptor_index =
            static_cast<std::uint16_t>(i + 1U);
        item.request.operation = vhost_blk::Operation::Write;
        item.request.ranges.emplace_back(
            static_cast<std::uint64_t>(i) * 4U, 2U);
        item.request.payload = payload_for(2U, item.value);
        registry[std::make_pair(item.request.queue_index,
                                item.request.descriptor_index)] =
            item.request;
        requests.push_back(std::move(item));
    }

    auto execute = [&](const vhost_blk::Request& request) {
        ++execution_counts[request.id].executions;
        return store->execute(request);
    };

    auto complete_normally = [&](const vhost_blk::Request& request,
                                 std::uint32_t phase_limit) {
        const std::uint16_t queue = request.queue_index;
        const std::uint16_t descriptor = request.descriptor_index;
        inflight.begin(queue, descriptor);
        if (phase_limit >= 1U) {
            CHECK(execute(request).status == vhost_blk::Status::Ok);
        }
        if (phase_limit >= 2U) {
            inflight.mark_used(queue, descriptor);
        }
        if (phase_limit >= 3U) {
            const std::uint16_t index = used_ring.used_idx(queue);
            used_ring.write_element(
                queue, static_cast<std::uint16_t>(index % queue_size),
                vhost_blk::UsedElement{descriptor, 512U});
        }
        if (phase_limit >= 4U) {
            const std::uint16_t index = used_ring.used_idx(queue);
            used_ring.publish_used_idx(
                queue, static_cast<std::uint16_t>(index + 1U));
        }
        if (phase_limit >= 5U) {
            inflight.clear(queue, descriptor);
        }
        if (phase_limit >= 6U) {
            inflight.set_used_idx_after_clear(queue,
                                               used_ring.used_idx(queue));
        }
    };

    // Mark every request inflight before executing. This models the
    // submit/consume path of all queues and allows a crash to leave several
    // requests pending in counter order.
    for (const SimulatedRequest& item : requests) {
        inflight.begin(item.request.queue_index,
                       item.request.descriptor_index);
    }

    for (std::uint32_t i = 0U; i < crash_case.crash_request; ++i) {
        complete_normally(requests[i].request, 6U);
    }

    const auto& crashed = requests[crash_case.crash_request].request;
    complete_normally(crashed, crash_case.phase);

    std::vector<std::uint64_t> replay_order;
    auto replay = [&](std::uint16_t queue,
                      std::uint16_t descriptor,
                      std::uint64_t counter) {
        replay_order.push_back(counter);
        auto found = registry.find(std::make_pair(queue, descriptor));
        CHECK(found != registry.end());
        const vhost_blk::Completion completion = execute(found->second);
        vhost_blk::ReplayResult result;
        result.status = completion.status;
        result.used_len = 512U;
        return result;
    };

    const vhost_blk::RecoveryStats stats =
        vhost_blk::InflightRecovery::recover(inflight, used_ring, replay);
    CHECK(stats.status == vhost_blk::Status::Ok);
    CHECK(inflight.scan_all().empty());

    CHECK(std::is_sorted(replay_order.begin(), replay_order.end()));
    const std::uint32_t later =
        request_count - crash_case.crash_request - 1U;
    if (crash_case.phase <= 3U) {
        CHECK(stats.replayed ==
              static_cast<std::uint64_t>(later + 1U));
    } else {
        CHECK(stats.replayed == static_cast<std::uint64_t>(later));
    }

    for (const SimulatedRequest& item : requests) {
        auto future = std::async(std::launch::async, [&]() {
            vhost_blk::Request read;
            read.queue_index = item.request.queue_index;
            read.descriptor_index = 0U;
            read.operation = vhost_blk::Operation::Read;
            read.ranges.emplace_back(item.request.ranges.front().sector, 2U);
            return store->execute(read);
        });
        const auto read_result = future.get();
        CHECK(read_result.status == vhost_blk::Status::Ok);
        const auto expected = payload_for(2U, item.value);
        CHECK(read_result.data == expected);
    }

    for (std::uint16_t queue = 0U; queue < queues; ++queue) {
        const std::uint16_t used_count = used_ring.used_idx(queue);
        std::uint32_t expected_count = 0U;
        for (const SimulatedRequest& item : requests) {
            if (item.request.queue_index == queue) {
                ++expected_count;
            }
        }
        CHECK(used_count == expected_count);

        std::vector<std::uint16_t> heads;
        for (std::uint16_t slot = 0U; slot < used_count; ++slot) {
            const vhost_blk::UsedElement element =
                used_ring.element(queue, slot);
            heads.push_back(element.id);
        }
        std::sort(heads.begin(), heads.end());
        std::vector<std::uint16_t> expected_heads;
        for (const SimulatedRequest& item : requests) {
            if (item.request.queue_index == queue) {
                expected_heads.push_back(item.request.descriptor_index);
            }
        }
        std::sort(expected_heads.begin(), expected_heads.end());
        CHECK(heads == expected_heads);
    }

    CHECK(execution_counts[crashed.id].executions <= 2U);
}

void test_inflight_lifecycle_and_layout() {
    CHECK(vhost_blk::InflightBuffer::required_size(2U, 32U) ==
          static_cast<std::size_t>(2U * (16U + 32U * 16U)));
    vhost_blk::InflightBuffer buffer(2U, 32U);
    CHECK(buffer.description().mmap_size ==
          static_cast<std::uint64_t>(buffer.size()));
    CHECK(buffer.description().num_queues == 2U);
    CHECK(buffer.description().queue_size == 32U);

    CHECK(buffer.begin(0U, 5U) == 0U);
    CHECK(buffer.begin(1U, 7U) == 1U);
    CHECK(buffer.is_inflight(0U, 5U));
    CHECK(buffer.counter(0U, 5U) == 0U);
    CHECK(buffer.counter(1U, 7U) == 1U);
    CHECK(buffer.last_inflight_io(0U) == 0U);

    buffer.mark_used(0U, 5U);
    CHECK(buffer.last_inflight_io(0U) == 5U);
    buffer.mark_used(0U, 6U);
    CHECK(buffer.last_inflight_io(0U) == 6U);
    CHECK(buffer.slot(0U, 6U).next == 5U);
    buffer.clear(0U, 5U);
    CHECK(!buffer.is_inflight(0U, 5U));
    buffer.set_used_idx_after_clear(0U, 1U);
    CHECK(buffer.used_idx(0U) == 1U);

    auto scanned = buffer.scan_all();
    CHECK(scanned.size() == 1U);
    CHECK(scanned.front().queue == 1U);
    CHECK(scanned.front().descriptor == 7U);

    const std::size_t bytes = buffer.size();
    auto* raw = new std::uint64_t[(bytes + sizeof(std::uint64_t) - 1U) /
                                  sizeof(std::uint64_t)]();
    {
        vhost_blk::InflightBuffer initialized(
            raw, bytes, 2U, 32U, true);
        CHECK(initialized.begin(0U, 3U) == 0U);
    }
    {
        vhost_blk::InflightBuffer attached(raw, bytes, 2U, 32U, false);
        CHECK(attached.is_inflight(0U, 3U));
        CHECK(attached.counter(0U, 3U) == 0U);
        CHECK(attached.begin(1U, 4U) == 1U);
    }
    delete[] raw;
}

void test_inflight_recovery_all_crash_points() {
    const std::uint16_t queues = 2U;
    const std::uint16_t queue_size = 8U;
    const std::uint32_t request_count = 6U;
    for (std::uint32_t crash_index = 0U; crash_index < request_count;
         ++crash_index) {
        for (std::uint32_t phase = 0U; phase <= 6U; ++phase) {
            run_crash_case(CrashCase{crash_index, phase}, queues, queue_size,
                           request_count);
        }
    }
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const std::array<TestCase, 10U> tests{{
        {"validation and read-only", test_validation_and_read_only},
        {"disjoint parallelism", test_disjoint_parallelism},
        {"overlap barrier", test_overlap_barrier},
        {"overlap commit order", test_overlap_commit_order},
        {"multithreaded submitters", test_multithreaded_submitters},
        {"discard and write-zeroes", test_discard_and_write_zeroes},
        {"write-back flush and power loss",
         test_write_back_flush_and_power_loss},
        {"flush fault injection", test_flush_fault_injection},
        {"inflight lifecycle and layout", test_inflight_lifecycle_and_layout},
        {"inflight recovery all crash points",
         test_inflight_recovery_all_crash_points},
    }};

    std::size_t failures = 0U;
    for (const TestCase& test : tests) {
        try {
            test.function();
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << error.what()
                      << '\n';
        } catch (...) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": unknown exception\n";
        }
    }

    if (failures != 0U) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << tests.size() << " test(s) passed\n";
    return 0;
}
