#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <vector>

#include "address_space.hpp"
#include "notifier.hpp"
#include "srq.hpp"
#include "types.hpp"

namespace rdma_sim {

// Embeddable RDMA device simulation.
//
// Lock hierarchy (outer to inner):
//   device mutex -> notifier mutex -> address space mutex.
// The notifier's shared fence only ever takes the notifier mutex, so ODP
// fault fillers can safely revalidate under the fence before publishing a
// translation, while OS reclaim/migration drive invalidation in the fixed
// order above.
class Device {
public:
    using FaultHook = std::function<void(std::uint64_t va)>;

    struct AdviseRequest {
        std::uint32_t lkey{0};
        std::uint64_t addr{0};
        std::uint64_t length{0};
        std::uint32_t access{0};
        AdviseFlag flags{AdviseFlag::kPrefetch};
    };

    Device(AddressSpace& address_space, MmuNotifier& notifier)
        : address_space_(address_space), notifier_(notifier) {
        notifier_.add_listener({&Device::on_invalidation, this});
        worker_ = std::thread(&Device::worker_loop, this);
    }

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    ~Device() {
        {
            std::lock_guard<std::recursive_mutex> lock(device_mutex_);
            shutting_down_ = true;
        }
        worker_cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    Result<MrDesc> register_mr(std::uint64_t addr, std::uint64_t length,
                               std::uint32_t access, MrMode mode) {
        Result<MrDesc> result;
        if (length == 0U || (addr & kPageMask) != 0U ||
            (length & kPageMask) != 0U ||
            !address_space_.contains(addr, length)) {
            result.status = SimStatus::kInvalidArgument;
            return result;
        }
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto mr = std::make_unique<Mr>();
        mr->start = addr;
        mr->length = length;
        mr->access = access;
        mr->mode = mode;
        mr->lkey = next_lkey_++;
        mr->rkey = next_rkey_++;
        if (mode == MrMode::kPinned) {
            address_space_.pin_range(addr, length);
            SimStatus status = prefetch_locked(*mr, addr, length, access);
            if (status != SimStatus::kSuccess) {
                address_space_.unpin_range(addr, length);
                result.status = status;
                return result;
            }
        }
        Mr* raw = mr.get();
        mr_by_num_[raw->lkey] = std::move(mr);
        lkey_to_mr_[raw->lkey] = raw;
        rkey_to_mr_[raw->rkey] = raw;
        result.status = SimStatus::kSuccess;
        result.value = MrDesc{raw->lkey, raw->rkey, raw->start, raw->length,
                              raw->access, raw->mode};
        return result;
    }

    SimStatus deregister_mr(std::uint32_t lkey) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = mr_by_num_.find(lkey);
        if (it == mr_by_num_.end()) {
            return SimStatus::kInvalidKey;
        }
        Mr* mr = it->second.get();
        if (mr->mode == MrMode::kPinned) {
            address_space_.unpin_range(mr->start, mr->length);
        }
        rkey_to_mr_.erase(mr->rkey);
        lkey_to_mr_.erase(mr->lkey);
        std::uint64_t end = mr->start + mr->length;
        for (auto nic_it = nic_map_.begin(); nic_it != nic_map_.end();) {
            if (nic_it->first >= mr->start && nic_it->first < end) {
                nic_it = nic_map_.erase(nic_it);
            } else {
                ++nic_it;
            }
        }
        mr_by_num_.erase(it);
        return SimStatus::kSuccess;
    }

    Result<MrDesc> query_mr(std::uint32_t lkey) const {
        Result<MrDesc> result;
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = lkey_to_mr_.find(lkey);
        if (it == lkey_to_mr_.end()) {
            result.status = SimStatus::kInvalidKey;
            return result;
        }
        const Mr* mr = it->second;
        result.status = SimStatus::kSuccess;
        result.value = MrDesc{mr->lkey, mr->rkey, mr->start, mr->length,
                              mr->access, mr->mode};
        return result;
    }

