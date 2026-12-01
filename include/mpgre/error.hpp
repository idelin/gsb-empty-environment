#ifndef MPGRE_ERROR_HPP
#define MPGRE_ERROR_HPP

#include <cstdint>

namespace mpgre {

// Stable, machine-readable rejection reasons produced by the verifier.
// New codes may be appended; existing numeric values are part of the API.
enum class VerifyError : std::uint32_t {
    Ok = 0,
    NullPacket,
    OuterIpTruncated,
    OuterIpVersionMismatch,
    OuterIhlInvalid,
    OuterIpLengthMismatch,
    OuterIpChecksumBad,
    OuterIpFragmented,
    OuterProtocolNotGre,
    GreTruncated,
    GreVersionMismatch,
    GreReservedBitsSet,
    GreReserved1NonZero,
    GreProtocolUnsupported,
    GreChecksumBad,
    GreKeyMissing,
    TunnelNotAuthorized,
    ReplayDuplicate,
    ReplayOutsideWindow,
    MplsTruncated,
    MplsStackMissingBottom,
    MplsStackTooDeep,
    MplsTtlZero,
    MplsReservedLabel,
    MplsLabelCrossVrf,
    MplsLabelNotAuthorized,
    InnerTruncated,
    InnerIhlInvalid,
    InnerVersionMismatch,
    InnerLengthClosure,
    InnerFragmented,
    InnerNestedTunnel,
    InnerTenantNotFound,
    InnerSourcePrefixMismatch
};

// Human-readable, null-terminated description of a verification error.
const char* errorString(VerifyError code);

} // namespace mpgre

#endif // MPGRE_ERROR_HPP
