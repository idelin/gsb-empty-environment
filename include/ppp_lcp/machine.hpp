#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ppp_lcp/negotiator.hpp"

namespace ppp_lcp {

// RFC 1661 section 4.2 states, in the canonical table order.
enum class LcpState : std::uint8_t {
  Initial = 0,
  Starting = 1,
  Closed = 2,
  Stopped = 3,
  Closing = 4,
  Stopping = 5,
  ReqSent = 6,
  AckRcvd = 7,
  AckSent = 8,
  Opened = 9,
};

const char* lcpStateName(LcpState state) noexcept;

enum class LcpMachineEventKind {
  StateChanged,
  LayerUp,
  LayerDown,
  LayerFinished,
  StaleIdentifier,
  DuplicateResponse,
  LoopbackSuspected,
  NegotiationFailed,
  TimeoutRetransmit,
  TimeoutExhausted,
  RequiredAuthenticationRejected,
};

struct LcpMachineEvent {
  LcpMachineEventKind kind = LcpMachineEventKind::StateChanged;
  LcpState previous = LcpState::Initial;
  LcpState state = LcpState::Initial;
  std::uint8_t identifier = 0;
  std::string message;
};

struct LcpMachineConfig {
  std::uint32_t restart_timeout_ms = 3000;
  int max_configure_transmissions = 10;
  int max_terminate_transmissions = 2;

  // RFC 1661's Opened + Configure-Request cell restarts the negotiation.
  bool restart_on_opened_config_request = true;

  // After loop_match_limit equal-magic reflections, send Terminate-Request
  // and enter Stopping instead of continuing the magic Nak dance forever.
  bool terminate_on_loopback = true;
};

struct LcpMachineStats {
  std::uint64_t packets_received = 0;
  std::uint64_t configure_requests_received = 0;
  std::uint64_t configure_acks_received = 0;
  std::uint64_t configure_naks_received = 0;
  std::uint64_t configure_rejects_received = 0;
  std::uint64_t terminate_requests_received = 0;
  std::uint64_t terminate_acks_received = 0;
  std::uint64_t echo_requests_received = 0;
  std::uint64_t echo_replies_received = 0;
  std::uint64_t code_rejects_received = 0;

  std::uint64_t configure_requests_sent = 0;
  std::uint64_t configure_acks_sent = 0;
  std::uint64_t configure_naks_sent = 0;
  std::uint64_t configure_rejects_sent = 0;
  std::uint64_t terminate_requests_sent = 0;
  std::uint64_t terminate_acks_sent = 0;
  std::uint64_t echo_replies_sent = 0;
  std::uint64_t code_rejects_sent = 0;

  std::uint64_t stale_identifiers = 0;
  std::uint64_t duplicate_responses = 0;
  std::uint64_t timeout_retransmissions = 0;
  std::uint64_t timeout_exhausted = 0;
  std::uint64_t loopback_detections = 0;
};

// Event-driven RFC 1661 LCP automaton. Time is supplied explicitly through
// advanceTime(); the class never starts a thread or performs I/O.
class LcpMachine {
 public:
  LcpMachine(LcpNegotiationConfig negotiation_config = {},
              LcpMachineConfig machine_config = {});

  void setEventCallback(
      std::function<void(const LcpMachineEvent&)> callback) {
    event_callback_ = std::move(callback);
  }

  LcpState state() const noexcept { return state_; }
  bool lowerLayerUp() const noexcept { return lower_up_; }
  bool administrativeOpen() const noexcept { return admin_open_; }
  bool timerRunning() const noexcept { return timer_kind_ != TimerKind::None; }
  std::uint64_t currentTimeMs() const noexcept { return now_ms_; }

  const LcpMachineConfig& config() const noexcept { return config_; }
  LcpNegotiator& negotiator() noexcept { return negotiator_; }
  const LcpNegotiator& negotiator() const noexcept { return negotiator_; }
  const PeerLcpParameters& peerParameters() const noexcept {
    return peer_parameters_;
  }
  const LcpMachineStats& stats() const noexcept { return stats_; }

  std::uint8_t currentRequestIdentifier() const noexcept {
    return current_request_id_;
  }
  std::uint8_t terminationIdentifier() const noexcept {
    return termination_id_;
  }

  // Administrative and lower-layer events.
  void open();
  void close();
  void lowerUp();
  void lowerDown();

  // Advances the deterministic restart timer. Expired timers generate the
  // RFC TO+ or TO- event exactly once per deadline.
  void advanceTime(std::uint64_t delta_ms);

  // Feeds a parsed LCP packet. Malformed framing/options are handled by the
  // framing/parser layer before calling this method.
  void receiveLcp(const LcpPacket& packet);

  // Maintenance packets.
  void sendEchoRequest(std::uint32_t magic = 0, ByteVector data = {});
  void sendTerminateRequest(ByteVector data = {});

  // Returns and clears all LCP packets queued for the transport.
  std::vector<LcpPacket> drainOutgoing();

 private:
  enum class TimerKind : std::uint8_t { None, Configure, Terminate };

  void emit(const LcpPacket& packet);
  void notify(LcpMachineEventKind kind, std::uint8_t identifier = 0,
              std::string message = {});
  void changeState(LcpState next, const char* reason);
  std::uint8_t allocateIdentifier();

  void armTimer(TimerKind kind);
  void stopTimer();
  void handleTimeout();

  void sendConfigureRequest(bool allocate_new_identifier);
  void startConfigurationExchange();
  void startTermination(bool administrative_close);
  void sendTerminateAck(std::uint8_t identifier, ByteVector data = {});
  void sendCodeRejectFor(const LcpPacket& rejected);

  void handleConfigRequest(const LcpPacket& packet);
  void handleConfigResponse(const LcpPacket& packet);
  void handleTerminateRequest(const LcpPacket& packet);
  void handleTerminateAck(const LcpPacket& packet);
  void handleCodeReject(const LcpPacket& packet);
  void handleEchoRequest(const LcpPacket& packet);

  LcpNegotiator negotiator_;
  LcpMachineConfig config_;
  LcpMachineStats stats_;
  std::function<void(const LcpMachineEvent&)> event_callback_;

  LcpState state_ = LcpState::Initial;
  bool admin_open_ = false;
  bool lower_up_ = false;

  std::uint8_t next_identifier_ = 1;
  std::uint8_t current_request_id_ = 0;
  std::uint8_t peer_request_id_ = 0;
  std::uint8_t termination_id_ = 0;
  bool our_request_acked_ = false;
  bool peer_request_acked_ = false;

  PeerLcpParameters peer_parameters_;
  LcpPacket pending_configure_request_;
  LcpPacket pending_terminate_request_;

  TimerKind timer_kind_ = TimerKind::None;
  int transmissions_ = 0;
  std::uint64_t now_ms_ = 0;
  std::uint64_t deadline_ms_ = 0;

  std::vector<LcpPacket> outgoing_;
};

}  // namespace ppp_lcp
