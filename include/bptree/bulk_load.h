// SPDX-License-Identifier: MIT
//
// bulk_load.h - bottom-up, sorted-stream B+ tree bulk loading.
//
// The loader drains a non-decreasing key stream, packs leaves to the target
// fill factor, performs an exact last-two-pages rebalance so the rightmost
// page can never underflow, then repeats level by level over child nodes
// until a single root remains.

#ifndef BPTREE_BULK_LOAD_H
#define BPTREE_BULK_LOAD_H

#include <algorithm>
#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

#include "bptree.h"

namespace bptree {

// Pull-based sorted stream.  next() returns false at end of stream.
template <class K, class V>
struct EntryStream {
    virtual ~EntryStream() = default;
    virtual bool next(K& key, V& value) = 0;
};

// Adapts any forward iterator range of std::pair<K,V>-like elements.
template <class Iterator, class K, class V>
class IteratorStream : public EntryStream<K, V> {
public:
    IteratorStream(Iterator first, Iterator last)
        : current_(first), last_(last) {}

    bool next(K& key, V& value) override {
        if (current_ == last_) return false;
        key = current_->first;
        value = current_->second;
        ++current_;
        return true;
    }

private:
    Iterator current_;
    Iterator last_;
};

// K-way merge of individually sorted streams (external merge-sort driver).
// Equal keys are emitted consecutively in source order; the loader's
// duplicate policy decides how they combine.
template <class K, class V, class Compare = std::less<K>>
class KWayMerger : public EntryStream<K, V> {
public:
    KWayMerger(std::vector<EntryStream<K, V>*> sources,
               Compare comp = Compare{})
        : sources_(std::move(sources)), comp_(std::move(comp)) {
        for (std::size_t i = 0; i < sources_.size(); ++i) {
            K key;
            V value;
            if (sources_[i]->next(key, value)) {
                heap_.push_back(HeapItem{std::move(key), std::move(value), i});
            }
        }
        heapify();
    }

    bool next(K& key, V& value) override {
        if (heap_.empty()) return false;
        std::pop_heap(heap_.begin(), heap_.end(), heapLess_);
        HeapItem item = std::move(heap_.back());
        heap_.pop_back();

        key = item.key;
        value = item.value;

        K nextKey;
        V nextValue;
        if (sources_[item.source]->next(nextKey, nextValue)) {
            heap_.push_back(HeapItem{std::move(nextKey),
                                     std::move(nextValue), item.source});
            std::push_heap(heap_.begin(), heap_.end(), heapLess_);
        }
        return true;
    }

private:
    struct HeapItem {
        K key;
        V value;
        std::size_t source;
    };

    // std::heaps are max-heaps, so the comparator orders items so the
    // smallest key (smallest source id on ties) lands at the back.
    struct ItemGreater {
        const Compare* comp;
        bool operator()(const HeapItem& a, const HeapItem& b) const {
            if ((*comp)(b.key, a.key)) return true;
            if ((*comp)(a.key, b.key)) return false;
            return b.source < a.source;
        }
    };

    void heapify() {
        heapLess_ = ItemGreater{&comp_};
        std::make_heap(heap_.begin(), heap_.end(), heapLess_);
    }

    std::vector<EntryStream<K, V>*> sources_;
    std::vector<HeapItem> heap_;
    Compare comp_;
    ItemGreater heapLess_{nullptr};
};

// Sort an in-memory collection before bulk loading (small-data counterpart
// of the external merge-sort path).
template <class K, class V, class Compare = std::less<K>>
void sortEntries(std::vector<std::pair<K, V>>& entries,
                 Compare comp = Compare{}) {
    std::sort(entries.begin(), entries.end(),
              [&comp](const std::pair<K, V>& a,
                      const std::pair<K, V>& b) {
                  return comp(a.first, b.first);
              });
}

template <class K, class V, class Compare = std::less<K>,
          class Merge = std::function<V(const V&, const V&)>>
struct BulkLoader {
    using Tree = BPTree<K, V, Compare>;
    using Leaf = typename Tree::LeafNode;
    using Internal = typename Tree::InternalNode;
    using Node = typename Tree::Node;
    using Entry = std::pair<K, V>;

