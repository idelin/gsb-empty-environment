#include "art/adaptive_radix_tree.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::cerr << "stress CHECK failed: " << expression << " at " << file
                  << ':' << line << '\n';
        ++g_failures;
    }
}

#define CHECK(condition) \
    check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

std::string byte_key(int value) {
    return std::string(1, static_cast<char>(static_cast<unsigned char>(value)));
}

int byte_compare(std::string_view left, std::string_view right) {
    const std::size_t common = std::min(left.size(), right.size());
    if (common != 0 && std::memcmp(left.data(), right.data(), common) != 0) {
        return std::memcmp(left.data(), right.data(), common);
    }
    if (left.size() < right.size()) {
        return -1;
    }
    if (left.size() > right.size()) {
        return 1;
    }
    return 0;
}

unsigned environment_unsigned(const char* name, unsigned fallback) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return fallback;
    }
    return static_cast<unsigned>(std::strtoul(value, nullptr, 10));
}

std::vector<std::string> make_mixed_keys() {
    std::vector<std::string> keys;
    keys.reserve(2048);

    for (int byte = 0; byte < 256; ++byte) {
        keys.push_back(byte_key(byte));
    }
    for (int i = 0; i < 256; ++i) {
        keys.push_back(byte_key(i) + byte_key((i * 7 + 3) & 0xff));
    }
    for (int family = 0; family < 32; ++family) {
        const std::string prefix = "prefix-family-" + std::to_string(family) + "-";
        keys.push_back(prefix);
        for (int suffix = 0; suffix < 16; ++suffix) {
            keys.push_back(prefix + std::to_string(suffix));
        }
    }
    keys.push_back(std::string("binary\0key", 10));
    keys.push_back(std::string("\0leading-nul", 12));
    keys.push_back(std::string(32, 'z') + "tail");
    keys.push_back(std::string(32, 'z'));
    return keys;
}

void validate_order_and_reads(const art::AdaptiveRadixTree& tree) {
    const std::vector<art::Entry> entries = tree.all();

    for (std::size_t i = 1; i < entries.size(); ++i) {
        CHECK(byte_compare(entries[i - 1].key, entries[i].key) < 0);
    }

    for (const art::Entry& entry : entries) {
        std::uint64_t value = 0;
        CHECK(tree.get(entry.key, value));
        CHECK(value == entry.value);
    }

    const std::vector<std::string> prefixes = {
        "", "a", "prefix-family-0-", "prefix-family-17-",
        std::string("\0", 1), std::string(32, 'z')};
    for (const std::string& prefix : prefixes) {
        const std::vector<art::Entry> scanned = tree.prefix_scan(prefix);
        std::vector<art::Entry> expected;
        for (const art::Entry& entry : entries) {
            if (entry.key.size() >= prefix.size() &&
                std::memcmp(entry.key.data(), prefix.data(), prefix.size()) == 0) {
                expected.push_back(entry);
            }
        }
        CHECK(scanned.size() == expected.size());
        const std::size_t count = std::min(scanned.size(), expected.size());
        for (std::size_t i = 0; i < count; ++i) {
            CHECK(byte_compare(scanned[i].key, expected[i].key) == 0);
            CHECK(scanned[i].value == expected[i].value);
        }
        for (std::size_t i = 1; i < scanned.size(); ++i) {
            CHECK(byte_compare(scanned[i - 1].key, scanned[i].key) < 0);
        }
    }

    const std::vector<art::Entry> range =
        tree.range_scan("prefix-family-10-", "prefix-family-20-");
    for (std::size_t i = 1; i < range.size(); ++i) {
        CHECK(byte_compare(range[i - 1].key, range[i].key) < 0);
    }
    for (const art::Entry& entry : range) {
        CHECK(byte_compare(entry.key, "prefix-family-10-") >= 0);
        CHECK(byte_compare(entry.key, "prefix-family-20-") < 0);
    }
}