    SimStatus advise_mr(const AdviseRequest& request) {
        SimStatus status = validate_advise(request);
        if (status != SimStatus::kSuccess) {
            return status;
        }
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        const Mr* mr = lkey_to_mr_.at(request.lkey);
        status = prefetch_locked(*mr, request.addr, request.length,
                                 request.access);
        if (status == SimStatus::kSuccess) {
            stats_.prefetches += pages_in(request.length);
        }
        return status;
    }

    SimStatus advise_mr_async(AdviseRequest request) {
        if (request.length == 0U || (request.addr & kPageMask) != 0U ||
            (request.length & kPageMask) != 0U) {
            return SimStatus::kInvalidArgument;
        }
        {
            std::lock_guard<std::recursive_mutex> lock(device_mutex_);
            if (shutting_down_) {
                return SimStatus::kNoResources;
            }
            ++inflight_advise_;
            advise_queue_.push(std::move(request));
        }
        worker_cv_.notify_one();
        return SimStatus::kSuccess;
    }

    void drain_advise() {
        std::unique_lock<std::recursive_mutex> lock(device_mutex_);
        drain_cv_.wait(lock,
                       [this]() { return inflight_advise_ == 0U; });
    }

    std::vector<SimStatus> take_async_advise_results() {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        std::vector<SimStatus> out;
        out.swap(async_results_);
        return out;
    }

    SimStatus dma_write(const std::vector<Sge>& sgl, const void* data) {
        return dma_run(sgl, const_cast<void*>(data), DmaOp::kWrite);
    }

    SimStatus dma_read(const std::vector<Sge>& sgl, void* data) {
        return dma_run(sgl, data, DmaOp::kRead);
    }

    // Remote-side verbs equivalents: RKeys must carry REMOTE_WRITE for RDMA
    // WRITE and REMOTE_READ for RDMA READ against the target MR.
    SimStatus rdma_write(const std::vector<Sge>& sgl, const void* data) {
        return dma_run(sgl, const_cast<void*>(data), DmaOp::kWrite, true);
    }

    SimStatus rdma_read(const std::vector<Sge>& sgl, void* data) {
        return dma_run(sgl, data, DmaOp::kRead, true);
    }

    SimStatus os_reclaim(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        notifier_.invalidate_range_start(addr, addr + length);
        (void)address_space_.reclaim_range(addr, length);
        notifier_.invalidate_range_end(addr, addr + length);
        // Reclaim of an already-swapped region is a valid no-op; the
        // invalidation sequence is still published to fence ODP fillers.
        return SimStatus::kSuccess;
    }

    SimStatus os_migrate(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        notifier_.invalidate_range_start(addr, addr + length);
        SimStatus status = address_space_.migrate_range(addr, length);
        notifier_.invalidate_range_end(addr, addr + length);
        return status;
    }

    SimStatus os_munmap(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        notifier_.invalidate_range_start(addr, addr + length);
        SimStatus status = address_space_.unmap_range(addr, length);
        notifier_.invalidate_range_end(addr, addr + length);
        return status;
    }

    Result<std::uint32_t> create_srq(const Srq::Config& config) {
        Result<std::uint32_t> result;
        if (config.max_wr == 0U || config.srq_limit > config.max_wr) {
            result.status = SimStatus::kInvalidArgument;
            return result;
        }
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        std::uint32_t num = next_srq_++;
        srqs_.emplace(num, std::make_unique<Srq>(num, config));
        result.status = SimStatus::kSuccess;
        result.value = num;
        return result;
    }

    Srq* get_srq(std::uint32_t srq_num) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = srqs_.find(srq_num);
        return (it == srqs_.end()) ? nullptr : it->second.get();
    }

