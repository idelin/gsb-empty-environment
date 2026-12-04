// SPDX-License-Identifier: MIT
//
// Stateful Zigbee NWK/APS audit engine:
//   * per-IEEE independent NWK and APS 32-bit Frame Counter high-water marks
//   * replay rejection (FC <= last accepted), 0xFFFFFFFF saturation lock
//   * Security Level policy floor and effective-level nonce normalization
//   * IEEE identity binding against registered 16-bit NWK addresses and
//     NWK<->APS sender consistency (Extended Nonce spoofing defense)
//   * active Network Key Sequence enforcement
//   * Trust Center link key state: default ZigBeeAlliance09 bootstrap key
//     is blocked for a peer after its unique link key negotiation

#include "zigbee_audit/zigbee_audit.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace zigbee_audit {

namespace {

std::string level_text(std::uint8_t level) {
  return std::to_string(static_cast<unsigned>(level));
}

void fail_report(AuditReport& report, Layer layer, Status status,
                 const std::string& detail = {}) {
  report.status = status;
  report.failed_layer = layer;
  report.detail = detail.empty()
                      ? std::string(status_description(status))
                      : std::string(status_description(status)) + ": " + detail;
}

} // namespace

AuditEngine::AuditEngine(AesProvider aes, AuditPolicy policy)
    : aes_(aes), policy_(policy) {}

void AuditEngine::set_aes_provider(AesProvider aes) noexcept { aes_ = aes; }

const AuditPolicy& AuditEngine::policy() const noexcept { return policy_; }

void AuditEngine::register_device(const Ieee64& ieee, std::uint16_t nwk_address) {
  DeviceState& device = get_or_create_device(ieee);
  device.nwk_address = nwk_address;
  device.nwk_address_bound = true;
}

bool AuditEngine::has_device(const Ieee64& ieee) const {
  return find_device(ieee) != nullptr;
}

bool AuditEngine::has_nwk_address(std::uint16_t nwk_address) const {
  return find_device_by_nwk(nwk_address) != nullptr;
}

void AuditEngine::add_network_key(std::uint8_t key_sequence, const Key128& key) {
  for (auto& entry : network_keys_) {
    if (entry.first == key_sequence) {
      entry.second = key;
      return;
    }
  }
  network_keys_.emplace_back(key_sequence, key);
}

void AuditEngine::set_active_network_key_sequence(std::uint8_t key_sequence) {
  active_nwk_key_seq_ = key_sequence;
}

std::uint8_t AuditEngine::active_network_key_sequence() const noexcept {
  return active_nwk_key_seq_;
}

bool AuditEngine::has_network_key(std::uint8_t key_sequence) const {
  return find_network_key(key_sequence) != nullptr;
}

void AuditEngine::set_default_tc_link_key(const Key128& key) {
  default_tc_link_key_ = key;
}

const Key128& AuditEngine::default_tc_link_key() const noexcept {
  return default_tc_link_key_;
}

void AuditEngine::complete_link_key_negotiation(const Ieee64& peer_ieee,
                                               const Key128& unique_link_key,
                                               std::uint16_t nwk_address) {
  DeviceState& device = get_or_create_device(peer_ieee);
  device.unique_tc_link_key = unique_link_key;
  device.unique_link_key_negotiated = true;
  if (nwk_address != 0xFFFFu) {
    device.nwk_address = nwk_address;
    device.nwk_address_bound = true;
  }
}

bool AuditEngine::link_key_negotiated(const Ieee64& peer_ieee) const {
  const DeviceState* device = find_device(peer_ieee);
  return device != nullptr && device->unique_link_key_negotiated;
}

void AuditEngine::set_default_tc_key_blocked_globally(bool blocked) noexcept {
  default_tc_blocked_global_ = blocked;
}

bool AuditEngine::default_tc_key_blocked_globally() const noexcept {
  return default_tc_blocked_global_;
}

