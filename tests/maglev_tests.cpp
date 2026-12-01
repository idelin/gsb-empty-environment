#include "maglev/maglev.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

class TestFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void require(bool condition, const char* expression, int line) {
    if (!condition) {
        throw TestFailure(std::string("line ") + std::to_string(line) +
                          ": requirement failed: " + expression);
    }
}

#define REQUIRE(expression) require((expression), #expression, __LINE__)

template <typename Exception, typename Callable>
void require_throws(Callable&& callable, int line) {
    try {
        callable();
    } catch (const Exception&) {
        return;
    } catch (const std::exception& error) {
        throw TestFailure(std::string("line ") + std::to_string(line) +
                          ": wrong exception type: " + error.what());
    }
    throw TestFailure(std::string("line ") + std::to_string(line) +
                      ": expected exception was not thrown");
}

#define REQUIRE_THROWS(exception_type, expression) \
    require_throws<exception_type>([&] { (void)(expression); }, __LINE__)

constexpr std::uint32_t kTableSize = 65537U;

maglev::FlowKey make_flow(std::uint32_t seed) {
    const auto high = static_cast<std::uint8_t>((seed >> 8U) & 0xFFU);
    const auto low = static_cast<std::uint8_t>(seed & 0xFFU);
    return maglev::FlowKey::tcp_v4(
        {10U, 1U, high, low},
        {192U, 0U, 2U, 1U},
        static_cast<std::uint16_t>(10000U + (seed % 50000U)),
        static_cast<std::uint16_t>(443U));
}

maglev::FlowKey reverse_flow(const maglev::FlowKey& flow) {
    maglev::FlowKey reversed = flow;
    std::swap(reversed.source, reversed.destination);
    std::swap(reversed.source_port, reversed.destination_port);
    return reversed;
}

std::vector<maglev::Backend> uniform_backends(std::size_t count) {
    std::vector<maglev::Backend> backends;
    backends.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        backends.push_back(
            maglev::Backend{"backend-" + std::to_string(index), 1U,
                            maglev::BackendState::Active});
    }
    return backends;
}

void test_prime_validation() {
    const std::array<std::uint64_t, 9> primes{
        2U, 3U, 5U, 7U, 97U, 1009U, 65537U, 999983U, 2147483647U};
    for (const std::uint64_t candidate : primes) {
        REQUIRE(maglev::MaglevTable::is_prime(candidate));
    }

    const std::array<std::uint64_t, 10> composites{
        0U, 1U, 4U, 9U, 15U, 21U, 1001U, 65536U, 999981U, 2147483649ULL};
    for (const std::uint64_t candidate : composites) {
        REQUIRE(!maglev::MaglevTable::is_prime(candidate));
    }

    REQUIRE_THROWS(std::invalid_argument, maglev::MaglevTable(15U));
    REQUIRE_THROWS(std::invalid_argument, maglev::MaglevTable(1U));
    REQUIRE(maglev::MaglevTable(2U).table_size() == 2U);
}

void test_backend_order_independence() {
    std::vector<maglev::Backend> backends{
        {"alpha", 1U, maglev::BackendState::Active},
        {"bravo", 2U, maglev::BackendState::Active},
        {"charlie", 5U, maglev::BackendState::Active},
        {"delta", 3U, maglev::BackendState::Active},
    };

    maglev::MaglevTable forward(1009U);
    forward.build(backends);

    std::reverse(backends.begin(), backends.end());
    maglev::MaglevTable reverse(1009U);
    reverse.build(backends);

    REQUIRE(forward.table_size() == reverse.table_size());
    REQUIRE(forward.backend_count() == reverse.backend_count());
    for (std::size_t slot = 0; slot < forward.table_size(); ++slot) {
        REQUIRE(forward.slot_id(slot) == reverse.slot_id(slot));
    }
    for (std::uint32_t seed = 0; seed < 5000U; ++seed) {
        const maglev::FlowKey flow = make_flow(seed);
        REQUIRE(forward.lookup_id(flow) == reverse.lookup_id(flow));
    }

    std::vector<maglev::Backend> duplicate{
        {"same", 1U, maglev::BackendState::Active},
        {"same", 2U, maglev::BackendState::Active},
    };
    REQUIRE_THROWS(std::invalid_argument, forward.build(duplicate));
}

