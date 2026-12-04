#include "whart/frames.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <vector>

namespace whart {
namespace {

void append_be16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_be40(std::vector<std::uint8_t>& out, std::uint64_t value) {
  for (std::size_t i = 0; i < 5; ++i) {
    const std::size_t shift = 8 * (4 - i);
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
  }
}

void append_be64(std::vector<std::uint8_t>& out, std::uint64_t value) {
  for (std::size_t i = 0; i < 8; ++i) {
    const std::size_t shift = 8 * (7 - i);
    out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
  }
}

void append_address(std::vector<std::uint8_t>& out, const Address& address) {
  if (address.long_form) {
    append_be64(out, address.eui);
  } else {
    append_be16(out, address.nickname);
  }
}

bool read_address(ByteView raw, std::size_t& offset, bool long_form,
                  Address& out) {
  const std::size_t length = long_form ? 8U : 2U;
  if (offset + length > raw.size) {
    return false;
  }
  out.long_form = long_form;
  if (long_form) {
    out.eui = read_be64(raw.data + offset);
  } else {
    out.nickname = static_cast<std::uint16_t>(read_be16(raw.data + offset));
  }
  offset += length;
  return true;
}

bool decode_dlpdu_type(std::uint8_t bits, DlpduType& type) {
  if (bits > static_cast<std::uint8_t>(DlpduType::Ack)) {
    return false;
  }
  type = static_cast<DlpduType>(bits);
  return true;
}

KeyType decode_key_type(std::uint8_t bits) {
  switch (bits & 0x03U) {
    case 0:
      return KeyType::Join;
    case 1:
      return KeyType::Network;
    case 2:
      return KeyType::Session;
    default:
      return KeyType::Reserved;
  }
}

std::uint8_t key_type_bits(KeyType type) {
  return static_cast<std::uint8_t>(type) & 0x03U;
}

}  // namespace

Status parse_dlpdu(ByteView raw, DlpduFrame& out) {
  out = DlpduFrame{};
  if (raw.size < 8) {
    return Status::MalformedDlpdu;
  }

  const std::uint8_t specifier = raw.data[0];
  DlpduType type{};
  if (!decode_dlpdu_type(specifier & 0x07U, type)) {
    return Status::UnsupportedDlpduType;
  }

  out.specifier = specifier;
  out.type = type;
  out.priority = static_cast<std::uint8_t>((specifier >> 6) & 0x03U);
  out.secured = (specifier & 0x08U) != 0;
  out.asn = read_be40(raw.data + 1) & kAsnMask;
  out.network_id = static_cast<std::uint16_t>(read_be16(raw.data + 6));

  const bool dst_long = (specifier & 0x10U) != 0;
  const bool src_long = (specifier & 0x20U) != 0;
  std::size_t offset = 8;
  if (!read_address(raw, offset, dst_long, out.dst) ||
      !read_address(raw, offset, src_long, out.src)) {
    return Status::MalformedDlpdu;
  }

  if (out.secured) {
    if (raw.size - offset < 5) {  // security control + 4-byte MIC
      return Status::MalformedDlpdu;
    }
    out.security_control = raw.data[offset++];
    out.key_type = decode_key_type(out.security_control);
    if (raw.size < offset + 4) {
      return Status::MalformedDlpdu;
    }
    const std::size_t payload_length = raw.size - offset - 4;
    out.payload.assign(raw.data + offset, raw.data + offset + payload_length);
    const std::uint8_t* mic = raw.data + offset + payload_length;
    for (std::size_t i = 0; i < out.mic.size(); ++i) {
      out.mic[i] = mic[i];
    }
  } else {
    out.payload.assign(raw.data + offset, raw.data + raw.size);
  }
  return Status::Ok;
}

Status parse_npdu(ByteView raw, NpduFrame& out) {
  out = NpduFrame{};
  if (raw.size < 4) {
    return Status::MalformedNpdu;
  }

  out.control = raw.data[0];
  out.ttl = raw.data[1];
  out.asn_lsb = static_cast<std::uint16_t>(read_be16(raw.data + 2));
  out.secured = (out.control & 0x01U) != 0;
  out.has_route = (out.control & 0x02U) != 0;
  const bool dst_long = (out.control & 0x04U) != 0;
  const bool src_long = (out.control & 0x08U) != 0;

  std::size_t offset = 4;
  if (out.has_route) {
    if (offset >= raw.size) {
      return Status::MalformedNpdu;
    }
    const std::uint8_t hop_count = raw.data[offset++];
    if (hop_count == 0 || hop_count > 32) {
      return Status::MalformedNpdu;
    }
    if (raw.size - offset < static_cast<std::size_t>(hop_count) * 2U) {
      return Status::MalformedNpdu;
    }
    out.route.reserve(hop_count);
    for (std::uint8_t i = 0; i < hop_count; ++i) {
      out.route.push_back(
          static_cast<std::uint16_t>(read_be16(raw.data + offset)));
      offset += 2;
    }
  }

  if (!read_address(raw, offset, dst_long, out.dst) ||
      !read_address(raw, offset, src_long, out.src)) {
    return Status::MalformedNpdu;
  }

  if (out.secured) {
    if (raw.size - offset < 5) {  // security control + 4-byte MIC
      return Status::MalformedNpdu;
    }
    out.security_control = raw.data[offset++];
    out.key_type = decode_key_type(out.security_control);
    if (raw.size < offset + 4) {
      return Status::MalformedNpdu;
    }
    const std::size_t payload_length = raw.size - offset - 4;
    out.payload.assign(raw.data + offset, raw.data + offset + payload_length);
    const std::uint8_t* mic = raw.data + offset + payload_length;
    for (std::size_t i = 0; i < out.mic.size(); ++i) {
      out.mic[i] = mic[i];
    }
  } else {
    out.payload.assign(raw.data + offset, raw.data + raw.size);
  }
  return Status::Ok;
}

std::vector<std::uint8_t> dlpdu_aad(const DlpduFrame& frame) {
  std::vector<std::uint8_t> aad;
  aad.reserve(16 + frame.dst.wire_size() + frame.src.wire_size());
  aad.push_back(frame.specifier);
  append_be40(aad, frame.asn & kAsnMask);
  append_be16(aad, frame.network_id);
  append_address(aad, frame.dst);
  append_address(aad, frame.src);
  if (frame.secured) {
    aad.push_back(frame.security_control);
  }
  return aad;
}

std::vector<std::uint8_t> npdu_aad(const NpduFrame& frame,
                                   std::uint16_t network_id) {
  std::vector<std::uint8_t> aad;
  aad.reserve(16 + frame.dst.wire_size() + frame.src.wire_size() +
              frame.route.size() * 2U);
  aad.push_back(frame.control);
  aad.push_back(frame.ttl);
  append_be16(aad, frame.asn_lsb);
  append_be16(aad, network_id);
  if (frame.has_route) {
    aad.push_back(static_cast<std::uint8_t>(frame.route.size()));
    for (std::uint16_t hop : frame.route) {
      append_be16(aad, hop);
    }
  }
  append_address(aad, frame.dst);
  append_address(aad, frame.src);
  if (frame.secured) {
    aad.push_back(frame.security_control);
  }
  return aad;
}

bool route_has_loop(const NpduFrame& frame) {
  std::set<std::uint16_t> seen;
  for (std::uint16_t hop : frame.route) {
    if (!seen.insert(hop).second) {
      return true;
    }
  }
  return false;
}

Status encode_dlpdu(const Aes128Block& aes, const Key& key,
                    const DlpduSpec& spec, std::vector<std::uint8_t>& out) {
  out.clear();
  if (spec.type > DlpduType::Ack) {
    return Status::UnsupportedDlpduType;
  }
  if (spec.priority > 3) {
    return Status::MalformedDlpdu;
  }
  if (spec.secured &&
      (spec.key_type == KeyType::Reserved || !aes)) {
    return Status::UnsupportedKeyType;
  }

  DlpduFrame frame;
  frame.type = spec.type;
  frame.priority = spec.priority;
  frame.secured = spec.secured;
  frame.asn = spec.asn & kAsnMask;
  frame.network_id = spec.network_id;
  frame.dst = spec.dst;
  frame.src = spec.src;
  frame.security_control = spec.secured ? key_type_bits(spec.key_type) : 0;
  frame.key_type = spec.secured ? spec.key_type : KeyType::Reserved;

  std::uint8_t specifier = static_cast<std::uint8_t>(spec.type);
  specifier |= static_cast<std::uint8_t>((spec.priority & 0x03U) << 6);
  if (spec.secured) {
    specifier |= 0x08U;
  }
  if (spec.dst.long_form) {
    specifier |= 0x10U;
  }
  if (spec.src.long_form) {
    specifier |= 0x20U;
  }
  frame.specifier = specifier;

  std::vector<std::uint8_t> header;
  header.reserve(16 + spec.dst.wire_size() + spec.src.wire_size());
  header.push_back(specifier);
  append_be40(header, frame.asn);
  append_be16(header, spec.network_id);
  append_address(header, spec.dst);
  append_address(header, spec.src);
  if (spec.secured) {
    header.push_back(frame.security_control);
  }

  if (spec.secured) {
    std::vector<std::uint8_t> ciphertext;
    std::array<std::uint8_t, 16> tag{};
    const Nonce nonce =
        build_nonce(domain_for_key_type(spec.key_type), frame.asn,
                    spec.network_id, spec.dst, spec.src);
    if (!ccm_star_encrypt(aes, key, nonce, view(dlpdu_aad(frame)),
                          view(spec.payload), 4, ciphertext, tag)) {
      return Status::MalformedDlpdu;
    }
    out = std::move(header);
    out.insert(out.end(), ciphertext.begin(), ciphertext.end());
    for (std::size_t i = 0; i < 4; ++i) {
      out.push_back(tag[i]);
    }
  } else {
    out = std::move(header);
    out.insert(out.end(), spec.payload.begin(), spec.payload.end());
  }
  return Status::Ok;
}

Status encode_npdu(const Aes128Block& aes, const Key& key,
                   std::uint64_t full_asn, std::uint16_t network_id,
                   const NpduSpec& spec, std::vector<std::uint8_t>& out) {
  out.clear();
  if (spec.route.size() > 32) {
    return Status::MalformedNpdu;
  }
  if (spec.secured &&
      (spec.key_type == KeyType::Reserved || !aes)) {
    return Status::UnsupportedKeyType;
  }

  NpduFrame frame;
  frame.ttl = spec.ttl;
  frame.asn_lsb = spec.asn_lsb;
  frame.secured = spec.secured;
  frame.has_route = !spec.route.empty();
  frame.dst = spec.dst;
  frame.src = spec.src;
  frame.route = spec.route;
  frame.security_control = spec.secured ? key_type_bits(spec.key_type) : 0;
  frame.key_type = spec.secured ? spec.key_type : KeyType::Reserved;

  std::uint8_t control = 0;
  if (spec.secured) {
    control |= 0x01U;
  }
  if (frame.has_route) {
    control |= 0x02U;
  }
  if (spec.dst.long_form) {
    control |= 0x04U;
  }
  if (spec.src.long_form) {
    control |= 0x08U;
  }
  frame.control = control;

  std::vector<std::uint8_t> header;
  header.reserve(16 + spec.dst.wire_size() + spec.src.wire_size() +
                 spec.route.size() * 2U);
  header.push_back(control);
  header.push_back(spec.ttl);
  append_be16(header, spec.asn_lsb);
  if (frame.has_route) {
    header.push_back(static_cast<std::uint8_t>(spec.route.size()));
    for (std::uint16_t hop : spec.route) {
      append_be16(header, hop);
    }
  }
  append_address(header, spec.dst);
  append_address(header, spec.src);
  if (spec.secured) {
    header.push_back(frame.security_control);
  }

  if (spec.secured) {
    std::vector<std::uint8_t> ciphertext;
    std::array<std::uint8_t, 16> tag{};
    const Nonce nonce =
        build_nonce(domain_for_key_type(spec.key_type), full_asn & kAsnMask,
                    network_id, spec.dst, spec.src);
    if (!ccm_star_encrypt(aes, key, nonce, view(npdu_aad(frame, network_id)),
                          view(spec.payload), 4, ciphertext, tag)) {
      return Status::MalformedNpdu;
    }
    out = std::move(header);
    out.insert(out.end(), ciphertext.begin(), ciphertext.end());
    for (std::size_t i = 0; i < 4; ++i) {
      out.push_back(tag[i]);
    }
  } else {
    out = std::move(header);
    out.insert(out.end(), spec.payload.begin(), spec.payload.end());
  }
  return Status::Ok;
}

}  // namespace whart
