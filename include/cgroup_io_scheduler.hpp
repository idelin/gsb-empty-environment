#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cgroup_io {

using NodeId = std::uint64_t;
using Nanoseconds = std::int64_t;

inline constexpr NodeId kInvalidNode = 0;
inline constexpr std::uint32_t kMinWeight = 1;
inline constexpr std::uint32_t kMaxWeight = 10000;
inline constexpr std::uint32_t kDefaultWeight = 100;
inline constexpr Nanoseconds kNeverTime =
    std::numeric_limits<Nanoseconds>::max();
inline constexpr Nanoseconds kDefaultBurstWindow = 1'000'000'000LL;
inline constexpr std::size_t kResourceCount = 4;
inline constexpr long double kLocalStreamWeight = 1.0L;

enum class IoResource : std::uint8_t {
    ReadBps = 0,
    WriteBps = 1,
    ReadIops = 2,
    WriteIops = 3
};

inline constexpr std::array<IoResource, kResourceCount> kAllResources = {
    IoResource::ReadBps,
    IoResource::WriteBps,
    IoResource::ReadIops,
    IoResource::WriteIops
};

enum class IoOp : std::uint8_t { Read = 0, Write = 1 };

enum class CostMetric : std::uint8_t { Bytes = 0, Iops = 1 };

struct IoLimits {
    std::optional<std::uint64_t> rbps;
    std::optional<std::uint64_t> wbps;
    std::optional<std::uint64_t> riops;
    std::optional<std::uint64_t> wiops;

    [[nodiscard]] std::optional<std::uint64_t> get(
        IoResource resource) const noexcept {
        switch (resource) {
            case IoResource::ReadBps:
                return rbps;
            case IoResource::WriteBps:
                return wbps;
            case IoResource::ReadIops:
                return riops;
            case IoResource::WriteIops:
                return wiops;
        }
        return std::nullopt;
    }

    void set(IoResource resource, std::optional<std::uint64_t> value) noexcept {
        switch (resource) {
            case IoResource::ReadBps:
                rbps = value;
                return;
            case IoResource::WriteBps:
                wbps = value;
                return;
            case IoResource::ReadIops:
                riops = value;
                return;
            case IoResource::WriteIops:
                wiops = value;
                return;
        }
    }

    [[nodiscard]] bool empty() const noexcept {
        return !rbps.has_value() && !wbps.has_value() &&
               !riops.has_value() && !wiops.has_value();
    }
};

struct IoRates {
    double rbps = 0.0;
    double wbps = 0.0;
    double riops = 0.0;
    double wiops = 0.0;

    double& operator[](IoResource resource) noexcept {
        switch (resource) {
            case IoResource::ReadBps:
                return rbps;
            case IoResource::WriteBps:
                return wbps;
            case IoResource::ReadIops:
                return riops;
            case IoResource::WriteIops:
                return wiops;
        }
        return rbps;
    }

    double operator[](IoResource resource) const noexcept {
        switch (resource) {
            case IoResource::ReadBps:
                return rbps;
            case IoResource::WriteBps:
                return wbps;
            case IoResource::ReadIops:
                return riops;
            case IoResource::WriteIops:
                return wiops;
        }
        return rbps;
    }

    [[nodiscard]] bool anyPositive() const noexcept {
        return rbps > 0.0 || wbps > 0.0 || riops > 0.0 || wiops > 0.0;
    }
};

struct IoRequest {
    std::uint64_t id = 0;
    IoOp op = IoOp::Read;
    std::uint64_t bytes = 0;
    std::uint64_t iops = 1;
};

struct Dispatch {
    NodeId node = kInvalidNode;
    IoRequest request;
    Nanoseconds enqueued_at = 0;
    Nanoseconds admitted_at = 0;
    double virtual_finish = 0.0;
    std::uint64_t sequence = 0;

    [[nodiscard]] Nanoseconds queue_delay() const noexcept {
        return admitted_at >= enqueued_at ? admitted_at - enqueued_at : 0;
    }
};

struct AllocationResult {
    std::map<NodeId, IoRates> by_node;
    IoRates unused;
    bool fully_utilized = false;

    [[nodiscard]] double share(NodeId node, IoResource resource) const {
        const auto it = by_node.find(node);
        if (it == by_node.end()) {
            return 0.0;
        }
        return it->second[resource];
    }
};

struct SchedulerConfig {
    CostMetric cost_metric = CostMetric::Bytes;
    Nanoseconds burst_window = kDefaultBurstWindow;
    double max_lag_credit = 0.0;
};

class HierarchicalIoScheduler {
public:
    explicit HierarchicalIoScheduler(SchedulerConfig config = SchedulerConfig())
        : config_(config) {
        validateConfig(config_);
        nodes_.push_back(std::make_unique<Node>());
        Node& root = *nodes_.front();
        root.id = root_;
    }

