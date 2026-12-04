#ifndef RSTAR_TREE_HPP
#define RSTAR_TREE_HPP

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <type_traits>
#include <utility>
#include <vector>

namespace rstar {

template <typename Coord>
struct Point {
    Coord x{};
    Coord y{};
};

template <typename Coord>
struct Rect {
    Coord minX{};
    Coord minY{};
    Coord maxX{};
    Coord maxY{};
    bool empty = true;

    Rect() = default;

    Rect(Coord xMin, Coord yMin, Coord xMax, Coord yMax)
        : minX(xMin), minY(yMin), maxX(xMax), maxY(yMax), empty(false) {}

    static Rect point(Coord x, Coord y) {
        return Rect(x, y, x, y);
    }

    Coord width() const {
        return empty ? Coord{} : maxX - minX;
    }

    Coord height() const {
        return empty ? Coord{} : maxY - minY;
    }

    Coord area() const {
        return empty ? Coord{} : width() * height();
    }

    Coord perimeter() const {
        return empty ? Coord{} : Coord{2} * (width() + height());
    }
};

template <typename Coord>
Rect<Coord> unionRect(const Rect<Coord>& a, const Rect<Coord>& b) {
    if (a.empty) {
        return b;
    }
    if (b.empty) {
        return a;
    }
    return Rect<Coord>(
        std::min(a.minX, b.minX),
        std::min(a.minY, b.minY),
        std::max(a.maxX, b.maxX),
        std::max(a.maxY, b.maxY)
    );
}

template <typename Coord>
bool intersects(const Rect<Coord>& a, const Rect<Coord>& b) {
    if (a.empty || b.empty) {
        return false;
    }
    return a.minX <= b.maxX && b.minX <= a.maxX &&
           a.minY <= b.maxY && b.minY <= a.maxY;
}

template <typename Coord>
bool encloses(const Rect<Coord>& outer, const Rect<Coord>& inner) {
    if (outer.empty || inner.empty) {
        return false;
    }
    return outer.minX <= inner.minX && inner.maxX <= outer.maxX &&
           outer.minY <= inner.minY && inner.maxY <= outer.maxY;
}

template <typename Coord>
Rect<Coord> intersectionRect(const Rect<Coord>& a, const Rect<Coord>& b) {
    if (!intersects(a, b)) {
        return Rect<Coord>();
    }
    return Rect<Coord>(
        std::max(a.minX, b.minX),
        std::max(a.minY, b.minY),
        std::min(a.maxX, b.maxX),
        std::min(a.maxY, b.maxY)
    );
}

template <typename Coord>
Coord minDistanceSquared(const Rect<Coord>& rect, const Point<Coord>& point) {
    if (rect.empty) {
        return std::numeric_limits<Coord>::max();
    }

    Coord dx{};
    Coord dy{};
    if (point.x < rect.minX) {
        dx = rect.minX - point.x;
    } else if (point.x > rect.maxX) {
        dx = point.x - rect.maxX;
    }
    if (point.y < rect.minY) {
        dy = rect.minY - point.y;
    } else if (point.y > rect.maxY) {
        dy = point.y - rect.maxY;
    }
    return dx * dx + dy * dy;
}

template <typename Coord, typename Value, std::size_t MaxEntries = 32>
class RStarTree {
    static_assert(MaxEntries >= 4, "RStarTree requires MaxEntries >= 4");

public:
    using Rectangle = Rect<Coord>;
    using value_type = Value;

    static constexpr std::size_t maxEntries() {
        return MaxEntries;
    }

    static constexpr std::size_t minEntries() {
        return static_cast<std::size_t>(
            0.4 * static_cast<double>(MaxEntries)
        );
    }

    static constexpr std::size_t forcedReinsertCount() {
        return static_cast<std::size_t>(
            0.3 * static_cast<double>(MaxEntries)
        );
    }

    RStarTree() : root_(std::make_unique<Node>(true)) {}
    RStarTree(RStarTree&&) noexcept = default;
    RStarTree& operator=(RStarTree&&) noexcept = default;

    bool empty() const { return size_ == 0; }
    std::size_t size() const { return size_; }

    void clear() {
        root_ = std::make_unique<Node>(true, 0);
        size_ = 0;
        nextSequence_ = 0;
    }

