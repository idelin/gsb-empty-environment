#include "ciplus/channel.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace ciplus::channel {
namespace {

template <typename T, std::size_t N>
bool all_zero(const std::array<T, N>& values) noexcept {
  for (const T value : values) {
    if (value != 0) {
      return false;
    }
  }
  return true;
}

void append_u32(std::vector<std::uint8_t>& output, std::uint32_t value) {
  output.push_back(static_cast<std::uint8_t>(value >> 24U));
  output.push_back(static_cast<std::uint8_t>(value >> 16U));
  output.push_back(static_cast<std::uint8_t>(value >> 8U));
  output.push_back(static_cast<std::uint8_t>(value));
}

void append_bytes(std::vector<std::uint8_t>& output,
                  const std::vector<std::uint8_t>& value) {
  append_u32(output, static_cast<std::uint32_t>(value.size()));
  output.insert(output.end(), value.begin(), value.end());
}

bool bytes_equal(const std::vector<std::uint8_t>& lhs,
                 const std::vector<std::uint8_t>& rhs) noexcept {
  if (lhs.size() != rhs.size()) {
    return false;
  }
  return lhs.empty() ||
         crypto::constant_time_equal(lhs.data(), rhs.data(), lhs.size());
}

bool blocks_equal(const crypto::Block& lhs, const crypto::Block& rhs) noexcept {
  return crypto::constant_time_equal(lhs.data(), rhs.data(), lhs.size());
}

bool protocol_is_valid(std::uint8_t version) noexcept {
  return version >= 1 && version <= 0x0F;
}

bool mask_covers(std::uint16_t actual, std::uint16_t required) noexcept {
  return (static_cast<std::uint16_t>(actual & required)) == required;
}

}  // namespace

const char* state_name(State state) noexcept {
  switch (state) {
    case State::closed:
      return "CLOSED";
    case State::opened:
      return "OPENED";
    case State::auth_exchange:
      return "AUTH_EXCHANGE";
    case State::sac_established:
      return "SAC_ESTABLISHED";
    case State::terminated:
      return "TERMINATED";
  }
  return "UNKNOWN";
}

SacSession::SacSession(Policy policy, SessionOptions options)
    : policy_(std::move(policy)), options_(options) {}

SacSession::~SacSession() {
  wipe_secrets();
}

bool SacSession::key_material_cleared() const noexcept {
  return !keys_present_ && ks_.empty() && akh_.empty() &&
         all_zero(n_host_) && all_zero(n_cicam_) &&
         all_zero(keys_.sek) && all_zero(keys_.sak) &&
         all_zero(handshake_proof_);
}

bool SacSession::policy_is_valid() const noexcept {
  if (!protocol_is_valid(policy_.minimum_protocol_version)) {
    return false;
  }
  if (policy_.sensitive_datatype_ids.size() >
      std::numeric_limits<std::uint8_t>::max()) {
    return false;
  }
  return true;
}

Status SacSession::fail(Error error) noexcept {
  state_ = State::terminated;
  last_error_ = error;
  wipe_secrets();
  return Status(error);
}

void SacSession::wipe_secrets() noexcept {
  crypto::secure_zero(ks_);
  crypto::secure_zero(akh_);
  crypto::secure_zero(n_host_);
  crypto::secure_zero(n_cicam_);
  crypto::secure_zero(keys_.sek);
  crypto::secure_zero(keys_.sak);
  crypto::secure_zero(transcript_);
  crypto::secure_zero(handshake_proof_);
  keys_present_ = false;
  transcript_ready_ = false;
  ks_.clear();
  akh_.clear();
  tx_counter_ = 0;
  rx_counter_ = 0;
  rx_has_counter_ = false;
}

Status SacSession::require_established() const noexcept {
  if (state_ != State::sac_established) {
    return Status(Error::invalid_state);
  }
  return Status::ok();
}

Status SacSession::open(const OpenContext& context) {
  if (state_ != State::closed) {
    return fail(Error::invalid_state);
  }
  if (!policy_is_valid()) {
    return fail(Error::invalid_config);
  }
  if (context.host_id.empty() || context.cicam_id.empty() ||
      context.ks.size() != 16 || context.akh.empty()) {
    return fail(Error::invalid_config);
  }
  const std::uint8_t local_protocol =
      context.local_protocol_version == 0
          ? policy_.minimum_protocol_version
          : context.local_protocol_version;
  if (!protocol_is_valid(local_protocol) ||
      local_protocol < policy_.minimum_protocol_version) {
    return fail(Error::invalid_config);
  }
  if (all_zero(context.n_host) || all_zero(context.n_cicam)) {
    return fail(Error::invalid_config);
  }

  host_id_ = context.host_id;
  cicam_id_ = context.cicam_id;
  ks_ = context.ks;
  akh_ = context.akh;
  n_host_ = context.n_host;
  n_cicam_ = context.n_cicam;
  local_protocol_version_ = local_protocol;
  local_cc_system_id_bitmask_ = context.local_cc_system_id_bitmask;
  state_ = State::opened;
  last_error_ = Error::none;
  return Status::ok();
}