bool AuditEngine::nwk_has_counter(const Ieee64& ieee) const {
  const DeviceState* device = find_device(ieee);
  return device != nullptr && device->nwk.seen;
}

std::uint32_t AuditEngine::nwk_high_water(const Ieee64& ieee) const {
  const DeviceState* device = find_device(ieee);
  return device == nullptr ? 0 : device->nwk.high_water;
}

bool AuditEngine::nwk_locked(const Ieee64& ieee) const {
  const DeviceState* device = find_device(ieee);
  return device != nullptr && device->nwk.saturated_locked;
}

bool AuditEngine::aps_has_counter(const Ieee64& ieee) const {
  const DeviceState* device = find_device(ieee);
  return device != nullptr && device->aps.seen;
}

std::uint32_t AuditEngine::aps_high_water(const Ieee64& ieee) const {
  const DeviceState* device = find_device(ieee);
  return device == nullptr ? 0 : device->aps.high_water;
}

bool AuditEngine::aps_locked(const Ieee64& ieee) const {
  const DeviceState* device = find_device(ieee);
  return device != nullptr && device->aps.saturated_locked;
}

std::size_t AuditEngine::device_count() const { return devices_.size(); }

void AuditEngine::reset_counter_state() {
  for (DeviceState& device : devices_) {
    device.nwk = LayerCounterState{};
    device.aps = LayerCounterState{};
  }
}

AuditEngine::DeviceState* AuditEngine::find_device(const Ieee64& ieee) {
  for (DeviceState& device : devices_) {
    if (device.ieee == ieee) return &device;
  }
  return nullptr;
}

const AuditEngine::DeviceState* AuditEngine::find_device(const Ieee64& ieee) const {
  for (const DeviceState& device : devices_) {
    if (device.ieee == ieee) return &device;
  }
  return nullptr;
}

AuditEngine::DeviceState& AuditEngine::get_or_create_device(const Ieee64& ieee) {
  if (DeviceState* existing = find_device(ieee)) return *existing;
  DeviceState device;
  device.ieee = ieee;
  devices_.push_back(device);
  return devices_.back();
}

AuditEngine::DeviceState* AuditEngine::find_device_by_nwk(
    std::uint16_t nwk_address) {
  for (DeviceState& device : devices_) {
    if (device.nwk_address_bound && device.nwk_address == nwk_address) {
      return &device;
    }
  }
  return nullptr;
}

const AuditEngine::DeviceState* AuditEngine::find_device_by_nwk(
    std::uint16_t nwk_address) const {
  for (const DeviceState& device : devices_) {
    if (device.nwk_address_bound && device.nwk_address == nwk_address) {
      return &device;
    }
  }
  return nullptr;
}

const Key128* AuditEngine::find_network_key(std::uint8_t key_sequence) const {
  for (const auto& entry : network_keys_) {
    if (entry.first == key_sequence) return &entry.second;
  }
  return nullptr;
}

AuditReport AuditEngine::audit(const std::vector<std::uint8_t>& frame) {
  return audit(frame.data(), frame.size());
}

