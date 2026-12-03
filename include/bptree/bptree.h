// SPDX-License-Identifier: MIT
//
// bptree.h - embeddable, dependency-free C++17 B+ tree.
//
// Invariant convention (see README.md for the full discussion):
//   * A leaf node holds between 1 and `order` key/value entries.
//   * An internal node holds between 1 and `order` separator keys and
//     therefore between 2 and `order + 1` child pointers.
//   * Every non-root node keeps at least minElems() = ceil(order/2)
//     elements (leaf entries or internal keys).
//   * With this convention a legal 50/50 split exists only for an even
//     `order`, so the tree requires an even order >= 4.

#ifndef BPTREE_BPTREE_H
#define BPTREE_BPTREE_H

#include <cstddef>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace bptree {

enum class DuplicatePolicy {
    Error,
    Aggregate,
};

enum class ErrorCode {
    Ok,
    InvalidArgument,
    DuplicateKey,
    UnsortedInput,
    MergeFailed,
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const { return code == ErrorCode::Ok; }
    explicit operator bool() const { return ok(); }

    static Status success() { return {}; }
    static Status make(ErrorCode c, std::string msg) {
        return Status{c, std::move(msg)};
    }
};

template <class K, class V, class Compare = std::less<K>>
class BPTree {
public:
    using KeyType = K;
    using ValueType = V;
    using KeyCompare = Compare;
    using MergeFn = std::function<V(const V&, const V&)>;
    using Visitor = std::function<void(const K&, const V&)>;

    BPTree(unsigned order, DuplicatePolicy dup = DuplicatePolicy::Error,
           MergeFn merge = nullptr, Compare comp = Compare{})
        : order_(order),
          minElems_((order + 1U) / 2U),
          dupPolicy_(dup),
          mergeFn_(std::move(merge)),
          comp_(std::move(comp)),
          root_(nullptr),
          leftmostLeaf_(nullptr),
          size_(0) {
        if (order < 4U || (order & 1U) != 0U) {
            throw std::invalid_argument(
                "BPTree: order must be an even value >= 4");
        }
        if (dupPolicy_ == DuplicatePolicy::Aggregate && !mergeFn_) {
            throw std::invalid_argument(
                "BPTree: Aggregate policy requires a merge function");
        }
    }

    BPTree(const BPTree&) = delete;
    BPTree& operator=(const BPTree&) = delete;

    BPTree(BPTree&& other) noexcept
        : order_(other.order_),
          minElems_(other.minElems_),
          dupPolicy_(other.dupPolicy_),
          mergeFn_(std::move(other.mergeFn_)),
          comp_(std::move(other.comp_)),
          root_(other.root_),
          leftmostLeaf_(other.leftmostLeaf_),
          size_(other.size_) {
        other.root_ = nullptr;
        other.leftmostLeaf_ = nullptr;
        other.size_ = 0;
    }

    BPTree& operator=(BPTree&& other) noexcept {
        if (this != &other) {
            destroyTree();
            order_ = other.order_;
            minElems_ = other.minElems_;
            dupPolicy_ = other.dupPolicy_;
            mergeFn_ = std::move(other.mergeFn_);
            comp_ = std::move(other.comp_);
            root_ = other.root_;
            leftmostLeaf_ = other.leftmostLeaf_;
            size_ = other.size_;
            other.root_ = nullptr;
            other.leftmostLeaf_ = nullptr;
            other.size_ = 0;
        }
        return *this;
    }

    ~BPTree() { destroyTree(); }

    unsigned order() const { return order_; }
    unsigned minElems() const { return minElems_; }
    DuplicatePolicy duplicatePolicy() const { return dupPolicy_; }

    // Height in edges: empty tree / single leaf -> 0.
    std::size_t height() const {
        if (!root_) return 0;
        std::size_t h = 0;
        const Node* node = root_;
        while (!node->isLeaf) {
            node = static_cast<const InternalNode*>(node)->children.front();
            ++h;
        }
        return h;
    }

    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    void clear() {
        destroyTree();
        root_ = nullptr;
        leftmostLeaf_ = nullptr;
        size_ = 0;
    }

    // ---- Point lookups ------------------------------------------------

    const V* find(const K& key) const {
        const LeafNode* leaf = findLeaf(key);
        if (!leaf) return nullptr;
        std::size_t pos = lowerBoundLeaf(leaf, key);
        if (pos < leaf->entries.size() &&
            equivalent(key, leaf->entries[pos].first)) {
            return &leaf->entries[pos].second;
        }
        return nullptr;
    }