    ~HierarchicalIoScheduler() = default;
    HierarchicalIoScheduler(const HierarchicalIoScheduler&) = delete;
    HierarchicalIoScheduler& operator=(const HierarchicalIoScheduler&) = delete;
    HierarchicalIoScheduler(HierarchicalIoScheduler&&) noexcept = default;
    HierarchicalIoScheduler& operator=(HierarchicalIoScheduler&&) noexcept =
        default;

    [[nodiscard]] NodeId root() const noexcept { return root_; }
    [[nodiscard]] Nanoseconds now() const noexcept { return now_; }

    [[nodiscard]] bool contains(NodeId id) const noexcept {
        return node(id) != nullptr;
    }

    NodeId addChild(NodeId parent_id,
                    std::uint32_t weight = kDefaultWeight) {
        static_cast<void>(requireNode(parent_id));
        if (weight < kMinWeight || weight > kMaxWeight) {
            throw std::invalid_argument("io.weight must be in [1, 10000]");
        }

        const NodeId id = static_cast<NodeId>(nodes_.size() + 1U);
        nodes_.push_back(std::make_unique<Node>());
        Node& child = *nodes_.back();
        child.id = id;
        child.parent = parent_id;
        child.weight = weight;

        Node& parent = *node(parent_id);
        parent.children.push_back(id);
        return id;
    }

    bool removeSubtree(NodeId id) {
        if (id == root_) {
            return false;
        }
        Node* target = node(id);
        if (target == nullptr) {
            return false;
        }

        std::vector<NodeId> victims;
        victims.reserve(16U);
        std::vector<NodeId> stack;
        stack.push_back(id);
        std::size_t removed_requests = 0U;
        while (!stack.empty()) {
            const NodeId current = stack.back();
            stack.pop_back();
            Node* current_node = node(current);
            if (current_node == nullptr) {
                continue;
            }
            victims.push_back(current);
            removed_requests += current_node->self_pending;
            for (const NodeId child : current_node->children) {
                stack.push_back(child);
            }
        }

        const NodeId parent_id = target->parent;
        Node& parent = *node(parent_id);
        const auto position =
            std::find(parent.children.begin(), parent.children.end(), id);
        if (position != parent.children.end()) {
            parent.children.erase(position);
        }

        for (NodeId ancestor = parent_id; ancestor != kInvalidNode;) {
            Node& current = *node(ancestor);
            current.subtree_pending =
                current.subtree_pending >= removed_requests
                    ? current.subtree_pending - removed_requests
                    : 0U;
            ancestor = current.parent;
        }

        for (const NodeId victim : victims) {
            if (victim != root_) {
                nodes_[static_cast<std::size_t>(victim - 1U)].reset();
            }
        }
        refreshLimitFlags(parent_id);
        return true;
    }

    bool removeNode(NodeId id) {
        Node* target = node(id);
        if (target == nullptr || !target->children.empty()) {
            return false;
        }
        return removeSubtree(id);
    }

    [[nodiscard]] NodeId parentOf(NodeId id) const {
        return requireNode(id).parent;
    }

    [[nodiscard]] const std::vector<NodeId>& childrenOf(NodeId id) const {
        return requireNode(id).children;
    }

    [[nodiscard]] std::uint32_t weightOf(NodeId id) const {
        return requireNode(id).weight;
    }

    bool setWeight(NodeId id, std::uint32_t weight) {
        Node* target = node(id);
        if (target == nullptr) {
            return false;
        }
        if (weight < kMinWeight || weight > kMaxWeight) {
            throw std::invalid_argument("io.weight must be in [1, 10000]");
        }
        target->weight = weight;
        return true;
    }

    [[nodiscard]] std::optional<IoLimits> limitsOf(NodeId id) const {
        const Node* target = node(id);
        if (target == nullptr) {
            return std::nullopt;
        }
        return target->limits;
    }

    bool setLimits(NodeId id, IoLimits limits) {
        Node* target = node(id);
        if (target == nullptr) {
            return false;
        }
        target->limits = limits;
        for (const IoResource resource : kAllResources) {
            const std::size_t index = static_cast<std::size_t>(resource);
            target->buckets[index].configure(
                limits.get(resource), config_.burst_window, now_, true);
        }
        refreshLimitFlags(id);
        return true;
    }

    bool setLimit(NodeId id, IoResource resource,
                  std::optional<std::uint64_t> value) {
        Node* target = node(id);
        if (target == nullptr) {
            return false;
        }
        target->limits.set(resource, value);
        const std::size_t index = static_cast<std::size_t>(resource);
        target->buckets[index].configure(
            value, config_.burst_window, now_, true);
        refreshLimitFlags(id);
        return true;
    }

    [[nodiscard]] std::size_t pending() const noexcept {
        const Node* root_node = node(root_);
        return root_node == nullptr ? 0U : root_node->subtree_pending;
    }

    [[nodiscard]] std::size_t pendingAt(NodeId id) const {
        return requireNode(id).subtree_pending;
    }

