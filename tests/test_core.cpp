#include "../native/seqclosed_core.cpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>

using seqclosed::OutputResult;
using seqclosed::Request;

struct GoldenRecord {
    std::vector<uint32_t> pattern;
    uint64_t support = 0;
    uint64_t first_sum = 0;
};

static uint64_t lookback_for(uint64_t max_gap, bool enabled, bool distance_mode) {
    if (!enabled) return UINT64_MAX;
    if (distance_mode) return max_gap;
    if (max_gap == UINT64_MAX) return UINT64_MAX;
    return max_gap + 1;
}

static void enumerate_sequence(const std::vector<uint32_t>& sequence,
                               uint64_t lookback,
                               size_t max_length,
                               std::vector<uint32_t>& pattern,
                               int previous,
                               uint32_t first_start,
                               std::map<std::vector<uint32_t>, uint32_t>& first_by_pattern) {
    if (!pattern.empty()) {
        auto it = first_by_pattern.find(pattern);
        if (it == first_by_pattern.end() || first_start < it->second) {
            first_by_pattern[pattern] = first_start;
        }
    }
    if (pattern.size() >= max_length) {
        return;
    }

    for (int index = previous + 1; index < static_cast<int>(sequence.size()); ++index) {
        if (previous >= 0) {
            uint64_t distance = static_cast<uint64_t>(index - previous);
            if (distance > lookback) {
                continue;
            }
        }
        pattern.push_back(sequence[index]);
        enumerate_sequence(sequence, lookback, max_length, pattern, index,
                           pattern.size() == 1 ? static_cast<uint32_t>(index) : first_start,
                           first_by_pattern);
        pattern.pop_back();
    }
}

static std::vector<GoldenRecord> golden_mine(
    const std::vector<std::vector<uint32_t>>& sequences,
    uint64_t min_support, size_t max_length, uint64_t max_gap,
    bool gap_enabled, bool distance_mode) {
    uint64_t lookback = lookback_for(max_gap, gap_enabled, distance_mode);
    std::map<std::vector<uint32_t>, std::pair<uint64_t, uint64_t>> statistics;

    for (const auto& sequence : sequences) {
        std::map<std::vector<uint32_t>, uint32_t> first_by_pattern;
        std::vector<uint32_t> pattern;
        enumerate_sequence(sequence, lookback, max_length, pattern, -1, 0,
                            first_by_pattern);
        for (const auto& [candidate, first_position] : first_by_pattern) {
            auto& stat = statistics[candidate];
            ++stat.first;
            stat.second += first_position;
        }
    }

    std::vector<GoldenRecord> frequent;
    for (auto& [pattern, stat] : statistics) {
        if (stat.first >= min_support && pattern.size() <= max_length) {
            frequent.push_back({pattern, stat.first, stat.second});
        }
    }

    std::vector<GoldenRecord> closed;
    for (size_t i = 0; i < frequent.size(); ++i) {
        bool is_closed = true;
        for (size_t j = 0; j < frequent.size(); ++j) {
            if (i == j || frequent[j].pattern.size() <= frequent[i].pattern.size() ||
                frequent[j].support != frequent[i].support) {
                continue;
            }
            size_t matched = 0;
            for (uint32_t event : frequent[j].pattern) {
                if (matched < frequent[i].pattern.size() &&
                    frequent[i].pattern[matched] == event) {
                    ++matched;
                }
            }
            if (matched == frequent[i].pattern.size()) {
                is_closed = false;
                break;
            }
        }
        if (is_closed) {
            closed.push_back(frequent[i]);
        }
    }

    std::sort(closed.begin(), closed.end(),
              [](const GoldenRecord& left, const GoldenRecord& right) {
                  if (left.support != right.support) return left.support > right.support;
                  return left.pattern < right.pattern;
              });
    return closed;
}

static void compact_input(const std::vector<std::vector<uint32_t>>& sequences,
                          std::vector<uint32_t>& events,
                          std::vector<uint64_t>& offsets) {
    offsets.clear();
    events.clear();
    offsets.push_back(0);
    for (const auto& sequence : sequences) {
        events.insert(events.end(), sequence.begin(), sequence.end());
        offsets.push_back(static_cast<uint64_t>(events.size()));
    }
}