    // Build into `tree`, replacing any previous contents.  fillFactor is
    // clamped to [0.5, 1.0] and the per-page target is rounded.
    static Status load(Tree& tree, EntryStream<K, V>& stream,
                       double fillFactor) {
        if (fillFactor < 0.5) fillFactor = 0.5;
        if (fillFactor > 1.0) fillFactor = 1.0;

        tree.clear();
        unsigned target = targetCount(tree, fillFactor);

        std::vector<Leaf*> leaves;
        Status s = buildLeaves(tree, stream, target, leaves);
        if (!s.ok()) {
            tree.clear();
            return s;
        }
        if (leaves.empty()) return Status::success();

        linkSiblings(leaves);
        tree.leftmostLeaf_ = leaves.front();
        tree.size_ = countEntries(leaves);

        std::vector<Node*> current(leaves.begin(), leaves.end());
        while (current.size() > 1) {
            std::vector<Node*> nextLevel;
            s = buildLevel(tree, current, target, nextLevel);
            if (!s.ok()) {
                tree.clear();
                return s;
            }
            linkSiblings(nextLevel);
            current = std::move(nextLevel);
        }

        tree.root_ = current.front();
        return tree.verify();
    }

    static Status loadFromSorted(Tree& tree,
                                 const std::vector<Entry>& entries,
                                 double fillFactor) {
        IteratorStream<typename std::vector<Entry>::const_iterator, K, V>
            source(entries.begin(), entries.end());
        return load(tree, source, fillFactor);
    }

private:
    static unsigned targetCount(const Tree& tree, double fillFactor) {
        unsigned wanted = static_cast<unsigned>(
            fillFactor * static_cast<double>(tree.order_));
        if (wanted < tree.minElems_) wanted = tree.minElems_;
        if (wanted > tree.order_) wanted = tree.order_;
        return wanted;
    }

    static std::size_t countEntries(const std::vector<Leaf*>& leaves) {
        std::size_t total = 0;
        for (const Leaf* leaf : leaves) total += leaf->entries.size();
        return total;
    }

    template <class NodeType>
    static void linkSiblings(std::vector<NodeType*>& nodes) {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            nodes[i]->prev = i > 0 ? nodes[i - 1] : nullptr;
            nodes[i]->next =
                i + 1 < nodes.size() ? nodes[i + 1] : nullptr;
        }
    }

    static const K& minKeyOf(const Node* node) {
        const Node* cur = node;
        while (!cur->isLeaf) {
            cur = static_cast<const Internal*>(cur)->children.front();
        }
        return static_cast<const Leaf*>(cur)->entries.front().first;
    }

    static Status buildLeaves(Tree& tree, EntryStream<K, V>& stream,
                              unsigned target,
                              std::vector<Leaf*>& leaves) {
        Leaf* leaf = tree.newLeaf();
        K key;
        V value;
        bool have = stream.next(key, value);

        while (have) {
            K curKey = std::move(key);
            V curValue = std::move(value);
            have = stream.next(key, value);

            // Fold every run of equivalent keys into one entry.
            while (have && tree.equivalent(curKey, key)) {
                if (tree.dupPolicy_ == DuplicatePolicy::Error) {
                    delete leaf;
                    for (Leaf* done : leaves) delete done;
                    return Status::make(
                        ErrorCode::DuplicateKey,
                        "bulk load: duplicate key encountered");
                }
                if (!tree.mergeFn_) {
                    delete leaf;
                    for (Leaf* done : leaves) delete done;
                    return Status::make(
                        ErrorCode::MergeFailed,
                        "bulk load: aggregate policy without merge function");
                }
                curValue = tree.mergeFn_(curValue, value);
                have = stream.next(key, value);
            }

            if (!leaf->entries.empty() &&
                !tree.comp_(leaf->entries.back().first, curKey)) {
                delete leaf;
                for (Leaf* done : leaves) delete done;
                return Status::make(
                    ErrorCode::UnsortedInput,
                    "bulk load: input stream is not sorted");
            }

            leaf->entries.emplace_back(std::move(curKey),
                                       std::move(curValue));
            if (leaf->entries.size() == target) {
                leaves.push_back(leaf);
                leaf = tree.newLeaf();
            }
        }

        if (!leaf->entries.empty()) leaves.push_back(leaf);
        else delete leaf;

        if (leaves.empty()) return Status::success();

        Status s = checkSortedness(leaves, tree);
        if (!s.ok()) return s;
        return rebalanceLastTwoLeaves(leaves, tree.minElems_, tree.order_);
    }

    static Status checkSortedness(const std::vector<Leaf*>& leaves,
                                  const Tree& tree) {
        for (const Leaf* leaf : leaves) {
            for (std::size_t i = 1; i < leaf->entries.size(); ++i) {
                if (!tree.comp_(leaf->entries[i - 1].first,
                                leaf->entries[i].first)) {
                    return Status::make(
                        ErrorCode::UnsortedInput,
                        "bulk load: input stream is not sorted");
                }
            }
        }
        for (std::size_t i = 1; i < leaves.size(); ++i) {
            const K& prevMax = leaves[i - 1]->entries.back().first;
            const K& nextMin = leaves[i]->entries.front().first;
            if (!tree.comp_(prevMax, nextMin)) {
                return Status::make(
                    ErrorCode::UnsortedInput,
                    "bulk load: input stream is not sorted across pages");
            }
        }
        return Status::success();
    }