    [[nodiscard]] bool isActive(NodeId id) const noexcept {
        const Node* target = node(id);
        return target != nullptr && target->subtree_pending > 0U;
    }

    [[nodiscard]] std::size_t nodeCount() const noexcept {
        std::size_t count = 0U;
        for (const auto& item : nodes_) {
            if (item != nullptr) {
                ++count;
            }
        }
        return count;
    }

    bool enqueue(NodeId id, IoRequest request) {
        Node* target = node(id);
        if (target == nullptr) {
            return false;
        }
        ++sequence_;
        target->queue.push_back(
            QueuedRequest{request, now_, sequence_});
        if (target->self_pending == 0U) {
            target->local_fresh = true;
        }
        ++target->self_pending;
        for (NodeId current = id; current != kInvalidNode;) {
            Node& item = *node(current);
            if (item.subtree_pending == 0U) {
                item.fresh = true;
            }
            ++item.subtree_pending;
            current = item.parent;
        }
        return true;
    }

    std::optional<Dispatch> tryDispatch(Nanoseconds now) {
        if (now > now_) {
            now_ = now;
        }
        now = now_;

        if (pending() == 0U) {
            return std::nullopt;
        }

        Candidate candidate;
        if (!selectWithin(root_, node(root_)->vtime, now, candidate)) {
            return std::nullopt;
        }
        if (!consumeRequest(candidate.request_node, candidate.request, now)) {
            return std::nullopt;
        }

        commitCandidate(candidate);

        Node& request_node = *node(candidate.request_node);
        const QueuedRequest queued = std::move(request_node.queue.front());
        request_node.queue.pop_front();
        if (request_node.self_pending > 0U) {
            --request_node.self_pending;
        }
        for (NodeId current = candidate.request_node;
             current != kInvalidNode;) {
            Node& item = *node(current);
            if (item.subtree_pending > 0U) {
                --item.subtree_pending;
            }
            current = item.parent;
        }

        Dispatch result;
        result.node = candidate.request_node;
        result.request = queued.request;
        result.enqueued_at = queued.enqueued_at;
        result.admitted_at = now;
        result.sequence = queued.sequence;
        if (!candidate.levels.empty()) {
            result.virtual_finish =
                static_cast<double>(candidate.levels.back().finish);
        }
        return result;
    }

    std::optional<Dispatch> dispatchNext() {
        while (pending() > 0U) {
            const Nanoseconds eligible = computeNextEligible(now_);
            if (eligible == kNeverTime) {
                return std::nullopt;
            }
            if (eligible > now_) {
                now_ = eligible;
            }
            std::optional<Dispatch> result = tryDispatch(now_);
            if (result.has_value()) {
                return result;
            }
            if (now_ >= kNeverTime - 1) {
                return std::nullopt;
            }
            ++now_;
        }
        return std::nullopt;
    }

    [[nodiscard]] Nanoseconds nextEligibleTime() {
        if (pending() == 0U) {
            return kNeverTime;
        }
        const Nanoseconds eligible = computeNextEligible(now_);
        if (eligible < now_) {
            return now_;
        }
        return eligible;
    }

    std::vector<Dispatch> runUntil(
        Nanoseconds deadline,
        std::size_t max_dispatches =
            std::numeric_limits<std::size_t>::max()) {
        std::vector<Dispatch> result;
        while (result.size() < max_dispatches && pending() > 0U) {
            const Nanoseconds eligible = computeNextEligible(now_);
            if (eligible == kNeverTime || eligible > deadline) {
                break;
            }
            std::optional<Dispatch> dispatch = dispatchNext();
            if (!dispatch.has_value()) {
                break;
            }
            if (dispatch->admitted_at > deadline) {
                break;
            }
            result.push_back(std::move(*dispatch));
        }
        return result;
    }

    void setCostMetric(CostMetric metric) noexcept {
        config_.cost_metric = metric;
    }

    [[nodiscard]] CostMetric costMetric() const noexcept {
        return config_.cost_metric;
    }

    void setBurstWindow(Nanoseconds window) {
        if (window <= 0) {
            throw std::invalid_argument("burst window must be positive");
        }
        config_.burst_window = window;
        for (const auto& item : nodes_) {
            if (item == nullptr) {
                continue;
            }
            for (const IoResource resource : kAllResources) {
                const std::size_t index = static_cast<std::size_t>(resource);
                item->buckets[index].reconfigureBurst(window, now_);
            }
        }
        for (const IoResource resource : kAllResources) {
            const std::size_t index = static_cast<std::size_t>(resource);
            device_buckets_[index].reconfigureBurst(window, now_);
        }
    }

    [[nodiscard]] Nanoseconds burstWindow() const noexcept {
        return config_.burst_window;
    }

    void setMaxLagCredit(double tags) {
        if (!std::isfinite(tags) || tags < 0.0) {
            throw std::invalid_argument(
                "max lag credit must be finite and non-negative");
        }
        config_.max_lag_credit = tags;
    }

