#ifndef VHOST_BLK_VIRTUAL_BLOCK_DEVICE_HPP
#define VHOST_BLK_VIRTUAL_BLOCK_DEVICE_HPP

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "vhost_blk/common.hpp"
#include "vhost_blk/memory_store.hpp"

namespace vhost_blk {

struct DeviceConfig {
    BlockLimits limits;
    std::size_t worker_threads = 0U;
    std::shared_ptr<BlockStore> store;
};

struct DeviceStats {
    std::uint64_t submitted = 0U;
    std::uint64_t completed = 0U;
    std::uint64_t rejected = 0U;
    std::uint64_t max_parallel = 0U;
};

class VirtualBlockDevice {
 public:
    explicit VirtualBlockDevice(const DeviceConfig& config)
        : limits_(config.limits),
          store_(config.store ? config.store
                              : make_default_store(config.limits)),
          worker_count_(resolve_worker_count(config.worker_threads)) {
        validate_limits();
        workers_.reserve(worker_count_);
        for (std::size_t i = 0U; i < worker_count_; ++i) {
            workers_.emplace_back(&VirtualBlockDevice::worker_loop, this);
        }
    }

    VirtualBlockDevice(const VirtualBlockDevice&) = delete;
    VirtualBlockDevice& operator=(const VirtualBlockDevice&) = delete;

