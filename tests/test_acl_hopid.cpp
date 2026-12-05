#include "test_helpers.hpp"

#include <vector>

using namespace gsb;
using namespace gsb_test;

TEST_CASE("hopid_pool_reserves_zero_and_enforces_8_to_15") {
    HopIdAllocator pool;

    GSB_CHECK_ERROR(pool.allocateSpecific(HopIdAllocator::kControlHopId),
                   Error::HopIdReserved);
    GSB_CHECK_ERROR(pool.allocateSpecific(7), Error::HopIdOutOfRange);
    GSB_CHECK_ERROR(pool.allocateSpecific(16), Error::HopIdOutOfRange);
    GSB_CHECK_ERROR(pool.release(HopIdAllocator::kControlHopId),
                   Error::HopIdReserved);

    GSB_CHECK_OK(pool.allocateSpecific(8));
    GSB_CHECK(pool.isAllocated(8));
    GSB_CHECK_ERROR(pool.allocateSpecific(8), Error::HopIdAlreadyAllocated);
    GSB_CHECK_OK(pool.release(8));
    GSB_CHECK_ERROR(pool.release(8), Error::HopIdNotAllocated);

    std::vector<int> allocated;
    for (int i = 0; i < HopIdAllocator::kPoolSize; ++i) {
        Result<int> id = pool.allocate();
        GSB_CHECK_OK(id);
        allocated.push_back(id.value());
    }
    const std::vector<int> expected = {8, 9, 10, 11, 12, 13, 14, 15};
    GSB_CHECK(allocated == expected);
    GSB_CHECK_EQ(pool.allocatedCount(), 8);
    GSB_CHECK_ERROR(pool.allocate(), Error::HopPoolExhausted);

    pool.reset();
    GSB_CHECK_EQ(pool.allocatedCount(), 0);
    GSB_CHECK_OK(pool.allocateSpecific(15));
    GSB_CHECK(pool.isAllocated(15));
}

TEST_CASE("preboot_acl_capacity_is_exactly_16") {
    PrebootAcl acl;
    for (uint8_t port = 1; port <= 16; ++port) {
        RouteString route = route::makeRoute({port});
        Uuid uuid = deterministicUuid(port);
        GSB_CHECK_OK(acl.add(route, uuid));
    }
    GSB_CHECK_EQ(acl.size(), PrebootAcl::kCapacity);
    GSB_CHECK_EQ(PrebootAcl::kCapacity, 16u);

    GSB_CHECK(acl.contains(route::makeRoute({1}), deterministicUuid(1)));
    GSB_CHECK(!acl.contains(route::makeRoute({1}), deterministicUuid(2)));
    GSB_CHECK(!acl.contains(route::makeRoute({2}), deterministicUuid(1)));

    GSB_CHECK_ERROR(acl.add(route::makeRoute({17}), deterministicUuid(17)),
                    Error::AclFull);

    // Duplicate insertion is idempotent and does not consume capacity.
    GSB_CHECK_OK(acl.add(route::makeRoute({1}), deterministicUuid(1)));
    GSB_CHECK_EQ(acl.size(), 16u);

    // Malformed route strings are rejected by the ACL too.
    GSB_CHECK_ERROR(acl.add(0x0100000000000000ULL, deterministicUuid(1)),
                    Error::RouteHighBytesNonZero);
}

TEST_CASE("preboot_iommu_gate_requires_both_acl_and_completed_sl2") {
    ScriptedRng manager_rng(1);
    ScriptedRng device_rng(2);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::None);
    manager.setPrebootWindow(true);
    manager.setIommuRemappingReady(false);
    GSB_CHECK(manager.firmwareGateActive());

    AttachedDevice dock = attachDevice(manager, route::makeRoute({1}), 1);

    // Not in ACL and no SL2: denied before any HopID allocation.
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route), Error::AclDenied);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
    GSB_CHECK(!manager.isPcieTunnelActive(dock.route));

    // ACL entry alone is insufficient while SL2 is unfinished.
    GSB_CHECK_OK(manager.prebootAcl().add(dock.route, dock.uuid));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route),
                    Error::ChallengeNotCompleted);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);

    // Complete the SL2 mutual challenge; the gate then admits the tunnel.
    runSl2Handshake(manager, dock.route, dock.key, device_rng);
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK(manager.isPcieTunnelActive(dock.route));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
    for (int id : manager.hopIds().allocatedIds()) {
        GSB_CHECK(id >= 8 && id <= 15);
        GSB_CHECK_NE(id, HopIdAllocator::kControlHopId);
    }
}

