// SPDX-License-Identifier: MIT
//
// htb.hpp - Embeddable, zero-dependency Hierarchical Token Bucket (HTB)
//           traffic shaping scheduler, C++17, single header.
//
// The implementation follows the semantics of the Linux kernel qdisc
// sch_htb:
//   * every class owns a guaranteed bucket (tokens, refilled at `rate`,
//     capped at `burst`) and an upper-limit bucket (ctokens, refilled at
//     `ceil`, capped at `cburst`); both buckets are allowed to go negative
//     when an over-sized packet is sent and the debt is repaid as the
//     virtual clock advances;
//   * three-state colour machine:
//       CAN_SEND   (green)  tokens >= 0,
//       MAY_BORROW (yellow) tokens < 0 && ctokens >= 0,
//       CANT_SEND  (red)    ctokens < 0;
//   * a yellow leaf may only send when the nearest green ancestor on the
//     parent chain lends bandwidth; a red ancestor (or an all-yellow chain)
//     blocks the leaf until a precise wake-up instant;
//   * ready classes of the same level and priority share bandwidth with
//     Deficit Round Robin using the per-class `quantum`;
//   * every successful leaf transmission atomically charges tokens and
//     ctokens of the leaf and of every ancestor up to the root.
//
// Time is expressed in nanoseconds on a monotonic virtual clock driven by
// the caller; rates are bytes per second and bucket sizes / packet sizes
// are bytes.

#ifndef HTB_HTB_HPP
#define HTB_HTB_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace htb {

inline constexpr uint64_t kNanosecondsPerSecond = 1'000'000'000ULL;
inline constexpr uint8_t  kMaxPriority = 7;

// Configuration of one HTB class. Bandwidth figures are bytes/second,
// bucket sizes and quantum are bytes.
struct ClassConfig {
    uint64_t rate = 0;    // guaranteed bandwidth
    uint64_t ceil = 0;    // maximum bandwidth (rate <= ceil)
    uint64_t burst = 0;   // guaranteed bucket depth
    uint64_t cburst = 0;  // upper-limit bucket depth (burst <= cburst)
    uint64_t quantum = 0; // DRR quantum
    uint8_t  prio = 0;    // 0 (highest) .. 7 (lowest)
};

// Three-state colour machine of a class.
enum class Color {
    kCanSend = 0,   // green:  tokens >= 0
    kMayBorrow = 1, // yellow: tokens < 0 && ctokens >= 0
    kCantSend = 2   // red:    ctokens < 0
};

// A queued packet. `cookie` is opaque user data (e.g. buffer descriptor).
struct Packet {
    uint64_t size = 0;
    uint64_t cookie = 0;
};

// Per-class cumulative counters.
struct Stats {
    uint64_t packets_sent = 0;
    uint64_t bytes_sent = 0;
    uint64_t packets_queued = 0;
    uint64_t bytes_queued = 0;
};

class HtbError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Scheduler {
private:
    struct Node {
        uint32_t id = 0;
        uint32_t parent_id = 0;
        Node* parent = nullptr;
        std::vector<Node*> children;
        ClassConfig cfg{};

        // Token buckets, in bytes. May be negative (packet overdraft).
        int64_t tokens = 0;
        int64_t ctokens = 0;
        uint64_t last_update_ns = 0;
        // High-precision refill credit in (byte * nanosecond) units, holding
        // the sub-byte fraction that has not yet become a whole token. This
        // keeps accumulation exact even for extremely fine clock steps.
        unsigned __int128 tokens_credit = 0;
        unsigned __int128 ctokens_credit = 0;

        // FIFO queue, only present on leaf classes.
        std::vector<Packet> queue;

        // DRR deficit, in bytes; reset whenever the class deactivates.
        int64_t deficit = 0;
        bool active = false;
        // DRR round in which this class last received its quantum.
        uint64_t drr_round = 0;
        // Colour observed during the previous scheduling-row rebuild.
        Color last_color = Color::kCantSend;

        Stats stats{};

        bool is_leaf() const noexcept { return children.empty(); }
    };