    void insert(const Rectangle& rectangle, const Value& value) {
        Entry entry;
        entry.rectangle = rectangle;
        entry.value = value;
        entry.sequence = nextSequence_++;
        insertEntryAtLevel(std::move(entry), 0);
        ++size_;
    }

    void insert(const Rectangle& rectangle, Value&& value) {
        Entry entry;
        entry.rectangle = rectangle;
        entry.value = std::move(value);
        entry.sequence = nextSequence_++;
        insertEntryAtLevel(std::move(entry), 0);
        ++size_;
    }

    bool erase(const Rectangle& rectangle, const Value& value) {
        if (root_->entries.empty()) {
            return false;
        }

        std::vector<Entry> orphans;
        const bool removed = eraseRecursive(
            *root_, rectangle, value, true, orphans
        );
        if (!removed) {
            return false;
        }

        --size_;
        reinsertOrphans(orphans);
        return true;
    }

    template <typename Callback>
    void queryIntersects(const Rectangle& query, Callback callback) const {
        if (!query.empty) {
            queryIntersectsRecursive(*root_, query, callback);
        }
    }

    template <typename Callback>
    void queryContained(const Rectangle& query, Callback callback) const {
        if (!query.empty) {
            queryContainedRecursive(*root_, query, callback);
        }
    }

    std::vector<Value> nearest(const Point<Coord>& point, std::size_t k) const {
        std::vector<Value> results;
        if (k == 0 || root_->entries.empty()) {
            return results;
        }

        struct HeapItem {
            Coord distance{};
            const Node* node = nullptr;
            const Entry* entry = nullptr;
            std::size_t sequence = 0;
        };

        const auto greater = [](const HeapItem& a, const HeapItem& b) {
            if (a.distance != b.distance) {
                return a.distance > b.distance;
            }
            if (a.sequence != b.sequence) {
                return a.sequence > b.sequence;
            }
            if (a.entry != b.entry) {
                return a.entry > b.entry;
            }
            return a.node > b.node;
        };

        std::priority_queue<
            HeapItem, std::vector<HeapItem>, decltype(greater)
        > heap(greater);
        heap.push(HeapItem{
            minDistanceSquared(boundingRectangle(*root_), point),
            root_.get(),
            nullptr,
            0
        });

        while (!heap.empty() && results.size() < k) {
            const HeapItem current = heap.top();
            heap.pop();

            if (current.entry != nullptr) {
                results.push_back(*current.entry->value);
                continue;
            }

            const Node& node = *current.node;
            if (node.leaf) {
                for (const Entry& entry : node.entries) {
                    heap.push(HeapItem{
                        minDistanceSquared(entry.rectangle, point),
                        nullptr,
                        &entry,
                        entry.sequence
                    });
                }
            } else {
                for (const Entry& entry : node.entries) {
                    heap.push(HeapItem{
                        minDistanceSquared(entry.rectangle, point),
                        entry.child.get(),
                        nullptr,
                        0
                    });
                }
            }
        }

        return results;
    }

    bool validateStructure() const {
        return validateNode(*root_, true);
    }

private:
    struct Node;

    struct Entry {
        Rectangle rectangle;
        std::optional<Value> value;
        std::unique_ptr<Node> child;
        std::size_t sequence = 0;
    };

    struct Node {
        bool leaf;
        std::size_t level;
        std::vector<Entry> entries;

        Node(bool isLeaf, std::size_t nodeLevel = 0)
            : leaf(isLeaf), level(nodeLevel) {}
    };

    using NodePointer = std::unique_ptr<Node>;

    struct InsertResult {
        Entry sibling;
        bool split = false;
        bool changed = false;
        std::vector<Entry> reinsertions;
    };

    struct SplitChoice {
        std::size_t axis = 0;
        std::size_t bound = 0;
        std::size_t index = 0;
    };

    NodePointer root_;
    std::size_t size_ = 0;
    std::size_t nextSequence_ = 0;

    std::size_t rootLevel() const {
        return root_->level;
    }

    static Rectangle boundingRectangle(const Node& node) {
        Rectangle result;
        for (const Entry& entry : node.entries) {
            result = unionRect(result, entry.rectangle);
        }
        return result;
    }

    static Point<Coord> center(const Rectangle& rectangle) {
        return Point<Coord>{
            static_cast<Coord>(
                (static_cast<long double>(rectangle.minX) +
                 static_cast<long double>(rectangle.maxX)) / 2.0L
            ),
            static_cast<Coord>(
                (static_cast<long double>(rectangle.minY) +
                 static_cast<long double>(rectangle.maxY)) / 2.0L
            )
        };
    }

