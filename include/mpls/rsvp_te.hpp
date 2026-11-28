#ifndef MPLS_RSVP_TE_HPP
#define MPLS_RSVP_TE_HPP

/*
 * Self-contained MPLS RSVP-TE control-plane model.
 *
 * The library intentionally models protocol semantics rather than wire
 * encoding.  It covers the three coupled mechanisms that are difficult to
 * get right in an MPLS-TE controller:
 *
 *   - RSVP-TE bandwidth accounting with eight setup/holding priorities;
 *   - Shared Explicit (SE) make-before-break (MBB) reservations;
 *   - RFC 4090 facility bypass protection and two-label FRR forwarding.
 *
 * Bandwidth values are opaque unsigned integers.  Callers normally use kbps
 * or bytes per second consistently across a topology.
 */

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace mpls {
namespace rsvp {

using Bandwidth = std::uint64_t;
using LspId = std::uint32_t;

inline constexpr std::size_t kPriorityLevels = 8U;

struct NodeId {
    std::uint32_t value{0U};

    constexpr NodeId() = default;
    constexpr explicit NodeId(std::uint32_t node) : value(node) {}

    [[nodiscard]] constexpr bool valid() const noexcept { return value != 0U; }
};

struct LinkId {
    std::uint32_t value{0U};

    constexpr LinkId() = default;
    constexpr explicit LinkId(std::uint32_t link) : value(link) {}

    [[nodiscard]] constexpr bool valid() const noexcept { return value != 0U; }
};

inline constexpr bool operator==(NodeId lhs, NodeId rhs) noexcept {
    return lhs.value == rhs.value;
}
inline constexpr bool operator!=(NodeId lhs, NodeId rhs) noexcept {
    return !(lhs == rhs);
}
inline constexpr bool operator<(NodeId lhs, NodeId rhs) noexcept {
    return lhs.value < rhs.value;
}

inline constexpr bool operator==(LinkId lhs, LinkId rhs) noexcept {
    return lhs.value == rhs.value;
}
inline constexpr bool operator!=(LinkId lhs, LinkId rhs) noexcept {
    return !(lhs == rhs);
}
inline constexpr bool operator<(LinkId lhs, LinkId rhs) noexcept {
    return lhs.value < rhs.value;
}

struct Label {
    std::uint32_t value{0U};

    constexpr Label() = default;
    constexpr explicit Label(std::uint32_t label) : value(label) {}

    [[nodiscard]] static constexpr Label implicitNull() noexcept {
        return Label{3U};
    }
    [[nodiscard]] constexpr bool valid() const noexcept { return value >= 16U; }
};

inline constexpr bool operator==(Label lhs, Label rhs) noexcept {
    return lhs.value == rhs.value;
}
inline constexpr bool operator!=(Label lhs, Label rhs) noexcept {
    return !(lhs == rhs);
}
inline constexpr bool operator<(Label lhs, Label rhs) noexcept {
    return lhs.value < rhs.value;
}

enum class PathStyle : std::uint8_t {
    FixedFilter = 1U,      // FF: each LSP owns its bandwidth independently.
    SharedExplicit = 2U    // SE: LSPs of one tunnel share one reservation.
};

enum class ProtectionType : std::uint8_t {
    Link,
    Node
};

struct Session {
    std::uint32_t tunnelId{0U};
    std::uint32_t extendedTunnelId{0U};
    NodeId ingress{};
    NodeId egress{};
};

inline constexpr bool operator==(const Session& lhs, const Session& rhs) noexcept {
    return lhs.tunnelId == rhs.tunnelId &&
           lhs.extendedTunnelId == rhs.extendedTunnelId &&
           lhs.ingress == rhs.ingress &&
           lhs.egress == rhs.egress;
}

inline constexpr bool operator!=(const Session& lhs, const Session& rhs) noexcept {
    return !(lhs == rhs);
}

inline constexpr bool operator<(const Session& lhs, const Session& rhs) noexcept {
    return std::tie(lhs.tunnelId, lhs.extendedTunnelId, lhs.ingress.value,
                    lhs.egress.value) <
           std::tie(rhs.tunnelId, rhs.extendedTunnelId, rhs.ingress.value,
                    rhs.egress.value);
}

using SessionKey = Session;

struct LspKey {
    Session session{};
    LspId lspId{0U};
};

inline constexpr bool operator==(const LspKey& lhs, const LspKey& rhs) noexcept {
    return lhs.session == rhs.session && lhs.lspId == rhs.lspId;
}

inline constexpr bool operator!=(const LspKey& lhs, const LspKey& rhs) noexcept {
    return !(lhs == rhs);
}

inline constexpr bool operator<(const LspKey& lhs, const LspKey& rhs) noexcept {
    return std::tie(lhs.session, lhs.lspId) < std::tie(rhs.session, rhs.lspId);
}

struct SessionAttribute {
    // RSVP priority convention: 0 is highest, 7 is lowest.
    std::uint8_t setupPriority{7U};
    std::uint8_t holdingPriority{7U};
    PathStyle style{PathStyle::SharedExplicit};
    bool localProtectionDesired{false};
    bool nodeProtectionDesired{false};
    bool labelRecordingDesired{true};
};

enum class EroHopType : std::uint8_t {
    StrictNode,
    LooseNode,
    StrictLink,
    LooseLink
};

struct EroHop {
    EroHopType type{EroHopType::StrictNode};
    std::uint32_t id{0U};

    [[nodiscard]] static constexpr EroHop strictNode(NodeId node) noexcept {
        return EroHop{EroHopType::StrictNode, node.value};
    }
    [[nodiscard]] static constexpr EroHop looseNode(NodeId node) noexcept {
        return EroHop{EroHopType::LooseNode, node.value};
    }
    [[nodiscard]] static constexpr EroHop strictLink(LinkId link) noexcept {
        return EroHop{EroHopType::StrictLink, link.value};
    }
    [[nodiscard]] static constexpr EroHop looseLink(LinkId link) noexcept {
        return EroHop{EroHopType::LooseLink, link.value};
    }
};

struct PathMessage {
    Session session{};
    LspId lspId{0U};
    Bandwidth bandwidth{0U};
    SessionAttribute attributes{};
    std::vector<EroHop> ero{};

    // A zero refresh period selects 30 s. A zero timeout selects 3 x refresh.
    std::uint64_t refreshPeriodMs{30000U};
    std::uint64_t softStateTimeoutMs{90000U};
};

struct ResvMessage {
    Session session{};
    LspId lspId{0U};
    Bandwidth bandwidth{0U};
    Label label{};
    NodeId from{};
    NodeId to{};
    std::uint64_t refreshPeriodMs{30000U};
    std::uint64_t softStateTimeoutMs{90000U};
    PathStyle style{PathStyle::SharedExplicit};
};

struct PathTearMessage {
    Session session{};
    LspId lspId{0U};
};

struct ResvTearMessage {
    Session session{};
    LspId lspId{0U};
};

enum class RsvpErrorCode : std::uint8_t {
    AdmissionControlFailure = 1U,
    Preempted = 24U
};

struct ResvErrorMessage {
    Session session{};
    LspId lspId{0U};
    RsvpErrorCode code{RsvpErrorCode::AdmissionControlFailure};
};

enum class ControlEventType : std::uint8_t {
    PathAccepted,
    ResvSent,
    PathTearSentDownstream,
    ResvErrSentUpstream,
    PathTearReceived,
    ResvTearReceived,
    SoftStateExpired,
    BypassInstalled,
    Preemption
};

struct ControlEvent {
    ControlEventType type{ControlEventType::PathAccepted};
    LspKey lsp{};
    std::uint64_t atMs{0U};
    LinkId link{};
};

enum class SetupError : std::uint8_t {
    None,
    InvalidSession,
    InvalidPriority,
    InvalidLspId,
    LspAlreadyExists,
    StyleConflict,
    PriorityConflict,
    NoRoute,
    InvalidEro,
    BandwidthUnavailable,
    InternalError
};

enum class RefreshError : std::uint8_t {
    None,
    NotFound,
    SessionMismatch
};

enum class TeardownError : std::uint8_t {
    None,
    NotFound,
    SessionMismatch
};

enum class BypassError : std::uint8_t {
    None,
    LspNotFound,
    LinkNotOnPath,
    NodeNotOnPath,
    NoMergePoint,
    NoBypassRoute,
    BandwidthUnavailable,
    InternalError,
    AlreadyExists
};

enum class FibAction : std::uint8_t {
    Swap,
    Pop,
    PopOuter
};

struct FibEntry {
    Label inLabel{};
    FibAction action{FibAction::Swap};
    Label outLabel{};
    LinkId outLink{};
    NodeId nextHop{};
    LspKey owner{};
    bool bypass{false};
};

struct FrrEntry {
    Label inLabel{};
    LinkId protectedLink{};
    NodeId protectedNode{};
    NodeId mergePoint{};
    LinkId outLink{};
    std::vector<Label> outStack{};
    LspKey owner{};
};

struct PreemptionEvent {
    LspKey victim{};
    PathTearMessage pathTear{};
    ResvErrorMessage resvErr{};
};

struct BypassSnapshot {
    LinkId protectedLink{};
    NodeId protectedNode{};
    NodeId mergePoint{};
    std::vector<NodeId> nodes{};
    std::vector<LinkId> links{};
    std::vector<Label> plrStack{};
    Bandwidth bandwidth{0U};
};

struct EstablishResult {
    bool success{false};
    SetupError error{SetupError::InternalError};
    LspKey lsp{};
    std::vector<LinkId> path{};
    std::vector<Label> labels{};
    std::vector<ResvMessage> resvMessages{};
    std::vector<PreemptionEvent> preemptions{};
    std::vector<BypassSnapshot> bypasses{};
};

struct RefreshResult {
    bool success{false};
    RefreshError error{RefreshError::NotFound};
};

struct TeardownResult {
    bool success{false};
    TeardownError error{TeardownError::NotFound};
    Bandwidth releasedBandwidth{0U};
    std::size_t removedFibEntries{0U};
    std::size_t removedBypasses{0U};
};

struct BypassResult {
    bool success{false};
    BypassError error{BypassError::InternalError};
    NodeId mergePoint{};
    std::vector<LinkId> path{};
    std::vector<Label> plrStack{};
};

struct LspSnapshot {
    LspKey key{};
    Bandwidth bandwidth{0U};
    SessionAttribute attributes{};
    std::vector<NodeId> nodes{};
    std::vector<LinkId> links{};
    std::map<NodeId, Label> labels{};
    std::uint64_t pathDeadlineMs{0U};
    std::uint64_t resvDeadlineMs{0U};
    std::vector<BypassSnapshot> bypasses{};
};

struct Route {
    bool found{false};
    std::uint64_t cost{0U};
    std::vector<NodeId> nodes{};
    std::vector<LinkId> links{};
};

struct LinkSnapshot {
    LinkId id{};
    NodeId from{};
    NodeId to{};
    Bandwidth capacity{0U};
    std::uint32_t metric{1U};
    std::array<Bandwidth, kPriorityLevels> available{};
    Bandwidth used{0U};
};

namespace detail {

struct LspReservation {
    Bandwidth bandwidth{0U};
    std::uint8_t setupPriority{7U};
    std::uint8_t holdingPriority{7U};
};

struct ReservationGroup {
    PathStyle style{PathStyle::SharedExplicit};
    std::map<LspId, LspReservation> lsps{};
};

struct ReservationAddition {
    Session session{};
    LspId lspId{0U};
    Bandwidth bandwidth{0U};
    std::uint8_t holdingPriority{7U};
    PathStyle style{PathStyle::SharedExplicit};
};

struct BypassReservation {
    Bandwidth bandwidth{0U};
    std::uint8_t holdingPriority{7U};
};

}  // namespace detail

class RsvpTeEngine;

class Link {
public:
    [[nodiscard]] LinkId id() const noexcept { return id_; }
    [[nodiscard]] NodeId from() const noexcept { return from_; }
    [[nodiscard]] NodeId to() const noexcept { return to_; }
    [[nodiscard]] Bandwidth capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t metric() const noexcept { return metric_; }

    [[nodiscard]] Bandwidth usedBandwidth() const noexcept {
        return projectedUsedBandwidth(7U, {}, nullptr);
    }

    [[nodiscard]] const std::array<Bandwidth, kPriorityLevels>&
    availableBandwidth() const noexcept {
        return available_;
    }

    [[nodiscard]] Bandwidth availableForPriority(
        std::uint8_t priority) const noexcept {
        if (priority >= kPriorityLevels) {
            return 0U;
        }
        return available_[static_cast<std::size_t>(priority)];
    }

    /*
     * Computes the bandwidth accounted at a given holding-priority level.
     *
     * An LSP whose holding priority is H is visible at every level P >= H.
     * Consequently available[0] >= available[1] >= ... >= available[7]:
     * a higher-priority level can preempt all lower-priority reservations.
     *
     * `removed` and `addition` allow the admission planner to evaluate a
     * candidate victim set without mutating the link.
     */
    [[nodiscard]] Bandwidth projectedUsedBandwidth(
        std::uint8_t priority,
        const std::set<LspKey>& removed,
        const detail::ReservationAddition* addition) const {
        if (priority >= kPriorityLevels) {
            priority = 7U;
        }

        Bandwidth used = 0U;
        bool additionHandled = false;
        for (const auto& groupEntry : groups_) {
            const Session& session = groupEntry.first;
            const detail::ReservationGroup& group = groupEntry.second;
            const bool addsToGroup =
                addition != nullptr && addition->session == session;
            additionHandled = additionHandled || addsToGroup;

            if (group.style == PathStyle::SharedExplicit) {
                Bandwidth maxBandwidth = 0U;
                std::uint8_t holding = 7U;
                bool present = false;

                for (const auto& lspEntry : group.lsps) {
                    const LspKey key{session, lspEntry.first};
                    if (removed.find(key) != removed.end()) {
                        continue;
                    }
                    present = true;
                    maxBandwidth =
                        std::max(maxBandwidth, lspEntry.second.bandwidth);
                    holding = lspEntry.second.holdingPriority;
                }

                if (addsToGroup) {
                    present = true;
                    maxBandwidth =
                        std::max(maxBandwidth, addition->bandwidth);
                    holding = addition->holdingPriority;
                }

                if (present && holding <= priority) {
                    used = saturatingAdd(used, maxBandwidth);
                }
            } else {
                for (const auto& lspEntry : group.lsps) {
                    const LspKey key{session, lspEntry.first};
                    if (removed.find(key) != removed.end()) {
                        continue;
                    }
                    if (lspEntry.second.holdingPriority <= priority) {
                        used = saturatingAdd(used, lspEntry.second.bandwidth);
                    }
                }

                if (addsToGroup && addition->holdingPriority <= priority) {
                    used = saturatingAdd(used, addition->bandwidth);
                }
            }
        }

        if (addition != nullptr && !additionHandled &&
            addition->holdingPriority <= priority) {
            used = saturatingAdd(used, addition->bandwidth);
        }

        for (const auto& bypassEntry : bypassReservations_) {
            if (bypassEntry.second.holdingPriority <= priority) {
                used = saturatingAdd(used, bypassEntry.second.bandwidth);
            }
        }

        return used;
    }

    [[nodiscard]] bool bandwidthInvariantHolds() const noexcept {
        for (std::size_t index = 0U; index < available_.size(); ++index) {
            const Bandwidth used = projectedUsedBandwidth(
                static_cast<std::uint8_t>(index), {}, nullptr);
            if (used > capacity_) {
                return false;
            }
            if (index > 0U && available_[index - 1U] < available_[index]) {
                return false;
            }
        }
        return true;
    }

private:
    friend class Topology;
    friend class RsvpTeEngine;

public:
    Link(LinkId id, NodeId from, NodeId to, Bandwidth capacity,
         std::uint32_t metric)
        : id_(id),
          from_(from),
          to_(to),
          capacity_(capacity),
          metric_(metric) {
        recomputeAvailable();
    }

private:
    static Bandwidth saturatingAdd(Bandwidth lhs, Bandwidth rhs) noexcept {
        const Bandwidth maximum = std::numeric_limits<Bandwidth>::max();
        if (rhs > maximum - lhs) {
            return maximum;
        }
        return lhs + rhs;
    }

    void recomputeAvailable() noexcept {
        for (std::size_t index = 0U; index < available_.size(); ++index) {
            const Bandwidth used = projectedUsedBandwidth(
                static_cast<std::uint8_t>(index), {}, nullptr);
            available_[index] = used >= capacity_ ? 0U : capacity_ - used;
        }
    }

    void addUserReservation(const Session& session, LspId lspId,
                            Bandwidth bandwidth, std::uint8_t setupPriority,
                            std::uint8_t holdingPriority, PathStyle style) {
        auto result = groups_.try_emplace(session);
        detail::ReservationGroup& group = result.first->second;
        if (result.second) {
            group.style = style;
        }
        group.lsps[lspId] =
            detail::LspReservation{bandwidth, setupPriority, holdingPriority};
        recomputeAvailable();
    }

    Bandwidth removeUserReservation(const Session& session, LspId lspId) {
        const Bandwidth before = usedBandwidth();
        auto groupIt = groups_.find(session);
        if (groupIt == groups_.end()) {
            return 0U;
        }

        groupIt->second.lsps.erase(lspId);
        if (groupIt->second.lsps.empty()) {
            groups_.erase(groupIt);
        }
        recomputeAvailable();
        const Bandwidth after = usedBandwidth();
        return before > after ? before - after : 0U;
    }

    void addBypassReservation(std::uint64_t reservationId,
                              Bandwidth bandwidth,
                              std::uint8_t holdingPriority) {
        bypassReservations_[reservationId] =
            detail::BypassReservation{bandwidth, holdingPriority};
        recomputeAvailable();
    }

    Bandwidth removeBypassReservation(std::uint64_t reservationId) {
        const Bandwidth before = usedBandwidth();
        bypassReservations_.erase(reservationId);
        recomputeAvailable();
        const Bandwidth after = usedBandwidth();
        return before > after ? before - after : 0U;
    }

    const std::map<Session, detail::ReservationGroup>& groups() const noexcept {
        return groups_;
    }

    LinkId id_{};
    NodeId from_{};
    NodeId to_{};
    Bandwidth capacity_{0U};
    std::uint32_t metric_{1U};
    std::array<Bandwidth, kPriorityLevels> available_{};
    std::map<Session, detail::ReservationGroup> groups_{};
    std::map<std::uint64_t, detail::BypassReservation> bypassReservations_{};
};

class Topology {
public:
    bool addNode(NodeId node) {
        if (!node.valid()) {
            return false;
        }
        return nodes_.insert(node).second;
    }

    [[nodiscard]] bool hasNode(NodeId node) const {
        return nodes_.find(node) != nodes_.end();
    }

    [[nodiscard]] std::size_t nodeCount() const noexcept { return nodes_.size(); }

    [[nodiscard]] std::vector<NodeId> nodes() const {
        return {nodes_.begin(), nodes_.end()};
    }

    LinkId addLink(NodeId from, NodeId to, Bandwidth capacity,
                   std::uint32_t metric = 1U) {
        if (!from.valid() || !to.valid() || from == to || capacity == 0U) {
            return LinkId{};
        }
        static_cast<void>(addNode(from));
        static_cast<void>(addNode(to));

        const LinkId id{nextLinkId_};
        ++nextLinkId_;
        links_.emplace_back(id, from, to, capacity, metric);
        outgoing_[from].insert(id);
        return id;
    }

    std::pair<LinkId, LinkId> addBidirectionalLink(NodeId first, NodeId second,
                                                   Bandwidth capacity,
                                                   std::uint32_t metric = 1U) {
        const LinkId forward = addLink(first, second, capacity, metric);
        const LinkId reverse = addLink(second, first, capacity, metric);
        return {forward, reverse};
    }

    [[nodiscard]] const Link* findLink(LinkId id) const {
        for (const Link& link : links_) {
            if (link.id() == id) {
                return &link;
            }
        }
        return nullptr;
    }

    [[nodiscard]] Link* findLink(LinkId id) {
        for (Link& link : links_) {
            if (link.id() == id) {
                return &link;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const Link* findLink(NodeId from, NodeId to) const {
        const Link* best = nullptr;
        for (const Link& link : links_) {
            if (link.from() == from && link.to() == to) {
                if (best == nullptr || link.id() < best->id()) {
                    best = &link;
                }
            }
        }
        return best;
    }

    [[nodiscard]] std::vector<LinkId> outgoingLinks(NodeId node) const {
        std::vector<LinkId> result;
        const auto it = outgoing_.find(node);
        if (it == outgoing_.end()) {
            return result;
        }
        result.assign(it->second.begin(), it->second.end());
        return result;
    }

    [[nodiscard]] std::vector<LinkSnapshot> linkSnapshots() const {
        std::vector<LinkSnapshot> result;
        result.reserve(links_.size());
        for (const Link& link : links_) {
            LinkSnapshot snapshot;
            snapshot.id = link.id();
            snapshot.from = link.from();
            snapshot.to = link.to();
            snapshot.capacity = link.capacity();
            snapshot.metric = link.metric();
            snapshot.available = link.availableBandwidth();
            snapshot.used = link.usedBandwidth();
            result.push_back(snapshot);
        }
        return result;
    }

    [[nodiscard]] LinkSnapshot linkSnapshot(LinkId id) const {
        const Link* link = findLink(id);
        LinkSnapshot snapshot;
        if (link == nullptr) {
            return snapshot;
        }
        snapshot.id = link->id();
        snapshot.from = link->from();
        snapshot.to = link->to();
        snapshot.capacity = link->capacity();
        snapshot.metric = link->metric();
        snapshot.available = link->availableBandwidth();
        snapshot.used = link->usedBandwidth();
        return snapshot;
    }

    [[nodiscard]] bool bandwidthInvariantsHold() const {
        for (const Link& link : links_) {
            if (!link.bandwidthInvariantHolds()) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] Route shortestPath(
        NodeId source, NodeId destination,
        const std::set<LinkId>& forbiddenLinks = {},
        const std::set<NodeId>& forbiddenNodes = {},
        Bandwidth minimumAvailable = 0U) const {
        Route route;
        if (!hasNode(source) || !hasNode(destination)) {
            return route;
        }
        if (forbiddenNodes.find(source) != forbiddenNodes.end() ||
            forbiddenNodes.find(destination) != forbiddenNodes.end()) {
            return route;
        }

        struct QueueItem {
            std::uint64_t distance{0U};
            NodeId node{};
        };
        struct Greater {
            bool operator()(const QueueItem& lhs, const QueueItem& rhs) const {
                if (lhs.distance != rhs.distance) {
                    return lhs.distance > rhs.distance;
                }
                return rhs.node < lhs.node;
            }
        };

        std::map<NodeId, std::uint64_t> distance;
        std::map<NodeId, LinkId> predecessor;
        std::priority_queue<QueueItem, std::vector<QueueItem>, Greater> queue;

        distance[source] = 0U;
        queue.push(QueueItem{0U, source});

        while (!queue.empty()) {
            const QueueItem current = queue.top();
            queue.pop();
            const auto known = distance.find(current.node);
            if (known == distance.end() || current.distance != known->second) {
                continue;
            }
            if (current.node == destination) {
                break;
            }

            for (const LinkId linkId : outgoingLinks(current.node)) {
                if (forbiddenLinks.find(linkId) != forbiddenLinks.end()) {
                    continue;
                }
                const Link* link = findLink(linkId);
                if (link == nullptr) {
                    continue;
                }
                if (forbiddenNodes.find(link->to()) != forbiddenNodes.end()) {
                    continue;
                }
                if (minimumAvailable > 0U &&
                    link->availableForPriority(7U) < minimumAvailable) {
                    continue;
                }

                const std::uint64_t candidate =
                    current.distance + static_cast<std::uint64_t>(link->metric());
                const auto existing = distance.find(link->to());
                if (existing == distance.end() || candidate < existing->second) {
                    distance[link->to()] = candidate;
                    predecessor[link->to()] = linkId;
                    queue.push(QueueItem{candidate, link->to()});
                }
            }
        }

        if (distance.find(destination) == distance.end()) {
            return route;
        }

        route.found = true;
        route.cost = distance[destination];
        NodeId cursor = destination;
        route.nodes.push_back(cursor);
        while (cursor != source) {
            const auto pred = predecessor.find(cursor);
            if (pred == predecessor.end()) {
                route = Route{};
                return route;
            }
            const Link* link = findLink(pred->second);
            if (link == nullptr) {
                route = Route{};
                return route;
            }
            route.links.push_back(pred->second);
            cursor = link->from();
            route.nodes.push_back(cursor);
        }
        std::reverse(route.links.begin(), route.links.end());
        std::reverse(route.nodes.begin(), route.nodes.end());
        return route;
    }

private:
    std::set<NodeId> nodes_{};
    std::map<NodeId, std::set<LinkId>> outgoing_{};
    std::vector<Link> links_{};
    std::uint32_t nextLinkId_{1U};
};

class RsvpTeEngine {
public:
    RsvpTeEngine() = default;
    explicit RsvpTeEngine(Topology topology)
        : topology_(std::move(topology)) {}

    [[nodiscard]] Topology& topology() noexcept { return topology_; }
    [[nodiscard]] const Topology& topology() const noexcept {
        return topology_;
    }

    [[nodiscard]] std::uint64_t nowMs() const noexcept { return nowMs_; }

    void setNowMs(std::uint64_t now) noexcept { nowMs_ = now; }

    [[nodiscard]] const std::vector<ControlEvent>& events() const noexcept {
        return events_;
    }

    void clearEvents() { events_.clear(); }

    EstablishResult establish(const PathMessage& path);

    RefreshResult refreshPath(const PathMessage& path);
    RefreshResult refreshResv(const ResvMessage& resv);

    TeardownResult tearDownPath(const PathTearMessage& tear);
    TeardownResult tearDownResv(const ResvTearMessage& tear);
    TeardownResult tearDownLsp(const LspKey& key);

    std::vector<LspKey> advanceTime(std::uint64_t deltaMs);

    BypassResult installFacilityBypass(const LspKey& lsp, LinkId protectedLink,
                                       ProtectionType type);
    BypassResult installNodeProtection(const LspKey& lsp, NodeId protectedNode);

    [[nodiscard]] std::optional<LspSnapshot> lsp(const LspKey& key) const;
    [[nodiscard]] std::vector<LspSnapshot> activeLsps() const;

    [[nodiscard]] std::vector<FibEntry> fibEntries(NodeId node) const;
    [[nodiscard]] std::vector<FibEntry> normalFibEntries(NodeId node) const;
    [[nodiscard]] std::vector<FibEntry> bypassFibEntries(NodeId node) const;
    [[nodiscard]] std::optional<FibEntry> fibEntry(NodeId node,
                                                   Label inLabel) const;
    [[nodiscard]] std::optional<FibEntry> normalFibEntry(NodeId node,
                                                         Label inLabel) const;
    [[nodiscard]] std::vector<FrrEntry> frrEntries(NodeId node) const;
    [[nodiscard]] std::optional<FrrEntry> lookupFrr(
        NodeId node, Label inLabel, const std::set<LinkId>& failedLinks,
        const std::set<NodeId>& failedNodes) const;

    [[nodiscard]] bool consistencyCheck() const;

private:
    struct BypassState {
        std::uint64_t reservationId{0U};
        LinkId protectedLink{};
        NodeId protectedNode{};
        NodeId mergePoint{};
        std::vector<NodeId> nodes{};
        std::vector<LinkId> links{};
        std::map<NodeId, Label> labels{};
        Bandwidth bandwidth{0U};
        std::vector<Label> plrStack{};
    };

    struct LspState {
        LspKey key{};
        Bandwidth bandwidth{0U};
        SessionAttribute attributes{};
        std::vector<NodeId> nodes{};
        std::vector<LinkId> links{};
        std::map<NodeId, Label> labels{};
        std::uint64_t pathDeadlineMs{0U};
        std::uint64_t resvDeadlineMs{0U};
        std::vector<BypassState> bypasses{};
    };

    struct RemovalStats {
        Bandwidth releasedBandwidth{0U};
        std::size_t removedFibEntries{0U};
        std::size_t removedBypasses{0U};
    };

    struct VictimCandidate {
        LspKey key{};
        Bandwidth bandwidth{0U};
        std::uint8_t holdingPriority{7U};
    };

    struct VictimCost {
        std::array<Bandwidth, kPriorityLevels> byPriority{};
        Bandwidth overRelease{0U};
        std::size_t count{0U};
        std::set<LspKey> victims{};
        bool found{false};
    };

    [[nodiscard]] Route resolveRoute(const PathMessage& path) const;
    [[nodiscard]] bool routeAppendLink(Route& route, NodeId& cursor,
                                       LinkId linkId,
                                       std::set<LinkId>& seen) const;
    [[nodiscard]] bool compatibleExistingReservations(
        const PathMessage& path, const Route& route) const;
    [[nodiscard]] std::uint64_t deadlineFor(
        std::uint64_t refreshPeriodMs, std::uint64_t timeoutMs) const noexcept;
    [[nodiscard]] static std::uint64_t saturatingAdd(
        std::uint64_t lhs, std::uint64_t rhs) noexcept;

    [[nodiscard]] Label allocateLabel(NodeId node);
    void releaseLabel(NodeId node, Label label);

    void installNormalFib(const LspState& lsp);
    std::size_t removeFibForLsp(const LspState& lsp);
    [[nodiscard]] RemovalStats removeLspInternal(const LspKey& key);

    [[nodiscard]] std::optional<std::set<LspKey>> chooseVictims(
        const std::vector<LinkId>& pathLinks,
        const detail::ReservationAddition& addition,
        std::uint8_t setupPriority) const;
    [[nodiscard]] bool victimSetFeasible(
        const std::vector<LinkId>& pathLinks,
        const detail::ReservationAddition& addition,
        const std::set<LspKey>& victims) const;
    [[nodiscard]] VictimCost evaluateVictimSet(
        const std::vector<LinkId>& pathLinks,
        const detail::ReservationAddition& addition,
        const std::vector<VictimCandidate>& candidates,
        std::uint64_t mask) const;

    BypassResult addBypass(LspState& lsp, LinkId protectedLink,
                           ProtectionType type);
    [[nodiscard]] BypassSnapshot snapshotOf(
        const BypassState& bypass) const;
    void autoInstallProtection(LspState& lsp, EstablishResult& result);

    void emit(ControlEventType type, const LspKey& key,
              LinkId link = LinkId{});

    Topology topology_{};
    std::map<LspKey, LspState> lsps_{};
    std::map<NodeId, std::map<std::uint32_t, FibEntry>> fib_{};
    std::map<NodeId, std::vector<FrrEntry>> frr_{};
    std::map<NodeId, std::set<std::uint32_t>> allocatedLabels_{};
    std::map<NodeId, std::uint32_t> nextLabel_{};
    std::vector<ControlEvent> events_{};
    std::uint64_t nowMs_{0U};
    std::uint64_t nextBypassReservationId_{1U};
};

inline std::uint64_t RsvpTeEngine::saturatingAdd(
    std::uint64_t lhs, std::uint64_t rhs) noexcept {
    const std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max();
    if (rhs > maximum - lhs) {
        return maximum;
    }
    return lhs + rhs;
}

inline std::uint64_t RsvpTeEngine::deadlineFor(
    std::uint64_t refreshPeriodMs, std::uint64_t timeoutMs) const noexcept {
    const std::uint64_t refresh =
        refreshPeriodMs == 0U ? 30000U : refreshPeriodMs;
    std::uint64_t timeout = timeoutMs;
    if (timeout == 0U) {
        const std::uint64_t maximum =
            std::numeric_limits<std::uint64_t>::max();
        timeout = refresh > maximum / 3U ? maximum : refresh * 3U;
    }
    return saturatingAdd(nowMs_, timeout);
}

inline bool RsvpTeEngine::routeAppendLink(
    Route& route, NodeId& cursor, LinkId linkId,
    std::set<LinkId>& seen) const {
    if (!linkId.valid() || seen.find(linkId) != seen.end()) {
        return false;
    }
    const Link* link = topology_.findLink(linkId);
    if (link == nullptr || link->from() != cursor) {
        return false;
    }
    if (route.nodes.empty()) {
        route.nodes.push_back(cursor);
    }
    route.nodes.push_back(link->to());
    route.links.push_back(linkId);
    seen.insert(linkId);
    route.cost = saturatingAdd(
        route.cost, static_cast<std::uint64_t>(link->metric()));
    cursor = link->to();
    return true;
}

inline Route RsvpTeEngine::resolveRoute(const PathMessage& path) const {
    Route route;
    NodeId cursor = path.session.ingress;

    if (path.ero.empty()) {
        return topology_.shortestPath(path.session.ingress,
                                      path.session.egress);
    }

    route.nodes.push_back(cursor);
    std::set<LinkId> seenLinks;

    for (const EroHop& hop : path.ero) {
        if (hop.id == 0U) {
            return Route{};
        }

        if (hop.type == EroHopType::StrictNode ||
            hop.type == EroHopType::LooseNode) {
            const NodeId target{hop.id};
            if (!topology_.hasNode(target)) {
                return Route{};
            }
            if (target == cursor) {
                continue;
            }
            if (hop.type == EroHopType::StrictNode) {
                const Link* direct = topology_.findLink(cursor, target);
                if (direct == nullptr ||
                    !routeAppendLink(route, cursor, direct->id(), seenLinks)) {
                    return Route{};
                }
            } else {
                const Route segment =
                    topology_.shortestPath(cursor, target);
                if (!segment.found) {
                    return Route{};
                }
                for (const LinkId linkId : segment.links) {
                    if (!routeAppendLink(route, cursor, linkId, seenLinks)) {
                        return Route{};
                    }
                }
            }
        } else {
            const LinkId linkId{hop.id};
            const Link* link = topology_.findLink(linkId);
            if (link == nullptr) {
                return Route{};
            }
            if (hop.type == EroHopType::LooseLink &&
                cursor != link->from()) {
                const Route segment =
                    topology_.shortestPath(cursor, link->from());
                if (!segment.found) {
                    return Route{};
                }
                for (const LinkId segmentLink : segment.links) {
                    if (!routeAppendLink(route, cursor, segmentLink,
                                         seenLinks)) {
                        return Route{};
                    }
                }
            }
            if (!routeAppendLink(route, cursor, linkId, seenLinks)) {
                return Route{};
            }
        }
    }

    if (cursor != path.session.egress) {
        const Route tail =
            topology_.shortestPath(cursor, path.session.egress);
        if (!tail.found) {
            return Route{};
        }
        for (const LinkId linkId : tail.links) {
            if (!routeAppendLink(route, cursor, linkId, seenLinks)) {
                return Route{};
            }
        }
    }

    if (cursor != path.session.egress || route.links.empty()) {
        return Route{};
    }
    route.found = true;
    return route;
}

inline bool RsvpTeEngine::compatibleExistingReservations(
    const PathMessage& path, const Route& route) const {
    for (const LinkId linkId : route.links) {
        const Link* link = topology_.findLink(linkId);
        if (link == nullptr) {
            return false;
        }
        const auto groupIt = link->groups().find(path.session);
        if (groupIt == link->groups().end()) {
            continue;
        }
        if (groupIt->second.style != path.attributes.style) {
            return false;
        }
        if (path.attributes.style == PathStyle::SharedExplicit) {
            for (const auto& lspEntry : groupIt->second.lsps) {
                if (lspEntry.first != path.lspId &&
                    lspEntry.second.holdingPriority !=
                        path.attributes.holdingPriority) {
                    return false;
                }
            }
        }
    }
    return true;
}

inline Label RsvpTeEngine::allocateLabel(NodeId node) {
    if (!node.valid()) {
        return Label{};
    }
    std::uint32_t& next = nextLabel_[node];
    if (next < 16U || next >= 1048576U) {
        next = 16U;
    }

    constexpr std::uint32_t kLabelSpace = 1048576U;
    constexpr std::uint32_t kFirstLabel = 16U;
    for (std::uint32_t attempts = 0U;
         attempts < kLabelSpace - kFirstLabel; ++attempts) {
        const std::uint32_t candidate = next;
        ++next;
        if (next >= kLabelSpace) {
            next = kFirstLabel;
        }
        std::set<std::uint32_t>& allocated = allocatedLabels_[node];
        if (allocated.find(candidate) == allocated.end()) {
            allocated.insert(candidate);
            return Label{candidate};
        }
    }
    return Label{};
}

inline void RsvpTeEngine::releaseLabel(NodeId node, Label label) {
    const auto nodeIt = allocatedLabels_.find(node);
    if (nodeIt == allocatedLabels_.end()) {
        return;
    }
    nodeIt->second.erase(label.value);
    if (nodeIt->second.empty()) {
        allocatedLabels_.erase(nodeIt);
    }
}

inline void RsvpTeEngine::installNormalFib(const LspState& lsp) {
    for (std::size_t index = 0U; index < lsp.nodes.size(); ++index) {
        const NodeId node = lsp.nodes[index];
        const auto inIt = lsp.labels.find(node);
        if (inIt == lsp.labels.end() || !inIt->second.valid()) {
            continue;
        }

        FibEntry entry;
        entry.inLabel = inIt->second;
        entry.owner = lsp.key;
        entry.bypass = false;

        if (index + 1U < lsp.nodes.size()) {
            const NodeId next = lsp.nodes[index + 1U];
            const auto outIt = lsp.labels.find(next);
            if (outIt == lsp.labels.end() || index >= lsp.links.size()) {
                continue;
            }
            entry.action = FibAction::Swap;
            entry.outLabel = outIt->second;
            entry.outLink = lsp.links[index];
            entry.nextHop = next;
        } else {
            entry.action = FibAction::Pop;
            entry.outLabel = Label::implicitNull();
        }
        fib_[node][entry.inLabel.value] = entry;
    }
}

inline std::size_t RsvpTeEngine::removeFibForLsp(const LspState& lsp) {
    std::size_t removed = 0U;
    std::set<NodeId> nodes(lsp.nodes.begin(), lsp.nodes.end());
    for (const BypassState& bypass : lsp.bypasses) {
        nodes.insert(bypass.nodes.begin(), bypass.nodes.end());
    }

    for (const NodeId node : nodes) {
        auto fibIt = fib_.find(node);
        if (fibIt != fib_.end()) {
            auto entryIt = fibIt->second.begin();
            while (entryIt != fibIt->second.end()) {
                if (entryIt->second.owner == lsp.key) {
                    entryIt = fibIt->second.erase(entryIt);
                    ++removed;
                } else {
                    ++entryIt;
                }
            }
            if (fibIt->second.empty()) {
                fib_.erase(fibIt);
            }
        }

        auto frrIt = frr_.find(node);
        if (frrIt != frr_.end()) {
            auto entryIt = frrIt->second.begin();
            while (entryIt != frrIt->second.end()) {
                if (entryIt->owner == lsp.key) {
                    entryIt = frrIt->second.erase(entryIt);
                    ++removed;
                } else {
                    ++entryIt;
                }
            }
            if (frrIt->second.empty()) {
                frr_.erase(frrIt);
            }
        }
    }
    return removed;
}

inline RsvpTeEngine::RemovalStats RsvpTeEngine::removeLspInternal(
    const LspKey& key) {
    RemovalStats stats;
    const auto lspIt = lsps_.find(key);
    if (lspIt == lsps_.end()) {
        return stats;
    }

    LspState lsp = std::move(lspIt->second);
    lsps_.erase(lspIt);

    for (const LinkId linkId : lsp.links) {
        Link* link = topology_.findLink(linkId);
        if (link != nullptr) {
            stats.releasedBandwidth = saturatingAdd(
                stats.releasedBandwidth,
                link->removeUserReservation(key.session, key.lspId));
        }
    }

    for (const BypassState& bypass : lsp.bypasses) {
        for (const LinkId linkId : bypass.links) {
            Link* link = topology_.findLink(linkId);
            if (link != nullptr) {
                stats.releasedBandwidth = saturatingAdd(
                    stats.releasedBandwidth,
                    link->removeBypassReservation(bypass.reservationId));
            }
        }
        for (const auto& labelEntry : bypass.labels) {
            releaseLabel(labelEntry.first, labelEntry.second);
        }
        ++stats.removedBypasses;
    }

    for (const auto& labelEntry : lsp.labels) {
        releaseLabel(labelEntry.first, labelEntry.second);
    }
    stats.removedFibEntries = removeFibForLsp(lsp);
    return stats;
}

inline void RsvpTeEngine::emit(ControlEventType type, const LspKey& key,
                              LinkId link) {
    events_.push_back(ControlEvent{type, key, nowMs_, link});
}

inline bool RsvpTeEngine::victimSetFeasible(
    const std::vector<LinkId>& pathLinks,
    const detail::ReservationAddition& addition,
    const std::set<LspKey>& victims) const {
    for (const LinkId linkId : pathLinks) {
        const Link* link = topology_.findLink(linkId);
        if (link == nullptr) {
            return false;
        }
        const Bandwidth used =
            link->projectedUsedBandwidth(7U, victims, &addition);
        if (used > link->capacity()) {
            return false;
        }
    }
    return true;
}

inline RsvpTeEngine::VictimCost RsvpTeEngine::evaluateVictimSet(
    const std::vector<LinkId>& pathLinks,
    const detail::ReservationAddition& addition,
    const std::vector<VictimCandidate>& candidates,
    std::uint64_t mask) const {
    VictimCost cost;
    for (std::size_t index = 0U; index < candidates.size(); ++index) {
        const std::uint64_t bit = std::uint64_t{1U} << index;
        if ((mask & bit) == 0U) {
            continue;
        }
        const VictimCandidate& candidate = candidates[index];
        cost.victims.insert(candidate.key);
        const std::size_t priority =
            static_cast<std::size_t>(candidate.holdingPriority);
        cost.byPriority[priority] =
            saturatingAdd(cost.byPriority[priority], candidate.bandwidth);
    }
    cost.count = cost.victims.size();

    if (!victimSetFeasible(pathLinks, addition, cost.victims)) {
        return cost;
    }

    cost.found = true;
    for (const LinkId linkId : pathLinks) {
        const Link* link = topology_.findLink(linkId);
        if (link == nullptr) {
            cost.found = false;
            return cost;
        }
        const Bandwidth used =
            link->projectedUsedBandwidth(7U, cost.victims, &addition);
        const Bandwidth spare =
            used >= link->capacity() ? 0U : link->capacity() - used;
        cost.overRelease = saturatingAdd(cost.overRelease, spare);
    }
    return cost;
}

inline std::optional<std::set<LspKey>> RsvpTeEngine::chooseVictims(
    const std::vector<LinkId>& pathLinks,
    const detail::ReservationAddition& addition,
    std::uint8_t setupPriority) const {
    std::set<LspKey> candidateKeys;
    for (const LinkId linkId : pathLinks) {
        const Link* link = topology_.findLink(linkId);
        if (link == nullptr) {
            return std::nullopt;
        }
        for (const auto& groupEntry : link->groups()) {
            for (const auto& lspEntry : groupEntry.second.lsps) {
                if (lspEntry.second.holdingPriority <= setupPriority) {
                    continue;
                }
                candidateKeys.insert(
                    LspKey{groupEntry.first, lspEntry.first});
            }
        }
    }

    if (candidateKeys.empty()) {
        return std::nullopt;
    }

    std::vector<VictimCandidate> candidates;
    candidates.reserve(candidateKeys.size());
    for (const LspKey& key : candidateKeys) {
        const auto lspIt = lsps_.find(key);
        if (lspIt == lsps_.end()) {
            continue;
        }
        candidates.push_back(VictimCandidate{
            key, lspIt->second.bandwidth,
            lspIt->second.attributes.holdingPriority});
    }
    if (candidates.empty()) {
        return std::nullopt;
    }

    auto costLess = [](const VictimCost& lhs, const VictimCost& rhs) {
        if (lhs.found != rhs.found) {
            return lhs.found;
        }
        for (std::size_t index = 0U; index < kPriorityLevels; ++index) {
            if (lhs.byPriority[index] != rhs.byPriority[index]) {
                return lhs.byPriority[index] < rhs.byPriority[index];
            }
        }
        if (lhs.overRelease != rhs.overRelease) {
            return lhs.overRelease < rhs.overRelease;
        }
        if (lhs.count != rhs.count) {
            return lhs.count < rhs.count;
        }
        return lhs.victims < rhs.victims;
    };

    constexpr std::size_t kExactSearchLimit = 18U;
    if (candidates.size() <= kExactSearchLimit) {
        const std::uint64_t subsetCount =
            std::uint64_t{1U} << candidates.size();
        VictimCost best;
        for (std::uint64_t mask = 0U; mask < subsetCount; ++mask) {
            VictimCost candidate =
                evaluateVictimSet(pathLinks, addition, candidates, mask);
            if (candidate.found && (!best.found || costLess(candidate, best))) {
                best = std::move(candidate);
            }
        }
        if (!best.found) {
            return std::nullopt;
        }
        return best.victims;
    }

    // A bounded fallback for unusually large preemption domains.  The common
    // controller case is covered by the exact lexicographic search above.
    std::sort(candidates.begin(), candidates.end(),
              [](const VictimCandidate& lhs, const VictimCandidate& rhs) {
                  if (lhs.holdingPriority != rhs.holdingPriority) {
                      return lhs.holdingPriority > rhs.holdingPriority;
                  }
                  if (lhs.bandwidth != rhs.bandwidth) {
                      return lhs.bandwidth > rhs.bandwidth;
                  }
                  return lhs.key < rhs.key;
              });

    std::set<LspKey> selected;
    for (const VictimCandidate& candidate : candidates) {
        selected.insert(candidate.key);
        if (victimSetFeasible(pathLinks, addition, selected)) {
            break;
        }
    }
    if (!victimSetFeasible(pathLinks, addition, selected)) {
        return std::nullopt;
    }

    bool pruned = true;
    while (pruned) {
        pruned = false;
        for (const LspKey& key : selected) {
            std::set<LspKey> trial = selected;
            trial.erase(key);
            if (victimSetFeasible(pathLinks, addition, trial)) {
                selected = std::move(trial);
                pruned = true;
                break;
            }
        }
    }
    return selected;
}

inline EstablishResult RsvpTeEngine::establish(const PathMessage& path) {
    EstablishResult result;
    result.lsp = LspKey{path.session, path.lspId};

    if (!path.session.ingress.valid() || !path.session.egress.valid() ||
        path.session.ingress == path.session.egress ||
        path.session.tunnelId == 0U) {
        result.error = SetupError::InvalidSession;
        return result;
    }
    if (path.lspId == 0U) {
        result.error = SetupError::InvalidLspId;
        return result;
    }
    if (path.attributes.style != PathStyle::FixedFilter &&
        path.attributes.style != PathStyle::SharedExplicit) {
        result.error = SetupError::InvalidSession;
        return result;
    }
    if (path.attributes.setupPriority >= kPriorityLevels ||
        path.attributes.holdingPriority >= kPriorityLevels) {
        result.error = SetupError::InvalidPriority;
        return result;
    }
    if (lsps_.find(result.lsp) != lsps_.end()) {
        result.error = SetupError::LspAlreadyExists;
        return result;
    }

    for (const auto& existing : lsps_) {
        if (existing.first.session != path.session) {
            continue;
        }
        if (existing.second.attributes.style != path.attributes.style) {
            result.error = SetupError::StyleConflict;
            return result;
        }
        if (path.attributes.style == PathStyle::SharedExplicit &&
            existing.second.attributes.holdingPriority !=
                path.attributes.holdingPriority) {
            result.error = SetupError::PriorityConflict;
            return result;
        }
    }

    const Route route = resolveRoute(path);
    if (!route.found) {
        result.error =
            path.ero.empty() ? SetupError::NoRoute : SetupError::InvalidEro;
        return result;
    }
    result.path = route.links;

    if (!compatibleExistingReservations(path, route)) {
        result.error = SetupError::StyleConflict;
        for (const LinkId linkId : route.links) {
            const Link* link = topology_.findLink(linkId);
            if (link == nullptr) {
                continue;
            }
            const auto groupIt = link->groups().find(path.session);
            if (groupIt != link->groups().end() &&
                groupIt->second.style == path.attributes.style &&
                path.attributes.style == PathStyle::SharedExplicit) {
                result.error = SetupError::PriorityConflict;
            }
        }
        return result;
    }

    const detail::ReservationAddition addition{
        path.session, path.lspId, path.bandwidth,
        path.attributes.holdingPriority, path.attributes.style};

    bool shortage = false;
    for (const LinkId linkId : route.links) {
        const Link* link = topology_.findLink(linkId);
        if (link == nullptr) {
            result.error = SetupError::InternalError;
            return result;
        }
        if (link->projectedUsedBandwidth(7U, {}, &addition) >
            link->capacity()) {
            shortage = true;
            break;
        }
    }

    std::set<LspKey> victims;
    if (shortage) {
        const std::optional<std::set<LspKey>> selected =
            chooseVictims(route.links, addition,
                          path.attributes.setupPriority);
        if (!selected.has_value()) {
            result.error = SetupError::BandwidthUnavailable;
            emit(ControlEventType::ResvErrSentUpstream, result.lsp);
            return result;
        }
        victims = *selected;
    }

    LspState lsp;
    lsp.key = result.lsp;
    lsp.bandwidth = path.bandwidth;
    lsp.attributes = path.attributes;
    lsp.nodes = route.nodes;
    lsp.links = route.links;
    lsp.pathDeadlineMs = deadlineFor(path.refreshPeriodMs,
                                     path.softStateTimeoutMs);
    lsp.resvDeadlineMs = lsp.pathDeadlineMs;

    for (const NodeId node : lsp.nodes) {
        const Label label = allocateLabel(node);
        if (!label.valid()) {
            for (const auto& labelEntry : lsp.labels) {
                releaseLabel(labelEntry.first, labelEntry.second);
            }
            result.error = SetupError::InternalError;
            return result;
        }
        lsp.labels[node] = label;
    }

    for (const LspKey& victim : victims) {
        static_cast<void>(removeLspInternal(victim));

        PreemptionEvent notice;
        notice.victim = victim;
        notice.pathTear = PathTearMessage{victim.session, victim.lspId};
        notice.resvErr = ResvErrorMessage{
            victim.session, victim.lspId, RsvpErrorCode::Preempted};
        result.preemptions.push_back(notice);

        emit(ControlEventType::Preemption, victim);
        emit(ControlEventType::PathTearSentDownstream, victim);
        emit(ControlEventType::ResvErrSentUpstream, victim);
    }

    for (const LinkId linkId : route.links) {
        Link* link = topology_.findLink(linkId);
        if (link == nullptr) {
            for (const auto& labelEntry : lsp.labels) {
                releaseLabel(labelEntry.first, labelEntry.second);
            }
            result.error = SetupError::InternalError;
            return result;
        }
        link->addUserReservation(
            path.session, path.lspId, path.bandwidth,
            path.attributes.setupPriority, path.attributes.holdingPriority,
            path.attributes.style);
    }

    const auto insertResult = lsps_.emplace(result.lsp, std::move(lsp));
    if (!insertResult.second) {
        for (const LinkId linkId : route.links) {
            Link* link = topology_.findLink(linkId);
            if (link != nullptr) {
                link->removeUserReservation(path.session, path.lspId);
            }
        }
        result.error = SetupError::InternalError;
        return result;
    }

    LspState& installed = insertResult.first->second;
    installNormalFib(installed);

    for (std::size_t index = 0U; index < installed.nodes.size(); ++index) {
        result.labels.push_back(installed.labels.at(installed.nodes[index]));
    }

    for (std::size_t index = installed.nodes.size(); index > 1U; --index) {
        const std::size_t nodeIndex = index - 1U;
        const NodeId from = installed.nodes[nodeIndex];
        const NodeId to = installed.nodes[nodeIndex - 1U];
        ResvMessage resv;
        resv.session = installed.key.session;
        resv.lspId = installed.key.lspId;
        resv.bandwidth = installed.bandwidth;
        resv.label = installed.labels.at(from);
        resv.from = from;
        resv.to = to;
        resv.refreshPeriodMs = path.refreshPeriodMs;
        resv.softStateTimeoutMs = path.softStateTimeoutMs;
        resv.style = path.attributes.style;
        result.resvMessages.push_back(resv);
    }

    emit(ControlEventType::PathAccepted, installed.key);
    emit(ControlEventType::ResvSent, installed.key);

    if (installed.attributes.localProtectionDesired) {
        autoInstallProtection(installed, result);
    }

    result.success = true;
    result.error = SetupError::None;
    return result;
}

inline RefreshResult RsvpTeEngine::refreshPath(const PathMessage& path) {
    RefreshResult result;
    const LspKey key{path.session, path.lspId};
    const auto lspIt = lsps_.find(key);
    if (lspIt == lsps_.end()) {
        result.error = RefreshError::NotFound;
        return result;
    }
    if (lspIt->second.bandwidth != path.bandwidth ||
        lspIt->second.attributes.style != path.attributes.style ||
        lspIt->second.attributes.setupPriority !=
            path.attributes.setupPriority ||
        lspIt->second.attributes.holdingPriority !=
            path.attributes.holdingPriority) {
        result.error = RefreshError::SessionMismatch;
        return result;
    }
    lspIt->second.pathDeadlineMs =
        deadlineFor(path.refreshPeriodMs, path.softStateTimeoutMs);
    result.success = true;
    result.error = RefreshError::None;
    return result;
}

inline RefreshResult RsvpTeEngine::refreshResv(const ResvMessage& resv) {
    RefreshResult result;
    const LspKey key{resv.session, resv.lspId};
    const auto lspIt = lsps_.find(key);
    if (lspIt == lsps_.end()) {
        result.error = RefreshError::NotFound;
        return result;
    }
    if (resv.bandwidth != 0U &&
        lspIt->second.bandwidth != resv.bandwidth) {
        result.error = RefreshError::SessionMismatch;
        return result;
    }
    lspIt->second.resvDeadlineMs =
        deadlineFor(resv.refreshPeriodMs, resv.softStateTimeoutMs);
    result.success = true;
    result.error = RefreshError::None;
    return result;
}

inline TeardownResult RsvpTeEngine::tearDownPath(
    const PathTearMessage& tear) {
    TeardownResult result;
    const LspKey key{tear.session, tear.lspId};
    if (lsps_.find(key) == lsps_.end()) {
        result.error = TeardownError::NotFound;
        return result;
    }
    emit(ControlEventType::PathTearReceived, key);
    const RemovalStats stats = removeLspInternal(key);
    result.success = true;
    result.error = TeardownError::None;
    result.releasedBandwidth = stats.releasedBandwidth;
    result.removedFibEntries = stats.removedFibEntries;
    result.removedBypasses = stats.removedBypasses;
    return result;
}

inline TeardownResult RsvpTeEngine::tearDownResv(
    const ResvTearMessage& tear) {
    TeardownResult result;
    const LspKey key{tear.session, tear.lspId};
    if (lsps_.find(key) == lsps_.end()) {
        result.error = TeardownError::NotFound;
        return result;
    }
    emit(ControlEventType::ResvTearReceived, key);
    const RemovalStats stats = removeLspInternal(key);
    result.success = true;
    result.error = TeardownError::None;
    result.releasedBandwidth = stats.releasedBandwidth;
    result.removedFibEntries = stats.removedFibEntries;
    result.removedBypasses = stats.removedBypasses;
    return result;
}

inline TeardownResult RsvpTeEngine::tearDownLsp(const LspKey& key) {
    PathTearMessage tear;
    tear.session = key.session;
    tear.lspId = key.lspId;
    return tearDownPath(tear);
}

inline std::vector<LspKey> RsvpTeEngine::advanceTime(std::uint64_t deltaMs) {
    nowMs_ = saturatingAdd(nowMs_, deltaMs);

    std::vector<LspKey> expired;
    for (const auto& lspEntry : lsps_) {
        if (lspEntry.second.pathDeadlineMs <= nowMs_ ||
            lspEntry.second.resvDeadlineMs <= nowMs_) {
            expired.push_back(lspEntry.first);
        }
    }

    for (const LspKey& key : expired) {
        static_cast<void>(removeLspInternal(key));
        emit(ControlEventType::SoftStateExpired, key);
    }
    return expired;
}

inline std::optional<LspSnapshot> RsvpTeEngine::lsp(
    const LspKey& key) const {
    const auto lspIt = lsps_.find(key);
    if (lspIt == lsps_.end()) {
        return std::nullopt;
    }

    LspSnapshot snapshot;
    snapshot.key = lspIt->second.key;
    snapshot.bandwidth = lspIt->second.bandwidth;
    snapshot.attributes = lspIt->second.attributes;
    snapshot.nodes = lspIt->second.nodes;
    snapshot.links = lspIt->second.links;
    snapshot.labels = lspIt->second.labels;
    snapshot.pathDeadlineMs = lspIt->second.pathDeadlineMs;
    snapshot.resvDeadlineMs = lspIt->second.resvDeadlineMs;
    for (const BypassState& bypass : lspIt->second.bypasses) {
        snapshot.bypasses.push_back(snapshotOf(bypass));
    }
    return snapshot;
}

inline std::vector<LspSnapshot> RsvpTeEngine::activeLsps() const {
    std::vector<LspSnapshot> result;
    result.reserve(lsps_.size());
    for (const auto& lspEntry : lsps_) {
        const std::optional<LspSnapshot> snapshot = lsp(lspEntry.first);
        if (snapshot.has_value()) {
            result.push_back(*snapshot);
        }
    }
    return result;
}

inline std::vector<FibEntry> RsvpTeEngine::fibEntries(NodeId node) const {
    std::vector<FibEntry> result;
    const auto fibIt = fib_.find(node);
    if (fibIt == fib_.end()) {
        return result;
    }
    result.reserve(fibIt->second.size());
    for (const auto& entry : fibIt->second) {
        result.push_back(entry.second);
    }
    return result;
}

inline std::vector<FibEntry> RsvpTeEngine::normalFibEntries(
    NodeId node) const {
    std::vector<FibEntry> result;
    const auto fibIt = fib_.find(node);
    if (fibIt == fib_.end()) {
        return result;
    }
    for (const auto& entry : fibIt->second) {
        if (!entry.second.bypass) {
            result.push_back(entry.second);
        }
    }
    return result;
}

inline std::vector<FibEntry> RsvpTeEngine::bypassFibEntries(
    NodeId node) const {
    std::vector<FibEntry> result;
    const auto fibIt = fib_.find(node);
    if (fibIt == fib_.end()) {
        return result;
    }
    for (const auto& entry : fibIt->second) {
        if (entry.second.bypass) {
            result.push_back(entry.second);
        }
    }
    return result;
}

inline std::optional<FibEntry> RsvpTeEngine::fibEntry(
    NodeId node, Label inLabel) const {
    const auto fibIt = fib_.find(node);
    if (fibIt == fib_.end()) {
        return std::nullopt;
    }
    const auto entryIt = fibIt->second.find(inLabel.value);
    if (entryIt == fibIt->second.end()) {
        return std::nullopt;
    }
    return entryIt->second;
}

inline std::optional<FibEntry> RsvpTeEngine::normalFibEntry(
    NodeId node, Label inLabel) const {
    return fibEntry(node, inLabel);
}

inline std::vector<FrrEntry> RsvpTeEngine::frrEntries(NodeId node) const {
    const auto frrIt = frr_.find(node);
    if (frrIt == frr_.end()) {
        return {};
    }
    return frrIt->second;
}

inline std::optional<FrrEntry> RsvpTeEngine::lookupFrr(
    NodeId node, Label inLabel, const std::set<LinkId>& failedLinks,
    const std::set<NodeId>& failedNodes) const {
    const auto frrIt = frr_.find(node);
    if (frrIt == frr_.end()) {
        return std::nullopt;
    }

    for (const FrrEntry& entry : frrIt->second) {
        if (entry.inLabel != inLabel || !entry.protectedNode.valid()) {
            continue;
        }
        if (failedNodes.find(entry.protectedNode) != failedNodes.end()) {
            return entry;
        }
    }

    for (const FrrEntry& entry : frrIt->second) {
        if (entry.inLabel != inLabel) {
            continue;
        }
        if (failedLinks.find(entry.protectedLink) != failedLinks.end()) {
            return entry;
        }
    }
    return std::nullopt;
}

inline BypassSnapshot RsvpTeEngine::snapshotOf(
    const BypassState& bypass) const {
    BypassSnapshot snapshot;
    snapshot.protectedLink = bypass.protectedLink;
    snapshot.protectedNode = bypass.protectedNode;
    snapshot.mergePoint = bypass.mergePoint;
    snapshot.nodes = bypass.nodes;
    snapshot.links = bypass.links;
    snapshot.bandwidth = bypass.bandwidth;
    snapshot.plrStack = bypass.plrStack;
    return snapshot;
}

inline BypassResult RsvpTeEngine::installFacilityBypass(
    const LspKey& lspKey, LinkId protectedLink, ProtectionType type) {
    const auto lspIt = lsps_.find(lspKey);
    if (lspIt == lsps_.end()) {
        BypassResult result;
        result.error = BypassError::LspNotFound;
        return result;
    }
    return addBypass(lspIt->second, protectedLink, type);
}

inline BypassResult RsvpTeEngine::installNodeProtection(
    const LspKey& lspKey, NodeId protectedNode) {
    BypassResult result;
    const auto lspIt = lsps_.find(lspKey);
    if (lspIt == lsps_.end()) {
        result.error = BypassError::LspNotFound;
        return result;
    }
    const LspState& state = lspIt->second;
    if (!state.nodes.empty() && state.nodes.back() == protectedNode) {
        result.error = BypassError::NoMergePoint;
        return result;
    }
    for (std::size_t index = 1U; index + 1U < state.nodes.size(); ++index) {
        if (state.nodes[index] == protectedNode) {
            return addBypass(lspIt->second, state.links[index - 1U],
                             ProtectionType::Node);
        }
    }
    result.error = BypassError::NodeNotOnPath;
    return result;
}

inline BypassResult RsvpTeEngine::addBypass(
    LspState& lsp, LinkId protectedLink, ProtectionType type) {
    BypassResult result;

    std::size_t protectedIndex = lsp.links.size();
    for (std::size_t index = 0U; index < lsp.links.size(); ++index) {
        if (lsp.links[index] == protectedLink) {
            protectedIndex = index;
            break;
        }
    }
    if (protectedIndex == lsp.links.size()) {
        result.error = BypassError::LinkNotOnPath;
        return result;
    }

    const NodeId plr = lsp.nodes[protectedIndex];
    std::set<LinkId> forbiddenLinks;
    forbiddenLinks.insert(protectedLink);
    std::set<NodeId> forbiddenNodes;

    NodeId protectedNode;
    NodeId mergePoint;
    if (type == ProtectionType::Node) {
        if (protectedIndex + 2U >= lsp.nodes.size()) {
            result.error = BypassError::NoMergePoint;
            return result;
        }
        protectedNode = lsp.nodes[protectedIndex + 1U];
        mergePoint = lsp.nodes[protectedIndex + 2U];
        forbiddenNodes.insert(protectedNode);
    } else {
        if (protectedIndex + 2U < lsp.nodes.size()) {
            mergePoint = lsp.nodes[protectedIndex + 2U];
        } else {
            mergePoint = lsp.nodes[protectedIndex + 1U];
        }
    }

    if (mergePoint == plr) {
        result.error = BypassError::NoMergePoint;
        return result;
    }

    for (const BypassState& existing : lsp.bypasses) {
        const bool sameKind =
            type == ProtectionType::Node
                ? existing.protectedNode == protectedNode
                : !existing.protectedNode.valid();
        if (existing.protectedLink == protectedLink && sameKind) {
            result.error = BypassError::AlreadyExists;
            return result;
        }
    }

    const Route route = topology_.shortestPath(
        plr, mergePoint, forbiddenLinks, forbiddenNodes, lsp.bandwidth);
    if (!route.found || route.links.empty()) {
        const Route physical = topology_.shortestPath(
            plr, mergePoint, forbiddenLinks, forbiddenNodes, 0U);
        result.error = physical.found ? BypassError::BandwidthUnavailable
                                      : BypassError::NoBypassRoute;
        return result;
    }

    for (const LinkId linkId : route.links) {
        const Link* link = topology_.findLink(linkId);
        if (link == nullptr ||
            lsp.bandwidth >
                link->capacity() -
                    std::min(link->capacity(), link->usedBandwidth())) {
            result.error = BypassError::BandwidthUnavailable;
            return result;
        }
    }

    const auto innerIt = lsp.labels.find(mergePoint);
    if (innerIt == lsp.labels.end()) {
        result.error = BypassError::InternalError;
        return result;
    }

    BypassState bypass;
    bypass.reservationId = nextBypassReservationId_;
    bypass.protectedLink = protectedLink;
    bypass.protectedNode = protectedNode;
    bypass.mergePoint = mergePoint;
    bypass.nodes = route.nodes;
    bypass.links = route.links;
    bypass.bandwidth = lsp.bandwidth;

    for (const NodeId node : bypass.nodes) {
        const Label label = allocateLabel(node);
        if (!label.valid()) {
            for (const auto& labelEntry : bypass.labels) {
                releaseLabel(labelEntry.first, labelEntry.second);
            }
            result.error = BypassError::InternalError;
            return result;
        }
        bypass.labels[node] = label;
    }

    for (const LinkId linkId : bypass.links) {
        Link* link = topology_.findLink(linkId);
        if (link != nullptr) {
            link->addBypassReservation(
                bypass.reservationId, bypass.bandwidth,
                lsp.attributes.holdingPriority);
        }
    }
    ++nextBypassReservationId_;

    for (std::size_t index = 0U; index < bypass.nodes.size(); ++index) {
        const NodeId node = bypass.nodes[index];
        const auto inLabel = bypass.labels.find(node);
        if (inLabel == bypass.labels.end()) {
            continue;
        }
        FibEntry entry;
        entry.inLabel = inLabel->second;
        entry.owner = lsp.key;
        entry.bypass = true;
        if (index + 1U < bypass.nodes.size()) {
            const auto outLabel =
                bypass.labels.find(bypass.nodes[index + 1U]);
            if (outLabel == bypass.labels.end() ||
                index >= bypass.links.size()) {
                continue;
            }
            entry.action = FibAction::Swap;
            entry.outLabel = outLabel->second;
            entry.outLink = bypass.links[index];
            entry.nextHop = bypass.nodes[index + 1U];
        } else {
            entry.action = FibAction::PopOuter;
            entry.outLabel = Label::implicitNull();
        }
        fib_[node][entry.inLabel.value] = entry;
    }

    if (bypass.nodes.size() < 2U) {
        result.error = BypassError::NoBypassRoute;
        return result;
    }

    FrrEntry frr;
    frr.inLabel = lsp.labels.at(plr);
    frr.protectedLink = protectedLink;
    frr.protectedNode = protectedNode;
    frr.mergePoint = mergePoint;
    frr.outLink = bypass.links.front();
    frr.outStack.push_back(bypass.labels.at(bypass.nodes[1U]));
    frr.outStack.push_back(innerIt->second);
    frr.owner = lsp.key;
    frr_[plr].push_back(frr);
    bypass.plrStack = frr.outStack;

    result.success = true;
    result.error = BypassError::None;
    result.mergePoint = mergePoint;
    result.path = bypass.links;
    result.plrStack = frr.outStack;
    lsp.bypasses.push_back(std::move(bypass));
    emit(ControlEventType::BypassInstalled, lsp.key, protectedLink);
    return result;
}

inline void RsvpTeEngine::autoInstallProtection(
    LspState& lsp, EstablishResult& result) {
    for (std::size_t index = 0U; index < lsp.links.size(); ++index) {
        const ProtectionType type =
            (lsp.attributes.nodeProtectionDesired &&
             index + 2U < lsp.nodes.size())
                ? ProtectionType::Node
                : ProtectionType::Link;
        const BypassResult bypass =
            addBypass(lsp, lsp.links[index], type);
        if (bypass.success) {
            BypassSnapshot snapshot;
            snapshot.protectedLink = lsp.links[index];
            snapshot.protectedNode =
                type == ProtectionType::Node ? lsp.nodes[index + 1U]
                                             : NodeId{};
            snapshot.mergePoint = bypass.mergePoint;
            snapshot.bandwidth = lsp.bandwidth;
            if (!lsp.bypasses.empty()) {
                const BypassState& installed = lsp.bypasses.back();
                snapshot.nodes = installed.nodes;
                snapshot.links = installed.links;
                snapshot.plrStack = installed.plrStack;
            }
            result.bypasses.push_back(std::move(snapshot));
        }
    }
}

inline bool RsvpTeEngine::consistencyCheck() const {
    if (!topology_.bandwidthInvariantsHold()) {
        return false;
    }

    std::set<std::uint64_t> expectedBypassReservations;
    for (const auto& lspEntry : lsps_) {
        const LspState& state = lspEntry.second;
        if (state.nodes.size() != state.links.size() + 1U ||
            state.nodes.empty() || state.labels.size() != state.nodes.size()) {
            return false;
        }
        for (std::size_t index = 0U; index < state.links.size(); ++index) {
            const Link* link = topology_.findLink(state.links[index]);
            if (link == nullptr || link->from() != state.nodes[index] ||
                link->to() != state.nodes[index + 1U]) {
                return false;
            }
            const auto groupIt = link->groups().find(state.key.session);
            if (groupIt == link->groups().end() ||
                groupIt->second.lsps.find(state.key.lspId) ==
                    groupIt->second.lsps.end()) {
                return false;
            }
        }
        for (const auto& labelEntry : state.labels) {
            if (!labelEntry.second.valid()) {
                return false;
            }
        }
        for (const BypassState& bypass : state.bypasses) {
            if (bypass.nodes.size() != bypass.links.size() + 1U) {
                return false;
            }
            expectedBypassReservations.insert(bypass.reservationId);
            for (const LinkId linkId : bypass.links) {
                const Link* link = topology_.findLink(linkId);
                if (link == nullptr ||
                    link->bypassReservations_.find(bypass.reservationId) ==
                        link->bypassReservations_.end()) {
                    return false;
                }
            }
        }
    }

    for (const LinkSnapshot& snapshot : topology_.linkSnapshots()) {
        const Link* link = topology_.findLink(snapshot.id);
        if (link == nullptr) {
            return false;
        }
        for (const auto& groupEntry : link->groups()) {
            for (const auto& reservation : groupEntry.second.lsps) {
                const auto lspIt =
                    lsps_.find(LspKey{groupEntry.first, reservation.first});
                if (lspIt == lsps_.end() ||
                    std::find(lspIt->second.links.begin(),
                              lspIt->second.links.end(),
                              snapshot.id) == lspIt->second.links.end()) {
                    return false;
                }
            }
        }
        for (const auto& reservation : link->bypassReservations_) {
            if (expectedBypassReservations.find(reservation.first) ==
                expectedBypassReservations.end()) {
                return false;
            }
        }
    }

    for (const auto& nodeEntry : fib_) {
        for (const auto& entry : nodeEntry.second) {
            if (lsps_.find(entry.second.owner) == lsps_.end()) {
                return false;
            }
        }
    }
    for (const auto& nodeEntry : frr_) {
        for (const FrrEntry& entry : nodeEntry.second) {
            if (lsps_.find(entry.owner) == lsps_.end()) {
                return false;
            }
        }
    }
    return true;
}

enum class SimulationStatus : std::uint8_t {
    Ready,
    Delivered,
    Dropped
};

enum class DropReason : std::uint8_t {
    None,
    InvalidStart,
    EmptyStack,
    NoFibEntry,
    FailedNextHop,
    MissingLink,
    StepLimit
};

struct SimulationTraceStep {
    NodeId node{};
    Label incoming{};
    FibAction action{FibAction::Swap};
    bool usedFrr{false};
    LinkId outLink{};
    std::vector<Label> stackAfter{};
};

class PacketSimulator {
public:
    explicit PacketSimulator(const RsvpTeEngine& engine) : engine_(&engine) {}

    bool start(const LspKey& key) {
        const std::optional<LspSnapshot> lsp = engine_->lsp(key);
        if (!lsp.has_value()) {
            status_ = SimulationStatus::Dropped;
            reason_ = DropReason::InvalidStart;
            return false;
        }
        const auto label = lsp->labels.find(lsp->key.session.ingress);
        if (label == lsp->labels.end()) {
            status_ = SimulationStatus::Dropped;
            reason_ = DropReason::InvalidStart;
            return false;
        }
        current_ = lsp->key.session.ingress;
        destination_ = lsp->key.session.egress;
        stack_.clear();
        stack_.push_back(label->second);
        trace_.clear();
        status_ = SimulationStatus::Ready;
        reason_ = DropReason::None;
        return true;
    }

    bool startAt(NodeId node, Label label, NodeId destination) {
        if (!node.valid() || !destination.valid() || !label.valid() ||
            engine_->fibEntry(node, label) == std::nullopt) {
            status_ = SimulationStatus::Dropped;
            reason_ = DropReason::InvalidStart;
            return false;
        }
        current_ = node;
        destination_ = destination;
        stack_.clear();
        stack_.push_back(label);
        trace_.clear();
        status_ = SimulationStatus::Ready;
        reason_ = DropReason::None;
        return true;
    }

    void failLink(LinkId link) { failedLinks_.insert(link); }
    void failNode(NodeId node) { failedNodes_.insert(node); }
    void clearFailures() {
        failedLinks_.clear();
        failedNodes_.clear();
    }

    [[nodiscard]] bool step() {
        if (status_ != SimulationStatus::Ready) {
            return false;
        }
        if (failedNodes_.find(current_) != failedNodes_.end()) {
            status_ = SimulationStatus::Dropped;
            reason_ = DropReason::FailedNextHop;
            return false;
        }
        if (stack_.empty()) {
            if (current_ == destination_) {
                status_ = SimulationStatus::Delivered;
            } else {
                status_ = SimulationStatus::Dropped;
                reason_ = DropReason::EmptyStack;
            }
            return false;
        }

        const Label incoming = stack_.front();
        const std::optional<FibEntry> entry =
            engine_->fibEntry(current_, incoming);
        if (!entry.has_value()) {
            status_ = SimulationStatus::Dropped;
            reason_ = DropReason::NoFibEntry;
            return false;
        }

        bool normalFailed = false;
        const Link* normalLink = nullptr;
        if (entry->outLink.valid()) {
            normalLink = engine_->topology().findLink(entry->outLink);
            if (normalLink == nullptr) {
                status_ = SimulationStatus::Dropped;
                reason_ = DropReason::MissingLink;
                return false;
            }
            normalFailed =
                failedLinks_.find(entry->outLink) != failedLinks_.end() ||
                failedNodes_.find(entry->nextHop) != failedNodes_.end() ||
                failedNodes_.find(normalLink->to()) != failedNodes_.end();
        }

        if (normalFailed) {
            const std::optional<FrrEntry> frr = engine_->lookupFrr(
                current_, incoming, failedLinks_, failedNodes_);
            if (!frr.has_value()) {
                status_ = SimulationStatus::Dropped;
                reason_ = DropReason::FailedNextHop;
                return false;
            }
            const Link* bypassLink =
                engine_->topology().findLink(frr->outLink);
            if (bypassLink == nullptr) {
                status_ = SimulationStatus::Dropped;
                reason_ = DropReason::MissingLink;
                return false;
            }
            if (failedLinks_.find(frr->outLink) != failedLinks_.end() ||
                failedNodes_.find(bypassLink->to()) != failedNodes_.end()) {
                status_ = SimulationStatus::Dropped;
                reason_ = DropReason::FailedNextHop;
                return false;
            }

            stack_.erase(stack_.begin());
            stack_.insert(stack_.begin(), frr->outStack.begin(),
                          frr->outStack.end());
            current_ = bypassLink->to();

            SimulationTraceStep trace;
            trace.node = normalLink->from();
            trace.incoming = incoming;
            trace.action = FibAction::Swap;
            trace.usedFrr = true;
            trace.outLink = frr->outLink;
            trace.stackAfter = stack_;
            trace_.push_back(std::move(trace));
            return true;
        }

        switch (entry->action) {
            case FibAction::Swap: {
                if (normalLink == nullptr) {
                    status_ = SimulationStatus::Dropped;
                    reason_ = DropReason::MissingLink;
                    return false;
                }
                stack_.front() = entry->outLabel;
                current_ = normalLink->to();
                SimulationTraceStep trace;
                trace.node = normalLink->from();
                trace.incoming = incoming;
                trace.action = FibAction::Swap;
                trace.outLink = entry->outLink;
                trace.stackAfter = stack_;
                trace_.push_back(std::move(trace));
                return true;
            }
            case FibAction::PopOuter: {
                stack_.erase(stack_.begin());
                SimulationTraceStep trace;
                trace.node = current_;
                trace.incoming = incoming;
                trace.action = FibAction::PopOuter;
                trace.stackAfter = stack_;
                trace_.push_back(std::move(trace));
                if (stack_.empty()) {
                    status_ = SimulationStatus::Dropped;
                    reason_ = DropReason::EmptyStack;
                    return false;
                }
                return true;
            }
            case FibAction::Pop: {
                stack_.erase(stack_.begin());
                SimulationTraceStep trace;
                trace.node = current_;
                trace.incoming = incoming;
                trace.action = FibAction::Pop;
                trace.stackAfter = stack_;
                trace_.push_back(std::move(trace));
                if (stack_.empty()) {
                    if (current_ == destination_) {
                        status_ = SimulationStatus::Delivered;
                    } else {
                        status_ = SimulationStatus::Dropped;
                        reason_ = DropReason::EmptyStack;
                    }
                }
                return true;
            }
        }
        status_ = SimulationStatus::Dropped;
        reason_ = DropReason::NoFibEntry;
        return false;
    }

    [[nodiscard]] bool run(std::size_t maxSteps = 128U) {
        for (std::size_t stepCount = 0U; stepCount < maxSteps; ++stepCount) {
            if (status_ == SimulationStatus::Delivered ||
                status_ == SimulationStatus::Dropped) {
                break;
            }
            if (!step()) {
                break;
            }
        }
        if (status_ == SimulationStatus::Ready) {
            status_ = SimulationStatus::Dropped;
            reason_ = DropReason::StepLimit;
        }
        return status_ == SimulationStatus::Delivered;
    }

    [[nodiscard]] SimulationStatus status() const noexcept { return status_; }
    [[nodiscard]] DropReason dropReason() const noexcept { return reason_; }
    [[nodiscard]] NodeId currentNode() const noexcept { return current_; }
    [[nodiscard]] const std::vector<Label>& labelStack() const noexcept {
        return stack_;
    }
    [[nodiscard]] const std::vector<SimulationTraceStep>& trace() const noexcept {
        return trace_;
    }

private:
    const RsvpTeEngine* engine_{nullptr};
    NodeId current_{};
    NodeId destination_{};
    std::vector<Label> stack_{};
    std::set<LinkId> failedLinks_{};
    std::set<NodeId> failedNodes_{};
    std::vector<SimulationTraceStep> trace_{};
    SimulationStatus status_{SimulationStatus::Ready};
    DropReason reason_{DropReason::None};
};

}  // namespace rsvp
}  // namespace mpls

#endif  // MPLS_RSVP_TE_HPP