    struct RowEntry {
        Node* node = nullptr;
        uint64_t min_head = 0; // smallest eligible head packet, 0 = unservable
    };

    struct Row {
        std::vector<RowEntry> entries;
    };

    using RowKey = std::pair<int, uint8_t>; // (level, priority)

    // Nodes are owned indirectly so their addresses stay stable across
    // insertions; parent/child links and scheduling rows store raw pointers
    // that remain valid for the scheduler's lifetime.
    std::map<uint32_t, std::unique_ptr<Node>> nodes_;
    std::map<RowKey, Row> rows_;
    struct RowState {
        std::size_t cursor = 0;
        uint64_t round_id = 0;
    };
    std::map<RowKey, RowState> row_state_;
    std::vector<Node*> active_leaves_;
    uint64_t global_round_ = 1;
    uint32_t root_id_ = 0;
    bool have_clock_ = false;
    uint64_t now_ns_ = 0;

    static Color color_of(const Node& node) noexcept {
        if (node.tokens >= 0) {
            return Color::kCanSend;
        }
        if (node.ctokens >= 0) {
            return Color::kMayBorrow;
        }
        return Color::kCantSend;
    }

    Node* find_node(uint32_t id) {
        auto it = nodes_.find(id);
        return it == nodes_.end() ? nullptr : it->second.get();
    }

    const Node* find_node(uint32_t id) const {
        auto it = nodes_.find(id);
        return it == nodes_.end() ? nullptr : it->second.get();
    }

    int level_of(const Node& node) const {
        int level = 0;
        for (const Node* cur = &node; cur->parent != nullptr; cur = cur->parent) {
            ++level;
        }
        return level;
    }

    void check_clock_monotonic(uint64_t now_ns) {
        if (have_clock_ && now_ns < now_ns_) {
            throw HtbError("virtual clock moved backwards");
        }
        have_clock_ = true;
        now_ns_ = now_ns;
    }

    // Refill one bucket for the elapsed interval. `credit` accumulates
    // rate*time in (byte * nanosecond) units and only whole-byte tokens are
    // transferred to the bucket, so arbitrarily fine clock steps accumulate
    // exactly instead of being rounded away. Positive buckets clamp at
    // `cap_bytes`; negative overdraft debt is paid off before new positive
    // tokens accumulate.
    static void refill_bucket(int64_t& bucket, unsigned __int128& credit,
                              uint64_t elapsed_ns, uint64_t rate,
                              int64_t cap_bytes) {
        if (rate == 0) {
            return;
        }
        credit += static_cast<unsigned __int128>(elapsed_ns) *
                  static_cast<unsigned __int128>(rate);
        unsigned __int128 divisor =
            static_cast<unsigned __int128>(kNanosecondsPerSecond);
        uint64_t earned = static_cast<uint64_t>(credit / divisor);
        credit %= divisor;

        if (bucket >= 0) {
            int64_t space = cap_bytes - bucket;
            if (static_cast<unsigned __int128>(earned) >
                static_cast<unsigned __int128>(space)) {
                earned = static_cast<uint64_t>(space);
            }
            bucket += static_cast<int64_t>(earned);
            return;
        }

        uint64_t debt = static_cast<uint64_t>(-bucket);
        if (earned >= debt) {
            uint64_t remainder_bytes = earned - debt;
            uint64_t capacity = static_cast<uint64_t>(cap_bytes);
            if (remainder_bytes > capacity) {
                remainder_bytes = capacity;
            }
            bucket = static_cast<int64_t>(remainder_bytes);
        } else {
            uint64_t new_debt = debt - earned;
            bucket = static_cast<int64_t>(0) -
                     static_cast<int64_t>(new_debt);
        }
    }

    // Refill both buckets of one class for the elapsed interval, clamping at
    // burst/cburst and correctly paying off negative overdraft debt.
    static void refill_node(Node& node, uint64_t now_ns) {
        if (now_ns <= node.last_update_ns) {
            return;
        }
        uint64_t elapsed = now_ns - node.last_update_ns;
        node.last_update_ns = now_ns;
        refill_bucket(node.tokens, node.tokens_credit, elapsed,
                      node.cfg.rate, static_cast<int64_t>(node.cfg.burst));
        refill_bucket(node.ctokens, node.ctokens_credit, elapsed,
                      node.cfg.ceil, static_cast<int64_t>(node.cfg.cburst));
    }