AuditReport AuditEngine::audit(const std::uint8_t* frame, std::size_t length) {
  AuditReport report;
  if (!aes_.valid()) {
    fail_report(report, Layer::Nwk, Status::AesProviderMissing);
    return report;
  }
  if (frame == nullptr || length == 0) {
    fail_report(report, Layer::Nwk, Status::InvalidArgument);
    return report;
  }

  NwkHeaderView nwk;
  const Status parse_status =
      parse_nwk_header(frame, length, nwk, policy_.ksn_rule);
  report.nwk_header = nwk;
  if (parse_status != Status::Ok) {
    fail_report(report, Layer::Nwk, parse_status);
    return report;
  }

  DeviceState* device = nullptr;
  const Status nwk_status =
      verify_nwk_layer(frame, length, nwk, report, device);
  if (nwk_status != Status::Ok) {
    report.status = nwk_status;
    return report;
  }

  // Unsecured NWK frame: no NWK crypto boundary; still decode the inner APS
  // header for telemetry. Policy::require_nwk_security rejects earlier.
  if (!nwk.security_enabled) {
    ApsHeaderView aps;
    const Status aps_parse = parse_aps_header(
        frame + nwk.payload_offset, length - nwk.payload_offset, aps,
        policy_.ksn_rule);
    if (aps_parse == Status::Ok) {
      report.aps_header = aps;
      report.aps_secured = aps.security_enabled;
      if (!aps.security_enabled) {
        report.aps_plaintext.assign(
            frame + nwk.payload_offset + aps.payload_offset,
            frame + length);
      }
    }
    report.status = Status::Ok;
    report.detail = "unsecured NWK frame accepted (policy allows)";
    return report;
  }

  // NWK verification succeeded: report.nwk_plaintext is the inner APS frame.
  const std::vector<std::uint8_t>& aps_frame = report.nwk_plaintext;
  ApsHeaderView aps;
  const Status aps_parse = parse_aps_header(
      aps_frame.data(), aps_frame.size(), aps, policy_.ksn_rule);
  if (aps_parse != Status::Ok) {
    fail_report(report, Layer::Aps, Status::ApsParseError,
                std::string(status_description(aps_parse)));
    return report;
  }
  report.aps_header = aps;
  report.aps_secured = aps.security_enabled;

  if (!aps.security_enabled) {
    report.aps_plaintext.assign(aps_frame.begin() + aps.payload_offset,
                                aps_frame.end());
    report.status = Status::Ok;
    report.detail = "NWK boundary verified; inner APS frame is unsecured";
    return report;
  }

  const Status aps_status =
      verify_aps_layer(aps_frame.data(), aps_frame.size(),
                       report.sender_ieee, report, *device);
  if (aps_status != Status::Ok) {
    report.status = aps_status;
    return report;
  }

  report.status = Status::Ok;
  report.detail = "dual-layer NWK+APS CCM* verification passed";
  return report;
}

