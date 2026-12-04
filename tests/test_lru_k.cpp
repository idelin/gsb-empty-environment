// LRU-K engine test suite.
//
// It contains:
//   * a tiny dependency-free check runner;
//   * SpecReference : a brute-force, line-by-line reference model of the
//     semantics specified in the task (same CRP ring update, same victim
//     comparator, same RIP/cap lifecycle);
//   * NaiveLRUK    : a classic every-access LRU-2 model without CRP, used as
//     the pollution contrast;
//   * deterministic scenario tests for the four required properties;
//   * a seeded randomized differential fuzzer driving the library and the
//     reference model through identical operation streams.

#include "lru_k/lru_k.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using u64 = std::uint64_t;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            ++g_failures;                                                                \
            std::printf("  [CHECK FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                                \
    } while (0)

#define CHECK_EQ(a, b)                                                                   \
    do {                                                                                 \
        ++g_checks;                                                                      \
        const auto check_va = (a);                                                       \
        const auto check_vb = (b);                                                       \
        if (!(check_va == check_vb)) {                                                   \
            ++g_failures;                                                                \
            std::printf("  [CHECK_EQ FAIL] %s:%d: %s != %s\n", __FILE__, __LINE__, #a,   \
                        #b);                                                             \
        }                                                                                \
    } while (0)

std::vector<int> event_keys(const std::vector<struct Event>& events);

struct Event {
    int key;
    u64 now;
    u64 weight;
    int value;
};

std::vector<int> event_keys(const std::vector<Event>& events) {
    std::vector<int> keys;
    keys.reserve(events.size());
    for (const Event& event : events) {
        keys.push_back(event.key);
    }
    return keys;
}

void print_u64_vector(const std::vector<u64>& values) {
    std::printf("[");
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0U) {
            std::printf(", ");
        }
        std::printf("%llu", static_cast<unsigned long long>(values[i]));
    }
    std::printf("]");
}

// ---------------------------------------------------------------------------
// Brute-force reference model implementing the task specification literally.
// ---------------------------------------------------------------------------

struct RefConfig {
    std::size_t k = 2;
    u64 crp = 0;
    u64 rip = 0;
    u64 capacity = 0;
    std::size_t max_retained = 4096;
};

struct RefRecord {
    std::vector<u64> hist;
    u64 last = 0;
    u64 evicted_at = 0;
    u64 retain_until = 0;
    u64 id = 0;
    u64 weight = 0;
    std::size_t independent = 0;
    std::size_t pin_count = 0;
    bool resident = false;
    int value = 0;

    explicit RefRecord(std::size_t k) : hist(k, 0) {}
};

class SpecReference {
public:
    explicit SpecReference(RefConfig config) : config_(config) {}

    bool put(int key, int value, u64 weight, u64 now) {
        if (config_.capacity != 0 && weight > config_.capacity) {
            ++rejected_;
            return false;
        }
        auto it = records_.find(key);
        if (it == records_.end()) {
            RefRecord record(config_.k);
            record.id = next_id_++;
            record.weight = weight;
            record.resident = true;
            record.value = value;
            init_reference(record, now);
            records_.emplace(key, std::move(record));
            used_bytes_ += weight;
            enforce_capacity(now);
            return true;
        }

        RefRecord& record = it->second;
        if (record.resident) {
            used_bytes_ = used_bytes_ - record.weight + weight;
            record.weight = weight;
            record.value = value;
            note_reference(record, now);
            enforce_capacity(now);
            return true;
        }

        const bool expired = record.retain_until != 0 && now > record.retain_until;
        record.resident = true;
        record.weight = weight;
        record.evicted_at = 0;
        record.retain_until = 0;
        record.pin_count = 0;
        record.value = value;
        used_bytes_ += weight;
        if (expired) {
            init_reference(record, now);
        } else {
            note_reference(record, now);
            ++promotions_;
        }
        enforce_capacity(now);
        return true;
    }

    int* touch(int key, u64 now) {
        auto it = records_.find(key);
        if (it == records_.end() || !it->second.resident) {
            return nullptr;
        }
        note_reference(it->second, now);
        return &it->second.value;
    }

    bool pin(int key) {
        auto it = records_.find(key);
        if (it == records_.end() || !it->second.resident) {
            return false;
        }
        ++it->second.pin_count;
        return true;
    }

    bool unpin(int key) {
        auto it = records_.find(key);
        if (it == records_.end() || !it->second.resident) {
            return false;
        }
        if (it->second.pin_count > 0) {
            --it->second.pin_count;
        }
        return true;
    }

    std::optional<int> evict_one(u64 now) {
        auto it = select_victim(now);
        if (it == records_.end()) {
            return std::nullopt;
        }
        int key = it->first;
        evict_record(it, now);
        return key;
    }

    u64 purge_expired(u64 now) {
        u64 removed = 0;
        for (auto it = records_.begin(); it != records_.end();) {
            const RefRecord& record = it->second;
            if (!record.resident && record.retain_until != 0 &&
                now > record.retain_until) {
                it = records_.erase(it);
                ++removed;
                ++purged_;
            } else {
                ++it;
            }
        }
        enforce_retained_cap();
        return removed;
    }

    std::size_t resident_count() const {
        std::size_t count = 0;
        for (const auto& entry : records_) {
            if (entry.second.resident) {
                ++count;
            }
        }
        return count;
    }

    std::size_t retained_count() const {
        std::size_t count = 0;
        for (const auto& entry : records_) {
            if (!entry.second.resident) {
                ++count;
            }
        }
        return count;
    }