    static Coord centerDistanceSquared(
        const Rectangle& rectangle,
        const Point<Coord>& nodeCenter
    ) {
        const Point<Coord> entryCenter = center(rectangle);
        const Coord dx = entryCenter.x - nodeCenter.x;
        const Coord dy = entryCenter.y - nodeCenter.y;
        return dx * dx + dy * dy;
    }

    static Coord rectangleOverlap(
        const Rectangle& rectangle,
        const std::vector<Entry>& entries,
        std::size_t excludedIndex
    ) {
        Coord overlap{};
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (i != excludedIndex) {
                overlap +=
                    intersectionRect(rectangle, entries[i].rectangle).area();
            }
        }
        return overlap;
    }

    static std::size_t chooseSubtree(
        const Rectangle& inserted,
        const Node& node
    ) {
        std::size_t chosen = 0;

        if (node.leaf) {
            Coord bestOverlapEnlargement{};
            Coord bestAreaEnlargement{};
            Coord bestArea{};

            for (std::size_t i = 0; i < node.entries.size(); ++i) {
                const Rectangle& candidate = node.entries[i].rectangle;
                const Rectangle enlarged = unionRect(candidate, inserted);
                const Coord overlapEnlargement =
                    rectangleOverlap(enlarged, node.entries, i) -
                    rectangleOverlap(candidate, node.entries, i);
                const Coord areaEnlargement =
                    enlarged.area() - candidate.area();
                const Coord area = candidate.area();

                if (i == 0 ||
                    overlapEnlargement < bestOverlapEnlargement ||
                    (overlapEnlargement == bestOverlapEnlargement &&
                     areaEnlargement < bestAreaEnlargement) ||
                    (overlapEnlargement == bestOverlapEnlargement &&
                     areaEnlargement == bestAreaEnlargement &&
                     area < bestArea)) {
                    bestOverlapEnlargement = overlapEnlargement;
                    bestAreaEnlargement = areaEnlargement;
                    bestArea = area;
                    chosen = i;
                }
            }
        } else {
            Coord bestAreaEnlargement{};
            Coord bestArea{};

            for (std::size_t i = 0; i < node.entries.size(); ++i) {
                const Rectangle& candidate = node.entries[i].rectangle;
                const Rectangle enlarged = unionRect(candidate, inserted);
                const Coord areaEnlargement =
                    enlarged.area() - candidate.area();
                const Coord area = candidate.area();

                if (i == 0 ||
                    areaEnlargement < bestAreaEnlargement ||
                    (areaEnlargement == bestAreaEnlargement &&
                     area < bestArea)) {
                    bestAreaEnlargement = areaEnlargement;
                    bestArea = area;
                    chosen = i;
                }
            }
        }

        return chosen;
    }

    static std::vector<std::size_t> sortedIndices(
        const std::vector<Entry>& entries,
        std::size_t axis,
        std::size_t bound
    ) {
        std::vector<std::size_t> indices(entries.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            indices[i] = i;
        }

        std::stable_sort(
            indices.begin(),
            indices.end(),
            [&](std::size_t a, std::size_t b) {
                const Rectangle& left = entries[a].rectangle;
                const Rectangle& right = entries[b].rectangle;
                Coord leftValue{};
                Coord rightValue{};

                if (axis == 0) {
                    leftValue = bound == 0 ? left.minX : left.maxX;
                    rightValue = bound == 0 ? right.minX : right.maxX;
                } else {
                    leftValue = bound == 0 ? left.minY : left.maxY;
                    rightValue = bound == 0 ? right.minY : right.maxY;
                }

                if (leftValue != rightValue) {
                    return leftValue < rightValue;
                }
                return a < b;
            }
        );

        return indices;
    }

    static SplitChoice chooseSplitAxis(const std::vector<Entry>& entries) {
        Coord bestMargin = std::numeric_limits<Coord>::max();
        SplitChoice choice;

        for (std::size_t axis = 0; axis < 2; ++axis) {
            for (std::size_t bound = 0; bound < 2; ++bound) {
                const std::vector<std::size_t> order =
                    sortedIndices(entries, axis, bound);
                Coord margin{};

                for (std::size_t k = minEntries();
                     k <= entries.size() - minEntries();
                     ++k) {
                    Rectangle left;
                    Rectangle right;

                    for (std::size_t i = 0; i < k; ++i) {
                        left = unionRect(left, entries[order[i]].rectangle);
                    }
                    for (std::size_t i = k; i < order.size(); ++i) {
                        right = unionRect(right, entries[order[i]].rectangle);
                    }
                    margin += left.perimeter() + right.perimeter();
                }

                if (margin < bestMargin) {
                    bestMargin = margin;
                    choice.axis = axis;
                    choice.bound = bound;
                }
            }
        }

        return choice;
    }

