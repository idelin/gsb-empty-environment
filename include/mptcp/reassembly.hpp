#pragma once

#include "mptcp/byte_view.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace mptcp {

enum class ReassemblyStatus {
    Ok,
    OutOfRange,
    InconsistentOverlap,
    DataOverlapsFin,
    ConflictingFin,
    DataAfterFin
};

struct ReassemblyResult {
    ReassemblyStatus status = ReassemblyStatus::Ok;
    /// Newly contiguous data that may be delivered to the application.
    std::vector<std::uint8_t> data;
    /// True exactly on the call that makes the DATA_FIN deliverable.
    bool data_fin = false;
    /// True when this call inserted data or learned a new FIN.
    bool inserted_new = false;
    /// True after the DATA_FIN virtual byte has been delivered.
    bool connection_closed = false;
    /// DSN of the first conflicting byte/FIN, valid for overlap errors.
    std::uint64_t conflict_dsn = 0;

    [[nodiscard]] bool ok() const noexcept {
        return status == ReassemblyStatus::Ok;
    }
    explicit operator bool() const noexcept { return ok(); }
};

/// Connection-level DSN reassembler.
///
/// The reassembler keeps every received byte so that a later reinjection of
/// the same DSN range can be verified bit-for-bit.  It therefore has a
/// straightforward but honest memory model: the caller may drop the object
/// once the connection is finished, or use a fresh object per connection.
class Reassembler {
public:
    explicit Reassembler(std::uint64_t initial_dsn = 0) noexcept;

    /// Insert `bytes` at `dsn`.  When `data_fin` is true the one-octet virtual
    /// DATA_FIN follows the supplied bytes and consumes the next DSN.
    [[nodiscard]] ReassemblyResult insert(std::uint64_t dsn,
                                          ByteView bytes,
                                          bool data_fin = false);
    [[nodiscard]] ReassemblyResult insert(std::uint64_t dsn,
                                          const std::vector<std::uint8_t>& bytes,
                                          bool data_fin = false);
    [[nodiscard]] ReassemblyResult insert_fin(std::uint64_t dsn);

    [[nodiscard]] std::uint64_t initial_dsn() const noexcept { return initial_dsn_; }
    /// Lowest DSN not yet delivered.  This is exactly the value to put in the
    /// next DATA_ACK.
    [[nodiscard]] std::uint64_t next_dsn() const noexcept;
    [[nodiscard]] std::uint64_t buffered_bytes() const noexcept;
    [[nodiscard]] std::optional<std::uint64_t> fin_dsn() const noexcept;
    [[nodiscard]] bool fin_received() const noexcept { return fin_known_; }
    [[nodiscard]] bool fin_delivered() const noexcept { return fin_delivered_; }
    [[nodiscard]] bool closed() const noexcept { return fin_delivered_; }

    /// All known data ranges, including already delivered bytes.  Useful for
    /// diagnostics and for a proxy that needs to retain history.
    [[nodiscard]] std::vector<std::pair<std::uint64_t, std::uint64_t>>
    known_ranges() const;

private:
    struct StoredRange {
        std::vector<std::uint8_t> bytes;
    };

    [[nodiscard]] ReassemblyResult insert_offset(std::uint64_t offset,
                                                 ByteView bytes,
                                                 bool data_fin);
    void deliver(ReassemblyResult& result);
    [[nodiscard]] bool compare_overlap(std::uint64_t begin,
                                       std::uint64_t end,
                                       ByteView bytes,
                                       std::uint64_t& conflict_offset) const;
    [[nodiscard]] bool range_contains_offset(std::uint64_t offset) const;

    std::uint64_t initial_dsn_ = 0;
    std::uint64_t next_offset_ = 0;
    bool fin_known_ = false;
    bool fin_delivered_ = false;
    std::uint64_t fin_offset_ = 0;
    std::map<std::uint64_t, StoredRange> ranges_;
};

}  // namespace mptcp
