#include "microdag/scheduler.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::uint32_t INVALID_ID = std::numeric_limits<std::uint32_t>::max();

struct Options {
    std::uint64_t tasks = 2'000'000;
    unsigned threads = 8;
    unsigned chains = 8;
    std::uint64_t work_units = 0;
    double max_elapsed_ms = 0.0;
    bool verify = true;
    std::string style = "index";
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

void print_usage(const char* program) {
    std::printf(
        "Usage: %s [--tasks N] [--threads N] [--chains N] [--work N] "
        "[--style index|function] [--max-ms MS] [--no-verify]\n",
        program);
}

bool verify_checksums(const Options& options, const std::vector<std::uint64_t>& checksums) {
    if (!options.verify) {
        return true;
    }
    bool ok = true;
    const unsigned chain_count = std::max<unsigned>(1, options.chains);
    for (unsigned chain = 0; chain < chain_count; ++chain) {
        std::uint64_t length = options.tasks / chain_count;
        if (chain < options.tasks % chain_count) {
            ++length;
        }
        std::uint64_t expected = 0x123456789abcdef0ULL + chain * 0x100000001b3ULL;
        expected = mix_work(expected, options.work_units * length);
        if (expected != checksums[chain]) {
            std::fprintf(stderr,
                         "central checksum mismatch chain=%u expected=%016llx actual=%016llx\n",
                         chain, static_cast<unsigned long long>(expected),
                         static_cast<unsigned long long>(checksums[chain]));
            ok = false;
        }
    }
    return ok;
}

int run_index_style(const Options& options) {
    const unsigned chain_count = std::max<unsigned>(1, options.chains);
    std::vector<std::uint64_t> checksums(chain_count);
    for (unsigned chain = 0; chain < chain_count; ++chain) {
        checksums[chain] = 0x123456789abcdef0ULL + chain * 0x100000001b3ULL;
    }

    std::vector<std::uint32_t> remaining(static_cast<std::size_t>(options.tasks));
    std::vector<std::uint32_t> successor(static_cast<std::size_t>(options.tasks), INVALID_ID);
    for (std::uint64_t task = 0; task < options.tasks; ++task) {
        const auto id = static_cast<std::uint32_t>(task);
        if (task < chain_count) {
            remaining[id] = 0;
        } else {
            remaining[id] = 1;
            successor[id - chain_count] = id;
        }
    }

    std::mutex queue_mutex;
    std::condition_variable queue_condition;
    std::queue<std::uint32_t> ready;
    bool stopping = false;

    std::mutex done_mutex;
    std::condition_variable done_condition;
    std::uint64_t completed = 0;

    std::vector<std::thread> workers;
    workers.reserve(options.threads);
    for (unsigned worker = 0; worker < options.threads; ++worker) {
        workers.emplace_back([&] {
            while (true) {
                std::uint32_t id;
                {
                    std::unique_lock<std::mutex> lock(queue_mutex);
                    queue_condition.wait(lock, [&] {
                        return stopping || !ready.empty();
                    });
                    if (stopping && ready.empty()) {
                        return;
                    }
                    id = ready.front();
                    ready.pop();
                }

                const unsigned chain = static_cast<unsigned>(id % chain_count);
                checksums[chain] = mix_work(checksums[chain], options.work_units);

                const std::uint32_t next = successor[id];
                if (next != INVALID_ID) {
                    if (--remaining[next] == 0) {
                        {
                            std::lock_guard<std::mutex> lock(queue_mutex);
                            ready.push(next);
                        }
                        queue_condition.notify_one();
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(done_mutex);
                    ++completed;
                    if (completed == options.tasks) {
                        done_condition.notify_all();
                    }
                }
            }
        });
    }

    const auto start = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        for (unsigned chain = 0; chain < chain_count && chain < options.tasks; ++chain) {
            ready.push(chain);
        }
    }
    queue_condition.notify_all();

    {
        std::unique_lock<std::mutex> lock(done_mutex);
        done_condition.wait(lock, [&] { return completed == options.tasks; });
    }
    const auto finished = std::chrono::steady_clock::now();
    const double elapsed = elapsed_ms(start, finished);

    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        stopping = true;
    }
    queue_condition.notify_all();
    for (std::thread& worker : workers) {
        worker.join();
    }

