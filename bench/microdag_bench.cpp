#include "microdag/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace {

struct Options {
    std::uint64_t tasks = 2'000'000;
    unsigned threads = 8;
    unsigned chains = 8;
    std::uint64_t work_units = 0;
    unsigned iterations = 1;
    double max_elapsed_ms = 80.0;
    bool verify = true;
    bool online = false;
    bool empty_body = false;
};

std::uint64_t mix_work(std::uint64_t state, std::uint64_t units) noexcept {
    for (std::uint64_t unit = 0; unit < units; ++unit) {
        state += 0x9e3779b97f4a7c15ULL + unit * 0xbf58476d1ce4e5b9ULL;
        state = (state ^ (state >> 30)) * 0xbf58476d1ce4e5b9ULL;
        state = (state ^ (state >> 27)) * 0x94d049bb133111ebULL;
        state ^= state >> 31;
    }
    return state;
}

double elapsed_ms(std::chrono::steady_clock::time_point start,
                  std::chrono::steady_clock::time_point finish) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

struct RunResult {
    double total_ms;
    double submit_loop_ms;
    double drain_ms;
    bool checksum_ok;
};

RunResult run_chain_batch(microdag::Scheduler& scheduler, const Options& options,
                          unsigned iteration) {
    const unsigned chain_count = std::max<unsigned>(1, options.chains);
    std::vector<std::uint64_t> chain_lengths(chain_count, options.tasks / chain_count);
    for (unsigned chain = 0; chain < options.tasks % chain_count; ++chain) {
        ++chain_lengths[chain];
    }

    std::vector<std::uint64_t> checksums(chain_count);
    for (unsigned chain = 0; chain < chain_count; ++chain) {
        checksums[chain] = 0x123456789abcdef0ULL + chain * 0x100000001b3ULL;
    }

    std::vector<microdag::TaskHandle> previous(chain_count);

    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t task = 0; task < options.tasks; ++task) {
        const unsigned chain = static_cast<unsigned>(task % chain_count);
        const microdag::TaskHandle predecessor = previous[chain];
        std::span<const microdag::TaskHandle> dependencies;
        if (predecessor.valid()) {
            dependencies = std::span<const microdag::TaskHandle>(&previous[chain], 1);
        }

        previous[chain] = scheduler.submit(
            [&checksums, chain, work_units = options.work_units, empty_body = options.empty_body] {
                if (!empty_body) {
                    checksums[chain] = mix_work(checksums[chain], work_units);
                }
            },
            dependencies);
    }
    const auto after_submit = std::chrono::steady_clock::now();
    if (!options.online) {
        scheduler.start();
    }

    scheduler.drain();
    const auto finished = std::chrono::steady_clock::now();

    bool checksum_ok = true;
    if (options.verify) {
        for (unsigned chain = 0; chain < chain_count; ++chain) {
            std::uint64_t expected = 0x123456789abcdef0ULL + chain * 0x100000001b3ULL;
            expected = mix_work(expected, options.work_units * chain_lengths[chain]);
            if (expected != checksums[chain]) {
                std::fprintf(stderr,
                             "checksum mismatch iteration=%u chain=%u expected=%016llx "
                             "actual=%016llx\n",
                             iteration, chain, static_cast<unsigned long long>(expected),
                             static_cast<unsigned long long>(checksums[chain]));
                checksum_ok = false;
            }
        }
    }

    return {elapsed_ms(start, finished),
            elapsed_ms(start, after_submit),
            elapsed_ms(after_submit, finished),
            checksum_ok};
}

