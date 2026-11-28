#pragma once

#include "mptcp/byte_view.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mptcp {

enum class ControlDecodeStatus {
    Ok,
    Truncated,
    WrongKind,
    WrongSubtype,
    BadLength
};

struct MpPrioOption {
    bool backup = false;
};

struct MpPrioDecodeResult {
    ControlDecodeStatus status = ControlDecodeStatus::Ok;
    MpPrioOption option{};
    std::size_t consumed = 0;

    [[nodiscard]] bool ok() const noexcept { return status == ControlDecodeStatus::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

struct MpFailOption {
    /// The DATA_ACK of the receiver at the time the checksum failed.  It tells
    /// the peer which data-level byte must be retransmitted.
    std::uint64_t data_ack = 0;
};

struct MpFailDecodeResult {
    ControlDecodeStatus status = ControlDecodeStatus::Ok;
    MpFailOption option{};
    std::size_t consumed = 0;

    [[nodiscard]] bool ok() const noexcept { return status == ControlDecodeStatus::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

/// MP_PRIO with the v1 four-octet form (no address ID).
[[nodiscard]] std::vector<std::uint8_t> encode_mp_prio(const MpPrioOption& option);
[[nodiscard]] MpPrioDecodeResult decode_mp_prio(ByteView bytes) noexcept;

/// MP_FAIL with the RFC 8684 64-bit DATA_ACK field.
[[nodiscard]] std::vector<std::uint8_t> encode_mp_fail(const MpFailOption& option);
[[nodiscard]] MpFailDecodeResult decode_mp_fail(ByteView bytes) noexcept;

}  // namespace mptcp