    void refill_all() {
        for (auto& entry : nodes_) {
            refill_node(*entry.second, now_ns_);
        }
    }

    // Walk the parent chain of a yellow leaf and return the nearest green
    // ancestor. A red ancestor, or an all-yellow chain, yields nullptr.
    Node* lender_for(const Node& leaf) const {
        for (Node* cur = leaf.parent; cur != nullptr; cur = cur->parent) {
            Color color = color_of(*cur);
            if (color == Color::kCantSend) {
                return nullptr;
            }
            if (color == Color::kCanSend) {
                return cur;
            }
        }
        return nullptr;
    }

    // Smallest number of nanoseconds after which a negative bucket reaches
    // zero at `rate` bytes/second. Rounded up so the reported wake-up is
    // never earlier than the instant the bucket actually becomes
    // non-negative (no spurious early wake-up).
    static uint64_t debt_clear_time(int64_t bucket, uint64_t rate) {
        if (bucket >= 0 || rate == 0) {
            return 0;
        }
        uint64_t debt = static_cast<uint64_t>(-bucket);
        unsigned __int128 numerator =
            static_cast<unsigned __int128>(debt) *
            static_cast<unsigned __int128>(kNanosecondsPerSecond);
        unsigned __int128 divisor = static_cast<unsigned __int128>(rate);
        uint64_t result = static_cast<uint64_t>(numerator / divisor);
        if (numerator % divisor != 0) {
            result += 1;
        }
        return result;
    }

    // Earliest absolute virtual timestamp at which an active leaf can send
    // its head packet. Called after refill_all(); every class is on a linear
    // debt-payoff trajectory until it leaves the negative region, so the
    // timestamp is exact.
    uint64_t earliest_send_time(const Node& leaf) const {
        // All classes on the path refill in parallel; the earliest sendable
        // instant is the slowest individual repayment along the chain.
        uint64_t offset = debt_clear_time(leaf.ctokens, leaf.cfg.ceil);
        for (const Node* cur = leaf.parent; cur != nullptr; cur = cur->parent) {
            if (cur->ctokens < 0) {
                // Red ancestor: its guaranteed bucket is also negative, so
                // the time until it can lend again is governed by `rate`.
                uint64_t wait = debt_clear_time(cur->tokens, cur->cfg.rate);
                if (wait > offset) {
                    offset = wait;
                }
            } else if (cur->tokens < 0) {
                // Yellow ancestor: it must accumulate guaranteed tokens.
                uint64_t wait = debt_clear_time(cur->tokens, cur->cfg.rate);
                if (wait > offset) {
                    offset = wait;
                }
            } else {
                break; // nearest green ancestor reached
            }
        }
        return now_ns_ + offset;
    }

    void validate_config(const ClassConfig& cfg) const {
        if (cfg.rate == 0) {
            throw HtbError("rate must be non-zero");
        }
        if (cfg.ceil < cfg.rate) {
            throw HtbError("ceil must be >= rate");
        }
        if (cfg.burst == 0) {
            throw HtbError("burst must be non-zero");
        }
        if (cfg.cburst < cfg.burst) {
            throw HtbError("cburst must be >= burst");
        }
        if (cfg.quantum == 0) {
            throw HtbError("quantum must be non-zero");
        }
        if (cfg.quantum > (1ULL << 31)) {
            throw HtbError("quantum too large");
        }
        if (cfg.prio > kMaxPriority) {
            throw HtbError("prio must be in [0, 7]");
        }
    }

