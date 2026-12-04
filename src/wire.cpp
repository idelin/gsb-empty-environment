#include "erp6696/erp6696.hpp"

#include <cstring>
#include <stdexcept>
#include <utility>

namespace erp6696 {

namespace {

std::uint16_t read_u16_be(const std::uint8_t *p) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                   static_cast<std::uint16_t>(p[1]));
}

void write_u16_be(std::uint8_t *p, std::uint16_t value) noexcept {
  p[0] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
  p[1] = static_cast<std::uint8_t>(value & 0xffU);
}

void append_u16_be(Bytes &out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
  out.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

// Walk a Type(1)-Length(1)-Value sequence over [data, data+size).  Every TLV
// header and value must fit; the walk must consume the whole region exactly.
bool walk_tlvs(const std::uint8_t *data, std::size_t size,
               std::vector<Tlv> *tlvs) {
  std::size_t pos = 0;
  while (pos < size) {
    if (size - pos < 2) {
      return false; // trailing byte without a complete TLV header
    }
    const std::uint8_t type = data[pos];
    const std::uint8_t length = data[pos + 1];
    pos += 2;
    if (length > size - pos) {
      return false; // TLV value overruns the enclosing region
    }
    if (tlvs != nullptr) {
      tlvs->push_back(Tlv{type, Bytes(data + pos, data + pos + length)});
    }
    pos += length;
  }
  return true;
}

ErpError validate_flags(std::uint8_t code, std::uint8_t flags,
                        std::string &detail) {
  if (code == kCodeInitiateReauth) {
    // Code 5 defines B (0x40) and L (0x20); E (0x10, RFC 6630) and every
    // reserved bit (including the 0x80 Result position) must be zero.
    constexpr std::uint8_t kAllowed = kFlagBootstrapping | kFlagLifetime;
    if ((flags & static_cast<std::uint8_t>(~kAllowed)) != 0) {
      detail = "Code 5 Flags 0x" + to_hex(Bytes{flags}) +
               " contains reserved/unsupported bits";
      return ErpError::IllegalFlags;
    }
  } else if (code == kCodeFinishReauth) {
    // Code 6 uses only the R Result bit (0x80); B/L/E and reserved bits are
    // not valid in a Finish message.
    constexpr std::uint8_t kAllowed = kFlagResult;
    if ((flags & static_cast<std::uint8_t>(~kAllowed)) != 0) {
      detail = "Code 6 Flags 0x" + to_hex(Bytes{flags}) +
               " contains bits other than the R Result flag";
      return ErpError::IllegalFlags;
    }
  }
  return ErpError::Ok;
}

struct TailLayout {
  std::uint8_t cryptosuite;
  std::size_t cryptosuite_offset;
  std::size_t tag_length;
};

// The Authentication Tag length is implied by the single-octet Cryptosuite
// that immediately precedes it.  Because TLVs are self-delimiting but do not
// carry a terminator, locate the trailer by trying the registered suites and
// requiring the TLV region to walk cleanly up to the Cryptosuite byte.
bool resolve_tail(const std::uint8_t *packet, std::size_t length,
                 std::vector<Tlv> &tlvs, TailLayout &layout) {
  // The RFC 6696 mandatory suite is tried first so the common framing is
  // selected unambiguously.
  const std::uint8_t candidates[] = {
      static_cast<std::uint8_t>(Cryptosuite::HmacSha256_128),
      static_cast<std::uint8_t>(Cryptosuite::HmacSha256_64),
      static_cast<std::uint8_t>(Cryptosuite::HmacSha256_256)};

  for (std::uint8_t suite : candidates) {
    const std::size_t tag_length = auth_tag_length(suite);
    if (length < 7 + 1 + tag_length) {
      continue;
    }
    const std::size_t cs_offset = length - 1 - tag_length;
    if (packet[cs_offset] != suite) {
      continue;
    }
    std::vector<Tlv> candidate_tlvs;
    if (walk_tlvs(packet + 7, cs_offset - 7, &candidate_tlvs)) {
      tlvs = std::move(candidate_tlvs);
      layout = TailLayout{suite, cs_offset, tag_length};
      return true;
    }
  }
  return false;
}

} // namespace

const Tlv *Packet::find_tlv(std::uint8_t type) const {
  for (const Tlv &tlv : tlvs) {
    if (tlv.type == type) {
      return &tlv;
    }
  }
  return nullptr;
}

const Tlv *Packet::find_tlv(TlvType type) const {
  return find_tlv(static_cast<std::uint8_t>(type));
}

