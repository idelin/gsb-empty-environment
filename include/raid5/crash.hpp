#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace raid5 {

enum class CrashPoint : uint32_t {
    None = 0,
    BeforeJournalAppend,
    JournalAppendPartial,
    JournalAppendCommitted,
    BeforeMemberWrite,
    MemberBlockPartial,
    MemberBlockWritten,
    AfterMemberWrite,
    AllMembersWritten,
    BeforeCheckpoint,
    CheckpointPartial,
    CheckpointCommitted
};

struct CrashEvent {
    CrashPoint point = CrashPoint::None;
    uint64_t detail = 0;
    std::size_t prefix = 0;
    std::size_t total = 0;
};

struct CrashPlan {
    CrashPoint point = CrashPoint::None;
    uint64_t detail = std::numeric_limits<uint64_t>::max();
    std::size_t byte_offset = 0;
    bool random_byte = false;
    uint64_t occurrence = 1;
    uint64_t seed = 0x5EED1234ULL;
    bool once = true;
};

class PowerLoss : public std::runtime_error {
public:
    CrashPoint point;
    uint64_t detail;
    std::size_t prefix;
    std::size_t total;

    PowerLoss(CrashPoint point_, uint64_t detail_, std::size_t prefix_ = 0,
              std::size_t total_ = 0)
        : std::runtime_error("simulated power loss at raid5 crash point"),
          point(point_),
          detail(detail_),
          prefix(prefix_),
          total(total_) {}
};

class CrashInjector {
public:
    using Observer = std::function<void(const CrashEvent&)>;

    explicit CrashInjector(uint64_t random_seed = 0x5EED12345678ULL)
        : random_seed_(random_seed), rng_(random_seed) {}

    void arm(CrashPlan plan) {
        std::lock_guard<std::mutex> lock(mutex_);
        plan_ = std::move(plan);
        armed_ = true;
        hit_counts_.clear();
        partial_counts_.clear();
        rng_.seed(plan_.seed != 0 ? plan_.seed : random_seed_);
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        armed_ = false;
        plan_ = CrashPlan{};
        hit_counts_.clear();
        partial_counts_.clear();
    }

    bool armed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return armed_;
    }

    void set_observer(Observer observer) {
        std::lock_guard<std::mutex> lock(mutex_);
        observer_ = std::move(observer);
    }

    void hit(CrashPoint point, uint64_t detail = 0) {
        CrashPlan matched;
        CrashEvent event{point, detail, 0, 0};
        bool should_crash = false;
        Observer observer;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!armed_) {
                return;
            }
            uint64_t& count = hit_counts_[{point, detail}];
            ++count;
            const bool detail_matches =
                plan_.detail == std::numeric_limits<uint64_t>::max() ||
                plan_.detail == detail;
            if (plan_.point == point && detail_matches &&
                count == plan_.occurrence) {
                should_crash = true;
                matched = plan_;
                if (plan_.once) {
                    armed_ = false;
                }
            }
            observer = observer_;
        }

        if (observer) {
            observer(event);
        }
        if (should_crash) {
            throw PowerLoss(point, detail);
        }
    }

    bool partial_prefix(CrashPoint point, std::size_t total, std::size_t& prefix) {
        CrashPlan plan;
        bool selected = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!armed_ || plan_.point != point) {
                return false;
            }
            uint64_t& count = partial_counts_[static_cast<uint32_t>(point)];
            ++count;
            if (count != plan_.occurrence) {
                return false;
            }
            selected = true;
            plan = plan_;
            if (plan_.once) {
                armed_ = false;
            }
            if (plan.random_byte) {
                prefix = total == 0 ? 0 : rng_() % total;
            } else {
                prefix = plan.byte_offset < total ? plan.byte_offset : total;
            }
        }

        return selected;
    }

    void raise(CrashPoint point, uint64_t detail, std::size_t prefix,
               std::size_t total) {
        Observer observer;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            observer = observer_;
        }
        if (observer) {
            observer(CrashEvent{point, detail, prefix, total});
        }
        throw PowerLoss(point, detail, prefix, total);
    }

    static bool journal_record_is_durable(CrashPoint point) {
        return point == CrashPoint::JournalAppendCommitted ||
               point == CrashPoint::BeforeMemberWrite ||
               point == CrashPoint::MemberBlockPartial ||
               point == CrashPoint::MemberBlockWritten ||
               point == CrashPoint::AfterMemberWrite ||
               point == CrashPoint::AllMembersWritten ||
               point == CrashPoint::BeforeCheckpoint ||
               point == CrashPoint::CheckpointPartial ||
               point == CrashPoint::CheckpointCommitted;
    }

private:
    mutable std::mutex mutex_;
    CrashPlan plan_;
    bool armed_ = false;
    uint64_t random_seed_;
    std::mt19937_64 rng_;
    std::map<std::pair<CrashPoint, uint64_t>, uint64_t> hit_counts_;
    std::unordered_map<uint32_t, uint64_t> partial_counts_;
    Observer observer_;
};

inline const char* crash_point_name(CrashPoint point) {
    switch (point) {
        case CrashPoint::None: return "None";
        case CrashPoint::BeforeJournalAppend: return "BeforeJournalAppend";
        case CrashPoint::JournalAppendPartial: return "JournalAppendPartial";
        case CrashPoint::JournalAppendCommitted: return "JournalAppendCommitted";
        case CrashPoint::BeforeMemberWrite: return "BeforeMemberWrite";
        case CrashPoint::MemberBlockPartial: return "MemberBlockPartial";
        case CrashPoint::MemberBlockWritten: return "MemberBlockWritten";
        case CrashPoint::AfterMemberWrite: return "AfterMemberWrite";
        case CrashPoint::AllMembersWritten: return "AllMembersWritten";
        case CrashPoint::BeforeCheckpoint: return "BeforeCheckpoint";
        case CrashPoint::CheckpointPartial: return "CheckpointPartial";
        case CrashPoint::CheckpointCommitted: return "CheckpointCommitted";
    }
    return "Unknown";
}

}  // namespace raid5
