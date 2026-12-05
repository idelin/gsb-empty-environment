#pragma once

#include "mioty/common.hpp"
#include "mioty/fragment.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace mioty {

struct ReassembledMessage {
    Eui64 eui{};
    std::uint16_t telegramId = 0;
    std::vector<std::uint8_t> data;
    std::uint8_t fragmentCount = 0;
};

enum class ReasmStatus {
    Complete,            // the fragment completed a telegram
    Accepted,            // stored, assembly still pending
    Duplicate,           // identical fragment already present
    DuplicateConflict,   // same index but different payload
    OutOfRange,          // invalid total/index
    ExpiredRestarted,    // previous half-group timed out; new group started
};

struct ReasmResult {
    ReasmStatus status = ReasmStatus::Accepted;
    std::optional<ReassembledMessage> message;
};

// Groups fragments by (EUI-64, telegram id), reassembles in index order and
// enforces duplicate / range / timeout rules. All time values are monotonic
// milliseconds supplied by the caller (injectable clock for tests).
class ReassemblyEngine {
public:
    explicit ReassemblyEngine(std::int64_t timeoutMs = 5000);

    void setTimeoutMs(std::int64_t timeoutMs) { timeoutMs_ = timeoutMs; }
    std::int64_t timeoutMs() const { return timeoutMs_; }

    ReasmResult addFragment(const Eui64& eui, const Fragment& fragment,
                           std::int64_t nowMs);

    // Drop groups whose assembly window (or completed retention) elapsed.
    std::size_t purgeExpired(std::int64_t nowMs);

    void clearEui(const Eui64& eui);
    void clear();

    std::size_t groupCount() const;
    std::size_t pendingFragmentCount(const Eui64& eui, std::uint16_t telegramId) const;

private:
    struct GroupKey {
        Eui64 eui{};
        std::uint16_t telegramId = 0;

        bool operator<(const GroupKey& other) const;
    };

    struct Group {
        std::uint16_t telegramId = 0;
        std::uint8_t total = 0;
        std::uint64_t receivedMask = 0;
        std::vector<Bytes> parts;
        std::size_t receivedCount = 0;
        std::int64_t deadlineMs = 0;
        bool completed = false;
    };

    ReasmResult completeGroup(const GroupKey& key, Group& group);

    std::map<GroupKey, Group> groups_;
    std::int64_t timeoutMs_;
};

} // namespace mioty