    static std::size_t chooseSplitIndex(
        const std::vector<Entry>& entries,
        const std::vector<std::size_t>& order
    ) {
        Coord bestOverlap = std::numeric_limits<Coord>::max();
        Coord bestArea = std::numeric_limits<Coord>::max();
        std::size_t chosen = minEntries();

        for (std::size_t k = minEntries();
             k <= entries.size() - minEntries();
             ++k) {
            Rectangle left;
            Rectangle right;

            for (std::size_t i = 0; i < k; ++i) {
                left = unionRect(left, entries[order[i]].rectangle);
            }
            for (std::size_t i = k; i < order.size(); ++i) {
                right = unionRect(right, entries[order[i]].rectangle);
            }

            const Coord overlap = intersectionRect(left, right).area();
            const Coord area = left.area() + right.area();

            if (overlap < bestOverlap ||
                (overlap == bestOverlap && area < bestArea)) {
                bestOverlap = overlap;
                bestArea = area;
                chosen = k;
            }
        }

        return chosen;
    }

    Entry splitNode(Node& node) {
        SplitChoice axisChoice = chooseSplitAxis(node.entries);
        const std::vector<std::size_t> order = sortedIndices(
            node.entries, axisChoice.axis, axisChoice.bound
        );
        axisChoice.index = chooseSplitIndex(node.entries, order);

        auto right = std::make_unique<Node>(node.leaf, node.level);
        right->entries.reserve(node.entries.size() - axisChoice.index);

        for (std::size_t i = axisChoice.index; i < order.size(); ++i) {
            right->entries.push_back(std::move(node.entries[order[i]]));
        }

        std::vector<Entry> kept;
        kept.reserve(axisChoice.index);
        for (std::size_t i = 0; i < axisChoice.index; ++i) {
            kept.push_back(std::move(node.entries[order[i]]));
        }
        node.entries = std::move(kept);

        Entry rightEntry;
        rightEntry.rectangle = boundingRectangle(*right);
        rightEntry.child = std::move(right);
        return rightEntry;
    }

    static std::size_t reinsertCount() {
        return forcedReinsertCount();
    }

    InsertResult insertEntry(
        Entry entry,
        std::size_t targetLevel,
        Node& node,
        std::vector<bool>& reinserted
    ) {
        if (node.level == targetLevel) {
            node.entries.push_back(std::move(entry));

            if (node.entries.size() <= MaxEntries) {
                InsertResult result;
                result.changed = true;
                return result;
            }

            if (&node != root_.get() && !reinserted[node.level]) {
                reinserted[node.level] = true;
                InsertResult result;
                result.reinsertions = removeForcedReinserts(node);
                result.changed = true;
                return result;
            }

            InsertResult result;
            result.sibling = splitNode(node);
            result.split = true;
            result.changed = true;
            return result;
        }

        const std::size_t childIndex = chooseSubtree(entry.rectangle, node);
        Node& child = *node.entries[childIndex].child;
        InsertResult childResult =
            insertEntry(std::move(entry), targetLevel, child, reinserted);

        if (childResult.changed) {
            node.entries[childIndex].rectangle = boundingRectangle(child);
        }
        if (!childResult.split) {
            childResult.sibling = Entry{};
            return childResult;
        }

        InsertResult result;
        node.entries.push_back(std::move(childResult.sibling));
        if (node.entries.size() <= MaxEntries) {
            result.reinsertions = std::move(childResult.reinsertions);
            result.changed = true;
            return result;
        }

        if (&node != root_.get() && !reinserted[node.level]) {
            reinserted[node.level] = true;
            result.reinsertions = removeForcedReinserts(node);
            for (Entry& entry : childResult.reinsertions) {
                result.reinsertions.push_back(std::move(entry));
            }
            result.changed = true;
            return result;
        }

        result.sibling = splitNode(node);
        result.split = true;
        for (Entry& entry : childResult.reinsertions) {
            result.reinsertions.push_back(std::move(entry));
        }
        result.changed = true;
        return result;
    }

