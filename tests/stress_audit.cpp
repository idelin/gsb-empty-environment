#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "rdma_sim/rdma_sim.hpp"

using namespace rdma_sim;

namespace {

struct XorShift64 {
    std::uint64_t state{0x123456789abcdef0ULL};

    std::uint64_t next() {
        std::uint64_t x = state;
        x ^= x << 13U;
        x ^= x >> 7U;
        x ^= x << 17U;
        state = x;
        return x;
    }

    std::uint64_t bounded(std::uint64_t limit) {
        return limit == 0U ? 0U : (next() % limit);
    }
};

constexpr std::size_t kPages = 256U;
constexpr std::size_t kDmaThreads = 4U;
constexpr std::size_t kReclaimThreads = 2U;
constexpr std::uint32_t kDmaLen = 96U;

std::atomic<bool> stop_flag{false};

void dma_worker(Device& dev, const MrDesc& mr, std::uint64_t base,
                std::uint8_t tag, std::atomic<std::uint64_t>& ops) {
    XorShift64 rng;
    rng.state ^= (static_cast<std::uint64_t>(tag) << 32U) | 0x9e3779b9ULL;
    while (!stop_flag.load(std::memory_order_relaxed)) {
        std::uint64_t offset =
            rng.bounded((kPages * kPageSize) - kDmaLen) & ~0x7ULL;
        std::vector<std::uint8_t> payload(kDmaLen);
        for (std::uint32_t i = 0; i < kDmaLen; ++i) {
            payload[i] = static_cast<std::uint8_t>(tag ^ i);
        }
        std::vector<Sge> sgl = {
            Sge{base + offset, kDmaLen / 2U, mr.lkey},
            Sge{base + offset + (kDmaLen / 2U), kDmaLen / 2U, mr.lkey}};
        SimStatus status = dev.dma_write(sgl, payload.data());
        if (status != SimStatus::kSuccess) {
            std::fprintf(stderr, "unexpected DMA status %s\n",
                         status_name(status));
            std::abort();
        }
        ops.fetch_add(1U, std::memory_order_relaxed);
    }
}

void reclaim_worker(Device& dev, std::uint64_t base,
                    std::atomic<std::uint64_t>& reclaims, bool migrate) {
    XorShift64 rng;
    rng.state ^= migrate ? 0xabcdef1234567890ULL : 0x0fedcba987654321ULL;
    while (!stop_flag.load(std::memory_order_relaxed)) {
        std::size_t page = rng.bounded(kPages);
        std::uint64_t addr = base + (page * kPageSize);
        SimStatus status = migrate ? dev.os_migrate(addr, kPageSize)
                                   : dev.os_reclaim(addr, kPageSize);
        if (status != SimStatus::kSuccess) {
            std::fprintf(stderr, "unexpected reclaim status %s\n",
                         status_name(status));
            std::abort();
        }
        reclaims.fetch_add(1U, std::memory_order_relaxed);
        if ((reclaims.load(std::memory_order_relaxed) & 0x7ULL) == 0ULL) {
            std::this_thread::yield();
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    int duration_ms = 400;
    if (argc > 1) {
        duration_ms = std::atoi(argv[1]);
        if (duration_ms <= 0) {
            duration_ms = 400;
        }
    }

    AddressSpace address_space;
    MmuNotifier notifier;
    Device device(address_space, notifier);

    std::uint64_t base = 0;
    if (address_space.allocate(kPages * kPageSize, base) !=
        SimStatus::kSuccess) {
        std::fprintf(stderr, "allocation failed\n");
        return 1;
    }
    auto mr = device.register_mr(
        base, kPages * kPageSize,
        Access::kLocalWrite | Access::kRemoteRead, MrMode::kOdp);
    if (!mr.ok()) {
        std::fprintf(stderr, "register_mr failed: %s\n",
                     status_name(mr.status));
        return 1;
    }

    // Inject a deterministic invalidation inside a fraction of fault fills so
    // the sequence fence genuinely rejects stale translations under load.
    std::atomic<std::uint64_t> hook_hits{0};
    device.set_fault_hook([&](std::uint64_t va) {
        std::uint64_t n =
            hook_hits.fetch_add(1U, std::memory_order_relaxed);
        if ((n % 16U) == 0ULL) {
            SimStatus st = device.os_migrate(va, kPageSize);
            if (st != SimStatus::kSuccess) {
                std::fprintf(stderr, "in-fault migrate failed: %s\n",
                             status_name(st));
                std::abort();
            }
        }
    });

    std::atomic<std::uint64_t> dma_ops{0};
    std::atomic<std::uint64_t> reclaims{0};
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < kDmaThreads; ++i) {
        threads.emplace_back(dma_worker, std::ref(device), mr.value, base,
                             static_cast<std::uint8_t>(i + 1U),
                             std::ref(dma_ops));
    }
    for (std::size_t i = 0; i < kReclaimThreads; ++i) {
        threads.emplace_back(reclaim_worker, std::ref(device), base,
                             std::ref(reclaims), (i & 1U) != 0U);
    }

    std::this_thread::sleep_for(
        std::chrono::milliseconds(duration_ms));
    stop_flag.store(true);
    for (std::thread& thread : threads) {
        thread.join();
    }
    device.wait_notifier_idle();

    const DeviceStats& stats = device.stats();
    std::printf("audit: dma_ops=%llu reclaims=%llu faults=%llu retries=%llu "
                "stomps=%llu\n",
                static_cast<unsigned long long>(dma_ops.load()),
                static_cast<unsigned long long>(reclaims.load()),
                static_cast<unsigned long long>(stats.page_faults),
                static_cast<unsigned long long>(stats.fault_retries),
                static_cast<unsigned long long>(stats.stale_stomps));

    if (stats.stale_stomps != 0U) {
        std::fprintf(stderr, "AUDIT FAILED: stale page stomps detected\n");
        return 1;
    }
    if (stats.fault_retries == 0U) {
        std::fprintf(stderr, "AUDIT FAILED: no fence retries observed\n");
        return 1;
    }
    if (stats.dma_completed != dma_ops.load()) {
        std::fprintf(stderr, "AUDIT FAILED: completed DMA count mismatch\n");
        return 1;
    }

    // Final sweep: every page must be readable through fresh DMA and every
    // published NIC translation must point at a live current frame.
    for (std::size_t page = 0; page < kPages; ++page) {
        std::uint64_t addr = base + (page * kPageSize);
        std::uint8_t buf[kPageSize] = {};
        std::vector<Sge> sgl = {Sge{addr, kPageSize, mr.value.lkey}};
        if (device.dma_read(sgl, buf) != SimStatus::kSuccess) {
            std::fprintf(stderr, "final sweep read failed at page %zu\n",
                         page);
            return 1;
        }
        if (!device.nic_translation_valid(addr)) {
            std::fprintf(stderr, "stale NIC translation at page %zu\n",
                         page);
            return 1;
        }
    }
    std::printf("AUDIT PASSED: zero stale page stomps over %llu DMAs\n",
                static_cast<unsigned long long>(dma_ops.load()));
    return 0;
}
