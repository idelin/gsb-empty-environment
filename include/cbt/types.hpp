#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace cbt {

inline constexpr uint32_t kDefaultBlockSize = 64u * 1024u;

struct ChangeRange {
    uint64_t offset = 0;
    uint64_t length = 0;
    bool is_zero = false;
};

struct DiffPlan {
    std::vector<ChangeRange> ranges;
    bool full_sync_required = false;
    std::string reason;
};

enum class RecoveryStatus : uint8_t {
    CleanShutdown = 0,
    UnsafeInUseInvalidated = 1,
    ChecksumInvalidated = 2,
};

const char* recoveryStatusName(RecoveryStatus status);

class CbtError : public std::runtime_error {
public:
    explicit CbtError(const std::string& message) : std::runtime_error(message) {}
};

class CbtPersistenceError : public CbtError {
public:
    explicit CbtPersistenceError(const std::string& message) : CbtError(message) {}
};

} // namespace cbt