    bool contains(const K& key) const { return find(key) != nullptr; }

    // Visit every stored key in the closed range [lower, upper].
    void rangeScan(const K& lower, const K& upper,
                   const Visitor& visitor) const {
        if (comp_(upper, lower)) return;
        const LeafNode* leaf = findLeaf(lower);
        if (!leaf) return;
        std::size_t pos = lowerBoundLeaf(leaf, lower);
        while (leaf) {
            for (std::size_t i = pos; i < leaf->entries.size(); ++i) {
                const K& key = leaf->entries[i].first;
                if (comp_(upper, key)) return;
                visitor(key, leaf->entries[i].second);
            }
            leaf = static_cast<const LeafNode*>(leaf->next);
            pos = 0;
        }
    }

    // Visit every stored key >= lower (open-ended half range).
    void rangeScanFrom(const K& lower, const Visitor& visitor) const {
        const LeafNode* leaf = findLeaf(lower);
        if (!leaf) return;
        std::size_t pos = lowerBoundLeaf(leaf, lower);
        while (leaf) {
            for (std::size_t i = pos; i < leaf->entries.size(); ++i) {
                visitor(leaf->entries[i].first, leaf->entries[i].second);
            }
            leaf = static_cast<const LeafNode*>(leaf->next);
            pos = 0;
        }
    }

    // Visit every stored key in ascending order.
    void forEach(const Visitor& visitor) const {
        const LeafNode* leaf = leftmostLeaf_;
        while (leaf) {
            for (const auto& kv : leaf->entries) visitor(kv.first, kv.second);
            leaf = static_cast<const LeafNode*>(leaf->next);
        }
    }

    // ---- Incremental mutation -----------------------------------------

    Status insert(const K& key, const V& value) {
        if (!root_) {
            auto* leaf = newLeaf();
            root_ = leaf;
            leftmostLeaf_ = leaf;
            leaf->entries.emplace_back(key, value);
            size_ = 1;
            return Status::success();
        }

        std::vector<InternalNode*> parents;
        std::vector<std::size_t> childIdx;
        LeafNode* leaf = findLeafPath(key, parents, childIdx);
        std::size_t pos = lowerBoundLeaf(leaf, key);
        if (pos < leaf->entries.size() &&
            equivalent(key, leaf->entries[pos].first)) {
            if (dupPolicy_ == DuplicatePolicy::Error) {
                return Status::make(ErrorCode::DuplicateKey,
                                    "insert: key already exists");
            }
            leaf->entries[pos].second =
                mergeFn_(leaf->entries[pos].second, value);
            return Status::success();
        }

        leaf->entries.emplace(
            leaf->entries.begin() + static_cast<std::ptrdiff_t>(pos), key,
            value);
        ++size_;
        if (leaf->entries.size() <= order_) return Status::success();

        splitLeaf(leaf, parents);
        return Status::success();
    }

    Status erase(const K& key) {
        if (!root_) return Status::success();

        std::vector<InternalNode*> parents;
        std::vector<std::size_t> childIdx;
        LeafNode* leaf = findLeafPath(key, parents, childIdx);
        std::size_t pos = lowerBoundLeaf(leaf, key);
        if (pos >= leaf->entries.size() ||
            !equivalent(key, leaf->entries[pos].first)) {
            return Status::success();
        }
        leaf->entries.erase(leaf->entries.begin() +
                            static_cast<std::ptrdiff_t>(pos));
        --size_;

        if (leaf == root_) {
            if (leaf->entries.empty()) {
                delete root_;
                root_ = nullptr;
                leftmostLeaf_ = nullptr;
            }
            return Status::success();
        }
        if (leaf->entries.size() >= minElems_) return Status::success();

        rebalanceAfterErase(leaf, parents);
        return Status::success();
    }

    // ---- Full-tree invariant checker ----------------------------------

