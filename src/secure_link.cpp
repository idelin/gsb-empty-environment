#include "mioty/secure_link.hpp"

namespace mioty {

SecureLink::SecureLink(LinkConfig config)
    : config_(std::move(config)), reassembly_(config_.reassemblyTimeoutMs) {
    if (config_.role == LinkRole::Terminal) {
        self_ = std::make_unique<TerminalSession>(config_.selfEui,
                                                  config_.selfShortAddress,
                                                  config_.selfKey);
        registry_.addMapping(config_.selfEui, config_.selfShortAddress);
    } else {
        for (const TerminalCredential& credential : config_.terminals) {
            addTerminal(credential.eui, credential.shortAddress, credential.key);
        }
    }
}

void SecureLink::addTerminal(const Eui64& eui, std::uint16_t shortAddress, Bytes key) {
    registry_.addMapping(eui, shortAddress);
    auto it = sessions_.find(eui);
    if (it == sessions_.end()) {
        sessions_.emplace(eui,
                          std::make_unique<TerminalSession>(eui, shortAddress, std::move(key)));
    } else {
        it->second->rotateKey(std::move(key));
    }
}

TerminalSession* SecureLink::findSession(const Eui64& eui) const {
    auto it = sessions_.find(eui);
    return it == sessions_.end() ? nullptr : it->second.get();
}

TerminalSession* SecureLink::session(const Eui64& eui) {
    return findSession(eui);
}

const TerminalSession* SecureLink::session(const Eui64& eui) const {
    return findSession(eui);
}

TerminalSession* SecureLink::selfSession() {
    return self_.get();
}

const TerminalSession* SecureLink::selfSession() const {
    return self_.get();
}

Error SecureLink::beginReattach(const Eui64& eui, Bytes newKey) {
    TerminalSession* session = findSession(eui);
    if (session == nullptr) return Error::UnknownEui;
    Error keyError = session->rotateKey(std::move(newKey));
    if (keyError != Error::Ok) return keyError;
    session->resetAssociation();
    reassembly_.clearEui(eui);
    return Error::Ok;
}

Error SecureLink::beginTerminalReattach(Bytes newKey) {
    if (config_.role != LinkRole::Terminal || !self_) return Error::IllegalStateTransition;
    Error keyError = self_->rotateKey(std::move(newKey));
    if (keyError != Error::Ok) return keyError;
    self_->resetAssociation();
    reassembly_.clearEui(self_->eui());
    return Error::Ok;
}

Result<Bytes> SecureLink::sealSessionFrame(TerminalSession& session, FrameType type,
                                          Direction direction, std::uint32_t counter,
                                          const Bytes& plaintext) {
    return sealFrame(session.key(), type, direction, session.eui(),
                     session.shortAddress(), counter, plaintext);
}

Result<Bytes> SecureLink::buildAttachRequest() {
    if (config_.role != LinkRole::Terminal || !self_) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }
    TerminalSession& session = *self_;
    if (session.fsm().state() != SessionState::Unattached &&
        session.fsm().state() != SessionState::Detached) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }

    std::uint32_t counter = 0;
    Error counterError = session.txCounter().allocate(counter);
    if (counterError != Error::Ok) {
        session.fsm().forceReattach();
        return Result<Bytes>(counterError);
    }

    Error transition = session.fsm().requestAttach();
    if (transition != Error::Ok) return Result<Bytes>(transition);

    Result<Bytes> frame = sealSessionFrame(session, FrameType::AttachRequest,
                                           Direction::Uplink, counter, Bytes{});
    if (!frame.ok()) {
        session.fsm().reset();
        return frame;
    }
    return frame;
}

Result<Bytes> SecureLink::buildAttachAccept(const Eui64& eui) {
    if (config_.role != LinkRole::BaseStation) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }
    TerminalSession* session = findSession(eui);
    if (session == nullptr) return Result<Bytes>(Error::UnknownEui);
    if (session->fsm().state() != SessionState::AttachRequest) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }

    std::uint32_t counter = 0;
    Error counterError = session->txCounter().allocate(counter);
    if (counterError != Error::Ok) {
        session->fsm().forceReattach();
        return Result<Bytes>(counterError);
    }

    Result<Bytes> frame = sealSessionFrame(*session, FrameType::AttachAccept,
                                           Direction::Downlink, counter, Bytes{});
    if (!frame.ok()) return frame;
    session->fsm().confirmAttach();
    return frame;
}

Result<Bytes> SecureLink::buildAttachReject(const Eui64& eui) {
    if (config_.role != LinkRole::BaseStation) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }
    TerminalSession* session = findSession(eui);
    if (session == nullptr) return Result<Bytes>(Error::UnknownEui);
    if (session->fsm().state() != SessionState::AttachRequest) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }

    std::uint32_t counter = 0;
    Error counterError = session->txCounter().allocate(counter);
    if (counterError != Error::Ok) return Result<Bytes>(counterError);

    Result<Bytes> frame = sealSessionFrame(*session, FrameType::AttachReject,
                                           Direction::Downlink, counter, Bytes{});
    if (!frame.ok()) return frame;
    session->fsm().rejectAttach();
    return frame;
}

