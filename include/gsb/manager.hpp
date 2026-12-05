#pragma once

#include "gsb/acl.hpp"
#include "gsb/challenge.hpp"
#include "gsb/drom.hpp"
#include "gsb/hopid.hpp"
#include "gsb/route.hpp"
#include "gsb/types.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace gsb {

// Attached router state. The DROM image is retained for audit.
struct Node {
    RouteString route = 0;
    Uuid uuid{};
    DromImage drom;
    bool sl2_verified = false;
    uint64_t sl2_session_id = 0;
};

// An active PCIe tunnel consumes two HopIDs: one for the device-side PCIe
// upstream adapter and one for the host-side PCIe downstream adapter.
struct Tunnel {
    RouteString route = 0;
    int upstream_hop_id = -1;
    int downstream_hop_id = -1;
    bool active = false;
    uint64_t established_sequence = 0;
};

struct DisplayPortPath {
    RouteString route = 0;
    bool active = false;
};

// Result of an atomic hot-unplug cascade.
struct UnplugReport {
    RouteString root = 0;
    std::vector<RouteString> removed_nodes;
    std::vector<int> released_hop_ids;
    std::size_t revoked_tunnels = 0;
    std::size_t invalidated_challenges = 0;
};

struct SleepReport {
    SleepState state = SleepState::S3;
    std::size_t suspended_tunnels = 0;
    std::vector<int> released_hop_ids;
    std::size_t invalidated_challenges = 0;
};

// The core facade invoked by the host Connection Manager. Owns topology,
// DROM identity, the SL0..SL3 policy state machine, explicit approvals,
// SL2 challenge sessions, the Pre-boot ACL and the HopID pool.
class ConnectionManager {
public:
    ConnectionManager();
    explicit ConnectionManager(RandomSource* random_source);

    // --- Policy configuration ---
    void setSecurityLevel(SecurityLevel level);
    SecurityLevel securityLevel() const { return security_level_; }

    void setPrebootWindow(bool active);
    bool prebootWindow() const { return preboot_window_; }

    void setResumeWindow(bool active);
    bool resumeWindow() const { return resume_window_; }

    // Host declaration of IOMMU DMA remapping readiness.
    void setIommuRemappingReady(bool ready);
    bool iommuRemappingReady() const { return iommu_ready_; }

    // The mandatory pre-boot/resume gate is armed while IOMMU remapping is
    // not declared ready AND a firmware safe window is open.
    bool firmwareGateActive() const {
        return !iommu_ready_ && (preboot_window_ || resume_window_);
    }

    PrebootAcl& prebootAcl() { return acl_; }
    const PrebootAcl& prebootAcl() const { return acl_; }

    HopIdAllocator& hopIds() { return hop_ids_; }
    const HopIdAllocator& hopIds() const { return hop_ids_; }

    // --- SL2 device key provisioning (32-byte key per device UUID) ---
    Status registerDeviceKey(const Uuid& uuid, const DeviceKey& key);
    const DeviceKey* deviceKey(const Uuid& uuid) const;

    // --- Topology / DROM intake ---
    // Validates the Route String and parses/validates the DROM before the
    // router is admitted into the topology.
    Result<RouteString> attachRouter(const uint8_t* drom, std::size_t length,
                                     RouteString route);
    Result<RouteString> attachRouter(const std::vector<uint8_t>& drom,
                                     RouteString route);

    // --- SL1/SL2 explicit user authorization, bound to (RouteString, UUID) ---
    Status approve(RouteString route, const Uuid& uuid);
    Status approveNode(RouteString route);
    Status revokeApproval(RouteString route, const Uuid& uuid);
    bool isApproved(RouteString route, const Uuid& uuid) const;

    // --- SL2 challenge orchestration ---
    Result<ChallengeInitiation> startSl2Challenge(RouteString route);
    Result<DeviceResponseResult> submitSl2DeviceResponse(
        uint64_t session_id,
        const Challenge& device_challenge,
        const Mac& device_mac);
    Status confirmSl2Mutual(uint64_t session_id);

    // --- Tunnel arbitration ---
    // Evaluates the SL state machine, approval/ancestor rules and the
    // pre-boot/IOMMU gate; allocates HopIDs only after every check passes.
    Status requestPcieTunnel(RouteString route);

    // DisplayPort adapter path (the only path allowed under SL3).
    Status requestDisplayPortPath(RouteString route);

    // Graceful single-node tunnel teardown (releases HopIDs).
    Status teardownPcieTunnel(RouteString route);

    // --- Hot-unplug cascade (atomic subtree revocation) ---
    UnplugReport hotUnplug(RouteString route);

    // --- S3/S4 sleep and resume ---
    SleepReport enterSleep(SleepState state);
    Status resumeFromSleep();
    bool sleeping() const { return sleeping_; }

    // --- Queries ---
    bool isAttached(RouteString route) const;
    const Node* node(RouteString route) const;
    bool isPcieTunnelActive(RouteString route) const;
    const Tunnel* tunnel(RouteString route) const;
    bool isDisplayPortPathActive(RouteString route) const;
    std::vector<RouteString> attachedRoutes() const;
    std::vector<RouteString> subtreeRoutes(RouteString root) const;
    std::size_t activeTunnelCount() const;
    std::size_t activeDisplayPortCount() const;
    int allocatedHopCount() const;

private:
    struct ApprovalKey {
        RouteString route = 0;
        Uuid uuid{};

        bool operator<(const ApprovalKey& other) const {
            if (route != other.route) return route < other.route;
            return std::lexicographical_compare(
                uuid.bytes.begin(), uuid.bytes.end(),
                other.uuid.bytes.begin(), other.uuid.bytes.end());
        }
    };

    void releaseTunnelHopIds(Tunnel& tunnel, std::vector<int>* released);

    SecurityLevel security_level_ = SecurityLevel::None;
    bool preboot_window_ = false;
    bool resume_window_ = false;
    bool iommu_ready_ = true;
    bool sleeping_ = false;

    PrebootAcl acl_;
    HopIdAllocator hop_ids_;
    SystemRandomSource default_random_;
    RandomSource* random_ = nullptr;
    Sl2ChallengeBroker challenges_;

    std::map<RouteString, Node> nodes_;
    std::map<RouteString, Tunnel> tunnels_;
    std::map<RouteString, DisplayPortPath> dp_paths_;
    std::set<ApprovalKey> approvals_;
    std::map<Uuid, DeviceKey> device_keys_;
    uint64_t tunnel_sequence_ = 1;
};

} // namespace gsb