    [[nodiscard]] double maxLagCredit() const noexcept {
        return config_.max_lag_credit;
    }

    void setDeviceLimits(IoLimits limits) {
        device_limits_ = limits;
        for (const IoResource resource : kAllResources) {
            const std::size_t index = static_cast<std::size_t>(resource);
            device_buckets_[index].configure(
                limits.get(resource), config_.burst_window, now_, true);
        }
    }

    void clearDeviceLimits() {
        setDeviceLimits(IoLimits{});
    }

    [[nodiscard]] IoLimits deviceLimits() const noexcept {
        return device_limits_;
    }

    [[nodiscard]] double virtualTimeOf(NodeId id) const {
        return static_cast<double>(requireNode(id).vtime);
    }

    [[nodiscard]] double localVirtualTimeOf(NodeId id) const {
        return static_cast<double>(requireNode(id).local_vtime);
    }

    [[nodiscard]] AllocationResult computeAllocation(
        const IoRates& capacity,
        const std::map<NodeId, IoRates>& demand) const {
        validateRates(capacity, "capacity");
        for (const auto& item : demand) {
            if (!contains(item.first)) {
                throw std::out_of_range("demand references unknown cgroup");
            }
            validateRates(item.second, "demand");
        }

        AllocationResult result;
        for (const IoResource resource : kAllResources) {
            const long double available =
                static_cast<long double>(capacity[resource]);
            if (available <= 0.0L) {
                continue;
            }
            const long double infinity =
                std::numeric_limits<long double>::infinity();
            static_cast<void>(allocateFor(root_, resource, available, infinity,
                                          demand, result));
        }

        result.fully_utilized = true;
        for (const IoResource resource : kAllResources) {
            const double available = capacity[resource];
            const double used = result.share(root_, resource);
            const double tolerance =
                std::max(1.0, std::fabs(available)) * 1.0e-12;
            if (available > used + tolerance) {
                result.unused[resource] = available - used;
                result.fully_utilized = false;
            } else {
                result.unused[resource] = 0.0;
            }
        }
        return result;
    }

private:
    struct QueuedRequest {
        IoRequest request;
        Nanoseconds enqueued_at = 0;
        std::uint64_t sequence = 0;
    };

    struct TokenBucket {
        bool enabled = false;
        std::uint64_t rate = 0;
        long double configured_capacity = 0.0L;
        long double capacity = 0.0L;
        long double tokens = 0.0L;
        Nanoseconds last_refill = 0;

        void configure(std::optional<std::uint64_t> new_rate,
                       Nanoseconds burst_window, Nanoseconds now,
                       bool fill) {
            if (!new_rate.has_value()) {
                enabled = false;
                rate = 0;
                configured_capacity = 0.0L;
                capacity = 0.0L;
                tokens = 0.0L;
                last_refill = now;
                return;
            }

            enabled = true;
            rate = *new_rate;
            const long double seconds =
                static_cast<long double>(burst_window) / 1.0e9L;
            configured_capacity =
                static_cast<long double>(rate) * seconds;
            capacity = configured_capacity;
            if (fill) {
                tokens = capacity;
            } else if (tokens > capacity) {
                tokens = capacity;
            }
            last_refill = now;
        }

        void reconfigureBurst(Nanoseconds burst_window, Nanoseconds now) {
            if (!enabled) {
                last_refill = now;
                return;
            }
            refill(now);
            const long double seconds =
                static_cast<long double>(burst_window) / 1.0e9L;
            configured_capacity =
                static_cast<long double>(rate) * seconds;
            capacity = configured_capacity;
            if (tokens > capacity) {
                tokens = capacity;
            }
            last_refill = now;
        }

        void refill(Nanoseconds now) {
            if (!enabled) {
                if (now > last_refill) {
                    last_refill = now;
                }
                return;
            }
            if (now <= last_refill) {
                return;
            }
            const long double elapsed =
                static_cast<long double>(now - last_refill) / 1.0e9L;
            tokens += static_cast<long double>(rate) * elapsed;
            if (tokens > capacity) {
                tokens = capacity;
            }
            last_refill = now;
        }

        void ensureCapacity(long double cost) {
            if (cost > capacity) {
                capacity = cost;
            }
        }

        [[nodiscard]] Nanoseconds earliest(std::uint64_t cost,
                                           Nanoseconds now) {
            if (!enabled || cost == 0U) {
                return now;
            }
            refill(now);
            const long double requested = static_cast<long double>(cost);
            ensureCapacity(requested);
            if (tokens + 1.0e-6L >= requested) {
                return now;
            }
            if (rate == 0U) {
                return kNeverTime;
            }
            const long double missing = requested - tokens;
            const long double wait_ns =
                std::ceil(missing * 1.0e9L / static_cast<long double>(rate));
            if (wait_ns >=
                static_cast<long double>(kNeverTime - now)) {
                return kNeverTime;
            }
            Nanoseconds delay =
                static_cast<Nanoseconds>(wait_ns);
            if (delay < 1) {
                delay = 1;
            }
            if (now > kNeverTime - delay) {
                return kNeverTime;
            }
            return now + delay;
        }