    Result<std::uint32_t> create_qp(std::uint32_t srq_num) {
        Result<std::uint32_t> result;
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = srqs_.find(srq_num);
        if (it == srqs_.end()) {
            result.status = SimStatus::kInvalidArgument;
            return result;
        }
        std::uint32_t num = next_qp_++;
        qps_.emplace(num, std::make_unique<Qp>(num, it->second.get()));
        result.status = SimStatus::kSuccess;
        result.value = num;
        return result;
    }

    Result<Wqe> qp_recv_consume(std::uint32_t qp_num) {
        Result<Wqe> result;
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = qps_.find(qp_num);
        if (it == qps_.end()) {
            result.status = SimStatus::kInvalidKey;
            return result;
        }
        return it->second->recv_consume();
    }

    void set_fault_hook(FaultHook hook) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        fault_hook_ = std::move(hook);
    }

    const DeviceStats& stats() const noexcept { return stats_; }

    bool nic_translation_valid(std::uint64_t va) {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = nic_map_.find(va);
        if (it == nic_map_.end()) {
            return false;
        }
        const NicEntry& entry = it->second;
        return entry.frame != nullptr && entry.frame->alive &&
               entry.frame->generation == entry.generation;
    }

    std::size_t nic_translation_count() const {
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        return nic_map_.size();
    }

    void wait_notifier_idle() const { notifier_.wait_idle(); }

