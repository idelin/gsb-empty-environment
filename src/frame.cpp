#include "ft_wlc/frame.hpp"

namespace ft_wlc {

namespace {

constexpr std::size_t kMgmtHeaderLength = 24;
constexpr Byte kMgmtType = 0;
constexpr Byte kAuthSubtype = 11;
constexpr Byte kReassocReqSubtype = 2;
constexpr Byte kReassocRespSubtype = 3;

}  // namespace

Status parseManagementFrame(ByteView frame, MgmtFrameInfo& output) {
    output = MgmtFrameInfo{};
    if (frame.size() < kMgmtHeaderLength) {
        return failStatus(ErrorCode::FrameParseError, "Management frame is shorter than MAC header");
    }

    output.frameControlLow = frame[0];
    output.frameControlHigh = frame[1];
    output.subtype = static_cast<Byte>(output.frameControlLow >> 4);
    const Byte frameType = static_cast<Byte>((output.frameControlLow >> 2) & 0x03U);
    if (frameType != kMgmtType) {
        return failStatus(ErrorCode::FrameParseError, "Frame is not an 802.11 management frame");
    }

    output.address1 = MacAddress(ByteView(frame.data() + 4, 6));
    output.address2 = MacAddress(ByteView(frame.data() + 10, 6));
    output.address3 = MacAddress(ByteView(frame.data() + 16, 6));
    output.body = frame.subspan(kMgmtHeaderLength);

    if (output.subtype == kAuthSubtype) {
        if (output.body.size() < 6) {
            return failStatus(ErrorCode::FrameParseError, "Authentication fixed fields are truncated");
        }
        output.authAlgorithm = loadLe16(output.body.data());
        output.authTransactionSequence = loadLe16(output.body.data() + 2);
        output.statusCode = loadLe16(output.body.data() + 4);
        output.ieSequence = output.body.subspan(6);
        if (output.authTransactionSequence == 1) {
            output.kind = MgmtFrameKind::AuthenticationRequest;
        } else if (output.authTransactionSequence == 2) {
            output.kind = MgmtFrameKind::AuthenticationResponse;
        }
    } else if (output.subtype == kReassocReqSubtype) {
        if (output.body.size() < 10) {
            return failStatus(ErrorCode::FrameParseError, "Reassociation Request fixed fields are truncated");
        }
        output.kind = MgmtFrameKind::ReassociationRequest;
        output.ieSequence = output.body.subspan(10);
    } else if (output.subtype == kReassocRespSubtype) {
        if (output.body.size() < 6) {
            return failStatus(ErrorCode::FrameParseError, "Reassociation Response fixed fields are truncated");
        }
        output.kind = MgmtFrameKind::ReassociationResponse;
        output.ieSequence = output.body.subspan(6);
    }

    return okStatus();
}

Status ftEndpointsFromFrame(const MgmtFrameInfo& frame,
                            MacAddress& staMac,
                            MacAddress& targetBssid) {
    targetBssid = frame.address3;
    switch (frame.kind) {
        case MgmtFrameKind::AuthenticationRequest:
        case MgmtFrameKind::ReassociationRequest:
            staMac = frame.address2;
            return okStatus();
        case MgmtFrameKind::AuthenticationResponse:
        case MgmtFrameKind::ReassociationResponse:
            staMac = frame.address1;
            return okStatus();
        case MgmtFrameKind::Unknown:
            return failStatus(ErrorCode::FrameParseError, "Unknown FT management frame kind");
    }
    return failStatus(ErrorCode::FrameParseError, "Unknown FT management frame kind");
}

FtMessageKind ftMessageKindFromFrame(const MgmtFrameInfo& frame) {
    switch (frame.kind) {
        case MgmtFrameKind::AuthenticationRequest: return FtMessageKind::AuthRequest;
        case MgmtFrameKind::AuthenticationResponse: return FtMessageKind::AuthResponse;
        case MgmtFrameKind::ReassociationRequest: return FtMessageKind::ReassociationRequest;
        case MgmtFrameKind::ReassociationResponse: return FtMessageKind::ReassociationResponse;
        case MgmtFrameKind::Unknown: break;
    }
    return FtMessageKind::AuthRequest;
}

}  // namespace ft_wlc
