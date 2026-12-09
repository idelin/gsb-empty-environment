// High-performance exact closed frequent subsequence miner core.
// The C ABI is consumed by seqclosed._native through ctypes.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <limits>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace seqclosed {

#if defined(__GNUC__) || defined(__clang__)
#define SEQ_CLOSED_EXPORT __attribute__((visibility("default")))
#else
#define SEQ_CLOSED_EXPORT
#endif

struct Request {
    const uint32_t* events;
    const uint64_t* offsets;
    uint64_t sequence_count;
    uint64_t min_support;
    int64_t max_length;       // negative means unbounded
    uint64_t max_gap;         // skipped events in the default mode
    int gap_enabled;
    int gap_distance_mode;    // 0: skipped events, 1: index distance
};

struct PatternRecord {
    std::vector<uint32_t> pattern;
    uint64_t support = 0;
    uint64_t first_position_sum = 0;
};

struct OutputPattern {
    uint64_t pattern_length;
    const uint32_t* pattern;
    uint64_t support;
    uint64_t first_position_sum;
    double first_position_mean;
};

struct OutputResult {
    OutputPattern* patterns = nullptr;
    uint64_t count = 0;
};

struct Child {
    uint32_t event = 0;
    uint64_t support = 0;
    uint64_t first_position_sum = 0;
    std::vector<uint32_t> sequences;
};

struct MinState {
    uint32_t position = 0;
    uint32_t first_start = 0;
};

struct MinQueue {
    std::vector<MinState> states;
    size_t head = 0;

    void clear() {
        states.clear();
        head = 0;
    }

    void expire(uint64_t lower_bound) {
        while (head < states.size() &&
               static_cast<uint64_t>(states[head].position) < lower_bound) {
            ++head;
        }
        if (head == states.size()) {
            states.clear();
            head = 0;
        }
    }

    void push(uint32_t position, uint32_t first_start, uint64_t lookback) {
        uint64_t lower_bound =
            static_cast<uint64_t>(position) >= lookback
                ? static_cast<uint64_t>(position) - lookback
                : 0;
        expire(lower_bound);
        while (states.size() > head &&
               states.back().first_start >= first_start) {
            states.pop_back();
        }
        states.push_back({position, first_start});
    }

    bool empty() const { return head >= states.size(); }

    const MinState& front() const { return states[head]; }
};

static thread_local std::string g_last_error;

static void set_error(const std::string& message) {
    g_last_error = message;
}

const char* last_error() {
    return g_last_error.c_str();
}

static bool is_subsequence(const std::vector<uint32_t>& candidate,
                          const std::vector<uint32_t>& target) {
    size_t matched = 0;
    for (uint32_t event : target) {
        if (matched < candidate.size() && candidate[matched] == event) {
            ++matched;
            if (matched == candidate.size()) {
                return true;
            }
        }
    }
    return matched == candidate.size();
}

static uint64_t sequence_content_hash(const uint32_t* data, uint64_t length) {
    uint64_t hash = 0x9e3779b97f4a7c15ULL ^ (length * 0xbf58476d1ce4e5b9ULL);
    for (uint64_t i = 0; i < length; ++i) {
        uint64_t word = static_cast<uint64_t>(data[i]) +
                        0x9e3779b97f4a7c15ULL + i * 0x94d049bb133111ebULL;
        word = (word ^ (word >> 30)) * 0xbf58476d1ce4e5b9ULL;
        word = (word ^ (word >> 27)) * 0x94d049bb133111ebULL;
        hash ^= word + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    }
    return hash;
}

class Miner {
public:
    explicit Miner(const Request& request) : request_(request) {}