Status SacSession::validate_peer(const AuthResponse& response) noexcept {
  if (!bytes_equal(response.host_id, host_id_) ||
      !bytes_equal(response.cicam_id, cicam_id_)) {
    return fail(Error::identity_mismatch);
  }
  if (!bytes_equal(response.akh, akh_)) {
    return fail(Error::akh_mismatch);
  }
  if (!blocks_equal(response.n_host, n_host_) ||
      !blocks_equal(response.n_cicam, n_cicam_)) {
    return fail(Error::nonce_mismatch);
  }
  if (!protocol_is_valid(response.protocol_version) ||
      response.protocol_version < policy_.minimum_protocol_version ||
      !mask_covers(response.cc_system_id_bitmask,
                   policy_.required_cc_system_id_bitmask)) {
    return fail(Error::protocol_downgrade);
  }
  return Status::ok();
}

Status SacSession::begin_authentication(const AuthResponse& response) {
  if (state_ != State::opened) {
    return fail(Error::invalid_state);
  }
  Status status = validate_peer(response);
  if (!status) {
    return status;
  }

  peer_protocol_version_ = response.protocol_version;
  peer_cc_system_id_bitmask_ = response.cc_system_id_bitmask;
  build_transcript(response);
  crypto::Block ks_key{};
  std::copy(ks_.begin(), ks_.end(), ks_key.begin());
  handshake_proof_ = crypto::aes128_cmac(
      ks_key, transcript_.data(), transcript_.size());
  crypto::secure_zero(ks_key);
  transcript_ready_ = true;
  state_ = State::auth_exchange;
  return Status::ok();
}

void SacSession::build_transcript(const AuthResponse& response) noexcept {
  static constexpr char kDomain[] = "CIPLUS-SAC-AUTH-v1";
  std::vector<std::uint8_t> material;
  material.reserve(128 + host_id_.size() + cicam_id_.size() + akh_.size());
  material.insert(material.end(), kDomain, kDomain + sizeof(kDomain) - 1);
  append_bytes(material, host_id_);
  append_bytes(material, cicam_id_);
  append_bytes(material, akh_);
  append_bytes(material,
               std::vector<std::uint8_t>(n_host_.begin(), n_host_.end()));
  append_bytes(material,
               std::vector<std::uint8_t>(n_cicam_.begin(), n_cicam_.end()));
  material.push_back(response.protocol_version);
  material.push_back(
      static_cast<std::uint8_t>(response.cc_system_id_bitmask >> 8U));
  material.push_back(
      static_cast<std::uint8_t>(response.cc_system_id_bitmask & 0xFFU));
  transcript_ = crypto::sha256(material.data(), material.size());
  crypto::secure_zero(material);
}

Status SacSession::authentication_proof(crypto::Block& proof) const {
  proof = {};
  if (!transcript_ready_ || state_ == State::terminated) {
    return Status(Error::invalid_state);
  }
  proof = handshake_proof_;
  return Status::ok();
}

Status SacSession::complete_authentication(const crypto::Block& proof) {
  if (state_ != State::auth_exchange || !transcript_ready_) {
    return fail(Error::invalid_state);
  }
  if (!crypto::constant_time_equal(proof.data(), handshake_proof_.data(),
                                   proof.size())) {
    return fail(Error::handshake_proof_invalid);
  }

  crypto::DerivedKeys derived;
  Status status =
      sac::derive_keys(ks_, akh_, n_host_, n_cicam_, derived);
  if (!status) {
    return fail(Error::crypto_failure);
  }

  keys_ = derived;
  keys_present_ = true;
  crypto::secure_zero(derived.sek);
  crypto::secure_zero(derived.sak);

  crypto::secure_zero(ks_);
  crypto::secure_zero(akh_);
  crypto::secure_zero(n_host_);
  crypto::secure_zero(n_cicam_);
  ks_.clear();
  akh_.clear();

  negotiated_protocol_version_ =
      std::min(local_protocol_version_, peer_protocol_version_);
  tx_counter_ = options_.initial_transmit_counter;
  rx_counter_ = 0;
  rx_has_counter_ = false;
  state_ = State::sac_established;
  return Status::ok();
}