    // Rebuild the (level, priority) scheduling rows from scratch. Green
    // leaves and green inner classes occupy their own row; yellow leaves
    // register as active borrowers in the row of their nearest green
    // ancestor. Red leaves and unlendable yellow leaves stay parked.
    void build_rows() {
        for (auto& row_entry : rows_) {
            row_entry.second.entries.clear();
        }

        for (Node* leaf : active_leaves_) {
            Color color = color_of(*leaf);
            if (leaf->last_color == Color::kCantSend &&
                color != Color::kCantSend) {
                // Re-entering the scheduler after the red wait: any stale
                // DRR debt must be discarded, matching kernel reactivation.
                leaf->deficit = 0;
                leaf->drr_round = 0;
            }
            leaf->last_color = color;
            if (color == Color::kCanSend) {
                rows_[RowKey{0, leaf->cfg.prio}].entries.push_back(
                    RowEntry{leaf, leaf->queue.front().size});
            } else if (color == Color::kMayBorrow) {
                Node* lender = lender_for(*leaf);
                if (lender != nullptr) {
                    RowKey key{level_of(*lender), lender->cfg.prio};
                    rows_[key].entries.push_back(
                        RowEntry{leaf, leaf->queue.front().size});
                }
            }
        }

        // Drop DRR state for rows that no longer have any members.
        for (auto it = row_state_.begin(); it != row_state_.end();) {
            auto row_it = rows_.find(it->first);
            if (row_it == rows_.end() || row_it->second.entries.empty()) {
                it = row_state_.erase(it);
            } else {
                ++it;
            }
        }
    }

    static void advance_cursor(RowState& state, std::size_t index,
                               std::size_t count) {
        state.cursor = (index + 1 == count) ? 0 : index + 1;
    }

    // Canonical DRR pass over one scheduling row. Every member is a leaf
    // (green leaves at level 0, yellow borrowers registered at the level of
    // their lending ancestor). Returns the selected leaf, or nullptr when a
    // full round passes with no member able to send even after receiving its
    // quantum (the row is genuinely blocked on token debt). The round id and
    // cursor persist across dequeue calls, so each class gets its quantum at
    // most once per logical round and weighted shares follow quantum. A
    // member whose head packet exceeds its quantum accumulates quantum across
    // inner rounds within this single call, so large packets never starve.
    Node* pick_from_row(const RowKey& key, Row& row) {
        const std::size_t count = row.entries.size();
        if (count == 0) {
            return nullptr;
        }
        RowState& state =
            row_state_.emplace(key, RowState{}).first->second;
        if (state.cursor >= count) {
            state.cursor = 0;
        }

        if (state.round_id == 0) {
            state.round_id = global_round_;
        }

        // A member in a scheduling row is, by construction, eligible to send
        // colour-wise; the only reason it cannot is that its DRR deficit is
        // below its head packet size. Granting quantum raises the deficit, so
        // after a bounded number of rounds some member must become servable.
        // The bound is the largest head packet divided by the smallest
        // quantum present, plus one safety round.
        uint64_t max_head = 0;
        uint64_t min_quantum = 0;
        for (const RowEntry& member : row.entries) {
            if (member.min_head > max_head) {
                max_head = member.min_head;
            }
            uint64_t quantum = member.node->cfg.quantum;
            if (min_quantum == 0 || quantum < min_quantum) {
                min_quantum = quantum;
            }
        }
        std::size_t max_rounds =
            static_cast<std::size_t>(max_head / min_quantum) + 1;

        for (std::size_t round = 0; round < max_rounds; ++round) {
            const std::size_t start_cursor = state.cursor;
            for (std::size_t step = 0; step < count; ++step) {
                std::size_t index = (start_cursor + step) % count;
                RowEntry& member = row.entries[index];
                Node* node = member.node;

                if (member.min_head == 0) {
                    advance_cursor(state, index, count);
                    continue;
                }

                if (node->drr_round != state.round_id) {
                    if (node->deficit >
                        static_cast<int64_t>(1LL << 62) -
                            static_cast<int64_t>(node->cfg.quantum)) {
                        node->deficit = static_cast<int64_t>(1LL << 62);
                    } else {
                        node->deficit +=
                            static_cast<int64_t>(node->cfg.quantum);
                    }
                    node->drr_round = state.round_id;
                }

                if (node->deficit >=
                    static_cast<int64_t>(member.min_head)) {
                    advance_cursor(state, index, count);
                    return node;
                }
                advance_cursor(state, index, count);
            }
            state.round_id = ++global_round_;
            state.cursor = 0;
        }
        return nullptr;
    }

