#pragma once

#include "ft_wlc/bytes.hpp"
#include "ft_wlc/session.hpp"
#include "ft_wlc/status.hpp"

namespace ft_wlc {

enum class MgmtFrameKind {
    Unknown,
    AuthenticationRequest,
    AuthenticationResponse,
    ReassociationRequest,
    ReassociationResponse
};

struct MgmtFrameInfo {
    MgmtFrameKind kind = MgmtFrameKind::Unknown;
    Byte frameControlLow = 0;
    Byte frameControlHigh = 0;
    Byte subtype = 0;
    MacAddress address1;  // Receiver/destination
    MacAddress address2;  // Transmitter/source
    MacAddress address3;  // BSSID
    ByteView body;
    ByteView ieSequence;
    std::uint16_t authAlgorithm = 0;
    std::uint16_t authTransactionSequence = 0;
    std::uint16_t statusCode = 0;
};

Status parseManagementFrame(ByteView frame, MgmtFrameInfo& output);

// Returns the STA and target BSSID for a parsed FT management frame.
Status ftEndpointsFromFrame(const MgmtFrameInfo& frame,
                            MacAddress& staMac,
                            MacAddress& targetBssid);

FtMessageKind ftMessageKindFromFrame(const MgmtFrameInfo& frame);

}  // namespace ft_wlc