Result<Bytes> SecureLink::buildDetach(const Eui64& eui) {
    if (config_.role != LinkRole::Terminal || !self_) {
        return Result<Bytes>(Error::IllegalStateTransition);
    }
    if (eui != self_->eui()) return Result<Bytes>(Error::UnknownEui);
    TerminalSession& session = *self_;
    if (session.fsm().state() != SessionState::Attached) {
        return Result<Bytes>(Error::SessionNotAttached);
    }

    std::uint32_t counter = 0;
    Error counterError = session.txCounter().allocate(counter);
    if (counterError != Error::Ok) {
        session.fsm().forceReattach();
        return Result<Bytes>(counterError);
    }

    Result<Bytes> frame = sealSessionFrame(session, FrameType::Detach,
                                           Direction::Uplink, counter, Bytes{});
    if (!frame.ok()) return frame;
    session.fsm().detach();
    reassembly_.clearEui(session.eui());
    return frame;
}

Result<Bytes> SecureLink::buildData(const Eui64& eui, const Fragment& fragment) {
    Bytes plaintext;
    Error encodeError = encodeFragment(fragment, plaintext);
    if (encodeError != Error::Ok) return Result<Bytes>(encodeError);

    TerminalSession* session = nullptr;
    Direction direction = Direction::Uplink;
    FrameType type = FrameType::UplinkData;

    if (config_.role == LinkRole::Terminal) {
        if (!self_ || eui != self_->eui()) return Result<Bytes>(Error::UnknownEui);
        session = self_.get();
        direction = Direction::Uplink;
        type = FrameType::UplinkData;
    } else {
        session = findSession(eui);
        if (session == nullptr) return Result<Bytes>(Error::UnknownEui);
        direction = Direction::Downlink;
        type = FrameType::DownlinkData;
    }

    if (session->fsm().state() != SessionState::Attached) {
        return Result<Bytes>(Error::SessionNotAttached);
    }

    std::uint32_t counter = 0;
    Error counterError = session->txCounter().allocate(counter);
    if (counterError != Error::Ok) {
        session->fsm().forceReattach();
        return Result<Bytes>(counterError);
    }

    return sealSessionFrame(*session, type, direction, counter, plaintext);
}

Result<Bytes> SecureLink::buildDataWithCounter(const Eui64& eui, const Fragment& fragment,
                                                std::uint32_t counter) {
    Bytes plaintext;
    Error encodeError = encodeFragment(fragment, plaintext);
    if (encodeError != Error::Ok) return Result<Bytes>(encodeError);

    TerminalSession* session = nullptr;
    Direction direction = Direction::Uplink;
    FrameType type = FrameType::UplinkData;
    if (config_.role == LinkRole::Terminal) {
        if (!self_ || eui != self_->eui()) return Result<Bytes>(Error::UnknownEui);
        session = self_.get();
    } else {
        session = findSession(eui);
        if (session == nullptr) return Result<Bytes>(Error::UnknownEui);
        direction = Direction::Downlink;
        type = FrameType::DownlinkData;
    }
    return sealSessionFrame(*session, type, direction, counter, plaintext);
}

Error SecureLink::windowError(ReplayWindow::Decision decision) {
    switch (decision) {
        case ReplayWindow::Decision::Replay: return Error::CounterReplay;
        case ReplayWindow::Decision::TooOld: return Error::CounterTooOld;
        case ReplayWindow::Decision::Exhausted: return Error::CounterExhausted;
        case ReplayWindow::Decision::Accept: return Error::Ok;
    }
    return Error::Internal;
}

ReceiveOutcome SecureLink::receive(const Bytes& wire, std::int64_t nowMs) {
    ReceiveOutcome outcome;

    FrameHeader peekHeader;
    Error parseError = parseFrameHeader(wire, peekHeader);
    if (parseError != Error::Ok) {
        outcome.code = parseError;
        return outcome;
    }
    outcome.eui = peekHeader.eui;
    outcome.shortAddress = peekHeader.shortAddress;
    outcome.counter = peekHeader.counter;

    TerminalSession* session = nullptr;
    if (config_.role == LinkRole::BaseStation) {
        session = findSession(peekHeader.eui);
        if (session == nullptr) {
            outcome.code = Error::UnknownEui;
            return outcome;
        }
    } else {
        if (!self_ || peekHeader.eui != self_->eui()) {
            outcome.code = Error::UnknownEui;
            return outcome;
        }
        session = self_.get();
    }

    // Stateless authentication + decryption. Any failure here returns before
    // the stateful layer is touched.
    Result<DecodedFrame> decoded = openFrame(session->key(), wire);
    if (!decoded.ok()) {
        outcome.code = decoded.error();
        return outcome;
    }
    const DecodedFrame& frame = decoded.value();
    outcome.type = frame.header.type;
    outcome.direction = frame.header.direction();
    outcome.counter = frame.header.counter;
    outcome.shortAddress = frame.header.shortAddress;

    // Cross-direction reflection gate: a base station only accepts uplink and
    // a terminal only accepts downlink. This runs after CMAC verification so
    // the frame is authentic but reflected across directions.
    const Direction expectedDirection = (config_.role == LinkRole::BaseStation)
                                            ? Direction::Uplink
                                            : Direction::Downlink;
    if (frame.header.direction() != expectedDirection) {
        outcome.code = Error::DirectionReflection;
        return outcome;
    }

    // EUI-64 <-> 16-bit short address mapping gate.
    Error mappingError = registry_.verifyMapping(frame.header.eui,
                                                frame.header.shortAddress);
    if (mappingError != Error::Ok) {
        outcome.code = mappingError;
        return outcome;
    }

    return dispatch(*session, frame, nowMs, outcome);
}

