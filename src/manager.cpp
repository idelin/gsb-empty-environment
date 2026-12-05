#include "gsb/manager.hpp"

#include <utility>

namespace gsb {

ConnectionManager::ConnectionManager() : ConnectionManager(nullptr) {}

ConnectionManager::ConnectionManager(RandomSource* random_source)
    : random_(random_source != nullptr ? random_source : &default_random_),
      challenges_(*random_) {}

void ConnectionManager::setSecurityLevel(SecurityLevel level) {
    security_level_ = level;
}

void ConnectionManager::setPrebootWindow(bool active) {
    preboot_window_ = active;
}

void ConnectionManager::setResumeWindow(bool active) {
    resume_window_ = active;
}

void ConnectionManager::setIommuRemappingReady(bool ready) {
    iommu_ready_ = ready;
}

Status ConnectionManager::registerDeviceKey(const Uuid& uuid,
                                            const DeviceKey& key) {
    device_keys_[uuid] = key;
    return Status::success();
}

const DeviceKey* ConnectionManager::deviceKey(const Uuid& uuid) const {
    auto it = device_keys_.find(uuid);
    if (it == device_keys_.end()) return nullptr;
    return &it->second;
}

Result<RouteString> ConnectionManager::attachRouter(const uint8_t* drom,
                                                    std::size_t length,
                                                    RouteString route) {
    Error route_error = Error::Ok;
    if (!route::isValid(route, &route_error)) {
        return Result<RouteString>::failure(route_error);
    }

    Result<DromImage> parsed = parseDrom(drom, length);
    if (!parsed.ok()) {
        return Result<RouteString>::failure(parsed.error());
    }

    if (nodes_.find(route) != nodes_.end()) {
        return Result<RouteString>::failure(Error::AlreadyAttached);
    }

    Node node;
    node.route = route;
    node.uuid = parsed.value().uuid;
    node.drom = parsed.take();
    nodes_.emplace(route, std::move(node));
    return Result<RouteString>::success(route);
}

Result<RouteString> ConnectionManager::attachRouter(
    const std::vector<uint8_t>& drom, RouteString route) {
    return attachRouter(drom.data(), drom.size(), route);
}

Status ConnectionManager::approve(RouteString route, const Uuid& uuid) {
    auto it = nodes_.find(route);
    if (it == nodes_.end()) return Status::failure(Error::NotFound);
    if (it->second.uuid != uuid) {
        return Status::failure(Error::InvalidArgument);
    }
    approvals_.insert(ApprovalKey{route, uuid});
    return Status::success();
}

Status ConnectionManager::approveNode(RouteString route) {
    auto it = nodes_.find(route);
    if (it == nodes_.end()) return Status::failure(Error::NotFound);
    return approve(route, it->second.uuid);
}

Status ConnectionManager::revokeApproval(RouteString route, const Uuid& uuid) {
    approvals_.erase(ApprovalKey{route, uuid});
    return Status::success();
}

bool ConnectionManager::isApproved(RouteString route, const Uuid& uuid) const {
    return approvals_.find(ApprovalKey{route, uuid}) != approvals_.end();
}

Result<ChallengeInitiation> ConnectionManager::startSl2Challenge(
    RouteString route) {
    auto it = nodes_.find(route);
    if (it == nodes_.end()) {
        return Result<ChallengeInitiation>::failure(Error::NotFound);
    }

    Result<ChallengeInitiation> initiated =
        challenges_.begin(route, it->second.uuid);
    if (!initiated.ok()) return initiated;

    // A new challenge invalidates any prior verification for this node.
    it->second.sl2_verified = false;
    it->second.sl2_session_id = initiated.value().session_id;
    return initiated;
}

Result<DeviceResponseResult> ConnectionManager::submitSl2DeviceResponse(
    uint64_t session_id,
    const Challenge& device_challenge,
    const Mac& device_mac) {
    const ChallengeSession* session = challenges_.session(session_id);
    if (session == nullptr) {
        return Result<DeviceResponseResult>::failure(
            Error::UnknownChallengeSession);
    }

    auto node_it = nodes_.find(session->route);
    if (node_it == nodes_.end()) {
        return Result<DeviceResponseResult>::failure(Error::NotFound);
    }

    const DeviceKey* key = deviceKey(node_it->second.uuid);
    if (key == nullptr) {
        return Result<DeviceResponseResult>::failure(
            Error::DeviceKeyNotRegistered);
    }

    return challenges_.submitDeviceResponse(session_id, *key,
                                            device_challenge, device_mac);
}

Status ConnectionManager::confirmSl2Mutual(uint64_t session_id) {
    Status confirmation = challenges_.confirmMutual(session_id);
    if (!confirmation.ok()) return confirmation;

    const ChallengeSession* session = challenges_.session(session_id);
    if (session == nullptr) {
        return Status::failure(Error::UnknownChallengeSession);
    }
    auto node_it = nodes_.find(session->route);
    if (node_it == nodes_.end()) {
        return Status::failure(Error::NotFound);
    }
    node_it->second.sl2_verified = true;
    return Status::success();
}

void ConnectionManager::releaseTunnelHopIds(Tunnel& tunnel,
                                            std::vector<int>* released) {
    if (tunnel.upstream_hop_id >= HopIdAllocator::kFirstPcieHopId &&
        tunnel.upstream_hop_id <= HopIdAllocator::kLastPcieHopId) {
        if (released != nullptr) released->push_back(tunnel.upstream_hop_id);
        hop_ids_.release(tunnel.upstream_hop_id);
    }
    if (tunnel.downstream_hop_id >= HopIdAllocator::kFirstPcieHopId &&
        tunnel.downstream_hop_id <= HopIdAllocator::kLastPcieHopId) {
        if (released != nullptr) released->push_back(tunnel.downstream_hop_id);
        hop_ids_.release(tunnel.downstream_hop_id);
    }
    tunnel.active = false;
    tunnel.upstream_hop_id = -1;
    tunnel.downstream_hop_id = -1;
    tunnel.established_sequence = 0;
}

Status ConnectionManager::requestPcieTunnel(RouteString route) {
    if (sleeping_) return Status::failure(Error::Sleeping);

    auto node_it = nodes_.find(route);
    if (node_it == nodes_.end()) {
        return Status::failure(Error::NotFound);
    }
    Node& node = node_it->second;

    auto existing = tunnels_.find(route);
    if (existing != tunnels_.end() && existing->second.active) {
        return Status::success(); // idempotent
    }

    // SL3 is a hard block on every PCIe tunnel request.
    if (security_level_ == SecurityLevel::DisplayPortOnly) {
        return Status::failure(Error::Sl3PcieBlocked);
    }

    // SL1/SL2: explicit approval of the exact (RouteString, UUID) pair.
    if (security_level_ == SecurityLevel::UserAuthorization ||
        security_level_ == SecurityLevel::SecureConnect) {
        ApprovalKey approval_key{route, node.uuid};
        if (approvals_.find(approval_key) == approvals_.end()) {
            return Status::failure(Error::NotApproved);
        }
        if (security_level_ == SecurityLevel::SecureConnect &&
            !node.sl2_verified) {
            return Status::failure(Error::ChallengeNotCompleted);
        }
    }

    // Every strict ancestor router (except the host root) must already hold
    // an active PCIe tunnel; otherwise a child cannot route through it.
    for (RouteString ancestor : route::ancestorChain(route)) {
        if (ancestor == 0) continue; // depth-0 host router is the CM itself
        auto ancestor_node = nodes_.find(ancestor);
        auto ancestor_tunnel = tunnels_.find(ancestor);
        if (ancestor_node == nodes_.end() || ancestor_tunnel == tunnels_.end() ||
            !ancestor_tunnel->second.active) {
            return Status::failure(Error::AncestorNotAuthorized);
        }
    }

    // Firmware safe-window gate: pre-boot or S3/S4 resume with IOMMU DMA
    // remapping not yet declared ready. Both ACL membership and completed
    // SL2 verification are mandatory before any HopID is assigned.
    if (firmwareGateActive()) {
        if (!acl_.contains(route, node.uuid)) {
            return Status::failure(Error::AclDenied);
        }
        if (!node.sl2_verified) {
            return Status::failure(Error::ChallengeNotCompleted);
        }
    }

    // All policy checks passed: allocate the two adapter HopIDs (8..15).
    Result<int> upstream_hop = hop_ids_.allocate();
    if (!upstream_hop.ok()) {
        return Status::failure(upstream_hop.error());
    }
    Result<int> downstream_hop = hop_ids_.allocate();
    if (!downstream_hop.ok()) {
        hop_ids_.release(upstream_hop.value()); // roll back the first id
        return Status::failure(downstream_hop.error());
    }

    Tunnel tunnel;
    tunnel.route = route;
    tunnel.upstream_hop_id = upstream_hop.value();
    tunnel.downstream_hop_id = downstream_hop.value();
    tunnel.active = true;
    tunnel.established_sequence = tunnel_sequence_++;
    tunnels_.emplace(route, tunnel);
    return Status::success();
}

Status ConnectionManager::requestDisplayPortPath(RouteString route) {
    if (nodes_.find(route) == nodes_.end()) {
        return Status::failure(Error::NotFound);
    }
    DisplayPortPath path;
    path.route = route;
    path.active = true;
    dp_paths_[route] = path;
    return Status::success();
}

Status ConnectionManager::teardownPcieTunnel(RouteString route) {
    auto it = tunnels_.find(route);
    if (it == tunnels_.end()) {
        return Status::failure(Error::NotFound);
    }
    releaseTunnelHopIds(it->second, nullptr);
    tunnels_.erase(it);
    return Status::success();
}

UnplugReport ConnectionManager::hotUnplug(RouteString root) {
    UnplugReport report;
    report.root = root;

    // Snapshot the whole subtree first so the revocation is a single atomic
    // state transition with no fallible interleaving.
    std::vector<RouteString> victims = subtreeRoutes(root);

    for (RouteString route : victims) {
        auto tunnel_it = tunnels_.find(route);
        if (tunnel_it != tunnels_.end() && tunnel_it->second.active) {
            releaseTunnelHopIds(tunnel_it->second, &report.released_hop_ids);
            ++report.revoked_tunnels;
            tunnels_.erase(tunnel_it);
        }

        report.invalidated_challenges +=
            challenges_.invalidateForRoute(route);

        dp_paths_.erase(route);
        nodes_.erase(route);
        report.removed_nodes.push_back(route);
    }
    return report;
}

SleepReport ConnectionManager::enterSleep(SleepState state) {
    SleepReport report;
    report.state = state;

    for (auto& entry : tunnels_) {
        Tunnel& tunnel = entry.second;
        if (tunnel.active) {
            releaseTunnelHopIds(tunnel, &report.released_hop_ids);
            ++report.suspended_tunnels;
        }
    }
    tunnels_.clear();

    for (auto& entry : nodes_) {
        entry.second.sl2_verified = false;
        entry.second.sl2_session_id = 0;
    }

    report.invalidated_challenges = challenges_.invalidateAll();
    sleeping_ = true;
    return report;
}

Status ConnectionManager::resumeFromSleep() {
    sleeping_ = false;
    // Resume returns through a firmware safe window until the host declares
    // IOMMU DMA remapping ready again.
    resume_window_ = true;
    iommu_ready_ = false;
    return Status::success();
}

bool ConnectionManager::isAttached(RouteString route) const {
    return nodes_.find(route) != nodes_.end();
}

const Node* ConnectionManager::node(RouteString route) const {
    auto it = nodes_.find(route);
    return it == nodes_.end() ? nullptr : &it->second;
}

bool ConnectionManager::isPcieTunnelActive(RouteString route) const {
    auto it = tunnels_.find(route);
    return it != tunnels_.end() && it->second.active;
}

const Tunnel* ConnectionManager::tunnel(RouteString route) const {
    auto it = tunnels_.find(route);
    if (it == tunnels_.end() || !it->second.active) return nullptr;
    return &it->second;
}

bool ConnectionManager::isDisplayPortPathActive(RouteString route) const {
    auto it = dp_paths_.find(route);
    return it != dp_paths_.end() && it->second.active;
}

std::vector<RouteString> ConnectionManager::attachedRoutes() const {
    std::vector<RouteString> routes;
    routes.reserve(nodes_.size());
    for (const auto& entry : nodes_) routes.push_back(entry.first);
    return routes;
}

std::vector<RouteString> ConnectionManager::subtreeRoutes(RouteString root) const {
    std::vector<RouteString> routes;
    for (const auto& entry : nodes_) {
        RouteString candidate = entry.first;
        if (candidate == root || route::isAncestor(root, candidate)) {
            routes.push_back(candidate);
        }
    }
    return routes;
}

std::size_t ConnectionManager::activeTunnelCount() const {
    std::size_t count = 0;
    for (const auto& entry : tunnels_) {
        if (entry.second.active) ++count;
    }
    return count;
}

std::size_t ConnectionManager::activeDisplayPortCount() const {
    std::size_t count = 0;
    for (const auto& entry : dp_paths_) {
        if (entry.second.active) ++count;
    }
    return count;
}

int ConnectionManager::allocatedHopCount() const {
    return hop_ids_.allocatedCount();
}

} // namespace gsb