    // Exact last-two-pages rebalance.  When the final page is below
    // minElems():
    //   * merge when both pages fit in one page (total <= order);
    //   * otherwise redistribute as evenly as possible, giving the extra
    //     element to the left page, so both pages meet ceil(order/2).
    static Status rebalanceLastTwoLeaves(std::vector<Leaf*>& leaves,
                                         unsigned minElems,
                                         unsigned capacity) {
        if (leaves.size() < 2) return Status::success();
        Leaf* left = leaves[leaves.size() - 2];
        Leaf* right = leaves.back();
        if (right->entries.size() >= minElems) return Status::success();

        std::size_t total =
            left->entries.size() + right->entries.size();
        if (total <= capacity) {
            left->entries.insert(left->entries.end(),
                                 right->entries.begin(),
                                 right->entries.end());
            delete right;
            leaves.pop_back();
            return Status::success();
        }

        std::vector<Entry> combined;
        combined.reserve(total);
        combined.insert(combined.end(), left->entries.begin(),
                        left->entries.end());
        combined.insert(combined.end(), right->entries.begin(),
                        right->entries.end());
        std::size_t leftCount = total / 2;
        left->entries.assign(
            combined.begin(),
            combined.begin() + static_cast<std::ptrdiff_t>(leftCount));
        right->entries.assign(
            combined.begin() + static_cast<std::ptrdiff_t>(leftCount),
            combined.end());
        return Status::success();
    }

    static Status buildLevel(Tree& tree,
                             const std::vector<Node*>& children,
                             unsigned target,
                             std::vector<Node*>& level) {
        // Internal target: `target` keys -> target + 1 child pointers.
        std::size_t index = 0;
        while (index < children.size()) {
            std::size_t take =
                std::min<std::size_t>(target + 1,
                                      children.size() - index);
            Internal* internal = tree.newInternal();
            for (std::size_t i = 0; i < take; ++i) {
                Node* child = children[index + i];
                child->parent = internal;
                internal->children.push_back(child);
            }
            tree.refreshKeys(internal);
            level.push_back(internal);
            index += take;
        }

        return rebalanceLastTwoInternal(level, tree.minElems_, tree.order_);
    }

    // Internal-level analogue of rebalanceLastTwoLeaves, expressed in child
    // pointers (c children carry c-1 separator keys).
    static Status rebalanceLastTwoInternal(std::vector<Node*>& level,
                                           unsigned minElems,
                                           unsigned capacity) {
        if (level.size() < 2) return Status::success();
        auto* left = static_cast<Internal*>(level[level.size() - 2]);
        auto* right = static_cast<Internal*>(level.back());
        if (right->keys.size() >= minElems) return Status::success();

        std::size_t totalChildren =
            left->children.size() + right->children.size();
        if (totalChildren <= capacity + 1) {
            for (Node* child : right->children) {
                child->parent = left;
                left->children.push_back(child);
            }
            delete right;
            level.pop_back();
            auto* merged = static_cast<Internal*>(level.back());
            merged->keys.clear();
            for (std::size_t i = 1; i < merged->children.size(); ++i) {
                merged->keys.push_back(minKeyOf(merged->children[i]));
            }
            return Status::success();
        }

        std::vector<Node*> allChildren;
        allChildren.reserve(totalChildren);
        allChildren.insert(allChildren.end(), left->children.begin(),
                           left->children.end());
        allChildren.insert(allChildren.end(), right->children.begin(),
                           right->children.end());

        std::size_t leftChildren = totalChildren / 2;
        left->children.assign(
            allChildren.begin(),
            allChildren.begin() +
                static_cast<std::ptrdiff_t>(leftChildren));
        right->children.assign(
            allChildren.begin() +
                static_cast<std::ptrdiff_t>(leftChildren),
            allChildren.end());
        for (Node* child : left->children) child->parent = left;
        for (Node* child : right->children) child->parent = right;

        left->keys.clear();
        for (std::size_t i = 1; i < left->children.size(); ++i) {
            left->keys.push_back(minKeyOf(left->children[i]));
        }
        right->keys.clear();
        for (std::size_t i = 1; i < right->children.size(); ++i) {
            right->keys.push_back(minKeyOf(right->children[i]));
        }
        return Status::success();
    }
};

}  // namespace bptree

#endif  // BPTREE_BULK_LOAD_H
