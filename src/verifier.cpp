#include "rdma_guard/verifier.hpp"

namespace rdma_guard {

namespace {

Reason mapParseError(wire::ParseError error) {
    switch (error) {
        case wire::ParseError::None:
            return Reason::Ok;
        case wire::ParseError::UdpLengthInvalid:
            return Reason::UdpLengthMismatch;
        case wire::ParseError::FrameTooShort:
        case wire::ParseError::UdpTruncated:
        case wire::ParseError::BthTruncated:
        case wire::ParseError::RethTruncated:
            return Reason::PacketTruncated;
    }
    return Reason::PacketTruncated;
}

Reason mapPsnStatus(PsnStatus status) {
    switch (status) {
        case PsnStatus::New:
            return Reason::Ok;
        case PsnStatus::Duplicate:
            return Reason::PsnDuplicate;
        case PsnStatus::StaleReplay:
            return Reason::PsnReplay;
        case PsnStatus::TooFarAhead:
            return Reason::PsnOutsideWindow;
    }
    return Reason::InternalError;
}

void copyBthSnapshot(Verdict& verdict, const wire::PacketView& packet) {
    verdict.opcode = packet.bth.opcode;
    verdict.destination_qp = packet.bth.destination_qp;
    verdict.psn = packet.bth.psn;
}

void copyRethSnapshot(Verdict& verdict, const wire::PacketView& packet) {
    verdict.has_reth = packet.has_reth;
    if (packet.has_reth) {
        verdict.virtual_address = packet.reth.virtual_address;
        verdict.rkey = packet.reth.rkey;
        verdict.transfer_length = packet.reth.length;
    }
}

}  // namespace

SecurityVerifier::SecurityVerifier(VerifierConfig config)
    : config_(config.normalized()), qps_(config_.psn_window_slots) {}

bool SecurityVerifier::addQp(const QpDescriptor& descriptor) {
    std::lock_guard<std::mutex> lock(mutex_);
    return qps_.add(descriptor);
}

bool SecurityVerifier::removeQp(uint32_t qp_number) {
    std::lock_guard<std::mutex> lock(mutex_);
    transfers_by_qp_.erase(qp_number);
    return qps_.remove(qp_number);
}

bool SecurityVerifier::setQpState(uint32_t qp_number, QpState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    return qps_.setState(qp_number, state);
}

bool SecurityVerifier::setQpAccessMask(uint32_t qp_number, uint32_t access_mask) {
    std::lock_guard<std::mutex> lock(mutex_);
    return qps_.setAllowedAccess(qp_number, access_mask);
}

bool SecurityVerifier::setQpInitialPsn(uint32_t qp_number, uint32_t initial_psn) {
    std::lock_guard<std::mutex> lock(mutex_);
    return qps_.setInitialPsn(qp_number, initial_psn);
}

uint32_t SecurityVerifier::registerMemoryRegion(const MrDescriptor& descriptor) {
    std::lock_guard<std::mutex> lock(mutex_);
    return mrs_.add(descriptor);
}

bool SecurityVerifier::removeMemoryRegion(uint32_t rkey) {
    std::lock_guard<std::mutex> lock(mutex_);
    return mrs_.remove(rkey);
}

bool SecurityVerifier::bindRkeyToQp(uint32_t rkey, uint32_t qp_number) {
    std::lock_guard<std::mutex> lock(mutex_);
    return mrs_.bindQp(rkey, qp_number);
}

bool SecurityVerifier::unbindRkeyFromQp(uint32_t rkey, uint32_t qp_number) {
    std::lock_guard<std::mutex> lock(mutex_);
    return mrs_.unbindQp(rkey, qp_number);
}

Stats SecurityVerifier::getStats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

void SecurityVerifier::resetStats() {
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.reset();
}

size_t SecurityVerifier::qpCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return qps_.size();
}

size_t SecurityVerifier::mrCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mrs_.size();
}

size_t SecurityVerifier::activeTransferCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t total = 0;
    for (const auto& entry : transfers_by_qp_) {
        total += entry.second.size();
    }
    return total;
}

void SecurityVerifier::recordLocked(const Verdict& verdict) {
    stats_.record(verdict.reason, verdict.opcode, verdict.parsed);
}

void SecurityVerifier::sweepTransfersLocked(QpContext& qp) {
    auto outer = transfers_by_qp_.find(qp.qp_number);
    if (outer == transfers_by_qp_.end()) {
        return;
    }
    TransferMap& map = outer->second;
    for (auto it = map.begin(); it != map.end();) {
        if (qp.psn.isBehindBase(it->second.next_psn)) {
            it = map.erase(it);
        } else {
            ++it;
        }
    }
}

Verdict SecurityVerifier::verifyFrame(const uint8_t* frame, size_t length,
                                     FrameFormat format) {
    std::lock_guard<std::mutex> lock(mutex_);
    return evaluateLocked(frame, length, format);
}

