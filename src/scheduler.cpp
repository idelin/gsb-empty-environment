#include "microdag/scheduler.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <semaphore>
#include <thread>
#include <vector>

namespace microdag {
namespace {

constexpr std::uint32_t INVALID_ID = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint32_t QUEUE_RETRY = INVALID_ID - 1;

constexpr std::uint32_t BLOCK_SHIFT = 20;
constexpr std::uint32_t BLOCK_SIZE = 1u << BLOCK_SHIFT;
constexpr std::uint32_t BLOCK_OFFSET_MASK = BLOCK_SIZE - 1;
constexpr std::uint32_t MAX_BLOCKS = 1024;

constexpr std::size_t DEQUE_SHIFT = 16;
constexpr std::size_t DEQUE_CAPACITY = 1u << DEQUE_SHIFT;
constexpr std::size_t DEQUE_MASK = DEQUE_CAPACITY - 1;
constexpr std::uint32_t STEAL_RETRIES = 8;
constexpr unsigned EDGE_LOCK_SHARDS = 64;

class WorkStealingDeque {
public:
    WorkStealingDeque() : cells_(DEQUE_CAPACITY) {}

    bool push(std::uint32_t value) noexcept {
        const std::size_t bottom = bottom_.load(std::memory_order_relaxed);
        const std::size_t top = top_.load(std::memory_order_acquire);
        if (bottom < top || bottom - top >= DEQUE_CAPACITY) {
            return false;
        }

        cells_[bottom & DEQUE_MASK].store(value, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        bottom_.store(bottom + 1, std::memory_order_release);
        return true;
    }

    std::uint32_t pop_owner() noexcept {
        std::size_t bottom = bottom_.load(std::memory_order_relaxed);
        if (bottom == 0) {
            return INVALID_ID;
        }

        --bottom;
        bottom_.store(bottom, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);

        std::size_t top = top_.load(std::memory_order_relaxed);
        if (top <= bottom) {
            std::uint32_t value =
                cells_[bottom & DEQUE_MASK].load(std::memory_order_relaxed);

            if (top == bottom) {
                if (!top_.compare_exchange_strong(top,
                                                  top + 1,
                                                  std::memory_order_seq_cst,
                                                  std::memory_order_relaxed)) {
                    value = INVALID_ID;
                }
                bottom_.store(bottom + 1, std::memory_order_relaxed);
            }
            return value;
        }

        bottom_.store(bottom + 1, std::memory_order_relaxed);
        return INVALID_ID;
    }

    std::uint32_t steal() noexcept {
        std::size_t top = top_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const std::size_t bottom = bottom_.load(std::memory_order_acquire);

        if (top >= bottom) {
            return INVALID_ID;
        }

        const std::uint32_t value =
            cells_[top & DEQUE_MASK].load(std::memory_order_acquire);
        if (!top_.compare_exchange_weak(top,
                                       top + 1,
                                       std::memory_order_seq_cst,
                                       std::memory_order_relaxed)) {
            return QUEUE_RETRY;
        }
        return value;
    }

private:
    std::atomic<std::size_t> bottom_{0};
    std::atomic<std::size_t> top_{0};
    std::vector<std::atomic<std::uint32_t>> cells_;
};

struct TaskSlot {
    TaskCall call;
    std::atomic<std::uint32_t> remaining{0};
    std::atomic<std::uint32_t> successor_head{INVALID_ID};
    std::atomic<std::uint32_t> generation{0};
    std::atomic<std::uint32_t> completed{0};
    std::atomic<std::uint64_t> free_link{0};
    std::atomic<std::uint64_t> ready_link{0};
};

struct EdgeSlot {
    std::atomic<std::uint32_t> target{INVALID_ID};
    std::atomic<std::uint32_t> next{INVALID_ID};
    std::atomic<std::uint32_t> generation{0};
    std::atomic<std::uint64_t> free_link{0};
};

struct TaskBlock {
    std::unique_ptr<TaskSlot[]> slots;
    std::atomic<std::uint32_t> cursor{0};

    TaskBlock() : slots(std::make_unique<TaskSlot[]>(BLOCK_SIZE)) {}
};

struct EdgeBlock {
    std::unique_ptr<EdgeSlot[]> edges;
    std::atomic<std::uint32_t> cursor{0};