        [[nodiscard]] bool canConsume(std::uint64_t cost, Nanoseconds now) {
            if (!enabled || cost == 0U) {
                return true;
            }
            refill(now);
            const long double requested = static_cast<long double>(cost);
            ensureCapacity(requested);
            return tokens + 1.0e-6L >= requested;
        }

        void consume(std::uint64_t cost) {
            if (!enabled || cost == 0U) {
                return;
            }
            tokens -= static_cast<long double>(cost);
            if (tokens < 0.0L) {
                tokens = 0.0L;
            }
        }
    };

    struct Node {
        NodeId id = kInvalidNode;
        NodeId parent = kInvalidNode;
        std::vector<NodeId> children;
        std::uint32_t weight = kDefaultWeight;
        IoLimits limits;
        std::size_t self_pending = 0U;
        std::size_t subtree_pending = 0U;
        std::deque<QueuedRequest> queue;
        std::array<TokenBucket, kResourceCount> buckets;
        long double vtime = 0.0L;
        long double local_vtime = 0.0L;
        bool fresh = true;
        bool local_fresh = true;
        bool locally_blocked = false;
        bool local_blocked = false;
        bool subtree_has_limits = false;
    };

    struct LevelTag {
        NodeId node = kInvalidNode;
        long double start = 0.0L;
        long double finish = 0.0L;
        bool local = false;
    };

    struct Candidate {
        bool found = false;
        NodeId request_node = kInvalidNode;
        IoRequest request;
        Nanoseconds enqueued_at = 0;
        std::uint64_t sequence = 0;
        long double cost = 0.0L;
        long double tag = 0.0L;
        std::vector<LevelTag> levels;
    };

    struct ResourceCost {
        IoResource resource = IoResource::ReadBps;
        std::uint64_t amount = 0;
    };

    struct AllocationCandidate {
        NodeId node = kInvalidNode;
        bool local = false;
        long double weight = 0.0L;
        long double upper = 0.0L;
        long double allocation = 0.0L;
    };

    static void validateConfig(const SchedulerConfig& config) {
        if (config.burst_window <= 0) {
            throw std::invalid_argument("burst window must be positive");
        }
        if (!std::isfinite(config.max_lag_credit) ||
            config.max_lag_credit < 0.0) {
            throw std::invalid_argument(
                "max lag credit must be finite and non-negative");
        }
    }

    static void validateRates(const IoRates& rates, const char* name) {
        for (const IoResource resource : kAllResources) {
            const double value = rates[resource];
            if (!std::isfinite(value) || value < 0.0) {
                throw std::invalid_argument(
                    std::string(name) + " must be finite and non-negative");
            }
        }
    }

    [[nodiscard]] Node* node(NodeId id) noexcept {
        if (id == kInvalidNode ||
            id > static_cast<NodeId>(nodes_.size())) {
            return nullptr;
        }
        return nodes_[static_cast<std::size_t>(id - 1U)].get();
    }

    [[nodiscard]] const Node* node(NodeId id) const noexcept {
        if (id == kInvalidNode ||
            id > static_cast<NodeId>(nodes_.size())) {
            return nullptr;
        }
        return nodes_[static_cast<std::size_t>(id - 1U)].get();
    }

    [[nodiscard]] Node& requireNode(NodeId id) {
        Node* target = node(id);
        if (target == nullptr) {
            throw std::out_of_range("unknown cgroup node");
        }
        return *target;
    }

    [[nodiscard]] const Node& requireNode(NodeId id) const {
        const Node* target = node(id);
        if (target == nullptr) {
            throw std::out_of_range("unknown cgroup node");
        }
        return *target;
    }

    [[nodiscard]] long double requestCost(
        const IoRequest& request) const noexcept {
        if (config_.cost_metric == CostMetric::Iops) {
            return static_cast<long double>(request.iops);
        }
        if (request.bytes > 0U) {
            return static_cast<long double>(request.bytes);
        }
        return static_cast<long double>(request.iops);
    }

    [[nodiscard]] std::array<ResourceCost, 2> costsOf(
        const IoRequest& request) const noexcept {
        if (request.op == IoOp::Read) {
            return {ResourceCost{IoResource::ReadBps, request.bytes},
                    ResourceCost{IoResource::ReadIops, request.iops}};
        }
        return {ResourceCost{IoResource::WriteBps, request.bytes},
                ResourceCost{IoResource::WriteIops, request.iops}};
    }

