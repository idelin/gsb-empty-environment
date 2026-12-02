#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "ppp_lcp/packet.hpp"

namespace ppp_lcp {

struct LcpNegotiationConfig {
  // Values offered in the local Configure-Request.
  std::uint16_t local_mru = 1500;
  std::uint32_t local_accm = 0xFFFFFFFFu;
  std::uint32_t fixed_magic = 0;  // 0 selects a random magic.
  std::uint64_t rng_seed = 0x9E3779B97F4A7C15ULL;

  bool offer_authentication = true;
  std::uint16_t authentication_protocol = PPP_PROTOCOL_CHAP;
  ByteVector authentication_data = {0x05};  // CHAP algorithm MD5.
  bool require_authentication = false;
  std::vector<std::uint16_t> supported_authentication = {
      PPP_PROTOCOL_PAP, PPP_PROTOCOL_CHAP};
  std::uint16_t preferred_authentication = PPP_PROTOCOL_CHAP;

  // Policy applied to options in the peer's Configure-Request.
  std::uint16_t minimum_peer_mru = 64;
  std::uint16_t preferred_peer_mru = 1500;

  // A repeated identical request that has already received this many Nak
  // responses is answered with Configure-Reject on the next repetition.
  int nak_reject_limit = 2;

  // Number of equal-magic reflections required before the machine declares
  // a loopback and invokes the configured termination policy.
  int loop_match_limit = 2;

  bool loop_guard_enabled = true;
};

struct PeerLcpParameters {
  bool mru_present = false;
  std::uint16_t mru = 1500;
  bool accm_present = false;
  std::uint32_t accm = 0xFFFFFFFFu;
  bool magic_present = false;
  std::uint32_t magic = 0;
  bool authentication_present = false;
  std::uint16_t authentication_protocol = 0;
  ByteVector authentication_data;
};

struct PeerRequestDecision {
  LcpCode response_code = LcpCode::ConfigureAck;
  std::vector<LcpOption> response_options;
  PeerLcpParameters peer;
  bool loopback_suspected = false;
  bool nak_guard_converted_to_reject = false;
  int repeated_nak_count = 0;
  std::string note;
};

// Pure option negotiation policy. It does not know about LCP state timing.
class LcpNegotiator {
 public:
  explicit LcpNegotiator(LcpNegotiationConfig config = {});

  const LcpNegotiationConfig& config() const noexcept { return config_; }
  void setConfig(LcpNegotiationConfig config);

  std::uint32_t currentMagic() const noexcept { return offer_magic_; }
  void setMagic(std::uint32_t magic);
  std::uint32_t allocateMagic();

  bool mruOffered() const noexcept { return offer_mru_enabled_; }
  bool accmOffered() const noexcept { return offer_accm_enabled_; }
  bool magicOffered() const noexcept { return offer_magic_enabled_; }
  bool authenticationOffered() const noexcept {
    return offer_authentication_enabled_;
  }

  void setMruOffered(bool enabled) noexcept { offer_mru_enabled_ = enabled; }
  void setAccmOffered(bool enabled) noexcept { offer_accm_enabled_ = enabled; }
  void setMagicOffered(bool enabled) noexcept { offer_magic_enabled_ = enabled; }
  void setAuthenticationOffered(bool enabled) noexcept {
    offer_authentication_enabled_ = enabled;
  }

  std::vector<LcpOption> buildOfferOptions() const;
  PeerRequestDecision evaluatePeerRequest(const LcpPacket& request);

  // Applies values suggested by a peer Configure-Nak to the local offer.
  void applyReceivedNak(const LcpPacket& nak);

  // Removes options rejected by a peer Configure-Reject. Returns true when a
  // required authentication offer was rejected.
  bool applyReceivedReject(const LcpPacket& reject);

  std::uint64_t loopbackDetections() const noexcept {
    return loopback_detections_;
  }
  std::uint64_t receivedNakRounds() const noexcept {
    return received_nak_rounds_;
  }
  void resetGuards();

 private:
  std::uint32_t randomUint32();
  std::uint32_t differentMagic(std::uint32_t avoid);
  LcpOption preferredAuthenticationOption() const;

  LcpNegotiationConfig config_;
  std::uint32_t offer_magic_ = 0;
  std::uint64_t rng_state_;

  bool offer_mru_enabled_ = true;
  bool offer_accm_enabled_ = true;
  bool offer_magic_enabled_ = true;
  bool offer_authentication_enabled_ = true;

  ByteVector last_nak_request_fingerprint_;
  int repeated_nak_count_ = 0;
  std::uint64_t loopback_detections_ = 0;
  std::uint64_t received_nak_rounds_ = 0;
};

}  // namespace ppp_lcp
