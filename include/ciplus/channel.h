#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "ciplus/apdu.h"
#include "ciplus/crypto.h"
#include "ciplus/error.h"
#include "ciplus/sac.h"

namespace ciplus::channel {

enum class State : std::uint8_t {
  closed = 0,
  opened,
  auth_exchange,
  sac_established,
  terminated
};

const char* state_name(State state) noexcept;

struct Policy {
  std::uint8_t minimum_protocol_version = 1;
  std::uint16_t required_cc_system_id_bitmask = 0;
  std::vector<std::uint8_t> sensitive_datatype_ids =
      apdu::default_sensitive_datatype_ids();
};

struct OpenContext {
  apdu::Bytes host_id;
  apdu::Bytes cicam_id;
  apdu::Bytes ks;
  apdu::Bytes akh;
  crypto::Block n_host{};
  crypto::Block n_cicam{};
  std::uint8_t local_protocol_version = 0;  // 0 means policy minimum.
  std::uint16_t local_cc_system_id_bitmask = 0;
};

struct AuthResponse {
  apdu::Bytes host_id;
  apdu::Bytes cicam_id;
  apdu::Bytes akh;
  crypto::Block n_host{};
  crypto::Block n_cicam{};
  std::uint8_t protocol_version = 0;
  std::uint16_t cc_system_id_bitmask = 0;
};

struct SessionOptions {
  // A resumed session may start above zero. Fresh sessions should use zero.
  std::uint32_t initial_transmit_counter = 0;
};

class SacSession {
 public:
  explicit SacSession(Policy policy = {}, SessionOptions options = {});
  ~SacSession();

  SacSession(const SacSession&) = delete;
  SacSession& operator=(const SacSession&) = delete;
  SacSession(SacSession&&) = delete;
  SacSession& operator=(SacSession&&) = delete;

  State state() const noexcept { return state_; }
  Error last_error() const noexcept { return last_error_; }
  std::uint8_t negotiated_protocol_version() const noexcept {
    return negotiated_protocol_version_;
  }
  std::uint32_t transmit_counter() const noexcept { return tx_counter_; }
  std::uint32_t receive_counter() const noexcept { return rx_counter_; }
  bool has_received_frame() const noexcept { return rx_has_counter_; }
  bool key_material_cleared() const noexcept;

  Status open(const OpenContext& context);
  Status begin_authentication(const AuthResponse& response);
  Status complete_authentication(const crypto::Block& proof);
  Status authentication_proof(crypto::Block& proof) const;

  // Plain content-control APDUs are accepted only after SAC establishment and
  // never when they contain URI/copy-control or content-key datatypes.
  Status send_plain(const apdu::Apdu& apdu, apdu::Bytes& wire);
  Status receive_plain(const apdu::Bytes& wire, apdu::Apdu& apdu);

  // outer_tag must be one of cc_sac_data_req/cnf or cc_sac_sync_req/cnf.
  Status send_protected(apdu::Tag outer_tag, const apdu::Apdu& inner,
                        apdu::Bytes& wire);
  Status receive_protected(const apdu::Bytes& wire, apdu::Apdu& inner);

  void abort() noexcept;

 private:
  Status fail(Error error) noexcept;
  void wipe_secrets() noexcept;
  Status require_established() const noexcept;
  Status validate_peer(const AuthResponse& response) noexcept;
  void build_transcript(const AuthResponse& response) noexcept;
  bool policy_is_valid() const noexcept;

  Policy policy_{};
  SessionOptions options_{};
  State state_ = State::closed;
  Error last_error_ = Error::none;

  apdu::Bytes host_id_;
  apdu::Bytes cicam_id_;
  apdu::Bytes ks_;
  apdu::Bytes akh_;
  crypto::Block n_host_{};
  crypto::Block n_cicam_{};
  std::uint8_t local_protocol_version_ = 0;
  std::uint16_t local_cc_system_id_bitmask_ = 0;
  std::uint8_t peer_protocol_version_ = 0;
  std::uint16_t peer_cc_system_id_bitmask_ = 0;
  std::uint8_t negotiated_protocol_version_ = 0;
  crypto::Digest256 transcript_{};
  crypto::Block handshake_proof_{};
  bool transcript_ready_ = false;

  crypto::DerivedKeys keys_{};
  bool keys_present_ = false;
  std::uint32_t tx_counter_ = 0;
  std::uint32_t rx_counter_ = 0;
  bool rx_has_counter_ = false;
};

}  // namespace ciplus::channel
