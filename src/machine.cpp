#include "ppp_lcp/machine.hpp"

#include <algorithm>
#include <utility>

namespace ppp_lcp {

const char* lcpStateName(LcpState state) noexcept {
  switch (state) {
    case LcpState::Initial: return "Initial";
    case LcpState::Starting: return "Starting";
    case LcpState::Closed: return "Closed";
    case LcpState::Stopped: return "Stopped";
    case LcpState::Closing: return "Closing";
    case LcpState::Stopping: return "Stopping";
    case LcpState::ReqSent: return "Req-Sent";
    case LcpState::AckRcvd: return "Ack-Rcvd";
    case LcpState::AckSent: return "Ack-Sent";
    case LcpState::Opened: return "Opened";
  }
  return "Unknown";
}

LcpMachine::LcpMachine(LcpNegotiationConfig negotiation_config,
                       LcpMachineConfig machine_config)
    : negotiator_(std::move(negotiation_config)),
      config_(machine_config) {}

void LcpMachine::emit(const LcpPacket& packet) {
  outgoing_.push_back(packet);
  switch (static_cast<LcpCode>(packet.code)) {
    case LcpCode::ConfigureRequest: ++stats_.configure_requests_sent; break;
    case LcpCode::ConfigureAck: ++stats_.configure_acks_sent; break;
    case LcpCode::ConfigureNak: ++stats_.configure_naks_sent; break;
    case LcpCode::ConfigureReject: ++stats_.configure_rejects_sent; break;
    case LcpCode::TerminateRequest: ++stats_.terminate_requests_sent; break;
    case LcpCode::TerminateAck: ++stats_.terminate_acks_sent; break;
    case LcpCode::EchoReply: ++stats_.echo_replies_sent; break;
    case LcpCode::CodeReject: ++stats_.code_rejects_sent; break;
    default: break;
  }
}

void LcpMachine::notify(LcpMachineEventKind kind, std::uint8_t identifier,
                        std::string message) {
  if (!event_callback_) {
    return;
  }
  LcpMachineEvent event;
  event.kind = kind;
  event.previous = state_;
  event.state = state_;
  event.identifier = identifier;
  event.message = std::move(message);
  event_callback_(event);
}

void LcpMachine::changeState(LcpState next, const char* reason) {
  if (state_ == next) {
    return;
  }
  const LcpState previous = state_;
  state_ = next;
  if (event_callback_) {
    LcpMachineEvent event;
    event.kind = LcpMachineEventKind::StateChanged;
    event.previous = previous;
    event.state = next;
    event.message = reason != nullptr ? reason : "";
    event_callback_(event);
  }
}

std::uint8_t LcpMachine::allocateIdentifier() {
  return next_identifier_++;
}

void LcpMachine::armTimer(TimerKind kind) {
  timer_kind_ = kind;
  transmissions_ = 1;
  const std::uint32_t timeout =
      std::max<std::uint32_t>(1, config_.restart_timeout_ms);
  deadline_ms_ = now_ms_ + timeout;
}

void LcpMachine::stopTimer() {
  timer_kind_ = TimerKind::None;
  transmissions_ = 0;
  deadline_ms_ = 0;
}

void LcpMachine::handleTimeout() {
  if (timer_kind_ == TimerKind::Configure) {
    if (transmissions_ < config_.max_configure_transmissions) {
      ++transmissions_;
      emit(pending_configure_request_);
      ++stats_.timeout_retransmissions;
      notify(LcpMachineEventKind::TimeoutRetransmit, current_request_id_,
             "Configure-Request restart timer expired");
      deadline_ms_ = now_ms_ +
                     std::max<std::uint32_t>(1, config_.restart_timeout_ms);
      return;
    }

    ++stats_.timeout_exhausted;
    stopTimer();
    notify(LcpMachineEventKind::TimeoutExhausted, current_request_id_,
           "Max-Configure transmissions exhausted");
    changeState(LcpState::Stopped, "Configure restart counter expired");
    notify(LcpMachineEventKind::LayerFinished, current_request_id_,
           "This-Layer-Finished");
    return;
  }

  if (timer_kind_ == TimerKind::Terminate) {
    if (transmissions_ < config_.max_terminate_transmissions) {
      ++transmissions_;
      emit(pending_terminate_request_);
      ++stats_.timeout_retransmissions;
      notify(LcpMachineEventKind::TimeoutRetransmit, termination_id_,
             "Terminate-Request restart timer expired");
      deadline_ms_ = now_ms_ +
                     std::max<std::uint32_t>(1, config_.restart_timeout_ms);
      return;
    }

    ++stats_.timeout_exhausted;
    stopTimer();
    notify(LcpMachineEventKind::TimeoutExhausted, termination_id_,
           "Max-Terminate transmissions exhausted");
    if (state_ == LcpState::Closing) {
      changeState(LcpState::Closed, "Terminate retries exhausted");
      notify(LcpMachineEventKind::LayerFinished, termination_id_,
             "This-Layer-Finished");
    } else if (state_ == LcpState::Stopping) {
      changeState(LcpState::Stopped, "Terminate retries exhausted");
      notify(LcpMachineEventKind::LayerFinished, termination_id_,
             "This-Layer-Finished");
    }
  }
}

void LcpMachine::advanceTime(std::uint64_t delta_ms) {
  now_ms_ += delta_ms;
  while (timer_kind_ != TimerKind::None && deadline_ms_ <= now_ms_) {
    handleTimeout();
  }
}

void LcpMachine::sendConfigureRequest(bool allocate_new_identifier) {
  our_request_acked_ = false;
  if (allocate_new_identifier || current_request_id_ == 0) {
    current_request_id_ = allocateIdentifier();
  }
  pending_configure_request_ = LcpPacket::makeConfigure(
      LcpCode::ConfigureRequest, current_request_id_,
      negotiator_.buildOfferOptions());
  emit(pending_configure_request_);
  armTimer(TimerKind::Configure);
}

void LcpMachine::startConfigurationExchange() {
  stopTimer();
  current_request_id_ = 0;
  our_request_acked_ = false;
  peer_request_acked_ = false;
  peer_request_id_ = 0;
  sendConfigureRequest(true);
  changeState(LcpState::ReqSent, "Configuration exchange started");
}

void LcpMachine::startTermination(bool administrative_close) {
  stopTimer();
  termination_id_ = allocateIdentifier();
  pending_terminate_request_ =
      LcpPacket::makeControl(LcpCode::TerminateRequest, termination_id_);
  emit(pending_terminate_request_);
  armTimer(TimerKind::Terminate);
  changeState(administrative_close ? LcpState::Closing
                                  : LcpState::Stopping,
              administrative_close ? "Administrative Close"
                                   : "Local termination required");
}

void LcpMachine::sendTerminateAck(std::uint8_t identifier, ByteVector data) {
  emit(LcpPacket::makeTerminateAck(identifier, std::move(data)));
}

void LcpMachine::sendCodeRejectFor(const LcpPacket& rejected) {
  const ByteVector rejectedPacket = rejected.serialize();
  emit(LcpPacket::makeControl(LcpCode::CodeReject, rejected.identifier,
                             rejectedPacket));
}

void LcpMachine::open() {
  admin_open_ = true;
  switch (state_) {
    case LcpState::Initial:
      changeState(LcpState::Starting, "Administrative Open while lower Down");
      break;
    case LcpState::Closed:
      startConfigurationExchange();
      break;
    case LcpState::Stopped:
      startConfigurationExchange();
      break;
    case LcpState::Starting:
    case LcpState::Closing:
    case LcpState::Stopping:
    case LcpState::ReqSent:
    case LcpState::AckRcvd:
    case LcpState::AckSent:
    case LcpState::Opened:
      break;
  }
}

void LcpMachine::close() {
  admin_open_ = false;
  switch (state_) {
    case LcpState::Initial:
      break;
    case LcpState::Starting:
      stopTimer();
      changeState(LcpState::Initial, "Administrative Close before lower Up");
      notify(LcpMachineEventKind::LayerFinished);
      break;
    case LcpState::Closed:
      break;
    case LcpState::Stopped:
      stopTimer();
      changeState(LcpState::Closed, "Administrative Close");
      break;
    case LcpState::Closing:
      break;
    case LcpState::Stopping:
      changeState(LcpState::Closing, "Administrative Close switches state");
      if (timer_kind_ != TimerKind::Terminate) {
        startTermination(true);
      }
      break;
    case LcpState::ReqSent:
    case LcpState::AckRcvd:
    case LcpState::AckSent:
      startTermination(true);
      break;
    case LcpState::Opened:
      notify(LcpMachineEventKind::LayerDown);
      startTermination(true);
      break;
  }
}

void LcpMachine::lowerUp() {
  lower_up_ = true;
  switch (state_) {
    case LcpState::Initial:
      changeState(LcpState::Closed, "Lower layer Up while administratively closed");
      break;
    case LcpState::Starting:
      startConfigurationExchange();
      break;
    case LcpState::Closed:
    case LcpState::Stopped:
    case LcpState::Closing:
    case LcpState::Stopping:
    case LcpState::ReqSent:
    case LcpState::AckRcvd:
    case LcpState::AckSent:
    case LcpState::Opened:
      break;
  }
}

void LcpMachine::lowerDown() {
  lower_up_ = false;
  stopTimer();
  switch (state_) {
    case LcpState::Initial:
    case LcpState::Starting:
      break;
    case LcpState::Closed:
      changeState(LcpState::Initial, "Lower layer Down");
      break;
    case LcpState::Stopped:
      changeState(LcpState::Starting, "Lower layer Down with Open");
      break;
    case LcpState::Closing:
      changeState(LcpState::Initial, "Lower layer Down after Close");
      break;
    case LcpState::Stopping:
      changeState(LcpState::Starting, "Lower layer Down with Open");
      break;
    case LcpState::ReqSent:
    case LcpState::AckRcvd:
    case LcpState::AckSent:
      changeState(LcpState::Starting, "Lower layer Down during negotiation");
      break;
    case LcpState::Opened:
      notify(LcpMachineEventKind::LayerDown);
      changeState(LcpState::Starting, "Lower layer Down while Opened");
      break;
  }
}

void LcpMachine::sendEchoRequest(std::uint32_t magic, ByteVector data) {
  if (magic == 0) {
    magic = negotiator_.currentMagic();
  }
  ByteVector payload;
  writeBe32(payload, magic);
  payload.insert(payload.end(), data.begin(), data.end());
  emit(LcpPacket::makeControl(LcpCode::EchoRequest, allocateIdentifier(),
                              std::move(payload)));
}

void LcpMachine::sendTerminateRequest(ByteVector data) {
  (void)data;
  close();
}

std::vector<LcpPacket> LcpMachine::drainOutgoing() {
  return std::move(outgoing_);
}

void LcpMachine::handleConfigRequest(const LcpPacket& packet) {
  if (state_ == LcpState::Initial || state_ == LcpState::Starting) {
    return;
  }

  if (state_ == LcpState::Closed) {
    sendTerminateAck(packet.identifier);
    return;
  }

  if (state_ == LcpState::Closing || state_ == LcpState::Stopping) {
    return;
  }

  PeerRequestDecision decision =
      negotiator_.evaluatePeerRequest(packet);

  if (decision.loopback_suspected) {
    stats_.loopback_detections = negotiator_.loopbackDetections();
    notify(LcpMachineEventKind::LoopbackSuspected, packet.identifier,
           "Configure-Request Magic-Number matches local magic");
    const int limit = negotiator_.config().loop_match_limit;
    if (config_.terminate_on_loopback &&
        negotiator_.loopbackDetections() >= static_cast<std::uint64_t>(limit)) {
      notify(LcpMachineEventKind::NegotiationFailed, packet.identifier,
             "Confirmed link loopback; terminating LCP");
      startTermination(false);
      return;
    }
  }

  emit(LcpPacket::makeConfigure(decision.response_code, packet.identifier,
                                decision.response_options));

  if (decision.response_code == LcpCode::ConfigureAck) {
    peer_parameters_ = decision.peer;
    peer_request_id_ = packet.identifier;
    peer_request_acked_ = true;
  } else {
    peer_request_acked_ = false;
  }

  switch (state_) {
    case LcpState::ReqSent:
      if (decision.response_code == LcpCode::ConfigureAck) {
        changeState(LcpState::AckSent, "Peer Configure-Request acknowledged");
      }
      break;

    case LcpState::AckRcvd:
      if (decision.response_code == LcpCode::ConfigureAck) {
        changeState(LcpState::Opened, "Both LCP directions acknowledged");
        notify(LcpMachineEventKind::LayerUp);
      }
      break;

    case LcpState::AckSent:
      if (decision.response_code != LcpCode::ConfigureAck) {
        changeState(LcpState::ReqSent, "Negative response to peer request");
      }
      break;

    case LcpState::Opened:
      if (config_.restart_on_opened_config_request) {
        notify(LcpMachineEventKind::LayerDown);
        if (decision.response_code == LcpCode::ConfigureAck) {
          startConfigurationExchange();
          peer_request_id_ = packet.identifier;
          peer_request_acked_ = true;
          changeState(LcpState::AckSent,
                      "Peer restarted configuration while Opened");
        } else {
          startConfigurationExchange();
        }
      }
      break;

    case LcpState::Stopped:
      if (decision.response_code == LcpCode::ConfigureAck) {
        startConfigurationExchange();
        peer_request_id_ = packet.identifier;
        peer_request_acked_ = true;
        changeState(LcpState::AckSent,
                    "Peer Configure-Request restarts Stopped negotiation");
      } else {
        startConfigurationExchange();
      }
      break;

    default:
      break;
  }
}

void LcpMachine::handleConfigResponse(const LcpPacket& packet) {
  if (current_request_id_ == 0 ||
      packet.identifier != current_request_id_) {
    ++stats_.stale_identifiers;
    notify(LcpMachineEventKind::StaleIdentifier, packet.identifier,
           "Configure response does not match the outstanding Identifier");
    return;
  }

  const LcpCode code = static_cast<LcpCode>(packet.code);
  if (code == LcpCode::ConfigureAck) {
    if (our_request_acked_ ||
        (state_ != LcpState::ReqSent && state_ != LcpState::AckSent)) {
      ++stats_.duplicate_responses;
      notify(LcpMachineEventKind::DuplicateResponse, packet.identifier,
             "Duplicate or out-of-sequence Configure-Ack");
      return;
    }

    our_request_acked_ = true;
    stopTimer();
    if (state_ == LcpState::ReqSent) {
      changeState(LcpState::AckRcvd, "Local Configure-Request acknowledged");
    } else if (peer_request_acked_) {
      changeState(LcpState::Opened, "Both LCP directions acknowledged");
      notify(LcpMachineEventKind::LayerUp);
    } else {
      changeState(LcpState::AckRcvd,
                  "Local request acknowledged before peer request");
    }
    return;
  }

  if (our_request_acked_ ||
      (state_ != LcpState::ReqSent && state_ != LcpState::AckSent)) {
    ++stats_.duplicate_responses;
    notify(LcpMachineEventKind::DuplicateResponse, packet.identifier,
           "Late Configure-Nak/Reject after acknowledgment");
    return;
  }

  bool requiredAuthenticationRejected = false;
  if (code == LcpCode::ConfigureNak) {
    negotiator_.applyReceivedNak(packet);
  } else {
    requiredAuthenticationRejected =
        negotiator_.applyReceivedReject(packet);
  }

  if (requiredAuthenticationRejected) {
    notify(LcpMachineEventKind::RequiredAuthenticationRejected,
           packet.identifier,
           "Required authentication option was rejected");
    startTermination(false);
    return;
  }

  if (state_ == LcpState::ReqSent || state_ == LcpState::AckSent) {
    sendConfigureRequest(true);
  }
}

void LcpMachine::handleTerminateRequest(const LcpPacket& packet) {
  switch (state_) {
    case LcpState::Initial:
    case LcpState::Starting:
      return;

    case LcpState::Closed:
    case LcpState::Stopped:
    case LcpState::Closing:
    case LcpState::Stopping:
    case LcpState::ReqSent:
    case LcpState::AckRcvd:
    case LcpState::AckSent:
      sendTerminateAck(packet.identifier);
      break;

    case LcpState::Opened:
      notify(LcpMachineEventKind::LayerDown, packet.identifier,
             "Peer Terminate-Request while Opened");
      sendTerminateAck(packet.identifier);
      stopTimer();
      changeState(LcpState::Stopping, "Terminate-Ack sent to peer request");
      break;
  }
}

void LcpMachine::handleTerminateAck(const LcpPacket& packet) {
  if (state_ == LcpState::Closed || state_ == LcpState::Stopped) {
    return;
  }

  if (state_ == LcpState::Closing) {
    if (termination_id_ != 0 && packet.identifier != termination_id_) {
      ++stats_.stale_identifiers;
      notify(LcpMachineEventKind::StaleIdentifier, packet.identifier,
             "Terminate-Ack Identifier does not match outstanding request");
      return;
    }
    stopTimer();
    changeState(LcpState::Closed, "Terminate-Ack accepted");
    notify(LcpMachineEventKind::LayerFinished);
    return;
  }

  if (state_ == LcpState::Stopping) {
    if (termination_id_ != 0 && packet.identifier != termination_id_) {
      ++stats_.stale_identifiers;
      notify(LcpMachineEventKind::StaleIdentifier, packet.identifier,
             "Terminate-Ack Identifier does not match outstanding request");
      return;
    }
    stopTimer();
    changeState(LcpState::Stopped, "Terminate-Ack accepted");
    notify(LcpMachineEventKind::LayerFinished);
    return;
  }

  if (state_ == LcpState::Opened) {
    notify(LcpMachineEventKind::LayerDown, packet.identifier,
           "Unsolicited Terminate-Ack resynchronizes LCP");
    startConfigurationExchange();
  }
}

void LcpMachine::handleCodeReject(const LcpPacket& packet) {
  LcpPacket rejected;
  std::string error;
  if (!LcpPacket::parse(packet.data, rejected, &error)) {
    return;
  }

  const LcpCode rejectedCode = static_cast<LcpCode>(rejected.code);
  const bool catastrophic =
      rejectedCode == LcpCode::ConfigureRequest ||
      rejectedCode == LcpCode::ConfigureAck ||
      rejectedCode == LcpCode::ConfigureNak ||
      rejectedCode == LcpCode::ConfigureReject;

  if (!catastrophic) {
    return;
  }

  if (state_ == LcpState::Opened) {
    notify(LcpMachineEventKind::LayerDown, packet.identifier,
           "Catastrophic Code-Reject for a configuration packet");
    startTermination(false);
  } else if (state_ == LcpState::Closing) {
    stopTimer();
    changeState(LcpState::Closed, "Catastrophic Code-Reject while Closing");
    notify(LcpMachineEventKind::LayerFinished);
  } else if (state_ == LcpState::Stopping) {
    stopTimer();
    changeState(LcpState::Stopped, "Catastrophic Code-Reject while Stopping");
    notify(LcpMachineEventKind::LayerFinished);
  } else if (state_ != LcpState::Closed && state_ != LcpState::Stopped) {
    stopTimer();
    changeState(LcpState::Stopped, "Catastrophic Code-Reject");
    notify(LcpMachineEventKind::NegotiationFailed);
  }
}

void LcpMachine::handleEchoRequest(const LcpPacket& packet) {
  if (state_ == LcpState::Opened) {
    emit(LcpPacket::makeControl(LcpCode::EchoReply, packet.identifier,
                                packet.data));
  }
}

void LcpMachine::receiveLcp(const LcpPacket& packet) {
  ++stats_.packets_received;
  const LcpCode code = static_cast<LcpCode>(packet.code);

  switch (code) {
    case LcpCode::ConfigureRequest:
      ++stats_.configure_requests_received;
      handleConfigRequest(packet);
      break;
    case LcpCode::ConfigureAck:
      ++stats_.configure_acks_received;
      handleConfigResponse(packet);
      break;
    case LcpCode::ConfigureNak:
      ++stats_.configure_naks_received;
      handleConfigResponse(packet);
      break;
    case LcpCode::ConfigureReject:
      ++stats_.configure_rejects_received;
      handleConfigResponse(packet);
      break;
    case LcpCode::TerminateRequest:
      ++stats_.terminate_requests_received;
      handleTerminateRequest(packet);
      break;
    case LcpCode::TerminateAck:
      ++stats_.terminate_acks_received;
      handleTerminateAck(packet);
      break;
    case LcpCode::CodeReject:
      ++stats_.code_rejects_received;
      handleCodeReject(packet);
      break;
    case LcpCode::ProtocolReject:
      ++stats_.code_rejects_received;
      break;
    case LcpCode::EchoRequest:
      ++stats_.echo_requests_received;
      handleEchoRequest(packet);
      break;
    case LcpCode::EchoReply:
      ++stats_.echo_replies_received;
      break;
    case LcpCode::DiscardRequest:
      break;
  }
}

}  // namespace ppp_lcp