    const bool checksum_ok = verify_checksums(options, checksums);
    const double ns_per_task = elapsed * 1'000'000.0 / static_cast<double>(options.tasks);
    const double mtasks_per_second =
        static_cast<double>(options.tasks) / elapsed / 1'000.0;
    std::printf(
        "central_bench style=index tasks=%llu threads=%u chains=%u work=%llu "
        "elapsed_ms=%.3f ns_per_task=%.2f mtasks_per_s=%.3f checksum_ok=%d\n",
        static_cast<unsigned long long>(options.tasks), options.threads, chain_count,
        static_cast<unsigned long long>(options.work_units), elapsed, ns_per_task,
        mtasks_per_second, checksum_ok ? 1 : 0);

    if (!checksum_ok) {
        return EXIT_FAILURE;
    }
    if (options.max_elapsed_ms > 0.0 && elapsed > options.max_elapsed_ms) {
        return 3;
    }
    return EXIT_SUCCESS;
}

class FunctionCentralPool {
public:
    explicit FunctionCentralPool(unsigned worker_count) {
        workers_.reserve(worker_count);
        for (unsigned i = 0; i < worker_count; ++i) {
            workers_.emplace_back([this] { worker_loop(); });
        }
    }

    ~FunctionCentralPool() { shutdown(); }

    void post(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push(std::move(task));
        }
        condition_.notify_one();
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        condition_.notify_all();
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

private:
    void worker_loop() {
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) {
                    return;
                }
                task = std::move(queue_.front());
                queue_.pop();
            }
            task();
        }
    }

    std::mutex mutex_;
    std::condition_variable condition_;
    std::queue<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

int run_function_style(const Options& options) {
    const unsigned chain_count = std::max<unsigned>(1, options.chains);
    std::vector<std::uint64_t> checksums(chain_count);
    for (unsigned chain = 0; chain < chain_count; ++chain) {
        checksums[chain] = 0x123456789abcdef0ULL + chain * 0x100000001b3ULL;
    }

    FunctionCentralPool pool(options.threads);
    std::atomic<std::uint64_t> completed{0};
    std::mutex done_mutex;
    std::condition_variable done_condition;

    std::function<void(std::uint64_t)> schedule;
    schedule = [&](std::uint64_t id) {
        pool.post([&, id] {
            const unsigned chain = static_cast<unsigned>(id % chain_count);
            checksums[chain] = mix_work(checksums[chain], options.work_units);
            const std::uint64_t next = id + chain_count;
            if (next < options.tasks) {
                schedule(next);
            }
            if (completed.fetch_add(1, std::memory_order_acq_rel) + 1 == options.tasks) {
                std::lock_guard<std::mutex> lock(done_mutex);
                done_condition.notify_all();
            }
        });
    };

    const auto start = std::chrono::steady_clock::now();
    for (unsigned chain = 0; chain < chain_count && chain < options.tasks; ++chain) {
        schedule(chain);
    }

    {
        std::unique_lock<std::mutex> lock(done_mutex);
        done_condition.wait(lock, [&] {
            return completed.load(std::memory_order_acquire) == options.tasks;
        });
    }
    const auto finished = std::chrono::steady_clock::now();
    const double elapsed = elapsed_ms(start, finished);
    pool.shutdown();

    const bool checksum_ok = verify_checksums(options, checksums);
    const double ns_per_task = elapsed * 1'000'000.0 / static_cast<double>(options.tasks);
    const double mtasks_per_second =
        static_cast<double>(options.tasks) / elapsed / 1'000.0;
    std::printf(
        "central_bench style=function tasks=%llu threads=%u chains=%u work=%llu "
        "elapsed_ms=%.3f ns_per_task=%.2f mtasks_per_s=%.3f checksum_ok=%d\n",
        static_cast<unsigned long long>(options.tasks), options.threads, chain_count,
        static_cast<unsigned long long>(options.work_units), elapsed, ns_per_task,
        mtasks_per_second, checksum_ok ? 1 : 0);

    if (!checksum_ok) {
        return EXIT_FAILURE;
    }
    if (options.max_elapsed_ms > 0.0 && elapsed > options.max_elapsed_ms) {
        return 3;
    }
    return EXIT_SUCCESS;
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
        } else if (argument == "--max-ms") {
            options.max_elapsed_ms = std::strtod(next_value().c_str(), nullptr);
        } else if (argument == "--style") {
            options.style = next_value();
        } else if (argument == "--no-verify") {
            options.verify = false;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argument.c_str());
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    if (options.tasks == 0 || options.threads == 0 || options.chains == 0) {
        std::fprintf(stderr, "tasks, threads and chains must be nonzero\n");
        return EXIT_FAILURE;
    }

    if (options.style == "index") {
        return run_index_style(options);
    }
    if (options.style == "function") {
        return run_function_style(options);
    }
    std::fprintf(stderr, "unknown style: %s\n", options.style.c_str());
    return EXIT_FAILURE;
}
