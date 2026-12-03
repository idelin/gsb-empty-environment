#ifndef VHOST_BLK_COMMON_HPP
#define VHOST_BLK_COMMON_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace vhost_blk {

constexpr std::uint32_t kSectorSize = 512U;

// Virtio block request type values from the virtio specification.
enum class Operation : std::uint32_t {
    Read = 0U,
    Write = 1U,
    Flush = 4U,
    Discard = 11U,
    WriteZeroes = 13U,
};

enum class Status : std::uint8_t {
    Ok = 0U,
    IoError = 1U,
    Invalid = 2U,
    ReadOnly = 3U,
    Unsupported = 4U,
};

struct Range {
    std::uint64_t sector = 0U;
    std::uint32_t count = 0U;

    Range() = default;
    Range(std::uint64_t first_sector, std::uint32_t sector_count)
        : sector(first_sector), count(sector_count) {}

    std::uint64_t end() const {
        return sector + static_cast<std::uint64_t>(count);
    }
};

inline bool ranges_overlap(const Range& lhs, const Range& rhs) {
    if (lhs.count == 0U || rhs.count == 0U) {
        return false;
    }
    return lhs.sector < rhs.end() && rhs.sector < lhs.end();
}

inline bool request_sets_overlap(const std::vector<Range>& lhs,
                                 const std::vector<Range>& rhs) {
    for (const Range& left : lhs) {
        for (const Range& right : rhs) {
            if (ranges_overlap(left, right)) {
                return true;
            }
        }
    }
    return false;
}

struct Request {
    std::uint64_t id = 0U;
    std::uint16_t queue_index = 0U;
    std::uint16_t descriptor_index = 0U;
    Operation operation = Operation::Read;
    std::vector<Range> ranges;
    std::vector<std::uint8_t> payload;
    std::uint32_t write_zeroes_flags = 0U;
};

struct Completion {
    std::uint64_t id = 0U;
    Status status = Status::Ok;
    std::vector<std::uint8_t> data;
};

struct BlockLimits {
    std::uint64_t capacity_sectors = 0U;
    std::uint16_t queue_count = 1U;
    std::uint16_t queue_size = 64U;
    std::uint32_t max_segments = 1U;
    std::uint32_t alignment_sectors = 1U;
    bool read_only = false;
};

inline bool is_mutating(Operation operation) {
    return operation == Operation::Write ||
           operation == Operation::Discard ||
           operation == Operation::WriteZeroes;
}

inline const char* status_name(Status status) {
    switch (status) {
        case Status::Ok:
            return "Ok";
        case Status::IoError:
            return "IoError";
        case Status::Invalid:
            return "Invalid";
        case Status::ReadOnly:
            return "ReadOnly";
        case Status::Unsupported:
            return "Unsupported";
    }
    return "Unknown";
}

inline bool checked_range_end(std::uint64_t sector,
                              std::uint32_t count,
                              std::uint64_t& end_out) {
    if (count == 0U) {
        return false;
    }
    const std::uint64_t sector_count = static_cast<std::uint64_t>(count);
    if (sector > std::numeric_limits<std::uint64_t>::max() - sector_count) {
        return false;
    }
    end_out = sector + sector_count;
    return true;
}

inline bool range_is_aligned(const Range& range, std::uint32_t alignment_sectors) {
    if (alignment_sectors == 0U) {
        return false;
    }
    const std::uint64_t alignment = static_cast<std::uint64_t>(alignment_sectors);
    if (range.count == 0U) {
        return false;
    }
    return (range.sector % alignment) == 0U &&
           (static_cast<std::uint64_t>(range.count) % alignment) == 0U;
}

inline bool payload_size_for(const Range& range, std::size_t& size_out) {
    const std::uint64_t bytes = static_cast<std::uint64_t>(range.count) *
                                static_cast<std::uint64_t>(kSectorSize);
    if (bytes > static_cast<std::uint64_t>(
                    std::numeric_limits<std::size_t>::max())) {
        return false;
    }
    size_out = static_cast<std::size_t>(bytes);
    return true;
}

// Validate a request against static device limits. This validation is also
// performed by VirtualBlockDevice before a request can enter the scheduler.
inline Status validate_request(const Request& request, const BlockLimits& limits) {
    if (limits.queue_count == 0U || limits.queue_size == 0U ||
        limits.max_segments == 0U || limits.alignment_sectors == 0U) {
        return Status::Invalid;
    }
    if (request.queue_index >= limits.queue_count ||
        request.descriptor_index >= limits.queue_size) {
        return Status::Invalid;
    }

    switch (request.operation) {
        case Operation::Read:
        case Operation::Write:
        case Operation::Flush:
        case Operation::Discard:
        case Operation::WriteZeroes:
            break;
        default:
            return Status::Unsupported;
    }

    if (request.operation == Operation::Flush) {
        if (!request.ranges.empty() || !request.payload.empty()) {
            return Status::Invalid;
        }
        return Status::Ok;
    }

    if (request.operation == Operation::Write && limits.read_only) {
        return Status::ReadOnly;
    }
    if ((request.operation == Operation::Discard ||
         request.operation == Operation::WriteZeroes) &&
        limits.read_only) {
        return Status::ReadOnly;
    }

    if (request.ranges.empty() ||
        request.ranges.size() > static_cast<std::size_t>(limits.max_segments)) {
        return Status::Invalid;
    }
    if (request.operation == Operation::Read ||
        request.operation == Operation::Write) {
        if (request.ranges.size() != 1U) {
            return Status::Invalid;
        }
    }

    for (const Range& range : request.ranges) {
        std::uint64_t end = 0U;
        if (!checked_range_end(range.sector, range.count, end)) {
            return Status::Invalid;
        }
        if (end > limits.capacity_sectors) {
            return Status::Invalid;
        }
        if (request.operation == Operation::Discard ||
            request.operation == Operation::WriteZeroes) {
            if (!range_is_aligned(range, limits.alignment_sectors)) {
                return Status::Invalid;
            }
        }
    }

    constexpr std::uint32_t kWriteZeroesUnmap = 1U;
    if (request.operation == Operation::WriteZeroes) {
        if ((request.write_zeroes_flags & ~kWriteZeroesUnmap) != 0U) {
            return Status::Invalid;
        }
    } else if (request.write_zeroes_flags != 0U) {
        return Status::Invalid;
    }

    if (request.operation == Operation::Write) {
        std::size_t expected = 0U;
        if (!payload_size_for(request.ranges.front(), expected) ||
            request.payload.size() != expected) {
            return Status::Invalid;
        }
    } else if (!request.payload.empty()) {
        return Status::Invalid;
    }

    return Status::Ok;
}

}  // namespace vhost_blk

#endif  // VHOST_BLK_COMMON_HPP