    // Pick the globally highest-priority eligible leaf: lowest tree level
    // first, then lowest prio value, then DRR within the row.
    Node* select_leaf() {
        build_rows();
        for (auto& row_entry : rows_) {
            if (Node* leaf = pick_from_row(row_entry.first,
                                           row_entry.second)) {
                return leaf;
            }
        }
        return nullptr;
    }

    // Atomically charge a sent packet along leaf -> root. All classes on the
    // path pay both their guaranteed and their upper-limit bucket; negative
    // results encode overdraft debt.
    static void charge_path(Node* leaf, uint64_t length) {
        for (Node* cur = leaf; cur != nullptr; cur = cur->parent) {
            cur->tokens -= static_cast<int64_t>(length);
            cur->ctokens -= static_cast<int64_t>(length);
        }
    }

    void activate_leaf(Node* leaf) {
        if (!leaf->active) {
            leaf->active = true;
            leaf->deficit = 0;
            leaf->drr_round = 0;
            active_leaves_.push_back(leaf);
        }
    }

    void deactivate_if_empty(Node* leaf) {
        if (leaf->active && leaf->queue.empty()) {
            leaf->active = false;
            leaf->deficit = 0;
            for (auto it = active_leaves_.begin(); it != active_leaves_.end();
                 ++it) {
                if (*it == leaf) {
                    active_leaves_.erase(it);
                    break;
                }
            }
        }
    }

    void validate_child_relation(const Node& parent,
                                 const ClassConfig& cfg,
                                 uint32_t ignore_child_id) const {
        if (cfg.ceil > parent.cfg.ceil) {
            throw HtbError("child ceil must not exceed parent ceil");
        }
        uint64_t sum = cfg.rate;
        for (const Node* sibling : parent.children) {
            if (sibling->id != ignore_child_id) {
                sum += sibling->cfg.rate;
            }
        }
        if (sum > parent.cfg.ceil) {
            throw HtbError(
                "sum of child guaranteed rates exceeds parent ceil");
        }
    }

public:
    Scheduler() = default;
    ~Scheduler() = default;
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;
    Scheduler(Scheduler&&) = default;
    Scheduler& operator=(Scheduler&&) = default;

    // Create the root class. Must be the first class and created exactly
    // once. Buckets start full.
    void add_root(uint32_t id, const ClassConfig& cfg) {
        if (!nodes_.empty()) {
            throw HtbError("root class already exists");
        }
        validate_config(cfg);
        Node node;
        node.id = id;
        node.cfg = cfg;
        node.tokens = static_cast<int64_t>(cfg.burst);
        node.ctokens = static_cast<int64_t>(cfg.cburst);
        nodes_.emplace(id, std::make_unique<Node>(std::move(node)));
        root_id_ = id;
    }

    // Add a class beneath `parent_id`. A class becomes a leaf once it holds
    // a queue; a leaf can never gain children.
    void add_class(uint32_t id, uint32_t parent_id,
                   const ClassConfig& cfg) {
        if (nodes_.empty()) {
            throw HtbError("create the root class first");
        }
        if (nodes_.count(id) != 0) {
            throw HtbError("duplicate class id");
        }
        Node* parent = find_node(parent_id);
        if (parent == nullptr) {
            throw HtbError("unknown parent class id");
        }
        if (!parent->queue.empty()) {
            throw HtbError("cannot attach a child to a queued leaf");
        }
        validate_config(cfg);
        validate_child_relation(*parent, cfg, 0);

        Node node;
        node.id = id;
        node.parent_id = parent_id;
        node.parent = parent;
        node.cfg = cfg;
        node.tokens = static_cast<int64_t>(cfg.burst);
        node.ctokens = static_cast<int64_t>(cfg.cburst);
        auto result =
            nodes_.emplace(id, std::make_unique<Node>(std::move(node)));
        Node* inserted = result.first->second.get();
        parent->children.push_back(inserted);
    }

