#include "rstar_tree.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using Rectangle = rstar::Rect<int>;
using Point = rstar::Point<int>;
using Tree = rstar::RStarTree<int, int, 4>;

struct TestFailure : std::exception {
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw TestFailure(message);
    }
}

#define CHECK(expression) check((expression), #expression)

struct Record {
    int id;
    Rectangle rectangle;
};

class DeterministicRng {
public:
    explicit DeterministicRng(unsigned seed) : state_(seed) {}

    int next(int low, int high) {
        state_ = state_ * 1103515245u + 12345u;
        const unsigned value = (state_ / 65536u) % 32768u;
        return low + static_cast<int>(
            value % static_cast<unsigned>(high - low + 1)
        );
    }

private:
    unsigned state_;
};

std::vector<Record> makeHighOverlapRecords() {
    DeterministicRng rng(987654321u);
    std::vector<Record> records;

    for (int id = 0; id < 450; ++id) {
        const int x = rng.next(0, 80);
        const int y = rng.next(0, 80);
        const int width = rng.next(8, 35);
        const int height = rng.next(8, 35);
        records.push_back(Record{
            id,
            Rectangle(x, y, x + width, y + height)
        });
    }

    for (int id = 450; id < 650; ++id) {
        const int kind = id % 3;
        if (kind == 0) {
            const int x = rng.next(0, 100);
            const int y = rng.next(0, 100);
            records.push_back(Record{id, Rectangle::point(x, y)});
        } else if (kind == 1) {
            const int x = rng.next(0, 100);
            const int y = rng.next(0, 100);
            records.push_back(Record{
                id,
                Rectangle(x, y, x, y + rng.next(1, 12))
            });
        } else {
            const int x = rng.next(0, 100);
            const int y = rng.next(0, 100);
            records.push_back(Record{
                id,
                Rectangle(x, y, x + rng.next(1, 12), y)
            });
        }
    }

    return records;
}

Tree buildTree(const std::vector<Record>& records) {
    Tree tree;
    for (const Record& record : records) {
        tree.insert(record.rectangle, record.id);
        CHECK(tree.validateStructure());
    }
    CHECK(tree.size() == records.size());
    return tree;
}

