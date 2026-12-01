#include <cstdint>
#include <vector>

#include <psbpf/psbpf.hpp>

#include "packet.hpp"
#include "test_util.hpp"

using namespace psbpf;
using namespace psbpf_test;

namespace {

void test_umbrella_end_to_end() {
  PSBPF_CHECK(std::string(psbpf_version()) == "1.0.0");

  PolicyTable table(4, 64);
  const unsigned reader = table.register_reader();
  table.update_batch([](PolicyBank& bank) {
    bank.add_cidr(*Cidr::parse("10.0.0.0/8"), PolicyDecision::deny(1));
    bank.add_cidr(*Cidr::parse("2001:db8::/32"), PolicyDecision::allow(2));
    bank.add_exact(0U, FlowKey::tcp_v4("10.0.0.1", 1234, "10.0.0.2", 80),
                   PolicyDecision::rate_limit(3));
  });

  {
    PolicyTable::ReadGuard guard = table.read(reader);
    PSBPF_CHECK_EQ(guard.epoch_id(), 1ULL);
    const IpAddr v4 = *parse_ipv4("10.1.1.1");
    PSBPF_CHECK(guard.bank().match_cidr(v4)->rule_id == 1U);
    const IpAddr v6 = *parse_ipv6("2001:db8:abcd::1");
    PSBPF_CHECK(guard.bank().match_cidr(v6)->rule_id == 2U);
    const FlowKey flow = FlowKey::tcp_v4("10.0.0.1", 1234, "10.0.0.2", 80);
    const auto decision = guard.bank().decide(0U, flow, v4);
    PSBPF_CHECK(decision.has_value());
    PSBPF_CHECK(decision->action == PolicyAction::RateLimit);
    PSBPF_CHECK_EQ(decision->rule_id, 3ULL);
  }

  RingBuf ring(4096);
  for (uint32_t i = 1; i <= 4; ++i) {
    const std::vector<uint8_t> packet = make_packet(9, i, 24);
    PSBPF_CHECK(ring.publish_bytes(packet));
  }
  const std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{2, 0});
  PSBPF_CHECK_EQ(batch.size(), 2U);
  const std::vector<Event> rest = ring.drain_batch_copy(BatchLimits{});
  PSBPF_CHECK_EQ(rest.size(), 2U);
  PSBPF_CHECK_EQ(ring.stats().consumer_delivered_records, 4U);
}

}  // namespace

PSBPF_TEST_MAIN("smoke", {"umbrella-end-to-end", test_umbrella_end_to_end})