    [[nodiscard]] Nanoseconds requestEarliest(
        NodeId id, const IoRequest& request, Nanoseconds now) {
        Nanoseconds earliest = now;
        for (const ResourceCost& cost : costsOf(request)) {
            if (cost.amount == 0U) {
                continue;
            }
            const std::size_t index =
                static_cast<std::size_t>(cost.resource);
            for (NodeId current = id; current != kInvalidNode;) {
                Node& item = *node(current);
                TokenBucket& bucket = item.buckets[index];
                if (bucket.enabled) {
                    const Nanoseconds candidate =
                        bucket.earliest(cost.amount, now);
                    if (candidate > earliest) {
                        earliest = candidate;
                    }
                    if (earliest == kNeverTime) {
                        return kNeverTime;
                    }
                }
                current = item.parent;
            }
            TokenBucket& device = device_buckets_[index];
            if (device.enabled) {
                const Nanoseconds candidate =
                    device.earliest(cost.amount, now);
                if (candidate > earliest) {
                    earliest = candidate;
                }
                if (earliest == kNeverTime) {
                    return kNeverTime;
                }
            }
        }
        return earliest;
    }

    [[nodiscard]] Nanoseconds requestEarliestWithin(
        NodeId id, NodeId top, const IoRequest& request,
        Nanoseconds now) {
        Nanoseconds earliest = now;
        for (const ResourceCost& cost : costsOf(request)) {
            if (cost.amount == 0U) {
                continue;
            }
            const std::size_t index =
                static_cast<std::size_t>(cost.resource);
            for (NodeId current = id; current != kInvalidNode;) {
                Node& item = *node(current);
                TokenBucket& bucket = item.buckets[index];
                if (bucket.enabled) {
                    const Nanoseconds candidate =
                        bucket.earliest(cost.amount, now);
                    if (candidate > earliest) {
                        earliest = candidate;
                    }
                    if (earliest == kNeverTime) {
                        return kNeverTime;
                    }
                }
                if (current == top) {
                    break;
                }
                current = item.parent;
            }
        }
        return earliest;
    }

    void refreshLimitFlags(NodeId id) {
        for (NodeId current = id; current != kInvalidNode;) {
            Node& item = *node(current);
            bool value = !item.limits.empty();
            if (!value) {
                for (const NodeId child_id : item.children) {
                    if (node(child_id)->subtree_has_limits) {
                        value = true;
                        break;
                    }
                }
            }
            if (item.subtree_has_limits == value) {
                break;
            }
            item.subtree_has_limits = value;
            current = item.parent;
        }
    }

    [[nodiscard]] bool nodeLocallyEligible(NodeId top, Nanoseconds now) {
        Node& top_node = *node(top);
        if (top_node.subtree_pending == 0U) {
            return false;
        }
        if (!top_node.subtree_has_limits) {
            return true;
        }

        std::vector<NodeId> stack;
        stack.push_back(top);
        while (!stack.empty()) {
            const NodeId current_id = stack.back();
            stack.pop_back();
            Node& current = *node(current_id);
            if (current.subtree_pending == 0U) {
                continue;
            }
            if (current.self_pending > 0U && !current.queue.empty()) {
                const Nanoseconds earliest = requestEarliestWithin(
                    current_id, top, current.queue.front().request, now);
                if (earliest <= now) {
                    return true;
                }
            }
            for (const NodeId child_id : current.children) {
                if (node(child_id)->subtree_pending > 0U) {
                    stack.push_back(child_id);
                }
            }
        }
        return false;
    }

    void floorActiveSubtree(NodeId id, long double floor) {
        std::vector<NodeId> stack;
        stack.push_back(id);
        while (!stack.empty()) {
            const NodeId current_id = stack.back();
            stack.pop_back();
            Node& current = *node(current_id);
            if (current.subtree_pending == 0U) {
                continue;
            }
            if (current.vtime < floor) {
                current.vtime = floor;
            }
            if (current.self_pending > 0U &&
                current.local_vtime < floor) {
                current.local_vtime = floor;
            }
            for (const NodeId child_id : current.children) {
                if (node(child_id)->subtree_pending > 0U) {
                    stack.push_back(child_id);
                }
            }
        }
    }

    [[nodiscard]] bool consumeRequest(NodeId id, const IoRequest& request,
                                      Nanoseconds now) {
        for (const ResourceCost& cost : costsOf(request)) {
            if (cost.amount == 0U) {
                continue;
            }
            const std::size_t index =
                static_cast<std::size_t>(cost.resource);
            for (NodeId current = id; current != kInvalidNode;) {
                Node& item = *node(current);
                TokenBucket& bucket = item.buckets[index];
                if (bucket.enabled &&
                    !bucket.canConsume(cost.amount, now)) {
                    return false;
                }
                current = item.parent;
            }
            TokenBucket& device = device_buckets_[index];
            if (device.enabled && !device.canConsume(cost.amount, now)) {
                return false;
            }
        }

        for (const ResourceCost& cost : costsOf(request)) {
            if (cost.amount == 0U) {
                continue;
            }
            const std::size_t index =
                static_cast<std::size_t>(cost.resource);
            for (NodeId current = id; current != kInvalidNode;) {
                Node& item = *node(current);
                item.buckets[index].consume(cost.amount);
                current = item.parent;
            }
            device_buckets_[index].consume(cost.amount);
        }
        return true;
    }

