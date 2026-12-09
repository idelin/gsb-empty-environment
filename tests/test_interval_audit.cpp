#include "interval_audit.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace interval_audit;

namespace {

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed: %s at %s:%d\n", expression, file, line);
        std::abort();
    }
}

#define CHECK(condition) check((condition), #condition, __FILE__, __LINE__)

struct NaiveInterval {
    int64_t start;
    int64_t end;
    int64_t weight;
    bool alive;
};

struct ExpectedResult {
    int64_t max_weight;
    int64_t peak_time;
    uint64_t covered_duration;
    int64_t overlap_count;
};

ExpectedResult naive_query(const std::vector<NaiveInterval>& intervals,
                          int64_t left, int64_t right) {
    ExpectedResult expected{0, left, 0, 0};
    if (left >= right) return expected;

    for (int64_t time = left; time < right; ++time) {
        int64_t weight = 0;
        bool covered = false;
        for (const NaiveInterval& interval : intervals) {
            if (!interval.alive) continue;
            if (interval.start <= time && time < interval.end) {
                weight += interval.weight;
                covered = true;
            }
        }
        if (weight > expected.max_weight) {
            expected.max_weight = weight;
            expected.peak_time = time;
        }
        if (covered) ++expected.covered_duration;
    }

    for (const NaiveInterval& interval : intervals) {
        if (!interval.alive || interval.start == interval.end) continue;
        const int64_t overlap_left = std::max(interval.start, left);
        const int64_t overlap_right = std::min(interval.end, right);
        if (overlap_left < overlap_right) ++expected.overlap_count;
    }
    return expected;
}

void compare_query(IntervalAudit& audit,
                   const std::vector<NaiveInterval>& intervals,
                   int64_t left, int64_t right) {
    AuditResult actual = audit.query(left, right);
    ExpectedResult expected = naive_query(intervals, left, right);

    CHECK(actual.max_weight == expected.max_weight);
    CHECK(actual.peak_time == expected.peak_time);
    CHECK(actual.covered_duration == expected.covered_duration);
    CHECK(actual.overlap_count == expected.overlap_count);
}

void test_basic_semantics() {
    IntervalAudit audit;
    const uint64_t a = audit.add(0, 10, 1);
    const uint64_t b = audit.add(5, 15, 2);
    const uint64_t c = audit.add(10, 20, 3);
    CHECK(a == 0 && b == 1 && c == 2);

    AuditResult all = audit.query(0, 20);
    CHECK(all.max_weight == 5);
    CHECK(all.peak_time == 10);
    CHECK(all.covered_duration == 20);
    CHECK(all.overlap_count == 3);

    AuditResult first_window = audit.query(0, 10);
    CHECK(first_window.max_weight == 3);
    CHECK(first_window.peak_time == 5);
    CHECK(first_window.covered_duration == 10);
    CHECK(first_window.overlap_count == 2);

    AuditResult boundary_window = audit.query(10, 15);
    CHECK(boundary_window.max_weight == 5);
    CHECK(boundary_window.peak_time == 10);
    CHECK(boundary_window.covered_duration == 5);
    CHECK(boundary_window.overlap_count == 2);

    AuditResult clipped_left = audit.query(1, 6);
    CHECK(clipped_left.max_weight == 3);
    CHECK(clipped_left.peak_time == 5);
    CHECK(clipped_left.covered_duration == 5);
    CHECK(clipped_left.overlap_count == 2);

    AuditResult inside_segment = audit.query(6, 10);
    CHECK(inside_segment.max_weight == 3);
    CHECK(inside_segment.peak_time == 6);
    CHECK(inside_segment.covered_duration == 4);
    CHECK(inside_segment.overlap_count == 2);

    AuditResult empty_window = audit.query(20, 30);
    CHECK(empty_window.max_weight == 0);
    CHECK(empty_window.peak_time == 20);
    CHECK(empty_window.covered_duration == 0);
    CHECK(empty_window.overlap_count == 0);

    AuditResult reversed_window = audit.query(10, 10);
    CHECK(reversed_window.max_weight == 0);
    CHECK(reversed_window.covered_duration == 0);
    CHECK(reversed_window.overlap_count == 0);

    CHECK(audit.remove(0));
    CHECK(!audit.remove(0));
    AuditResult after_remove = audit.query(0, 20);
    CHECK(after_remove.max_weight == 5);
    CHECK(after_remove.peak_time == 10);
    CHECK(after_remove.covered_duration == 15);
    CHECK(after_remove.overlap_count == 2);

    CHECK(audit.remove(1));
    CHECK(audit.remove(2));
    AuditResult empty_store = audit.query(0, 20);
    CHECK(empty_store.max_weight == 0);
    CHECK(empty_store.covered_duration == 0);
    CHECK(empty_store.overlap_count == 0);
    CHECK(!audit.remove(999));
}