    int run(OutputResult& output) {
        const uint64_t original_sequence_count = request_.sequence_count;
        const uint64_t* offsets = request_.offsets;
        const uint32_t* events = request_.events;
        const uint64_t total_events = offsets[original_sequence_count];

        build_unique_sequences();
        const uint32_t sequence_count = static_cast<uint32_t>(unique_count_);

        uint32_t max_event = 0;
        bool has_event = false;
        for (uint64_t i = 0; i < total_events; ++i) {
            if (!has_event || events[i] > max_event) {
                max_event = events[i];
                has_event = true;
            }
        }

        const size_t event_table_size = static_cast<size_t>(max_event + 1);
        seen_token_.assign(event_table_size, 0);
        event_support_.assign(event_table_size, 0);
        event_first_sum_.assign(event_table_size, 0);
        sequences_by_event_.assign(
            event_table_size, std::vector<uint32_t>{});
        local_best_.assign(event_table_size,
                           std::numeric_limits<uint32_t>::max());
        local_mark_.assign(event_table_size, 0);

        for (uint32_t unique_sequence = 0;
             unique_sequence < sequence_count; ++unique_sequence) {
            const uint32_t original_sequence =
                representatives_[unique_sequence];
            const uint64_t begin = offsets[original_sequence];
            const uint64_t end = offsets[original_sequence + 1];
            const uint64_t weight = duplicate_weights_[unique_sequence];
            const uint64_t token =
                static_cast<uint64_t>(unique_sequence) + 1;
            for (uint64_t position = begin; position < end; ++position) {
                const uint32_t event = events[position];
                if (seen_token_[event] != token) {
                    seen_token_[event] = token;
                    event_support_[event] += weight;
                    event_first_sum_[event] +=
                        weight * static_cast<uint64_t>(position - begin);
                    sequences_by_event_[event].push_back(unique_sequence);
                }
            }
        }

        frequent_events_.clear();
        frequent_events_.reserve(event_table_size);
        for (uint32_t event = 0; event <= max_event; ++event) {
            if (event_support_[event] >= request_.min_support) {
                frequent_events_.push_back(event);
            }
        }

        lookback_ = unlimited_lookback();
        if (request_.gap_enabled) {
            if (request_.gap_distance_mode) {
                lookback_ = request_.max_gap;
            } else if (request_.max_gap ==
                       std::numeric_limits<uint64_t>::max()) {
                lookback_ = std::numeric_limits<uint64_t>::max();
            } else {
                lookback_ = request_.max_gap + 1;
            }
        }

        all_patterns_.reserve(256);
        queues_.reserve(static_cast<size_t>(
            request_.max_length > 0 ? request_.max_length : 16));
        const bool debug_timing = std::getenv("SEQ_CLOSED_DEBUG") != nullptr;
        auto phase_start = std::chrono::steady_clock::now();

        for (uint32_t event : frequent_events_) {
            std::vector<uint32_t> pattern;
            pattern.push_back(event);
            dfs(pattern, sequences_by_event_[event],
                event_support_[event], event_first_sum_[event]);
        }
        auto dfs_end = std::chrono::steady_clock::now();
        if (debug_timing) {
            std::fprintf(stderr,
                         "[seqclosed] all_frequent=%zu dfs_ms=%.3f\n",
                         all_patterns_.size(),
                         std::chrono::duration<double, std::milli>(
                             dfs_end - phase_start).count());
            std::fprintf(stderr,
                         "[seqclosed] expand_calls=%llu scanned_positions=%llu "
                         "observations=%llu\n",
                         static_cast<unsigned long long>(expand_call_count_),
                         static_cast<unsigned long long>(scanned_position_count_),
                         static_cast<unsigned long long>(
                             extension_observation_count_));
            for (size_t depth = 1; depth < nodes_by_depth_.size(); ++depth) {
                std::fprintf(stderr, " depth %zu nodes %llu\n", depth,
                             static_cast<unsigned long long>(
                                 nodes_by_depth_[depth]));
                std::fprintf(stderr, " depth %zu scanned %llu\n", depth,
                             static_cast<unsigned long long>(
                                 scanned_by_depth_[depth]));
            }
        }

        std::vector<size_t> closed_indices;
        closed_indices.reserve(all_patterns_.size());
        for (size_t i = 0; i < all_patterns_.size(); ++i) {
            const PatternRecord& candidate = all_patterns_[i];
            bool closed = true;
            for (size_t j = 0; j < all_patterns_.size(); ++j) {
                if (i == j) {
                    continue;
                }
                const PatternRecord& super = all_patterns_[j];
                if (super.support != candidate.support ||
                    super.pattern.size() <= candidate.pattern.size()) {
                    continue;
                }
                if (is_subsequence(candidate.pattern, super.pattern)) {
                    closed = false;
                    break;
                }
            }
            if (closed) {
                closed_indices.push_back(i);
            }
        }
        auto closure_end = std::chrono::steady_clock::now();
        if (debug_timing) {
            std::fprintf(stderr,
                         "[seqclosed] closed=%zu closure_ms=%.3f\n",
                         closed_indices.size(),
                         std::chrono::duration<double, std::milli>(
                             closure_end - dfs_end).count());
        }

        std::sort(closed_indices.begin(), closed_indices.end(),
                  [&](size_t left, size_t right) {
                      const PatternRecord& a = all_patterns_[left];
                      const PatternRecord& b = all_patterns_[right];
                      if (a.support != b.support) {
                          return a.support > b.support;
                      }
                      return std::lexicographical_compare(
                          a.pattern.begin(), a.pattern.end(),
                          b.pattern.begin(), b.pattern.end());
                  });
        auto sort_end = std::chrono::steady_clock::now();
        if (debug_timing) {
            std::fprintf(stderr,
                         "[seqclosed] sort_output_ms=%.3f total_core_ms=%.3f\n",
                         std::chrono::duration<double, std::milli>(
                             sort_end - closure_end).count(),
                         std::chrono::duration<double, std::milli>(
                             sort_end - phase_start).count());
        }

        output.count = static_cast<uint64_t>(closed_indices.size());
        if (output.count != 0) {
            output.patterns =
                new OutputPattern[static_cast<size_t>(output.count)];
            for (size_t i = 0; i < closed_indices.size(); ++i) {
                const PatternRecord& record =
                    all_patterns_[closed_indices[i]];
                OutputPattern& destination = output.patterns[i];
                destination.pattern_length = record.pattern.size();
                uint32_t* copied = new uint32_t[record.pattern.size()];
                std::copy(record.pattern.begin(), record.pattern.end(), copied);
                destination.pattern = copied;
                destination.support = record.support;
                destination.first_position_sum =
                    record.first_position_sum;
                destination.first_position_mean =
                    static_cast<double>(record.first_position_sum) /
                    static_cast<double>(record.support);
            }
        }
        return 0;
    }

private:
    void build_unique_sequences() {
        representatives_.clear();
        duplicate_weights_.clear();
        representatives_.reserve(
            static_cast<size_t>(request_.sequence_count));
        duplicate_weights_.reserve(
            static_cast<size_t>(request_.sequence_count));

        std::unordered_map<uint64_t, std::vector<uint32_t>> buckets;
        buckets.reserve(static_cast<size_t>(
            std::min<uint64_t>(request_.sequence_count, 1'000'000)));

        for (uint32_t original = 0;
             original < request_.sequence_count; ++original) {
            const uint64_t begin = request_.offsets[original];
            const uint64_t end = request_.offsets[original + 1];
            const uint64_t length = end - begin;
            const uint64_t hash =
                length == 0
                    ? 0x9e3779b97f4a7c15ULL
                    : sequence_content_hash(request_.events + begin, length);

            std::vector<uint32_t>& bucket = buckets[hash];
            uint32_t matched_unique = std::numeric_limits<uint32_t>::max();
            for (uint32_t unique_id : bucket) {
                const uint32_t representative = representatives_[unique_id];
                const uint64_t other_begin =
                    request_.offsets[representative];
                const uint64_t other_end =
                    request_.offsets[representative + 1];
                if (other_end - other_begin != length) continue;
                if (std::equal(
                        request_.events + begin,
                        request_.events + end,
                        request_.events + other_begin)) {
                    matched_unique = unique_id;
                    break;
                }
            }

            if (matched_unique != std::numeric_limits<uint32_t>::max()) {
                ++duplicate_weights_[matched_unique];
            } else {
                const uint32_t unique_id =
                    static_cast<uint32_t>(representatives_.size());
                representatives_.push_back(original);
                duplicate_weights_.push_back(1);
                bucket.push_back(unique_id);
            }
        }
        unique_count_ = static_cast<uint64_t>(representatives_.size());

        if (std::getenv("SEQ_CLOSED_DEBUG") != nullptr) {
            std::fprintf(stderr,
                          "[seqclosed] original_sequences=%llu unique_sequences=%llu\n",
                          static_cast<unsigned long long>(
                              request_.sequence_count),
                          static_cast<unsigned long long>(unique_count_));
        }
    }