    // Online reconfiguration of rate/ceil/burst/cburst/quantum. Queued
    // packets, token debt and DRR state are all preserved.
    void update_config(uint32_t id, const ClassConfig& cfg) {
        Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        validate_config(cfg);
        if (node->parent != nullptr) {
            validate_child_relation(*node->parent, cfg, id);
        }
        node->cfg = cfg;
        // Clamp any positive surplus against the new bucket depths on the
        // next refill; negative debt is retained and paid off normally.
        if (node->tokens > static_cast<int64_t>(cfg.burst)) {
            node->tokens = static_cast<int64_t>(cfg.burst);
        }
        if (node->ctokens > static_cast<int64_t>(cfg.cburst)) {
            node->ctokens = static_cast<int64_t>(cfg.cburst);
        }
    }

    // Online priority change without disturbing queued packets.
    void set_prio(uint32_t id, uint8_t prio) {
        if (prio > kMaxPriority) {
            throw HtbError("prio must be in [0, 7]");
        }
        Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        node->cfg.prio = prio;
    }

    // Append a packet to the FIFO queue of a leaf class.
    void enqueue(uint32_t leaf_id, const Packet& packet, uint64_t now_ns) {
        check_clock_monotonic(now_ns);
        if (packet.size == 0) {
            throw HtbError("packet size must be non-zero");
        }
        Node* leaf = find_node(leaf_id);
        if (leaf == nullptr) {
            throw HtbError("unknown class id");
        }
        if (!leaf->is_leaf()) {
            throw HtbError("only leaf classes can hold packets");
        }
        refill_all();
        leaf->queue.push_back(packet);
        leaf->stats.packets_queued += 1;
        leaf->stats.bytes_queued += packet.size;
        activate_leaf(leaf);
    }

    // Dequeue one packet if any leaf is currently eligible at `now_ns`.
    std::optional<Packet> dequeue(uint64_t now_ns) {
        check_clock_monotonic(now_ns);
        refill_all();
        Node* leaf = select_leaf();
        if (leaf == nullptr) {
            return std::nullopt;
        }
        Packet packet = leaf->queue.front();
        leaf->queue.erase(leaf->queue.begin());

        leaf->deficit -= static_cast<int64_t>(packet.size);
        charge_path(leaf, packet.size);

        leaf->stats.packets_sent += 1;
        leaf->stats.bytes_sent += packet.size;
        leaf->stats.packets_queued -= 1;
        leaf->stats.bytes_queued -= packet.size;

        deactivate_if_empty(leaf);
        return packet;
    }

    // Exact earliest virtual timestamp at which the next packet can be
    // sent. Returns nullopt when no packet is queued anywhere.
    std::optional<uint64_t> next_wakeup_ns(uint64_t now_ns) {
        check_clock_monotonic(now_ns);
        if (active_leaves_.empty()) {
            return std::nullopt;
        }
        refill_all();
        uint64_t earliest = 0;
        bool have = false;
        for (const Node* leaf : active_leaves_) {
            uint64_t when = earliest_send_time(*leaf);
            if (!have || when < earliest) {
                earliest = when;
                have = true;
            }
        }
        return earliest;
    }

    bool has_pending() const noexcept {
        return !active_leaves_.empty();
    }

    uint32_t root_id() const noexcept { return root_id_; }

    Color color(uint32_t id, uint64_t now_ns) {
        check_clock_monotonic(now_ns);
        Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        refill_node(*node, now_ns);
        return color_of(*node);
    }

    int64_t tokens(uint32_t id) const {
        const Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        return node->tokens;
    }

    int64_t ctokens(uint32_t id) const {
        const Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        return node->ctokens;
    }

    std::size_t queue_depth(uint32_t id) const {
        const Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        return node->queue.size();
    }

    Stats stats(uint32_t id) const {
        const Node* node = find_node(id);
        if (node == nullptr) {
            throw HtbError("unknown class id");
        }
        return node->stats;
    }
};

} // namespace htb

#endif // HTB_HTB_HPP
