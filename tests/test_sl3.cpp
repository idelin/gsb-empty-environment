#include "test_helpers.hpp"

using namespace gsb;
using namespace gsb_test;

namespace {
RouteString r1() { return route::makeRoute({1}); }
RouteString r12() { return route::makeRoute({1, 2}); }
} // namespace

TEST_CASE("sl3_hard_blocks_pcie_tunnel_but_allows_displayport_path") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::DisplayPortOnly);

    AttachedDevice dock = attachDevice(manager, r1(), 1, "DPDock");

    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route),
                    Error::Sl3PcieBlocked);
    GSB_CHECK(!manager.isPcieTunnelActive(dock.route));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
    GSB_CHECK_EQ(manager.activeTunnelCount(), 0u);

    GSB_CHECK_OK(manager.requestDisplayPortPath(dock.route));
    GSB_CHECK(manager.isDisplayPortPathActive(dock.route));
    GSB_CHECK_EQ(manager.activeDisplayPortCount(), 1u);

    // DisplayPort paths do not consume PCIe adapter HopIDs.
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
    GSB_CHECK(manager.hopIds().allocatedIds().empty());

    GSB_CHECK_ERROR(manager.requestDisplayPortPath(route::makeRoute({9})),
                    Error::NotFound);
}

TEST_CASE("sl3_blocks_pcie_at_every_depth_including_descendants") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::DisplayPortOnly);

    AttachedDevice dock = attachDevice(manager, r1(), 1, "Dock");
    AttachedDevice monitor_chain = attachDevice(manager, r12(), 2, "Display");

    GSB_CHECK_ERROR(manager.requestPcieTunnel(r1()), Error::Sl3PcieBlocked);
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r12()), Error::Sl3PcieBlocked);

    // The DisplayPort adapter path through the same topology remains available.
    GSB_CHECK_OK(manager.requestDisplayPortPath(r12()));
    GSB_CHECK(manager.isDisplayPortPathActive(r12()));
    GSB_CHECK(!manager.isPcieTunnelActive(r12()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
    (void)dock;
    (void)monitor_chain;
}

TEST_CASE("sl3_policy_does_not_override_drom_route_validation") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::DisplayPortOnly);

    std::vector<uint8_t> bad_drom = {0, 1, 2, 3};
    GSB_CHECK_ERROR(manager.attachRouter(bad_drom, r1()),
                    Error::DromTruncatedHeader);
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r1()), Error::NotFound);
    GSB_CHECK_ERROR(manager.requestDisplayPortPath(r1()), Error::NotFound);
}
