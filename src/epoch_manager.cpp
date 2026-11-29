#include "bw/epoch_manager.hpp"

#include <thread>

namespace bw {

EpochManager::Guard::Guard(EpochManager* manager) noexcept : manager_(manager) {
    if (manager_ != nullptr) {
        while (!manager_->pin(slot_)) {
            std::this_thread::yield();
        }
    }
}

EpochManager::Guard::~Guard() {
    if (manager_ != nullptr) {
        manager_->unpin(slot_);
        manager_->advance();
    }
}

EpochManager::Guard::Guard(Guard&& other) noexcept
    : manager_(other.manager_), slot_(other.slot_) {
    other.manager_ = nullptr;
    other.slot_ = 0;
}

EpochManager::Guard& EpochManager::Guard::operator=(Guard&& other) noexcept {
    if (this != &other) {
        if (manager_ != nullptr) {
            manager_->unpin(slot_);
            manager_->advance();
        }
        manager_ = other.manager_;
        slot_ = other.slot_;
        other.manager_ = nullptr;
        other.slot_ = 0;
    }
    return *this;
}

EpochManager::EpochManager(std::size_t slot_count)
    : slot_count_(slot_count == 0 ? 1 : slot_count), slots_(slot_count_) {}

EpochManager::~EpochManager() {
    reclaim_all();
}

EpochManager::Guard EpochManager::enter() noexcept {
    return Guard(this);
}

bool EpochManager::pin(std::size_t& slot) noexcept {
    for (std::size_t index = 0; index < slot_count_; ++index) {
        bool expected = false;
        if (slots_[index].in_use.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            slot = index;
            // The global epoch can only move forward.  Loading it after the
            // slot is reserved means no pointer loaded later can be older than
            // this pin.
            const std::uint64_t epoch =
                current_epoch_.load(std::memory_order_acquire);
            slots_[index].epoch.store(epoch, std::memory_order_release);
            return true;
        }
    }
    return false;
}

void EpochManager::unpin(std::size_t slot) noexcept {
    slots_[slot].epoch.store(0, std::memory_order_release);
    slots_[slot].in_use.store(false, std::memory_order_release);
}

void EpochManager::retire_impl(void* pointer, std::function<void(void*)> deleter) {
    if (pointer == nullptr) {
        return;
    }
    const std::uint64_t epoch = current_epoch_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(retired_mutex_);
        retired_.push_back(Retired{pointer, epoch, std::move(deleter)});
    }
}

bool EpochManager::can_reclaim(std::uint64_t retire_epoch) const {
    for (const Slot& slot : slots_) {
        if (!slot.in_use.load(std::memory_order_acquire)) {
            continue;
        }
        const std::uint64_t pinned = slot.epoch.load(std::memory_order_acquire);
        if (pinned == 0 || pinned <= retire_epoch) {
            return false;
        }
    }
    return true;
}

void EpochManager::process_retired() {
    std::vector<Retired> ready;
    {
        std::lock_guard<std::mutex> lock(retired_mutex_);
        std::size_t output = 0;
        for (std::size_t index = 0; index < retired_.size(); ++index) {
            if (can_reclaim(retired_[index].epoch)) {
                ready.push_back(std::move(retired_[index]));
            } else {
                if (output != index) {
                    retired_[output] = std::move(retired_[index]);
                }
                ++output;
            }
        }
        retired_.resize(output);
    }

    for (Retired& item : ready) {
        item.deleter(item.pointer);
        reclaimed_objects_.fetch_add(1, std::memory_order_relaxed);
    }
}

void EpochManager::advance() {
    current_epoch_.fetch_add(1, std::memory_order_acq_rel);
    process_retired();
}

void EpochManager::reclaim() {
    advance();
}

void EpochManager::delete_retired_locked() {
    std::vector<Retired> local;
    {
        std::lock_guard<std::mutex> lock(retired_mutex_);
        local.swap(retired_);
    }
    for (Retired& item : local) {
        item.deleter(item.pointer);
        reclaimed_objects_.fetch_add(1, std::memory_order_relaxed);
    }
}

void EpochManager::reclaim_all() {
    if (active_threads() == 0) {
        delete_retired_locked();
    } else {
        process_retired();
    }
}

std::size_t EpochManager::pending() const {
    std::lock_guard<std::mutex> lock(retired_mutex_);
    return retired_.size();
}

std::size_t EpochManager::active_threads() const {
    std::size_t active = 0;
    for (const Slot& slot : slots_) {
        if (slot.in_use.load(std::memory_order_acquire)) {
            ++active;
        }
    }
    return active;
}

std::uint64_t EpochManager::current_epoch() const noexcept {
    return current_epoch_.load(std::memory_order_acquire);
}

std::uint64_t EpochManager::reclaimed_objects() const noexcept {
    return reclaimed_objects_.load(std::memory_order_relaxed);
}

}  // namespace bw