void test_adjacent_zero_and_extremes() {
    IntervalAudit audit;
    audit.add(0, 5, 1);
    audit.add(5, 10, 2);
    AuditResult adjacent = audit.query(0, 10);
    CHECK(adjacent.max_weight == 2);
    CHECK(adjacent.peak_time == 5);
    CHECK(adjacent.covered_duration == 10);
    CHECK(adjacent.overlap_count == 2);

    const uint64_t zero_id = audit.add(5, 5, 100);
    AuditResult with_zero = audit.query(0, 10);
    CHECK(with_zero.max_weight == 2);
    CHECK(with_zero.peak_time == 5);
    CHECK(with_zero.covered_duration == 10);
    CHECK(with_zero.overlap_count == 2);
    CHECK(audit.remove(zero_id));

    IntervalAudit extreme;
    extreme.add(INT64_MIN, INT64_MAX, 7);
    AuditResult full = extreme.query(INT64_MIN, INT64_MAX);
    CHECK(full.max_weight == 7);
    CHECK(full.peak_time == INT64_MIN);
    CHECK(full.covered_duration == UINT64_MAX);
    CHECK(full.overlap_count == 1);

    AuditResult min_tail = extreme.query(INT64_MIN, INT64_MIN + 1);
    CHECK(min_tail.max_weight == 7);
    CHECK(min_tail.peak_time == INT64_MIN);
    CHECK(min_tail.covered_duration == 1);
    CHECK(min_tail.overlap_count == 1);

    AuditResult max_tail = extreme.query(INT64_MAX - 1, INT64_MAX);
    CHECK(max_tail.max_weight == 7);
    CHECK(max_tail.peak_time == INT64_MAX - 1);
    CHECK(max_tail.covered_duration == 1);
    CHECK(max_tail.overlap_count == 1);

    IntervalAudit high_concurrency;
    for (int i = 0; i < 100001; ++i)
        high_concurrency.add(0, 1, 1);
    AuditResult high = high_concurrency.query(0, 1);
    CHECK(high.max_weight == 100001);
    CHECK(high.peak_time == 0);
    CHECK(high.covered_duration == 1);
    CHECK(high.overlap_count == 100001);
}

void test_random_online() {
    std::mt19937_64 rng(0x123456789abcdefULL);
    constexpr int64_t coordinate_limit = 2000;
    IntervalAudit audit;
    std::vector<NaiveInterval> intervals;
    intervals.reserve(3000);

    for (int i = 0; i < 500; ++i) {
        int64_t start = static_cast<int64_t>(rng() % coordinate_limit);
        int64_t end = start;
        if (rng() % 10 != 0) end += 1 + static_cast<int64_t>(rng() % 25);
        int64_t weight = 1 + static_cast<int64_t>(rng() % 5);
        audit.add(start, end, weight);
        intervals.push_back({start, end, weight, true});
    }

    for (int operation = 0; operation < 4000; ++operation) {
        const int choice = static_cast<int>(rng() % 10);
        if (choice < 4 && !intervals.empty()) {
            const size_t index = static_cast<size_t>(rng() % intervals.size());
            const uint64_t id = static_cast<uint64_t>(index);
            if (intervals[index].alive && audit.remove(id))
                intervals[index].alive = false;
        } else if (choice < 7) {
            int64_t start = static_cast<int64_t>(rng() % coordinate_limit);
            int64_t end = start;
            if (rng() % 10 != 0) end += 1 + static_cast<int64_t>(rng() % 25);
            int64_t weight = 1 + static_cast<int64_t>(rng() % 5);
            audit.add(start, end, weight);
            intervals.push_back({start, end, weight, true});
        } else {
            int64_t left = static_cast<int64_t>(rng() % coordinate_limit);
            int64_t right = left + 1 + static_cast<int64_t>(rng() % 120);
            if (right > coordinate_limit + 100) right = coordinate_limit + 100;
            compare_query(audit, intervals, left, right);
        }
    }

    for (int i = 0; i < 300; ++i) {
        int64_t left = static_cast<int64_t>(rng() % coordinate_limit);
        int64_t right = left + 1 + static_cast<int64_t>(rng() % 100);
        compare_query(audit, intervals, left, right);
    }
}

void test_random_bulk() {
    std::mt19937_64 rng(0xfeedfacecafebeefULL);
    constexpr int64_t coordinate_limit = 5000;
    std::vector<IntervalInput> input;
    input.reserve(20000);
    std::vector<NaiveInterval> intervals;
    intervals.reserve(20000);

    for (int i = 0; i < 20000; ++i) {
        int64_t start = static_cast<int64_t>(rng() % coordinate_limit);
        int64_t end = start + 1 + static_cast<int64_t>(rng() % 300);
        int64_t weight = 1 + static_cast<int64_t>(rng() % 12);
        input.push_back({start, end, weight});
        intervals.push_back({start, end, weight, true});
    }

    IntervalAudit audit;
    audit.bulk_insert(std::move(input));

    for (int i = 0; i < 120; ++i) {
        int64_t left = static_cast<int64_t>(rng() % coordinate_limit);
        int64_t right = left + 1 + static_cast<int64_t>(rng() % 500);
        compare_query(audit, intervals, left, right);
    }

    for (int i = 0; i < 1000; ++i) {
        const size_t id = static_cast<size_t>(rng() % intervals.size());
        if (intervals[id].alive && audit.remove(static_cast<uint64_t>(id)))
            intervals[id].alive = false;
    }

    for (int i = 0; i < 120; ++i) {
        int64_t left = static_cast<int64_t>(rng() % coordinate_limit);
        int64_t right = left + 1 + static_cast<int64_t>(rng() % 500);
        compare_query(audit, intervals, left, right);
    }
}

void test_invalid_input() {
    IntervalAudit audit;
    bool threw = false;
    try {
        audit.add(10, 5, 1);
    } catch (const InvalidIntervalError&) {
        threw = true;
    }
    CHECK(threw);

    std::vector<IntervalInput> bad{{10, 5, 1}};
    bool bulk_threw = false;
    try {
        audit.bulk_insert(std::move(bad));
    } catch (const InvalidIntervalError&) {
        bulk_threw = true;
    }
    CHECK(bulk_threw);
}

} // namespace

int main() {
    test_basic_semantics();
    test_adjacent_zero_and_extremes();
    test_random_online();
    test_random_bulk();
    test_invalid_input();
    std::printf("interval audit tests passed\n");
    return 0;
}