    const std::unordered_map<int, RefRecord>& records() const { return records_; }
    u64 used_bytes() const { return used_bytes_; }
    const std::vector<std::pair<int, u64>>& eviction_log() const { return eviction_log_; }
    u64 promotions() const { return promotions_; }

private:
    using Map = std::unordered_map<int, RefRecord>;

    static u64 elapsed(u64 now, u64 past) {
        return now >= past ? now - past : 0;
    }

    static u64 saturated_add(u64 a, u64 b) {
        if (a > std::numeric_limits<u64>::max() - b) {
            return std::numeric_limits<u64>::max();
        }
        return a + b;
    }

    void init_reference(RefRecord& record, u64 now) {
        std::fill(record.hist.begin(), record.hist.end(), u64{0});
        record.hist[0] = now;
        record.last = now;
        record.independent = 1;
    }

    void advance_independent(RefRecord& record, u64 now) {
        const u64 correl_period =
            record.last >= record.hist[0] ? record.last - record.hist[0] : 0;
        const std::size_t shift =
            record.independent < config_.k ? record.independent : config_.k - 1;
        for (std::size_t i = shift; i >= 1; --i) {
            record.hist[i] = saturated_add(record.hist[i - 1], correl_period);
        }
        record.hist[0] = now;
        if (record.independent < config_.k) {
            ++record.independent;
        }
    }

    void note_reference(RefRecord& record, u64 now) {
        if (record.last != 0 && elapsed(now, record.last) <= config_.crp) {
            record.last = now;
            return;
        }
        advance_independent(record, now);
        record.last = now;
    }

    bool crp_protected(const RefRecord& record, u64 now) const {
        return record.last != 0 && elapsed(now, record.last) <= config_.crp;
    }

    static bool victim_before(const RefRecord& candidate, const RefRecord& current) {
        if (candidate.hist.back() != current.hist.back()) {
            return candidate.hist.back() < current.hist.back();
        }
        if (candidate.hist.front() != current.hist.front()) {
            return candidate.hist.front() < current.hist.front();
        }
        return candidate.id < current.id;
    }

    Map::iterator select_victim(u64 now) {
        Map::iterator best = records_.end();
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            const RefRecord& record = it->second;
            if (!record.resident || record.pin_count != 0 || crp_protected(record, now)) {
                continue;
            }
            if (best == records_.end() || victim_before(record, best->second)) {
                best = it;
            }
        }
        return best;
    }

    static bool retained_older(const RefRecord& a, const RefRecord& b) {
        if (a.evicted_at != b.evicted_at) {
            return a.evicted_at < b.evicted_at;
        }
        return a.id < b.id;
    }

    void enforce_retained_cap() {
        if (config_.max_retained == 0) {
            return;
        }
        while (retained_count() > config_.max_retained) {
            Map::iterator oldest = records_.end();
            for (auto it = records_.begin(); it != records_.end(); ++it) {
                const RefRecord& record = it->second;
                if (!record.resident &&
                    (oldest == records_.end() ||
                     retained_older(record, oldest->second))) {
                    oldest = it;
                }
            }
            if (oldest == records_.end()) {
                break;
            }
            records_.erase(oldest);
            ++cap_dropped_;
        }
    }

    void evict_record(Map::iterator it, u64 now) {
        const int key = it->first;
        RefRecord& record = it->second;
        used_bytes_ = used_bytes_ >= record.weight ? used_bytes_ - record.weight : 0;
        eviction_log_.emplace_back(key, now);
        record.value = 0;
        if (config_.rip == 0) {
            records_.erase(it);
            return;
        }
        record.resident = false;
        record.pin_count = 0;
        record.evicted_at = now;
        record.retain_until = saturated_add(now, config_.rip);
        enforce_retained_cap();
    }

    void enforce_capacity(u64 now) {
        if (config_.capacity == 0) {
            return;
        }
        while (used_bytes_ > config_.capacity) {
            Map::iterator victim = select_victim(now);
            if (victim == records_.end()) {
                break;
            }
            evict_record(victim, now);
        }
    }

    RefConfig config_;
    Map records_;
    std::vector<std::pair<int, u64>> eviction_log_;
    u64 used_bytes_ = 0;
    u64 next_id_ = 1;
    u64 promotions_ = 0;
    u64 purged_ = 0;
    u64 cap_dropped_ = 0;
    u64 rejected_ = 0;
};

// ---------------------------------------------------------------------------
// Naive every-access LRU-K (no CRP merging / protection), the pollution
// baseline used in the burst contrast.
// ---------------------------------------------------------------------------

class NaiveLruK {
public:
    NaiveLruK(std::size_t k, u64 capacity) : k_(k), capacity_(capacity) {}

    void put(int key, u64 now) {
        auto it = records_.find(key);
        if (it == records_.end()) {
            Record record(k_);
            record.hist[0] = now;
            record.last = now;
            records_.emplace(key, std::move(record));
            ++used_;
        } else {
            reference(it->second, now);
        }
        enforce(now);
    }

    void touch(int key, u64 now) {
        auto it = records_.find(key);
        if (it != records_.end()) {
            reference(it->second, now);
        }
    }

    const std::vector<int>& eviction_log() const { return eviction_log_; }

private:
    struct Record {
        std::vector<u64> hist;
        u64 last = 0;
        explicit Record(std::size_t k) : hist(k, 0) {}
    };

    void reference(Record& record, u64 now) {
        for (std::size_t i = k_ - 1; i >= 1; --i) {
            record.hist[i] = record.hist[i - 1];
        }
        record.hist[0] = now;
        record.last = now;
    }

