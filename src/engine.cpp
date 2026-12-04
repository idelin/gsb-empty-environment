#include "erp6696/erp6696.hpp"

#include <algorithm>
#include <utility>

namespace erp6696 {

ErpServer::ErpServer() : config_(ServerConfig{}) {}

ErpServer::ErpServer(ServerConfig config) : config_(std::move(config)) {}

void ErpServer::register_peer(PeerCredential credential) {
  const std::string binding_key =
      credential.key_name + "@" + credential.realm;
  PeerState state;
  state.credential = std::move(credential);
  peers_[binding_key] = std::move(state);
}

void ErpServer::reset_sequence(std::string_view key_name_nai) {
  auto it = peers_.find(std::string(key_name_nai));
  if (it != peers_.end()) {
    it->second.seq_window.reset();
  }
}

std::size_t ErpServer::registered_peer_count() const { return peers_.size(); }

bool ErpServer::has_peer(std::string_view key_name_nai) const {
  return peers_.find(std::string(key_name_nai)) != peers_.end();
}

ServerProcessResult ErpServer::process(const std::uint8_t *data,
                                      std::size_t size) {
  ServerProcessResult outcome;

  ParseResult parsed = parse_packet(data, size);
  if (!parsed.ok) {
    outcome.error = parsed.error;
    outcome.detail = parsed.detail;
    return outcome;
  }
  const Packet &packet = parsed.packet;

  if (packet.code != kCodeInitiateReauth) {
    outcome.error = ErpError::UnexpectedCode;
    outcome.detail = "ErpServer processes Code 5 Initiate/Re-auth only";
    return outcome;
  }

  // Cryptosuite policy: any suite outside the local allow-list is rejected
  // before key derivation or tag processing.  This blocks downgrade to weak
  // (e.g. HMAC-SHA256-64) or unknown/disabled algorithms.
  const std::uint8_t suite_value = packet.cryptosuite;
  const bool suite_allowed =
      std::find(config_.enabled_cryptosuites.begin(),
                config_.enabled_cryptosuites.end(),
                suite_value) != config_.enabled_cryptosuites.end();
  if (!suite_allowed) {
    outcome.error = ErpError::UnsupportedCryptosuite;
    outcome.detail = "cryptosuite 0x" + to_hex(Bytes{suite_value}) +
                     " is not in the enabled allow-list";
    return outcome;
  }
  const Cryptosuite suite = static_cast<Cryptosuite>(suite_value);
  if (auth_tag_length(suite) == 0 ||
      packet.authentication_tag.size() != auth_tag_length(suite)) {
    outcome.error = ErpError::BadTagLength;
    outcome.detail = "tag length inconsistent with cryptosuite";
    return outcome;
  }

  // keyName-NAI ownership binding.
  const std::vector<Tlv> &tlvs = packet.tlvs;
  std::size_t key_name_count = 0;
  std::string nai_text;
  for (const Tlv &tlv : tlvs) {
    if (tlv.type == static_cast<std::uint8_t>(TlvType::KeyNameNai)) {
      ++key_name_count;
      nai_text.assign(reinterpret_cast<const char *>(tlv.value.data()),
                      tlv.value.size());
    }
  }
  if (key_name_count == 0) {
    outcome.error = ErpError::MissingKeyName;
    outcome.detail = "Code 5 packet must carry a keyName-NAI TLV (type 1)";
    return outcome;
  }
  if (key_name_count > 1) {
    outcome.error = ErpError::DuplicateKeyName;
    outcome.detail = "more than one keyName-NAI TLV in packet";
    return outcome;
  }

  KeyNameNai nai;
  if (!parse_key_name_nai(nai_text, nai)) {
    outcome.error = ErpError::BadKeyNameNai;
    outcome.detail = "keyName-NAI must be keyName@realm with non-empty parts";
    return outcome;
  }
  const std::string binding_key = nai.encoded();

  auto peer_it = peers_.find(binding_key);
  if (peer_it == peers_.end()) {
    // Unknown realm or a keyName/realm pair not provisioned on this AC:
    // cross-domain forged keyName-NAI is refused here.  Even if the packet was
    // signed with another domain's key, tag verification below would also fail.
    outcome.error = ErpError::UnknownPeer;
    outcome.detail = "no credential bound to keyName-NAI " + binding_key;
    return outcome;
  }
  PeerState &peer = peer_it->second;
  if (peer.credential.realm != nai.realm ||
      peer.credential.key_name != nai.key_name) {
    outcome.error = ErpError::UnknownPeer;
    outcome.detail = "keyName-NAI binding mismatch for " + binding_key;
    return outcome;
  }

  // Derive the domain-specific hierarchy for the bound realm and the exchange
  // SEQ / negotiated suite.
  ServerProcessResult success;
  success.keys = derive_key_hierarchy(peer.credential.emsk,
                                     peer.credential.realm, packet.seq, suite);
  success.key_name_nai = binding_key;
  success.seq = packet.seq;

  // Origin authentication: the tag must verify under the derived rIK.  State
  // (SEQ window) is only mutated after this succeeds so unauthenticated
  // packets cannot advance the replay watermark.
  if (!verify_authentication_tag(packet, success.keys.rik)) {
    outcome.error = ErpError::AuthTagMismatch;
    outcome.detail = "HMAC-SHA256 Authentication Tag does not match rIK for " +
                      binding_key;
    return outcome;
  }

  // Per-peer strict monotonic SEQ window: reject duplicates and rollbacks.
  switch (peer.seq_window.accept(packet.seq)) {
  case SeqWindow::Decision::Replay:
    outcome.error = ErpError::SeqReplay;
    outcome.detail = "SEQ " + std::to_string(packet.seq) +
                     " was already accepted for " + binding_key;
    return outcome;
  case SeqWindow::Decision::Rollback:
    outcome.error = ErpError::SeqRollback;
    outcome.detail = "SEQ " + std::to_string(packet.seq) +
                     " is behind watermark " +
                     std::to_string(peer.seq_window.watermark()) + " for " +
                     binding_key;
    return outcome;
  case SeqWindow::Decision::Accept:
    break;
  }

  // Build the authenticated EAP-Finish/Re-auth response (Code 6, R=0
  // success), echoing Identifier and SEQ.  The L flag requests lifetimes.
  // R (Result) bit = 0 indicates success (RFC 6696 Section 4.2).
  PacketBuilder response_builder(kCodeFinishReauth, packet.identifier, 0x00,
                                 packet.seq);
  if (config_.include_lifetimes &&
      (packet.flags & kFlagLifetime) != 0) {
    response_builder.add_lifetime_tlv(TlvType::RrkLifetime,
                                     config_.rrk_lifetime_seconds);
    response_builder.add_lifetime_tlv(TlvType::RmskLifetime,
                                       config_.rmsk_lifetime_seconds);
    success.rrk_lifetime_seconds = config_.rrk_lifetime_seconds;
    success.rmsk_lifetime_seconds = config_.rmsk_lifetime_seconds;
  }
  // The Finish/Re-auth response is always protected with the mandatory
  // HMAC-SHA256-128 suite, so its tag uses the rIK derived for suite 2.
  const Bytes response_rik =
      derive_rik(success.keys.rrk, Cryptosuite::HmacSha256_128);
  success.finish_packet =
      response_builder.build(response_rik, Cryptosuite::HmacSha256_128);
  success.accepted = true;
  success.error = ErpError::Ok;
  return success;
}

} // namespace erp6696