    static uint64_t unlimited_lookback() {
        return std::numeric_limits<uint64_t>::max();
    }

    bool length_allowed_for_child(size_t child_length) const {
        return request_.max_length < 0 ||
               child_length <= static_cast<uint64_t>(request_.max_length);
    }

    std::vector<Child> expand(const std::vector<uint32_t>& pattern,
                             const std::vector<uint32_t>& supporting_sequences) {
        ++expand_call_count_;
        if (nodes_by_depth_.size() <= pattern.size()) {
            nodes_by_depth_.resize(pattern.size() + 1, 0);
            scanned_by_depth_.resize(pattern.size() + 1, 0);
        }
        ++nodes_by_depth_[pattern.size()];
        const size_t depth_count = pattern.size();
        queues_.resize(depth_count);
        for (MinQueue& queue : queues_) {
            queue.clear();
        }

        std::unordered_map<uint32_t, ChildAccumulator> accumulators;
        accumulators.reserve(256);
        std::vector<uint32_t> touched;
        touched.reserve(64);

        for (uint32_t sequence_id : supporting_sequences) {
            const uint32_t original_sequence = representatives_[sequence_id];
            const uint64_t begin = request_.offsets[original_sequence];
            const uint64_t end = request_.offsets[original_sequence + 1];
            const uint32_t* sequence = request_.events + begin;
            const size_t length = static_cast<size_t>(end - begin);
            scanned_position_count_ += length;
            scanned_by_depth_[pattern.size()] += length;

            for (MinQueue& queue : queues_) {
                queue.clear();
            }
            touched.clear();
            const uint64_t token = ++scan_token_;

            for (size_t i = 0; i < length; ++i) {
                const uint32_t event = sequence[i];
                const uint64_t lower_bound =
                    static_cast<uint64_t>(i) >= lookback_
                        ? static_cast<uint64_t>(i) - lookback_
                        : 0;

                MinQueue& final_queue = queues_[depth_count - 1];
                final_queue.expire(lower_bound);
                if (!final_queue.empty()) {
                    ++extension_observation_count_;
                    const uint32_t child_first_start =
                        final_queue.front().first_start;
                    if (local_mark_[event] != token) {
                        local_mark_[event] = token;
                        local_best_[event] =
                            std::numeric_limits<uint32_t>::max();
                        touched.push_back(event);
                    }
                    local_best_[event] =
                        std::min(local_best_[event], child_first_start);
                }

                for (int depth = static_cast<int>(depth_count) - 1;
                     depth >= 1; --depth) {
                    if (pattern[static_cast<size_t>(depth)] != event) {
                        continue;
                    }
                    MinQueue& previous_queue =
                        queues_[static_cast<size_t>(depth - 1)];
                    previous_queue.expire(lower_bound);
                    if (!previous_queue.empty()) {
                        const uint32_t first_start =
                            previous_queue.front().first_start;
                        queues_[static_cast<size_t>(depth)].push(
                            static_cast<uint32_t>(i), first_start, lookback_);
                    }
                }

                if (pattern[0] == event) {
                    queues_[0].push(static_cast<uint32_t>(i),
                                    static_cast<uint32_t>(i), lookback_);
                }
            }

            for (uint32_t event : touched) {
                ChildAccumulator& accumulator = accumulators[event];
                const uint64_t weight = duplicate_weights_[sequence_id];
                accumulator.support += weight;
                accumulator.first_position_sum +=
                    weight * static_cast<uint64_t>(local_best_[event]);
                accumulator.sequences.push_back(sequence_id);
            }
        }

        std::vector<Child> children;
        children.reserve(accumulators.size());
        for (auto& [event, accumulator] : accumulators) {
            if (accumulator.support >= request_.min_support) {
                Child child;
                child.event = event;
                child.support = accumulator.support;
                child.first_position_sum = accumulator.first_position_sum;
                child.sequences = std::move(accumulator.sequences);
                children.push_back(std::move(child));
            }
        }
        std::sort(children.begin(), children.end(),
                  [](const Child& left, const Child& right) {
                      return left.event < right.event;
                  });
        return children;
    }