Verdict SecurityVerifier::evaluateLocked(const uint8_t* frame, size_t length,
                                         FrameFormat format) {
    Verdict verdict;

    wire::PacketView packet;
    const wire::ParseError parse_error =
        wire::parsePacket(frame, length, format, packet);

    if (parse_error != wire::ParseError::None) {
        if (parse_error == wire::ParseError::RethTruncated) {
            copyBthSnapshot(verdict, packet);
            verdict.parsed = true;
        }
        verdict.decision = Decision::Deny;
        verdict.reason = mapParseError(parse_error);
        recordLocked(verdict);
        return verdict;
    }

    copyBthSnapshot(verdict, packet);
    copyRethSnapshot(verdict, packet);
    verdict.parsed = true;

    auto deny = [&](Reason reason) -> Verdict {
        verdict.decision = Decision::Deny;
        verdict.reason = reason;
        recordLocked(verdict);
        return verdict;
    };

    // --- RoCEv2 UDP envelope policy --------------------------------------
    if (format == FrameFormat::RoceV2Udp) {
        if (config_.enforce_udp_port &&
            packet.udp.destination_port != config_.roce_udp_port) {
            return deny(Reason::UdpPortMismatch);
        }
        if (config_.enforce_udp_length &&
            static_cast<size_t>(packet.udp.length) != length) {
            return deny(Reason::UdpLengthMismatch);
        }
    }

    // --- Destination QP resolution and state -----------------------------
    QpContext* qp = qps_.find(packet.bth.destination_qp);
    if (qp == nullptr) {
        return deny(Reason::UnknownQp);
    }
    if (!qpAcceptsInbound(qp->state, config_.require_qp_rts)) {
        return deny(Reason::QpNotReady);
    }

    const wire::OpcodeInfo opcode_info = wire::describeOpcode(packet.bth.opcode);
    if (config_.deny_unknown_opcode && !opcode_info.known) {
        return deny(Reason::OpcodePolicyDenied);
    }

    // --- RETH authorization: R_Key, QP binding, permission mask, range ----
    if (wire::isMemoryAccessOpcode(packet.bth.opcode)) {
        const uint32_t required_access =
            wire::requiredAccessForOpcode(packet.bth.opcode);
        verdict.required_access = required_access;

        const MemoryRegion* region = mrs_.findByRkey(packet.reth.rkey);
        if (region == nullptr) {
            return deny(Reason::UnknownRkey);
        }
        verdict.mr_rkey = region->rkey;
        verdict.pd_id = region->protection_domain;
        verdict.mr_base = region->base_address;
        verdict.mr_length = region->length;

        // Explicit QP <-> R_Key binding blocks a key used through another QP.
        if (!mrs_.isBoundToQp(*region, qp->qp_number)) {
            return deny(Reason::RkeyQpNotBound);
        }

        // Effective mask = MR access flags AND QP policy mask.
        const uint32_t granted_access = region->access & qp->allowed_access;
        verdict.granted_access = granted_access;
        if ((granted_access & required_access) != required_access) {
            return deny(Reason::PermissionDenied);
        }

        if (opcode_info.message_class == wire::MessageClass::AtomicRequest &&
            (packet.reth.virtual_address & 0x7ull) != 0) {
            return deny(Reason::AtomicAlignmentFault);
        }

        uint64_t offset_in_region = 0;
        const Reason range_reason = mrs_.checkRange(
            *region, packet.reth.virtual_address, packet.reth.length,
            offset_in_region);
        if (range_reason != Reason::Ok) {
            return deny(range_reason);
        }
        verdict.offset_in_mr = offset_in_region;
    }

    // --- Multi-packet write chain correlation -----------------------------
    const bool is_write_first =
        opcode_info.message_class == wire::MessageClass::RdmaWriteFirst;
    const bool is_write_last =
        opcode_info.message_class == wire::MessageClass::RdmaWriteLast;
    const bool is_write_continuation =
        opcode_info.message_class == wire::MessageClass::RdmaWriteMiddle ||
        is_write_last;

    TransferMap* transfer_map = nullptr;
    uint32_t matched_start_psn = 0;
    if (config_.track_multipacket_transfers && is_write_continuation) {
        auto outer = transfers_by_qp_.find(qp->qp_number);
        if (outer == transfers_by_qp_.end()) {
            return deny(Reason::ContinuationWithoutTransfer);
        }
        transfer_map = &outer->second;
        sweepTransfersLocked(*qp);

        bool chain_found = false;
        for (const auto& entry : *transfer_map) {
            if (entry.second.next_psn == packet.bth.psn) {
                chain_found = true;
                matched_start_psn = entry.first;
                break;
            }
        }
        if (!chain_found) {
            return deny(Reason::ContinuationWithoutTransfer);
        }
    }

    // --- 24-bit PSN sliding window; commit only after every check passes --
    const PsnStatus psn_status = qp->psn.check(packet.bth.psn);
    if (psn_status != PsnStatus::New) {
        return deny(mapPsnStatus(psn_status));
    }

    // --- Commit transfer-chain state --------------------------------------
    if (config_.track_multipacket_transfers) {
        if (is_write_first) {
            sweepTransfersLocked(*qp);
            TransferMap& map = transfers_by_qp_[qp->qp_number];
            if (map.size() >= config_.max_transfers_per_qp) {
                map.erase(map.begin());
            }
            TransferState state;
            state.start_psn = packet.bth.psn;
            state.next_psn = (packet.bth.psn + 1u) & kPsnMask;
            state.rkey = packet.reth.rkey;
            state.virtual_address = packet.reth.virtual_address;
            state.total_length = packet.reth.length;
            map.emplace(state.start_psn, state);
        } else if (is_write_continuation && transfer_map != nullptr) {
            auto it = transfer_map->find(matched_start_psn);
            if (it != transfer_map->end()) {
                it->second.next_psn =
                    (packet.bth.psn + 1u) & kPsnMask;
                if (is_write_last) {
                    transfer_map->erase(it);
                }
            }
        }
    }

    verdict.decision = Decision::Allow;
    verdict.reason = Reason::Ok;
    recordLocked(verdict);
    return verdict;
}

}  // namespace rdma_guard