    EdgeBlock() : edges(std::make_unique<EdgeSlot[]>(BLOCK_SIZE)) {}
};

struct Worker {
    std::uint32_t index;
    WorkStealingDeque deque;
    std::counting_semaphore<> wake{0};
    std::atomic<std::uint64_t> completed{0};
    std::atomic<std::uint64_t> task_free_head{0};
    std::atomic<std::uint64_t> edge_free_head{0};
    std::thread thread;

    explicit Worker(std::uint32_t worker_index) : index(worker_index) {}
};

std::uint64_t pack_tagged(std::uint32_t tag, std::uint32_t id) noexcept {
    return (static_cast<std::uint64_t>(tag) << 32) | id;
}

}  // namespace

struct Scheduler::Impl {
    SchedulerOptions options;
    Scheduler* owner;
    unsigned worker_count = 1;

    std::vector<std::unique_ptr<Worker>> workers;

    std::array<std::atomic<TaskBlock*>, MAX_BLOCKS> task_blocks{};
    std::array<std::atomic<EdgeBlock*>, MAX_BLOCKS> edge_blocks{};
    std::mutex block_mutex;
    std::atomic<std::uint32_t> active_task_block{0};
    std::atomic<std::uint32_t> active_edge_block{0};

    std::atomic<std::uint64_t> ready_head{0};
    std::atomic<std::uint32_t> ready_tag{1};

    std::atomic<std::uint64_t> outstanding{0};
    std::atomic<std::uint64_t> submitted{0};
    std::atomic<std::uint64_t> new_task_slots{0};
    std::atomic<std::uint64_t> reused_task_slots{0};
    std::atomic<std::uint64_t> new_edge_slots{0};
    std::atomic<std::uint64_t> reused_edge_slots{0};
    std::atomic<std::uint32_t> submit_round_robin{0};
    std::atomic<bool> stopping{false};
    std::atomic<bool> started{false};
    std::counting_semaphore<> start_gate{0};

    std::mutex drain_mutex;
    std::condition_variable drain_condition;
    std::array<std::mutex, EDGE_LOCK_SHARDS> dependency_locks;

    Impl(SchedulerOptions scheduler_options, Scheduler* scheduler_owner)
        : options(scheduler_options), owner(scheduler_owner) {
        worker_count = options.worker_count == 0
                          ? std::thread::hardware_concurrency()
                          : options.worker_count;
        if (worker_count == 0) {
            worker_count = 1;
        }
        if (worker_count > 256) {
            worker_count = 256;
        }

        for (auto& block : task_blocks) {
            block.store(nullptr, std::memory_order_relaxed);
        }
        for (auto& block : edge_blocks) {
            block.store(nullptr, std::memory_order_relaxed);
        }
        task_blocks[0].store(new TaskBlock(), std::memory_order_release);
        edge_blocks[0].store(new EdgeBlock(), std::memory_order_release);

        workers.reserve(worker_count);
        for (unsigned index = 0; index < worker_count; ++index) {
            workers.push_back(std::make_unique<Worker>(static_cast<std::uint32_t>(index)));
        }
        for (auto& worker : workers) {
            worker->thread = std::thread([this, worker_index = worker->index] {
                worker_loop(worker_index);
            });
        }

        if (options.start_immediately) {
            start();
        }
    }

    ~Impl() {
        for (auto& block : task_blocks) {
            delete block.load(std::memory_order_acquire);
        }
        for (auto& block : edge_blocks) {
            delete block.load(std::memory_order_acquire);
        }
    }

    [[nodiscard]] TaskSlot& task_slot(std::uint32_t id) noexcept {
        const std::uint32_t block_index = id >> BLOCK_SHIFT;
        const std::uint32_t offset = id & BLOCK_OFFSET_MASK;
        return task_blocks[block_index].load(std::memory_order_acquire)->slots[offset];
    }

    [[nodiscard]] EdgeSlot& edge_slot(std::uint32_t id) noexcept {
        const std::uint32_t block_index = id >> BLOCK_SHIFT;
        const std::uint32_t offset = id & BLOCK_OFFSET_MASK;
        return edge_blocks[block_index].load(std::memory_order_acquire)->edges[offset];
    }

