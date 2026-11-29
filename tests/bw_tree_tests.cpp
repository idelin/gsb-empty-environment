#include "bw/bw_tree.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Key = std::uint64_t;
using Value = std::uint64_t;
using Tree = bw::BwTree<Key, Value>;
using Reference = std::map<Key, Value>;

[[noreturn]] void fail(const std::string& message) {
    throw std::runtime_error(message);
}

void require(bool condition, const std::string& message) {
    if (!condition) {
        fail(message);
    }
}

[[nodiscard]] Value value_for(Key key) {
    return key * 2U + 7U;
}

struct EbrProbe {
    explicit EbrProbe(int probe_id) : id(probe_id) {}
    ~EbrProbe() {
        destroyed.fetch_add(1, std::memory_order_relaxed);
        (void)id;
    }

    EbrProbe(const EbrProbe&) = delete;
    EbrProbe& operator=(const EbrProbe&) = delete;

    int id;
    inline static std::atomic<int> destroyed{0};
};

void test_epoch_manager() {
    EbrProbe::destroyed.store(0, std::memory_order_relaxed);
    bw::EpochManager epochs(8);
    {
        bw::EpochManager::Guard outer = epochs.enter();
        epochs.retire(new EbrProbe(1));
        epochs.retire(new EbrProbe(2));
        require(epochs.pending() == 2, "EBR did not enqueue retired objects");
        {
            bw::EpochManager::Guard inner = epochs.enter();
            epochs.advance();
        }
        require(EbrProbe::destroyed.load(std::memory_order_relaxed) == 0,
                "EBR reclaimed while an older guard was active");
        require(epochs.active_threads() == 1,
                "EBR active-thread accounting is wrong");
    }
    require(EbrProbe::destroyed.load(std::memory_order_relaxed) == 2,
            "EBR did not reclaim all retired objects");
    require(epochs.pending() == 0, "EBR pending queue is not empty");
}

void test_mapping_table() {
    bw::MappingTable<int> table(8);
    int a = 1;
    int b = 2;
    const bw::Pid first = table.allocate_pid();
    const bw::Pid second = table.allocate_pid();
    require(first != second, "mapping table allocated duplicate PIDs");
    require(table.install(first, &a), "mapping table install failed");
    require(table.install(second, &b), "mapping table install failed");
    require(table.load(first) == &a, "mapping table load returned wrong node");
    int c = 3;
    require(table.compare_exchange(first, &a, &c),
            "mapping table CAS failed");
    require(table.load(first) == &c, "mapping table CAS result is wrong");
    require(table.clear(second, &b), "mapping table clear failed");
    require(table.load(second) == nullptr, "mapping table clear left a node");
}

void test_single_thread() {
    Tree::Options options;
    options.max_mapping_entries = 4096;
    options.leaf_fanout = 8;
    options.internal_fanout = 6;
    options.delta_threshold = 3;
    options.epoch_slots = 32;

    const std::size_t baseline = Tree::live_node_count();
    const std::size_t delta_baseline = Tree::live_delta_count();
    {
        Tree tree(options);
        require(tree.empty(), "new tree is not empty");
        require(!tree.find(1).has_value(), "empty tree returned a value");

        Reference expected;
        for (Key key = 0; key < 500; ++key) {
            require(tree.insert(key, value_for(key)),
                    "new key was reported as existing");
            expected.emplace(key, value_for(key));
        }
        require(tree.size() == expected.size(), "tree size is wrong");

        for (Key key = 0; key < 500; key += 3) {
            const Value replacement = key + 100000U;
            require(!tree.insert(key, replacement),
                    "existing key was inserted as new");
            expected[key] = replacement;
        }

        const auto range = tree.scan(100, 199);
        require(range.size() == 100, "inclusive range scan size is wrong");
        for (Key key = 100; key < 200; ++key) {
            const auto found = tree.find(key);
            require(found.has_value(), "point query lost a key");
            require(*found == expected[key], "point query returned wrong value");
        }

        for (Key key = 0; key < 500; key += 2) {
            require(tree.erase(key), "erase of present key failed");
            expected.erase(key);
        }
        for (Key key = 0; key < 500; ++key) {
            require(tree.find(key).has_value() ==
                        (expected.find(key) != expected.end()),
                    "presence mismatch after erase");
        }

        const auto all = tree.scan_all();
        require(all.size() == expected.size(), "scan_all size mismatch");
        auto expected_it = expected.begin();
        for (const auto& entry : all) {
            require(expected_it != expected.end(), "scan_all has extra entries");
            require(entry.first == expected_it->first,
                    "scan_all key mismatch");
            require(entry.second == expected_it->second,
                    "scan_all value mismatch");
            ++expected_it;
        }
        require(expected_it == expected.end(), "scan_all is missing entries");

        for (Key key = 1; key < 500; key += 2) {
            require(tree.erase(key), "erase of remaining key failed");
        }
        require(tree.empty(), "tree is not empty after deleting every key");
        require(tree.size() == 0, "tree size is not zero after full deletion");
        require(tree.scan_all().empty(), "full deletion left visible entries");
        require(tree.scan(100, 50).empty(), "inverted range scan is not empty");

        for (Key key = 0; key < 80; ++key) {
            require(tree.insert(key, value_for(key)),
                    "insert failed after full deletion");
        }
        require(tree.size() == 80, "reinsertion after full deletion failed");

        const Tree::Stats stats = tree.stats();
        require(stats.splits > 0, "single-thread test did not split");
        require(stats.consolidations > 0,
                "single-thread test did not consolidate");
        require(stats.merges > 0, "single-thread test did not merge");
    }
    require(Tree::live_node_count() == baseline,
            "single-thread tree leaked nodes");
    require(Tree::live_delta_count() == delta_baseline,
            "single-thread tree leaked delta records");
}

