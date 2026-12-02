#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace clockpro {

// Library version, also used to give the static archive at least one symbol.
inline int library_version() noexcept {
    // 1.0.0 packed into a single integer.
    return 1 * 10000;
}

// State of a node on the single CLOCK-Pro ring.
// Hot/Cold nodes are resident; NonResidentTest nodes are evicted cold pages
// whose test-period metadata is retained until HAND_test reclaims them.
enum class PageState : unsigned char {
    Hot = 0,
    Cold = 1,
    NonResidentTest = 2,
};

// Outcome of ClockProEngine::touch().
enum class AccessResult {
    Hit,                 // Page was already resident.
    Admitted,            // Unknown page admitted as a fresh resident cold page.
    PromotedFromTest,    // Non-resident test page re-accessed, reloaded as hot.
    NoEvictablePage,     // Pool full and every resident page is pinned.
};

struct EngineStats {
    size_t capacity = 0;        // M: resident frame capacity.
    size_t resident = 0;        // Resident pages (hot + cold).
    size_t hot = 0;
    size_t cold = 0;
    size_t non_resident_test = 0;
    size_t cold_target = 0;     // m_c: target resident cold quota.
    size_t pinned = 0;
    uint64_t evictions = 0;
    uint64_t resident_promotions = 0; // Cold -> hot while resident.
    uint64_t test_hits = 0;           // Accesses hitting a non-resident test node.
    uint64_t test_expiries = 0;       // Test nodes reclaimed by HAND_test.
    uint64_t hot_demotions = 0;       // Hot -> cold demotions by HAND_hot.
};

// Embeddable CLOCK-Pro page replacement engine.
//
// The engine owns replacement metadata only; the embedding buffer pool owns
// page frames and disk I/O. It is single threaded: the embedder must provide
// external synchronization if shared across threads.
template <class Key, class Hash = std::hash<Key>,
          class KeyEqual = std::equal_to<Key>>
class ClockProEngine {
public:
    // Dirty-page writeback callback. Invoked synchronously before a dirty
    // resident page loses its frame. The callback must not throw: I/O errors
    // are expected to be handled inside it (e.g. recorded for retry).
    using WritebackCallback = std::function<void(const Key&)>;

