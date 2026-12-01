#include <cstdint>
#include <cstdio>
#include <vector>

#include "psbpf/psbpf.hpp"

using namespace psbpf;

namespace {

std::vector<uint8_t> make_event(uint32_t id, std::size_t body) {
  std::vector<uint8_t> event(4 + body);
  event[0] = static_cast<uint8_t>(id & 0xFFU);
  for (std::size_t i = 4; i < event.size(); ++i) {
    event[i] = static_cast<uint8_t>(i & 0xFFU);
  }
  return event;
}

}  // namespace

int main() {
  std::printf("psbpf %s demo\n", psbpf_version());

  PolicyTable table(4, 128);
  const unsigned reader = table.register_reader();

  table.update_batch([](PolicyBank& bank) {
    bank.add_cidr(*Cidr::parse("10.0.0.0/8"), PolicyDecision::deny(100));
    bank.add_cidr(*Cidr::parse("10.1.0.0/16"), PolicyDecision::allow(101));
    bank.add_cidr(*Cidr::parse("2001:db8::/32"), PolicyDecision::allow(200));
    bank.add_exact(0, FlowKey::tcp_v4("10.1.2.3", 40000, "10.1.2.4", 443),
                   PolicyDecision::rate_limit(300));
  });

  {
    PolicyTable::ReadGuard guard = table.read(reader);
    const IpAddr probe = *parse_ipv4("10.1.2.9");
    if (const PolicyDecision* decision = guard.bank().match_cidr(probe)) {
      std::printf("LPM 10.1.2.9 -> rule %llu action=%s\n",
                  static_cast<unsigned long long>(decision->rule_id),
                  policy_action_name(decision->action));
    }
    const FlowKey flow = FlowKey::tcp_v4("10.1.2.3", 40000, "10.1.2.4", 443);
    const auto decision = guard.bank().decide(0, flow, probe);
    if (decision.has_value()) {
      std::printf("exact flow -> rule %llu action=%s\n",
                  static_cast<unsigned long long>(decision->rule_id),
                  policy_action_name(decision->action));
    }
    std::printf("active epoch=%llu switches=%llu reclaims=%llu\n",
                static_cast<unsigned long long>(guard.epoch_id()),
                static_cast<unsigned long long>(table.switch_count()),
                static_cast<unsigned long long>(table.reclaimed_count()));
  }

  RingBuf ring(8192);
  for (uint32_t i = 1; i <= 12; ++i) {
    ring.publish_bytes(make_event(i, 32 + i));
  }

  std::size_t total = 0;
  while (true) {
    std::vector<Event> batch = ring.drain_batch_copy(BatchLimits{4, 0});
    if (batch.empty()) break;
    std::printf("batch of %zu events (first lap=%u)\n", batch.size(),
                batch.front().lap);
    total += batch.size();
  }
  const RingStats stats = ring.stats();
  std::printf("ring delivered=%llu bytes=%llu peak_used=%llu padding=%llu\n",
              static_cast<unsigned long long>(stats.consumer_delivered_records),
              static_cast<unsigned long long>(stats.consumer_delivered_bytes),
              static_cast<unsigned long long>(stats.peak_used_bytes),
              static_cast<unsigned long long>(stats.padding_skips));
  std::printf("demo OK (events=%zu)\n", total);
  return total == 12 ? 0 : 1;
}