    [[nodiscard]] bool isBetter(long double finish, std::uint64_t sequence,
                                const Candidate& current) const noexcept {
        if (!current.found) {
            return true;
        }
        const long double scale =
            std::max(1.0L, std::max(std::fabs(finish),
                                    std::fabs(current.tag)));
        const long double tolerance = scale * 1.0e-18L;
        if (finish < current.tag - tolerance) {
            return true;
        }
        if (finish > current.tag + tolerance) {
            return false;
        }
        return sequence < current.sequence;
    }

    bool selectWithin(NodeId id, long double node_vt, Nanoseconds now,
                      Candidate& result) {
        Node& current = *node(id);
        result.found = false;
        const long double lag =
            static_cast<long double>(config_.max_lag_credit);
        if (current.fresh) {
            if (current.vtime < node_vt) {
                current.vtime = node_vt;
            }
            current.fresh = false;
        }
        if (current.local_fresh && current.self_pending > 0U) {
            if (current.local_vtime < node_vt) {
                current.local_vtime = node_vt;
            }
            current.local_fresh = false;
        }

        for (const NodeId child_id : current.children) {
            Node& child = *node(child_id);
            if (child.subtree_pending == 0U) {
                continue;
            }
            if (!nodeLocallyEligible(child_id, now)) {
                const long double floor_value = node_vt - lag;
                floorActiveSubtree(child_id, floor_value);
                child.locally_blocked = true;
                continue;
            }
            if (child.locally_blocked) {
                const long double floor_value = node_vt - lag;
                floorActiveSubtree(child_id, floor_value);
                child.locally_blocked = false;
            }
            const long double start =
                child.fresh ? std::max(child.vtime, node_vt - lag)
                            : child.vtime;
            Candidate child_candidate;
            if (!selectWithin(child_id, start, now, child_candidate)) {
                continue;
            }
            const long double finish =
                start + child_candidate.cost /
                            static_cast<long double>(child.weight);
            if (!isBetter(finish, child_candidate.sequence, result)) {
                continue;
            }
            child_candidate.levels.insert(
                child_candidate.levels.begin(),
                LevelTag{child_id, start, finish, false});
            child_candidate.tag = finish;
            result = std::move(child_candidate);
        }

        if (current.self_pending > 0U && !current.queue.empty()) {
            const QueuedRequest& queued = current.queue.front();
            const bool local_ok =
                requestEarliestWithin(id, id, queued.request, now) <= now;
            if (!local_ok) {
                const long double floor_value = node_vt - lag;
                if (current.local_vtime < floor_value) {
                    current.local_vtime = floor_value;
                }
                current.local_blocked = true;
            } else {
                if (current.local_blocked) {
                    const long double floor_value = node_vt - lag;
                    if (current.local_vtime < floor_value) {
                        current.local_vtime = floor_value;
                    }
                    current.local_blocked = false;
                }
            }
            if (local_ok && requestEarliest(id, queued.request, now) <= now) {
                const long double start = current.local_vtime;
                const long double cost = requestCost(queued.request);
                const long double finish =
                    start + cost / kLocalStreamWeight;
                if (isBetter(finish, queued.sequence, result)) {
                    Candidate local;
                    local.found = true;
                    local.request_node = id;
                    local.request = queued.request;
                    local.enqueued_at = queued.enqueued_at;
                    local.sequence = queued.sequence;
                    local.cost = cost;
                    local.tag = finish;
                    local.levels.push_back(
                        LevelTag{id, start, finish, true});
                    result = std::move(local);
                }
            }
        } else {
            current.local_blocked = false;
        }

        return result.found;
    }

    void commitCandidate(const Candidate& candidate) {
        for (const LevelTag& level : candidate.levels) {
            Node& item = *node(level.node);
            if (level.local) {
                item.local_vtime = level.finish;
            } else {
                item.vtime = level.finish;
            }
        }
        Node& root_node = *node(root_);
        if (candidate.tag > root_node.vtime) {
            root_node.vtime = candidate.tag;
        }
    }

    [[nodiscard]] Nanoseconds computeNextEligible(Nanoseconds now) {
        Nanoseconds best = kNeverTime;
        for (const auto& item : nodes_) {
            if (item == nullptr || item->self_pending == 0U ||
                item->queue.empty()) {
                continue;
            }
            const Nanoseconds candidate =
                requestEarliest(item->id, item->queue.front().request, now);
            if (candidate < best) {
                best = candidate;
            }
        }
        return best;
    }

    [[nodiscard]] long double resourceLimit(const Node& item,
                                            IoResource resource) const {
        const std::optional<std::uint64_t> limit =
            item.limits.get(resource);
        if (!limit.has_value()) {
            return std::numeric_limits<long double>::infinity();
        }
        return static_cast<long double>(*limit);
    }

