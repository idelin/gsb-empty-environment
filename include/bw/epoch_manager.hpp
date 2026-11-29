#ifndef BW_EPOCH_MANAGER_HPP
#define BW_EPOCH_MANAGER_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace bw {

// A small, self-contained epoch-based reclamation implementation.
//
// A thread must create a Guard before it dereferences a pointer published by a
// lock-free data structure.  Retired objects are only destroyed after every
// guard that could still have observed them has exited.
class EpochManager {
public:
    class Guard {
    public:
        Guard() noexcept = default;
        ~Guard();

        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;

        Guard(Guard&& other) noexcept;
        Guard& operator=(Guard&& other) noexcept;

    private:
        friend class EpochManager;
        explicit Guard(EpochManager* manager) noexcept;

        EpochManager* manager_ = nullptr;
        std::size_t slot_ = 0;
    };

    explicit EpochManager(std::size_t slot_count = 256);
    ~EpochManager();

    EpochManager(const EpochManager&) = delete;
    EpochManager& operator=(const EpochManager&) = delete;

    [[nodiscard]] Guard enter() noexcept;

    template <class T>
    void retire(T* pointer) {
        static_assert(sizeof(T) > 0, "cannot retire an incomplete type");
        retire_impl(pointer, [](void* raw) {
            delete static_cast<T*>(raw);
        });
    }

    // Advances the global epoch and performs as much reclamation as is safe.
    void advance();

    // Alias for advance(), matching the terminology used by several EBR APIs.
    void reclaim();

    // Destroys all retired objects immediately.  The caller must guarantee that
    // no concurrent guard exists.  This is primarily useful at shutdown.
    void reclaim_all();

    [[nodiscard]] std::size_t pending() const;
    [[nodiscard]] std::size_t active_threads() const;
    [[nodiscard]] std::uint64_t current_epoch() const noexcept;
    [[nodiscard]] std::uint64_t reclaimed_objects() const noexcept;

private:
    struct Slot {
        std::atomic<bool> in_use{false};
        std::atomic<std::uint64_t> epoch{0};
    };

    struct Retired {
        void* pointer = nullptr;
        std::uint64_t epoch = 0;
        std::function<void(void*)> deleter;
    };

    [[nodiscard]] bool pin(std::size_t& slot) noexcept;
    void unpin(std::size_t slot) noexcept;
    void retire_impl(void* pointer, std::function<void(void*)> deleter);
    [[nodiscard]] bool can_reclaim(std::uint64_t retire_epoch) const;
    void process_retired();
    void delete_retired_locked();

    std::size_t slot_count_;
    std::vector<Slot> slots_;
    std::atomic<std::uint64_t> current_epoch_{1};
    mutable std::mutex retired_mutex_;
    std::vector<Retired> retired_;
    std::atomic<std::uint64_t> reclaimed_objects_{0};
};

}  // namespace bw

#endif  // BW_EPOCH_MANAGER_HPP