    std::vector<Entry> removeForcedReinserts(Node& node) {
        const Point<Coord> nodeCenter = center(boundingRectangle(node));
        std::vector<std::size_t> order(node.entries.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            order[i] = i;
        }

        std::sort(
            order.begin(),
            order.end(),
            [&](std::size_t a, std::size_t b) {
                const Coord distanceA = centerDistanceSquared(
                    node.entries[a].rectangle, nodeCenter
                );
                const Coord distanceB = centerDistanceSquared(
                    node.entries[b].rectangle, nodeCenter
                );
                if (distanceA != distanceB) {
                    return distanceA > distanceB;
                }
                return a < b;
            }
        );

        const std::size_t count = reinsertCount();
        std::vector<Entry> removed;
        removed.reserve(count);

        for (std::size_t i = 0; i < count; ++i) {
            removed.push_back(std::move(node.entries[order[i]]));
        }

        std::vector<bool> taken(node.entries.size(), false);
        for (std::size_t i = 0; i < count; ++i) {
            taken[order[i]] = true;
        }

        std::vector<Entry> kept;
        kept.reserve(node.entries.size() - count);
        for (std::size_t i = 0; i < node.entries.size(); ++i) {
            if (!taken[i]) {
                kept.push_back(std::move(node.entries[i]));
            }
        }
        node.entries = std::move(kept);
        return removed;
    }

    void insertEntryFromRoot(
        Entry entry,
        std::size_t targetLevel,
        std::vector<bool>& reinserted
    ) {
        if (reinserted.size() <= rootLevel()) {
            reinserted.resize(rootLevel() + 1, false);
        }

        InsertResult result =
            insertEntry(std::move(entry), targetLevel, *root_, reinserted);
        processReinsertions(std::move(result), reinserted);
    }

    void processReinsertions(
        InsertResult result,
        std::vector<bool>& reinserted
    ) {
        if (result.split) {
            auto newRoot = std::make_unique<Node>(false, root_->level + 1);
            Entry leftEntry;
            leftEntry.rectangle = boundingRectangle(*root_);
            leftEntry.child = std::move(root_);
            newRoot->entries.push_back(std::move(leftEntry));
            newRoot->entries.push_back(std::move(result.sibling));
            root_ = std::move(newRoot);
        }

        for (Entry& entry : result.reinsertions) {
            insertEntryFromRoot(
                std::move(entry),
                orphanLevel(entry),
                reinserted
            );
        }
    }

    void insertEntryAtLevel(Entry entry, std::size_t targetLevel) {
        std::vector<bool> reinserted(rootLevel() + 1, false);
        if (reinserted.size() <= rootLevel()) {
            reinserted.resize(rootLevel() + 1, false);
        }

        InsertResult result =
            insertEntry(std::move(entry), targetLevel, *root_, reinserted);
        processReinsertions(std::move(result), reinserted);
    }

    bool eraseRecursive(
        Node& node,
        const Rectangle& rectangle,
        const Value& value,
        bool isRoot,
        std::vector<Entry>& orphans
    ) {
        if (node.leaf) {
            std::size_t found = node.entries.size();
            for (std::size_t i = 0; i < node.entries.size(); ++i) {
                const Entry& entry = node.entries[i];
                if (entry.rectangle.minX == rectangle.minX &&
                    entry.rectangle.minY == rectangle.minY &&
                    entry.rectangle.maxX == rectangle.maxX &&
                    entry.rectangle.maxY == rectangle.maxY &&
                    *entry.value == value) {
                    found = i;
                    break;
                }
            }

            if (found == node.entries.size()) {
                return false;
            }

            node.entries.erase(node.entries.begin() +
                               static_cast<std::ptrdiff_t>(found));
            if (!isRoot && node.entries.size() < minEntries()) {
                orphans = std::move(node.entries);
            }
            return true;
        }

        bool removed = false;
        for (std::size_t i = 0; i < node.entries.size();) {
            if (!intersects(node.entries[i].rectangle, rectangle)) {
                ++i;
                continue;
            }

            std::vector<Entry> childOrphans;
            Node& child = *node.entries[i].child;
            removed = eraseRecursive(
                child, rectangle, value, false, childOrphans
            );

            if (!removed) {
                ++i;
                continue;
            }

            if (childOrphans.empty()) {
                node.entries[i].rectangle = boundingRectangle(child);
                break;
            }

            for (Entry& orphan : childOrphans) {
                orphans.push_back(std::move(orphan));
            }
            node.entries.erase(
                node.entries.begin() + static_cast<std::ptrdiff_t>(i)
            );
            break;
        }

        if (!removed) {
            return false;
        }

        if (!isRoot && node.entries.size() < minEntries()) {
            std::vector<Entry> currentOrphans = std::move(node.entries);
            for (Entry& orphan : currentOrphans) {
                orphans.push_back(std::move(orphan));
            }
            node.entries.clear();
        }
        return true;
    }

