#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <array>

using namespace srv6;

TEST(address_round_trip) {
    const char* cases[] = {
        "::",
        "::1",
        "2001:db8::1",
        "2001:db8:0:1:2:3:4:5",
        "fe80::abcd:ef01:2345:6789",
        "2001:db8:aaaa:bbbb:cccc:dddd:eeee:ffff",
        "::ffff:192.168.0.1",
        "64:ff9b::192.0.2.33",
    };

    for (const char* text : cases) {
        Ipv6Address address;
        REQUIRE(Ipv6Address::parse(text, address));
        const std::string formatted = address.toString();
        Ipv6Address reparsed;
        REQUIRE(Ipv6Address::parse(formatted, reparsed));
        CHECK(address == reparsed);
    }
}

TEST(address_canonical_format) {
    Ipv6Address address = th::v6("2001:0db8:0000:0000:0000:0000:0000:0001");
    CHECK(address.toString() == "2001:db8::1");

    Ipv6Address all_zero;
    CHECK(all_zero.toString() == "::");

    Ipv6Address loopback = th::v6("0:0:0:0:0:0:0:1");
    CHECK(loopback.toString() == "::1");
}

TEST(address_rejects_malformed_text) {
    const char* bad[] = {
        "",
        "2001:db8::1::",
        "gggg::",
        "1:2:3:4:5:6:7:8:9",
        "1:2:3",
        "2001:db8:::1",
        "2001:db8:1:2:3:4:5:6:7",
        "::ffff:192.168.0.256",
        "::ffff:192.168.0",
    };
    for (const char* text : bad) {
        Ipv6Address address;
        CHECK(!Ipv6Address::parse(text, address));
    }
}

TEST(address_prefix_matching) {
    const Ipv6Address address = th::v6("2001:db8:1234:5678:9abc::1");
    CHECK(address.matchesPrefix(th::v6("2001:db8::"), 32));
    CHECK(address.matchesPrefix(th::v6("2001:db8:1234::"), 48));
    CHECK(address.matchesPrefix(th::v6("2001:db8:1234:5678::"), 64));
    CHECK(address.matchesPrefix(th::v6("::"), 0));
    CHECK(!address.matchesPrefix(th::v6("2001:db9::"), 32));
    CHECK(!address.matchesPrefix(th::v6("2001:db8:1234:5678::"), 65));
}

TEST(prefix_table_longest_match) {
    PrefixTable<16, int> table;
    REQUIRE(table.insert(th::v6("2001:db8::").data, 32, 32));
    REQUIRE(table.insert(th::v6("2001:db8:1::").data, 48, 48));
    REQUIRE(table.insert(th::v6("2001:db8:1:2::").data, 64, 64));
    REQUIRE(table.insert(th::v6("::").data, 0, 0));

    CHECK(table.lookup(th::v6("2001:db8:1:2::99").data) != nullptr);
    CHECK(*table.lookup(th::v6("2001:db8:1:2::99").data) == 64);
    CHECK(*table.lookup(th::v6("2001:db8:1:3::1").data) == 48);
    CHECK(*table.lookup(th::v6("2001:db8:2::1").data) == 32);
    CHECK(*table.lookup(th::v6("2001:db9::1").data) == 0);
    CHECK(table.size() == 4u);

    REQUIRE(table.insert(th::v6("2001:db8:1::").data, 48, 4800));
    CHECK(table.size() == 4u);
    CHECK(*table.lookup(th::v6("2001:db8:1:3::1").data) == 4800);
}

TEST(prefix_table_rejects_bad_length) {
    PrefixTable<16, int> table;
    CHECK(!table.insert(th::v6("::").data, 129, 1));
    CHECK(table.size() == 0u);
}

TEST(ipv4_address_parse_and_prefix) {
    Ipv4Address address;
    REQUIRE(Ipv4Address::parse("192.0.2.33", address));
    CHECK(address.toString() == "192.0.2.33");
    CHECK(address.matchesPrefix(th::v4("192.0.2.0"), 24));
    CHECK(address.matchesPrefix(th::v4("0.0.0.0"), 0));
    CHECK(!address.matchesPrefix(th::v4("192.0.3.0"), 24));

    Ipv4Address bad;
    CHECK(!Ipv4Address::parse("192.0.2", bad));
    CHECK(!Ipv4Address::parse("192.0.2.300", bad));
    CHECK(!Ipv4Address::parse("a.b.c.d", bad));
}