    [[nodiscard]] static long double demandValue(
        const std::map<NodeId, IoRates>& demand, NodeId id,
        IoResource resource) {
        const auto it = demand.find(id);
        if (it == demand.end()) {
            return 0.0L;
        }
        return static_cast<long double>(it->second[resource]);
    }

    [[nodiscard]] long double deliverableFor(
        NodeId id, IoResource resource, long double inherited_cap,
        const std::map<NodeId, IoRates>& demand) const {
        const Node& item = requireNode(id);
        const long double cap =
            std::min(inherited_cap, resourceLimit(item, resource));
        if (cap <= 0.0L) {
            return 0.0L;
        }

        long double total = demandValue(demand, id, resource);
        if (total >= cap) {
            return cap;
        }
        for (const NodeId child_id : item.children) {
            total += deliverableFor(child_id, resource, cap, demand);
            if (total >= cap) {
                return cap;
            }
        }
        return std::min(total, cap);
    }

    [[nodiscard]] static long double allocationTolerance(
        long double scale) noexcept {
        return std::max(1.0L, std::fabs(scale)) * 1.0e-15L;
    }

    [[nodiscard]] long double allocateFor(
        NodeId id, IoResource resource, long double available,
        long double inherited_cap,
        const std::map<NodeId, IoRates>& demand,
        AllocationResult& result) const {
        const Node& item = requireNode(id);
        const long double cap =
            std::min(inherited_cap, resourceLimit(item, resource));
        const long double maximum =
            deliverableFor(id, resource, inherited_cap, demand);
        const long double budget =
            std::min(available, std::min(cap, maximum));
        const long double tolerance = allocationTolerance(budget);

        if (budget <= tolerance) {
            result.by_node[id][resource] = 0.0;
            return 0.0L;
        }

        std::vector<AllocationCandidate> candidates;
        candidates.reserve(item.children.size() + 1U);

        const long double own_demand = demandValue(demand, id, resource);
        if (own_demand > tolerance) {
            candidates.push_back(AllocationCandidate{
                id, true, kLocalStreamWeight, std::min(own_demand, cap),
                0.0L});
        }
        for (const NodeId child_id : item.children) {
            const long double upper =
                deliverableFor(child_id, resource, cap, demand);
            if (upper > tolerance) {
                const Node& child = requireNode(child_id);
                candidates.push_back(AllocationCandidate{
                    child_id, false,
                    static_cast<long double>(child.weight), upper, 0.0L});
            }
        }

        if (candidates.empty()) {
            result.by_node[id][resource] = 0.0;
            return 0.0L;
        }

        std::vector<std::size_t> active;
        active.reserve(candidates.size());
        for (std::size_t index = 0U; index < candidates.size(); ++index) {
            active.push_back(index);
        }

        long double remaining = budget;
        const long double epsilon = allocationTolerance(budget);
        while (remaining > epsilon && !active.empty()) {
            long double upper_sum = 0.0L;
            long double weight_sum = 0.0L;
            for (const std::size_t index : active) {
                upper_sum += candidates[index].upper;
                weight_sum += candidates[index].weight;
            }
            if (weight_sum <= 0.0L) {
                break;
            }
            if (remaining >= upper_sum - epsilon) {
                for (const std::size_t index : active) {
                    candidates[index].allocation =
                        candidates[index].upper;
                }
                remaining = 0.0L;
                break;
            }

            const long double per_weight = remaining / weight_sum;
            bool saturated = false;
            long double used = 0.0L;
            std::vector<std::size_t> next_active;
            next_active.reserve(active.size());
            for (const std::size_t index : active) {
                const long double desired =
                    per_weight * candidates[index].weight;
                if (desired >= candidates[index].upper - epsilon) {
                    candidates[index].allocation =
                        candidates[index].upper;
                    used += candidates[index].upper;
                    saturated = true;
                } else {
                    next_active.push_back(index);
                }
            }
            if (!saturated) {
                for (const std::size_t index : active) {
                    candidates[index].allocation =
                        per_weight * candidates[index].weight;
                }
                remaining = 0.0L;
                break;
            }
            remaining = std::max(0.0L, remaining - used);
            active.swap(next_active);
        }

        long double total = 0.0L;
        for (const AllocationCandidate& candidate : candidates) {
            if (candidate.local) {
                total += candidate.allocation;
            } else {
                total += allocateFor(candidate.node, resource,
                                     candidate.allocation, cap, demand,
                                     result);
            }
        }
        result.by_node[id][resource] = static_cast<double>(total);
        return total;
    }

    static constexpr NodeId root_ = 1;

    SchedulerConfig config_;
    std::vector<std::unique_ptr<Node>> nodes_;
    std::array<TokenBucket, kResourceCount> device_buckets_;
    IoLimits device_limits_;
    Nanoseconds now_ = 0;
    std::uint64_t sequence_ = 0;
};

}
