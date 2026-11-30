#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "types.hpp"

namespace rdma_sim {

// A physical page frame inside the simulated host. Every frame carries a
// monotonically increasing generation counter and an alive flag. Reclaim and
// migration retire the old frame (alive=false) and publish a replacement, so
// any stale NIC translation is detectable instead of silently aliasing new
// contents.
struct PageFrame {
    std::array<std::uint8_t, kPageSize> data{};
    std::uint64_t generation{0};
    bool alive{true};
};

// Simulated virtual address space. Virtual addresses are page-aligned offsets
// above a fixed base; the object owns both page tables and backing frames.
class AddressSpace {
public:
    struct Pte {
        bool present{false};
        std::shared_ptr<PageFrame> frame{};
        std::vector<std::uint8_t> swapped{};
    };

    explicit AddressSpace(std::uint64_t base = 0x100000000ULL)
        : base_(base), next_free_(base) {}

    std::uint64_t base() const noexcept { return base_; }

    // Allocates a page-aligned simulated region and populates every page.
    SimStatus allocate(std::uint64_t length, std::uint64_t& out_addr) {
        if (length == 0U || (length & kPageMask) != 0U) {
            return SimStatus::kInvalidArgument;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t addr = next_free_;
        std::size_t pages = length / kPageSize;
        for (std::size_t i = 0; i < pages; ++i) {
            std::uint64_t va = addr + (i * kPageSize);
            ptes_.emplace(va, make_pte_locked());
        }
        next_free_ = addr + length;
        out_addr = addr;
        return SimStatus::kSuccess;
    }

    bool contains(std::uint64_t addr, std::uint64_t length) const {
        if (length == 0U || addr < base_) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return walk_locked(addr, length, [](const Pte&) { return true; });
    }

    void pin_range(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::mutex> lock(mutex_);
        for_each_page_locked(addr, length,
                             [this](std::uint64_t va) { ++pin_count_[va]; });
    }

    void unpin_range(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::mutex> lock(mutex_);
        for_each_page_locked(addr, length, [this](std::uint64_t va) {
            auto it = pin_count_.find(va);
            if (it != pin_count_.end() && it->second > 0U) {
                --it->second;
            }
        });
    }

    bool is_pinned(std::uint64_t va) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = pin_count_.find(va);
        return it != pin_count_.end() && it->second > 0U;
    }

    bool is_present(std::uint64_t va) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = ptes_.find(va);
        return it != ptes_.end() && it->second.present;
    }

    std::size_t pin_count(std::uint64_t va) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = pin_count_.find(va);
        return (it == pin_count_.end()) ? 0U : it->second;
    }

    // Swaps present, unpinned pages out to backing store. Pinned pages are
    // skipped and counted separately so callers (the driver) can assert.
    struct ReclaimResult {
        std::size_t reclaimed{0};
        std::size_t skipped_pinned{0};
    };

    ReclaimResult reclaim_range(std::uint64_t addr, std::uint64_t length) {
        ReclaimResult result;
        std::lock_guard<std::mutex> lock(mutex_);
        for_each_page_locked(addr, length, [&](std::uint64_t va) {
            auto it = ptes_.find(va);
            if (it == ptes_.end()) {
                return;
            }
            Pte& pte = it->second;
            if (!pte.present) {
                return;
            }
            if (pin_count_[va] > 0U) {
                ++result.skipped_pinned;
                return;
            }
            pte.swapped.assign(pte.frame->data.begin(), pte.frame->data.end());
            pte.frame->alive = false;
            pte.frame.reset();
            pte.present = false;
            ++result.reclaimed;
        });
        return result;
    }

    // Restores swapped-out pages under fresh frames with new generations.
    SimStatus page_in_range(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::mutex> lock(mutex_);
        SimStatus status = SimStatus::kSuccess;
        for_each_page_locked(addr, length, [&](std::uint64_t va) {
            if (status != SimStatus::kSuccess) {
                return;
            }
            auto it = ptes_.find(va);
            if (it == ptes_.end()) {
                status = SimStatus::kUnmapped;
                return;
            }
            Pte& pte = it->second;
            if (pte.present) {
                return;
            }
            pte.frame = make_frame_locked();
            if (!pte.swapped.empty()) {
                std::copy(pte.swapped.begin(), pte.swapped.end(),
                          pte.frame->data.begin());
                pte.swapped.clear();
                pte.swapped.shrink_to_fit();
            }
            pte.present = true;
        });
        return status;
    }

    // Atomic reclaim + re-population: old frames die, replacement frames get
    // new generations, contents are preserved.
    SimStatus migrate_range(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::mutex> lock(mutex_);
        SimStatus status = SimStatus::kSuccess;
        for_each_page_locked(addr, length, [&](std::uint64_t va) {
            if (status != SimStatus::kSuccess) {
                return;
            }
            auto it = ptes_.find(va);
            if (it == ptes_.end()) {
                status = SimStatus::kUnmapped;
                return;
            }
            if (pin_count_[va] > 0U) {
                status = SimStatus::kPermissionDenied;
                return;
            }
            std::vector<std::uint8_t> saved;
            if (it->second.present) {
                saved.assign(it->second.frame->data.begin(),
                             it->second.frame->data.end());
                it->second.frame->alive = false;
            } else {
                saved = it->second.swapped;
            }
            it->second.frame = make_frame_locked();
            if (!saved.empty()) {
                std::copy(saved.begin(), saved.end(),
                          it->second.frame->data.begin());
            }
            it->second.present = true;
            it->second.swapped.clear();
        });
        return status;
    }

    // Tears down the simulated mapping entirely (munmap). Frames are retired.
    SimStatus unmap_range(std::uint64_t addr, std::uint64_t length) {
        std::lock_guard<std::mutex> lock(mutex_);
        SimStatus status = SimStatus::kSuccess;
        for_each_page_locked(addr, length, [&](std::uint64_t va) {
            auto it = ptes_.find(va);
            if (it == ptes_.end()) {
                status = SimStatus::kUnmapped;
                return;
            }
            if (it->second.frame != nullptr) {
                it->second.frame->alive = false;
            }
            ptes_.erase(it);
            pin_count_.erase(va);
        });
        return status;
    }

    struct ResolvedPage {
        std::shared_ptr<PageFrame> frame{};
        std::uint64_t generation{0};
    };

    SimStatus resolve_page(std::uint64_t va, ResolvedPage& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = ptes_.find(va);
        if (it == ptes_.end()) {
            return SimStatus::kUnmapped;
        }
        const Pte& pte = it->second;
        if (!pte.present || pte.frame == nullptr) {
            return SimStatus::kUnmapped;
        }
        out.frame = pte.frame;
        out.generation = pte.frame->generation;
        return SimStatus::kSuccess;
    }

    // CPU loads/stores fault swapped pages back in, just like a real CPU.
    SimStatus cpu_read(std::uint64_t addr, void* dst, std::uint32_t length) {
        return cpu_copy(addr, dst, length, true);
    }

    SimStatus cpu_write(std::uint64_t addr, const void* src,
                        std::uint32_t length) {
        return cpu_copy(addr, const_cast<void*>(src), length, false);
    }

    std::size_t resident_pages(std::uint64_t addr, std::uint64_t length) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t count = 0;
        for_each_page_locked(addr, length, [&](std::uint64_t va) {
            auto it = ptes_.find(va);
            if (it != ptes_.end() && it->second.present) {
                ++count;
            }
        });
        return count;
    }

