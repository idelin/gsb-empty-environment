#include "paged_kv/paged_kv_cache.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

namespace pkv = paged_kv;

namespace {

constexpr int WORKER_COUNT = 4;
constexpr int ITERATIONS_PER_WORKER = 80;
constexpr std::int32_t BLOCK_SIZE = 8;
constexpr std::int32_t NUM_BLOCKS = 128;

}  // namespace

int main() {
    pkv::Config config;
    config.block_size = BLOCK_SIZE;
    config.num_blocks = NUM_BLOCKS;
    config.preemption_strategy = pkv::PreemptionStrategy::SwapOut;

    pkv::PagedKVCache cache(config);
    std::atomic<int> failures{0};

    auto worker = [&cache, &failures](int worker_id) {
        std::vector<pkv::Token> shared_prefix;
        shared_prefix.reserve(3 * BLOCK_SIZE);
        for (int block_index = 0; block_index < 3; ++block_index) {
            for (int offset = 0; offset < BLOCK_SIZE; ++offset) {
                shared_prefix.push_back(static_cast<pkv::Token>(
                    5000 + worker_id * 100 + block_index * 10 + offset));
            }
        }

        for (int iteration = 0; iteration < ITERATIONS_PER_WORKER; ++iteration) {
            const pkv::SequenceId root_id =
                static_cast<pkv::SequenceId>(worker_id * 100000 + iteration * 10);
            std::vector<pkv::Token> prompt = shared_prefix;
            for (int tail_index = 0; tail_index < 6; ++tail_index) {
                prompt.push_back(static_cast<pkv::Token>(
                    9000 + worker_id * 1000 + iteration * 10 + tail_index));
            }

            if (!cache.create_sequence(root_id, prompt, worker_id).ok()) {
                failures.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (!cache.fork_sequence(root_id, root_id + 1, worker_id + 1).ok()) {
                failures.fetch_add(1, std::memory_order_relaxed);
            }
            if (!cache.fork_sequence(root_id, root_id + 2, worker_id + 2).ok()) {
                failures.fetch_add(1, std::memory_order_relaxed);
            }

            for (int write_index = 0; write_index < 6; ++write_index) {
                const pkv::Token root_token = static_cast<pkv::Token>(
                    20000 + worker_id * 10000 + iteration * 100 + write_index);
                const pkv::Token child_one_token = static_cast<pkv::Token>(
                    30000 + worker_id * 10000 + iteration * 100 + write_index);
                const pkv::Token child_two_token = static_cast<pkv::Token>(
                    40000 + worker_id * 10000 + iteration * 100 + write_index);
                if (!cache.append_token(root_id, root_token).ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                if (!cache.append_token(root_id + 1, child_one_token).ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
                if (!cache.append_token(root_id + 2, child_two_token).ok()) {
                    failures.fetch_add(1, std::memory_order_relaxed);
                }
            }

            cache.abort_sequence(root_id);
            cache.abort_sequence(root_id + 1);
            cache.abort_sequence(root_id + 2);
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(WORKER_COUNT);
    for (int worker_id = 0; worker_id < WORKER_COUNT; ++worker_id) {
        threads.emplace_back(worker, worker_id);
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    const pkv::AccountingReport report = cache.audit();
    const pkv::Stats stats = cache.stats();
    std::cout << "threaded workload failures=" << failures.load()
              << " balanced=" << (report.balanced ? 1 : 0)
              << " free=" << report.free_blocks
              << " active=" << report.active_blocks
              << " cached=" << report.cached_blocks
              << " physical_refs=" << report.physical_reference_sum
              << " cow_copies=" << stats.cow_copies
              << " prefix_hits=" << stats.prefix_hits << '\n';

    if (!report.balanced || failures.load() != 0) {
        for (const std::string& error : report.errors) {
            std::cerr << error << '\n';
        }
        return EXIT_FAILURE;
    }

    std::cout << "threaded concurrent Beam stress passed\n";
    return EXIT_SUCCESS;
}