std::optional<std::string> Packet::key_name_nai() const {
  const Tlv *tlv = find_tlv(TlvType::KeyNameNai);
  if (tlv == nullptr) {
    return std::nullopt;
  }
  return std::string(reinterpret_cast<const char *>(tlv->value.data()),
                     tlv->value.size());
}

ParseResult parse_packet(const std::uint8_t *data, std::size_t size) {
  ParseResult result;
  if (data == nullptr || size < 7) {
    result.error = ErpError::TruncatedPacket;
    result.detail = "EAP-ERP fixed header is 7 octets";
    return result;
  }

  const std::uint8_t code = data[0];
  if (code != kCodeInitiateReauth && code != kCodeFinishReauth) {
    result.error = ErpError::BadCode;
    result.detail = "Code " + std::to_string(code) + " is not an ERP code";
    return result;
  }

  const std::uint16_t declared_length = read_u16_be(data + 2);
  if (declared_length < 7) {
    result.error = ErpError::TruncatedPacket;
    result.detail = "EAP Length " + std::to_string(declared_length) + " < 7";
    return result;
  }
  if (declared_length > size) {
    result.error = ErpError::TruncatedPacket;
    result.detail = "EAP Length " + std::to_string(declared_length) +
                    " exceeds available " + std::to_string(size) + " octets";
    return result;
  }

  const std::size_t length = declared_length;
  const std::uint8_t flags = data[4];
  const std::uint16_t seq = read_u16_be(data + 5);

  std::string flag_detail;
  const ErpError flag_error = validate_flags(code, flags, flag_detail);
  if (flag_error != ErpError::Ok) {
    result.error = flag_error;
    result.detail = flag_detail;
    return result;
  }

  Packet &packet = result.packet;
  packet.code = code;
  packet.identifier = data[1];
  packet.flags = flags;
  packet.length = declared_length;
  packet.seq = seq;
  packet.raw.assign(data, data + length);

  TailLayout layout{};
  if (resolve_tail(data, length, packet.tlvs, layout)) {
    packet.cryptosuite = layout.cryptosuite;
    packet.tag_offset = layout.cryptosuite_offset + 1;
    packet.authentication_tag.assign(data + packet.tag_offset, data + length);
    if (packet.authentication_tag.size() != layout.tag_length) {
      result.error = ErpError::BadTagLength;
      result.detail = "tag length does not match cryptosuite";
      return result;
    }
  } else {
    // Fallback: interpret the trailer with the mandatory suite-2 geometry
    // (Cryptosuite at length-17, 16-byte tag).  A clean TLV walk up to that
    // boundary leaves the policy layer to reject the (disabled/unknown) suite;
    // a failed walk is a genuine TLV framing violation.
    if (length < 24) {
      result.error = ErpError::TruncatedPacket;
      result.detail = "packet too short for Cryptosuite + Authentication Tag";
      return result;
    }
    const std::size_t cs_offset = length - 17;
    std::vector<Tlv> parsed_tlvs;
    if (!walk_tlvs(data + 7, cs_offset - 7, &parsed_tlvs)) {
      result.error = ErpError::TlvLengthOutOfBounds;
      result.detail = "TLV sequence length/value overruns the TLV region";
      return result;
    }
    packet.tlvs = std::move(parsed_tlvs);
    packet.cryptosuite = data[cs_offset];
    packet.tag_offset = cs_offset + 1;
    packet.authentication_tag.assign(data + packet.tag_offset, data + length);
  }

  result.ok = true;
  return result;
}

ParseResult parse_packet(const Bytes &data) {
  return parse_packet(data.empty() ? nullptr : data.data(), data.size());
}

bool verify_authentication_tag(const Packet &packet, const Bytes &rik) {
  const std::size_t tag_length = auth_tag_length(packet.cryptosuite);
  if (tag_length == 0 || packet.authentication_tag.size() != tag_length) {
    return false;
  }
  if (packet.tag_offset > packet.raw.size() ||
      packet.raw.size() - packet.tag_offset < tag_length) {
    return false;
  }

  const Bytes mac = hmac_sha256(
      rik,
      Bytes(packet.raw.begin(),
            packet.raw.begin() +
                static_cast<std::ptrdiff_t>(packet.tag_offset)));
  Bytes expected(mac.begin(),
                 mac.begin() + static_cast<std::ptrdiff_t>(tag_length));
  return constant_time_equal(expected, packet.authentication_tag);
}