Status AuditEngine::verify_nwk_layer(
    const std::uint8_t* frame, std::size_t length,
    const NwkHeaderView& nwk, AuditReport& report, DeviceState*& device_out) {
  device_out = nullptr;
  report.nwk_secured = nwk.security_enabled;
  const AuxHeader& aux = nwk.aux;
  report.nwk_frame_counter = aux.frame_counter;
  report.nwk_key_sequence_present = aux.has_key_sequence;
  report.nwk_key_sequence = aux.key_sequence;

  // --- Security Level policy floor (downgrade defense) ---------------------
  if (mic_length_for_level(aux.security_level) < 0) {
    fail_report(report, Layer::Nwk, Status::UnsupportedSecurityLevel,
                "Security Level value " + level_text(aux.security_level) +
                    " is reserved");
    return Status::UnsupportedSecurityLevel;
  }
  if (aux.security_level < policy_.min_nwk_level) {
    fail_report(report, Layer::Nwk, Status::SecurityLevelDowngrade,
                "wire level " + level_text(aux.security_level) +
                    " < policy floor " + level_text(policy_.min_nwk_level));
    return Status::SecurityLevelDowngrade;
  }

  // --- Sender identity binding (Extended Nonce address spoof defense) -------
  Ieee64 sender{};
  DeviceState* device = nullptr;
  if (aux.has_ieee) {
    sender = aux.ieee;
    DeviceState* by_ieee = find_device(sender);
    DeviceState* by_nwk = find_device_by_nwk(nwk.source_address);
    if (by_nwk != nullptr && by_nwk->ieee != sender) {
      fail_report(report, Layer::Nwk, Status::SenderIdentityMismatch,
                  "NWK 16-bit source 0x" +
                      [&] { char buf[8]; std::snprintf(buf, sizeof(buf), "%04X",
                                                       nwk.source_address); return std::string(buf); }() +
                      " is registered to IEEE " +
                      ieee_to_string(by_nwk->ieee) + " but Aux Header claims " +
                      ieee_to_string(sender));
      return Status::SenderIdentityMismatch;
    }
    if (by_ieee != nullptr && by_ieee->nwk_address_bound &&
        by_ieee->nwk_address != nwk.source_address) {
      fail_report(report, Layer::Nwk, Status::SenderIdentityMismatch,
                  "IEEE " + ieee_to_string(sender) +
                      " is bound to NWK address 0x" +
                      [&] { char buf[8]; std::snprintf(buf, sizeof(buf), "%04X",
                                                       by_ieee->nwk_address); return std::string(buf); }() +
                      " but frame source is 0x" +
                      [&] { char buf[8]; std::snprintf(buf, sizeof(buf), "%04X",
                                                       nwk.source_address); return std::string(buf); }());
      return Status::SenderIdentityMismatch;
    }
    if (by_ieee == nullptr) {
      if (!policy_.allow_unknown_senders) {
        fail_report(report, Layer::Nwk, Status::UnknownSender,
                    "IEEE " + ieee_to_string(sender) + " is not registered");
        return Status::UnknownSender;
      }
      device = &get_or_create_device(sender);
      if (!device->nwk_address_bound) {
        device->nwk_address = nwk.source_address;
        device->nwk_address_bound = true;
      }
    } else {
      device = by_ieee;
      if (!device->nwk_address_bound) {
        device->nwk_address = nwk.source_address;
        device->nwk_address_bound = true;
      }
    }
  } else {
    DeviceState* by_nwk = find_device_by_nwk(nwk.source_address);
    if (by_nwk == nullptr) {
      fail_report(report, Layer::Nwk, Status::UnknownSender,
                  "Extended Nonce absent and NWK source 0x" +
                      [&] { char buf[8]; std::snprintf(buf, sizeof(buf), "%04X",
                                                       nwk.source_address); return std::string(buf); }() +
                      " has no IEEE binding");
      return Status::UnknownSender;
    }
    sender = by_nwk->ieee;
    device = by_nwk;
  }
  report.sender_ieee = sender;
  device_out = device;

  // --- Counter replay / saturation arbitration -----------------------------
  LayerCounterState& counter = device->nwk;
  if (policy_.lock_counter_on_saturation && counter.saturated_locked) {
    report.saturation_locked = true;
    fail_report(report, Layer::Nwk, Status::CounterSaturatedLocked,
                "NWK counter for " + ieee_to_string(sender) +
                    " is locked after 0xFFFFFFFF saturation");
    return Status::CounterSaturatedLocked;
  }
  if (counter.seen && aux.frame_counter <= counter.high_water) {
    fail_report(report, Layer::Nwk, Status::ReplayFrameCounter,
                "NWK FC " + std::to_string(aux.frame_counter) +
                    " <= high-water " + std::to_string(counter.high_water) +
                    " for " + ieee_to_string(sender));
    return Status::ReplayFrameCounter;
  }

  // --- Network key / Key Sequence Number selection -------------------------
  const Key128* key = nullptr;
  if (static_cast<KeyIdentifier>(aux.key_identifier) !=
      KeyIdentifier::NetworkKey) {
    fail_report(report, Layer::Nwk, Status::UnsupportedKeyIdentifier,
                "NWK Aux Key Identifier must be NetworkKey (0x01), got 0x" +
                    [&] { char buf[4]; std::snprintf(buf, sizeof(buf), "%02X",
                                                    aux.key_identifier); return std::string(buf); }());
    return Status::UnsupportedKeyIdentifier;
  }
  if (aux.has_key_sequence) {
    key = find_network_key(aux.key_sequence);
    if (key == nullptr) {
      fail_report(report, Layer::Nwk, Status::UnknownKeySequence,
                  "no NWK network key provisioned for sequence " +
                      std::to_string(aux.key_sequence));
      return Status::UnknownKeySequence;
    }
    if (policy_.enforce_active_nwk_key_sequence &&
        aux.key_sequence != active_nwk_key_seq_) {
      fail_report(report, Layer::Nwk, Status::StaleKeySequence,
                  "frame KSN " + std::to_string(aux.key_sequence) +
                      " != active network key sequence " +
                      std::to_string(active_nwk_key_seq_));
      return Status::StaleKeySequence;
    }
  } else {
    key = find_network_key(active_nwk_key_seq_);
    if (key == nullptr) {
      fail_report(report, Layer::Nwk, Status::UnknownKeySequence,
                  "active network key sequence " +
                      std::to_string(active_nwk_key_seq_) + " has no key");
      return Status::UnknownKeySequence;
    }
  }

  // --- AES-CCM* verification ----------------------------------------------
  const int mic_len = mic_length_for_level(aux.security_level);
  const std::size_t sealed_offset = nwk.payload_offset;
  const std::uint8_t* sealed = frame + sealed_offset;
  const std::size_t sealed_length = length - sealed_offset;
  if (sealed_length < static_cast<std::size_t>(mic_len)) {
    fail_report(report, Layer::Nwk, Status::TruncatedFrame,
                "NWK protected region shorter than MIC");
    return Status::TruncatedFrame;
  }

  std::vector<std::uint8_t> plaintext(sealed_length -
                                      static_cast<std::size_t>(mic_len));
  CcmParams params{};
  params.aes = &aes_;
  params.key = key->data();
  params.security_control = aux.security_control;
  params.nonce_security_control = apply_effective_level(
      aux.security_control, policy_.effective_nwk_level);
  params.ieee = sender.data();
  params.frame_counter = aux.frame_counter;
  params.aad = frame;
  params.aad_length = aux.end_offset; // NWK header + Auxiliary Header
  params.input = sealed;
  params.input_length = sealed_length;
  params.output = plaintext.data();
  params.output_capacity = plaintext.size();

  std::size_t plain_length = 0;
  const Status crypto_status = ccm_star_open(params, &plain_length);
  if (crypto_status != Status::Ok) {
    fail_report(report, Layer::Nwk, crypto_status,
                std::string("NWK CCM* open: ") + status_description(crypto_status));
    return crypto_status;
  }

  report.nwk_plaintext.assign(plaintext.begin(),
                              plaintext.begin() + plain_length);

  // Commit replay state only after cryptographic success.
  counter.seen = true;
  counter.high_water = aux.frame_counter;
  ++counter.accepted_frames;
  report.nwk_counter_committed = true;
  if (aux.frame_counter == kFrameCounterMax &&
      policy_.lock_counter_on_saturation) {
    counter.saturated_locked = true;
    report.saturation_locked = true;
  }
  return Status::Ok;
}