std::vector<int> collectIntersects(
    const Tree& tree,
    const Rectangle& query
) {
    std::vector<int> result;
    tree.queryIntersects(query, [&](int id) { result.push_back(id); });
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<int> bruteIntersects(
    const std::vector<Record>& records,
    const Rectangle& query
) {
    std::vector<int> result;
    for (const Record& record : records) {
        if (rstar::intersects(record.rectangle, query)) {
            result.push_back(record.id);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<int> collectContained(
    const Tree& tree,
    const Rectangle& query
) {
    std::vector<int> result;
    tree.queryContained(query, [&](int id) { result.push_back(id); });
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<int> bruteContained(
    const std::vector<Record>& records,
    const Rectangle& query
) {
    std::vector<int> result;
    for (const Record& record : records) {
        if (rstar::encloses(query, record.rectangle)) {
            result.push_back(record.id);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<int> bruteNearest(
    const std::vector<Record>& records,
    const Point& point,
    std::size_t k
) {
    std::vector<Record> ordered = records;
    std::sort(
        ordered.begin(),
        ordered.end(),
        [&](const Record& a, const Record& b) {
            const int distanceA =
                rstar::minDistanceSquared(a.rectangle, point);
            const int distanceB =
                rstar::minDistanceSquared(b.rectangle, point);
            if (distanceA != distanceB) {
                return distanceA < distanceB;
            }
            return a.id < b.id;
        }
    );

    std::vector<int> result;
    for (std::size_t i = 0; i < k && i < ordered.size(); ++i) {
        result.push_back(ordered[i].id);
    }
    return result;
}

void verifyAllQueries(
    const Tree& tree,
    const std::vector<Record>& records,
    const std::vector<Rectangle>& queries
) {
    for (const Rectangle& query : queries) {
        CHECK(
            collectIntersects(tree, query) ==
            bruteIntersects(records, query)
        );
        CHECK(
            collectContained(tree, query) ==
            bruteContained(records, query)
        );
    }
}

void testConstants() {
    static_assert(Tree::maxEntries() == 4);
    static_assert(Tree::minEntries() == 1);
    static_assert(Tree::forcedReinsertCount() == 1);
    rstar::RStarTree<int, int, 10> larger;
    CHECK(larger.maxEntries() == 10);
    static_assert(decltype(larger)::minEntries() == 4);
    static_assert(decltype(larger)::forcedReinsertCount() == 3);
}

void testEmptyAndDegenerateRectangles() {
    Tree tree;
    CHECK(tree.empty());
    CHECK(tree.nearest(Point{1, 1}, 3).empty());

    tree.insert(Rectangle::point(5, 5), 1);
    tree.insert(Rectangle(5, 1, 5, 9), 2);
    tree.insert(Rectangle(1, 5, 9, 5), 3);
    tree.insert(Rectangle::point(9, 9), 4);

    CHECK(tree.size() == 4);
    CHECK(tree.validateStructure());
    CHECK(
        collectIntersects(tree, Rectangle::point(5, 5)) ==
        std::vector<int>({1, 2, 3})
    );
    CHECK(
        collectContained(tree, Rectangle(0, 0, 6, 6)) ==
        std::vector<int>({1})
    );

    const std::vector<int> nearest = tree.nearest(Point{10, 10}, 3);
    CHECK(nearest == std::vector<int>({4, 2, 3}));
}

void testRandomHighOverlapQueriesAndKnn() {
    const std::vector<Record> records = makeHighOverlapRecords();
    Tree tree = buildTree(records);

    const std::vector<Rectangle> queries = {
        Rectangle(-10, -10, 0, 0),
        Rectangle(0, 0, 10, 10),
        Rectangle(20, 25, 55, 60),
        Rectangle(70, 70, 130, 130),
        Rectangle(45, 45, 55, 55),
        Rectangle::point(50, 50),
        Rectangle(50, 50, 50, 50),
        Rectangle(-5, 30, 3, 70)
    };

    verifyAllQueries(tree, records, queries);

    const Point points[] = {
        Point{-50, -50},
        Point{50, 50},
        Point{200, 200},
        Point{0, 100},
        Point{100, 0}
    };

    const std::size_t kValues[] = {
        1,
        5,
        37,
        records.size()
    };

    for (const Point& point : points) {
        for (std::size_t k : kValues) {
            const std::vector<int> expected = bruteNearest(records, point, k);
            const std::vector<int> actual = tree.nearest(point, k);
            CHECK(actual == expected);
            CHECK(actual.size() == k);

            for (std::size_t i = 1; i < actual.size(); ++i) {
                const int previous = rstar::minDistanceSquared(
                    records[static_cast<std::size_t>(actual[i - 1])].rectangle,
                    point
                );
                const int current = rstar::minDistanceSquared(
                    records[static_cast<std::size_t>(actual[i])].rectangle,
                    point
                );
                CHECK(previous <= current);
            }
        }
    }
}

void testDeleteAndReinsertion() {
    const std::vector<Record> initial = makeHighOverlapRecords();
    std::vector<Record> remaining = initial;
    Tree tree = buildTree(initial);

    DeterministicRng rng(24680u);
    std::set<int> removed;

    for (int round = 0; round < 160; ++round) {
        int id = rng.next(0, static_cast<int>(initial.size()) - 1);
        while (removed.count(id) != 0) {
            id = rng.next(0, static_cast<int>(initial.size()) - 1);
        }

        const Rectangle& rectangle =
            initial[static_cast<std::size_t>(id)].rectangle;
        CHECK(tree.erase(rectangle, id));
        CHECK(!tree.erase(rectangle, id));
        removed.insert(id);

        const auto erasePosition = std::find_if(
            remaining.begin(),
            remaining.end(),
            [id](const Record& record) { return record.id == id; }
        );
        remaining.erase(erasePosition);

        CHECK(tree.size() == remaining.size());
        CHECK(tree.validateStructure());

        if (round % 17 == 0) {
            const std::vector<Rectangle> queries = {
                Rectangle(10, 10, 70, 70),
                Rectangle(30, 30, 45, 45),
                Rectangle::point(51, 49),
                Rectangle(-5, -5, 5, 105)
            };
            verifyAllQueries(tree, remaining, queries);
            CHECK(
                tree.nearest(Point{48, 52}, 25) ==
                bruteNearest(remaining, Point{48, 52}, 25)
            );
        }
    }

    const std::vector<Rectangle> finalQueries = {
        Rectangle(-20, -20, 140, 140),
        Rectangle(0, 0, 100, 100),
        Rectangle(25, 35, 75, 80),
        Rectangle::point(0, 0)
    };
    verifyAllQueries(tree, remaining, finalQueries);

    while (!remaining.empty()) {
        const Record record = remaining.back();
        remaining.pop_back();
        CHECK(tree.erase(record.rectangle, record.id));
        CHECK(tree.size() == remaining.size());
        CHECK(tree.validateStructure());
    }

    CHECK(tree.empty());
    CHECK(tree.nearest(Point{0, 0}, 5).empty());
}

void testExactDeleteIdentity() {
    Tree tree;
    const Rectangle shared(0, 0, 4, 4);
    tree.insert(shared, 1);
    tree.insert(shared, 2);
    tree.insert(Rectangle(1, 1, 3, 3), 1);

    CHECK(!tree.erase(Rectangle(0, 0, 4, 5), 1));
    CHECK(tree.erase(shared, 1));
    CHECK(tree.size() == 2);
    CHECK(collectIntersects(tree, shared) == std::vector<int>({1, 2}));
    CHECK(collectContained(tree, shared) == std::vector<int>({1, 2}));
}

void testForcedReinsertWorkload() {
    Tree tree;
    std::vector<Record> records;
    DeterministicRng rng(13579u);

    for (int id = 0; id < 500; ++id) {
        const int x = rng.next(-20, 20);
        const int y = rng.next(-20, 20);
        const Rectangle rectangle(
            x,
            y,
            x + rng.next(0, 10),
            y + rng.next(0, 10)
        );
        records.push_back(Record{id, rectangle});
        tree.insert(rectangle, id);
    }

    CHECK(tree.size() == records.size());
    CHECK(tree.validateStructure());
    verifyAllQueries(
        tree,
        records,
        {
            Rectangle(-25, -25, 25, 25),
            Rectangle(0, 0, 5, 5),
            Rectangle::point(0, 0)
        }
    );
    CHECK(
        tree.nearest(Point{30, 30}, 40) ==
        bruteNearest(records, Point{30, 30}, 40)
    );
}

}  // namespace

int main() {
    const struct TestCase {
        const char* name;
        void (*function)();
    } tests[] = {
        {"constants", testConstants},
        {"degenerate rectangles", testEmptyAndDegenerateRectangles},
        {"high overlap queries and k-NN", testRandomHighOverlapQueriesAndKnn},
        {"delete and underflow reinsertion", testDeleteAndReinsertion},
        {"exact delete identity", testExactDeleteIdentity},
        {"forced reinsert workload", testForcedReinsertWorkload}
    };

    for (const TestCase& test : tests) {
        try {
            test.function();
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const std::exception& error) {
            std::cerr << "[FAIL] " << test.name << ": "
                      << error.what() << '\n';
            return 1;
        }
    }

    return 0;
}