void run_mixed_workload(unsigned thread_count, unsigned operations_per_thread) {
    art::AdaptiveRadixTree tree;
    const std::vector<std::string> keys = make_mixed_keys();
    std::atomic<unsigned long long> total_operations{0};
    std::atomic<bool> start{false};

    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (unsigned thread_id = 0; thread_id < thread_count; ++thread_id) {
        workers.emplace_back([&, thread_id]() {
            std::mt19937_64 rng(0x57A115ULL +
                                static_cast<std::uint64_t>(thread_id) *
                                    0x9e3779b97f4a7c15ULL);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            for (unsigned operation = 0; operation < operations_per_thread;
                 ++operation) {
                const std::string& key = keys[rng() % keys.size()];
                const unsigned choice = static_cast<unsigned>(rng() % 100);
                if (choice < 45) {
                    const std::uint64_t value =
                        (static_cast<std::uint64_t>(thread_id) << 48) |
                        (static_cast<std::uint64_t>(operation) << 8) |
                        static_cast<std::uint64_t>(choice);
                    tree.upsert(key, value);
                } else if (choice < 72) {
                    std::uint64_t value = 0;
                    (void)tree.get(key, value);
                } else {
                    (void)tree.erase(key);
                }
                total_operations.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    start.store(true, std::memory_order_release);
    for (std::thread& worker : workers) {
        worker.join();
    }

    std::cout << "mixed workload: " << total_operations.load()
              << " operations, size=" << tree.size() << '\n';
    validate_order_and_reads(tree);
    tree.clear();
    CHECK(tree.empty());
}

void run_concurrent_gradient(unsigned thread_count) {
    art::AdaptiveRadixTree tree;
    std::vector<std::string> keys;
    keys.reserve(256);
    for (int byte = 0; byte < 256; ++byte) {
        keys.push_back(byte_key(byte));
    }

    std::vector<std::thread> inserters;
    inserters.reserve(thread_count);
    for (unsigned thread_id = 0; thread_id < thread_count; ++thread_id) {
        inserters.emplace_back([&, thread_id]() {
            std::mt19937_64 rng(0x6A7E + thread_id);
            for (int round = 0; round < 3; ++round) {
                std::vector<int> order;
                order.reserve(256);
                for (int byte = 0; byte < 256; ++byte) {
                    order.push_back(byte);
                }
                std::shuffle(order.begin(), order.end(), rng);
                for (int byte : order) {
                    tree.upsert(keys[static_cast<std::size_t>(byte)],
                                static_cast<std::uint64_t>(byte + 1));
                }
            }
        });
    }
    for (std::thread& worker : inserters) {
        worker.join();
    }

    CHECK(tree.size() == 256);
    const art::DebugStats stats = tree.debug_stats();
    CHECK(stats.node256 == 1);
    CHECK(stats.leaves == 256);
    for (int byte = 0; byte < 256; ++byte) {
        std::uint64_t value = 0;
        CHECK(tree.get(keys[static_cast<std::size_t>(byte)], value));
        CHECK(value == static_cast<std::uint64_t>(byte + 1));
    }

    std::vector<std::thread> erasers;
    erasers.reserve(thread_count);
    for (unsigned thread_id = 0; thread_id < thread_count; ++thread_id) {
        erasers.emplace_back([&, thread_id]() {
            std::mt19937_64 rng(0xE15E + thread_id);
            for (int round = 0; round < 2; ++round) {
                std::vector<int> order;
                order.reserve(256);
                for (int byte = 0; byte < 256; ++byte) {
                    order.push_back(byte);
                }
                std::shuffle(order.begin(), order.end(), rng);
                for (int byte : order) {
                    (void)tree.erase(keys[static_cast<std::size_t>(byte)]);
                }
            }
        });
    }
    for (std::thread& worker : erasers) {
        worker.join();
    }

    CHECK(tree.empty());
    CHECK(tree.all().empty());
}

} // namespace

int main() {
    unsigned hardware = std::thread::hardware_concurrency();
    unsigned default_threads = hardware == 0 ? 4U : std::min(8U, hardware);
    const unsigned threads = environment_unsigned("ART_STRESS_THREADS",
                                                  default_threads);
    const unsigned operations =
        environment_unsigned("ART_STRESS_OPS_PER_THREAD", 2000U);

    std::cout << "art_stress_tests: threads=" << threads
              << " operations_per_thread=" << operations << '\n';

    run_mixed_workload(threads, operations);
    run_concurrent_gradient(std::max(2U, std::min(threads, 8U)));

    if (g_failures == 0) {
        std::cout << "art_stress_tests: all stress checks passed\n";
        return 0;
    }
    std::cerr << "art_stress_tests: " << g_failures
              << " check(s) failed\n";
    return 1;
}