private:
    struct Mr {
        std::uint32_t lkey{0};
        std::uint32_t rkey{0};
        std::uint64_t start{0};
        std::uint64_t length{0};
        std::uint32_t access{0};
        MrMode mode{MrMode::kPinned};
    };

    struct NicEntry {
        std::shared_ptr<PageFrame> frame{};
        std::uint64_t generation{0};
        std::uint32_t lkey{0};
    };

    static constexpr std::uint32_t kMaxFaultRetries = 64U;

    static std::size_t pages_in(std::uint64_t length) {
        return static_cast<std::size_t>((length + kPageMask) / kPageSize);
    }

    static void on_invalidation(void* ctx, std::uint64_t start,
                                std::uint64_t end, bool starting) {
        if (!starting) {
            return;
        }
        auto* self = static_cast<Device*>(ctx);
        for (auto it = self->nic_map_.begin(); it != self->nic_map_.end();) {
            std::uint64_t va = it->first;
            if (va >= start && va < end) {
                it = self->nic_map_.erase(it);
            } else {
                ++it;
            }
        }
    }

    static bool range_inside_locked(const Mr& mr, std::uint64_t addr,
                                    std::uint64_t length) {
        if (addr < mr.start || length == 0U) {
            return false;
        }
        std::uint64_t offset = addr - mr.start;
        return offset <= mr.length && length <= (mr.length - offset);
    }

    SimStatus validate_advise(const AdviseRequest& request) const {
        if (request.length == 0U || (request.addr & kPageMask) != 0U ||
            (request.length & kPageMask) != 0U) {
            return SimStatus::kInvalidArgument;
        }
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto it = lkey_to_mr_.find(request.lkey);
        if (it == lkey_to_mr_.end()) {
            return SimStatus::kInvalidKey;
        }
        const Mr* mr = it->second;
        if (!range_inside_locked(*mr, request.addr, request.length)) {
            return SimStatus::kOutOfRange;
        }
        if ((request.access & ~mr->access) != 0U) {
            return SimStatus::kPermissionDenied;
        }
        return SimStatus::kSuccess;
    }

    // PREFETCH implementation: walk every covered page through the same
    // sequence-fenced fault path used by real ODP DMAs.
    SimStatus prefetch_locked(const Mr& mr, std::uint64_t addr,
                              std::uint64_t length,
                              std::uint32_t access) {
        if ((access & ~mr.access) != 0U) {
            return SimStatus::kPermissionDenied;
        }
        std::uint64_t pages =
            static_cast<std::uint64_t>(pages_in(length));
        for (std::uint64_t i = 0; i < pages; ++i) {
            std::uint64_t va = (addr & ~kPageMask) + (i * kPageSize);
            SimStatus status = fault_in_page_locked(mr, va);
            if (status != SimStatus::kSuccess) {
                return status;
            }
        }
        return SimStatus::kSuccess;
    }

    SimStatus fault_in_page_locked(const Mr& mr, std::uint64_t va) {
        for (std::uint32_t attempt = 0; attempt < kMaxFaultRetries;
             ++attempt) {
            if (attempt == 0U) {
                ++stats_.page_faults;
            }
            if (notifier_.range_active(va, va + kPageSize)) {
                ++stats_.fault_retries;
                notifier_.wait_idle();
                continue;
            }
            std::uint64_t sampled = notifier_.sample_seq();
            AddressSpace::ResolvedPage resolved;
            SimStatus status = address_space_.resolve_page(va, resolved);
            if (status != SimStatus::kSuccess) {
                if (mr.mode != MrMode::kOdp) {
                    return status;
                }
                status = address_space_.page_in_range(va, kPageSize);
                if (status != SimStatus::kSuccess) {
                    return status;
                }
                status = address_space_.resolve_page(va, resolved);
                if (status != SimStatus::kSuccess) {
                    return status;
                }
            }
            if (fault_hook_) {
                fault_hook_(va);
            }
            // Commit fence: reject the translation if an invalidation
            // started/ended (or remains active) after the sequence sample.
            if (!notifier_.commit_fence(va, va + kPageSize, sampled)) {
                ++stats_.fault_retries;
                continue;
            }
            NicEntry entry;
            entry.frame = resolved.frame;
            entry.generation = resolved.generation;
            entry.lkey = mr.lkey;
            nic_map_[va] = entry;
            return SimStatus::kSuccess;
        }
        return SimStatus::kFaultRetryExhausted;
    }

    SimStatus acquire_frame_locked(const Mr& mr, std::uint64_t va,
                                   NicEntry*& out_entry) {
        auto it = nic_map_.find(va);
        if (it != nic_map_.end()) {
            NicEntry& entry = it->second;
            if (entry.frame == nullptr || !entry.frame->alive ||
                entry.frame->generation != entry.generation) {
                ++stats_.stale_stomps;
                nic_map_.erase(it);
                it = nic_map_.end();
            } else {
                out_entry = &entry;
                return SimStatus::kSuccess;
            }
        }
        if (it == nic_map_.end()) {
            if (mr.mode == MrMode::kPinned) {
                AddressSpace::ResolvedPage resolved;
                SimStatus status =
                    address_space_.resolve_page(va, resolved);
                if (status != SimStatus::kSuccess) {
                    return status;
                }
                NicEntry entry;
                entry.frame = resolved.frame;
                entry.generation = resolved.generation;
                entry.lkey = mr.lkey;
                auto inserted = nic_map_.emplace(va, entry);
                out_entry = &inserted.first->second;
                return SimStatus::kSuccess;
            }
            SimStatus status = fault_in_page_locked(mr, va);
            if (status != SimStatus::kSuccess) {
                return status;
            }
            out_entry = &nic_map_.at(va);
            return SimStatus::kSuccess;
        }
        return SimStatus::kFaultRetryExhausted;
    }

    SimStatus dma_run(const std::vector<Sge>& sgl, const void* buffer,
                      DmaOp op, bool remote = false) {
        if (sgl.empty() || buffer == nullptr) {
            return SimStatus::kInvalidArgument;
        }
        std::uint64_t total = 0;
        for (const Sge& sge : sgl) {
            if (sge.length == 0U) {
                return SimStatus::kInvalidArgument;
            }
            total += sge.length;
        }
        std::lock_guard<std::recursive_mutex> lock(device_mutex_);
        auto* bytes = static_cast<std::uint8_t*>(const_cast<void*>(buffer));
        std::uint64_t cursor = 0;
        for (const Sge& sge : sgl) {
            auto it = remote ? rkey_to_mr_.find(sge.lkey)
                             : lkey_to_mr_.find(sge.lkey);
            if (it == (remote ? rkey_to_mr_.end() : lkey_to_mr_.end())) {
                return SimStatus::kInvalidKey;
            }
            const Mr* mr = it->second;
            if (!range_inside_locked(*mr, sge.addr, sge.length)) {
                return SimStatus::kOutOfRange;
            }
            std::uint32_t need = 0U;
            if (remote) {
                need = (op == DmaOp::kWrite) ? Access::kRemoteWrite
                                             : Access::kRemoteRead;
            } else if (op == DmaOp::kWrite) {
                need = Access::kLocalWrite;
            }
            if (need != 0U && (mr->access & need) == 0U) {
                return SimStatus::kPermissionDenied;
            }
            std::uint32_t remaining = sge.length;
            std::uint64_t addr = sge.addr;
            while (remaining > 0U) {
                std::uint64_t va = addr & ~kPageMask;
                std::size_t offset =
                    static_cast<std::size_t>(addr & kPageMask);
                std::size_t chunk = kPageSize - offset;
                if (chunk > remaining) {
                    chunk = remaining;
                }
                NicEntry* entry = nullptr;
                SimStatus status = acquire_frame_locked(*mr, va, entry);
                if (status != SimStatus::kSuccess) {
                    return status;
                }
                if (op == DmaOp::kWrite) {
                    std::copy(bytes + cursor, bytes + cursor + chunk,
                              entry->frame->data.begin() +
                                  static_cast<std::ptrdiff_t>(offset));
                } else {
                    std::copy(entry->frame->data.begin() +
                                  static_cast<std::ptrdiff_t>(offset),
                              entry->frame->data.begin() +
                                  static_cast<std::ptrdiff_t>(offset + chunk),
                              bytes + cursor);
                }
                cursor += chunk;
                remaining -= static_cast<std::uint32_t>(chunk);
                addr += chunk;
            }
        }
        ++stats_.dma_completed;
        return SimStatus::kSuccess;
    }

    void worker_loop() {
        for (;;) {
            AdviseRequest request;
            {
                std::unique_lock<std::recursive_mutex> lock(device_mutex_);
                worker_cv_.wait(lock, [this]() {
                    return shutting_down_ || !advise_queue_.empty();
                });
                if (shutting_down_ && advise_queue_.empty()) {
                    return;
                }
                request = advise_queue_.front();
                advise_queue_.pop();
            }
            SimStatus status = advise_mr(request);
            {
                std::lock_guard<std::recursive_mutex> lock(device_mutex_);
                async_results_.push_back(status);
                --inflight_advise_;
            }
            drain_cv_.notify_all();
        }
    }

    AddressSpace& address_space_;
    MmuNotifier& notifier_;
    mutable std::recursive_mutex device_mutex_;
    std::condition_variable_any worker_cv_;
    std::condition_variable_any drain_cv_;
    std::thread worker_;
    std::queue<AdviseRequest> advise_queue_;
    std::vector<SimStatus> async_results_;
    std::size_t inflight_advise_{0};
    bool shutting_down_{false};
    FaultHook fault_hook_;
    std::unordered_map<std::uint32_t, std::unique_ptr<Mr>> mr_by_num_;
    std::unordered_map<std::uint32_t, Mr*> lkey_to_mr_;
    std::unordered_map<std::uint32_t, Mr*> rkey_to_mr_;
    std::unordered_map<std::uint64_t, NicEntry> nic_map_;
    std::unordered_map<std::uint32_t, std::unique_ptr<Srq>> srqs_;
    std::unordered_map<std::uint32_t, std::unique_ptr<Qp>> qps_;
    std::uint32_t next_lkey_{1};
    std::uint32_t next_rkey_{0x80000000U};
    std::uint32_t next_srq_{1};
    std::uint32_t next_qp_{1};
    DeviceStats stats_;
};

}  // namespace rdma_sim