ReceiveOutcome SecureLink::dispatch(TerminalSession& session,
                                    const DecodedFrame& frame,
                                    std::int64_t nowMs, ReceiveOutcome& outcome) {
    const FrameHeader& header = frame.header;
    SessionFsm& fsm = session.fsm();
    ReplayWindow& window = session.rxWindow();
    const std::uint32_t counter = header.counter;

    // Counter exhaustion sentinel: hard reject, latch re-attach and discard
    // half-reassembled state for this terminal.
    if (counter == COUNTER_EXHAUSTED) {
        fsm.forceReattach();
        reassembly_.clearEui(session.eui());
        outcome.code = Error::CounterExhausted;
        outcome.reattachRequired = true;
        return outcome;
    }

    switch (header.type) {
        case FrameType::AttachRequest: {
            if (fsm.state() != SessionState::Unattached &&
                fsm.state() != SessionState::Detached) {
                outcome.code = Error::IllegalStateTransition;
                return outcome;
            }
            // A new attach association starts a fresh receive window; consume
            // the request counter as its first entry.
            window.reset();
            window.commit(counter);
            reassembly_.clearEui(session.eui());
            Error transition = fsm.requestAttach();
            if (transition != Error::Ok) {
                outcome.code = transition;
                return outcome;
            }
            outcome.code = Error::Ok;
            return outcome;
        }

        case FrameType::AttachAccept:
        case FrameType::AttachReject: {
            if (fsm.state() != SessionState::AttachRequest) {
                outcome.code = Error::IllegalStateTransition;
                return outcome;
            }
            ReplayWindow::Decision decision = window.peek(counter);
            if (decision != ReplayWindow::Decision::Accept) {
                outcome.code = windowError(decision);
                return outcome;
            }
            window.commit(counter);
            if (header.type == FrameType::AttachAccept) {
                fsm.confirmAttach();
                reassembly_.clearEui(session.eui());
            } else {
                fsm.rejectAttach();
            }
            outcome.code = Error::Ok;
            return outcome;
        }

        case FrameType::UplinkData:
        case FrameType::DownlinkData: {
            if (fsm.state() != SessionState::Attached) {
                outcome.code = Error::SessionNotAttached;
                return outcome;
            }
            ReplayWindow::Decision decision = window.peek(counter);
            if (decision != ReplayWindow::Decision::Accept) {
                outcome.code = windowError(decision);
                return outcome;
            }

            Result<Fragment> fragment = decodeFragment(frame.plaintext);
            if (!fragment.ok()) {
                outcome.code = fragment.error();
                return outcome;
            }

            // All validations passed: commit the counter and feed reassembly.
            window.commit(counter);
            ReasmResult reasm = reassembly_.addFragment(session.eui(), fragment.value(), nowMs);
            outcome.reasmStatus = reasm.status;
            switch (reasm.status) {
                case ReasmStatus::OutOfRange:
                    outcome.code = Error::FragmentIndexOutOfRange;
                    break;
                case ReasmStatus::Duplicate:
                    outcome.code = Error::DuplicateFragment;
                    break;
                case ReasmStatus::DuplicateConflict:
                    outcome.code = Error::DuplicateFragmentConflict;
                    break;
                default:
                    outcome.code = Error::Ok;
                    if (reasm.message.has_value()) {
                        outcome.message = std::move(reasm.message);
                    }
                    break;
            }
            return outcome;
        }

        case FrameType::Detach: {
            if (fsm.state() != SessionState::Attached) {
                outcome.code = Error::SessionNotAttached;
                return outcome;
            }
            ReplayWindow::Decision decision = window.peek(counter);
            if (decision != ReplayWindow::Decision::Accept) {
                outcome.code = windowError(decision);
                return outcome;
            }
            window.commit(counter);
            fsm.detach();
            reassembly_.clearEui(session.eui());
            outcome.code = Error::Ok;
            return outcome;
        }
    }

    outcome.code = Error::UnknownFrameType;
    return outcome;
}

std::size_t SecureLink::tick(std::int64_t nowMs) {
    return reassembly_.purgeExpired(nowMs);
}

} // namespace mioty
