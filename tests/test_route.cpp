#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace gsb;
using namespace gsb_test;

TEST_CASE("route_root_zero_is_valid_host_router") {
    Error reason = Error::Ok;
    GSB_CHECK(route::isValid(0, &reason));
    GSB_CHECK_EQ(reason, Error::Ok);
    GSB_CHECK_EQ(route::depth(0), 0);
    GSB_CHECK(route::ancestorChain(0).empty());
    GSB_CHECK_EQ(route::toPathString(0), std::string("host"));
}

TEST_CASE("route_depth_six_packs_low_six_bytes") {
    RouteString route = route::makeRoute({1, 2, 3, 4, 5, 6});
    GSB_CHECK_EQ(route, 0x0000060504030201ULL);
    Error reason = Error::Ok;
    GSB_CHECK(route::isValid(route, &reason));
    GSB_CHECK_EQ(reason, Error::Ok);
    GSB_CHECK_EQ(route::depth(route), 6);
    for (int level = 0; level < 6; ++level) {
        GSB_CHECK_EQ(static_cast<int>(route::portAt(route, level)), level + 1);
    }
    GSB_CHECK_EQ(route::parentOf(route), 0x0000000504030201ULL);
    GSB_CHECK_EQ(route::toPathString(route), std::string("1.2.3.4.5.6"));
}

TEST_CASE("route_illegal_high_bytes_strictly_rejected") {
    Error reason = Error::Ok;

    GSB_CHECK(!route::isValid(0x0001000000000000ULL, &reason)); // byte 6
    GSB_CHECK_EQ(reason, Error::RouteHighBytesNonZero);

    GSB_CHECK(!route::isValid(0x0100000000000000ULL, &reason)); // byte 7
    GSB_CHECK_EQ(reason, Error::RouteHighBytesNonZero);

    // A seventh hop would land in byte 6.
    RouteString seventh_hop = static_cast<RouteString>(7) << 48;
    GSB_CHECK(!route::isValid(seventh_hop, &reason));
    GSB_CHECK_EQ(reason, Error::RouteHighBytesNonZero);

    // High byte set on top of a legal depth-6 route.
    RouteString depth_six = route::makeRoute({1, 2, 3, 4, 5, 6});
    GSB_CHECK(!route::isValid(depth_six | (RouteString(1) << 56), &reason));
    GSB_CHECK_EQ(reason, Error::RouteHighBytesNonZero);

    // HopID 0 must not be confused with route encoding; route port 0 in a
    // prefix position terminates the path rather than encoding a hop.
    GSB_CHECK(route::isValid(0x0000000000000000ULL));
}

TEST_CASE("route_non_contiguous_port_bytes_rejected") {
    Error reason = Error::Ok;

    // byte0=1, byte1=0 (gap), byte2=1
    GSB_CHECK(!route::isValid(0x0000000000010001ULL, &reason));
    GSB_CHECK_EQ(reason, Error::RouteNonContiguous);

    // byte0=1 and byte4=1 with zero gap bytes
    GSB_CHECK(!route::isValid(0x0000000100000001ULL, &reason));
    GSB_CHECK_EQ(reason, Error::RouteNonContiguous);
}

TEST_CASE("route_parent_and_ancestry_prefix_rules") {
    RouteString depth1 = route::makeRoute({1});
    RouteString depth2 = route::makeRoute({1, 2});
    RouteString depth3 = route::makeRoute({1, 2, 3});

    GSB_CHECK_EQ(depth1, static_cast<RouteString>(0x01));
    GSB_CHECK_EQ(depth2, static_cast<RouteString>(0x0201));
    GSB_CHECK_EQ(depth3, static_cast<RouteString>(0x030201));

    GSB_CHECK_EQ(route::parentOf(depth2), depth1);
    GSB_CHECK_EQ(route::parentOf(depth3), depth2);

    GSB_CHECK(route::isAncestor(0, depth3));
    GSB_CHECK(route::isAncestor(depth1, depth2));
    GSB_CHECK(route::isAncestor(depth1, depth3));
    GSB_CHECK(route::isAncestor(depth2, depth3));

    GSB_CHECK(!route::isAncestor(depth2, depth1));
    GSB_CHECK(!route::isAncestor(route::makeRoute({2}), depth2)); // port 2
    GSB_CHECK(!route::isAncestor(depth1, depth1)); // strict only

    std::vector<RouteString> chain = route::ancestorChain(depth3);
    GSB_CHECK_EQ(chain.size(), 3u);
    GSB_CHECK_EQ(chain[0], depth2);
    GSB_CHECK_EQ(chain[1], depth1);
    GSB_CHECK_EQ(chain[2], static_cast<RouteString>(0));
}