bool parse_key_name_nai(std::string_view encoded, KeyNameNai &out) {
  if (encoded.empty() || encoded.size() > 255) {
    return false; // TLV Length is one octet
  }
  for (char c : encoded) {
    const auto uc = static_cast<unsigned char>(c);
    if (uc < 0x21 || uc > 0x7e) {
      return false; // printable ASCII only
    }
  }
  const std::size_t at = encoded.find('@');
  if (at == std::string_view::npos || at == 0 ||
      at == encoded.size() - 1) {
    return false;
  }
  if (encoded.find('@', at + 1) != std::string_view::npos) {
    return false;
  }
  out.key_name = std::string(encoded.substr(0, at));
  out.realm = std::string(encoded.substr(at + 1));
  return true;
}

// ---------------------------------------------------------------------------
// PacketBuilder
// ---------------------------------------------------------------------------

PacketBuilder::PacketBuilder(std::uint8_t code, std::uint8_t identifier,
                             std::uint8_t flags, std::uint16_t seq)
    : code_(code), identifier_(identifier), flags_(flags), seq_(seq) {}

PacketBuilder &PacketBuilder::add_tlv(std::uint8_t type, Bytes value) {
  tlvs_.push_back(Tlv{type, std::move(value)});
  return *this;
}

PacketBuilder &PacketBuilder::add_tlv(TlvType type, Bytes value) {
  return add_tlv(static_cast<std::uint8_t>(type), std::move(value));
}

PacketBuilder &PacketBuilder::add_key_name_nai(std::string_view nai) {
  return add_tlv(TlvType::KeyNameNai,
                 Bytes(nai.data(), nai.data() + nai.size()));
}

PacketBuilder &PacketBuilder::add_lifetime_tlv(TlvType type,
                                                 std::uint32_t seconds) {
  Bytes value(4);
  value[0] = static_cast<std::uint8_t>((seconds >> 24) & 0xffU);
  value[1] = static_cast<std::uint8_t>((seconds >> 16) & 0xffU);
  value[2] = static_cast<std::uint8_t>((seconds >> 8) & 0xffU);
  value[3] = static_cast<std::uint8_t>(seconds & 0xffU);
  return add_tlv(type, std::move(value));
}

Bytes PacketBuilder::build_unsigned(std::uint8_t cryptosuite) const {
  for (const Tlv &tlv : tlvs_) {
    if (tlv.value.size() > 0xffU) {
      throw std::invalid_argument("erp6696: TLV value exceeds 255 octets");
    }
  }
  const std::size_t trailer_tag = auth_tag_length(cryptosuite);

  Bytes packet;
  packet.reserve(7 + tlvs_.size() * 2 + 64 + 1 + trailer_tag);
  packet.push_back(code_);
  packet.push_back(identifier_);
  packet.resize(packet.size() + 2); // Length placeholder at offset 2..3
  packet.push_back(flags_);
  append_u16_be(packet, seq_);

  for (const Tlv &tlv : tlvs_) {
    packet.push_back(tlv.type);
    packet.push_back(static_cast<std::uint8_t>(tlv.value.size()));
    packet.insert(packet.end(), tlv.value.begin(), tlv.value.end());
  }

  packet.push_back(cryptosuite);

  // Patch the EAP Length to the final datagram size including the tag.
  const std::uint16_t total_length =
      static_cast<std::uint16_t>(packet.size() + trailer_tag);
  write_u16_be(packet.data() + 2, total_length);
  return packet;
}

Bytes PacketBuilder::build(const Bytes &rik, Cryptosuite cryptosuite) const {
  const std::uint8_t suite_value = static_cast<std::uint8_t>(cryptosuite);
  const std::size_t tag_length = auth_tag_length(suite_value);
  if (tag_length == 0) {
    throw std::invalid_argument("erp6696: unknown cryptosuite for tag");
  }

  Bytes prefix = build_unsigned(suite_value);
  const Bytes mac = hmac_sha256(rik, prefix);
  prefix.insert(prefix.end(), mac.begin(),
                mac.begin() + static_cast<std::ptrdiff_t>(tag_length));
  return prefix;
}

// ---------------------------------------------------------------------------
// SeqWindow
// ---------------------------------------------------------------------------

SeqWindow::Decision SeqWindow::accept(std::uint16_t seq) noexcept {
  if (!initialized_) {
    initialized_ = true;
    watermark_ = seq;
    return Decision::Accept;
  }
  const std::uint16_t forward_delta =
      static_cast<std::uint16_t>(seq - watermark_);
  if (forward_delta == 0) {
    return Decision::Replay;
  }
  // Modulo-2^16 forward move within the first half of the space is a genuine
  // increase (covers 65535 -> 0 wrap); the second half is an old/rollback SEQ.
  if (forward_delta <= 0x7fffU) {
    watermark_ = seq;
    return Decision::Accept;
  }
  return Decision::Rollback;
}

void SeqWindow::reset() noexcept {
  initialized_ = false;
  watermark_ = 0;
}

} // namespace erp6696