void test_weight_distribution() {
    std::vector<maglev::Backend> backends{
        {"weight-1", 1U, maglev::BackendState::Active},
        {"weight-2", 2U, maglev::BackendState::Active},
        {"weight-5", 5U, maglev::BackendState::Active},
    };
    maglev::MaglevTable table(kTableSize);
    table.build(backends);

    constexpr double tolerance = 0.025;
    constexpr double total_weight = 8.0;
    for (const maglev::Backend& backend : backends) {
        std::size_t slots = 0;
        for (std::size_t slot = 0; slot < table.table_size(); ++slot) {
            REQUIRE(table.slot_id(slot).has_value());
            if (*table.slot_id(slot) == backend.id) {
                ++slots;
            }
        }
        const double observed =
            static_cast<double>(slots) / static_cast<double>(table.table_size());
        const double expected =
            static_cast<double>(backend.weight) / total_weight;
        REQUIRE(std::abs(observed - expected) <= tolerance);
    }

    std::array<std::size_t, 3> sampled{};
    for (std::uint32_t seed = 0; seed < 40000U; ++seed) {
        const auto backend = table.lookup_id(make_flow(seed));
        REQUIRE(backend.has_value());
        if (*backend == "weight-1") {
            ++sampled[0];
        } else if (*backend == "weight-2") {
            ++sampled[1];
        } else {
            ++sampled[2];
        }
    }
    const std::array<double, 3> expected{1.0 / 8.0, 2.0 / 8.0, 5.0 / 8.0};
    for (std::size_t index = 0; index < sampled.size(); ++index) {
        const double observed =
            static_cast<double>(sampled[index]) / 40000.0;
        REQUIRE(std::abs(observed - expected[index]) <= tolerance);
    }
}

void test_backend_migration() {
    std::vector<maglev::Backend> before = uniform_backends(8U);
    maglev::MaglevTable old_table(kTableSize);
    old_table.build(before);

    std::vector<maglev::Backend> after = before;
    after.erase(after.begin() + 3);
    maglev::MaglevTable removed_table(kTableSize);
    removed_table.build(after);

    std::size_t old_owner_slots = 0;
    std::size_t changed = 0;
    for (std::size_t slot = 0; slot < kTableSize; ++slot) {
        const auto previous = old_table.slot_id(slot);
        const auto current = removed_table.slot_id(slot);
        REQUIRE(previous.has_value());
        REQUIRE(current.has_value());
        if (*previous == "backend-3") {
            ++old_owner_slots;
        }
        if (*previous != *current) {
            ++changed;
        }
    }
    REQUIRE(changed == old_owner_slots);
    const double removal_ratio =
        static_cast<double>(changed) / static_cast<double>(kTableSize);
    REQUIRE(std::abs(removal_ratio - 0.125) <= 0.006);

    std::vector<maglev::Backend> added = before;
    added.push_back(
        maglev::Backend{"backend-8", 1U, maglev::BackendState::Active});
    maglev::MaglevTable added_table(kTableSize);
    added_table.build(added);

    changed = 0;
    for (std::size_t slot = 0; slot < kTableSize; ++slot) {
        REQUIRE(old_table.slot_id(slot).has_value());
        REQUIRE(added_table.slot_id(slot).has_value());
        if (*old_table.slot_id(slot) != *added_table.slot_id(slot)) {
            ++changed;
        }
    }
    const double addition_ratio =
        static_cast<double>(changed) / static_cast<double>(kTableSize);
    REQUIRE(std::abs(addition_ratio - (1.0 / 9.0)) <= 0.006);

    std::vector<maglev::Backend> weighted{
        {"a", 1U, maglev::BackendState::Active},
        {"b", 2U, maglev::BackendState::Active},
        {"c", 3U, maglev::BackendState::Active},
        {"d", 4U, maglev::BackendState::Active},
    };
    maglev::MaglevTable weighted_before(kTableSize);
    weighted_before.build(weighted);
    weighted.erase(weighted.begin() + 2);
    maglev::MaglevTable weighted_after(kTableSize);
    weighted_after.build(weighted);

    changed = 0;
    for (std::size_t slot = 0; slot < kTableSize; ++slot) {
        if (*weighted_before.slot_id(slot) !=
            *weighted_after.slot_id(slot)) {
            ++changed;
        }
    }
    const double weighted_ratio =
        static_cast<double>(changed) / static_cast<double>(kTableSize);
    REQUIRE(std::abs(weighted_ratio - 0.3) <= 0.01);
}