    void dfs(const std::vector<uint32_t>& pattern,
             const std::vector<uint32_t>& supporting_sequences,
             uint64_t support, uint64_t first_sum) {
        all_patterns_.push_back(PatternRecord{
            pattern, support, first_sum});

        if (!length_allowed_for_child(pattern.size() + 1)) {
            return;
        }

        std::vector<Child> children = expand(pattern, supporting_sequences);
        for (const Child& child : children) {
            std::vector<uint32_t> child_pattern = pattern;
            child_pattern.push_back(child.event);
            dfs(child_pattern, child.sequences,
                child.support, child.first_position_sum);
        }
    }

    const Request& request_;
    uint64_t unique_count_ = 0;
    std::vector<uint32_t> representatives_;
    std::vector<uint64_t> duplicate_weights_;
    uint64_t lookback_ = unlimited_lookback();
    uint64_t scan_token_ = 0;
    std::vector<uint32_t> frequent_events_;
    std::vector<uint64_t> seen_token_;
    std::vector<uint64_t> event_support_;
    std::vector<uint64_t> event_first_sum_;
    std::vector<std::vector<uint32_t>> sequences_by_event_;
    std::vector<uint32_t> local_best_;
    std::vector<uint64_t> local_mark_;
    std::vector<MinQueue> queues_;
    std::vector<PatternRecord> all_patterns_;
    uint64_t expand_call_count_ = 0;
    uint64_t scanned_position_count_ = 0;
    uint64_t extension_observation_count_ = 0;
    std::vector<uint64_t> nodes_by_depth_;
    std::vector<uint64_t> scanned_by_depth_;