    // Returns a non-Ok status on the first violated invariant: absolute
    // balance (all leaves at one depth), occupancy bounds, sorted separator
    // keys, parent/child routing, sibling chain integrity, entry count.
    Status verify() const {
        if (!root_) {
            if (leftmostLeaf_ || size_ != 0) {
                return fail("verify: empty tree with stale leaf/size state");
            }
            return Status::success();
        }
        if (root_->parent) return fail("verify: root parent is not null");

        std::size_t leafDepth = 0;
        const Node* node = root_;
        while (!node->isLeaf) {
            node = static_cast<const InternalNode*>(node)->children.front();
            ++leafDepth;
        }

        std::size_t counted = 0;
        Status s = verifyNode(root_, 0, leafDepth, counted);
        if (!s.ok()) return s;
        if (counted != size_) {
            return fail("verify: size mismatch (stored " +
                        std::to_string(size_) + ", counted " +
                        std::to_string(counted) + ")");
        }
        return verifyLeafChain();
    }

#ifdef BPTREE_DEBUG_DUMP
    void debugDump() const;
#endif

private:
    template <class, class, class, class>
    friend struct BulkLoader;

    using Entry = std::pair<K, V>;

    struct Node;
    struct LeafNode;
    struct InternalNode;

    struct Node {
        bool isLeaf = true;
        Node* parent = nullptr;
        Node* prev = nullptr;
        Node* next = nullptr;

        virtual ~Node() = default;
    };

    struct LeafNode : Node {
        std::vector<Entry> entries;
    };

    struct InternalNode : Node {
        std::vector<K> keys;
        std::vector<Node*> children;

        InternalNode() { this->isLeaf = false; }
    };

    unsigned order_;
    unsigned minElems_;
    DuplicatePolicy dupPolicy_;
    MergeFn mergeFn_;
    Compare comp_;
    Node* root_;
    LeafNode* leftmostLeaf_;
    std::size_t size_;

    static Status fail(std::string msg) {
        return Status::make(ErrorCode::InvalidArgument, std::move(msg));
    }

    bool equivalent(const K& a, const K& b) const {
        return !comp_(a, b) && !comp_(b, a);
    }

    LeafNode* newLeaf() const { return new LeafNode(); }
    InternalNode* newInternal() const { return new InternalNode(); }

    void destroyTree() {
        if (!root_) return;
        std::vector<Node*> stack;
        stack.push_back(root_);
        while (!stack.empty()) {
            Node* node = stack.back();
            stack.pop_back();
            if (!node->isLeaf) {
                auto* internal = static_cast<InternalNode*>(node);
                for (Node* child : internal->children) stack.push_back(child);
            }
            delete node;
        }
    }