Status AuditEngine::verify_aps_layer(const std::uint8_t* aps_frame,
                                     std::size_t aps_length,
                                     const Ieee64& nwk_sender,
                                     AuditReport& report,
                                     DeviceState& device) {
  const ApsHeaderView& aps = report.aps_header;
  const AuxHeader& aux = aps.aux;
  report.aps_frame_counter = aux.frame_counter;
  report.aps_key_identifier = aux.key_identifier;
  report.aps_secured = true;

  if (mic_length_for_level(aux.security_level) < 0) {
    fail_report(report, Layer::Aps, Status::UnsupportedSecurityLevel,
                "APS Security Level value " + level_text(aux.security_level) +
                    " is reserved");
    return Status::UnsupportedSecurityLevel;
  }
  if (aux.security_level < policy_.min_aps_level) {
    fail_report(report, Layer::Aps, Status::SecurityLevelDowngrade,
                "APS wire level " + level_text(aux.security_level) +
                    " < policy floor " + level_text(policy_.min_aps_level));
    return Status::SecurityLevelDowngrade;
  }

  // APS Extended Nonce identity must equal the NWK-authenticated sender.
  const Ieee64 aps_sender = aux.has_ieee ? aux.ieee : nwk_sender;
  if (aux.has_ieee && aux.ieee != nwk_sender) {
    fail_report(report, Layer::Aps, Status::ApsSourceAddressMismatch,
                "APS Aux Header IEEE " + ieee_to_string(aux.ieee) +
                    " != NWK sender " + ieee_to_string(nwk_sender));
    return Status::ApsSourceAddressMismatch;
  }

  LayerCounterState& counter = device.aps;
  if (policy_.lock_counter_on_saturation && counter.saturated_locked) {
    report.saturation_locked = true;
    fail_report(report, Layer::Aps, Status::CounterSaturatedLocked,
                "APS counter for " + ieee_to_string(aps_sender) +
                    " is locked after 0xFFFFFFFF saturation");
    return Status::CounterSaturatedLocked;
  }
  if (counter.seen && aux.frame_counter <= counter.high_water) {
    fail_report(report, Layer::Aps, Status::ReplayFrameCounter,
                "APS FC " + std::to_string(aux.frame_counter) +
                    " <= high-water " + std::to_string(counter.high_water) +
                    " for " + ieee_to_string(aps_sender));
    return Status::ReplayFrameCounter;
  }

  const int mic_len = mic_length_for_level(aux.security_level);
  const std::size_t sealed_offset = aps.payload_offset;
  const std::uint8_t* sealed = aps_frame + sealed_offset;
  const std::size_t sealed_length = aps_length - sealed_offset;
  if (sealed_length < static_cast<std::size_t>(mic_len)) {
    fail_report(report, Layer::Aps, Status::TruncatedFrame,
                "APS protected region shorter than MIC");
    return Status::TruncatedFrame;
  }

  const std::uint8_t nonce_sec = apply_effective_level(
      aux.security_control, policy_.effective_aps_level);

  auto attempt_open = [&](const Key128& key,
                          std::vector<std::uint8_t>& output) -> Status {
    output.assign(sealed_length - static_cast<std::size_t>(mic_len), 0);
    CcmParams params{};
    params.aes = &aes_;
    params.key = key.data();
    params.security_control = aux.security_control;
    params.nonce_security_control = nonce_sec;
    params.ieee = aps_sender.data();
    params.frame_counter = aux.frame_counter;
    params.aad = aps_frame;
    params.aad_length = aux.end_offset; // APS header + APS Auxiliary Header
    params.input = sealed;
    params.input_length = sealed_length;
    params.output = output.data();
    params.output_capacity = output.size();
    std::size_t plain_length = 0;
    return ccm_star_open(params, &plain_length);
  };

  std::vector<std::uint8_t> plaintext;

  if (static_cast<KeyIdentifier>(aux.key_identifier) ==
      KeyIdentifier::NetworkKey) {
    // APS frames may also be secured with the network key + KSN.
    const Key128* key = nullptr;
    if (aux.has_key_sequence) {
      key = find_network_key(aux.key_sequence);
      if (key == nullptr) {
        fail_report(report, Layer::Aps, Status::UnknownKeySequence,
                    "APS network key sequence " +
                        std::to_string(aux.key_sequence) + " unknown");
        return Status::UnknownKeySequence;
      }
      if (policy_.enforce_active_nwk_key_sequence &&
          aux.key_sequence != active_nwk_key_seq_) {
        fail_report(report, Layer::Aps, Status::StaleKeySequence,
                    "APS KSN " + std::to_string(aux.key_sequence) +
                        " != active sequence " +
                        std::to_string(active_nwk_key_seq_));
        return Status::StaleKeySequence;
      }
    } else {
      key = find_network_key(active_nwk_key_seq_);
      if (key == nullptr) {
        fail_report(report, Layer::Aps, Status::UnknownKeySequence,
                    "APS active network key missing");
        return Status::UnknownKeySequence;
      }
    }
    const Status crypto_status = attempt_open(*key, plaintext);
    if (crypto_status != Status::Ok) {
      fail_report(report, Layer::Aps, crypto_status,
                  std::string("APS CCM* open: ") +
                      status_description(crypto_status));
      return crypto_status;
    }
  } else if (static_cast<KeyIdentifier>(aux.key_identifier) ==
             KeyIdentifier::TrustCenterLinkKey) {
    const bool default_effectively_blocked =
        default_tc_blocked_global_ ||
        (policy_.block_default_tc_key_after_negotiation &&
         device.unique_link_key_negotiated);

    auto commit_aps = [&](const std::vector<std::uint8_t>& recovered) {
      report.aps_plaintext = recovered;
      counter.seen = true;
      counter.high_water = aux.frame_counter;
      ++counter.accepted_frames;
      report.aps_counter_committed = true;
      if (aux.frame_counter == kFrameCounterMax &&
          policy_.lock_counter_on_saturation) {
        counter.saturated_locked = true;
        report.saturation_locked = true;
      }
    };

    if (device.unique_link_key_negotiated) {
      // Policy-allowed key for a negotiated peer is the unique link key.
      const Status unique_status =
          attempt_open(device.unique_tc_link_key, plaintext);
      if (unique_status == Status::Ok) {
        commit_aps(plaintext);
        return Status::Ok;
      }
      // Unique key failed: diagnose the global default key to distinguish
      // key-switch bypass from a plain MIC failure.
      std::vector<std::uint8_t> diagnostic;
      const Status default_status =
          attempt_open(default_tc_link_key_, diagnostic);
      if (default_status == Status::Ok) {
        if (default_effectively_blocked) {
          fail_report(report, Layer::Aps, Status::DefaultTcKeyBlocked,
                      "peer " + ieee_to_string(aps_sender) +
                          " has a negotiated unique link key; frame is "
                          "protected with the global default "
                          "ZigBeeAlliance09 key");
          return Status::DefaultTcKeyBlocked;
        }
        commit_aps(diagnostic); // policy explicitly still permits default
        return Status::Ok;
      }
      fail_report(report, Layer::Aps, Status::MicVerificationFailed,
                  std::string("APS CCM* open with unique link key: ") +
                      status_description(unique_status));
      return Status::MicVerificationFailed;
    }

    // No unique link key installed for this peer: bootstrap window uses the
    // global default Trust Center key unless policy has globally blocked it.
    const Status default_status = attempt_open(default_tc_link_key_, plaintext);
    if (default_status == Status::Ok && !default_effectively_blocked) {
      commit_aps(plaintext);
      return Status::Ok;
    }
    if (default_status == Status::Ok && default_effectively_blocked) {
      fail_report(report, Layer::Aps, Status::DefaultTcKeyBlocked,
                  "default ZigBeeAlliance09 TC link key is blocked for "
                  "peer " + ieee_to_string(aps_sender));
      return Status::DefaultTcKeyBlocked;
    }
    fail_report(report, Layer::Aps, Status::MicVerificationFailed,
                std::string("APS CCM* open with default TC link key: ") +
                    status_description(default_status));
    return Status::MicVerificationFailed;
  } else {
    fail_report(report, Layer::Aps, Status::UnsupportedKeyIdentifier,
                "APS Key Identifier 0x" +
                    [&] { char buf[4]; std::snprintf(buf, sizeof(buf), "%02X",
                                                     aux.key_identifier); return std::string(buf); }() +
                    " is not supported by the audit engine");
    return Status::UnsupportedKeyIdentifier;
  }

  report.aps_plaintext = plaintext;
  counter.seen = true;
  counter.high_water = aux.frame_counter;
  ++counter.accepted_frames;
  report.aps_counter_committed = true;
  if (aux.frame_counter == kFrameCounterMax &&
      policy_.lock_counter_on_saturation) {
    counter.saturated_locked = true;
    report.saturation_locked = true;
  }
  return Status::Ok;
}

} // namespace zigbee_audit
