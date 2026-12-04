#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include "xlog/types.hpp"

namespace xlog {

// Fixed-size circular on-memory log ring. Each reservation is one contiguous
// span; if a span would cross the physical end it is preceded by a padding
// segment (tagged with the LSN of the previous record) so every real record is
// read back contiguously. Reclamation advances the tail strictly by LSN order.
class CircularLog {
public:
    explicit CircularLog(std::size_t capacity);

    // Attempts a contiguous reservation. Returns the physical start offset and
    // marks has_waiter=true when the request could not fit at present.
    struct Reservation {
        bool ok{false};
        std::size_t offset{0};
        bool has_waiter{false};
    };
    Reservation tryReserve(std::size_t bytes);
    // Read-only feasibility check used to detect pressure without consuming.
    bool canReserve(std::size_t bytes);

    // Blocks until bytes can be reserved contiguously or stop() is called.
    // On success the caller must write the bytes and tag the segment.
    Reservation reserve(std::size_t bytes);

    // Copies data into a previously reserved span (handles ring wrapping).
    void write(std::size_t offset, const std::vector<std::uint8_t>& data);

    // Associates the most recently reserved real segment with its commit LSN.
    void tagLatest(Lsn lsn);

    // Reclaims every prefix segment whose LSN is <= target_lsn.
    // Returns the new tail LSN (kInvalidLsn when the ring is empty).
    Lsn reclaim(Lsn target_lsn);

    // Given a request that currently cannot fit, returns the smallest LSN whose
    // reclamation would make it fit (or the last available LSN as a fallback).
    Lsn neededReclaimLsn(std::size_t bytes) const;

    Lsn tailLsn() const;
    std::size_t capacity() const { return capacity_; }
    std::size_t usedBytes() const;
    bool empty() const;
    std::size_t waiterCount() const;
    void stop();

private:
    struct Segment {
        std::size_t offset{0};
        std::size_t length{0};
        Lsn lsn{kInvalidLsn};  // kInvalidLsn denotes a padding segment
        bool padding{false};
    };

    bool fitsLocked(std::size_t bytes) const;

    mutable std::mutex mutex_;
    std::condition_variable space_cv_;

    std::vector<std::uint8_t> storage_;
    const std::size_t capacity_;
    std::size_t head_{0};   // next physical write position
    std::size_t tail_{0};   // oldest physical byte position
    std::size_t used_{0};
    std::deque<Segment> segments_;
    std::size_t waiters_{0};
    bool stopping_{false};
};

}  // namespace xlog