    ~VirtualBlockDevice() {
        {
            std::lock_guard<std::mutex> schedule_lock(schedule_mutex_);
            accepting_ = false;
        }
        work_available_.notify_all();

        {
            std::unique_lock<std::mutex> done_lock(done_mutex_);
            done_cv_.wait(done_lock, [this]() { return outstanding_ == 0U; });
        }

        {
            std::lock_guard<std::mutex> queue_lock(queue_mutex_);
            stopping_ = true;
        }
        work_available_.notify_all();
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    const BlockLimits& limits() const {
        return limits_;
    }

    std::shared_ptr<BlockStore> store() const {
        return store_;
    }

    DeviceStats stats() const {
        DeviceStats result;
        result.submitted = submitted_.load(std::memory_order_relaxed);
        result.completed = completed_.load(std::memory_order_relaxed);
        result.rejected = rejected_.load(std::memory_order_relaxed);
        result.max_parallel = max_parallel_.load(std::memory_order_relaxed);
        return result;
    }

    std::future<Completion> submit(Request request) {
        submitted_.fetch_add(1U, std::memory_order_relaxed);
        const Status validation = validate_request(request, limits_);
        if (validation != Status::Ok) {
            rejected_.fetch_add(1U, std::memory_order_relaxed);
            std::promise<Completion> result_promise;
            auto result_future = result_promise.get_future();
            Completion completion;
            completion.id = request.id;
            completion.status = validation;
            result_promise.set_value(std::move(completion));
            completed_.fetch_add(1U, std::memory_order_relaxed);
            return result_future;
        }

        auto work = std::make_shared<WorkItem>();
        work->request = std::move(request);
        work->result_future = work->result_promise.get_future();
        work->done_future = work->done_promise.get_future().share();

        {
            std::lock_guard<std::mutex> schedule_lock(schedule_mutex_);
            if (!accepting_) {
                throw std::runtime_error("VirtualBlockDevice is stopping");
            }
            work->sequence = next_sequence_++;
            collect_dependencies(*work);
            active_.push_back(ActiveEntry{
                work->sequence, is_mutating(work->request.operation),
                work->request.operation == Operation::Flush, work->request.ranges,
                work->done_future});
            {
                std::lock_guard<std::mutex> done_lock(done_mutex_);
                ++outstanding_;
            }
            {
                std::lock_guard<std::mutex> queue_lock(queue_mutex_);
                ready_queue_.push_back(work);
            }
        }
        work_available_.notify_one();
        return std::move(work->result_future);
    }

    Completion submit_and_wait(Request request) {
        return submit(std::move(request)).get();
    }

    std::future<Completion> read(std::uint16_t queue,
                                 std::uint16_t descriptor,
                                 std::uint64_t sector,
                                 std::uint32_t count,
                                 std::uint64_t id = 0U) {
        Request request;
        request.id = id;
        request.queue_index = queue;
        request.descriptor_index = descriptor;
        request.operation = Operation::Read;
        request.ranges.emplace_back(sector, count);
        return submit(std::move(request));
    }

    std::future<Completion> write(std::uint16_t queue,
                                  std::uint16_t descriptor,
                                  std::uint64_t sector,
                                  std::uint32_t count,
                                  std::vector<std::uint8_t> payload,
                                  std::uint64_t id = 0U) {
        Request request;
        request.id = id;
        request.queue_index = queue;
        request.descriptor_index = descriptor;
        request.operation = Operation::Write;
        request.ranges.emplace_back(sector, count);
        request.payload = std::move(payload);
        return submit(std::move(request));
    }

    std::future<Completion> flush(std::uint16_t queue = 0U,
                                  std::uint16_t descriptor = 0U,
                                  std::uint64_t id = 0U) {
        Request request;
        request.id = id;
        request.queue_index = queue;
        request.descriptor_index = descriptor;
        request.operation = Operation::Flush;
        return submit(std::move(request));
    }

    void simulate_power_loss() {
        {
            std::lock_guard<std::mutex> schedule_lock(schedule_mutex_);
            accepting_ = false;
        }
        {
            std::unique_lock<std::mutex> done_lock(done_mutex_);
            done_cv_.wait(done_lock, [this]() { return outstanding_ == 0U; });
        }
        store_->simulate_power_loss();
        {
            std::lock_guard<std::mutex> schedule_lock(schedule_mutex_);
            accepting_ = true;
        }
    }

 private:
    struct WorkItem {
        Request request;
        std::uint64_t sequence = 0U;
        std::vector<std::shared_future<void>> dependencies;
        std::promise<Completion> result_promise;
        std::future<Completion> result_future;
        std::promise<void> done_promise;
        std::shared_future<void> done_future;
    };

    struct ActiveEntry {
        std::uint64_t sequence;
        bool mutating;
        bool flush;
        std::vector<Range> ranges;
        std::shared_future<void> done;
    };

    static std::size_t resolve_worker_count(std::size_t requested) {
        if (requested != 0U) {
            return requested;
        }
        std::size_t hardware = static_cast<std::size_t>(
            std::thread::hardware_concurrency());
        return hardware == 0U ? 1U : hardware;
    }

    static std::shared_ptr<BlockStore> make_default_store(
        const BlockLimits& limits) {
        return std::make_shared<MemoryBlockStore>(
            MemoryStoreOptions{limits.capacity_sectors, true, 256U});
    }

    void validate_limits() const {
        if (limits_.queue_count == 0U || limits_.queue_size == 0U ||
            limits_.max_segments == 0U || limits_.alignment_sectors == 0U) {
            throw std::invalid_argument("invalid block limits");
        }
    }

    void collect_dependencies(WorkItem& work) const {
        const bool request_mutating = is_mutating(work.request.operation);
        const bool request_flush = work.request.operation == Operation::Flush;

        for (const ActiveEntry& active : active_) {
            bool wait = false;
            if (request_flush) {
                wait = active.mutating || active.flush;
            } else if (!active.ranges.empty()) {
                const bool active_conflict =
                    active.mutating || request_mutating;
                wait = active_conflict &&
                       request_sets_overlap(work.request.ranges, active.ranges);
            }
            if (wait) {
                work.dependencies.push_back(active.done);
            }
        }
    }

    void worker_loop() {
        for (;;) {
            std::shared_ptr<WorkItem> work;
            {
                std::unique_lock<std::mutex> queue_lock(queue_mutex_);
                work_available_.wait(queue_lock, [this]() {
                    return stopping_ || !ready_queue_.empty();
                });
                if (stopping_ && ready_queue_.empty()) {
                    return;
                }
                work = ready_queue_.front();
                ready_queue_.pop_front();
            }

            for (const std::shared_future<void>& dependency :
                 work->dependencies) {
                dependency.wait();
            }

            execute_work(*work);
        }
    }

    void execute_work(WorkItem& work) {
        const std::uint64_t now_running =
            running_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        update_peak(now_running);

        Completion completion;
        completion.id = work.request.id;
        try {
            completion = store_->execute(work.request);
        } catch (const std::exception&) {
            completion.id = work.request.id;
            completion.status = Status::IoError;
        } catch (...) {
            completion.id = work.request.id;
            completion.status = Status::IoError;
        }

        running_.fetch_sub(1U, std::memory_order_acq_rel);

        {
            std::lock_guard<std::mutex> schedule_lock(schedule_mutex_);
            auto found = std::find_if(
                active_.begin(), active_.end(),
                [&work](const ActiveEntry& entry) {
                    return entry.sequence == work.sequence;
                });
            if (found != active_.end()) {
                active_.erase(found);
            }
        }

        work.done_promise.set_value();
        work.result_promise.set_value(std::move(completion));
        completed_.fetch_add(1U, std::memory_order_relaxed);

        {
            std::lock_guard<std::mutex> done_lock(done_mutex_);
            --outstanding_;
        }
        done_cv_.notify_all();
    }

    void update_peak(std::uint64_t candidate) {
        std::uint64_t observed =
            max_parallel_.load(std::memory_order_relaxed);
        while (observed < candidate &&
               !max_parallel_.compare_exchange_weak(
                   observed, candidate, std::memory_order_relaxed,
                   std::memory_order_relaxed)) {
        }
    }

    BlockLimits limits_;
    std::shared_ptr<BlockStore> store_;
    std::size_t worker_count_;
    std::vector<std::thread> workers_;

    std::mutex schedule_mutex_;
    std::vector<ActiveEntry> active_;
    std::uint64_t next_sequence_ = 0U;
    bool accepting_ = true;

    std::mutex queue_mutex_;
    std::condition_variable work_available_;
    std::deque<std::shared_ptr<WorkItem>> ready_queue_;
    bool stopping_ = false;

    std::mutex done_mutex_;
    std::condition_variable done_cv_;
    std::size_t outstanding_ = 0U;

    std::atomic<std::uint64_t> running_{0U};
    std::atomic<std::uint64_t> max_parallel_{0U};
    std::atomic<std::uint64_t> submitted_{0U};
    std::atomic<std::uint64_t> completed_{0U};
    std::atomic<std::uint64_t> rejected_{0U};
};

}  // namespace vhost_blk

#endif  // VHOST_BLK_VIRTUAL_BLOCK_DEVICE_HPP
