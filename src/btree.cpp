#include "cowbtree/btree.hpp"

#include <algorithm>
#include <iterator>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "cowbtree/errors.hpp"

namespace cowbtree {

namespace {

void collect_entries_in_order(const PagePool& pool, uint32_t page_id,
                             std::vector<Entry>& result) {
    const Node node = pool.read_node(page_id);
    if (node.is_leaf()) {
        for (uint32_t index = 0; index < node.keys.size(); ++index) {
            result.push_back({node.keys[index], node.values[index]});
        }
        return;
    }
    for (uint32_t child : node.children) {
        collect_entries_in_order(pool, child, result);
    }
}

}  // namespace

BTree::BTree(uint32_t page_count) : pool_(page_count) {
    Node empty_root;
    empty_root.type = PAGE_TYPE_LEAF;
    root_ = publish_node(empty_root, 0);
    pool_.add_reference(root_);
}

BTree::~BTree() = default;

Transaction BTree::begin_transaction() {
    ++transaction_generation_;
    return Transaction(*this, transaction_generation_, root_);
}

WriteStatus BTree::put(uint64_t key, uint64_t value) {
    Transaction transaction = begin_transaction();
    const WriteStatus status = transaction.put(key, value);
    if (status == WriteStatus::Inserted || status == WriteStatus::Updated) {
        (void)transaction.commit();
    }
    return status;
}

EraseStatus BTree::erase(uint64_t key) {
    Transaction transaction = begin_transaction();
    const EraseStatus status = transaction.erase(key);
    if (status == EraseStatus::Removed) {
        (void)transaction.commit();
    }
    return status;
}

std::optional<uint64_t> BTree::get(uint64_t key) const {
    return lookup(pool_, root_, key);
}

std::vector<Entry> BTree::entries() const {
    return entries_for_root(root_);
}

std::vector<Entry> BTree::entries_for_root(uint32_t root) const {
    std::vector<Entry> result;
    collect_entries_in_order(pool_, root, result);
    return result;
}

std::vector<Entry> BTree::range(uint64_t begin_key, uint64_t end_key) const {
    std::vector<Entry> result;
    if (begin_key > end_key) {
        return result;
    }
    for (const Entry& entry : entries()) {
        if (entry.key >= begin_key && entry.key <= end_key) {
            result.push_back(entry);
        }
    }
    return result;
}

Snapshot BTree::create_snapshot() {
    SnapshotRecord record;
    record.id = next_snapshot_id_++;
    record.root = root_;
    record.generation = committed_generation_;
    record.alive = true;
    snapshots_.push_back(record);

    pool_.add_reference(root_);
    return Snapshot(*this, record.id, root_);
}

bool BTree::release_snapshot(uint64_t snapshot_id) {
    for (SnapshotRecord& record : snapshots_) {
        if (record.id != snapshot_id || !record.alive) {
            continue;
        }
        record.alive = false;
        pool_.release_reference(record.root);
        return true;
    }
    return false;
}

void BTree::drop_snapshot(uint64_t snapshot_id) {
    if (release_snapshot(snapshot_id)) {
        pool_.drain_reclaim_queue();
    }
}

std::vector<uint64_t> BTree::snapshot_ids() const {
    std::vector<uint64_t> ids;
    for (const SnapshotRecord& record : snapshots_) {
        if (record.alive) {
            ids.push_back(record.id);
        }
    }
    return ids;
}

std::optional<uint64_t> BTree::lookup(const PagePool& pool, uint32_t root,
                                    uint64_t key) {
    uint32_t page_id = root;
    while (true) {
        const Node node = pool.read_node(page_id);
        if (node.is_leaf()) {
            const auto begin = node.keys.begin();
            const auto end = node.keys.end();
            const auto found = std::lower_bound(begin, end, key);
            if (found != end && *found == key) {
                const std::size_t index = static_cast<std::size_t>(found - begin);
                return node.values[index];
            }
            return std::nullopt;
        }

        const auto separator = std::upper_bound(node.keys.begin(), node.keys.end(), key);
        const std::size_t child_index =
            static_cast<std::size_t>(separator - node.keys.begin());
        if (child_index >= node.children.size()) {
            throw PageFormatError("lookup selected missing child");
        }
        page_id = node.children[child_index];
    }
}

std::vector<uint32_t> BTree::collect_reachable(uint32_t root) const {
    std::vector<uint32_t> stack;
    std::unordered_set<uint32_t> seen;
    stack.push_back(root);

    while (!stack.empty()) {
        const uint32_t page_id = stack.back();
        stack.pop_back();
        if (page_id == INVALID_PAGE || !seen.insert(page_id).second) {
            continue;
        }
        const Node node = pool_.read_node(page_id);
        for (uint32_t child : node.children) {
            stack.push_back(child);
        }
    }

    std::vector<uint32_t> result(seen.begin(), seen.end());
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<uint32_t> BTree::reachable_pages(uint32_t root) const {
    return collect_reachable(root);
}

std::vector<uint32_t> BTree::reachable_pages() const {
    std::unordered_set<uint32_t> union_pages;
    for (uint32_t page_id : collect_reachable(root_)) {
        union_pages.insert(page_id);
    }
    for (const SnapshotRecord& record : snapshots_) {
        if (!record.alive) {
            continue;
        }
        for (uint32_t page_id : collect_reachable(record.root)) {
            union_pages.insert(page_id);
        }
    }
    std::vector<uint32_t> result(union_pages.begin(), union_pages.end());
    std::sort(result.begin(), result.end());
    return result;
}

ConservationReport BTree::inspect_conservation() const {
    ConservationReport report;
    report.total_pages = pool_.capacity();
    report.free_pages = pool_.free_page_count();
    report.allocated_pages = report.total_pages - report.free_pages;

    const std::vector<uint32_t> reachable = reachable_pages();
    report.reachable_union = static_cast<uint32_t>(reachable.size());
    const std::unordered_set<uint32_t> reachable_set(reachable.begin(),
                                                    reachable.end());

    for (uint32_t page_id = 0; page_id < pool_.capacity(); ++page_id) {
        if (!pool_.is_free(page_id) && reachable_set.find(page_id) == reachable_set.end()) {
            report.allocated_unreachable.push_back(page_id);
        }
        if (reachable_set.find(page_id) != reachable_set.end() && pool_.is_free(page_id)) {
            report.reachable_not_allocated.push_back(page_id);
        }
    }

    report.consistent =
        report.allocated_unreachable.empty() &&
        report.reachable_not_allocated.empty() &&
        report.allocated_pages == report.reachable_union;
    return report;
}

bool BTree::check_conservation(std::string* error) const {
    const ConservationReport report = inspect_conservation();
    if (report.consistent) {
        return true;
    }
    if (error != nullptr) {
        std::ostringstream stream;
        stream << "page conservation failed: total=" << report.total_pages
               << " free=" << report.free_pages
               << " allocated=" << report.allocated_pages
               << " reachable=" << report.reachable_union
               << " allocated_unreachable=" << report.allocated_unreachable.size()
               << " reachable_not_allocated=" << report.reachable_not_allocated.size();
        *error = stream.str();
    }
    return false;
}

uint32_t BTree::publish_node(const Node& node, uint64_t generation) {
    const uint32_t page_id = pool_.allocate(generation);
    pool_.write_node(page_id, node, generation);
    for (uint32_t child : node.children) {
        pool_.add_reference(child);
    }
    return page_id;
}

BTree::InsertOutcome BTree::insert_node(uint32_t page_id, uint64_t key,
                                        uint64_t value, uint64_t generation,
                                        bool& inserted) {
    const Node old_node = pool_.read_node(page_id);

    if (old_node.is_leaf()) {
        const auto found = std::lower_bound(old_node.keys.begin(),
                                            old_node.keys.end(), key);
        const std::size_t position =
            static_cast<std::size_t>(found - old_node.keys.begin());

        if (found != old_node.keys.end() && *found == key) {
            Node updated = old_node;
            updated.values[position] = value;
            inserted = false;
            return {publish_node(updated, generation), INVALID_PAGE, 0, false, false};
        }

        Node inserted_leaf = old_node;
        inserted_leaf.keys.insert(inserted_leaf.keys.begin() +
                                      static_cast<std::ptrdiff_t>(position),
                                  key);
        inserted_leaf.values.insert(inserted_leaf.values.begin() +
                                        static_cast<std::ptrdiff_t>(position),
                                    value);
        inserted = true;

        if (inserted_leaf.keys.size() <= MAX_LEAF_KEYS) {
            return {publish_node(inserted_leaf, generation), INVALID_PAGE, 0,
                    false, true};
        }

        const std::size_t total = inserted_leaf.keys.size();
        const std::size_t middle = total / 2U;

        Node left;
        left.type = PAGE_TYPE_LEAF;
        left.keys.assign(inserted_leaf.keys.begin(),
                         inserted_leaf.keys.begin() +
                             static_cast<std::ptrdiff_t>(middle));
        left.values.assign(inserted_leaf.values.begin(),
                           inserted_leaf.values.begin() +
                               static_cast<std::ptrdiff_t>(middle));

        Node right;
        right.type = PAGE_TYPE_LEAF;
        right.keys.assign(inserted_leaf.keys.begin() +
                              static_cast<std::ptrdiff_t>(middle),
                          inserted_leaf.keys.end());
        right.values.assign(inserted_leaf.values.begin() +
                                static_cast<std::ptrdiff_t>(middle),
                            inserted_leaf.values.end());

        const uint32_t right_id = publish_node(right, generation);
        const uint32_t left_id = publish_node(left, generation);

        InsertOutcome outcome;
        outcome.node = left_id;
        outcome.split_right = right_id;
        outcome.split_key = right.keys.front();
        outcome.split = true;
        outcome.inserted = true;
        return outcome;
    }

    const auto separator =
        std::upper_bound(old_node.keys.begin(), old_node.keys.end(), key);
    const uint32_t child_index =
        static_cast<uint32_t>(separator - old_node.keys.begin());
    if (child_index >= old_node.children.size()) {
        throw PageFormatError("insert selected missing child");
    }

    InsertOutcome child = insert_node(old_node.children[child_index], key, value,
                                      generation, inserted);
    Node updated = old_node;
    updated.children[child_index] = child.node;

    if (child.split) {
        updated.keys.insert(updated.keys.begin() +
                                 static_cast<std::ptrdiff_t>(child_index),
                             child.split_key);
        updated.children.insert(
            updated.children.begin() +
                static_cast<std::ptrdiff_t>(child_index + 1U),
            child.split_right);
    }

    if (updated.keys.size() <= MAX_INTERNAL_KEYS) {
        return {publish_node(updated, generation), INVALID_PAGE, 0, false,
                inserted};
    }

    const std::size_t total = updated.keys.size();
    const std::size_t middle = total / 2U;
    const uint64_t promoted_key = updated.keys[middle];

    Node left;
    left.type = PAGE_TYPE_INTERNAL;
    left.keys.assign(updated.keys.begin(),
                     updated.keys.begin() + static_cast<std::ptrdiff_t>(middle));
    left.children.assign(
        updated.children.begin(),
        updated.children.begin() + static_cast<std::ptrdiff_t>(middle + 1U));

    Node right;
    right.type = PAGE_TYPE_INTERNAL;
    right.keys.assign(updated.keys.begin() +
                          static_cast<std::ptrdiff_t>(middle + 1U),
                      updated.keys.end());
    right.children.assign(
        updated.children.begin() + static_cast<std::ptrdiff_t>(middle + 1U),
        updated.children.end());

    const uint32_t left_id = publish_node(left, generation);
    const uint32_t right_id = publish_node(right, generation);

    InsertOutcome outcome;
    outcome.node = left_id;
    outcome.split_right = right_id;
    outcome.split_key = promoted_key;
    outcome.split = true;
    outcome.inserted = inserted;
    return outcome;
}

uint32_t BTree::insert_root(uint32_t root, uint64_t key, uint64_t value,
                           uint64_t generation, bool& inserted) {
    const InsertOutcome outcome = insert_node(root, key, value, generation, inserted);
    if (!outcome.split) {
        return outcome.node;
    }

    Node new_root;
    new_root.type = PAGE_TYPE_INTERNAL;
    new_root.keys.push_back(outcome.split_key);
    new_root.children.push_back(outcome.node);
    new_root.children.push_back(outcome.split_right);
    return publish_node(new_root, generation);
}

uint32_t BTree::merge_nodes(uint32_t left_id, uint32_t right_id,
                           uint64_t separator, uint64_t generation) {
    const Node left = pool_.read_node(left_id);
    const Node right = pool_.read_node(right_id);
    if (left.type != right.type) {
        throw PageFormatError("cannot merge nodes of different types");
    }

    Node merged;
    merged.type = left.type;

    if (merged.is_leaf()) {
        merged.keys.reserve(left.keys.size() + right.keys.size());
        merged.values.reserve(left.values.size() + right.values.size());
        merged.keys.insert(merged.keys.end(), left.keys.begin(), left.keys.end());
        merged.keys.insert(merged.keys.end(), right.keys.begin(), right.keys.end());
        merged.values.insert(merged.values.end(), left.values.begin(),
                             left.values.end());
        merged.values.insert(merged.values.end(), right.values.begin(),
                             right.values.end());
        if (merged.keys.size() > MAX_LEAF_KEYS) {
            throw PageFormatError("merged leaf exceeds page capacity");
        }
    } else {
        merged.keys.reserve(left.keys.size() + 1U + right.keys.size());
        merged.children.reserve(left.children.size() + right.children.size());
        merged.keys.insert(merged.keys.end(), left.keys.begin(), left.keys.end());
        merged.keys.push_back(separator);
        merged.keys.insert(merged.keys.end(), right.keys.begin(), right.keys.end());
        merged.children.insert(merged.children.end(), left.children.begin(),
                               left.children.end());
        merged.children.insert(merged.children.end(), right.children.begin(),
                               right.children.end());
        if (merged.keys.size() > MAX_INTERNAL_KEYS) {
            throw PageFormatError("merged internal node exceeds page capacity");
        }
    }

    return publish_node(merged, generation);
}

BTree::PairNormalization BTree::normalize_pair(uint32_t left_id, uint32_t right_id,
                                               uint64_t separator,
                                               uint64_t generation) {
    const Node left = pool_.read_node(left_id);
    const Node right = pool_.read_node(right_id);
    if (left.type != right.type) {
        throw PageFormatError("cannot normalize nodes of different types");
    }

    const std::size_t combined_key_count =
        left.keys.size() + (left.is_internal() ? 1U : 0U) + right.keys.size();
    const uint32_t maximum = left.is_leaf() ? MAX_LEAF_KEYS : MAX_INTERNAL_KEYS;

    if (combined_key_count <= maximum) {
        PairNormalization result;
        result.merged = true;
        result.left = merge_nodes(left_id, right_id, separator, generation);
        return result;
    }

    PairNormalization result;
    result.merged = false;

    if (left.is_leaf()) {
        Node new_left;
        new_left.type = PAGE_TYPE_LEAF;
        Node new_right;
        new_right.type = PAGE_TYPE_LEAF;

        std::vector<uint64_t> all_keys;
        std::vector<uint64_t> all_values;
        all_keys.reserve(left.keys.size() + right.keys.size());
        all_values.reserve(left.values.size() + right.values.size());
        all_keys.insert(all_keys.end(), left.keys.begin(), left.keys.end());
        all_keys.insert(all_keys.end(), right.keys.begin(), right.keys.end());
        all_values.insert(all_values.end(), left.values.begin(), left.values.end());
        all_values.insert(all_values.end(), right.values.begin(), right.values.end());

        const std::size_t middle = all_keys.size() / 2U;
        new_left.keys.assign(all_keys.begin(),
                             all_keys.begin() + static_cast<std::ptrdiff_t>(middle));
        new_left.values.assign(all_values.begin(),
                               all_values.begin() + static_cast<std::ptrdiff_t>(middle));
        new_right.keys.assign(all_keys.begin() +
                                  static_cast<std::ptrdiff_t>(middle),
                              all_keys.end());
        new_right.values.assign(all_values.begin() +
                                    static_cast<std::ptrdiff_t>(middle),
                                    all_values.end());

        result.right = publish_node(new_right, generation);
        result.left = publish_node(new_left, generation);
        result.separator = new_right.keys.front();
        return result;
    }

    std::vector<uint64_t> key_sequence;
    std::vector<uint32_t> child_sequence;
    key_sequence.reserve(left.keys.size() + 1U + right.keys.size());
    child_sequence.reserve(left.children.size() + right.children.size());
    key_sequence.insert(key_sequence.end(), left.keys.begin(), left.keys.end());
    key_sequence.push_back(separator);
    key_sequence.insert(key_sequence.end(), right.keys.begin(), right.keys.end());
    child_sequence.insert(child_sequence.end(), left.children.begin(),
                           left.children.end());
    child_sequence.insert(child_sequence.end(), right.children.begin(),
                          right.children.end());

    const std::size_t middle = key_sequence.size() / 2U;
    const uint64_t promoted_separator = key_sequence[middle];

    Node new_left;
    new_left.type = PAGE_TYPE_INTERNAL;
    new_left.keys.assign(key_sequence.begin(),
                         key_sequence.begin() + static_cast<std::ptrdiff_t>(middle));
    new_left.children.assign(
        child_sequence.begin(),
        child_sequence.begin() + static_cast<std::ptrdiff_t>(middle + 1U));

    Node new_right;
    new_right.type = PAGE_TYPE_INTERNAL;
    new_right.keys.assign(
        key_sequence.begin() + static_cast<std::ptrdiff_t>(middle + 1U),
        key_sequence.end());
    new_right.children.assign(
        child_sequence.begin() + static_cast<std::ptrdiff_t>(middle + 1U),
        child_sequence.end());

    result.left = publish_node(new_left, generation);
    result.right = publish_node(new_right, generation);
    result.separator = promoted_separator;
    return result;
}

uint64_t BTree::subtree_minimum(uint32_t root) const {
    uint32_t page_id = root;
    while (true) {
        const Node node = pool_.read_node(page_id);
        if (node.is_leaf()) {
            if (node.keys.empty()) {
                throw PageFormatError("reachable leaf is empty");
            }
            return node.keys.front();
        }
        if (node.children.empty()) {
            throw PageFormatError("reachable internal node has no children");
        }
        page_id = node.children.front();
    }
}

BTree::EraseOutcome BTree::erase_node(uint32_t page_id, uint64_t key,
                                      uint64_t generation) {
    const Node old_node = pool_.read_node(page_id);

    if (old_node.is_leaf()) {
        const auto found = std::lower_bound(old_node.keys.begin(),
                                            old_node.keys.end(), key);
        if (found == old_node.keys.end() || *found != key) {
            return {page_id, false, 0, false};
        }

        const std::size_t position =
            static_cast<std::size_t>(found - old_node.keys.begin());
        Node updated = old_node;
        updated.keys.erase(updated.keys.begin() +
                           static_cast<std::ptrdiff_t>(position));
        updated.values.erase(updated.values.begin() +
                             static_cast<std::ptrdiff_t>(position));

        EraseOutcome outcome;
        outcome.node = publish_node(updated, generation);
        outcome.changed = true;
        if (!updated.keys.empty()) {
            outcome.has_minimum = true;
            outcome.minimum_key = updated.keys.front();
        }
        return outcome;
    }

    const auto separator =
        std::upper_bound(old_node.keys.begin(), old_node.keys.end(), key);
    const uint32_t child_index =
        static_cast<uint32_t>(separator - old_node.keys.begin());
    if (child_index >= old_node.children.size()) {
        throw PageFormatError("erase selected missing child");
    }

    EraseOutcome child = erase_node(old_node.children[child_index], key, generation);
    if (!child.changed) {
        return {page_id, false, 0, false};
    }

    Node updated_parent = old_node;
    updated_parent.children[child_index] = child.node;
    if (child_index > 0U && child.has_minimum) {
        updated_parent.keys[child_index - 1U] = child.minimum_key;
    }

    const Node child_node = pool_.read_node(child.node);
    const bool underflow = child_node.is_leaf()
                              ? child_node.keys.size() < MIN_LEAF_KEYS
                              : child_node.keys.size() < MIN_INTERNAL_KEYS;

    if (underflow) {
        if (child_index > 0U) {
            const uint32_t left_sibling = updated_parent.children[child_index - 1U];
            const uint32_t current_right = child.node;
            const uint64_t separator_key = updated_parent.keys[child_index - 1U];
            const PairNormalization normalization =
                normalize_pair(left_sibling, current_right, separator_key, generation);
            pool_.discard_orphan_node(current_right);

            if (normalization.merged) {
                updated_parent.children[child_index - 1U] = normalization.left;
                updated_parent.children.erase(
                    updated_parent.children.begin() +
                    static_cast<std::ptrdiff_t>(child_index));
                updated_parent.keys.erase(
                    updated_parent.keys.begin() +
                    static_cast<std::ptrdiff_t>(child_index - 1U));
            } else {
                updated_parent.children[child_index - 1U] = normalization.left;
                updated_parent.children[child_index] = normalization.right;
                updated_parent.keys[child_index - 1U] = normalization.separator;
            }
        } else if (child_index + 1U < updated_parent.children.size()) {
            const uint32_t current_left = child.node;
            const uint32_t right_sibling = updated_parent.children[child_index + 1U];
            const uint64_t separator_key = updated_parent.keys[child_index];
            const PairNormalization normalization =
                normalize_pair(current_left, right_sibling, separator_key, generation);
            pool_.discard_orphan_node(current_left);

            if (normalization.merged) {
                updated_parent.children[child_index] = normalization.left;
                updated_parent.children.erase(
                    updated_parent.children.begin() +
                    static_cast<std::ptrdiff_t>(child_index + 1U));
                updated_parent.keys.erase(
                    updated_parent.keys.begin() +
                    static_cast<std::ptrdiff_t>(child_index));
            } else {
                updated_parent.children[child_index] = normalization.left;
                updated_parent.children[child_index + 1U] = normalization.right;
                updated_parent.keys[child_index] = normalization.separator;
            }
        }
    }

    EraseOutcome outcome;
    outcome.node = publish_node(updated_parent, generation);
    outcome.changed = true;
    outcome.has_minimum = true;
    outcome.minimum_key = subtree_minimum(outcome.node);
    return outcome;
}

uint32_t BTree::erase_root(uint32_t root, uint64_t key, uint64_t generation,
                           bool& removed) {
    const EraseOutcome outcome = erase_node(root, key, generation);
    if (!outcome.changed) {
        removed = false;
        return root;
    }
    removed = true;

    uint32_t new_root = outcome.node;
    const Node root_node = pool_.read_node(new_root);
    if (root_node.is_internal() && root_node.keys.empty()) {
        if (root_node.children.size() != 1U) {
            throw PageFormatError("collapsing root with unexpected children");
        }
        const uint32_t only_child = root_node.children.front();
        pool_.discard_orphan_node(new_root);
        new_root = only_child;
    }
    return new_root;
}

void BTree::publish_committed_root(Transaction& transaction) {
    const uint32_t old_root = root_;
    root_ = transaction.root_id();
    committed_generation_ = transaction.generation();
    pool_.release_reference(old_root);
    pool_.drain_reclaim_queue();
}

void BTree::abort_transaction(Transaction& transaction) {
    pool_.abort_generation(transaction.generation());
}

Transaction::Transaction(BTree& tree, uint64_t generation, uint32_t root) noexcept
    : tree_(tree), generation_(generation), root_(root) {}

Transaction::Transaction(Transaction&& other) noexcept
    : tree_(other.tree_),
      generation_(other.generation_),
      root_(other.root_),
      active_(other.active_),
      private_root_(other.private_root_),
      failed_(other.failed_) {
    other.active_ = false;
}

Transaction::~Transaction() {
    if (active_) {
        rollback();
    }
}

WriteStatus Transaction::put(uint64_t key, uint64_t value) {
    if (!active_) {
        return WriteStatus::Inactive;
    }
    if (failed_) {
        return WriteStatus::Failed;
    }

    bool inserted = false;
    try {
        const uint32_t new_root =
            tree_.insert_root(root_, key, value, generation_, inserted);
        if (private_root_) {
            const uint32_t old_private_root = root_;
            root_ = new_root;
            tree_.page_pool().add_reference(new_root);
            tree_.page_pool().release_reference(old_private_root);
            tree_.page_pool().drain_reclaim_queue();
        } else {
            root_ = new_root;
            private_root_ = true;
            tree_.page_pool().add_reference(new_root);
        }
        return inserted ? WriteStatus::Inserted : WriteStatus::Updated;
    } catch (const PagePoolExhausted&) {
        failed_ = true;
        return WriteStatus::PoolExhausted;
    } catch (const std::exception&) {
        failed_ = true;
        return WriteStatus::InternalError;
    }
}

EraseStatus Transaction::erase(uint64_t key) {
    if (!active_) {
        return EraseStatus::Inactive;
    }
    if (failed_) {
        return EraseStatus::Failed;
    }

    bool removed = false;
    try {
        const uint32_t new_root =
            tree_.erase_root(root_, key, generation_, removed);
        if (!removed) {
            return EraseStatus::NotFound;
        }

        if (private_root_) {
            const uint32_t old_private_root = root_;
            root_ = new_root;
            tree_.page_pool().add_reference(new_root);
            tree_.page_pool().release_reference(old_private_root);
            tree_.page_pool().drain_reclaim_queue();
        } else {
            root_ = new_root;
            private_root_ = true;
            tree_.page_pool().add_reference(new_root);
        }
        return EraseStatus::Removed;
    } catch (const PagePoolExhausted&) {
        failed_ = true;
        return EraseStatus::PoolExhausted;
    } catch (const std::exception&) {
        failed_ = true;
        return EraseStatus::InternalError;
    }
}

std::optional<uint64_t> Transaction::get(uint64_t key) const {
    return BTree::lookup(tree_.page_pool(), root_, key);
}

CommitStatus Transaction::commit() {
    if (!active_) {
        return CommitStatus::Inactive;
    }
    if (failed_) {
        rollback();
        return CommitStatus::RolledBackAfterFailure;
    }
    if (!private_root_) {
        active_ = false;
        return CommitStatus::NoChanges;
    }

    tree_.publish_committed_root(*this);
    active_ = false;
    private_root_ = false;
    return CommitStatus::Committed;
}

void Transaction::rollback() {
    if (!active_) {
        return;
    }
    tree_.abort_transaction(*this);
    active_ = false;
    private_root_ = false;
    failed_ = false;
    root_ = tree_.root_id();
}

Snapshot::Snapshot(BTree& tree, uint64_t id, uint32_t root) noexcept
    : tree_(&tree), id_(id), root_(root) {}

Snapshot::~Snapshot() {
    release();
}

Snapshot::Snapshot(Snapshot&& other) noexcept
    : tree_(other.tree_), id_(other.id_), root_(other.root_) {
    other.tree_ = nullptr;
    other.id_ = 0;
    other.root_ = INVALID_PAGE;
}

Snapshot& Snapshot::operator=(Snapshot&& other) noexcept {
    if (this != &other) {
        release();
        tree_ = other.tree_;
        id_ = other.id_;
        root_ = other.root_;
        other.tree_ = nullptr;
        other.id_ = 0;
        other.root_ = INVALID_PAGE;
    }
    return *this;
}

void Snapshot::release() {
    if (tree_ != nullptr) {
        tree_->drop_snapshot(id_);
        tree_ = nullptr;
        id_ = 0;
        root_ = INVALID_PAGE;
    }
}

std::optional<uint64_t> Snapshot::get(uint64_t key) const {
    if (tree_ == nullptr) {
        return std::nullopt;
    }
    return BTree::lookup(tree_->page_pool(), root_, key);
}

std::vector<Entry> Snapshot::entries() const {
    if (tree_ == nullptr) {
        return {};
    }
    return tree_->entries_for_root(root_);
}

}  // namespace cowbtree
