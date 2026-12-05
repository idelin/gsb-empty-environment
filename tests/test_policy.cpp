#include "test_helpers.hpp"

using namespace gsb;
using namespace gsb_test;

namespace {
RouteString r1() { return route::makeRoute({1}); }
RouteString r12() { return route::makeRoute({1, 2}); }
RouteString r123() { return route::makeRoute({1, 2, 3}); }
} // namespace

TEST_CASE("sl0_auto_opens_tunnel_and_allocates_two_hopids") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::None);

    AttachedDevice dock = attachDevice(manager, r1(), 1, "Dock");
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK(manager.isPcieTunnelActive(dock.route));

    const Tunnel* tunnel = manager.tunnel(dock.route);
    GSB_CHECK(tunnel != nullptr);
    GSB_CHECK(tunnel->upstream_hop_id >= HopIdAllocator::kFirstPcieHopId);
    GSB_CHECK(tunnel->upstream_hop_id <= HopIdAllocator::kLastPcieHopId);
    GSB_CHECK(tunnel->downstream_hop_id >= HopIdAllocator::kFirstPcieHopId);
    GSB_CHECK(tunnel->downstream_hop_id <= HopIdAllocator::kLastPcieHopId);
    GSB_CHECK_NE(tunnel->upstream_hop_id, tunnel->downstream_hop_id);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);

    // Repeated requests are idempotent and do not leak HopIDs.
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
    GSB_CHECK_EQ(manager.activeTunnelCount(), 1u);
}

TEST_CASE("sl1_requires_explicit_approval_of_exact_pair") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::UserAuthorization);

    AttachedDevice dock = attachDevice(manager, r1(), 1);
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route), Error::NotApproved);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);

    GSB_CHECK_OK(manager.approve(dock.route, dock.uuid));
    GSB_CHECK(manager.isApproved(dock.route, dock.uuid));
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK(manager.isPcieTunnelActive(dock.route));

    // Approval is bound to the 128-bit UUID: a different UUID is not approved.
    Uuid other = deterministicUuid(99);
    GSB_CHECK(!manager.isApproved(dock.route, other));
    GSB_CHECK_ERROR(manager.approve(dock.route, other),
                   Error::InvalidArgument);
}

TEST_CASE("sl1_child_escape_blocked_when_ancestor_unauthorized") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::UserAuthorization);

    AttachedDevice dock = attachDevice(manager, r1(), 1, "ThunderboltDock");
    AttachedDevice child = attachDevice(manager, r12(), 2, "NVMeSSD");

    // The child itself is explicitly approved, but the intermediate dock has
    // no active PCIe authorization: the child must not escape.
    GSB_CHECK_OK(manager.approve(r12(), child.uuid));
    GSB_CHECK(manager.isApproved(r12(), child.uuid));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r12()),
                    Error::AncestorNotAuthorized);
    GSB_CHECK(!manager.isPcieTunnelActive(r12()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);

    // Authorize and activate the ancestor top-down; the child path is now legal.
    GSB_CHECK_OK(manager.approve(r1(), dock.uuid));
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK(manager.isPcieTunnelActive(r1()));
    GSB_CHECK_OK(manager.requestPcieTunnel(r12()));
    GSB_CHECK(manager.isPcieTunnelActive(r12()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 4);
}

TEST_CASE("sl1_three_level_chain_enforces_top_down_authorization") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::UserAuthorization);

    AttachedDevice dock = attachDevice(manager, r1(), 1);
    AttachedDevice middle = attachDevice(manager, r12(), 2);
    AttachedDevice deep = attachDevice(manager, r123(), 3);

    GSB_CHECK_OK(manager.approveNode(r1()));
    GSB_CHECK_OK(manager.approveNode(r12()));
    GSB_CHECK_OK(manager.approveNode(r123()));

    GSB_CHECK_ERROR(manager.requestPcieTunnel(r123()),
                    Error::AncestorNotAuthorized);
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r123()),
                    Error::AncestorNotAuthorized);
    GSB_CHECK_OK(manager.requestPcieTunnel(r12()));
    GSB_CHECK_OK(manager.requestPcieTunnel(r123()));

    GSB_CHECK_EQ(manager.activeTunnelCount(), 3u);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 6);
    GSB_CHECK(manager.isPcieTunnelActive(r123()));
}

TEST_CASE("attach_rejects_illegal_route_and_malformed_drom") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    std::vector<uint8_t> good_drom = makeDrom(deterministicUuid(4));

    GSB_CHECK_ERROR(manager.attachRouter(good_drom, 0x0100000000000000ULL),
                    Error::RouteHighBytesNonZero);
    GSB_CHECK_ERROR(manager.attachRouter(std::vector<uint8_t>{'x'}, r1()),
                    Error::DromTruncatedHeader);

    GSB_CHECK_OK(manager.attachRouter(good_drom, r1()));
    GSB_CHECK_ERROR(manager.attachRouter(good_drom, r1()),
                    Error::AlreadyAttached);
    GSB_CHECK(manager.isAttached(r1()));
}
