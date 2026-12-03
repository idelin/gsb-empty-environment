#include "rdma_guard/types.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace rdma_guard {

const char* qpStateName(QpState state) {
    switch (state) {
        case QpState::Reset: return "Reset";
        case QpState::Init: return "Init";
        case QpState::Rtr: return "RTR";
        case QpState::Rts: return "RTS";
        case QpState::SqDrain: return "SQDrain";
        case QpState::SqError: return "SQError";
        case QpState::Error: return "Error";
    }
    return "Unknown";
}

bool qpAcceptsInbound(QpState state, bool requireRts) {
    if (requireRts) {
        return state == QpState::Rts;
    }
    return state == QpState::Rtr || state == QpState::Rts ||
           state == QpState::SqDrain;
}

const char* reasonName(Reason reason) {
    switch (reason) {
        case Reason::Ok: return "ok";
        case Reason::PacketTruncated: return "packet truncated";
        case Reason::UdpLengthMismatch: return "UDP length mismatch";
        case Reason::UdpPortMismatch: return "UDP port mismatch";
        case Reason::UnknownQp: return "unknown destination QP";
        case Reason::QpNotReady: return "QP not ready for inbound traffic";
        case Reason::UnknownRkey: return "unknown R_Key";
        case Reason::RkeyQpNotBound: return "R_Key not bound to target QP";
        case Reason::PermissionDenied: return "access permission denied";
        case Reason::AtomicAlignmentFault: return "atomic address not 8-byte aligned";
        case Reason::AddressOverflow: return "address range overflow";
        case Reason::RangeOutOfBounds: return "virtual address/length outside registered MR";
        case Reason::PsnDuplicate: return "duplicate PSN in window";
        case Reason::PsnReplay: return "replayed/stale PSN";
        case Reason::PsnOutsideWindow: return "PSN outside sliding window";
        case Reason::ContinuationWithoutTransfer:
            return "continuation packet without verified transfer chain";
        case Reason::OpcodePolicyDenied: return "opcode denied by policy";
        case Reason::InternalError: return "internal error";
        case Reason::Count: break;
    }
    return "unknown reason";
}

const char* decisionName(Decision decision) {
    return decision == Decision::Allow ? "ALLOW" : "DENY";
}

VerifierConfig VerifierConfig::normalized() const {
    VerifierConfig result = *this;
    result.psn_window_slots =
        std::clamp(psn_window_slots, kMinPsnWindowSlots, kMaxPsnWindowSlots);
    if (result.max_transfers_per_qp == 0) {
        result.max_transfers_per_qp = 1;
    }
    return result;
}

void Stats::record(Reason reason, uint8_t opcode, bool have_opcode) {
    ++frames_seen;
    if (have_opcode) {
        ++opcode_counts[opcode];
    }
    if (reason == Reason::Ok) {
        ++allowed;
    } else {
        ++denied;
        const size_t index = static_cast<size_t>(reason);
        if (index < reason_counts.size()) {
            ++reason_counts[index];
        }
    }
}

void Stats::reset() {
    *this = Stats{};
}

std::string Verdict::describe() const {
    std::ostringstream out;
    out << decisionName(decision) << " reason=" << reasonName(reason);
    if (parsed) {
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer),
                      " op=0x%02X qp=0x%06X psn=0x%06X",
                      static_cast<unsigned>(opcode),
                      static_cast<unsigned>(destination_qp),
                      static_cast<unsigned>(psn));
        out << buffer;
        if (has_reth) {
            std::snprintf(buffer, sizeof(buffer),
                          " va=0x%016llX rkey=0x%08X len=%u",
                          static_cast<unsigned long long>(virtual_address),
                          static_cast<unsigned>(rkey),
                          static_cast<unsigned>(transfer_length));
            out << buffer;
        }
    }
    return out.str();
}

}  // namespace rdma_guard