static void check_case(const std::vector<std::vector<uint32_t>>& sequences,
                      uint64_t min_support, int max_length, uint64_t max_gap,
                      bool gap_enabled, bool distance_mode, int case_id) {
    std::vector<uint32_t> events;
    std::vector<uint64_t> offsets;
    compact_input(sequences, events, offsets);

    Request request{};
    request.events = events.data();
    request.offsets = offsets.data();
    request.sequence_count = sequences.size();
    request.min_support = min_support;
    request.max_length = max_length;
    request.max_gap = max_gap;
    request.gap_enabled = gap_enabled ? 1 : 0;
    request.gap_distance_mode = distance_mode ? 1 : 0;

    OutputResult output{};
    int rc = seqclosed_mine_u32(&request, &output);
    if (rc != 0) {
        std::fprintf(stderr, "case %d native error: %s\n", case_id,
                     seqclosed_last_error());
        std::exit(1);
    }

    std::vector<GoldenRecord> expected = golden_mine(
        sequences, min_support, static_cast<size_t>(max_length < 0 ? 8 : max_length),
        max_gap, gap_enabled, distance_mode);

    if (output.count != expected.size()) {
        std::fprintf(stderr, "case %d mismatch count: native %llu expected %zu\n",
                     case_id, static_cast<unsigned long long>(output.count),
                     expected.size());
        for (uint64_t i = 0; i < output.count; ++i) {
            std::fprintf(stderr, " native %llu support=%llu pattern=",
                         static_cast<unsigned long long>(i),
                         static_cast<unsigned long long>(output.patterns[i].support));
            for (uint64_t j = 0; j < output.patterns[i].pattern_length; ++j) {
                std::fprintf(stderr, "%u ", output.patterns[i].pattern[j]);
            }
            std::fputc('\n', stderr);
        }
        for (const auto& record : expected) {
            std::fprintf(stderr, " expected support=%llu pattern=",
                         static_cast<unsigned long long>(record.support));
            for (uint32_t event : record.pattern) std::fprintf(stderr, "%u ", event);
            std::fputc('\n', stderr);
        }
        std::exit(1);
    }

    for (size_t i = 0; i < expected.size(); ++i) {
        const auto& actual = output.patterns[i];
        const auto& wanted = expected[i];
        if (actual.pattern_length != wanted.pattern.size() ||
            !std::equal(wanted.pattern.begin(), wanted.pattern.end(), actual.pattern) ||
            actual.support != wanted.support ||
            actual.first_position_sum != wanted.first_sum) {
            std::fprintf(stderr, "case %d record %zu mismatch\n", case_id, i);
            std::fprintf(stderr, " actual len=%llu support=%llu sum=%llu\n",
                         static_cast<unsigned long long>(actual.pattern_length),
                         static_cast<unsigned long long>(actual.support),
                         static_cast<unsigned long long>(actual.first_position_sum));
            std::fprintf(stderr, " wanted len=%zu support=%llu sum=%llu\n",
                         wanted.pattern.size(),
                         static_cast<unsigned long long>(wanted.support),
                         static_cast<unsigned long long>(wanted.first_sum));
            std::exit(1);
        }
        double expected_mean =
            static_cast<double>(wanted.first_sum) / static_cast<double>(wanted.support);
        if (std::abs(actual.first_position_mean - expected_mean) > 1e-12) {
            std::fprintf(stderr, "case %d mean mismatch\n", case_id);
            std::exit(1);
        }
    }

    seqclosed_free_result(&output);
}

int main() {
    {
        std::vector<std::vector<uint32_t>> data = {
            {0, 1, 2, 1, 3},
            {0, 1, 2, 3},
            {0, 2, 1, 3},
        };
        check_case(data, 2, 4, 1, true, false, 1);
        check_case(data, 2, 4, 0, true, false, 2);
        check_case(data, 2, 4, 2, true, true, 3);
        check_case(data, 2, 4, 0, false, false, 4);
        check_case(data, 3, 3, 2, true, false, 5);
    }

    std::mt19937 rng(0x5EED1234);
    for (int case_id = 100; case_id < 900; ++case_id) {
        std::uniform_int_distribution<int> sequence_count_dist(1, 9);
        std::uniform_int_distribution<int> length_dist(0, 8);
        std::uniform_int_distribution<int> event_dist(0, 4);
        std::uniform_int_distribution<int> support_dist(1, 4);
        std::uniform_int_distribution<int> max_len_dist(1, 5);
        std::uniform_int_distribution<int> gap_dist(0, 4);

        std::vector<std::vector<uint32_t>> sequences;
        int count = sequence_count_dist(rng);
        for (int s = 0; s < count; ++s) {
            int length = length_dist(rng);
            std::vector<uint32_t> sequence;
            for (int i = 0; i < length; ++i) {
                sequence.push_back(static_cast<uint32_t>(event_dist(rng)));
            }
            sequences.push_back(std::move(sequence));
        }

        bool gap_enabled = (case_id % 3 != 0);
        bool distance_mode = (case_id % 2 == 0);
        check_case(sequences, support_dist(rng), max_len_dist(rng),
                   static_cast<uint64_t>(gap_dist(rng)), gap_enabled,
                   distance_mode, case_id);
    }

    std::printf("all core differential tests passed\n");
    return 0;
}