void test_ipv4_ipv6_keys() {
    const maglev::FlowKey v4 = maglev::FlowKey::tcp_v4(
        {127U, 0U, 0U, 1U}, {127U, 0U, 0U, 2U}, 1234U, 80U);
    const maglev::FlowKey v6 = maglev::FlowKey::tcp_v6(
        {0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U},
        {0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U},
        1234U, 80U);
    REQUIRE(v4 != v6);
    REQUIRE(maglev::flow_key_hash(v4) != maglev::flow_key_hash(v6));

    maglev::MaglevTable table(97U);
    table.build(uniform_backends(4U));
    REQUIRE(table.lookup_id(v4).has_value());
    REQUIRE(table.lookup_id(v6).has_value());
}

std::optional<std::string> choose_primary(const maglev::FlowKey&) {
    return std::string("primary");
}

bool always_usable(const std::string&) {
    return true;
}

void test_connection_lifecycle_and_lru() {
    maglev::ConnectionTrackerOptions options;
    options.capacity = 2U;
    options.idle_timeout = 10s;
    options.fin_timeout = 2s;
    options.rst_timeout = 1s;
    maglev::ConnectionTracker tracker(options);

    const maglev::FlowKey first = make_flow(1U);
    const maglev::FlowKey second = make_flow(2U);
    const maglev::FlowKey third = make_flow(3U);
    const auto start = maglev::ConnectionTracker::TimePoint{};

    auto decision = tracker.process(first, maglev::TcpFlags::new_syn(), start,
                                    choose_primary, always_usable);
    REQUIRE(decision.has_value());
    REQUIRE(decision->kind == maglev::RouteKind::New);
    REQUIRE(decision->state == maglev::ConnectionState::SynReceived);

    decision = tracker.process(first, maglev::TcpFlags::established(),
                               start + 1s, choose_primary, always_usable);
    REQUIRE(decision.has_value());
    REQUIRE(decision->kind == maglev::RouteKind::Existing);
    REQUIRE(decision->state == maglev::ConnectionState::Established);
    REQUIRE(tracker.process(reverse_flow(first),
                            maglev::TcpFlags::established(), start + 1s,
                            choose_primary, always_usable)
                .has_value());
    REQUIRE(tracker.inspect(reverse_flow(first), start + 1s).has_value());

    REQUIRE(tracker.process(second, maglev::TcpFlags::new_syn(),
                            start + 2s, choose_primary, always_usable)
                .has_value());
    REQUIRE(tracker.process(first, maglev::TcpFlags::established(),
                            start + 3s, choose_primary, always_usable)
                .has_value());
    REQUIRE(tracker.process(third, maglev::TcpFlags::new_syn(),
                            start + 4s, choose_primary, always_usable)
                .has_value());

    REQUIRE(tracker.size() == 2U);
    REQUIRE(tracker.inspect(first, start + 4s).has_value());
    REQUIRE(!tracker.inspect(second, start + 4s).has_value());
    REQUIRE(tracker.inspect(third, start + 4s).has_value());

    decision = tracker.process(first, maglev::TcpFlags::finish(),
                               start + 5s, choose_primary, always_usable);
    REQUIRE(decision.has_value());
    REQUIRE(decision->state == maglev::ConnectionState::FinWait);
    REQUIRE(tracker.inspect(first, start + 6s).has_value());
    decision = tracker.process(reverse_flow(first), maglev::TcpFlags::finish(),
                               start + 6s, choose_primary, always_usable);
    REQUIRE(decision.has_value());
    REQUIRE(decision->state == maglev::ConnectionState::TimeWait);
    REQUIRE(!tracker.process(first, maglev::TcpFlags::established(),
                             start + 8s + 1ms, choose_primary, always_usable)
                 .has_value());

    const maglev::FlowKey reset_flow = make_flow(4U);
    REQUIRE(tracker.process(reset_flow, maglev::TcpFlags::new_syn(), start,
                            choose_primary, always_usable)
                .has_value());
    decision = tracker.process(reset_flow, maglev::TcpFlags::reset(),
                               start + 100ms, choose_primary, always_usable);
    REQUIRE(decision.has_value());
    REQUIRE(decision->state == maglev::ConnectionState::Closed);
    REQUIRE(tracker.inspect(reset_flow, start + 500ms).has_value());
    REQUIRE(!tracker.process(reset_flow, maglev::TcpFlags::established(),
                             start + 1s + 101ms, choose_primary, always_usable)
                 .has_value());
    REQUIRE(!tracker.process(make_flow(5U), maglev::TcpFlags::established(),
                             start, choose_primary, always_usable)
                 .has_value());
}