class FailureRecorder {
public:
    void record(std::exception_ptr failure) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!failure_) {
            failure_ = failure;
        }
    }

    void rethrow_if_failed() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (failure_) {
            std::rethrow_exception(failure_);
        }
    }

private:
    std::mutex mutex_;
    std::exception_ptr failure_;
};

void validate_scan(const std::vector<std::pair<Key, Value>>& entries,
                   Key low, Key high, bool check_range) {
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const auto& entry = entries[index];
        require(entry.second == value_for(entry.first),
                "concurrent scan returned a corrupted value");
        if (check_range) {
            require(entry.first >= low && entry.first <= high,
                    "range scan returned an out-of-range key");
        }
        if (index != 0) {
            require(entries[index - 1].first < entry.first,
                    "scan output is not strictly ordered");
        }
    }
}

void test_concurrent_stress() {
    Tree::Options options;
    options.max_mapping_entries = 1U << 20U;
    options.leaf_fanout = 32;
    options.internal_fanout = 12;
    options.delta_threshold = 5;
    options.epoch_slots = 256;

    constexpr std::size_t thread_count = 8;
    constexpr Key key_count = 12000;
    constexpr Key extended_key_count = 15000;
    const std::size_t baseline = Tree::live_node_count();
    const std::size_t delta_baseline = Tree::live_delta_count();
    FailureRecorder recorder;
    {
        Tree tree(options);
        std::atomic<bool> stop_scanners{false};
        std::vector<std::thread> scanners;
        scanners.reserve(2);
        for (std::size_t scanner = 0; scanner < 2; ++scanner) {
            scanners.emplace_back([&tree, &stop_scanners, &recorder, scanner]() {
                try {
                    std::uint64_t iteration = 0;
                    while (!stop_scanners.load(std::memory_order_acquire)) {
                        const Key low =
                            (iteration * 977U + scanner * 131U) % key_count;
                        const Key high =
                            std::min<Key>(key_count - 1U, low + 600U);
                        const auto range = tree.scan(low, high);
                        validate_scan(range, low, high, true);

                        const Key probe =
                            (iteration * 7919U + scanner * 43U) % key_count;
                        const auto found = tree.find(probe);
                        if (found.has_value()) {
                            require(*found == value_for(probe),
                                    "concurrent find returned a wrong value");
                        }
                        ++iteration;
                    }
                } catch (...) {
                    recorder.record(std::current_exception());
                    stop_scanners.store(true, std::memory_order_release);
                }
            });
        }

        std::vector<std::thread> workers;
        workers.reserve(thread_count);
        for (std::size_t index = 0; index < thread_count; ++index) {
            workers.emplace_back([&tree, &recorder, index]() {
                try {
                    for (Key key = index; key < key_count;
                         key += thread_count) {
                        require(tree.insert(key, value_for(key)),
                                "concurrent insert duplicate");
                    }
                } catch (...) {
                    recorder.record(std::current_exception());
                }
            });
        }
        for (std::thread& thread : workers) {
            thread.join();
        }
        workers.clear();

        for (std::size_t index = 0; index < thread_count; ++index) {
            workers.emplace_back([&tree, &recorder, index]() {
                try {
                    for (Key key = index; key < 5000;
                         key += thread_count) {
                        require(tree.erase(key),
                                "concurrent erase of lower block failed");
                    }
                } catch (...) {
                    recorder.record(std::current_exception());
                }
            });
        }
        for (std::thread& thread : workers) {
            thread.join();
        }
        workers.clear();

        for (std::size_t index = 0; index < thread_count; ++index) {
            workers.emplace_back([&tree, &recorder, index]() {
                try {
                    for (Key key = index; key < 2500;
                         key += thread_count) {
                        require(tree.insert(key, value_for(key)),
                                "reinsert was not reported as new");
                    }
                    for (Key key = 6000U + index; key < key_count;
                         key += thread_count) {
                        if (key % 5U == 0U) {
                            require(!tree.insert(key, value_for(key)),
                                    "update was reported as insertion");
                        }
                    }
                } catch (...) {
                    recorder.record(std::current_exception());
                }
            });
        }
        for (std::thread& thread : workers) {
            thread.join();
        }
        workers.clear();

        for (std::size_t index = 0; index < thread_count; ++index) {
            workers.emplace_back([&tree, &recorder, index]() {
                try {
                    for (Key key = 5000U + index; key < 7000U;
                         key += thread_count) {
                        require(tree.erase(key),
                                "concurrent erase of middle block failed");
                    }
                } catch (...) {
                    recorder.record(std::current_exception());
                }
            });
        }
        for (std::thread& thread : workers) {
            thread.join();
        }
        workers.clear();

        // Concurrent insert and delete in the same phase, on disjoint keys.
        for (std::size_t index = 0; index < thread_count; ++index) {
            workers.emplace_back([&tree, &recorder, index]() {
                try {
                    for (Key key = 7000U + index; key < 9000U;
                         key += thread_count) {
                        require(tree.erase(key),
                                "mixed-phase erase failed");
                    }
                    for (Key key = 12000U + index; key < extended_key_count;
                         key += thread_count) {
                        require(tree.insert(key, value_for(key)),
                                "mixed-phase insert duplicate");
                    }
                } catch (...) {
                    recorder.record(std::current_exception());
                }
            });
        }
        for (std::thread& thread : workers) {
            thread.join();
        }
        workers.clear();

        stop_scanners.store(true, std::memory_order_release);
        for (std::thread& thread : scanners) {
            thread.join();
        }
        recorder.rethrow_if_failed();

        Reference expected;
        for (Key key = 0; key < key_count; ++key) {
            expected.emplace(key, value_for(key));
        }
        for (Key key = 0; key < 5000; ++key) {
            expected.erase(key);
        }
        for (Key key = 0; key < 2500; ++key) {
            expected.emplace(key, value_for(key));
        }
        for (Key key = 6000; key < key_count; ++key) {
            if (key % 5U == 0U) {
                expected[key] = value_for(key);
            }
        }
        for (Key key = 5000; key < 7000; ++key) {
            expected.erase(key);
        }
        for (Key key = 7000; key < 9000; ++key) {
            expected.erase(key);
        }
        for (Key key = 12000; key < extended_key_count; ++key) {
            expected.emplace(key, value_for(key));
        }

        const auto actual = tree.scan_all();
        require(actual.size() == expected.size(),
                "stress result size differs from reference map");
        auto expected_it = expected.begin();
        for (const auto& entry : actual) {
            require(expected_it != expected.end(),
                    "stress result contains extra keys");
            require(entry.first == expected_it->first,
                    "stress result key differs from reference map");
            require(entry.second == expected_it->second,
                    "stress result value differs from reference map");
            ++expected_it;
        }
        require(expected_it == expected.end(),
                "stress result is missing keys from reference map");

        const Tree::Stats stats = tree.stats();
        std::cerr << "stress stats: splits=" << stats.splits
                  << " merges=" << stats.merges
                  << " consolidations=" << stats.consolidations
                  << " helped=" << stats.helped_links
                  << " retries=" << stats.retries
                  << " nodes=" << stats.live_nodes
                  << " pending=" << stats.pending_reclaims << '\n';
        require(stats.splits > 0, "stress test did not split");
        require(stats.consolidations > 0,
                "stress test did not consolidate");
        require(stats.merges > 0, "stress test did not merge");
        require(stats.helped_links > 0,
                "cooperative split helping was not exercised");
    }
    require(Tree::live_node_count() == baseline,
            "stress test leaked nodes after destruction");
    require(Tree::live_delta_count() == delta_baseline,
            "stress test leaked delta records after destruction");
}

}  // namespace

int main() {
    try {
        test_epoch_manager();
        test_mapping_table();
        test_single_thread();
        test_concurrent_stress();
        std::cout << "all bw_tree tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "bw_tree test failure: " << error.what() << '\n';
        return 1;
    }
}
