#ifndef VHOST_BLK_MEMORY_STORE_HPP
#define VHOST_BLK_MEMORY_STORE_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

#include "vhost_blk/common.hpp"

namespace vhost_blk {

class BlockStore {
 public:
    virtual ~BlockStore() = default;
    virtual Completion execute(const Request& request) = 0;
    virtual void simulate_power_loss() = 0;
};

struct MemoryStoreOptions {
    std::uint64_t capacity_sectors = 0U;
    bool write_back = true;
    std::size_t stripe_count = 256U;
};

class SimulatedFault final : public std::runtime_error {
 public:
    explicit SimulatedFault(const char* message)
        : std::runtime_error(message) {}
};

enum class FlushFaultPoint : std::uint8_t {
    AfterDirtySnapshot = 0U,
    AfterDirtyCapture = 1U,
    BeforeDurablePublish = 2U,
    AfterDurablePublish = 3U,
    AfterDirtyCleanup = 4U,
};

using SectorData = std::array<std::uint8_t, kSectorSize>;

class MemoryBlockStore final : public BlockStore {
 public:
    explicit MemoryBlockStore(const MemoryStoreOptions& options)
        : capacity_sectors_(checked_capacity(options.capacity_sectors)),
          cache_(capacity_sectors_),
          generations_(capacity_sectors_, 0U),
          stripe_count_(checked_stripe_count(options.stripe_count)),
          stripe_locks_(stripe_count_),
          zero_sector_(make_zero_sector()),
          write_back_(options.write_back) {
        durable_image_ =
            std::make_shared<const DurableImage>(capacity_sectors_);
    }

    explicit MemoryBlockStore(std::uint64_t capacity_sectors)
        : MemoryBlockStore(MemoryStoreOptions{capacity_sectors, true, 256U}) {}

    std::uint64_t capacity_sectors() const {
        return capacity_sectors_;
    }

    Completion execute(const Request& request) override {
        Completion completion;
        completion.id = request.id;

        switch (request.operation) {
            case Operation::Read:
                return read(request);
            case Operation::Write:
                return write(request);
            case Operation::Flush: {
                completion = flush();
                completion.id = request.id;
                return completion;
            }
            case Operation::Discard:
                return zero_ranges(request, false);
            case Operation::WriteZeroes:
                return zero_ranges(request, true);
            default:
                completion.status = Status::Unsupported;
                return completion;
        }
    }

    Completion flush() {
        Completion completion;

        std::vector<std::size_t> dirty_sectors;
        {
            std::lock_guard<std::mutex> dirty_lock(dirty_mutex_);
            dirty_sectors.reserve(dirty_.size());
            for (std::size_t sector : dirty_) {
                dirty_sectors.push_back(sector);
            }
        }
        maybe_inject(FlushFaultPoint::AfterDirtySnapshot);

        auto previous = std::atomic_load_explicit(
            &durable_image_, std::memory_order_acquire);
        auto next = std::make_shared<DurableImage>(*previous);

        struct CapturedSector {
            std::size_t sector;
            std::uint64_t generation;
        };
        std::vector<CapturedSector> captured;
        captured.reserve(dirty_sectors.size());

        for (std::size_t sector : dirty_sectors) {
            std::lock_guard<std::mutex> stripe_lock(stripe_locks_[stripe_index(sector)]);
            auto data = std::atomic_load_explicit(
                &cache_[sector], std::memory_order_acquire);
            next->sectors[sector] = std::move(data);
            captured.push_back(CapturedSector{sector, generations_[sector]});
        }
        maybe_inject(FlushFaultPoint::AfterDirtyCapture);

        maybe_inject(FlushFaultPoint::BeforeDurablePublish);
        std::atomic_store_explicit(
            &durable_image_, std::shared_ptr<const DurableImage>(std::move(next)),
            std::memory_order_release);
        maybe_inject(FlushFaultPoint::AfterDurablePublish);

        for (const CapturedSector& item : captured) {
            std::lock_guard<std::mutex> stripe_lock(
                stripe_locks_[stripe_index(item.sector)]);
            if (generations_[item.sector] == item.generation) {
                std::lock_guard<std::mutex> dirty_lock(dirty_mutex_);
                dirty_.erase(item.sector);
            }
        }
        maybe_inject(FlushFaultPoint::AfterDirtyCleanup);

        completion.status = Status::Ok;
        return completion;
    }

    void simulate_power_loss() override {
        for (std::size_t i = 0U; i < stripe_locks_.size(); ++i) {
            stripe_locks_[i].lock();
        }
        for (std::size_t sector = 0U; sector < cache_.size(); ++sector) {
            std::atomic_store_explicit(
                &cache_[sector], std::shared_ptr<const SectorData>(),
                std::memory_order_release);
        }
        {
            std::lock_guard<std::mutex> dirty_lock(dirty_mutex_);
            dirty_.clear();
        }
        for (std::size_t i = stripe_locks_.size(); i > 0U; --i) {
            stripe_locks_[i - 1U].unlock();
        }
    }

    void reset_fault_injection() {
        fault_hook_ = nullptr;
    }

    void set_fault_injection(std::function<bool(FlushFaultPoint)> hook) {
        fault_hook_ = std::move(hook);
    }