    std::size_t lowerBoundLeaf(const LeafNode* leaf, const K& key) const {
        std::size_t lo = 0;
        std::size_t hi = leaf->entries.size();
        while (lo < hi) {
            std::size_t mid = lo + (hi - lo) / 2;
            if (comp_(leaf->entries[mid].first, key)) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return lo;
    }

    // First key reachable through a subtree.
    const K& minKey(const Node* node) const {
        const Node* cur = node;
        while (!cur->isLeaf) {
            cur = static_cast<const InternalNode*>(cur)->children.front();
        }
        return static_cast<const LeafNode*>(cur)->entries.front().first;
    }

    // Recompute every separator of an internal node from its children.
    void refreshKeys(InternalNode* internal) const {
        internal->keys.clear();
        for (std::size_t i = 1; i < internal->children.size(); ++i) {
            internal->keys.push_back(minKey(internal->children[i]));
        }
    }

    const LeafNode* findLeaf(const K& key) const {
        if (!root_) return nullptr;
        const Node* node = root_;
        while (!node->isLeaf) {
            const auto* internal = static_cast<const InternalNode*>(node);
            std::size_t idx = 0;
            while (idx < internal->keys.size() &&
                   !comp_(key, internal->keys[idx])) {
                ++idx;
            }
            node = internal->children[idx];
        }
        return static_cast<const LeafNode*>(node);
    }

    // Mutable lookup that also records the ancestor chain and, for each
    // ancestor, the index of the child descended through.
    LeafNode* findLeafPath(const K& key,
                           std::vector<InternalNode*>& parents,
                           std::vector<std::size_t>& childIdx) const {
        Node* node = root_;
        while (!node->isLeaf) {
            auto* internal = static_cast<InternalNode*>(node);
            std::size_t idx = 0;
            while (idx < internal->keys.size() &&
                   !comp_(key, internal->keys[idx])) {
                ++idx;
            }
            parents.push_back(internal);
            childIdx.push_back(idx);
            node = internal->children[idx];
        }
        return static_cast<LeafNode*>(node);
    }

    // Split an over-full leaf (order + 1 entries) into two leaves and
    // propagate the new separator upward, splitting internal nodes as
    // required.
    void splitLeaf(LeafNode* leaf,
                   const std::vector<InternalNode*>& parents) {
        LeafNode* right = newLeaf();
        right->parent = leaf->parent;
        right->prev = leaf;
        right->next = leaf->next;
        if (leaf->next) leaf->next->prev = right;
        leaf->next = right;

        std::size_t split = (leaf->entries.size() + 1) / 2;
        right->entries.assign(leaf->entries.begin() +
                                  static_cast<std::ptrdiff_t>(split),
                              leaf->entries.end());
        leaf->entries.resize(split);
        K sep = right->entries.front().first;

        insertIntoParent(leaf, right, sep, parents);
    }

    // Insert `right` next to `left` in their common parent, adding sep.
    void insertIntoParent(Node* left, Node* right, const K& sep,
                          const std::vector<InternalNode*>& parents) {
        InternalNode* parent = static_cast<InternalNode*>(left->parent);
        if (!parent) {
            auto* newRoot = newInternal();
            newRoot->children = {left, right};
            newRoot->keys = {sep};
            left->parent = newRoot;
            right->parent = newRoot;
            root_ = newRoot;
            return;
        }

        std::size_t idx = 0;
        while (idx < parent->children.size() &&
               parent->children[idx] != left) {
            ++idx;
        }
        parent->children.insert(
            parent->children.begin() +
                static_cast<std::ptrdiff_t>(idx + 1),
            right);
        parent->keys.insert(parent->keys.begin() +
                                static_cast<std::ptrdiff_t>(idx),
                            sep);
        right->parent = parent;

        if (parent->keys.size() <= order_) return;
        splitInternal(parent, parents);
    }

    // Split an over-full internal node (order + 1 keys, order + 2
    // children).  The middle key is pushed into the parent.
    void splitInternal(InternalNode* node,
                       const std::vector<InternalNode*>& parents) {
        std::size_t mid = node->keys.size() / 2;
        K upKey = node->keys[mid];

        InternalNode* right = newInternal();
        right->parent = node->parent;
        right->prev = node;
        right->next = node->next;
        if (node->next) node->next->prev = right;
        node->next = right;

        right->keys.assign(node->keys.begin() +
                               static_cast<std::ptrdiff_t>(mid + 1),
                           node->keys.end());
        right->children.assign(node->children.begin() +
                                   static_cast<std::ptrdiff_t>(mid + 1),
                               node->children.end());
        for (Node* child : right->children) child->parent = right;

        node->keys.resize(mid);
        node->children.resize(mid + 1);

        insertIntoParent(node, right, upKey, parents);
    }

    // Restore the minimum-occupancy invariant after an entry/key removal.
    // `under` is the under-full node; `parents` is its ancestor chain.
    void rebalanceAfterErase(Node* under,
                             std::vector<InternalNode*>& parents) {
        while (true) {
            InternalNode* parent = static_cast<InternalNode*>(under->parent);
            if (!parent) {
                // Root underflow: a one-child internal root collapses.
                if (!under->isLeaf &&
                    static_cast<InternalNode*>(under)->children.size() == 1) {
                    auto* oldRoot = static_cast<InternalNode*>(under);
                    root_ = oldRoot->children.front();
                    root_->parent = nullptr;
                    root_->prev = nullptr;
                    root_->next = nullptr;
                    delete oldRoot;
                }
                return;
            }

            std::size_t idx = 0;
            while (parent->children[idx] != under) ++idx;
            Node* leftSib = idx > 0 ? parent->children[idx - 1] : nullptr;
            Node* rightSib =
                idx + 1 < parent->children.size()
                    ? parent->children[idx + 1]
                    : nullptr;

            if (under->isLeaf) {
                auto* leaf = static_cast<LeafNode*>(under);
                auto* leftLeaf =
                    leftSib ? static_cast<LeafNode*>(leftSib) : nullptr;
                auto* rightLeaf =
                    rightSib ? static_cast<LeafNode*>(rightSib) : nullptr;

                if (leftLeaf && leftLeaf->entries.size() > minElems_) {
                    leaf->entries.insert(leaf->entries.begin(),
                                         leftLeaf->entries.back());
                    leftLeaf->entries.pop_back();
                    parent->keys[idx - 1] =
                        leaf->entries.front().first;
                    return;
                }
                if (rightLeaf && rightLeaf->entries.size() > minElems_) {
                    leaf->entries.push_back(rightLeaf->entries.front());
                    rightLeaf->entries.erase(rightLeaf->entries.begin());
                    parent->keys[idx] =
                        rightLeaf->entries.front().first;
                    return;
                }
                if (leftLeaf) {
                    mergeLeaves(leftLeaf, leaf);
                    removeChild(parent, idx);
                } else {
                    mergeLeaves(leaf, rightLeaf);
                    removeChild(parent, idx + 1);
                }
            } else {
                auto* internal = static_cast<InternalNode*>(under);
                auto* leftInternal =
                    leftSib ? static_cast<InternalNode*>(leftSib) : nullptr;
                auto* rightInternal =
                    rightSib ? static_cast<InternalNode*>(rightSib) : nullptr;

                if (leftInternal &&
                    leftInternal->keys.size() > minElems_) {
                    Node* moved = leftInternal->children.back();
                    leftInternal->children.pop_back();
                    K leftSep = leftInternal->keys.back();
                    leftInternal->keys.pop_back();
                    internal->children.insert(internal->children.begin(),
                                              moved);
                    moved->parent = internal;
                    internal->keys.insert(
                        internal->keys.begin(),
                        parent->keys[idx - 1]);
                    parent->keys[idx - 1] = leftSep;
                    return;
                }
                if (rightInternal &&
                    rightInternal->keys.size() > minElems_) {
                    Node* moved = rightInternal->children.front();
                    rightInternal->children.erase(
                        rightInternal->children.begin());
                    K rightSep = rightInternal->keys.front();
                    rightInternal->keys.erase(rightInternal->keys.begin());
                    internal->children.push_back(moved);
                    moved->parent = internal;
                    internal->keys.push_back(parent->keys[idx]);
                    parent->keys[idx] = rightSep;
                    return;
                }
                if (leftInternal) {
                    mergeInternal(leftInternal, internal,
                                  parent->keys[idx - 1]);
                    removeChild(parent, idx);
                } else {
                    mergeInternal(internal, rightInternal,
                                  parent->keys[idx]);
                    removeChild(parent, idx + 1);
                }
            }

            if (parent == root_) {
                if (parent->children.size() == 1) {
                    root_ = parent->children.front();
                    root_->parent = nullptr;
                    root_->prev = nullptr;
                    root_->next = nullptr;
                    delete parent;
                }
                return;
            }
            if (parent->keys.size() >= minElems_) return;
            under = parent;
            parents.pop_back();
        }
    }

    static void mergeLeaves(LeafNode* left, LeafNode* right) {
        left->entries.insert(left->entries.end(), right->entries.begin(),
                             right->entries.end());
        left->next = right->next;
        if (right->next) right->next->prev = left;
        delete right;
    }

    void mergeInternal(InternalNode* left, InternalNode* right,
                       const K& separator) {
        left->keys.push_back(separator);
        left->keys.insert(left->keys.end(), right->keys.begin(),
                          right->keys.end());
        for (Node* child : right->children) {
            child->parent = left;
            left->children.push_back(child);
        }
        left->next = right->next;
        if (right->next) right->next->prev = left;
        delete right;
    }

    // Detach child `childIdx` from `parent`, dropping the separator that
    // precedes it.
    void removeChild(InternalNode* parent, std::size_t childIdx) {
        if (childIdx > 0) {
            parent->keys.erase(parent->keys.begin() +
                               static_cast<std::ptrdiff_t>(childIdx - 1));
        } else {
            parent->keys.erase(parent->keys.begin());
        }
        parent->children.erase(
            parent->children.begin() +
            static_cast<std::ptrdiff_t>(childIdx));
    }

    Status verifyNode(const Node* node, std::size_t depth,
                      std::size_t leafDepth,
                      std::size_t& entryCount) const {
        if (node->isLeaf) {
            const auto* leaf = static_cast<const LeafNode*>(node);
            if (depth != leafDepth) {
                return fail("verify: leaf depth differs (tree unbalanced)");
            }
            if (leaf->entries.empty()) {
                return fail("verify: empty leaf node");
            }
            if (node != root_ && leaf->entries.size() < minElems_) {
                return fail("verify: leaf underflow (below ceil(order/2))");
            }
            if (leaf->entries.size() > order_) {
                return fail("verify: leaf overflow (above order)");
            }
            for (std::size_t i = 1; i < leaf->entries.size(); ++i) {
                if (!comp_(leaf->entries[i - 1].first,
                           leaf->entries[i].first)) {
                    return fail("verify: leaf keys not strictly ordered");
                }
            }
            entryCount += leaf->entries.size();
            return Status::success();
        }

        const auto* internal = static_cast<const InternalNode*>(node);
        if (internal->children.size() != internal->keys.size() + 1) {
            return fail("verify: internal keys != children - 1");
        }
        if (node != root_ && internal->keys.size() < minElems_) {
            return fail("verify: internal node underflow");
        }
        if (internal->keys.size() > order_) {
            return fail("verify: internal node overflow");
        }
        if (node == root_ && internal->children.size() < 2) {
            return fail("verify: internal root has fewer than 2 children");
        }
        for (std::size_t i = 1; i < internal->keys.size(); ++i) {
            if (!comp_(internal->keys[i - 1], internal->keys[i])) {
                return fail("verify: separator keys not strictly ordered");
            }
        }
        for (std::size_t i = 0; i < internal->children.size(); ++i) {
            const Node* child = internal->children[i];
            if (child->parent != node) {
                return fail("verify: child parent pointer mismatch");
            }
            const K& routed = minKey(child);
            if (i > 0 && !equivalent(internal->keys[i - 1], routed)) {
                return fail(
                    "verify: separator does not match child minimum key");
            }
            if (i > 0 && comp_(routed, internal->keys[i - 1])) {
                return fail("verify: child minimum below separator");
            }
            Status s =
                verifyNode(child, depth + 1, leafDepth, entryCount);
            if (!s.ok()) return s;
        }
        return Status::success();
    }

    Status verifyLeafChain() const {
        const LeafNode* leaf = leftmostLeaf_;
        const LeafNode* prev = nullptr;
        std::size_t chainCount = 0;
        while (leaf) {
            if (leaf->prev != prev) {
                return fail("verify: leaf prev pointer mismatch");
            }
            if (prev && prev->next != leaf) {
                return fail("verify: leaf next pointer mismatch");
            }
            if (prev) {
                const K& lastLeft = prev->entries.back().first;
                const K& firstRight = leaf->entries.front().first;
                if (!comp_(lastLeft, firstRight)) {
                    return fail(
                        "verify: leaf chain not globally key ordered");
                }
            }
            prev = leaf;
            leaf = static_cast<const LeafNode*>(leaf->next);
            ++chainCount;
            if (chainCount > size_ + 1) {
                return fail("verify: leaf chain cycle or runaway");
            }
        }
        if (chainCount == 0) {
            return fail("verify: no leaf reachable from leftmost pointer");
        }

        // Every leaf reachable through the tree must be on the chain.
        std::vector<const Node*> stack;
        stack.push_back(root_);
        std::size_t treeLeaves = 0;
        while (!stack.empty()) {
            const Node* node = stack.back();
            stack.pop_back();
            if (node->isLeaf) {
                ++treeLeaves;
            } else {
                const auto* internal = static_cast<const InternalNode*>(node);
                for (auto it = internal->children.rbegin();
                     it != internal->children.rend(); ++it) {
                    stack.push_back(*it);
                }
            }
        }
        if (treeLeaves != chainCount) {
            return fail(
                "verify: leaf chain length differs from tree leaf count");
        }

        // Sibling pointers on every internal level must form one chain.
        return verifyInternalSiblings();
    }

    Status verifyInternalSiblings() const {
        std::vector<const Node*> level;
        level.push_back(root_);
        while (!level.empty() && !level.front()->isLeaf) {
            // Level order: walk the sibling chain starting at the leftmost
            // node of this depth and compare it against a breadth-first
            // enumeration derived from the parents.
            std::vector<const Node*> nextLevel;
            for (const Node* node : level) {
                const auto* internal =
                    static_cast<const InternalNode*>(node);
                for (const Node* child : internal->children) {
                    nextLevel.push_back(child);
                }
            }
            for (std::size_t i = 0; i < nextLevel.size(); ++i) {
                const Node* expectPrev =
                    i > 0 ? nextLevel[i - 1] : nullptr;
                const Node* expectNext =
                    i + 1 < nextLevel.size() ? nextLevel[i + 1] : nullptr;
                if (nextLevel[i]->prev != expectPrev ||
                    nextLevel[i]->next != expectNext) {
                    return fail(
                        "verify: internal-level sibling pointer error");
                }
            }
            level = std::move(nextLevel);
        }
        return Status::success();
    }
};

}  // namespace bptree

#endif  // BPTREE_BPTREE_H
