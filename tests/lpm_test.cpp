#include <array>
#include <cstdint>
#include <vector>

#include <psbpf/psbpf.hpp>

#include "packet.hpp"
#include "test_util.hpp"

using namespace psbpf;
using namespace psbpf_test;

namespace {

void test_ipv4_parsing() {
  const std::optional<IpAddr> addr = parse_ipv4("10.20.30.40");
  PSBPF_CHECK(addr.has_value());
  PSBPF_CHECK(addr->family == IpFamily::V4);
  PSBPF_CHECK_EQ(addr->ipv4_host_u32(), 0x0A141E28U);
  PSBPF_CHECK_EQ(addr->bytes[0], static_cast<uint8_t>(10));
  PSBPF_CHECK_EQ(addr->bytes[3], static_cast<uint8_t>(40));

  PSBPF_CHECK(!parse_ipv4("256.1.1.1").has_value());
  PSBPF_CHECK(!parse_ipv4("1.2.3").has_value());
  PSBPF_CHECK(!parse_ipv4("1.2.3.4.5").has_value());
  PSBPF_CHECK(!parse_ipv4("a.b.c.d").has_value());
  PSBPF_CHECK(!parse_ipv4("1..3.4").has_value());
  PSBPF_CHECK(!parse_ipv4("").has_value());

  const std::optional<Cidr> cidr = Cidr::parse("10.0.0.0/8");
  PSBPF_CHECK(cidr.has_value());
  PSBPF_CHECK_EQ(static_cast<unsigned>(cidr->prefix_len), 8U);
  PSBPF_CHECK(cidr->contains(*parse_ipv4("10.255.255.255")));
  PSBPF_CHECK(!cidr->contains(*parse_ipv4("11.0.0.1")));

  PSBPF_CHECK(!Cidr::parse("10.0.0.0/33").has_value());
  PSBPF_CHECK(!Cidr::parse("10.0.0.0").has_value());
  PSBPF_CHECK(!Cidr::parse("10.0.0.0/").has_value());
  PSBPF_CHECK(!Cidr::parse("10.0.0.0/xx").has_value());
  PSBPF_CHECK(!Cidr::parse("").has_value());
}

void test_ipv6_parsing() {
  const std::optional<IpAddr> compressed = parse_ipv6("2001:db8::1");
  PSBPF_CHECK(compressed.has_value());
  PSBPF_CHECK(compressed->family == IpFamily::V6);
  PSBPF_CHECK_EQ(compressed->bytes[0], static_cast<uint8_t>(0x20));
  PSBPF_CHECK_EQ(compressed->bytes[1], static_cast<uint8_t>(0x01));
  PSBPF_CHECK_EQ(compressed->bytes[2], static_cast<uint8_t>(0x0D));
  PSBPF_CHECK_EQ(compressed->bytes[3], static_cast<uint8_t>(0xB8));
  PSBPF_CHECK_EQ(compressed->bytes[14], static_cast<uint8_t>(0));
  PSBPF_CHECK_EQ(compressed->bytes[15], static_cast<uint8_t>(1));

  const std::optional<IpAddr> full =
      parse_ipv6("2001:0db8:0000:0000:0000:0000:0000:0001");
  PSBPF_CHECK(full.has_value());
  PSBPF_CHECK(full->bytes == compressed->bytes);

  PSBPF_CHECK(parse_ipv6("::").has_value());
  PSBPF_CHECK(parse_ipv6("::1").has_value());
  PSBPF_CHECK(parse_ipv6("fe80::1ff:fe23:4567:890a").has_value());
  PSBPF_CHECK(!parse_ipv6("2001:db8:1:2:3:4:5:6:7").has_value());
  PSBPF_CHECK(!parse_ipv6("gggg::1").has_value());
  PSBPF_CHECK(!parse_ipv6("2001::db8::1").has_value());

  const std::optional<IpAddr> mapped = parse_ipv6("::ffff:10.0.0.1");
  PSBPF_CHECK(mapped.has_value());
  PSBPF_CHECK_EQ(mapped->bytes[12], static_cast<uint8_t>(10));
  PSBPF_CHECK_EQ(mapped->bytes[13], static_cast<uint8_t>(0));
  PSBPF_CHECK_EQ(mapped->bytes[14], static_cast<uint8_t>(0));
  PSBPF_CHECK_EQ(mapped->bytes[15], static_cast<uint8_t>(1));

  const std::optional<Cidr> cidr = Cidr::parse("2001:db8::/32");
  PSBPF_CHECK(cidr.has_value());
  PSBPF_CHECK_EQ(static_cast<unsigned>(cidr->prefix_len), 32U);
  PSBPF_CHECK(cidr->contains(*parse_ipv6("2001:db8:1:2::1")));
  PSBPF_CHECK(!cidr->contains(*parse_ipv6("2001:db9::1")));
  PSBPF_CHECK(!Cidr::parse("2001:db8::/129").has_value());
}

void test_lpm_v4_longest_prefix() {
  LpmTrie<PolicyDecision> trie(IpFamily::V4);
  auto add = [&](const char* text, uint64_t rule_id) {
    const std::optional<Cidr> cidr = Cidr::parse(text);
    PSBPF_CHECK(cidr.has_value());
    PSBPF_CHECK(trie.insert(*cidr, PolicyDecision::deny(rule_id)));
  };
  add("0.0.0.0/0", 0);
  add("10.0.0.0/8", 100);
  add("10.1.0.0/16", 101);
  add("10.1.2.0/24", 102);
  add("192.168.0.0/16", 200);
  add("192.168.1.1/32", 201);
  PSBPF_CHECK_EQ(trie.size(), 6U);
  PSBPF_CHECK_EQ(trie.rules().size(), 6U);

  auto lookup_id = [&](const char* ip) -> uint64_t {
    const std::optional<IpAddr> address = parse_ipv4(ip);
    PSBPF_CHECK(address.has_value());
    const PolicyDecision* decision = trie.longest_match(*address);
    PSBPF_CHECK(decision != nullptr);
    return decision != nullptr ? decision->rule_id : 0xFFFFFFFFFFFFFFFFULL;
  };

  PSBPF_CHECK_EQ(lookup_id("10.1.2.3"), 102ULL);
  PSBPF_CHECK_EQ(lookup_id("10.1.2.255"), 102ULL);
  PSBPF_CHECK_EQ(lookup_id("10.1.9.9"), 101ULL);
  PSBPF_CHECK_EQ(lookup_id("10.9.9.9"), 100ULL);
  PSBPF_CHECK_EQ(lookup_id("192.168.1.1"), 201ULL);
  PSBPF_CHECK_EQ(lookup_id("192.168.1.2"), 200ULL);
  PSBPF_CHECK_EQ(lookup_id("192.168.2.2"), 200ULL);
  PSBPF_CHECK_EQ(lookup_id("172.16.0.1"), 0ULL);
  PSBPF_CHECK_EQ(lookup_id("8.8.8.8"), 0ULL);

  // Upsert replaces the terminal value without growing the trie.
  PSBPF_CHECK(trie.insert(*Cidr::parse("10.1.2.0/24"), PolicyDecision::allow(999)));
  PSBPF_CHECK_EQ(trie.size(), 6U);
  PSBPF_CHECK_EQ(lookup_id("10.1.2.9"), 999ULL);

  // Erasing the most specific prefix falls back to the shorter match.
  PSBPF_CHECK(trie.erase(*Cidr::parse("10.1.2.0/24")));
  PSBPF_CHECK_EQ(trie.size(), 5U);
  PSBPF_CHECK_EQ(lookup_id("10.1.2.9"), 101ULL);
  PSBPF_CHECK(!trie.erase(*Cidr::parse("10.1.2.0/24")));

  // Family isolation: IPv6 keys/lookups never touch the IPv4 trie.
  const std::optional<IpAddr> v6 = parse_ipv6("2001:db8::1");
  PSBPF_CHECK(trie.longest_match(*v6) == nullptr);
  PSBPF_CHECK(!trie.insert(*Cidr::parse("2001:db8::/32"), PolicyDecision::allow(1)));
}

void test_lpm_v6_longest_prefix() {
  LpmTrie<PolicyDecision> trie(IpFamily::V6);
  auto add = [&](const char* text, uint64_t rule_id) {
    const std::optional<Cidr> cidr = Cidr::parse(text);
    PSBPF_CHECK(cidr.has_value());
    PSBPF_CHECK(trie.insert(*cidr, PolicyDecision::allow(rule_id)));
  };
  add("::/0", 0);
  add("2001:db8::/32", 1);
  add("2001:db8:1::/48", 2);
  add("2001:db8:1:2::/64", 3);

  auto lookup_id = [&](const char* ip) -> uint64_t {
    const std::optional<IpAddr> address = parse_ipv6(ip);
    PSBPF_CHECK(address.has_value());
    const PolicyDecision* decision = trie.longest_match(*address);
    PSBPF_CHECK(decision != nullptr);
    return decision != nullptr ? decision->rule_id : 0xFFFFFFFFFFFFFFFFULL;
  };

  PSBPF_CHECK_EQ(lookup_id("2001:db8:1:2::1"), 3ULL);
  PSBPF_CHECK_EQ(lookup_id("2001:db8:1:2:dead:beef:dead:beef"), 3ULL);
  PSBPF_CHECK_EQ(lookup_id("2001:db8:1:3::1"), 2ULL);
  PSBPF_CHECK_EQ(lookup_id("2001:db8:2::1"), 1ULL);
  PSBPF_CHECK_EQ(lookup_id("2001:db9::1"), 0ULL);
  PSBPF_CHECK_EQ(lookup_id("fe80::1"), 0ULL);
}

void test_lpm_differential_against_brute_force() {
  Xorshift64 rng(0xC0FFEE1234ULL);

  for (int round = 0; round < 24; ++round) {
    LpmTrie<PolicyDecision> v4(IpFamily::V4);
    struct Prefix {
      Cidr cidr;
      uint64_t rule_id;
    };
    std::vector<Prefix> prefixes;
    const unsigned prefix_count = 1U + static_cast<unsigned>(rng.below(160));
    for (unsigned i = 0; i < prefix_count; ++i) {
      Cidr cidr;
      cidr.network.family = IpFamily::V4;
      for (uint8_t& octet : cidr.network.bytes) {
        octet = static_cast<uint8_t>(rng.below(256));
      }
      cidr.prefix_len = static_cast<uint8_t>(rng.below(33));
      const uint64_t rule_id = 1000ULL + i;
      PSBPF_CHECK(v4.insert(cidr, PolicyDecision::allow(rule_id)));
      prefixes.push_back({cidr, rule_id});
    }

    for (unsigned query = 0; query < 1500; ++query) {
      IpAddr address;
      address.family = IpFamily::V4;
      for (uint8_t& octet : address.bytes) {
        octet = static_cast<uint8_t>(rng.below(256));
      }
      const PolicyDecision* trie_decision = v4.longest_match(address);
      int64_t expected_id = -1;
      uint8_t expected_len = 0;
      for (const Prefix& prefix : prefixes) {
        if (prefix.cidr.contains(address) &&
            prefix.cidr.prefix_len >= expected_len) {
          expected_len = prefix.cidr.prefix_len;
          expected_id = static_cast<int64_t>(prefix.rule_id);
        }
      }
      if (expected_id < 0) {
        PSBPF_CHECK(trie_decision == nullptr);
      } else {
        PSBPF_CHECK(trie_decision != nullptr);
        if (trie_decision != nullptr) {
          PSBPF_CHECK_EQ(trie_decision->rule_id,
                         static_cast<uint64_t>(expected_id));
        }
      }
    }
  }

  for (int round = 0; round < 8; ++round) {
    LpmTrie<PolicyDecision> v6(IpFamily::V6);
    struct Prefix {
      Cidr cidr;
      uint64_t rule_id;
    };
    std::vector<Prefix> prefixes;
    const unsigned prefix_count = 1U + static_cast<unsigned>(rng.below(120));
    for (unsigned i = 0; i < prefix_count; ++i) {
      Cidr cidr;
      cidr.network.family = IpFamily::V6;
      for (uint8_t& byte : cidr.network.bytes) {
        byte = static_cast<uint8_t>(rng.below(256));
      }
      cidr.prefix_len = static_cast<uint8_t>(rng.below(129));
      const uint64_t rule_id = 5000ULL + i;
      PSBPF_CHECK(v6.insert(cidr, PolicyDecision::deny(rule_id)));
      prefixes.push_back({cidr, rule_id});
    }
    for (unsigned query = 0; query < 800; ++query) {
      IpAddr address;
      address.family = IpFamily::V6;
      for (uint8_t& byte : address.bytes) {
        byte = static_cast<uint8_t>(rng.below(256));
      }
      const PolicyDecision* trie_decision = v6.longest_match(address);
      int64_t expected_id = -1;
      uint8_t expected_len = 0;
      for (const Prefix& prefix : prefixes) {
        if (prefix.cidr.contains(address) &&
            prefix.cidr.prefix_len >= expected_len) {
          expected_len = prefix.cidr.prefix_len;
          expected_id = static_cast<int64_t>(prefix.rule_id);
        }
      }
      if (expected_id < 0) {
        PSBPF_CHECK(trie_decision == nullptr);
      } else {
        PSBPF_CHECK(trie_decision != nullptr);
        if (trie_decision != nullptr) {
          PSBPF_CHECK_EQ(trie_decision->rule_id,
                         static_cast<uint64_t>(expected_id));
        }
      }
    }
  }
}

}  // namespace

PSBPF_TEST_MAIN("lpm-trie",
                {"ipv4-parsing", test_ipv4_parsing},
                {"ipv6-parsing", test_ipv6_parsing},
                {"lpm-v4-longest-prefix", test_lpm_v4_longest_prefix},
                {"lpm-v6-longest-prefix", test_lpm_v6_longest_prefix},
                {"lpm-differential-brute-force", test_lpm_differential_against_brute_force})