Status SacSession::send_plain(const apdu::Apdu& value, apdu::Bytes& wire) {
  wire.clear();
  Status status = require_established();
  if (!status) {
    return fail(status.code);
  }
  if (!apdu::is_plain_content_tag(value.tag)) {
    return fail(Error::content_policy_violation);
  }
  if (apdu::contains_sensitive_datatype(value,
                                       policy_.sensitive_datatype_ids)) {
    return fail(Error::sensitive_plaintext);
  }

  apdu::Bytes encoded;
  status = apdu::encode_apdu(value, encoded);
  if (!status) {
    return status;
  }
  wire.swap(encoded);
  return Status::ok();
}

Status SacSession::receive_plain(const apdu::Bytes& wire, apdu::Apdu& value) {
  value = {};
  Status status = require_established();
  if (!status) {
    return fail(status.code);
  }
  apdu::Apdu parsed;
  status = apdu::decode_apdu(wire, parsed);
  if (!status) {
    return fail(Error::invalid_sac_frame);
  }
  if (!apdu::is_plain_content_tag(parsed.tag)) {
    return fail(Error::content_policy_violation);
  }
  if (apdu::contains_sensitive_datatype(parsed,
                                       policy_.sensitive_datatype_ids)) {
    return fail(Error::sensitive_plaintext);
  }
  value = std::move(parsed);
  return Status::ok();
}

Status SacSession::send_protected(apdu::Tag outer_tag,
                                  const apdu::Apdu& inner,
                                  apdu::Bytes& wire) {
  wire.clear();
  Status status = require_established();
  if (!status) {
    return fail(status.code);
  }
  if (!apdu::is_sac_tag(outer_tag)) {
    return fail(Error::content_policy_violation);
  }
  if (tx_counter_ == std::numeric_limits<std::uint32_t>::max()) {
    return fail(Error::counter_exhausted);
  }

  apdu::Bytes inner_wire;
  status = apdu::encode_apdu(inner, inner_wire);
  if (!status) {
    return status;
  }

  apdu::Bytes frame;
  status = sac::seal_frame(keys_, tx_counter_,
                           negotiated_protocol_version_, inner_wire,
                           frame);
  crypto::secure_zero(inner_wire);
  if (!status) {
    return fail(Error::crypto_failure);
  }
  if (frame.size() > std::numeric_limits<std::uint16_t>::max()) {
    crypto::secure_zero(frame);
    return Status(Error::length_overflow);
  }

  apdu::Apdu outer;
  outer.tag = outer_tag;
  outer.datatypes.push_back(
      apdu::Datatype{static_cast<std::uint8_t>(apdu::DatatypeId::sac_frame),
                     std::move(frame)});
  apdu::Bytes encoded;
  status = apdu::encode_apdu(outer, encoded);
  if (!status) {
    return status;
  }

  wire.swap(encoded);
  ++tx_counter_;
  return Status::ok();
}

Status SacSession::receive_protected(const apdu::Bytes& wire,
                                     apdu::Apdu& inner) {
  inner = {};
  Status status = require_established();
  if (!status) {
    return fail(status.code);
  }

  apdu::Apdu outer;
  status = apdu::decode_apdu(wire, outer);
  if (!status || !apdu::is_sac_tag(outer.tag) ||
      outer.datatypes.size() != 1 ||
      outer.datatypes[0].id !=
          static_cast<std::uint8_t>(apdu::DatatypeId::sac_frame)) {
    return fail(Error::invalid_sac_frame);
  }

  std::uint32_t counter = 0;
  std::uint8_t frame_protocol = 0;
  apdu::Bytes protected_payload;
  status = sac::open_frame(
      keys_, outer.datatypes[0].value, negotiated_protocol_version_, counter,
      frame_protocol, protected_payload);
  if (!status) {
    return fail(status.code);
  }
  if (frame_protocol != negotiated_protocol_version_) {
    crypto::secure_zero(protected_payload);
    return fail(Error::protocol_downgrade);
  }
  if (rx_has_counter_ && counter <= rx_counter_) {
    crypto::secure_zero(protected_payload);
    return fail(Error::counter_replay);
  }

  apdu::Apdu parsed;
  status = apdu::decode_apdu(protected_payload, parsed);
  crypto::secure_zero(protected_payload);
  if (!status) {
    return fail(Error::invalid_sac_frame);
  }
  if (!apdu::is_plain_content_tag(parsed.tag)) {
    return fail(Error::content_policy_violation);
  }

  rx_counter_ = counter;
  rx_has_counter_ = true;
  inner = std::move(parsed);
  return Status::ok();
}

void SacSession::abort() noexcept {
  if (state_ != State::terminated) {
    state_ = State::terminated;
  }
  wipe_secrets();
}

}  // namespace ciplus::channel
