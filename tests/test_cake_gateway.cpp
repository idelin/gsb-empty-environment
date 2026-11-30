#include "cake_gateway.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using cake::CakeGateway;
using cake::DequeueStatus;
using cake::DropReason;
using cake::EcnCodepoint;
using cake::EnqueueStatus;
using cake::FlowKey;
using cake::FlowLane;
using cake::Packet;
using cake::Timestamp;

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message)
        : std::runtime_error(message) {}
};

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        throw TestFailure(std::string("check failed at line ") +
                          std::to_string(line) + ": " + expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

FlowKey make_key(std::uint16_t source_port,
                 std::uint8_t protocol = 6U,
                 std::uint8_t source_host = 10U) {
    const std::array<std::uint8_t, 4> source{
        source_host, 0U, 0U, 1U};
    const std::array<std::uint8_t, 4> destination{10U, 0U, 0U, 2U};
    return FlowKey::ipv4(source, destination, source_port, 443U, protocol);
}

Packet make_packet(std::uint64_t id,
                   std::uint32_t bytes,
                   EcnCodepoint ecn = EcnCodepoint::NotEct) {
    return Packet{id, bytes, ecn};
}

cake::GatewayConfig base_config() {
    cake::GatewayConfig config;
    config.set_count = 8U;
    config.max_total_bytes = 1U << 20U;
    config.max_total_packets = 10'000U;
    config.drr.quantum = 100;
    config.cobalt.target_ns = 1'000'000'000;
    config.cobalt.interval_ns = 2'000'000'000;
    config.blue.increment = 0.0;
    config.blue.decrement = 0.0;
    return config;
}

void test_eight_way_associative_table() {
    cake::GatewayConfig config = base_config();
    config.set_count = 1U;
    CakeGateway gateway(config);

    for (std::uint16_t index = 0U; index < 8U; ++index) {
        const FlowKey key = make_key(static_cast<std::uint16_t>(1000U + index));
        CHECK(gateway.set_index(key) == 0U);
        const auto result = gateway.enqueue(key, make_packet(index, 10U), 0);
        CHECK(result.status == EnqueueStatus::Enqueued);
    }

    CHECK(gateway.flow_count() == 8U);
    CHECK(gateway.set_usage(0U) == 8U);
    CHECK(gateway.stats().classifier_misses == 8U);

    const FlowKey first = make_key(1000U);
    const auto hit = gateway.enqueue(first, make_packet(100U, 10U), 0);
    CHECK(hit.status == EnqueueStatus::Enqueued);
    CHECK(!hit.replaced_table_entry);
    CHECK(gateway.flow_count() == 8U);
    CHECK(gateway.stats().classifier_hits == 1U);

    const FlowKey ninth = make_key(1008U);
    const auto replaced =
        gateway.enqueue(ninth, make_packet(101U, 10U), 0);
    CHECK(replaced.status == EnqueueStatus::Enqueued);
    CHECK(replaced.replaced_table_entry);
    CHECK(replaced.classification_dropped_packets == 1U);
    CHECK(gateway.flow_count() == 8U);
    CHECK(!gateway.flow_stats(make_key(1001U)).has_value());
    CHECK(gateway.flow_stats(first).has_value());
    CHECK(gateway.flow_stats(ninth).has_value());
    CHECK(gateway.stats().classifier_replacements == 1U);
    CHECK(gateway.stats().classifier_evictions == 1U);
}

void test_drr_quantum_and_old_flow_reactivation() {
    cake::GatewayConfig config = base_config();
    config.drr.quantum = 100;
    CakeGateway gateway(config);
    const FlowKey key = make_key(2000U);

    for (std::uint64_t index = 0U; index < 5U; ++index) {
        CHECK(gateway.enqueue(key, make_packet(index, 30U), 0).status ==
              EnqueueStatus::Enqueued);
    }

    auto stats = gateway.flow_stats(key);
    CHECK(stats.has_value());
    CHECK(stats->lane == FlowLane::NewFlows);
    CHECK(stats->deficit == 100);

    for (std::uint64_t index = 0U; index < 4U; ++index) {
        const auto result = gateway.dequeue(0);
        CHECK(result.status == DequeueStatus::Delivered);
        CHECK(result.packet.has_value());
        CHECK(result.packet->id == index);
    }

    stats = gateway.flow_stats(key);
    CHECK(stats.has_value());
    CHECK(stats->lane == FlowLane::OldFlows);
    CHECK(stats->deficit == 80);
    CHECK(gateway.new_flow_count() == 0U);
    CHECK(gateway.old_flow_count() == 1U);

    const auto drained = gateway.dequeue(0);
    CHECK(drained.status == DequeueStatus::Delivered);
    CHECK(drained.packet->id == 4U);
    stats = gateway.flow_stats(key);
    CHECK(stats.has_value());
    CHECK(stats->lane == FlowLane::Inactive);
    CHECK(gateway.active_flow_count() == 0U);

    CHECK(gateway.enqueue(key, make_packet(5U, 30U), 0).status ==
          EnqueueStatus::Enqueued);
    stats = gateway.flow_stats(key);
    CHECK(stats.has_value());
    CHECK(stats->lane == FlowLane::NewFlows);
    CHECK(stats->deficit == 100);
}

void test_idle_slot_preferred_over_lru() {
    cake::GatewayConfig config = base_config();
    config.set_count = 1U;
    config.drr.quantum = 1'000U;
    CakeGateway gateway(config);

    const FlowKey recently_idle = make_key(2500U);
    for (std::uint16_t index = 0U; index < 8U; ++index) {
        const FlowKey key = make_key(static_cast<std::uint16_t>(2500U + index));
        CHECK(gateway.enqueue(key, make_packet(index, 10U), 0).status ==
              EnqueueStatus::Enqueued);
        CHECK(gateway.enqueue(key, make_packet(100U + index, 10U), 0).status ==
              EnqueueStatus::Enqueued);
    }

    for (std::uint64_t index = 0U; index < 20U; ++index) {
        CHECK(gateway.enqueue(recently_idle, make_packet(200U + index, 10U), 0)
                  .status == EnqueueStatus::Enqueued);
    }
    for (std::uint64_t index = 0U; index < 22U; ++index) {
        CHECK(gateway.dequeue(0).status == DequeueStatus::Delivered);
    }
    CHECK(gateway.flow_stats(recently_idle)->lane == FlowLane::Inactive);
    CHECK(gateway.active_flow_count() == 7U);

    const FlowKey replacement = make_key(2600U);
    const auto result =
        gateway.enqueue(replacement, make_packet(1000U, 10U), 0);
    CHECK(result.replaced_table_entry);
    CHECK(!gateway.flow_stats(recently_idle).has_value());
    CHECK(gateway.flow_stats(replacement).has_value());
}

void test_sparse_flow_isolated_from_old_elephant() {
    cake::GatewayConfig config = base_config();
    config.drr.quantum = 100;
    CakeGateway gateway(config);
    const FlowKey elephant = make_key(3000U);
    const FlowKey sparse = make_key(3001U);

    for (std::uint64_t index = 0U; index < 10U; ++index) {
        CHECK(gateway.enqueue(elephant, make_packet(index, 50U), 0).status ==
              EnqueueStatus::Enqueued);
    }
    CHECK(gateway.dequeue(0).packet->id == 0U);
    CHECK(gateway.dequeue(0).packet->id == 1U);
    CHECK(gateway.flow_stats(elephant)->lane == FlowLane::OldFlows);

    CHECK(gateway.enqueue(sparse, make_packet(900U, 10U), 0).status ==
          EnqueueStatus::Enqueued);
    CHECK(gateway.flow_stats(sparse)->lane == FlowLane::NewFlows);
    CHECK(gateway.new_flow_count() == 1U);
    CHECK(gateway.old_flow_count() == 1U);

    const auto sparse_result = gateway.dequeue(0);
    CHECK(sparse_result.status == DequeueStatus::Delivered);
    CHECK(sparse_result.packet.has_value());
    CHECK(sparse_result.packet->id == 900U);
    CHECK(sparse_result.flow.has_value());
    CHECK(*sparse_result.flow == sparse);

    const auto elephant_result = gateway.dequeue(0);
    CHECK(elephant_result.packet.has_value());
    CHECK(elephant_result.packet->id == 2U);
}

void test_codel_ecn_ce_marking_and_drop() {
    cake::GatewayConfig config = base_config();
    config.drr.quantum = 1'000'000;
    config.cobalt.target_ns = 1'000'000;
    config.cobalt.interval_ns = 2'000'000;
    CakeGateway gateway(config);
    const FlowKey ecn_flow = make_key(4000U);

    for (std::uint64_t index = 0U; index < 8U; ++index) {
        CHECK(gateway.enqueue(ecn_flow,
                              make_packet(index, 100U, EcnCodepoint::Ect0),
                              0)
                  .status == EnqueueStatus::Enqueued);
    }

    const auto warmup = gateway.dequeue(1'000'000);
    CHECK(warmup.status == DequeueStatus::Delivered);
    CHECK(gateway.flow_stats(ecn_flow)->cobalt_dropping == false);

    const auto marked = gateway.dequeue(3'000'000);
    CHECK(marked.status == DequeueStatus::CongestionMarked);
    CHECK(marked.packet.has_value());
    CHECK(marked.packet->ecn == EcnCodepoint::Ce);
    CHECK(gateway.stats().cobalt_ce_marks == 1U);
    CHECK(gateway.flow_stats(ecn_flow)->cobalt_marks == 1U);

    CakeGateway drop_gateway(config);
    const FlowKey plain_flow = make_key(4001U);
    for (std::uint64_t index = 0U; index < 8U; ++index) {
        CHECK(drop_gateway.enqueue(
                  plain_flow, make_packet(index, 100U), 0)
                  .status == EnqueueStatus::Enqueued);
    }
    static_cast<void>(drop_gateway.dequeue(1'000'000));
    const auto dropped = drop_gateway.dequeue(3'000'000);
    CHECK(dropped.status == DequeueStatus::Dropped);
    CHECK(!dropped.packet.has_value());
    CHECK(dropped.drop_reason == DropReason::Cobalt);
    CHECK(drop_gateway.stats().cobalt_drops == 1U);
}

void test_cobalt_count_exponential_decay() {
    cake::CobaltConfig cobalt;
    cobalt.target_ns = 1'000'000;
    cobalt.interval_ns = 2'000'000;
    cake::BlueConfig blue;
    blue.increment = 0.0;
    cake::CobaltBlue aqm(cobalt, blue, 7U);

    CHECK(!aqm.evaluate(1'000'000, 0, false).drop);
    CHECK(aqm.evaluate(3'000'000, 0, false).drop);
    CHECK(aqm.cobalt_count() == 1U);
    CHECK(aqm.evaluate(5'000'000, 0, false).drop);
    CHECK(aqm.cobalt_count() == 2U);
    CHECK(aqm.evaluate(7'000'000, 0, false).drop);
    CHECK(aqm.cobalt_count() == 3U);

    const auto exit = aqm.evaluate(7'000'000, 7'000'000, false);
    CHECK(!exit.drop);
    CHECK(!aqm.cobalt_dropping());
    CHECK(aqm.cobalt_count() == 2U);
    aqm.tick(9'000'000);
    CHECK(aqm.cobalt_count() == 1U);
}

void test_blue_penalty_and_idle_decay() {
    cake::GatewayConfig config = base_config();
    config.max_total_bytes = 500U;
    config.max_total_packets = 100U;
    config.drr.quantum = 1'000'000;
    config.blue.increment = 1.0;
    config.blue.decrement = 0.5;
    config.blue.max_probability = 1.0;
    config.blue.freeze_time_ns = 10'000'000;
    CakeGateway gateway(config);
    const FlowKey flood = make_key(5000U, cake::kUdpProtocol);

    for (std::uint64_t index = 0U; index < 5U; ++index) {
        CHECK(gateway.enqueue(flood, make_packet(index, 100U), 0).status ==
              EnqueueStatus::Enqueued);
    }
    const auto overflow = gateway.enqueue(flood, make_packet(5U, 100U), 0);
    CHECK(overflow.status == EnqueueStatus::Enqueued);
    CHECK(overflow.overflow_dropped_packets == 1U);
    CHECK(gateway.stats().fattest_head_drops == 1U);
    CHECK(gateway.flow_stats(flood)->blue_drop_probability == 1.0);

    const auto blue_drop = gateway.enqueue(flood, make_packet(6U, 100U), 0);
    CHECK(blue_drop.status == EnqueueStatus::DroppedBlue);
    CHECK(gateway.stats().blue_drops == 1U);
    CHECK(gateway.queued_packets() == 5U);

    for (std::uint64_t index = 0U; index < 5U; ++index) {
        CHECK(gateway.dequeue(0).status == DequeueStatus::Delivered);
    }
    CHECK(gateway.flow_stats(flood)->lane == FlowLane::Inactive);
    CHECK(gateway.flow_stats(flood)->blue_drop_probability == 1.0);

    gateway.tick(21'000'000);
    CHECK(gateway.flow_stats(flood)->blue_drop_probability == 0.0);
}

void test_fattest_flow_head_drop() {
    cake::GatewayConfig config = base_config();
    config.max_total_bytes = 800U;
    config.max_total_packets = 100U;
    config.drr.quantum = 1'000'000;
    CakeGateway gateway(config);
    const FlowKey elephant = make_key(6000U);
    const FlowKey interactive = make_key(6001U);
    const FlowKey newcomer = make_key(6002U);

    for (std::uint64_t index = 0U; index < 6U; ++index) {
        CHECK(gateway.enqueue(elephant,
                              make_packet(100U + index, 100U),
                              0)
                  .status == EnqueueStatus::Enqueued);
    }
    for (std::uint64_t index = 0U; index < 4U; ++index) {
        CHECK(gateway.enqueue(interactive,
                              make_packet(200U + index, 50U),
                              0)
                  .status == EnqueueStatus::Enqueued);
    }
    CHECK(gateway.queued_bytes() == 800U);

    const auto admitted =
        gateway.enqueue(newcomer, make_packet(300U, 50U), 0);
    CHECK(admitted.status == EnqueueStatus::Enqueued);
    CHECK(admitted.overflow_dropped_packets == 1U);
    CHECK(admitted.overflow_dropped_bytes == 100U);
    CHECK(gateway.queued_bytes() == 750U);
    CHECK(gateway.flow_stats(elephant)->queue_bytes == 500U);
    CHECK(gateway.flow_stats(elephant)->oldest_packet_id == 101U);
    CHECK(gateway.flow_stats(interactive)->queue_bytes == 200U);
    CHECK(gateway.flow_stats(newcomer)->queue_bytes == 50U);
    CHECK(gateway.stats().fattest_head_drops == 1U);

    const auto first = gateway.dequeue(0);
    CHECK(first.packet.has_value());
    CHECK(first.packet->id == 101U);
}

void test_packet_limit_uses_fattest_head() {
    cake::GatewayConfig config = base_config();
    config.max_total_bytes = 1U << 20U;
    config.max_total_packets = 10U;
    config.drr.quantum = 1'000'000;
    CakeGateway gateway(config);
    const FlowKey elephant = make_key(7000U);
    const FlowKey interactive = make_key(7001U);
    const FlowKey newcomer = make_key(7002U);

    for (std::uint64_t index = 0U; index < 6U; ++index) {
        CHECK(gateway.enqueue(elephant,
                              make_packet(100U + index, 100U),
                              0)
                  .status == EnqueueStatus::Enqueued);
    }
    for (std::uint64_t index = 0U; index < 4U; ++index) {
        CHECK(gateway.enqueue(interactive,
                              make_packet(200U + index, 50U),
                              0)
                  .status == EnqueueStatus::Enqueued);
    }
    CHECK(gateway.queued_packets() == 10U);

    const auto admitted =
        gateway.enqueue(newcomer, make_packet(300U, 10U), 0);
    CHECK(admitted.status == EnqueueStatus::Enqueued);
    CHECK(admitted.overflow_dropped_packets == 1U);
    CHECK(gateway.queued_packets() == 10U);
    CHECK(gateway.flow_stats(elephant)->queue_bytes == 500U);
    CHECK(gateway.flow_stats(elephant)->oldest_packet_id == 101U);
    CHECK(gateway.flow_stats(interactive)->queue_packets == 4U);
    CHECK(gateway.flow_stats(newcomer)->queue_packets == 1U);
}

}  // namespace

int main() {
    try {
        test_eight_way_associative_table();
        test_drr_quantum_and_old_flow_reactivation();
        test_idle_slot_preferred_over_lru();
        test_sparse_flow_isolated_from_old_elephant();
        test_codel_ecn_ce_marking_and_drop();
        test_cobalt_count_exponential_decay();
        test_blue_penalty_and_idle_decay();
        test_fattest_flow_head_drop();
        test_packet_limit_uses_fattest_head();
        std::cout << "all cake_gateway tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "test failure: " << error.what() << '\n';
        return 1;
    }
}
