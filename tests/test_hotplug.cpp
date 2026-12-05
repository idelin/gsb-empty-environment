#include "test_helpers.hpp"

#include <vector>

using namespace gsb;
using namespace gsb_test;

namespace {
RouteString r1() { return route::makeRoute({1}); }
RouteString r12() { return route::makeRoute({1, 2}); }
RouteString r123() { return route::makeRoute({1, 2, 3}); }
} // namespace

TEST_CASE("hot_unplug_intermediate_router_cascades_full_subtree_revocation") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::UserAuthorization);

    AttachedDevice dock = attachDevice(manager, r1(), 1, "ThunderboltDock");
    AttachedDevice child = attachDevice(manager, r12(), 2, "NVMeSSD");
    AttachedDevice deep = attachDevice(manager, r123(), 3, "PCIeGPU");

    GSB_CHECK_OK(manager.approveNode(r1()));
    GSB_CHECK_OK(manager.approveNode(r12()));
    GSB_CHECK_OK(manager.approveNode(r123()));

    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK_OK(manager.requestPcieTunnel(r12()));
    GSB_CHECK_OK(manager.requestPcieTunnel(r123()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 6);
    GSB_CHECK_EQ(manager.hopIds().allocatedIds().size(), 6u);

    // An unfinished SL2 challenge somewhere in the subtree must be voided.
    Result<ChallengeInitiation> pending = manager.startSl2Challenge(r123());
    GSB_CHECK_OK(pending);
    const uint64_t pending_session = pending.value().session_id;

    UnplugReport report = manager.hotUnplug(r1());

    GSB_CHECK_EQ(report.root, r1());
    GSB_CHECK_EQ(report.removed_nodes.size(), 3u);
    GSB_CHECK_EQ(report.revoked_tunnels, 3u);
    GSB_CHECK_EQ(report.released_hop_ids.size(), 6u);
    GSB_CHECK_EQ(report.invalidated_challenges, 1u);

    // All resources are released and the topology subtree is gone.
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
    GSB_CHECK(manager.hopIds().allocatedIds().empty());
    GSB_CHECK(!manager.isAttached(r1()));
    GSB_CHECK(!manager.isAttached(r12()));
    GSB_CHECK(!manager.isAttached(r123()));
    GSB_CHECK(manager.tunnel(r1()) == nullptr);
    GSB_CHECK(manager.tunnel(r12()) == nullptr);
    GSB_CHECK(manager.tunnel(r123()) == nullptr);
    GSB_CHECK_EQ(manager.activeTunnelCount(), 0u);
    GSB_CHECK(manager.attachedRoutes().empty());

    // The orphaned challenge session can no longer be answered.
    Challenge empty_challenge{};
    Mac empty_mac{};
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        pending_session, empty_challenge, empty_mac),
                    Error::UnknownChallengeSession);

    // Released HopIDs are reusable within 8..15 and never touch HopID 0.
    Result<int> reused = manager.hopIds().allocate();
    GSB_CHECK_OK(reused);
    GSB_CHECK(reused.value() >= HopIdAllocator::kFirstPcieHopId);
    GSB_CHECK(reused.value() <= HopIdAllocator::kLastPcieHopId);
}

TEST_CASE("hot_unplug_leaf_revokes_only_that_leaf_tunnel") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::None);

    AttachedDevice dock = attachDevice(manager, r1(), 1);
    AttachedDevice child = attachDevice(manager, r12(), 2);

    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK_OK(manager.requestPcieTunnel(r12()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 4);

    UnplugReport report = manager.hotUnplug(r12());
    GSB_CHECK_EQ(report.removed_nodes.size(), 1u);
    GSB_CHECK_EQ(report.revoked_tunnels, 1u);
    GSB_CHECK_EQ(report.released_hop_ids.size(), 2u);
    GSB_CHECK_EQ(report.invalidated_challenges, 0u);

    GSB_CHECK(manager.isAttached(r1()));
    GSB_CHECK(!manager.isAttached(r12()));
    GSB_CHECK(manager.isPcieTunnelActive(r1()));
    GSB_CHECK(!manager.isPcieTunnelActive(r12()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
}

TEST_CASE("hotplug_replacement_with_different_uuid_cannot_reuse_approval") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    manager.setSecurityLevel(SecurityLevel::UserAuthorization);

    AttachedDevice genuine = attachDevice(manager, r1(), 1, "GenuineDock");
    GSB_CHECK_OK(manager.approve(r1(), genuine.uuid));
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);

    manager.hotUnplug(r1());
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);

    // Attacker hot-plugs malicious hardware at the same port and route, but
    // its DROM carries a different 128-bit UUID.
    AttachedDevice evil = attachDevice(manager, r1(), 99, "EvilDock");
    GSB_CHECK(evil.uuid != genuine.uuid);
    GSB_CHECK(!manager.isApproved(r1(), evil.uuid));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(r1()), Error::NotApproved);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
}

TEST_CASE("hotplug_invalidates_sl2_sessions_and_blocks_captured_replay") {
    ScriptedRng manager_rng(7);
    ScriptedRng device_rng(8);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::SecureConnect);

    AttachedDevice dock = attachDevice(manager, r1(), 1);
    GSB_CHECK_OK(manager.approveNode(r1()));
    HandshakeArtifacts first =
        runSl2Handshake(manager, r1(), dock.key, device_rng);
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));

    const uint64_t old_session = first.session_id;
    UnplugReport report = manager.hotUnplug(r1());
    GSB_CHECK_EQ(report.revoked_tunnels, 1u);
    GSB_CHECK_EQ(report.invalidated_challenges, 1u);

    // The same physical identity returns at the same port.
    AttachedDevice returning = attachDevice(manager, r1(), 1, "GSB-Dock");
    GSB_CHECK(returning.uuid == dock.uuid);
    GSB_CHECK_OK(manager.approveNode(r1()));

    // Old session id is invalidated.
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        old_session, first.device_challenge,
                        first.device_mac),
                    Error::UnknownChallengeSession);

    // Captured proof replayed against a brand-new session fails nonce binding.
    Result<ChallengeInitiation> fresh = manager.startSl2Challenge(r1());
    GSB_CHECK_OK(fresh);
    GSB_CHECK_ERROR(manager.submitSl2DeviceResponse(
                        fresh.value().session_id, first.device_challenge,
                        first.device_mac),
                    Error::ChallengeMismatch);

    // A fresh honest handshake re-establishes authorization.
    HandshakeArtifacts second =
        runSl2Handshake(manager, r1(), dock.key, device_rng);
    GSB_CHECK_NE(second.session_id, old_session);
    GSB_CHECK_OK(manager.requestPcieTunnel(r1()));
    GSB_CHECK(manager.isPcieTunnelActive(r1()));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
}

TEST_CASE("hot_unplug_unknown_route_returns_empty_report") {
    ScriptedRng rng;
    ConnectionManager manager(&rng);
    UnplugReport report = manager.hotUnplug(r123());
    GSB_CHECK(report.removed_nodes.empty());
    GSB_CHECK_EQ(report.revoked_tunnels, 0u);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
}