void test_idle_expiration() {
    maglev::ConnectionTrackerOptions options;
    options.capacity = 8U;
    options.idle_timeout = 5s;
    maglev::ConnectionTracker tracker(options);
    const auto start = maglev::ConnectionTracker::TimePoint{};
    const maglev::FlowKey flow = make_flow(10U);

    REQUIRE(tracker.process(flow, maglev::TcpFlags::new_syn(), start,
                            choose_primary, always_usable)
                .has_value());
    REQUIRE(tracker.inspect(flow, start + 4999ms).has_value());
    REQUIRE(!tracker.inspect(flow, start + 5s).has_value());
    REQUIRE(tracker.size() == 0U);

    REQUIRE(tracker.process(flow, maglev::TcpFlags::new_syn(), start + 6s,
                            choose_primary, always_usable)
                .has_value());
    REQUIRE(tracker.purge_expired(start + 12s) == 1U);
    REQUIRE(tracker.size() == 0U);
}

void test_balancer_switch_and_failover() {
    maglev::LoadBalancerOptions options;
    options.table_size = 101U;
    options.connection_tracker.capacity = 64U;
    options.connection_tracker.idle_timeout = 60s;
    maglev::LoadBalancer balancer(options);

    std::vector<maglev::Backend> backends{
        {"node-a", 1U, maglev::BackendState::Active},
        {"node-b", 1U, maglev::BackendState::Active},
        {"node-c", 1U, maglev::BackendState::Active},
    };
    balancer.update_backends(backends);
    const std::uint64_t first_generation = balancer.generation();
    const auto first_snapshot = balancer.snapshot();
    REQUIRE(first_snapshot->generation() == first_generation);

    const maglev::FlowKey long_lived = make_flow(100U);
    const auto start = maglev::LoadBalancer::Clock::time_point{};
    auto decision = balancer.process(long_lived, maglev::TcpFlags::new_syn(),
                                     start);
    REQUIRE(decision.has_value());
    REQUIRE(decision->kind == maglev::RouteKind::New);
    const std::string old_backend = decision->backend_id;
    REQUIRE(balancer.connection_count() == 1U);

    decision = balancer.process(reverse_flow(long_lived),
                                maglev::TcpFlags::established(), start + 1s);
    REQUIRE(decision.has_value());
    REQUIRE(decision->backend_id == old_backend);
    REQUIRE(decision->kind == maglev::RouteKind::Existing);
    REQUIRE(decision->state == maglev::ConnectionState::Established);

    for (maglev::Backend& backend : backends) {
        backend.state = backend.id == old_backend
                            ? maglev::BackendState::Drain
                            : maglev::BackendState::Active;
    }
    balancer.update_backends(backends);
    REQUIRE(balancer.generation() == first_generation + 1U);
    REQUIRE(balancer.snapshot()->generation() == first_generation + 1U);
    REQUIRE(first_snapshot->table().table_size() == 101U);
    REQUIRE(first_snapshot->generation() == first_generation);

    decision = balancer.process(reverse_flow(long_lived),
                                maglev::TcpFlags::established(), start + 2s);
    REQUIRE(decision.has_value());
    REQUIRE(decision->backend_id == old_backend);
    REQUIRE(decision->kind == maglev::RouteKind::Existing);

    std::optional<maglev::FlowKey> fresh_flow;
    for (std::uint32_t seed = 200U; seed < 2000U; ++seed) {
        const maglev::FlowKey candidate = make_flow(seed);
        const auto selected = balancer.select_new(candidate);
        if (selected.has_value() && *selected != old_backend) {
            fresh_flow = candidate;
            break;
        }
    }
    REQUIRE(fresh_flow.has_value());
    decision = balancer.process(*fresh_flow, maglev::TcpFlags::new_syn(),
                                start + 2s);
    REQUIRE(decision.has_value());
    REQUIRE(decision->backend_id != old_backend);
    REQUIRE(decision->kind == maglev::RouteKind::New);

    for (maglev::Backend& backend : backends) {
        if (backend.id == old_backend) {
            backend.state = maglev::BackendState::DrainDead;
        }
    }
    balancer.update_backends(backends);
    decision = balancer.process(long_lived, maglev::TcpFlags::established(),
                                start + 3s);
    REQUIRE(decision.has_value());
    REQUIRE(decision->kind == maglev::RouteKind::Failover);
    REQUIRE(decision->backend_id != old_backend);

    const auto info = balancer.snapshot()->is_reusable(old_backend);
    REQUIRE(!info);
}