    void reinsertOrphans(std::vector<Entry>& orphans) {
        pruneEmptyChildren(*root_);
        while (root_->entries.size() == 1 && !root_->leaf) {
            root_ = std::move(root_->entries.front().child);
        }

        if (orphans.empty()) {
            return;
        }

        std::sort(
            orphans.begin(),
            orphans.end(),
            [](const Entry& a, const Entry& b) {
                return orphanLevel(a) > orphanLevel(b);
            }
        );

        if (root_->entries.empty() ||
            root_->leaf != (orphans.front().child == nullptr)) {
            root_ = std::make_unique<Node>(
                orphans.front().child == nullptr,
                orphanLevel(orphans.front())
            );
        }

        for (Entry& orphan : orphans) {
            insertEntryAtLevel(std::move(orphan), orphanLevel(orphan));
        }

        while (root_->entries.size() == 1 && !root_->leaf) {
            root_ = std::move(root_->entries.front().child);
        }
    }

    static std::size_t orphanLevel(const Entry& entry) {
        return entry.child == nullptr ? 0 : entry.child->level + 1;
    }

    void pruneEmptyChildren(Node& node) {
        if (node.leaf) {
            return;
        }

        for (std::size_t i = 0; i < node.entries.size();) {
            Node& child = *node.entries[i].child;
            pruneEmptyChildren(child);
            if (child.entries.empty()) {
                node.entries.erase(
                    node.entries.begin() + static_cast<std::ptrdiff_t>(i)
                );
            } else {
                node.entries[i].rectangle = boundingRectangle(child);
                ++i;
            }
        }
    }

    template <typename Callback>
    void queryIntersectsRecursive(
        const Node& node,
        const Rectangle& query,
        Callback& callback
    ) const {
        if (node.leaf) {
            for (const Entry& entry : node.entries) {
                if (intersects(entry.rectangle, query)) {
                    callback(*entry.value);
                }
            }
            return;
        }

        for (const Entry& entry : node.entries) {
            if (intersects(entry.rectangle, query)) {
                queryIntersectsRecursive(*entry.child, query, callback);
            }
        }
    }

    template <typename Callback>
    void queryContainedRecursive(
        const Node& node,
        const Rectangle& query,
        Callback& callback
    ) const {
        if (node.leaf) {
            for (const Entry& entry : node.entries) {
                if (encloses(query, entry.rectangle)) {
                    callback(*entry.value);
                }
            }
            return;
        }

        for (const Entry& entry : node.entries) {
            if (intersects(entry.rectangle, query)) {
                queryContainedRecursive(*entry.child, query, callback);
            }
        }
    }

    bool validateNode(const Node& node, bool isRoot) const {
        if (node.entries.empty()) {
            return isRoot;
        }
        if (!isRoot && node.entries.size() < minEntries()) {
            return false;
        }
        if (node.entries.size() > MaxEntries) {
            return false;
        }

        Rectangle expected;
        for (const Entry& entry : node.entries) {
            expected = unionRect(expected, entry.rectangle);
            if (node.leaf) {
                if (!entry.value || entry.child) {
                    return false;
                }
                if (node.level != 0) {
                    return false;
                }
            } else {
                if (entry.value || !entry.child) {
                    return false;
                }
                if (entry.child->level + 1 != node.level) {
                    return false;
                }
                if (!validateNode(*entry.child, false)) {
                    return false;
                }
            }
        }

        return expected.minX == boundingRectangle(node).minX &&
               expected.minY == boundingRectangle(node).minY &&
               expected.maxX == boundingRectangle(node).maxX &&
               expected.maxY == boundingRectangle(node).maxY;
    }
};

}  // namespace rstar

#endif
