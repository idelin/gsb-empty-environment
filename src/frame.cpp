#include "iec62351_6/frame.hpp"

#include "iec62351_6/ber.hpp"
#include "iec62351_6/crypto.hpp"

#include <cstring>
#include <stdexcept>
#include <utility>

namespace iec62351_6 {

namespace {

class FrameParseFailure : public std::runtime_error {
 public:
  FrameParseFailure(ParseErrorCode code, std::string message)
      : std::runtime_error(std::move(message)), code_(code) {}

  ParseErrorCode code() const noexcept { return code_; }

 private:
  ParseErrorCode code_;
};

ParseResult failure(ParseErrorCode code, const std::string& message) {
  ParseResult result;
  result.ok = false;
  result.error = code;
  result.message = message;
  return result;
}

void requireExactly(const std::vector<uint8_t>& value, size_t expected,
                    ParseErrorCode code, const char* field) {
  if (value.size() != expected) {
    throw FrameParseFailure(code, std::string(field) + " must contain exactly " +
                                      std::to_string(expected) + " bytes");
  }
}

Algorithm algorithmFromWire(uint64_t value) {
  switch (value) {
    case static_cast<uint64_t>(Algorithm::None): return Algorithm::None;
    case static_cast<uint64_t>(Algorithm::HmacSha256_80): return Algorithm::HmacSha256_80;
    case static_cast<uint64_t>(Algorithm::HmacSha256_128): return Algorithm::HmacSha256_128;
    case static_cast<uint64_t>(Algorithm::HmacSha256_256): return Algorithm::HmacSha256_256;
    case static_cast<uint64_t>(Algorithm::AesGmac_64): return Algorithm::AesGmac_64;
    case static_cast<uint64_t>(Algorithm::AesGmac_128): return Algorithm::AesGmac_128;
    default:
      throw FrameParseFailure(ParseErrorCode::UnknownAlgorithm,
                              "unknown SecurityAlgorithm wire value");
  }
}

void parseExtendedSecurity(const uint8_t* content, size_t size,
                           ExtendedSecurityInfo& security) {
  ber::Reader reader(content, size);
  bool has_version = false;
  bool has_toc = false;
  bool has_ttnk = false;
  bool has_algorithm = false;
  bool has_key_id = false;
  bool has_iv = false;

  while (!reader.eof()) {
    const ber::Tlv tlv = reader.readTlv();
    ber::Reader value_reader(content + tlv.value_offset, tlv.length);

    switch (tlv.tag) {
      case 0x80: {
        const uint64_t version = value_reader.readUnsignedInteger(2);
        if (version > 0xFFu) {
          throw FrameParseFailure(ParseErrorCode::InvalidFieldValue, "invalid extension version");
        }
        security.version = static_cast<uint8_t>(version);
        has_version = true;
        break;
      }
      case 0x81: {
        const uint64_t toc = value_reader.readUnsignedInteger(5);
        if (toc > UINT32_MAX) {
          throw FrameParseFailure(ParseErrorCode::InvalidFieldValue,
                                  "TimeOfCurrentKey exceeds 32 bits");
        }
        security.time_of_current_key = static_cast<uint32_t>(toc);
        has_toc = true;
        break;
      }
      case 0x82: {
        const uint64_t ttnk = value_reader.readUnsignedInteger(3);
        if (ttnk > UINT16_MAX) {
          throw FrameParseFailure(ParseErrorCode::InvalidFieldValue,
                                  "TimeToNextKey exceeds 16 bits");
        }
        security.time_to_next_key_minutes = static_cast<uint16_t>(ttnk);
        has_ttnk = true;
        break;
      }
      case 0x83:
      case 0x0A: {
        const uint64_t algorithm = value_reader.readUnsignedInteger(2);
        security.algorithm = algorithmFromWire(algorithm);
        has_algorithm = true;
        break;
      }
      case 0x84: {
        const std::vector<uint8_t> key_id = value_reader.readRemaining();
        requireExactly(key_id, kKeyIdSize, ParseErrorCode::InvalidKeyId, "KeyID");
        std::memcpy(security.key_id.data(), key_id.data(), kKeyIdSize);
        has_key_id = true;
        break;
      }
      case 0x85: {
        const std::vector<uint8_t> iv = value_reader.readRemaining();
        requireExactly(iv, kAesIvSize, ParseErrorCode::InvalidInitializationVector,
                       "InitializationVector");
        std::memcpy(security.initialization_vector.data(), iv.data(), kAesIvSize);
        has_iv = true;
        break;
      }
      default:
        break;
    }

    reader.readBytes(tlv.length);
  }

  if (!has_toc || !has_ttnk || !has_algorithm || !has_key_id || !has_iv) {
    throw FrameParseFailure(ParseErrorCode::MissingRequiredField,
                            "ExtendedPDU is missing a required security field");
  }
  if (!has_version) {
    security.version = 1;
  }
}

std::string readVisibleString(const uint8_t* content, const ber::Tlv& tlv) {
  ber::Reader reader(content + tlv.value_offset, tlv.length);
  const std::vector<uint8_t> bytes = reader.readRemaining();
  if (bytes.empty()) {
    throw FrameParseFailure(ParseErrorCode::MissingRequiredField, "empty reference string");
  }
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

uint32_t readTaggedUInt32(const uint8_t* content, const ber::Tlv& tlv,
                          ParseErrorCode error_code, const char* field) {
  ber::Reader reader(content + tlv.value_offset, tlv.length);
  const uint64_t value = reader.readUnsignedInteger(5);
  if (value > UINT32_MAX) {
    throw FrameParseFailure(error_code, std::string(field) + " exceeds 32 bits");
  }
  return static_cast<uint32_t>(value);
}

void parseGoosePayload(const uint8_t* content, const ber::Tlv& outer,
                       GooseFields& goose) {
  ber::Reader reader(content + outer.value_offset, outer.length);
  bool has_ref = false;
  bool has_ttl = false;
  bool has_st = false;
  bool has_sq = false;
  bool has_simulation = false;
  bool has_conf_rev = false;
  const uint8_t* body = reader.data();

  while (!reader.eof()) {
    const ber::Tlv tlv = reader.readTlv();
    switch (tlv.tag) {
      case 0x80:
        goose.gocb_ref = readVisibleString(body, tlv);
        has_ref = true;
        break;
      case 0x81:
        goose.time_allowed_to_live_ms =
            readTaggedUInt32(body, tlv, ParseErrorCode::InvalidFieldValue,
                             "timeAllowedToLive");
        has_ttl = true;
        break;
      case 0x84: {
        ber::Reader timestamp_reader(body + tlv.value_offset, tlv.length);
        const std::vector<uint8_t> timestamp = timestamp_reader.readRemaining();
        requireExactly(timestamp, 8, ParseErrorCode::InvalidFieldValue, "GOOSE timestamp");
        goose.event_time_seconds = ber::Reader(timestamp.data(), timestamp.size()).readBe32();
        goose.has_event_time = true;
        break;
      }
      case 0x85:
        goose.st_num = readTaggedUInt32(body, tlv, ParseErrorCode::InvalidFieldValue, "stNum");
        has_st = true;
        break;
      case 0x86:
        goose.sq_num = readTaggedUInt32(body, tlv, ParseErrorCode::InvalidFieldValue, "sqNum");
        has_sq = true;
        break;
      case 0x87: {
        ber::Reader boolean_reader(body + tlv.value_offset, tlv.length);
        const std::vector<uint8_t> boolean_value = boolean_reader.readRemaining();
        requireExactly(boolean_value, 1, ParseErrorCode::InvalidFieldValue, "simulation");
        goose.simulation = boolean_value[0] != 0;
        has_simulation = true;
        break;
      }
      case 0x88:
        goose.conf_rev = readTaggedUInt32(body, tlv, ParseErrorCode::InvalidFieldValue,
                                          "confRev");
        goose.has_conf_rev = true;
        has_conf_rev = true;
        break;
      default:
        break;
    }
    reader.readBytes(tlv.length);
  }

  if (!has_ref || !has_ttl || !has_st || !has_sq || !has_simulation || !has_conf_rev) {
    throw FrameParseFailure(ParseErrorCode::MissingRequiredField,
                            "GOOSE payload is missing a required field");
  }
}

void parseSvPayload(const uint8_t* content, const ber::Tlv& outer, SvFields& sv) {
  ber::Reader reader(content + outer.value_offset, outer.length);
  bool has_id = false;
  bool has_count = false;
  bool has_conf_rev = false;
  const uint8_t* body = reader.data();

  while (!reader.eof()) {
    const ber::Tlv tlv = reader.readTlv();
    switch (tlv.tag) {
      case 0x80:
        sv.sv_id = readVisibleString(body, tlv);
        has_id = true;
        break;
      case 0x81:
        sv.smp_cnt = readTaggedUInt32(body, tlv, ParseErrorCode::InvalidFieldValue, "smpCnt");
        has_count = true;
        break;
      case 0x82:
        sv.conf_rev = readTaggedUInt32(body, tlv, ParseErrorCode::InvalidFieldValue, "confRev");
        sv.has_conf_rev = true;
        has_conf_rev = true;
        break;
      default:
        break;
    }
    reader.readBytes(tlv.length);
  }

  if (!has_id || !has_count || !has_conf_rev) {
    throw FrameParseFailure(ParseErrorCode::MissingRequiredField,
                            "SV payload is missing a required field");
  }
}

void appendBe16(std::vector<uint8_t>& output, uint16_t value) {
  output.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
  output.push_back(static_cast<uint8_t>(value & 0xFFu));
}

}  // namespace

ParseResult parseFrame(const uint8_t* data, size_t size) {
  if (data == nullptr || size < kFixedHeaderSize) {
    return failure(ParseErrorCode::TruncatedHeader, "at least the 8-byte fixed header is required");
  }

  ParseResult result;
  Frame& frame = result.frame;
  frame.raw.assign(data, data + size);

  try {
    ber::Reader header(data, size);
    frame.app_id = header.readBe16();
    frame.length = header.readBe16();
    frame.reserved1 = header.readBe16();
    frame.reserved2 = header.readBe16();
    frame.security_info_flag = (frame.reserved2 & kSecurityInfoFlag) != 0;
    frame.key_version = static_cast<uint16_t>(frame.reserved2 & kKeyVersionMask);

    const size_t extension_offset = kFixedHeaderSize;
    const size_t extension_declared = frame.reserved1;
    if (extension_declared < 2 || extension_offset + extension_declared > size) {
      throw FrameParseFailure(ParseErrorCode::ExtendedLengthMismatch,
                              "Reserved1 ExtendedPDU length is outside the frame");
    }

    ber::Reader extension_reader(data + extension_offset, extension_declared);
    const ber::Tlv extension_tlv = extension_reader.readTlv();
    if (extension_tlv.tag != 0x30) {
      throw FrameParseFailure(ParseErrorCode::BerEncoding, "ExtendedPDU must be a BER SEQUENCE");
    }
    if (extension_tlv.total_size != extension_declared) {
      throw FrameParseFailure(ParseErrorCode::ExtendedLengthMismatch,
                              "Reserved1 does not equal the consumed ExtendedPDU bytes");
    }

    frame.extended_pdu.assign(data + extension_offset,
                              data + extension_offset + extension_tlv.total_size);
    parseExtendedSecurity(data + extension_offset + extension_tlv.value_offset,
                          extension_tlv.length, frame.security);

    const size_t payload_offset = extension_offset + extension_tlv.total_size;
    ber::Reader payload_reader(data + payload_offset, size - payload_offset);
    const ber::Tlv payload_tlv = payload_reader.readTlv();

    frame.signed_length = kFixedHeaderSize + extension_tlv.total_size + payload_tlv.total_size;
    if (frame.length != frame.signed_length) {
      throw FrameParseFailure(ParseErrorCode::OuterLengthMismatch,
                              "Length does not equal 8-byte header plus encoded BER payloads");
    }
    if (frame.signed_length > size) {
      throw FrameParseFailure(ParseErrorCode::TruncatedFrame, "signed region extends past frame");
    }

    const size_t actual_tag_length = size - frame.signed_length;
    const size_t expected_tag_length = macTagLength(frame.security.algorithm);
    if (actual_tag_length != expected_tag_length) {
      throw FrameParseFailure(ParseErrorCode::MacTagLength,
                              "trailing MAC/GMAC tag length does not match SecurityAlgorithm");
    }

    frame.application_pdu.assign(data + payload_offset,
                                 data + payload_offset + payload_tlv.total_size);
    frame.mac_tag.assign(data + frame.signed_length, data + size);

    if (payload_tlv.tag == 0x61) {
      frame.kind = FrameKind::Goose;
      parseGoosePayload(data + payload_offset, payload_tlv, frame.goose);
    } else if (payload_tlv.tag == 0x60) {
      frame.kind = FrameKind::Sv;
      parseSvPayload(data + payload_offset, payload_tlv, frame.sv);
    } else {
      throw FrameParseFailure(ParseErrorCode::UnknownPayloadTag,
                              "payload is neither GOOSE [APPLICATION 1] nor SV [APPLICATION 0]");
    }

    result.ok = true;
    return result;
  } catch (const FrameParseFailure& error) {
    return failure(error.code(), error.what());
  } catch (const ber::BerError& error) {
    return failure(ParseErrorCode::BerEncoding, error.what());
  } catch (const std::exception& error) {
    return failure(ParseErrorCode::BerEncoding, error.what());
  }
}

ParseResult parseFrame(const std::vector<uint8_t>& frame) {
  return parseFrame(frame.empty() ? nullptr : frame.data(), frame.size());
}

std::vector<uint8_t> encodeExtendedSecurity(const ExtendedSecurityInfo& security) {
  std::vector<uint8_t> body;
  const std::vector<uint8_t> version = ber::encodeTaggedInteger(0x80, security.version);
  const std::vector<uint8_t> toc = ber::encodeTaggedInteger(0x81, security.time_of_current_key);
  const std::vector<uint8_t> ttnk =
      ber::encodeTaggedInteger(0x82, security.time_to_next_key_minutes);
  const std::vector<uint8_t> algorithm =
      ber::encodeTaggedInteger(0x83, static_cast<uint64_t>(security.algorithm));
  const std::vector<uint8_t> key_id = ber::encodeTaggedOctetString(
      0x84, security.key_id.data(), security.key_id.size());
  const std::vector<uint8_t> iv = ber::encodeTaggedOctetString(
      0x85, security.initialization_vector.data(), security.initialization_vector.size());

  body.insert(body.end(), version.begin(), version.end());
  body.insert(body.end(), toc.begin(), toc.end());
  body.insert(body.end(), ttnk.begin(), ttnk.end());
  body.insert(body.end(), algorithm.begin(), algorithm.end());
  body.insert(body.end(), key_id.begin(), key_id.end());
  body.insert(body.end(), iv.begin(), iv.end());
  return ber::encodeTlv(0x30, body);
}

std::vector<uint8_t> encodeGoosePayload(const GooseFields& goose) {
  std::vector<uint8_t> body;
  const std::vector<uint8_t> ref = ber::encodeTaggedString(0x80, goose.gocb_ref);
  const std::vector<uint8_t> ttl =
      ber::encodeTaggedInteger(0x81, goose.time_allowed_to_live_ms);

  std::array<uint8_t, 8> timestamp{};
  timestamp[0] = static_cast<uint8_t>((goose.event_time_seconds >> 24) & 0xFFu);
  timestamp[1] = static_cast<uint8_t>((goose.event_time_seconds >> 16) & 0xFFu);
  timestamp[2] = static_cast<uint8_t>((goose.event_time_seconds >> 8) & 0xFFu);
  timestamp[3] = static_cast<uint8_t>(goose.event_time_seconds & 0xFFu);
  const std::vector<uint8_t> event_time =
      ber::encodeTaggedOctetString(0x84, timestamp.data(), timestamp.size());
  const std::vector<uint8_t> st = ber::encodeTaggedInteger(0x85, goose.st_num);
  const std::vector<uint8_t> sq = ber::encodeTaggedInteger(0x86, goose.sq_num);
  const std::vector<uint8_t> simulation = ber::encodeTaggedBoolean(0x87, goose.simulation);
  const std::vector<uint8_t> conf_rev =
      ber::encodeTaggedInteger(0x88, goose.conf_rev);

  body.insert(body.end(), ref.begin(), ref.end());
  body.insert(body.end(), ttl.begin(), ttl.end());
  body.insert(body.end(), event_time.begin(), event_time.end());
  body.insert(body.end(), st.begin(), st.end());
  body.insert(body.end(), sq.begin(), sq.end());
  body.insert(body.end(), simulation.begin(), simulation.end());
  body.insert(body.end(), conf_rev.begin(), conf_rev.end());
  return ber::encodeTlv(0x61, body);
}

std::vector<uint8_t> encodeSvPayload(const SvFields& sv) {
  std::vector<uint8_t> body;
  const std::vector<uint8_t> id = ber::encodeTaggedString(0x80, sv.sv_id);
  const std::vector<uint8_t> count = ber::encodeTaggedInteger(0x81, sv.smp_cnt);
  const std::vector<uint8_t> conf_rev =
      ber::encodeTaggedInteger(0x82, sv.conf_rev);
  body.insert(body.end(), id.begin(), id.end());
  body.insert(body.end(), count.begin(), count.end());
  body.insert(body.end(), conf_rev.begin(), conf_rev.end());
  return ber::encodeTlv(0x60, body);
}

std::vector<uint8_t> computeMac(Algorithm algorithm, const KeyMaterial& key,
                               const uint8_t* signed_bytes, size_t signed_size,
                               const std::array<uint8_t, kAesIvSize>& initialization_vector) {
  const size_t tag_length = macTagLength(algorithm);
  if (tag_length == 0) {
    return {};
  }
  if (signed_bytes == nullptr && signed_size != 0) {
    throw std::invalid_argument("MAC signed byte pointer is null");
  }

  std::vector<uint8_t> full_tag;
  if (isHmacAlgorithm(algorithm)) {
    const std::array<uint8_t, 32> digest =
        crypto::hmacSha256(key.secret, signed_bytes, signed_size);
    full_tag.assign(digest.begin(), digest.end());
  } else if (isGmacAlgorithm(algorithm)) {
    if (key.secret.size() != 16) {
      throw std::invalid_argument("AES-GMAC key must be exactly 16 bytes");
    }
    std::array<uint8_t, 16> aes_key{};
    std::memcpy(aes_key.data(), key.secret.data(), 16);
    const std::array<uint8_t, 16> tag = crypto::aesGmac128(
        aes_key, initialization_vector.data(), initialization_vector.size(),
        signed_bytes, signed_size);
    full_tag.assign(tag.begin(), tag.end());
  } else {
    throw std::invalid_argument("unknown MAC algorithm");
  }

  return std::vector<uint8_t>(
      full_tag.begin(),
      full_tag.begin() + static_cast<std::ptrdiff_t>(tag_length));
}

std::vector<uint8_t> computeMac(const Frame& frame, const KeyMaterial& key) {
  return computeMac(frame.security.algorithm, key, frame.raw.data(),
                    frame.signed_length, frame.security.initialization_vector);
}

std::vector<uint8_t> buildFrame(uint16_t app_id, uint16_t key_version,
                                const ExtendedSecurityInfo& security,
                                const std::vector<uint8_t>& application_payload,
                                const KeyMaterial& key) {
  const std::vector<uint8_t> extension = encodeExtendedSecurity(security);
  const size_t signed_length = kFixedHeaderSize + extension.size() + application_payload.size();
  if (extension.size() > UINT16_MAX || signed_length > UINT16_MAX) {
    throw std::length_error("frame is too large for the 16-bit Length fields");
  }

  std::vector<uint8_t> frame;
  frame.reserve(signed_length + macTagLength(security.algorithm));
  appendBe16(frame, app_id);
  appendBe16(frame, static_cast<uint16_t>(signed_length));
  appendBe16(frame, static_cast<uint16_t>(extension.size()));
  appendBe16(frame, static_cast<uint16_t>(kSecurityInfoFlag | (key_version & kKeyVersionMask)));
  frame.insert(frame.end(), extension.begin(), extension.end());
  frame.insert(frame.end(), application_payload.begin(), application_payload.end());

  const std::vector<uint8_t> tag = computeMac(
      security.algorithm, key, frame.data(), frame.size(), security.initialization_vector);
  frame.insert(frame.end(), tag.begin(), tag.end());
  return frame;
}

std::vector<uint8_t> buildGooseFrame(uint16_t app_id, uint16_t key_version,
                                     const GooseFields& goose,
                                     const ExtendedSecurityInfo& security,
                                     const KeyMaterial& key) {
  return buildFrame(app_id, key_version, security, encodeGoosePayload(goose), key);
}

std::vector<uint8_t> buildSvFrame(uint16_t app_id, uint16_t key_version,
                                  const SvFields& sv,
                                  const ExtendedSecurityInfo& security,
                                  const KeyMaterial& key) {
  return buildFrame(app_id, key_version, security, encodeSvPayload(sv), key);
}

std::vector<uint8_t> buildFrame(uint16_t app_id, uint16_t key_version,
                                const ExtendedSecurityInfo& security,
                                const std::vector<uint8_t>& application_payload,
                                const std::vector<uint8_t>& key_secret) {
  return buildFrame(app_id, key_version, security, application_payload,
                    KeyMaterial{key_secret});
}

std::vector<uint8_t> buildGooseFrame(uint16_t app_id, uint16_t key_version,
                                     const GooseFields& goose,
                                     const ExtendedSecurityInfo& security,
                                     const std::vector<uint8_t>& key_secret) {
  return buildGooseFrame(app_id, key_version, goose, security, KeyMaterial{key_secret});
}

std::vector<uint8_t> buildSvFrame(uint16_t app_id, uint16_t key_version,
                                  const SvFields& sv,
                                  const ExtendedSecurityInfo& security,
                                  const std::vector<uint8_t>& key_secret) {
  return buildSvFrame(app_id, key_version, sv, security, KeyMaterial{key_secret});
}

}  // namespace iec62351_6
