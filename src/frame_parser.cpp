// SPDX-License-Identifier: MIT
//
// Little-endian parsers for raw Zigbee NWK frames, embedded APS frames and
// the shared Auxiliary Security Header. All accesses are bounds checked;
// parsers never read past `length`.

#include "zigbee_audit/zigbee_audit.hpp"

#include <cstring>

namespace zigbee_audit {

namespace {

constexpr std::uint16_t kNwkFcFrameTypeMask = 0x0003u;
constexpr std::uint16_t kNwkFcProtocolMask = 0x003Cu;
constexpr std::uint16_t kNwkFcMulticast = 0x0100u;
constexpr std::uint16_t kNwkFcSecurity = 0x0200u;
constexpr std::uint16_t kNwkFcSourceRoute = 0x0400u;
constexpr std::uint16_t kNwkFcExtendedSource = 0x0800u;

constexpr std::uint8_t kApsFcFrameTypeMask = 0x03u;
constexpr std::uint8_t kApsFcDeliveryMask = 0x0Cu;
constexpr std::uint8_t kApsFcAckRequest = 0x10u;
constexpr std::uint8_t kApsFcSecurity = 0x20u;
constexpr std::uint8_t kApsFcExtendedHeader = 0x40u;

bool ksn_present_by_rule(KeyIdentifier key_id, KsnRule rule) noexcept {
  switch (rule) {
    case KsnRule::Always: return true;
    case KsnRule::Never: return false;
    case KsnRule::Auto:
    default:
      // Zigbee PRO Auxiliary Header: the Key Sequence Number identifies the
      // active network key and is carried with Key Identifier = Network (1).
      return key_id == KeyIdentifier::NetworkKey;
  }
}

} // namespace

Status parse_aux_header(const std::uint8_t* frame, std::size_t length,
                        std::size_t offset, AuxHeader& out,
                        KsnRule ksn_rule) noexcept {
  if (frame == nullptr) return Status::InvalidArgument;
  if (offset >= length) return Status::AuxHeaderTruncated;

  AuxHeader aux{};
  aux.start_offset = offset;
  aux.security_control = frame[offset];
  aux.security_level = static_cast<std::uint8_t>(aux.security_control & 0x07u);
  aux.key_identifier =
      static_cast<std::uint8_t>((aux.security_control >> 3) & 0x03u);
  aux.extended_nonce = (aux.security_control & 0x20u) != 0;

  std::size_t cursor = offset + 1; // Security Control
  if (length - cursor < kFrameCounterLen) return Status::AuxHeaderTruncated;
  aux.frame_counter = le_read_u32(frame + cursor);
  cursor += kFrameCounterLen;

  if (aux.extended_nonce) {
    if (length - cursor < kIeeeLen) return Status::AuxHeaderTruncated;
    std::memcpy(aux.ieee.data(), frame + cursor, kIeeeLen);
    aux.has_ieee = true;
    cursor += kIeeeLen;
  }

  if (ksn_present_by_rule(static_cast<KeyIdentifier>(aux.key_identifier),
                          ksn_rule)) {
    if (cursor >= length) return Status::AuxHeaderTruncated;
    aux.key_sequence = frame[cursor];
    aux.has_key_sequence = true;
    ++cursor;
  }

  aux.end_offset = cursor;
  out = aux;
  return Status::Ok;
}

Status parse_nwk_header(const std::uint8_t* frame, std::size_t length,
                        NwkHeaderView& out, KsnRule ksn_rule) noexcept {
  if (frame == nullptr) return Status::InvalidArgument;
  // Fixed NWK header: FC(2) + Dst(2) + Src(2) + Radius(1) + Seq(1) = 8.
  if (length < 8) return Status::TruncatedFrame;

  NwkHeaderView nwk{};
  nwk.frame_length = length;
  nwk.frame_control = le_read_u16(frame);
  nwk.frame_type = static_cast<std::uint8_t>(nwk.frame_control & kNwkFcFrameTypeMask);
  nwk.protocol_version =
      static_cast<std::uint8_t>((nwk.frame_control & kNwkFcProtocolMask) >> 2);
  nwk.multicast = (nwk.frame_control & kNwkFcMulticast) != 0;
  nwk.security_enabled = (nwk.frame_control & kNwkFcSecurity) != 0;
  nwk.source_route = (nwk.frame_control & kNwkFcSourceRoute) != 0;
  nwk.extended_source_fc = (nwk.frame_control & kNwkFcExtendedSource) != 0;
  nwk.destination_address = le_read_u16(frame + 2);
  nwk.source_address = le_read_u16(frame + 4);
  nwk.radius = frame[6];
  nwk.sequence_number = frame[7];

  std::size_t cursor = 8;

  // NWK multicast control field (1 octet).
  if (nwk.multicast) {
    if (cursor >= length) return Status::TruncatedFrame;
    ++cursor; // multicast control
  }

  // Source Route subframe: Relay Count(1) + Relay Index(1) + Relay Route list.
  if (nwk.source_route) {
    if (length - cursor < 2) return Status::TruncatedFrame;
    const std::uint8_t relay_count = frame[cursor];
    cursor += 2; // relay count + relay index
    const std::size_t relay_bytes = static_cast<std::size_t>(relay_count) * 2u;
    if (length - cursor < relay_bytes) return Status::TruncatedFrame;
    cursor += relay_bytes;
  }

  nwk.fixed_header_end = cursor;

  if (nwk.security_enabled) {
    if (cursor >= length) return Status::SecurityHeaderMissing;
    AuxHeader aux{};
    const Status aux_status =
        parse_aux_header(frame, length, cursor, aux, ksn_rule);
    if (aux_status != Status::Ok) return aux_status;
    nwk.has_aux = true;
    nwk.aux = aux;
    nwk.payload_offset = aux.end_offset;
    if (nwk.payload_offset > length) return Status::TruncatedFrame;
  } else {
    nwk.has_aux = false;
    nwk.payload_offset = cursor;
  }

  out = nwk;
  return Status::Ok;
}

Status parse_aps_header(const std::uint8_t* frame, std::size_t length,
                        ApsHeaderView& out, KsnRule ksn_rule) noexcept {
  if (frame == nullptr) return Status::InvalidArgument;
  if (length < 1) return Status::TruncatedFrame;

  ApsHeaderView aps{};
  aps.frame_control = frame[0];
  aps.frame_type =
      static_cast<std::uint8_t>(aps.frame_control & kApsFcFrameTypeMask);
  aps.delivery_mode =
      static_cast<std::uint8_t>((aps.frame_control & kApsFcDeliveryMask) >> 2);
  aps.ack_request = (aps.frame_control & kApsFcAckRequest) != 0;
  aps.security_enabled = (aps.frame_control & kApsFcSecurity) != 0;
  aps.extended_header = (aps.frame_control & kApsFcExtendedHeader) != 0;

  std::size_t cursor = 1;

  // Destination addressing: group delivery carries a 2-byte group address;
  // unicast/broadcast/indirect carry a 1-byte destination endpoint.
  if (aps.delivery_mode == 3) {
    if (length - cursor < 2) return Status::TruncatedFrame;
    aps.group_address = le_read_u16(frame + cursor);
    cursor += 2;
  } else {
    if (cursor >= length) return Status::TruncatedFrame;
    aps.destination_endpoint = frame[cursor];
    ++cursor;
  }

  // Cluster ID(2) + Profile ID(2) + Source Endpoint(1) + APS Counter(1) = 6.
  if (length - cursor < 6) return Status::TruncatedFrame;
  aps.cluster_identifier = le_read_u16(frame + cursor);
  aps.profile_identifier = le_read_u16(frame + cursor + 2);
  aps.source_endpoint = frame[cursor + 4];
  aps.aps_counter = frame[cursor + 5];
  cursor += 6;

  // APS Extended Header (fragmentation control octet in current Zigbee).
  if (aps.extended_header) {
    if (cursor >= length) return Status::TruncatedFrame;
    ++cursor;
  }

  aps.fixed_header_end = cursor;

  if (aps.security_enabled) {
    if (cursor >= length) return Status::SecurityHeaderMissing;
    AuxHeader aux{};
    const Status aux_status =
        parse_aux_header(frame, length, cursor, aux, ksn_rule);
    if (aux_status != Status::Ok) return aux_status;
    aps.has_aux = true;
    aps.aux = aux;
    aps.payload_offset = aux.end_offset;
    if (aps.payload_offset > length) return Status::TruncatedFrame;
  } else {
    aps.has_aux = false;
    aps.payload_offset = cursor;
  }

  out = aps;
  return Status::Ok;
}

} // namespace zigbee_audit