    explicit ClockProEngine(size_t capacity)
        : capacity_(capacity), cold_target_(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("ClockProEngine capacity must be > 0");
        }
        ring_.prev = &ring_;
        ring_.next = &ring_;
        hand_hot_ = &ring_;
        hand_cold_ = &ring_;
        hand_test_ = &ring_;
    }

    ClockProEngine(const ClockProEngine&) = delete;
    ClockProEngine& operator=(const ClockProEngine&) = delete;

    ~ClockProEngine() = default;

    void set_writeback_callback(WritebackCallback callback) {
        writeback_ = std::move(callback);
    }

    size_t capacity() const noexcept { return capacity_; }
    size_t hot_count() const noexcept { return hot_count_; }
    size_t cold_count() const noexcept { return cold_count_; }
    size_t test_count() const noexcept { return test_count_; }
    size_t resident_size() const noexcept { return hot_count_ + cold_count_; }
    size_t cold_target() const noexcept { return cold_target_; }
    size_t pinned_count() const noexcept { return pinned_count_; }

    EngineStats stats() const {
        EngineStats s;
        s.capacity = capacity_;
        s.resident = resident_size();
        s.hot = hot_count_;
        s.cold = cold_count_;
        s.non_resident_test = test_count_;
        s.cold_target = cold_target_;
        s.pinned = pinned_count_;
        s.evictions = evictions_;
        s.resident_promotions = resident_promotions_;
        s.test_hits = test_hits_;
        s.test_expiries = test_expiries_;
        s.hot_demotions = hot_demotions_;
        return s;
    }

    bool is_resident(const Key& key) const {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        return it->second->state != PageState::NonResidentTest;
    }

    std::optional<PageState> state_of(const Key& key) const {
        auto it = index_.find(key);
        if (it == index_.end()) return std::nullopt;
        return it->second->state;
    }

    bool is_dirty(const Key& key) const {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        return it->second->dirty;
    }

    bool is_pinned(const Key& key) const {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        return it->second->pin_count > 0;
    }

    std::vector<Key> keys_in_state(PageState wanted) const {
        std::vector<Key> out;
        for (const Node* p = ring_.next; p != &ring_; p = p->next) {
            if (p->state == wanted) out.push_back(*p->key);
        }
        return out;
    }

    // Records an access to key.
    //
    // Resident hit: no ring links are touched (CLOCK-Pro's O(1) hit path);
    // a cold page's first reuse opens its test period and a second reuse
    // while still on test promotes it to hot. Unknown key: admitted as cold,
    // evicting a frame when the pool is full. Non-resident test hit: promoted
    // to hot after claiming a frame. Returns NoEvictablePage without mutating
    // state when the pool is full and every resident page is pinned.
    AccessResult touch(const Key& key) {
        auto it = index_.find(key);
        if (it != index_.end()) {
            Node* node = it->second.get();
            if (node->state == PageState::NonResidentTest) {
                return handle_non_resident_hit(node);
            }
            if (node->state == PageState::Cold) {
                if (!node->referenced) {
                    // First reuse since admission: open the test period. The
                    // ring links are untouched (CLOCK-Pro's O(1) hit path).
                    node->referenced = true;
                    node->on_test = true;
                    return AccessResult::Hit;
                }
                if (node->on_test) {
                    // Second reuse while under test: short reuse distance,
                    // promote to hot and grow the cold quota (paper 4.4).
                    increase_cold_target();
                    promote_cold_to_hot(node);
                    node->referenced = true;
                    normalize_hands();
                    return AccessResult::Hit;
                }
            }
            node->referenced = true;
            return AccessResult::Hit;
        }

        if (resident_size() >= capacity_ && !reclaim_one_frame()) {
            normalize_hands();
            return AccessResult::NoEvictablePage;
        }

        Node* node = make_node(key, PageState::Cold);
        // A freshly admitted cold page starts unreferenced; its first reuse
        // opens the test period and a second reuse promotes it to hot.
        node->referenced = false;
        ++cold_count_;
        normalize_hands();
        return AccessResult::Admitted;
    }

    // Pins a resident page. Pinned pages are skipped by every hand and can
    // never lose their frame. Returns false for unknown/non-resident keys.
    bool pin(const Key& key) {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        Node* node = it->second.get();
        if (node->state == PageState::NonResidentTest) return false;
        if (node->pin_count == 0) ++pinned_count_;
        ++node->pin_count;
        return true;
    }

    // Releases one pin reference. Returns false if the page is unknown or
    // currently not pinned.
    bool unpin(const Key& key) {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        Node* node = it->second.get();
        if (node->pin_count == 0) return false;
        --node->pin_count;
        if (node->pin_count == 0) --pinned_count_;
        return true;
    }

    // Marks a resident page dirty. Returns false if the key is not resident.
    bool mark_dirty(const Key& key) {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        Node* node = it->second.get();
        if (node->state == PageState::NonResidentTest) return false;
        node->dirty = true;
        return true;
    }

    // Explicitly evicts one resident, unpinned page.
    //
    // A cold page currently in its test period keeps its metadata as a
    // non-resident test node; any other node leaves the ring completely.
    // Dirty pages trigger the writeback callback first. Returns false when
    // the key is absent, non-resident, or pinned.
    bool evict(const Key& key) {
        auto it = index_.find(key);
        if (it == index_.end()) return false;
        Node* node = it->second.get();
        if (node->state == PageState::NonResidentTest || node->pin_count > 0) {
            return false;
        }
        if (node->state == PageState::Cold) {
            evict_cold(node);
        } else {
            if (node->dirty && writeback_) writeback_(*node->key);
            Node* after = node->next;
            repair_hands(node, after);
            destroy_node(node);
            --hot_count_;
            ++evictions_;
        }
        normalize_hands();
        return true;
    }

    // Advances HAND_test, terminating up to max_pages test periods.
    // Each terminated test period decrements m_c. Returns pages reclaimed.
    size_t expire_test_pages(size_t max_pages = 1) {
        size_t removed = 0;
        for (size_t i = 0; i < max_pages; ++i) {
            if (test_count_ == 0) break;
            advance_test_hand();
            ++removed;
        }
        normalize_hands();
        return removed;
    }

    // Full structural and accounting verification of every ring invariant.
    // Returns true when healthy; otherwise fills error (when provided) with a
    // human readable description of the first violation.
    bool check_invariants(std::string* error = nullptr) const {
        auto fail = [&](const char* msg) -> bool {
            if (error) *error = msg;
            return false;
        };

        if (ring_.prev == nullptr || ring_.next == nullptr) {
            return fail("sentinel has null link");
        }
        if (cold_target_ < 1 || cold_target_ > capacity_) {
            return fail("m_c out of [1, M]");
        }
        if (resident_size() > capacity_) {
            return fail("resident set exceeds capacity M");
        }
        if (test_count_ > capacity_) {
            return fail("non-resident test set exceeds capacity M");
        }

        const size_t expected = hot_count_ + cold_count_ + test_count_;
        if (index_.size() != expected) {
            return fail("index size differs from ring node counts");
        }

        size_t seen = 0;
        size_t seen_hot = 0;
        size_t seen_cold = 0;
        size_t seen_test = 0;
        size_t seen_pinned = 0;

        for (const Node* p = ring_.next; p != &ring_; p = p->next) {
            if (++seen > expected) return fail("ring cycle or count mismatch");
            if (p->prev == nullptr || p->next == nullptr) {
                return fail("dangling node link");
            }
            if (p->prev->next != p || p->next->prev != p) {
                return fail("broken doubly-linked ring");
            }
            auto it = index_.find(*p->key);
            if (it == index_.end() || it->second.get() != p) {
                return fail("ring node missing from ownership index");
            }
            switch (p->state) {
                case PageState::Hot:
                    ++seen_hot;
                    if (p->on_test) return fail("hot node carries test flag");
                    break;
                case PageState::Cold:
                    ++seen_cold;
                    break;
                case PageState::NonResidentTest:
                    ++seen_test;
                    if (!p->on_test) return fail("test node missing test flag");
                    if (p->dirty) return fail("non-resident node still dirty");
                    break;
            }
            if (p->pin_count > 0) {
                if (p->state == PageState::NonResidentTest) {
                    return fail("non-resident node is pinned");
                }
                ++seen_pinned;
            }
        }

        if (seen != expected) return fail("ring traversal count mismatch");
        if (seen_hot != hot_count_ || seen_cold != cold_count_ ||
            seen_test != test_count_) {
            return fail("per-state counters inconsistent with ring");
        }
        if (seen_pinned != pinned_count_) {
            return fail("pinned counter inconsistent with ring");
        }
        if (!hand_well_formed(hand_hot_, PageState::Hot) ||
            !hand_well_formed(hand_cold_, PageState::Cold) ||
            !hand_well_formed(hand_test_, PageState::NonResidentTest)) {
            return fail("clock hand points outside ring or at wrong state");
        }
        return true;
    }