    void enforce(u64 now) {
        (void)now;
        while (used_ > capacity_) {
            auto best = records_.end();
            for (auto it = records_.begin(); it != records_.end(); ++it) {
                const Record& candidate = it->second;
                if (best == records_.end()) {
                    best = it;
                    continue;
                }
                const Record& current = best->second;
                if (candidate.hist.back() != current.hist.back()) {
                    if (candidate.hist.back() < current.hist.back()) {
                        best = it;
                    }
                } else if (candidate.hist.front() < current.hist.front()) {
                    best = it;
                }
            }
            if (best == records_.end()) {
                break;
            }
            eviction_log_.push_back(best->first);
            records_.erase(best);
            --used_;
        }
    }

    std::size_t k_;
    u64 capacity_;
    std::unordered_map<int, Record> records_;
    std::vector<int> eviction_log_;
    u64 used_ = 0;
};

bool state_matches(const lru_k::LruKCache<int, int>& cache,
                   const SpecReference& reference,
                   const std::vector<std::pair<int, u64>>& library_log,
                   const char* context) {
    bool ok = true;
    auto report = [&](const char* message) {
        std::printf("    STATE MISMATCH at %s: %s\n", context, message);
        ok = false;
    };

    if (cache.size() != reference.resident_count()) {
        report("resident count");
    }
    if (cache.used_bytes() != reference.used_bytes()) {
        report("used bytes");
    }
    if (cache.tracked_count() != reference.records().size()) {
        report("tracked record count");
    }
    if (library_log != reference.eviction_log()) {
        report("eviction log");
    }

    std::vector<int> keys = cache.keys();
    for (const auto& entry : reference.records()) {
        keys.push_back(entry.first);
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

    for (int key : keys) {
        const auto state = cache.lookup(key);
        auto ref_it = reference.records().find(key);
        const bool ref_present = ref_it != reference.records().end();
        const bool lib_resident = state == lru_k::LookupState::Resident;
        const bool ref_resident = ref_present && ref_it->second.resident;
        if (lib_resident != ref_resident) {
            report("resident flag");
            continue;
        }
        const bool lib_retained = state == lru_k::LookupState::Retained;
        const bool ref_retained = ref_present && !ref_it->second.resident;
        if (lib_retained != ref_retained) {
            report("retained flag");
        }

        const std::vector<u64>* lib_hist = cache.history(key);
        if (!ref_present) {
            if (lib_hist != nullptr) {
                report("library has history for a reference-absent key");
            }
            continue;
        }
        const RefRecord& ref_record = ref_it->second;
        if (lib_hist == nullptr) {
            report("missing library HIST");
        } else if (*lib_hist != ref_record.hist) {
            std::printf("    HIST mismatch key=%d lib=", key);
            print_u64_vector(*lib_hist);
            std::printf(" ref=");
            print_u64_vector(ref_record.hist);
            std::printf("\n");
            report("HIST ring");
        }
        if (cache.last_access(key) != ref_record.last) {
            report("LAST timestamp");
        }
        if (cache.pin_count(key) != ref_record.pin_count) {
            report("pin count");
        }
        if (cache.retain_deadline(key) != ref_record.retain_until) {
            report("RIP deadline");
        }
        if (ref_resident) {
            const int* lib_value = cache.find_value(key);
            if (lib_value == nullptr || *lib_value != ref_record.value) {
                report("payload value");
            }
        }
    }
    return ok;
}

// ---------------------------------------------------------------------------
// Scenario 1: CRP burst merging freezes HIST; boundary is inclusive.
// ---------------------------------------------------------------------------

void test_crp_burst_merge() {
    std::printf("[ RUN  ] test_crp_burst_merge\n");
    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 10;
    config.capacity_bytes = 0;
    lru_k::LruKCache<int, int> cache(config);

    CHECK(cache.put(7, 700, 1, 100));  // first of the five reads in this ms
    for (int i = 0; i < 4; ++i) {
        CHECK(cache.touch(7, 100) != nullptr);  // four more same-ms reads
    }
    const std::vector<u64> expected_burst = {100, 0};
    CHECK(*cache.history(7) == expected_burst);
    CHECK_EQ(cache.last_access(7), u64{100});
    CHECK_EQ(cache.stats().correlated_merges, u64{4});
    CHECK_EQ(cache.stats().independent_advances, u64{1});

    CHECK(cache.touch(7, 105) != nullptr);  // inside CRP, chained
    CHECK(cache.touch(7, 115) != nullptr);  // exactly CRP boundary: merged
    CHECK(*cache.history(7) == expected_burst);
    CHECK_EQ(cache.last_access(7), u64{115});
    CHECK_EQ(cache.stats().correlated_merges, u64{6});

    CHECK(cache.touch(7, 126) != nullptr);  // gap 11 > CRP: new independent ref
    // correl_period = LAST(115) - HIST[0](100) = 15; shifted slot becomes 115.
    const std::vector<u64> expected_advance = {126, 115};
    CHECK(*cache.history(7) == expected_advance);
    CHECK_EQ(cache.last_access(7), u64{126});
    CHECK_EQ(cache.stats().independent_advances, u64{2});
    std::printf("[ DONE ] test_crp_burst_merge\n");
}

// ---------------------------------------------------------------------------
// Scenario 2/3: burst page vs one-reference scan pages, secondary tie-break,
// and the CRP-vs-naive decision contrast on one identical trace.
// ---------------------------------------------------------------------------

void test_crp_decision_contrast() {
    std::printf("[ RUN  ] test_crp_decision_contrast\n");
    constexpr int A = 1;  // genuinely re-accessed page (2 independent refs)
    constexpr int B = 2;  // tight 5-read burst, semantically one access
    constexpr int C = 3;  // sequential scan page, one read
    constexpr int D = 4;  // sequential scan page
    constexpr int E = 5;  // sequential scan page

    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 10;
    config.rip_ms = 500;
    config.capacity_bytes = 3;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<Event> events;
    cache.set_eviction_callback([&events](const int& key, int&& value,
                                          lru_k::Weight weight, lru_k::Time now) {
        events.push_back({key, now, weight, value});
    });

    CHECK(cache.put(A, 10, 1, 1000));
    CHECK(cache.touch(A, 1030) != nullptr);  // gap 30 > CRP: A reaches K=2
    CHECK(cache.put(B, 20, 1, 1100));
    for (int i = 0; i < 4; ++i) {
        CHECK(cache.touch(B, 1100) != nullptr);  // 5 reads within 1 ms
    }
    CHECK(cache.put(C, 30, 1, 1200));
    CHECK(cache.put(D, 40, 1, 1210));  // pressure: B (zero class, oldest H[0])
    CHECK(cache.put(E, 50, 1, 1220));  // pressure: C (zero class, older than D)

    CHECK(event_keys(events) == std::vector<int>({B, C}));
    CHECK_EQ(events[0].now, u64{1210});
    CHECK_EQ(events[1].now, u64{1220});
    std::vector<int> residents = cache.resident_keys();
    std::sort(residents.begin(), residents.end());
    CHECK(residents == std::vector<int>({A, D, E}));
    CHECK(cache.lookup(B) == lru_k::LookupState::Retained);
    const std::vector<u64> expected_b_hist = {1100, 0};
    CHECK(*cache.history(B) == expected_b_hist);

    // Same trace on a naive every-access LRU-2 without CRP: B's five reads
    // fabricate a recent HIST[1], so the first victim is the one-ref scan C.
    NaiveLruK naive(2, 3);
    naive.put(A, 1000);
    naive.touch(A, 1030);
    naive.put(B, 1100);
    for (int i = 0; i < 4; ++i) {
        naive.touch(B, 1100);
    }
    naive.put(C, 1200);
    naive.put(D, 1210);
    CHECK(naive.eviction_log() == std::vector<int>({C}));

    // The CRP engine and the naive policy diverge exactly as the specification
    // intends: correlated burst pollution is suppressed.
    CHECK(event_keys(events)[0] == B);
    CHECK(naive.eviction_log()[0] == C);
    std::printf("[ DONE ] test_crp_decision_contrast\n");
}

// ---------------------------------------------------------------------------
// Scenario: post-eviction revisit inside RIP promotes and reuses HIST.
// ---------------------------------------------------------------------------

void test_rip_revisit_promotion() {
    std::printf("[ RUN  ] test_rip_revisit_promotion\n");
    constexpr int A = 1;
    constexpr int B = 2;
    constexpr int C = 3;
    constexpr int D = 4;
    constexpr int E = 5;

    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 10;
    config.rip_ms = 500;
    config.capacity_bytes = 3;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<Event> events;
    cache.set_eviction_callback([&events](const int& key, int&& value,
                                          lru_k::Weight weight, lru_k::Time now) {
        events.push_back({key, now, weight, value});
    });

    cache.put(A, 10, 1, 1000);
    cache.touch(A, 1030);
    cache.put(B, 20, 1, 1100);
    for (int i = 0; i < 4; ++i) {
        cache.touch(B, 1100);
    }
    cache.put(C, 30, 1, 1200);
    cache.put(D, 40, 1, 1210);  // evicts B into RIP
    cache.put(E, 50, 1, 1220);  // evicts C into RIP
    CHECK(event_keys(events) == std::vector<int>({B, C}));

    // Revisit B at 1300, well inside RIP (deadline 1710): promotion carries
    // HIST=[1100,0] and the revisit is a new independent reference, producing
    // HIST=[1300,1100] -- B is now a genuine K=2 page.
    CHECK(cache.put(B, 200, 1, 1300));
    CHECK(cache.lookup(B) == lru_k::LookupState::Resident);
    const std::vector<u64> expected_b = {1300, 1100};
    CHECK(*cache.history(B) == expected_b);
    CHECK_EQ(cache.last_access(B), u64{1300});
    CHECK_EQ(cache.stats().promotions, u64{1});
    // Promotion adds pressure; the zero-class D (HIST[0]=1210) loses to E
    // (HIST[0]=1220) and is evicted.
    CHECK(event_keys(events) == std::vector<int>({B, C, D}));
    std::vector<int> residents = cache.resident_keys();
    std::sort(residents.begin(), residents.end());
    CHECK(residents == std::vector<int>({A, B, E}));

    // RIP expiry purges the remaining retained blocks; residents are intact.
    CHECK_EQ(cache.purge_expired(2000), std::size_t{2});  // C and D
    CHECK_EQ(cache.retained_count(), std::size_t{0});
    std::vector<int> tracked = cache.keys();
    std::sort(tracked.begin(), tracked.end());
    CHECK(tracked == std::vector<int>({A, B, E}));
    CHECK(*cache.history(B) == expected_b);

    // RIP boundary is inclusive: retained at deadline, removed strictly after.
    lru_k::Config short_rip;
    short_rip.k = 2;
    short_rip.crp_ms = 0;
    short_rip.rip_ms = 50;
    short_rip.capacity_bytes = 1;
    lru_k::LruKCache<int, int> small(short_rip);
    small.put(1, 1, 1, 100);
    small.put(2, 2, 1, 200);  // evicts key 1, deadline 250
    CHECK(small.lookup(1) == lru_k::LookupState::Retained);
    CHECK_EQ(small.purge_expired(249), std::size_t{0});
    CHECK_EQ(small.purge_expired(250), std::size_t{0});
    CHECK(small.lookup(1) == lru_k::LookupState::Retained);
    CHECK_EQ(small.purge_expired(251), std::size_t{1});
    CHECK(small.lookup(1) == lru_k::LookupState::Absent);
    std::printf("[ DONE ] test_rip_revisit_promotion\n");
}

// ---------------------------------------------------------------------------
// Bounded retained-history table + lossless cleanup of resident HIST.
// ---------------------------------------------------------------------------

void test_history_table_bounded_lossless() {
    std::printf("[ RUN  ] test_history_table_bounded_lossless\n");
    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 0;
    config.rip_ms = 100000;
    config.capacity_bytes = 2;
    config.max_retained_history = 3;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<Event> events;
    cache.set_eviction_callback([&events](const int& key, int&& value,
                                          lru_k::Weight weight, lru_k::Time now) {
        events.push_back({key, now, weight, value});
    });

    // Six one-reference scan pages through a 2-frame cache.
    for (int i = 0; i < 6; ++i) {
        CHECK(cache.put(i, i + 100, 1, static_cast<u64>(10 + 10 * i)));
    }
    // Physical evictions are FIFO among the zero-class pages: 0,1,2,3.
    CHECK(event_keys(events) == std::vector<int>({0, 1, 2, 3}));
    std::vector<int> residents = cache.resident_keys();
    std::sort(residents.begin(), residents.end());
    CHECK(residents == std::vector<int>({4, 5}));

    // Retained table capped at 3: oldest retained metadata (key 0) is dropped
    // when key 3 is retained. Keys 1,2,3 survive.
    std::vector<int> retained = cache.keys();
    retained.erase(std::remove_if(retained.begin(), retained.end(),
                                  [&](int key) { return cache.contains(key); }),
                   retained.end());
    std::sort(retained.begin(), retained.end());
    CHECK(retained == std::vector<int>({1, 2, 3}));
    CHECK(!cache.has_history(0));
    CHECK_EQ(cache.stats().cap_dropped, u64{1});
    CHECK_EQ(cache.tracked_count(), std::size_t{5});

    // Give the two residents genuine K=2 histories.
    CHECK(cache.touch(4, 70) != nullptr);
    CHECK(cache.touch(5, 80) != nullptr);
    const std::vector<u64> h4 = {70, 50};
    const std::vector<u64> h5 = {80, 60};
    CHECK(*cache.history(4) == h4);
    CHECK(*cache.history(5) == h5);

    // A purge before RIP expiry removes nothing and preserves resident HIST.
    CHECK_EQ(cache.purge_expired(90), std::size_t{0});
    CHECK(*cache.history(4) == h4);
    CHECK(*cache.history(5) == h5);

    // After RIP, retained blocks are cleaned; resident history is lossless.
    CHECK_EQ(cache.purge_expired(200000), std::size_t{3});
    CHECK_EQ(cache.retained_count(), std::size_t{0});
    CHECK(cache.contains(4) && cache.contains(5));
    CHECK(*cache.history(4) == h4);
    CHECK(*cache.history(5) == h5);
    std::printf("[ DONE ] test_history_table_bounded_lossless\n");
}

// ---------------------------------------------------------------------------
// Secondary tie-break for pages with fewer than K independent references.
// ---------------------------------------------------------------------------

void test_secondary_tiebreak_k3() {
    std::printf("[ RUN  ] test_secondary_tiebreak_k3\n");
    lru_k::Config config;
    config.k = 3;
    config.crp_ms = 0;
    config.rip_ms = 0;
    config.capacity_bytes = 4;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<int> evicted;
    cache.set_eviction_callback(
        [&evicted](const int& key, int&&, lru_k::Weight, lru_k::Time) {
            evicted.push_back(key);
        });

    for (int i = 0; i < 5; ++i) {
        cache.put(i, i, 1, static_cast<u64>(10 + 10 * i));  // keys 0..4
    }
    // All have <3 refs -> HIST[2]==0; tie broken by oldest HIST[0].
    CHECK(evicted == std::vector<int>({0}));
    cache.put(5, 5, 1, 60);
    CHECK(evicted == std::vector<int>({0, 1}));

    // HIST[0] is the newest independent timestamp for a sub-K page.
    lru_k::Config config3;
    config3.k = 3;
    config3.crp_ms = 0;
    config3.rip_ms = 0;
    config3.capacity_bytes = 3;
    lru_k::LruKCache<int, int> cache3(config3);
    std::vector<int> evicted3;
    cache3.set_eviction_callback(
        [&evicted3](const int& key, int&&, lru_k::Weight, lru_k::Time) {
            evicted3.push_back(key);
        });

    cache3.put(1, 1, 1, 10);                 // Q: HIST=[10,0,0]
    CHECK(cache3.touch(1, 100) != nullptr); // Q: HIST=[100,10,0] (<3)
    cache3.put(2, 2, 1, 50);                 // R: HIST=[50,0,0]
    cache3.put(3, 3, 1, 200);               // S: HIST=[200,0,0]
    cache3.put(4, 4, 1, 210);                // T triggers pressure
    // Zero class tie on HIST[0]: R(50) < Q(100) < S(200) -> R evicted.
    CHECK(evicted3 == std::vector<int>({2}));

    // Complete Q to K=3; its positive HIST[2] must not beat zero-class pages.
    CHECK(cache3.touch(1, 300) != nullptr);  // Q: HIST=[300,100,10]
    const std::vector<u64> q_full = {300, 100, 10};
    CHECK(*cache3.history(1) == q_full);
    cache3.put(5, 5, 1, 400);  // U triggers pressure
    // Zero-class S(HIST[0]=200) vs T(210): S goes; full Q is protected by the
    // zero-priority rule even though its K-th stamp is ancient.
    CHECK(evicted3 == std::vector<int>({2, 3}));
    CHECK(cache3.contains(1));
    CHECK(*cache3.history(1) == q_full);
    std::printf("[ DONE ] test_secondary_tiebreak_k3\n");
}

// ---------------------------------------------------------------------------
// Pin protection and CRP protection window in victim selection.
// ---------------------------------------------------------------------------

void test_pin_and_crp_protection() {
    std::printf("[ RUN  ] test_pin_and_crp_protection\n");
    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 10;
    config.rip_ms = 0;
    config.capacity_bytes = 2;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<int> evicted;
    cache.set_eviction_callback(
        [&evicted](const int& key, int&&, lru_k::Weight, lru_k::Time) {
            evicted.push_back(key);
        });

    cache.put(1, 1, 1, 1000);
    cache.put(2, 2, 1, 1010);
    CHECK(cache.pin(1));
    CHECK(cache.is_pinned(1));
    CHECK_EQ(cache.pin_count(1), std::size_t{1});
    CHECK(!cache.pin(999));  // absent key cannot be pinned

    cache.put(3, 3, 1, 1025);  // A pinned; B is past CRP -> B victim
    CHECK(evicted == std::vector<int>({2}));
    CHECK(cache.contains(1) && cache.contains(3));
    CHECK(cache.unpin(1));
    CHECK(!cache.is_pinned(1));

    cache.put(4, 4, 1, 1030);  // A now eligible (oldest zero-class) -> A
    CHECK(evicted == std::vector<int>({2, 1}));

    // A page with the smallest HIST[K-1] is skipped while inside CRP window.
    lru_k::Config crp_config;
    crp_config.k = 2;
    crp_config.crp_ms = 10;
    crp_config.rip_ms = 0;
    crp_config.capacity_bytes = 2;
    lru_k::LruKCache<int, int> crp_cache(crp_config);
    std::vector<int> crp_evicted;
    crp_cache.set_eviction_callback(
        [&crp_evicted](const int& key, int&&, lru_k::Weight, lru_k::Time) {
            crp_evicted.push_back(key);
        });

    crp_cache.put(1, 1, 1, 1000);  // X
    crp_cache.put(2, 2, 1, 1001);  // Y
    crp_cache.touch(1, 1030);      // X reaches K=2: HIST=[1030,1000]
    crp_cache.touch(1, 1031);      // burst tail: LAST=1031, HIST frozen
    crp_cache.put(3, 3, 1, 1032);  // Z pressure at 1032
    // X has the minimum K-stamp but is CRP-protected (1032-1031=1 <= 10);
    // Y is eligible zero-class and is evicted.
    CHECK(crp_evicted == std::vector<int>({2}));
    CHECK(crp_cache.contains(1));

    // Direct evict_one respects the same protections.
    CHECK(!crp_cache.evict_one(1032).has_value());  // X protected, Z fresh
    std::optional<int> victim = crp_cache.evict_one(1042);
    CHECK(victim.has_value() && *victim == 1);  // X now past CRP; Z boundary
    std::printf("[ DONE ] test_pin_and_crp_protection\n");
}

// ---------------------------------------------------------------------------
// Variable byte weights: multi-page eviction and oversize rejection.
// ---------------------------------------------------------------------------

void test_variable_weights() {
    std::printf("[ RUN  ] test_variable_weights\n");
    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 0;
    config.rip_ms = 0;
    config.capacity_bytes = 10;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<Event> events;
    cache.set_eviction_callback([&events](const int& key, int&& value,
                                          lru_k::Weight weight, lru_k::Time now) {
        events.push_back({key, now, weight, value});
    });

    CHECK(cache.put(0, 0, 2, 10));
    CHECK(cache.put(1, 1, 2, 20));
    CHECK(cache.put(2, 2, 2, 30));
    CHECK_EQ(cache.used_bytes(), u64{6});
    CHECK(cache.put(3, 3, 8, 40));  // total 14 > 10: evict two weight-2 pages
    CHECK(event_keys(events) == std::vector<int>({0, 1}));
    CHECK_EQ(events[0].weight, u64{2});
    CHECK_EQ(events[1].weight, u64{2});
    CHECK_EQ(cache.used_bytes(), u64{10});
    CHECK(std::vector<int>({2, 3}) == cache.resident_keys() ||
          (cache.contains(2) && cache.contains(3)));

    CHECK(!cache.put(99, 99, 11, 50));  // larger than capacity
    CHECK_EQ(cache.stats().rejected_oversize, u64{1});
    CHECK(!cache.has_history(99));

    lru_k::Config weighted;
    weighted.k = 2;
    weighted.crp_ms = 0;
    weighted.rip_ms = 0;
    weighted.capacity_bytes = 10;
    lru_k::LruKCache<int, int> cache2(weighted);
    std::vector<Event> events2;
    cache2.set_eviction_callback([&events2](const int& key, int&& value,
                                            lru_k::Weight weight, lru_k::Time now) {
        events2.push_back({key, now, weight, value});
    });
    cache2.put(10, 10, 6, 10);  // A heavy
    cache2.put(11, 11, 4, 20);  // B
    cache2.put(12, 12, 5, 30);  // C: 10+5=15; evict A(6) -> 9 fits
    CHECK(event_keys(events2) == std::vector<int>({10}));
    CHECK_EQ(events2[0].weight, u64{6});
    CHECK_EQ(cache2.used_bytes(), u64{9});
    CHECK(cache2.find_value(12) != nullptr && *cache2.find_value(12) == 12);
    std::printf("[ DONE ] test_variable_weights\n");
}

// ---------------------------------------------------------------------------
// K=1 degenerates to CRP-aware LRU on independent-reference time.
// ---------------------------------------------------------------------------

void test_k1_crp_lru() {
    std::printf("[ RUN  ] test_k1_crp_lru\n");
    lru_k::Config config;
    config.k = 1;
    config.crp_ms = 5;
    config.rip_ms = 0;
    config.capacity_bytes = 2;
    lru_k::LruKCache<int, int> cache(config);
    std::vector<int> evicted;
    cache.set_eviction_callback(
        [&evicted](const int& key, int&&, lru_k::Weight, lru_k::Time) {
            evicted.push_back(key);
        });

    cache.put(1, 1, 1, 100);  // A HIST=[100]
    for (int i = 0; i < 3; ++i) {
        cache.touch(1, 100);  // burst: HIST[0] must stay 100
    }
    CHECK(*cache.history(1) == std::vector<u64>({100}));
    CHECK_EQ(cache.stats().correlated_merges, u64{3});
    cache.put(2, 2, 1, 101);  // B HIST=[101]
    cache.put(3, 3, 1, 110);  // pressure; A past CRP and older HIST[0] -> A
    CHECK(evicted == std::vector<int>({1}));
    CHECK(cache.contains(2) && cache.contains(3));
    std::printf("[ DONE ] test_k1_crp_lru\n");
}

// ---------------------------------------------------------------------------
// Sequential scan resistance: each scan page counts once and churns FIFO;
// scan history never accumulates frequency pollution.
// ---------------------------------------------------------------------------

void test_scan_churn_resistance() {
    std::printf("[ RUN  ] test_scan_churn_resistance\n");
    constexpr int kFrames = 4;
    constexpr int kScanPages = 20;
    lru_k::Config config;
    config.k = 2;
    config.crp_ms = 10;
    config.rip_ms = 0;
    config.capacity_bytes = static_cast<lru_k::Weight>(kFrames);
    lru_k::LruKCache<int, int> cache(config);
    std::vector<int> evicted;
    cache.set_eviction_callback(
        [&evicted](const int& key, int&&, lru_k::Weight, lru_k::Time) {
            evicted.push_back(key);
        });

    std::vector<int> expected_evicted;
    for (int i = 0; i < kScanPages; ++i) {
        const int key = 100 + i;
        const u64 now = static_cast<u64>(1000 + 100 * i);
        cache.put(key, i, 1, now);
        if (i < kScanPages - kFrames) {
            expected_evicted.push_back(key);
        }
    }
    CHECK(evicted == expected_evicted);
    CHECK_EQ(evicted.size(), static_cast<std::size_t>(kScanPages - kFrames));

    std::vector<int> residents = cache.resident_keys();
    std::sort(residents.begin(), residents.end());
    std::vector<int> expected_residents;
    for (int i = kScanPages - kFrames; i < kScanPages; ++i) {
        expected_residents.push_back(100 + i);
    }
    CHECK(residents == expected_residents);

    // Every surviving scan page has exactly one independent reference.
    for (int i = kScanPages - kFrames; i < kScanPages; ++i) {
        const int key = 100 + i;
        const u64 now = static_cast<u64>(1000 + 100 * i);
        const std::vector<u64> expected_hist = {now, 0};
        CHECK(*cache.history(key) == expected_hist);
        CHECK_EQ(cache.last_access(key), now);
    }
    std::printf("[ DONE ] test_scan_churn_resistance\n");
}

void test_basic_lifecycle() {
    std::printf("[ RUN  ] test_basic_lifecycle\n");
    lru_k::Config config;
    config.capacity_bytes = 8;
    lru_k::LruKCache<int, std::string> cache(config);
    CHECK(cache.lookup(1) == lru_k::LookupState::Absent);
    CHECK(cache.put(1, std::string("page-one"), 4, 0));
    CHECK(cache.contains(1));
    std::string* value = cache.touch(1, 1);
    CHECK(value != nullptr && *value == "page-one");
    CHECK(cache.find_value(1) != nullptr && *cache.find_value(1) == "page-one");
    CHECK_EQ(cache.size(), std::size_t{1});
    cache.clear();
    CHECK_EQ(cache.size(), std::size_t{0});
    CHECK(cache.lookup(1) == lru_k::LookupState::Absent);

    bool threw = false;
    lru_k::Config bad;
    bad.k = 0;
    try {
        lru_k::LruKCache<int, int> invalid(bad);
        (void)invalid;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    std::printf("[ DONE ] test_basic_lifecycle\n");
}

// ---------------------------------------------------------------------------
// Seeded differential fuzz: library vs brute-force reference model.
// ---------------------------------------------------------------------------

bool run_fuzz_seed(u64 seed, int step_count) {
    std::mt19937_64 rng(seed);
    auto random_mod = [&](u64 modulus) -> u64 { return rng() % modulus; };

    lru_k::Config library_config;
    library_config.k = 1 + static_cast<std::size_t>(random_mod(4));
    static const u64 crp_choices[] = {0, 1, 2, 5, 10};
    static const u64 rip_choices[] = {0, 2, 5, 20, 1000};
    static const u64 capacity_choices[] = {0, 4, 8, 16};
    static const std::size_t retained_choices[] = {0, 2, 5, 100};
    static const u64 delta_choices[] = {0, 0, 1, 3, 8, 15, 40};
    library_config.crp_ms = crp_choices[random_mod(5)];
    library_config.rip_ms = rip_choices[random_mod(4)];
    library_config.capacity_bytes = capacity_choices[random_mod(4)];
    library_config.max_retained_history = retained_choices[random_mod(4)];

    RefConfig reference_config;
    reference_config.k = library_config.k;
    reference_config.crp = library_config.crp_ms;
    reference_config.rip = library_config.rip_ms;
    reference_config.capacity = library_config.capacity_bytes;
    reference_config.max_retained = library_config.max_retained_history;

    lru_k::LruKCache<int, int> cache(library_config);
    SpecReference reference(reference_config);
    std::vector<std::pair<int, u64>> library_log;
    cache.set_eviction_callback(
        [&library_log](const int& key, int&&, lru_k::Weight, lru_k::Time now) {
            library_log.emplace_back(key, now);
        });

    constexpr int kKeyUniverse = 6;
    u64 now = 1000;
    for (int step = 0; step < step_count; ++step) {
        now += delta_choices[random_mod(7)];
        const int operation = static_cast<int>(random_mod(10));
        const int key = static_cast<int>(random_mod(static_cast<u64>(kKeyUniverse)));
        char context[160];
        std::snprintf(context, sizeof(context), "seed=%llu step=%d op=%d now=%llu",
                     static_cast<unsigned long long>(seed), step, operation,
                     static_cast<unsigned long long>(now));

        switch (operation) {
            case 0:
            case 1:
            case 2:
            case 3:
            case 4: {
                const u64 weight = 1 + random_mod(3);
                const int value = static_cast<int>(random_mod(1000000));
                const bool library_ok = cache.put(key, value, weight, now);
                const bool reference_ok = reference.put(key, value, weight, now);
                if (library_ok != reference_ok) {
                    std::printf("put return mismatch %s\n", context);
                    return false;
                }
                break;
            }
            case 5: {
                int* library_value = cache.touch(key, now);
                int* reference_value = reference.touch(key, now);
                if ((library_value == nullptr) != (reference_value == nullptr)) {
                    std::printf("touch nullness mismatch %s key=%d\n", context, key);
                    return false;
                }
                if (library_value != nullptr && *library_value != *reference_value) {
                    std::printf("touch value mismatch %s key=%d\n", context, key);
                    return false;
                }
                break;
            }
            case 6: {
                if (cache.pin(key) != reference.pin(key)) {
                    std::printf("pin return mismatch %s key=%d\n", context, key);
                    return false;
                }
                break;
            }
            case 7: {
                if (cache.unpin(key) != reference.unpin(key)) {
                    std::printf("unpin return mismatch %s key=%d\n", context, key);
                    return false;
                }
                break;
            }
            case 8: {
                const std::size_t library_removed = cache.purge_expired(now);
                const u64 reference_removed = reference.purge_expired(now);
                if (library_removed != static_cast<std::size_t>(reference_removed)) {
                    std::printf("purge count mismatch %s\n", context);
                    return false;
                }
                break;
            }
            default: {
                std::optional<int> library_victim = cache.evict_one(now);
                std::optional<int> reference_victim = reference.evict_one(now);
                if (library_victim.has_value() != reference_victim.has_value() ||
                    (library_victim.has_value() &&
                     *library_victim != *reference_victim)) {
                    std::printf("evict_one mismatch %s\n", context);
                    return false;
                }
                break;
            }
        }

        if (!state_matches(cache, reference, library_log, context)) {
            std::printf("config: k=%zu crp=%llu rip=%llu cap=%llu max_ret=%zu\n",
                        library_config.k,
                        static_cast<unsigned long long>(library_config.crp_ms),
                        static_cast<unsigned long long>(library_config.rip_ms),
                        static_cast<unsigned long long>(library_config.capacity_bytes),
                        library_config.max_retained_history);
            return false;
        }
    }
    return true;
}

void test_differential_fuzz() {
    std::printf("[ RUN  ] test_differential_fuzz\n");
    u64 seed_count = 120;
    int steps_per_seed = 250;
    if (const char* env_seeds = std::getenv("LRUK_FUZZ_SEEDS")) {
        seed_count = static_cast<u64>(std::strtoull(env_seeds, nullptr, 10));
    }
    if (const char* env_steps = std::getenv("LRUK_FUZZ_STEPS")) {
        steps_per_seed = std::atoi(env_steps);
    }
    for (u64 seed = 1; seed <= seed_count; ++seed) {
        if (!run_fuzz_seed(seed, steps_per_seed)) {
            ++g_failures;
            ++g_checks;
            std::printf("  [CHECK FAIL] differential fuzz seed %llu\n",
                        static_cast<unsigned long long>(seed));
            return;
        }
        ++g_checks;
    }
    std::printf("[ DONE ] test_differential_fuzz (%llu seeds x %d ops)\n",
                static_cast<unsigned long long>(seed_count), steps_per_seed);
}

}  // namespace

int main() {
    test_basic_lifecycle();
    test_crp_burst_merge();
    test_crp_decision_contrast();
    test_secondary_tiebreak_k3();
    test_rip_revisit_promotion();
    test_history_table_bounded_lossless();
    test_pin_and_crp_protection();
    test_variable_weights();
    test_k1_crp_lru();
    test_scan_churn_resistance();
    test_differential_fuzz();

    std::printf("\n==== %d checks, %d failures ====\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