void test_balancer_removed_backend_failover() {
    maglev::LoadBalancerOptions options;
    options.table_size = 97U;
    maglev::LoadBalancer balancer(options);
    std::vector<maglev::Backend> backends{
        {"left", 1U, maglev::BackendState::Active},
        {"right", 1U, maglev::BackendState::Active},
    };
    balancer.update_backends(backends);

    const maglev::FlowKey flow = make_flow(77U);
    const auto start = maglev::LoadBalancer::Clock::time_point{};
    const auto first =
        balancer.process(flow, maglev::TcpFlags::new_syn(), start);
    REQUIRE(first.has_value());
    const std::string removed = first->backend_id;
    const std::string survivor =
        removed == "left" ? "right" : "left";

    balancer.update_backends(
        {maglev::Backend{survivor, 1U, maglev::BackendState::Active}});
    const auto failed =
        balancer.process(flow, maglev::TcpFlags::established(), start + 1s);
    REQUIRE(failed.has_value());
    REQUIRE(failed->backend_id == survivor);
    REQUIRE(failed->kind == maglev::RouteKind::Failover);
}

void test_concurrent_snapshot_switching() {
    maglev::LoadBalancerOptions options;
    options.table_size = 257U;
    options.connection_tracker.capacity = 2048U;
    options.connection_tracker.idle_timeout = 60s;
    maglev::LoadBalancer balancer(options);

    std::vector<maglev::Backend> base = uniform_backends(6U);
    balancer.update_backends(base);

    std::atomic<bool> failed{false};
    std::atomic<std::uint32_t> writes{0U};

    std::thread writer([&] {
        try {
            for (std::uint32_t iteration = 0; iteration < 600U; ++iteration) {
                std::vector<maglev::Backend> next = base;
                if ((iteration % 3U) == 1U) {
                    next[0].state = maglev::BackendState::Drain;
                } else if ((iteration % 3U) == 2U) {
                    next[1].state = maglev::BackendState::DrainDead;
                    next[2].weight = 3U;
                }
                balancer.update_backends(next);
                writes.fetch_add(1U, std::memory_order_relaxed);
            }
        } catch (...) {
            failed.store(true, std::memory_order_relaxed);
        }
    });

    std::vector<std::thread> readers;
    for (std::uint32_t thread_index = 0; thread_index < 3U;
         ++thread_index) {
        readers.emplace_back([&, thread_index] {
            try {
                for (std::uint32_t iteration = 0; iteration < 5000U;
                     ++iteration) {
                    const maglev::FlowKey flow =
                        make_flow(thread_index * 5000U + iteration);
                    const maglev::TcpFlags flags =
                        ((iteration % 4U) == 0U)
                            ? maglev::TcpFlags::new_syn()
                            : maglev::TcpFlags::established();
                    const auto decision =
                        balancer.process(flow, flags,
                                         maglev::LoadBalancer::Clock::time_point{} +
                                             std::chrono::milliseconds(
                                                 iteration));
                    if (decision.has_value() && decision->backend_id.empty()) {
                        failed.store(true, std::memory_order_relaxed);
                    }
                    const auto snapshot = balancer.snapshot();
                    if (snapshot == nullptr ||
                        snapshot->table().table_size() != 257U) {
                        failed.store(true, std::memory_order_relaxed);
                    }
                }
            } catch (...) {
                failed.store(true, std::memory_order_relaxed);
            }
        });
    }

    writer.join();
    for (std::thread& reader : readers) {
        reader.join();
    }

    REQUIRE(!failed.load(std::memory_order_relaxed));
    REQUIRE(writes.load(std::memory_order_relaxed) == 600U);
    REQUIRE(balancer.generation() ==
            static_cast<std::uint64_t>(writes.load()) + 1U);
    REQUIRE(balancer.connection_count() <= balancer.connection_capacity());
}

}  // namespace

int main() {
    const std::vector<std::pair<const char*, void (*)()>> tests{
        {"prime validation", test_prime_validation},
        {"backend order independence", test_backend_order_independence},
        {"weight distribution", test_weight_distribution},
        {"backend migration", test_backend_migration},
        {"IPv4/IPv6 keys", test_ipv4_ipv6_keys},
        {"connection lifecycle and LRU", test_connection_lifecycle_and_lru},
        {"idle expiration", test_idle_expiration},
        {"balancer switch and failover", test_balancer_switch_and_failover},
        {"removed backend failover", test_balancer_removed_backend_failover},
        {"concurrent snapshot switching", test_concurrent_snapshot_switching},
    };

    std::size_t failures = 0;
    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "[PASS] " << test.first << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "[FAIL] " << test.first << ": " << error.what()
                      << '\n';
        } catch (...) {
            ++failures;
            std::cerr << "[FAIL] " << test.first << ": unknown exception\n";
        }
    }

    if (failures != 0U) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All " << tests.size() << " tests passed\n";
    return 0;
}