TEST_CASE("preboot_gate_also_applies_under_sl2_without_acl") {
    ScriptedRng manager_rng(3);
    ScriptedRng device_rng(4);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::SecureConnect);
    manager.setPrebootWindow(true);
    manager.setIommuRemappingReady(false);

    AttachedDevice dock = attachDevice(manager, route::makeRoute({1}), 1);
    GSB_CHECK_OK(manager.approveNode(dock.route));
    runSl2Handshake(manager, dock.route, dock.key, device_rng);

    // SL2 + approval satisfied, but the Pre-boot ACL does not list it.
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route), Error::AclDenied);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);

    GSB_CHECK_OK(manager.prebootAcl().add(dock.route, dock.uuid));
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);
}

TEST_CASE("gate_disarms_when_iommu_ready_or_window_closed") {
    ScriptedRng rng;

    ConnectionManager ready_manager(&rng);
    ready_manager.setSecurityLevel(SecurityLevel::None);
    ready_manager.setPrebootWindow(true);
    ready_manager.setIommuRemappingReady(true); // host declares remapping
    GSB_CHECK(!ready_manager.firmwareGateActive());
    AttachedDevice first = attachDevice(ready_manager, route::makeRoute({1}), 1);
    GSB_CHECK_OK(ready_manager.requestPcieTunnel(first.route));
    GSB_CHECK_EQ(ready_manager.allocatedHopCount(), 2);

    ConnectionManager normal_manager(&rng);
    normal_manager.setSecurityLevel(SecurityLevel::None);
    normal_manager.setPrebootWindow(false); // normal runtime window
    normal_manager.setIommuRemappingReady(false);
    GSB_CHECK(!normal_manager.firmwareGateActive());
    AttachedDevice second = attachDevice(normal_manager, route::makeRoute({2}), 2);
    GSB_CHECK_OK(normal_manager.requestPcieTunnel(second.route));
    GSB_CHECK_EQ(normal_manager.allocatedHopCount(), 2);
}

TEST_CASE("s3_and_s4_resume_rearm_acl_sl2_gate_and_release_hops") {
    ScriptedRng manager_rng(5);
    ScriptedRng device_rng(6);
    ConnectionManager manager(&manager_rng);
    manager.setSecurityLevel(SecurityLevel::None);
    manager.setIommuRemappingReady(true); // normal runtime before sleep

    AttachedDevice dock = attachDevice(manager, route::makeRoute({1}), 1, "Dock");
    AttachedDevice child =
        attachDevice(manager, route::makeRoute({1, 2}), 2, "SSD");
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK_OK(manager.requestPcieTunnel(child.route));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 4);

    SleepReport s3 = manager.enterSleep(SleepState::S3);
    GSB_CHECK_EQ(s3.state, SleepState::S3);
    GSB_CHECK_EQ(s3.suspended_tunnels, 2u);
    GSB_CHECK_EQ(s3.released_hop_ids.size(), 4u);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);
    GSB_CHECK(manager.sleeping());
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route), Error::Sleeping);

    GSB_CHECK_OK(manager.resumeFromSleep());
    GSB_CHECK(!manager.sleeping());
    GSB_CHECK(manager.firmwareGateActive()); // resume safe window armed

    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route), Error::AclDenied);
    GSB_CHECK_OK(manager.prebootAcl().add(dock.route, dock.uuid));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route),
                    Error::ChallengeNotCompleted);
    runSl2Handshake(manager, dock.route, dock.key, device_rng);
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK_EQ(manager.allocatedHopCount(), 2);

    // Second cycle through S4: ACL persists, but tunnels and SL2 state reset.
    SleepReport s4 = manager.enterSleep(SleepState::S4);
    GSB_CHECK_EQ(s4.state, SleepState::S4);
    GSB_CHECK_EQ(s4.suspended_tunnels, 1u);
    GSB_CHECK_EQ(s4.released_hop_ids.size(), 2u);
    GSB_CHECK_EQ(manager.allocatedHopCount(), 0);

    GSB_CHECK_OK(manager.resumeFromSleep());
    GSB_CHECK(manager.prebootAcl().contains(dock.route, dock.uuid));
    GSB_CHECK_ERROR(manager.requestPcieTunnel(dock.route),
                    Error::ChallengeNotCompleted);
    runSl2Handshake(manager, dock.route, dock.key, device_rng);
    GSB_CHECK_OK(manager.requestPcieTunnel(dock.route));
    GSB_CHECK(manager.isPcieTunnelActive(dock.route));
}