private:
    Pte make_pte_locked() {
        Pte pte;
        pte.present = true;
        pte.frame = make_frame_locked();
        return pte;
    }

    std::shared_ptr<PageFrame> make_frame_locked() {
        auto frame = std::make_shared<PageFrame>();
        frame->generation = ++frame_generation_;
        frame->alive = true;
        return frame;
    }

    template <typename Fn>
    static void for_each_page_locked(std::uint64_t addr, std::uint64_t length,
                                     Fn&& fn) {
        std::uint64_t first = addr & ~static_cast<std::uint64_t>(kPageMask);
        std::uint64_t last = (addr + length - 1U) &
                             ~static_cast<std::uint64_t>(kPageMask);
        for (std::uint64_t va = first; va <= last; va += kPageSize) {
            fn(va);
        }
    }

    template <typename Fn>
    bool walk_locked(std::uint64_t addr, std::uint64_t length,
                     Fn&& fn) const {
        bool ok = true;
        for_each_page_locked(addr, length, [&](std::uint64_t va) {
            auto it = ptes_.find(va);
            if (it == ptes_.end() || !fn(it->second)) {
                ok = false;
            }
        });
        return ok;
    }

    SimStatus cpu_copy(std::uint64_t addr, void* buffer, std::uint32_t length,
                       bool is_read) {
        if (length == 0U) {
            return SimStatus::kInvalidArgument;
        }
        auto* bytes = static_cast<std::uint8_t*>(buffer);
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint32_t done = 0;
        while (done < length) {
            std::uint64_t va = (addr + done) &
                               ~static_cast<std::uint64_t>(kPageMask);
            std::size_t offset = static_cast<std::size_t>((addr + done) &
                                                          kPageMask);
            std::size_t chunk = kPageSize - offset;
            if (chunk > (static_cast<std::size_t>(length) - done)) {
                chunk = static_cast<std::size_t>(length) - done;
            }
            auto it = ptes_.find(va);
            if (it == ptes_.end()) {
                return SimStatus::kUnmapped;
            }
            Pte& pte = it->second;
            if (!pte.present) {
                pte.frame = make_frame_locked();
                if (!pte.swapped.empty()) {
                    std::copy(pte.swapped.begin(), pte.swapped.end(),
                              pte.frame->data.begin());
                    pte.swapped.clear();
                }
                pte.present = true;
            }
            if (is_read) {
                std::copy(pte.frame->data.begin() +
                              static_cast<std::ptrdiff_t>(offset),
                          pte.frame->data.begin() +
                              static_cast<std::ptrdiff_t>(offset + chunk),
                          bytes + done);
            } else {
                std::copy(bytes + done, bytes + done + chunk,
                          pte.frame->data.begin() +
                              static_cast<std::ptrdiff_t>(offset));
            }
            done += static_cast<std::uint32_t>(chunk);
        }
        return SimStatus::kSuccess;
    }

    mutable std::mutex mutex_;
    std::map<std::uint64_t, Pte> ptes_;
    std::map<std::uint64_t, std::size_t> pin_count_;
    std::uint64_t base_;
    std::uint64_t next_free_;
    std::uint64_t frame_generation_{0};
};

}  // namespace rdma_sim