    std::size_t dirty_sector_count() const {
        std::lock_guard<std::mutex> dirty_lock(dirty_mutex_);
        return dirty_.size();
    }

 private:
    struct DurableImage {
        explicit DurableImage(std::size_t sector_count)
            : sectors(sector_count) {}

        std::vector<std::shared_ptr<const SectorData>> sectors;
    };

    static std::size_t checked_capacity(std::uint64_t capacity_sectors) {
        if (capacity_sectors >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::size_t>::max())) {
            throw std::length_error("capacity does not fit size_t");
        }
        return static_cast<std::size_t>(capacity_sectors);
    }

    static std::size_t checked_stripe_count(std::size_t stripe_count) {
        if (stripe_count == 0U) {
            return 1U;
        }
        return stripe_count;
    }

    static std::shared_ptr<const SectorData> make_zero_sector() {
        auto data = std::make_shared<SectorData>();
        data->fill(0U);
        return data;
    }

    std::size_t stripe_index(std::size_t sector) const {
        return sector % stripe_count_;
    }

    Completion read(const Request& request) {
        Completion completion;
        completion.id = request.id;

        const Range& range = request.ranges.front();
        std::size_t byte_count = 0U;
        if (!payload_size_for(range, byte_count)) {
            completion.status = Status::Invalid;
            return completion;
        }
        completion.data.resize(byte_count);

        auto durable = std::atomic_load_explicit(
            &durable_image_, std::memory_order_acquire);
        std::size_t offset = 0U;
        for (std::uint32_t index = 0U; index < range.count; ++index) {
            const std::size_t sector =
                static_cast<std::size_t>(range.sector) +
                static_cast<std::size_t>(index);
            auto data = std::atomic_load_explicit(
                &cache_[sector], std::memory_order_acquire);
            if (!data) {
                data = durable->sectors[sector];
            }
            if (data) {
                std::memcpy(completion.data.data() + offset, data->data(),
                            static_cast<std::size_t>(kSectorSize));
            } else {
                std::memset(completion.data.data() + offset, 0,
                            static_cast<std::size_t>(kSectorSize));
            }
            offset += static_cast<std::size_t>(kSectorSize);
        }
        completion.status = Status::Ok;
        return completion;
    }

    Completion write(const Request& request) {
        Completion completion;
        completion.id = request.id;

        const Range& range = request.ranges.front();
        std::size_t expected = 0U;
        if (!payload_size_for(range, expected) ||
            request.payload.size() != expected) {
            completion.status = Status::Invalid;
            return completion;
        }

        std::size_t offset = 0U;
        for (std::uint32_t index = 0U; index < range.count; ++index) {
            const std::size_t sector =
                static_cast<std::size_t>(range.sector) +
                static_cast<std::size_t>(index);
            auto data = std::make_shared<SectorData>();
            std::memcpy(data->data(), request.payload.data() + offset,
                        static_cast<std::size_t>(kSectorSize));

            {
                std::lock_guard<std::mutex> stripe_lock(
                    stripe_locks_[stripe_index(sector)]);
                std::atomic_store_explicit(
                    &cache_[sector], std::shared_ptr<const SectorData>(data),
                    std::memory_order_release);
                ++generations_[sector];
                mark_dirty(sector);
            }
            offset += static_cast<std::size_t>(kSectorSize);
        }

        if (!write_back_) {
            completion = flush();
            completion.id = request.id;
            return completion;
        }

        completion.status = Status::Ok;
        return completion;
    }

    Completion zero_ranges(const Request& request, bool write_zeroes) {
        Completion completion;
        completion.id = request.id;
        (void)write_zeroes;

        for (const Range& range : request.ranges) {
            for (std::uint32_t index = 0U; index < range.count; ++index) {
                const std::size_t sector =
                    static_cast<std::size_t>(range.sector) +
                    static_cast<std::size_t>(index);
                {
                    std::lock_guard<std::mutex> stripe_lock(
                        stripe_locks_[stripe_index(sector)]);
                    std::atomic_store_explicit(
                        &cache_[sector], zero_sector_, std::memory_order_release);
                    ++generations_[sector];
                    mark_dirty(sector);
                }
            }
        }
        completion.status = Status::Ok;
        return completion;
    }

    void mark_dirty(std::size_t sector) {
        std::lock_guard<std::mutex> dirty_lock(dirty_mutex_);
        dirty_.insert(sector);
    }

    void maybe_inject(FlushFaultPoint point) {
        if (fault_hook_ && fault_hook_(point)) {
            throw SimulatedFault("injected flush fault");
        }
    }

    std::size_t capacity_sectors_;
    std::vector<std::shared_ptr<const SectorData>> cache_;
    std::vector<std::uint64_t> generations_;
    std::size_t stripe_count_;
    std::vector<std::mutex> stripe_locks_;
    std::shared_ptr<const SectorData> zero_sector_;
    std::shared_ptr<const DurableImage> durable_image_;

    mutable std::mutex dirty_mutex_;
    std::unordered_set<std::size_t> dirty_;
    bool write_back_;
    std::function<bool(FlushFaultPoint)> fault_hook_;
};

}  // namespace vhost_blk

#endif  // VHOST_BLK_MEMORY_STORE_HPP