private:
    struct Node {
        Node() = default; // Sentinel-only constructor.
        explicit Node(const Key& k) : key(k) {}
        std::optional<Key> key;
        Node* prev = nullptr;
        Node* next = nullptr;
        PageState state = PageState::Cold;
        bool referenced = false;  // R bit.
        bool on_test = false;     // In test period; always true for test nodes.
        bool dirty = false;
        uint32_t pin_count = 0;
    };

    using OwnedNode = std::unique_ptr<Node>;

    size_t ring_size() const noexcept {
        return hot_count_ + cold_count_ + test_count_;
    }

    static void link_after(Node* anchor, Node* node) {
        node->prev = anchor;
        node->next = anchor->next;
        anchor->next->prev = node;
        anchor->next = node;
    }

    static void unlink_node(Node* node) {
        node->prev->next = node->next;
        node->next->prev = node->prev;
        node->prev = nullptr;
        node->next = nullptr;
    }

    Node* make_node(const Key& key, PageState state) {
        auto owned = std::make_unique<Node>(key);
        Node* raw = owned.get();
        raw->state = state;
        index_.emplace(key, std::move(owned));
        // New nodes enter at the list head (immediately after the sentinel).
        link_after(&ring_, raw);
        return raw;
    }

    void destroy_node(Node* node) {
        unlink_node(node);
        auto it = index_.find(*node->key);
        assert(it != index_.end() && it->second.get() == node);
        index_.erase(it);
    }

    void remove_test_node(Node* node) {
        assert(node->state == PageState::NonResidentTest);
        Node* after = node->next;
        repair_hands(node, after);
        destroy_node(node);
        --test_count_;
    }

    // Keeps every hand pointing into the ring when the node under a hand is
    // removed: advance to the successor, which is always valid (possibly the
    // sentinel). No hand can ever dangle because all removals route here.
    void repair_hands(const Node* removed, Node* successor) {
        if (hand_hot_ == removed) hand_hot_ = successor;
        if (hand_cold_ == removed) hand_cold_ = successor;
        if (hand_test_ == removed) hand_test_ = successor;
    }

    // A hand is well formed if it points at the sentinel (no node of its
    // target state exists) or a live node of the matching state.
    bool hand_well_formed(const Node* hand, PageState wanted) const {
        if (hand == nullptr || hand->prev == nullptr || hand->next == nullptr) {
            return false;
        }
        if (hand == &ring_) {
            // Sentinel is legal exactly when the wanted state is absent.
            for (const Node* p = ring_.next; p != &ring_; p = p->next) {
                if (p->state == wanted) return false;
            }
            return true;
        }
        if (hand->prev->next != hand || hand->next->prev != hand) {
            return false;
        }
        if (index_.find(*hand->key) == index_.end()) return false;
        return hand->state == wanted;
    }

    // Repositions a hand to the first node of its target state at or after
    // its current position, moving clockwise; sentinel when none exists.
    void normalize_one(Node*& hand, PageState wanted) {
        Node* p = hand;
        for (size_t steps = 0, bound = ring_size() + 1; steps < bound; ++steps) {
            if (p == &ring_) {
                p = ring_.next;
            } else {
                if (p->state == wanted) {
                    hand = p;
                    return;
                }
                p = p->next;
            }
        }
        hand = &ring_;
    }

    void normalize_hands() {
        normalize_one(hand_hot_, PageState::Hot);
        normalize_one(hand_cold_, PageState::Cold);
        normalize_one(hand_test_, PageState::NonResidentTest);
    }

    // Adaptive quota (paper Section 4.4): m_c grows when reuse within a test
    // period proves cold pages are useful, shrinks when a test period expires
    // without a re-access. Always kept inside [1, M].
    void increase_cold_target() {
        if (cold_target_ < capacity_) ++cold_target_;
    }

    void decrease_cold_target() {
        if (cold_target_ > 1) --cold_target_;
    }

    void promote_cold_to_hot(Node* node) {
        assert(node->state == PageState::Cold);
        node->state = PageState::Hot;
        node->on_test = false;
        node->referenced = false;
        --cold_count_;
        ++hot_count_;
        ++resident_promotions_;
        if (hand_cold_ == node) hand_cold_ = node->next;
    }

    // HAND_test: terminate one test period. A non-resident test node leaves
    // the ring and m_c is decremented because its reuse never materialized.
    void advance_test_hand() {
        if (test_count_ == 0) {
            normalize_one(hand_test_, PageState::NonResidentTest);
            return;
        }
        if (hand_test_ == &ring_ ||
            hand_test_->state != PageState::NonResidentTest) {
            normalize_one(hand_test_, PageState::NonResidentTest);
        }
        assert(hand_test_->state == PageState::NonResidentTest);
        Node* victim = hand_test_;
        decrease_cold_target();
        ++test_expiries_;
        remove_test_node(victim);
    }

    // HAND_hot: demote one unreferenced hot page into the cold region so the
    // cold quota can be reached. Referenced hot pages earn a second chance.
    // Test nodes encountered on the way are reclaimed by HAND_test first so
    // the hot hand never rests on a non-hot node.
    void advance_hot_hand() {
        size_t bound = ring_size() + 1;
        while (bound-- > 0) {
            if (hand_hot_ == &ring_) {
                normalize_one(hand_hot_, PageState::Hot);
                if (hand_hot_ == &ring_) return;
            }
            Node* node = hand_hot_;
            switch (node->state) {
                case PageState::NonResidentTest:
                    advance_test_hand();
                    break;
                case PageState::Cold:
                    hand_hot_ = node->next;
                    break;
                case PageState::Hot:
                    if (node->pin_count > 0) {
                        hand_hot_ = node->next;
                        break;
                    }
                    if (node->referenced) {
                        node->referenced = false;
                        hand_hot_ = node->next;
                        break;
                    }
                    node->state = PageState::Cold;
                    node->referenced = false;
                    --hot_count_;
                    ++cold_count_;
                    ++hot_demotions_;
                    hand_hot_ = node->next;
                    return;
            }
        }
        normalize_hands();
    }

    // Converts a resident cold page into a non-resident test node, preserving
    // its test-period metadata. Invokes writeback for dirty pages first.
    void evict_cold(Node* node) {
        assert(node->state == PageState::Cold && node->pin_count == 0);
        if (node->dirty) {
            if (writeback_) writeback_(*node->key);
            node->dirty = false;
        }
        node->state = PageState::NonResidentTest;
        node->on_test = true;
        node->referenced = false;
        --cold_count_;
        ++test_count_;
        ++evictions_;
        if (hand_cold_ == node) hand_cold_ = node->next;
        // Boundary rule: at most M non-resident test pages, matching capacity.
        while (test_count_ > capacity_) {
            advance_test_hand();
        }
    }

    // HAND_cold: produce one frame from the cold region.
    //
    // Referenced cold pages are given a second chance: the first post-admission
    // sighting starts the test period; a sighting during the test period proves
    // short reuse distance and promotes the page to hot (m_c grows). An
    // unreferenced, unpinned cold page is evicted. Pinned pages are skipped.
    // Returns false after at most one full ring scan without producing a frame.
    bool advance_cold_hand_evict() {
        if (cold_count_ == 0) {
            normalize_one(hand_cold_, PageState::Cold);
            return false;
        }
        if (hand_cold_ == &ring_ || hand_cold_->state != PageState::Cold) {
            normalize_one(hand_cold_, PageState::Cold);
        }

        size_t bound = ring_size() + 1;
        while (bound-- > 0) {
            if (hand_cold_ == &ring_) {
                normalize_one(hand_cold_, PageState::Cold);
                if (hand_cold_ == &ring_) return false;
            }
            Node* node = hand_cold_;
            switch (node->state) {
                case PageState::Hot:
                case PageState::NonResidentTest:
                    hand_cold_ = node->next;
                    break;
                case PageState::Cold:
                    if (node->pin_count > 0) {
                        hand_cold_ = node->next;
                        break;
                    }
                    if (node->referenced) {
                        node->referenced = false;
                        if (!node->on_test) {
                            // Start the test period; cold page stays resident.
                            node->on_test = true;
                            hand_cold_ = node->next;
                        } else {
                            // Re-accessed while already under test -> hot.
                            increase_cold_target();
                            promote_cold_to_hot(node);
                        }
                        break;
                    }
                    // Unreferenced cold page: replacement victim.
                    if (node->on_test) {
                        // Enters its non-resident portion of the test period.
                        evict_cold(node);
                    } else {
                        // Never tested: no reuse signal worth retaining.
                        if (node->dirty && writeback_) writeback_(*node->key);
                        Node* after = node->next;
                        repair_hands(node, after);
                        destroy_node(node);
                        --cold_count_;
                        ++evictions_;
                    }
                    normalize_hands();
                    return true;
            }
        }
        normalize_hands();
        return false;
    }

    // Frees exactly one resident frame. HAND_cold drives replacement; HAND_hot
    // refills the cold region toward m_c whenever the cold hand stalls.
    bool reclaim_one_frame() {
        if (resident_size() == 0) return false;
        size_t rounds = 0;
        const size_t max_rounds = ring_size() * 2 + 4;
        size_t last_cold = cold_count_ + 1;
        size_t last_hot = hot_count_ + 1;
        while (rounds++ < max_rounds) {
            if (cold_count_ > 0 && advance_cold_hand_evict()) {
                normalize_hands();
                return true;
            }
            // No cold victim this round. If the whole resident set is pinned
            // no hand can make progress; fail without mutating state.
            if (pinned_count_ >= resident_size()) {
                normalize_hands();
                return false;
            }
            if (hot_count_ == 0) {
                // Only pinned cold pages can remain.
                return false;
            }
            // Demote one unreferenced hot page to enlarge the cold region so
            // HAND_cold gets an unpinned victim on the next round.
            advance_hot_hand();
            if (cold_count_ == last_cold && hot_count_ == last_hot) {
                // The hot hand could not demote anything (all hot pages are
                // pinned or referenced). One more cold-hand pass gives any
                // referenced pages a final chance; if that stalls, give up.
                if (!advance_cold_hand_evict()) {
                    normalize_hands();
                    return false;
                }
                normalize_hands();
                return true;
            }
            last_cold = cold_count_;
            last_hot = hot_count_;
        }
        normalize_hands();
        return false;
    }

    // Non-resident test hit: the page's short reuse distance is confirmed, so
    // it returns as a hot page and m_c grows (paper Section 4.4).
    AccessResult handle_non_resident_hit(Node* node) {
        assert(node->state == PageState::NonResidentTest);
        const Key key = *node->key;
        if (resident_size() >= capacity_ && !reclaim_one_frame()) {
            normalize_hands();
            return AccessResult::NoEvictablePage;
        }
        // Reclaim may have removed this very test node (HAND_test cap), so
        // re-resolve through the ownership index instead of trusting node.
        auto it = index_.find(key);
        if (it != index_.end() &&
            it->second->state == PageState::NonResidentTest) {
            remove_test_node(it->second.get());
        }
        Node* reloaded = make_node(key, PageState::Hot);
        reloaded->referenced = true;
        reloaded->on_test = false;
        ++hot_count_;
        ++test_hits_;
        increase_cold_target();
        normalize_hands();
        return AccessResult::PromotedFromTest;
    }

    size_t capacity_;
    size_t cold_target_;  // m_c, always clamped to [1, capacity_].
    size_t hot_count_ = 0;
    size_t cold_count_ = 0;
    size_t test_count_ = 0;
    size_t pinned_count_ = 0;
    uint64_t evictions_ = 0;
    uint64_t resident_promotions_ = 0;
    uint64_t test_hits_ = 0;
    uint64_t test_expiries_ = 0;
    uint64_t hot_demotions_ = 0;

    Node ring_;  // Sentinel; its own prev/next form the circular list.
    Node* hand_hot_;
    Node* hand_cold_;
    Node* hand_test_;

    std::unordered_map<Key, OwnedNode, Hash, KeyEqual> index_;
    WritebackCallback writeback_;
};

} // namespace clockpro