    [[nodiscard]] static std::uint32_t encode_id(std::uint32_t block,
                                                std::uint32_t offset) noexcept {
        return (block << BLOCK_SHIFT) | offset;
    }

    std::uint32_t pop_worker_task_free(std::uint32_t worker_index) noexcept {
        Worker& worker = *workers[worker_index];
        std::uint64_t head = worker.task_free_head.load(std::memory_order_acquire);
        while (head != 0) {
            const std::uint32_t id = static_cast<std::uint32_t>(head);
            const std::uint64_t next =
                task_slot(id).free_link.load(std::memory_order_acquire);
            if (worker.task_free_head.compare_exchange_weak(
                    head, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return id;
            }
        }
        return INVALID_ID;
    }

    void push_worker_task_free(std::uint32_t worker_index, std::uint32_t id) noexcept {
        Worker& worker = *workers[worker_index];
        TaskSlot& slot = task_slot(id);
        std::uint64_t head = worker.task_free_head.load(std::memory_order_acquire);
        while (true) {
            const std::uint32_t generation =
                slot.generation.load(std::memory_order_relaxed);
            slot.free_link.store(head, std::memory_order_release);
            const std::uint64_t next = pack_tagged(generation, id);
            if (worker.task_free_head.compare_exchange_weak(
                    head, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
        }
    }

    std::uint32_t pop_worker_edge_free(std::uint32_t worker_index) noexcept {
        Worker& worker = *workers[worker_index];
        std::uint64_t head = worker.edge_free_head.load(std::memory_order_acquire);
        while (head != 0) {
            const std::uint32_t id = static_cast<std::uint32_t>(head);
            const std::uint64_t next =
                edge_slot(id).free_link.load(std::memory_order_acquire);
            if (worker.edge_free_head.compare_exchange_weak(
                    head, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return id;
            }
        }
        return INVALID_ID;
    }

    void push_worker_edge_free(std::uint32_t worker_index, std::uint32_t id) noexcept {
        Worker& worker = *workers[worker_index];
        EdgeSlot& slot = edge_slot(id);
        std::uint64_t head = worker.edge_free_head.load(std::memory_order_acquire);
        while (true) {
            const std::uint32_t generation =
                slot.generation.load(std::memory_order_relaxed);
            slot.free_link.store(head, std::memory_order_release);
            const std::uint64_t next = pack_tagged(generation, id);
            if (worker.edge_free_head.compare_exchange_weak(
                    head, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
        }
    }

    std::uint32_t acquire_recycled_task(std::uint32_t source_worker) noexcept {
        if (source_worker < worker_count) {
            const std::uint32_t local = pop_worker_task_free(source_worker);
            if (local != INVALID_ID) {
                return local;
            }
        }
        if (!started.load(std::memory_order_acquire)) {
            return INVALID_ID;
        }

        const std::uint32_t start =
            submit_round_robin.fetch_add(1, std::memory_order_relaxed) % worker_count;
        for (std::uint32_t offset = 0; offset < worker_count; ++offset) {
            const std::uint32_t worker_index = (start + offset) % worker_count;
            if (worker_index == source_worker) {
                continue;
            }
            const std::uint32_t recycled = pop_worker_task_free(worker_index);
            if (recycled != INVALID_ID) {
                return recycled;
            }
        }
        return INVALID_ID;
    }

    std::uint32_t acquire_recycled_edge(std::uint32_t source_worker) noexcept {
        if (source_worker < worker_count) {
            const std::uint32_t local = pop_worker_edge_free(source_worker);
            if (local != INVALID_ID) {
                return local;
            }
        }
        if (!started.load(std::memory_order_acquire)) {
            return INVALID_ID;
        }

        const std::uint32_t start =
            submit_round_robin.fetch_add(1, std::memory_order_relaxed) % worker_count;
        for (std::uint32_t offset = 0; offset < worker_count; ++offset) {
            const std::uint32_t worker_index = (start + offset) % worker_count;
            if (worker_index == source_worker) {
                continue;
            }
            const std::uint32_t recycled = pop_worker_edge_free(worker_index);
            if (recycled != INVALID_ID) {
                return recycled;
            }
        }
        return INVALID_ID;
    }

    std::uint32_t allocate_task_id(std::uint32_t source_worker) {
        const std::uint32_t recycled = acquire_recycled_task(source_worker);
        if (recycled != INVALID_ID) {
            reused_task_slots.fetch_add(1, std::memory_order_relaxed);
            return recycled;
        }

        while (true) {
            const std::uint32_t block_index =
                active_task_block.load(std::memory_order_acquire);
            TaskBlock* block = task_blocks[block_index].load(std::memory_order_acquire);
            const std::uint32_t offset = block->cursor.fetch_add(1, std::memory_order_relaxed);
            if (offset < BLOCK_SIZE) {
                new_task_slots.fetch_add(1, std::memory_order_relaxed);
                return encode_id(block_index, offset);
            }

            std::lock_guard<std::mutex> lock(block_mutex);
            const std::uint32_t current = active_task_block.load(std::memory_order_acquire);
            if (current == block_index) {
                if (current + 1 >= MAX_BLOCKS) {
                    throw std::bad_alloc();
                }
                auto* next_block = new TaskBlock();
                task_blocks[current + 1].store(next_block, std::memory_order_release);
                active_task_block.store(current + 1, std::memory_order_release);
            }
        }
    }

    std::uint32_t allocate_edge_id(std::uint32_t source_worker) {
        const std::uint32_t recycled = acquire_recycled_edge(source_worker);
        if (recycled != INVALID_ID) {
            reused_edge_slots.fetch_add(1, std::memory_order_relaxed);
            return recycled;
        }

        while (true) {
            const std::uint32_t block_index =
                active_edge_block.load(std::memory_order_acquire);
            EdgeBlock* block = edge_blocks[block_index].load(std::memory_order_acquire);
            const std::uint32_t offset = block->cursor.fetch_add(1, std::memory_order_relaxed);
            if (offset < BLOCK_SIZE) {
                new_edge_slots.fetch_add(1, std::memory_order_relaxed);
                return encode_id(block_index, offset);
            }

            std::lock_guard<std::mutex> lock(block_mutex);
            const std::uint32_t current = active_edge_block.load(std::memory_order_acquire);
            if (current == block_index) {
                if (current + 1 >= MAX_BLOCKS) {
                    throw std::bad_alloc();
                }
                auto* next_block = new EdgeBlock();
                edge_blocks[current + 1].store(next_block, std::memory_order_release);
                active_edge_block.store(current + 1, std::memory_order_release);
            }
        }
    }

    Scheduler::Allocation allocate_task(std::uint32_t source_worker) {
        submitted.fetch_add(1, std::memory_order_relaxed);
        outstanding.fetch_add(1, std::memory_order_acq_rel);

        const std::uint32_t id = allocate_task_id(source_worker);
        TaskSlot& slot = task_slot(id);
        const std::uint32_t generation =
            slot.generation.fetch_add(1, std::memory_order_acq_rel) + 1;
        slot.remaining.store(0, std::memory_order_relaxed);
        slot.successor_head.store(INVALID_ID, std::memory_order_relaxed);
        slot.completed.store(0, std::memory_order_relaxed);
        return {TaskHandle{id, generation}, &slot.call};
    }

    void push_ready_global(std::uint32_t id) noexcept {
        TaskSlot& slot = task_slot(id);
        std::uint64_t head = ready_head.load(std::memory_order_acquire);
        while (true) {
            const std::uint32_t tag = ready_tag.fetch_add(1, std::memory_order_relaxed);
            slot.ready_link.store(head, std::memory_order_release);
            const std::uint64_t next = pack_tagged(tag, id);
            if (ready_head.compare_exchange_weak(
                    head, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
        }
    }

    std::uint32_t pop_ready_global() noexcept {
        std::uint64_t head = ready_head.load(std::memory_order_acquire);
        while (head != 0) {
            const std::uint32_t id = static_cast<std::uint32_t>(head);
            const std::uint64_t next =
                task_slot(id).ready_link.load(std::memory_order_acquire);
            if (ready_head.compare_exchange_weak(
                    head, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
                return id;
            }
        }
        return INVALID_ID;
    }

    void release_one_wake() noexcept {
        const std::uint32_t index =
            submit_round_robin.fetch_add(1, std::memory_order_relaxed) % worker_count;
        workers[index]->wake.release();
    }

    void publish_ready(std::uint32_t id, std::uint32_t source_worker) noexcept {
        if (source_worker < worker_count) {
            if (workers[source_worker]->deque.push(id)) {
                return;
            }
        }
        push_ready_global(id);
        release_one_wake();
    }

    void satisfy_dependency(std::uint32_t target_id,
                            std::uint32_t source_worker) noexcept {
        TaskSlot& target = task_slot(target_id);
        const std::uint32_t previous =
            target.remaining.fetch_sub(1, std::memory_order_acq_rel);
        if (previous == 1) {
            publish_ready(target_id, source_worker);
        }
    }

    void register_dependency(const TaskHandle& predecessor,
                             const TaskHandle& target,
                             std::uint32_t source_worker) {
        std::mutex& lock = dependency_locks[predecessor.index & (EDGE_LOCK_SHARDS - 1)];
        std::lock_guard<std::mutex> guard(lock);

        TaskSlot& predecessor_slot = task_slot(predecessor.index);
        if (predecessor_slot.generation.load(std::memory_order_acquire) !=
                predecessor.generation ||
            predecessor_slot.completed.load(std::memory_order_acquire) != 0) {
            satisfy_dependency(target.index, source_worker);
            return;
        }

        const std::uint32_t edge_id = allocate_edge_id(source_worker);
        EdgeSlot& edge = edge_slot(edge_id);
        edge.generation.fetch_add(1, std::memory_order_acq_rel);
        edge.target.store(target.index, std::memory_order_relaxed);
        edge.next.store(predecessor_slot.successor_head.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
        predecessor_slot.successor_head.store(edge_id, std::memory_order_release);
    }

    TaskHandle attach_dependencies(TaskHandle target,
                                   std::span<const TaskHandle> dependencies,
                                   std::uint32_t source_worker) {
        TaskSlot& target_slot = task_slot(target.index);
        target_slot.remaining.store(static_cast<std::uint32_t>(dependencies.size()),
                                    std::memory_order_release);

        for (const TaskHandle& dependency : dependencies) {
            register_dependency(dependency, target, source_worker);
        }

        if (dependencies.empty()) {
            publish_ready(target.index, source_worker);
        }
        return target;
    }

    std::uint32_t notify_successors(std::uint32_t predecessor_id,
                                    std::uint32_t worker_index) {
        std::mutex& lock =
            dependency_locks[predecessor_id & (EDGE_LOCK_SHARDS - 1)];
        std::lock_guard<std::mutex> guard(lock);

        TaskSlot& predecessor = task_slot(predecessor_id);
        std::uint32_t edge_id =
            predecessor.successor_head.load(std::memory_order_relaxed);
        predecessor.successor_head.store(INVALID_ID, std::memory_order_relaxed);
        std::uint32_t inline_continuation = INVALID_ID;

        while (edge_id != INVALID_ID) {
            EdgeSlot& edge = edge_slot(edge_id);
            const std::uint32_t target_id = edge.target.load(std::memory_order_relaxed);
            const std::uint32_t next_edge = edge.next.load(std::memory_order_relaxed);

            const std::uint32_t previous =
                task_slot(target_id).remaining.fetch_sub(1, std::memory_order_acq_rel);
            if (previous == 1) {
                if (inline_continuation == INVALID_ID) {
                    inline_continuation = target_id;
                } else {
                    publish_ready(target_id, worker_index);
                }
            }

            push_worker_edge_free(worker_index, edge_id);
            edge_id = next_edge;
        }

        predecessor.completed.store(1, std::memory_order_release);
        return inline_continuation;
    }

    std::uint32_t find_work(std::uint32_t worker_index) {
        Worker& self = *workers[worker_index];

        const std::uint32_t local = self.deque.pop_owner();
        if (local != INVALID_ID) {
            return local;
        }

        const std::uint32_t global = pop_ready_global();
        if (global != INVALID_ID) {
            return global;
        }

        for (std::uint32_t offset = 1; offset <= worker_count; ++offset) {
            const std::uint32_t victim = (worker_index + offset) % worker_count;
            for (std::uint32_t attempt = 0; attempt < STEAL_RETRIES; ++attempt) {
                const std::uint32_t stolen = workers[victim]->deque.steal();
                if (stolen == QUEUE_RETRY) {
                    continue;
                }
                if (stolen != INVALID_ID) {
                    return stolen;
                }
                break;
            }
        }

        return INVALID_ID;
    }

    std::uint32_t execute_task(std::uint32_t task_id, std::uint32_t worker_index) {
        TaskSlot& slot = task_slot(task_id);
        TaskContext context(*owner, worker_index);

        slot.call.invoke(context);
        const std::uint32_t continuation =
            notify_successors(task_id, worker_index);
        slot.call.reset();

        workers[worker_index]->completed.fetch_add(1, std::memory_order_relaxed);
        push_worker_task_free(worker_index, task_id);

        if (outstanding.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> guard(drain_mutex);
            drain_condition.notify_all();
        }
        return continuation;
    }

    void worker_loop(std::uint32_t worker_index) {
        Worker& worker = *workers[worker_index];
        start_gate.acquire();

        std::uint32_t task_id = find_work(worker_index);
        while (true) {
            if (task_id != INVALID_ID) {
                const std::uint32_t continuation =
                    execute_task(task_id, worker_index);
                if (continuation != INVALID_ID) {
                    task_id = continuation;
                    continue;
                }
                task_id = find_work(worker_index);
                continue;
            }

            if (stopping.load(std::memory_order_acquire)) {
                return;
            }

            worker.wake.acquire();
            task_id = find_work(worker_index);
        }
    }

    void drain() {
        std::unique_lock<std::mutex> lock(drain_mutex);
        drain_condition.wait(lock, [this] {
            return outstanding.load(std::memory_order_acquire) == 0;
        });
    }

    void start() {
        bool expected = false;
        if (started.compare_exchange_strong(expected, true,
                                           std::memory_order_acq_rel,
                                           std::memory_order_relaxed)) {
            for (unsigned index = 0; index < worker_count; ++index) {
                start_gate.release();
            }
        }
    }

    void stop_workers() {
        stopping.store(true, std::memory_order_release);
        for (auto& worker : workers) {
            worker->wake.release();
        }
        for (auto& worker : workers) {
            if (worker->thread.joinable()) {
                worker->thread.join();
            }
        }
    }

    [[nodiscard]] SchedulerStats stats() const {
        SchedulerStats result;
        result.worker_count = worker_count;
        result.worker_completed.resize(worker_count, 0);
        result.submitted_tasks = submitted.load(std::memory_order_relaxed);
        result.new_task_slots = new_task_slots.load(std::memory_order_relaxed);
        result.reused_task_slots = reused_task_slots.load(std::memory_order_relaxed);
        result.new_edge_slots = new_edge_slots.load(std::memory_order_relaxed);
        result.reused_edge_slots = reused_edge_slots.load(std::memory_order_relaxed);
        for (const auto& worker : workers) {
            result.completed_tasks +=
                worker->completed.load(std::memory_order_relaxed);
            result.worker_completed[worker->index] =
                worker->completed.load(std::memory_order_relaxed);
        }
        return result;
    }
};

Scheduler::Scheduler(SchedulerOptions options)
    : impl_(std::make_unique<Impl>(options, this)) {}

Scheduler::~Scheduler() {
    shutdown();
}

unsigned Scheduler::worker_count() const noexcept {
    return impl_->worker_count;
}

SchedulerStats Scheduler::stats() const {
    return impl_->stats();
}

void Scheduler::drain() {
    impl_->drain();
}

void Scheduler::start() {
    impl_->start();
}

void Scheduler::shutdown() {
    std::call_once(shutdown_once_, [this] {
        impl_->start();
        impl_->drain();
        impl_->stop_workers();
    });
}

Scheduler::Allocation Scheduler::allocate_task(std::uint32_t source_worker) {
    return impl_->allocate_task(source_worker);
}

TaskHandle Scheduler::attach_dependencies(TaskHandle target,
                                          std::span<const TaskHandle> dependencies,
                                          std::uint32_t source_worker) {
    return impl_->attach_dependencies(target, dependencies, source_worker);
}

}  // namespace microdag