void print_usage(const char* program) {
    std::printf(
        "Usage: %s [--tasks N] [--threads N] [--chains N] [--work N] "
        "[--iterations N] [--max-ms MS] [--no-verify] [--online]\n",
        program);
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto next_value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", argument.c_str());
                std::exit(2);
            }
            return argv[++i];
        };

        if (argument == "--help" || argument == "-h") {
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        } else if (argument == "--tasks") {
            options.tasks = std::strtoull(next_value().c_str(), nullptr, 10);
        } else if (argument == "--threads") {
            options.threads = static_cast<unsigned>(std::strtoul(next_value().c_str(), nullptr, 10));
        } else if (argument == "--chains") {
            options.chains = static_cast<unsigned>(std::strtoul(next_value().c_str(), nullptr, 10));
        } else if (argument == "--work") {
            options.work_units = std::strtoull(next_value().c_str(), nullptr, 10);
        } else if (argument == "--iterations") {
            options.iterations = static_cast<unsigned>(std::strtoul(next_value().c_str(), nullptr, 10));
        } else if (argument == "--max-ms") {
            options.max_elapsed_ms = std::strtod(next_value().c_str(), nullptr);
        } else if (argument == "--no-verify") {
            options.verify = false;
        } else if (argument == "--online") {
            options.online = true;
        } else if (argument == "--empty-body") {
            options.empty_body = true;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argument.c_str());
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    if (options.tasks == 0 || options.threads == 0 || options.chains == 0 ||
        options.iterations == 0) {
        std::fprintf(stderr, "tasks, threads, chains and iterations must be nonzero\n");
        return EXIT_FAILURE;
    }

    microdag::Scheduler scheduler(
        microdag::SchedulerOptions{options.threads, options.online});
    double best_ms = std::numeric_limits<double>::infinity();
    bool all_checksums_ok = true;
    bool target_passed = true;

    for (unsigned iteration = 0; iteration < options.iterations; ++iteration) {
        const RunResult result = run_chain_batch(scheduler, options, iteration);
        best_ms = std::min(best_ms, result.total_ms);
        all_checksums_ok = all_checksums_ok && result.checksum_ok;
        if (options.max_elapsed_ms > 0.0 && result.total_ms > options.max_elapsed_ms) {
            target_passed = false;
        }

        const double ns_per_task = result.total_ms * 1'000'000.0 /
                                   static_cast<double>(options.tasks);
        const double mtasks_per_second =
            static_cast<double>(options.tasks) / result.total_ms / 1'000.0;
        const microdag::SchedulerStats stats = scheduler.stats();
        std::printf(
            "microdag_bench iteration=%u tasks=%llu threads=%u chains=%u work=%llu "
            "mode=%s "
            "elapsed_ms=%.3f submit_loop_ms=%.3f drain_wait_ms=%.3f "
            "ns_per_task=%.2f mtasks_per_s=%.3f checksum_ok=%d "
            "submitted=%llu completed=%llu reused_task_slots=%llu reused_edge_slots=%llu\n",
            iteration,
            static_cast<unsigned long long>(options.tasks),
            options.threads,
            options.chains,
            static_cast<unsigned long long>(options.work_units),
            options.online ? "online" : "batch",
            result.total_ms,
            result.submit_loop_ms,
            result.drain_ms,
            ns_per_task,
            mtasks_per_second,
            result.checksum_ok ? 1 : 0,
            static_cast<unsigned long long>(stats.submitted_tasks),
            static_cast<unsigned long long>(stats.completed_tasks),
            static_cast<unsigned long long>(stats.reused_task_slots),
            static_cast<unsigned long long>(stats.reused_edge_slots));
        std::printf("microdag_bench worker_completed");
        for (std::uint64_t completed : stats.worker_completed) {
            std::printf(" %llu", static_cast<unsigned long long>(completed));
        }
        std::printf("\n");
    }

    std::printf("microdag_bench best_ms=%.3f threshold_ms=%.3f target=%s checksum=%s\n",
                best_ms,
                options.max_elapsed_ms,
                target_passed ? "PASS" : "FAIL",
                all_checksums_ok ? "PASS" : "FAIL");

    scheduler.shutdown();
    if (!all_checksums_ok) {
        return EXIT_FAILURE;
    }
    if (!target_passed) {
        return 3;
    }
    return EXIT_SUCCESS;
}