    struct ChildAccumulator {
        uint64_t support = 0;
        uint64_t first_position_sum = 0;
        std::vector<uint32_t> sequences;
    };
};

static int validate_request(const Request& request) {
    if (request.offsets == nullptr) {
        set_error("offset buffer must not be null");
        return -1;
    }
    if (request.sequence_count == 0) {
        set_error("sequence set must not be empty");
        return -1;
    }
    if (request.events == nullptr &&
        request.offsets[request.sequence_count] != 0) {
        set_error("event buffer must not be null for non-empty event data");
        return -1;
    }
    if (request.min_support == 0) {
        set_error("min_support must be a positive integer");
        return -1;
    }
    if (request.offsets[0] != 0) {
        set_error("offset array must start at zero");
        return -1;
    }
    for (uint64_t i = 0; i < request.sequence_count; ++i) {
        if (request.offsets[i] > request.offsets[i + 1]) {
            set_error("offset array must be non-decreasing");
            return -1;
        }
    }
    return 0;
}

}  // namespace seqclosed

extern "C" SEQ_CLOSED_EXPORT int seqclosed_mine_u32(
                                 const seqclosed::Request* request,
                                 seqclosed::OutputResult* output) {
    if (request == nullptr || output == nullptr) {
        seqclosed::set_error("request and output must not be null");
        return -1;
    }
    output->patterns = nullptr;
    output->count = 0;

    try {
        if (seqclosed::validate_request(*request) != 0) {
            return -1;
        }
        seqclosed::Miner miner(*request);
        return miner.run(*output);
    } catch (const std::exception& error) {
        seqclosed::set_error(std::string("native mining failed: ") + error.what());
        return -1;
    } catch (...) {
        seqclosed::set_error("native mining failed with an unknown exception");
        return -1;
    }
}

extern "C" SEQ_CLOSED_EXPORT void seqclosed_free_result(
    seqclosed::OutputResult* output) {
    if (output == nullptr) {
        return;
    }
    if (output->patterns != nullptr) {
        for (uint64_t i = 0; i < output->count; ++i) {
            delete[] output->patterns[i].pattern;
        }
        delete[] output->patterns;
    }
    output->patterns = nullptr;
    output->count = 0;
}

extern "C" SEQ_CLOSED_EXPORT const char* seqclosed_last_error(void) {
    return seqclosed::last_error();
}
