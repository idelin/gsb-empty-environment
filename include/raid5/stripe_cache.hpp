#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

#include "raid5/types.hpp"

namespace raid5 {

enum class StripeState : uint8_t {
    Clean = 0,
    Dirty = 1,
    Flushing = 2
};

inline const char* stripe_state_name(StripeState state) {
    switch (state) {
        case StripeState::Clean: return "Clean";
        case StripeState::Dirty: return "Dirty";
        case StripeState::Flushing: return "Flushing";
    }
    return "Unknown";
}

class StripeEntry {
public:
    explicit StripeEntry(uint64_t stripe) : stripe_(stripe) {}

    uint64_t stripe() const { return stripe_; }

    StripeState state() const {
        std::lock_guard<std::mutex> lock(data_mutex_);
        return state_;
    }

    void merge(uint64_t stripe_key, const uint8_t* data, std::size_t size) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        Bytes block(data, data + size);
        dirty_[stripe_key] = std::move(block);
        state_ = StripeState::Dirty;
    }

    std::unordered_map<uint64_t, Bytes> drain_for_flush() {
        std::lock_guard<std::mutex> lock(data_mutex_);
        std::unordered_map<uint64_t, Bytes> generation;
        generation.swap(dirty_);
        dirty_.clear();
        state_ = generation.empty() ? StripeState::Clean : StripeState::Flushing;
        return generation;
    }

    void mark_flush_complete() {
        std::lock_guard<std::mutex> lock(data_mutex_);
        state_ = dirty_.empty() ? StripeState::Clean : StripeState::Dirty;
    }

    void restore_generation(std::unordered_map<uint64_t, Bytes> generation) {
        std::lock_guard<std::mutex> lock(data_mutex_);
        for (auto& [key, block] : generation) {
            dirty_.emplace(key, std::move(block));
        }
        state_ = dirty_.empty() ? StripeState::Clean : StripeState::Dirty;
    }

    bool find_dirty(uint64_t stripe_key, Bytes& output) const {
        std::lock_guard<std::mutex> lock(data_mutex_);
        auto it = dirty_.find(stripe_key);
        if (it == dirty_.end()) {
            return false;
        }
        output = it->second;
        return true;
    }

    std::size_t dirty_block_count() const {
        std::lock_guard<std::mutex> lock(data_mutex_);
        return dirty_.size();
    }

    std::unique_lock<std::mutex> lock_flush() {
        return std::unique_lock<std::mutex>(flush_mutex_);
    }

private:
    uint64_t stripe_;
    mutable std::mutex data_mutex_;
    std::mutex flush_mutex_;
    std::unordered_map<uint64_t, Bytes> dirty_;
    StripeState state_ = StripeState::Clean;
};

class StripeCache {
public:
    std::shared_ptr<StripeEntry> acquire(uint64_t stripe) const {
        std::lock_guard<std::mutex> lock(map_mutex_);
        auto it = entries_.find(stripe);
        if (it != entries_.end()) {
            return it->second;
        }
        auto entry = std::make_shared<StripeEntry>(stripe);
        entries_.emplace(stripe, entry);
        return entry;
    }

    void merge(uint64_t stripe, uint64_t stripe_key, const uint8_t* data,
               std::size_t size) {
        acquire(stripe)->merge(stripe_key, data, size);
    }

    bool find_dirty(uint64_t stripe, uint64_t stripe_key, Bytes& output) const {
        std::shared_ptr<StripeEntry> entry;
        {
            std::lock_guard<std::mutex> lock(map_mutex_);
            auto it = entries_.find(stripe);
            if (it == entries_.end()) {
                return false;
            }
            entry = it->second;
        }
        return entry->find_dirty(stripe_key, output);
    }

    std::vector<uint64_t> stripes() const {
        std::lock_guard<std::mutex> lock(map_mutex_);
        std::vector<uint64_t> result;
        result.reserve(entries_.size());
        for (const auto& [stripe, entry] : entries_) {
            result.push_back(stripe);
        }
        return result;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(map_mutex_);
        return entries_.size();
    }

private:
    mutable std::mutex map_mutex_;
    mutable std::unordered_map<uint64_t, std::shared_ptr<StripeEntry>> entries_;
};

}  // namespace raid5
