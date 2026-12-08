#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace microdag {

class Scheduler;
class TaskContext;

struct TaskHandle {
    std::uint32_t index = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept {
        return index != std::numeric_limits<std::uint32_t>::max() && generation != 0;
    }

    constexpr bool operator==(const TaskHandle&) const = default;
};

struct SchedulerOptions {
    // Zero means std::thread::hardware_concurrency().
    unsigned worker_count = 0;
    // When false, workers wait until Scheduler::start() is called.
    // This permits a complete static DAG to be wired before execution.
    bool start_immediately = true;
};

struct SchedulerStats {
    unsigned worker_count = 0;
    std::uint64_t submitted_tasks = 0;
    std::uint64_t completed_tasks = 0;
    std::vector<std::uint64_t> worker_completed;
    std::uint64_t new_task_slots = 0;
    std::uint64_t reused_task_slots = 0;
    std::uint64_t new_edge_slots = 0;
    std::uint64_t reused_edge_slots = 0;
};

class TaskCall {
public:
    TaskCall() noexcept = default;
    ~TaskCall() { reset(); }

    TaskCall(const TaskCall&) = delete;
    TaskCall& operator=(const TaskCall&) = delete;
    TaskCall(TaskCall&&) = delete;
    TaskCall& operator=(TaskCall&&) = delete;

    template <typename Function>
    void emplace(Function&& function) {
        reset();
        using Decayed = std::decay_t<Function>;

        constexpr bool fits_inline =
            sizeof(Decayed) <= sizeof(storage_) &&
            alignof(Decayed) <= alignof(std::uintptr_t);

        if constexpr (fits_inline) {
            ::new (static_cast<void*>(storage_)) Decayed(std::forward<Function>(function));
            vtable_ = inline_vtable<Decayed>();
        } else {
            auto* heap_callable = new Decayed(std::forward<Function>(function));
            ::new (static_cast<void*>(storage_)) Decayed* (heap_callable);
            vtable_ = heap_vtable<Decayed>();
        }
    }

    void reset() noexcept {
        if (vtable_ != nullptr) {
            vtable_->destroy(storage_);
            vtable_ = nullptr;
        }
    }

    void invoke(TaskContext& context) {
        vtable_->invoke(storage_, context);
    }

private:
    struct VTable {
        void (*invoke)(void* storage, TaskContext& context);
        void (*destroy)(void* storage) noexcept;
    };

    template <typename Function>
    static void invoke_inline(void* storage, TaskContext& context) {
        Function& function = *static_cast<Function*>(storage);
        if constexpr (std::is_invocable_v<Function&, TaskContext&>) {
            std::invoke(function, context);
        } else {
            std::invoke(function);
        }
    }

    template <typename Function>
    static void destroy_inline(void* storage) noexcept {
        static_cast<Function*>(storage)->~Function();
    }

    template <typename Function>
    static void invoke_heap(void* storage, TaskContext& context) {
        Function& function = **static_cast<Function**>(storage);
        if constexpr (std::is_invocable_v<Function&, TaskContext&>) {
            std::invoke(function, context);
        } else {
            std::invoke(function);
        }
    }

    template <typename Function>
    static void destroy_heap(void* storage) noexcept {
        delete *static_cast<Function**>(storage);
    }

    template <typename Function>
    static const VTable* inline_vtable() {
        static constexpr VTable table{&invoke_inline<Function>, &destroy_inline<Function>};
        return &table;
    }

    template <typename Function>
    static const VTable* heap_vtable() {
        static constexpr VTable table{&invoke_heap<Function>, &destroy_heap<Function>};
        return &table;
    }

    const VTable* vtable_ = nullptr;
    alignas(alignof(std::uintptr_t)) std::byte storage_[24]{};
};

class TaskContext {
public:
    TaskContext(Scheduler& scheduler, std::uint32_t worker_index) noexcept;

    [[nodiscard]] Scheduler& scheduler() noexcept;
    [[nodiscard]] std::uint32_t worker_index() const noexcept;

    template <typename Function>
    TaskHandle spawn(Function&& function,
                     std::span<const TaskHandle> dependencies = {});

    template <typename Function>
    TaskHandle spawn(Function&& function,
                     std::initializer_list<TaskHandle> dependencies);

private:
    Scheduler* scheduler_;
    std::uint32_t worker_index_;
};

class Scheduler {
public:
    explicit Scheduler(SchedulerOptions options = {});
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    template <typename Function>
    TaskHandle submit(Function&& function,
                      std::span<const TaskHandle> dependencies = {}) {
        return submit_impl(std::forward<Function>(function),
                           dependencies,
                           invalid_worker);
    }

    template <typename Function>
    TaskHandle submit(Function&& function,
                      std::initializer_list<TaskHandle> dependencies) {
        return submit_impl(
            std::forward<Function>(function),
            std::span<const TaskHandle>(dependencies.begin(), dependencies.size()),
            invalid_worker);
    }

    // Waits until every submitted and runtime-spawned task has completed.
    void drain();

    // Starts workers created with SchedulerOptions::start_immediately == false.
    void start();

    // Drains all work, stops worker threads, and makes the scheduler unusable.
    void shutdown();

    [[nodiscard]] unsigned worker_count() const noexcept;
    [[nodiscard]] SchedulerStats stats() const;

private:
    static constexpr std::uint32_t invalid_worker =
        std::numeric_limits<std::uint32_t>::max();

    struct Allocation {
        TaskHandle handle;
        TaskCall* call;
    };

    Allocation allocate_task(std::uint32_t source_worker);
    TaskHandle attach_dependencies(TaskHandle target,
                                   std::span<const TaskHandle> dependencies,
                                   std::uint32_t source_worker);

    template <typename Function>
    TaskHandle submit_impl(Function&& function,
                           std::span<const TaskHandle> dependencies,
                           std::uint32_t source_worker) {
        const Allocation allocation = allocate_task(source_worker);
        allocation.call->emplace(std::forward<Function>(function));
        return attach_dependencies(allocation.handle, dependencies, source_worker);
    }

    friend class TaskContext;

    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::once_flag shutdown_once_;
};

inline TaskContext::TaskContext(Scheduler& scheduler,
                               std::uint32_t worker_index) noexcept
    : scheduler_(&scheduler), worker_index_(worker_index) {}

inline Scheduler& TaskContext::scheduler() noexcept {
    return *scheduler_;
}

inline std::uint32_t TaskContext::worker_index() const noexcept {
    return worker_index_;
}

template <typename Function>
TaskHandle TaskContext::spawn(Function&& function,
                               std::span<const TaskHandle> dependencies) {
    return scheduler_->submit_impl(
        std::forward<Function>(function), dependencies, worker_index_);
}

template <typename Function>
TaskHandle TaskContext::spawn(Function&& function,
                               std::initializer_list<TaskHandle> dependencies) {
    return scheduler_->submit_impl(
        std::forward<Function>(function),
        std::span<const TaskHandle>(dependencies.begin(), dependencies.size()),
        worker_index_);
}

}  // namespace microdag
