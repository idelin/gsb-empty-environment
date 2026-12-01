#include "parser.hpp"

#include "byte_reader.hpp"

#include <array>
#include <cstdio>
#include <utility>

namespace ikev2guard::detail {

namespace {

std::uint16_t be16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(p[0]) << 8) |
      static_cast<std::uint16_t>(p[1]));
}

bool isKnownPayloadType(std::uint8_t type) {
  switch (type) {
    case kPayloadSa:
    case kPayloadKeyExchange:
    case kPayloadIdi:
    case kPayloadIdr:
    case kPayloadCert:
    case kPayloadCertReq:
    case kPayloadHash:
    case kPayloadNonce:
    case kPayloadNotify:
    case kPayloadDelete:
    case kPayloadVendorId:
    case kPayloadTsi:
    case kPayloadTsr:
    case kPayloadEncrypted:
    case kPayloadFragment:
      return true;
    default:
      return false;
  }
}

bool isCorePayloadType(std::uint8_t type) {
  return type == kPayloadSa || type == kPayloadKeyExchange ||
         type == kPayloadNonce || type == kPayloadIdi ||
         type == kPayloadIdr || type == kPayloadTsi ||
         type == kPayloadTsr;
}

ParseOutcome fail(ErrorCode code, std::string detail) {
  ParseOutcome outcome;
  outcome.code = code;
  outcome.detail = std::move(detail);
  return outcome;
}

bool parseSaPayload(const std::uint8_t* body, std::size_t body_length,
                    SaPayloadInfo& sa, ErrorCode& error_code,
                    std::string& detail) {
  std::size_t position = 0;

  while (position < body_length) {
    if (body_length - position < 8U) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal substructure header truncated";
      return false;
    }

    const std::uint8_t last_flag = body[position];
    const std::uint16_t proposal_length = be16(body + position + 2);
    const std::uint8_t proposal_number = body[position + 4];
    const std::uint8_t protocol_id = body[position + 5];
    const std::uint8_t spi_size = body[position + 6];
    const std::uint8_t num_transforms = body[position + 7];

    if (last_flag > 1U) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal Last Substruc flag must be 0 or 1";
      return false;
    }
    if (proposal_length < 8U) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal length smaller than its 8-byte header";
      return false;
    }
    const std::size_t proposal_end = position + proposal_length;
    if (proposal_end > body_length) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal length extends past the SA payload";
      return false;
    }
    if (protocol_id != 1U && protocol_id != 2U && protocol_id != 3U) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal Protocol ID is not IKE/AH/ESP";
      return false;
    }
    if (num_transforms == 0U) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal contains zero Transform substructures";
      return false;
    }
    if (8U + static_cast<std::size_t>(spi_size) > proposal_length) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal SPI size does not fit the proposal length";
      return false;
    }

    ProposalInfo proposal;
    proposal.last_substruc = last_flag;
    proposal.length = proposal_length;
    proposal.number = proposal_number;
    proposal.protocol_id = protocol_id;
    proposal.spi_size = spi_size;
    proposal.num_transforms = num_transforms;
    if (spi_size != 0U) {
      proposal.spi.assign(body + position + 8,
                          body + position + 8 + spi_size);
    }

    std::size_t transform_position = position + 8U + spi_size;

    for (unsigned int transform_index = 0;
         transform_index < num_transforms; ++transform_index) {
      if (proposal_end - transform_position < 8U) {
        error_code = ErrorCode::MalformedTransform;
        detail = "Transform header truncated or Transform count exceeds "
                 "Proposal length";
        return false;
      }

      const std::uint8_t transform_last = body[transform_position];
      const std::uint16_t transform_length =
          be16(body + transform_position + 2);
      const std::uint8_t transform_type = body[transform_position + 4];
      const std::uint16_t transform_id = be16(body + transform_position + 6);

      if (transform_last > 1U) {
        error_code = ErrorCode::MalformedTransform;
        detail = "Transform Last Substruc flag must be 0 or 1";
        return false;
      }
      if (transform_length < 8U) {
        error_code = ErrorCode::MalformedTransform;
        detail = "Transform length smaller than its 8-byte header";
        return false;
      }
      const std::size_t transform_end = transform_position + transform_length;
      if (transform_end > proposal_end) {
        error_code = ErrorCode::MalformedTransform;
        detail = "Transform length extends past the Proposal";
        return false;
      }

      // Walk Transform Attributes so the Transform length closure is
      // verified for both attribute encodings (format bit set/unset).
      std::size_t attribute_position = transform_position + 8U;
      while (attribute_position < transform_end) {
        if (transform_end - attribute_position < 4U) {
          error_code = ErrorCode::MalformedTransform;
          detail = "Transform Attribute header truncated";
          return false;
        }
        const std::uint16_t attribute_type =
            be16(body + attribute_position);
        if ((attribute_type & 0x8000U) != 0U) {
          const std::uint16_t attribute_length =
              be16(body + attribute_position + 2);
          const std::size_t value_start = attribute_position + 4U;
          if (attribute_length > transform_end - value_start) {
            error_code = ErrorCode::MalformedTransform;
            detail = "Transform Attribute value extends past the Transform";
            return false;
          }
          attribute_position = value_start + attribute_length;
        } else {
          // Format bit clear: the following 16 bits are the inline value.
          attribute_position += 4U;
        }
      }
      if (attribute_position != transform_end) {
        error_code = ErrorCode::MalformedTransform;
        detail = "Transform attributes do not close at Transform length";
        return false;
      }

      const bool expects_last =
          (transform_index + 1U == static_cast<unsigned>(num_transforms));
      const bool is_last = (transform_last == 0U);
      if (is_last != expects_last) {
        error_code = ErrorCode::MalformedTransform;
        detail = "Transform Last Substruc marker is inconsistent with the "
                 "Number Transforms count";
        return false;
      }

      TransformInfo transform;
      transform.last_substruc = transform_last;
      transform.length = transform_length;
      transform.type = transform_type;
      transform.id = transform_id;
      proposal.transforms.push_back(transform);

      transform_position = transform_end;
    }

    if (transform_position != proposal_end) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Declared Transforms do not close the Proposal length";
      return false;
    }

    const bool proposal_is_last = (last_flag == 0U);
    position = proposal_end;
    if (proposal_is_last && position != body_length) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal Last Substruc=0 but trailing Proposal bytes remain";
      return false;
    }
    if (!proposal_is_last && position == body_length) {
      error_code = ErrorCode::MalformedProposal;
      detail = "Proposal Last Substruc=1 but the SA payload has ended";
      return false;
    }

    sa.proposals.push_back(std::move(proposal));
  }

  return true;
}

bool parseNotifyPayload(const std::uint8_t* body, std::size_t body_length,
                        NotifyInfo& notify, ErrorCode& error_code,
                        std::string& detail) {
  if (body_length < 4U) {
    error_code = ErrorCode::PayloadLengthTooSmall;
    detail = "Notify payload is shorter than its 4-byte fixed header";
    return false;
  }

  notify.protocol_id = body[0];
  notify.spi_size = body[1];
  notify.notify_type = be16(body + 2);

  const std::size_t spi_start = 4U;
  if (static_cast<std::size_t>(notify.spi_size) > body_length - spi_start) {
    error_code = ErrorCode::PayloadLengthTooSmall;
    detail = "Notify SPI extends past the payload";
    return false;
  }
  if (notify.spi_size != 0U) {
    notify.spi.assign(body + spi_start, body + spi_start + notify.spi_size);
  }
  const std::size_t data_start = spi_start + notify.spi_size;
  notify.data.assign(body + data_start, body + body_length);
  return true;
}

bool parseTsPayload(const std::uint8_t* body, std::size_t body_length,
                    TsPayloadInfo& ts_payload, ErrorCode& error_code,
                    std::string& detail) {
  if (body_length < 4U) {
    error_code = ErrorCode::TsPayloadMalformed;
    detail = "Traffic Selector payload header truncated";
    return false;
  }

  const std::uint8_t selector_count = body[0];
  std::size_t position = 4U; // Number of TSs (1) + reserved (3)

  for (unsigned int index = 0; index < selector_count; ++index) {
    if (body_length - position < 8U) {
      error_code = ErrorCode::TsPayloadMalformed;
      detail = "Traffic Selector header truncated";
      return false;
    }

    const std::uint8_t ts_type = body[position];
    const std::uint8_t ip_protocol = body[position + 1];
    const std::uint16_t selector_length = be16(body + position + 2);
    const std::uint16_t start_port = be16(body + position + 4);
    const std::uint16_t end_port = be16(body + position + 6);

    if (selector_length < 8U) {
      error_code = ErrorCode::TsPayloadMalformed;
      detail = "Traffic Selector length smaller than its 8-byte header";
      return false;
    }
    const std::size_t selector_end = position + selector_length;
    if (selector_end > body_length) {
      error_code = ErrorCode::TsPayloadMalformed;
      detail = "Traffic Selector length extends past the TS payload";
      return false;
    }

    TrafficSelector selector;
    selector.ts_type = ts_type;
    selector.ip_protocol = ip_protocol;
    selector.selector_length = selector_length;
    selector.start_port = start_port;
    selector.end_port = end_port;

    if (ts_type == kTsIpv4AddrRange) {
      if (selector_length != 16U) {
        error_code = ErrorCode::TsPayloadMalformed;
        detail = "IPv4 Traffic Selector length must be exactly 16";
        return false;
      }
      std::array<std::uint8_t, 4> start{};
      std::array<std::uint8_t, 4> end{};
      for (unsigned int i = 0; i < 4U; ++i) {
        start[i] = body[position + 8U + i];
        end[i] = body[position + 12U + i];
      }
      selector.start_address = IpAddress::ipv4(start);
      selector.end_address = IpAddress::ipv4(end);
    } else if (ts_type == kTsIpv6AddrRange) {
      if (selector_length != 40U) {
        error_code = ErrorCode::TsPayloadMalformed;
        detail = "IPv6 Traffic Selector length must be exactly 40";
        return false;
      }
      std::array<std::uint8_t, 16> start{};
      std::array<std::uint8_t, 16> end{};
      for (unsigned int i = 0; i < 16U; ++i) {
        start[i] = body[position + 8U + i];
        end[i] = body[position + 24U + i];
      }
      selector.start_address = IpAddress::ipv6(start);
      selector.end_address = IpAddress::ipv6(end);
    } else {
      error_code = ErrorCode::TsTypeUnsupported;
      detail = "Only IPv4/IPv6 address-range Traffic Selectors are supported";
      return false;
    }

    ts_payload.selectors.push_back(selector);
    position = selector_end;
  }

  if (position != body_length) {
    error_code = ErrorCode::TsPayloadMalformed;
    detail = "Traffic Selector chain does not close at the payload length";
    return false;
  }
  return true;
}

bool parsePayloadBody(std::uint8_t type, bool is_first_payload,
                      bool critical,
                     const std::uint8_t* body, std::size_t body_length,
                     ParsedMessage& message, ErrorCode& error_code,
                     std::string& detail) {
  switch (type) {
    case kPayloadSa: {
      if (body_length == 0U) {
        error_code = ErrorCode::MalformedSaPayload;
        detail = "SA payload has no Proposal substructures";
        return false;
      }
      return parseSaPayload(body, body_length, message.sa, error_code, detail);
    }
    case kPayloadKeyExchange: {
      if (body_length < 4U) {
        error_code = ErrorCode::PayloadLengthTooSmall;
        detail = "KE payload is shorter than its 4-byte fixed header";
        return false;
      }
      auto ke = std::make_unique<KeyExchangeInfo>();
      ke->dh_group = be16(body);
      ke->key_data.assign(body + 4, body + body_length);
      message.key_exchange = std::move(ke);
      return true;
    }
    case kPayloadNonce: {
      auto nonce = std::make_unique<NonceInfo>();
      nonce->data.assign(body, body + body_length);
      message.nonce = std::move(nonce);
      return true;
    }
    case kPayloadIdi:
    case kPayloadIdr: {
      if (body_length < 1U) {
        error_code = ErrorCode::PayloadLengthTooSmall;
        detail = "ID payload is missing the ID Type byte";
        return false;
      }
      auto identity = std::make_unique<IdentityInfo>();
      identity->id_type = body[0];
      identity->data.assign(body + 1, body + body_length);
      if (type == kPayloadIdi) {
        message.idi = std::move(identity);
      } else {
        message.idr = std::move(identity);
      }
      return true;
    }
    case kPayloadNotify: {
      auto notify = std::make_unique<NotifyInfo>();
      notify->critical = critical;
      if (!parseNotifyPayload(body, body_length, *notify, error_code,
                              detail)) {
        return false;
      }
      message.notifies.push_back(*notify);
      if (is_first_payload) {
        message.leading_notify = std::make_unique<NotifyInfo>(*notify);
      }
      return true;
    }
    case kPayloadTsi:
    case kPayloadTsr: {
      auto ts = std::make_unique<TsPayloadInfo>();
      if (!parseTsPayload(body, body_length, *ts, error_code, detail)) {
        return false;
      }
      if (type == kPayloadTsi) {
        message.tsi = std::move(ts);
      } else {
        message.tsr = std::move(ts);
      }
      return true;
    }
    default:
      // Known-but-unmodeled payloads (CERT, HASH, DELETE, VendorID,
      // ENCRYPTED, FRAGMENT) are accepted after generic framing checks;
      // their inner bytes are not interpreted at this gate stage.
      return true;
  }
}

} // namespace

ParseOutcome parseIkeMessage(const std::uint8_t* data, std::size_t length) {
  if (data == nullptr || length < kIkeHeaderSize) {
    return fail(ErrorCode::IkeHeaderTruncated,
                "IKEv2 header requires 28 bytes");
  }

  ByteReader reader(data, length);
  ParsedMessage message;
  IkeHeader& header = message.header;

  if (!reader.readU64(header.initiator_spi) ||
      !reader.readU64(header.responder_spi) ||
      !reader.readU8(header.next_payload) ||
      !reader.readU8(header.version) ||
      !reader.readU8(header.exchange_type) ||
      !reader.readU8(header.flags) ||
      !reader.readU32(header.message_id) ||
      !reader.readU32(header.length)) {
    return fail(ErrorCode::IkeHeaderTruncated, "IKEv2 header read failed");
  }

  if (header.version != kIkeVersion) {
    return fail(ErrorCode::BadVersion,
                "IKEv2 Version must be 0x20 (major=2, minor=0)");
  }
  if (header.length < kIkeHeaderSize) {
    return fail(ErrorCode::LengthBelowHeader,
                "IKEv2 Length field is smaller than 28");
  }
  if (static_cast<std::size_t>(header.length) != length) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer),
                  "IKEv2 Length=%u does not match IKE buffer length=%zu",
                  static_cast<unsigned>(header.length), length);
    return fail(ErrorCode::LengthMismatch, buffer);
  }
  if (header.exchange_type != kExchangeIkeSaInit &&
      header.exchange_type != kExchangeIkeAuth &&
      header.exchange_type != kExchangeCreateChildSa &&
      header.exchange_type != kExchangeInformational) {
    return fail(ErrorCode::UnknownExchangeType,
                "Unsupported IKEv2 Exchange Type");
  }

  std::array<unsigned int, 256> core_counts{};
  std::size_t position = kIkeHeaderSize;
  std::uint8_t expected_type = header.next_payload;

  while (expected_type != kPayloadNone) {
    if (length - position < 4U) {
      return fail(ErrorCode::PayloadHeaderTruncated,
                  "Payload generic header (4 bytes) is truncated");
    }

    const std::uint8_t next_payload_type = data[position];
    const std::uint8_t critical_byte = data[position + 1];
    const bool critical = (critical_byte & 0x80U) != 0;
    const std::uint16_t declared_length = be16(data + position + 2);
    const std::size_t payload_length = declared_length;
    const std::uint8_t this_type = expected_type;
    const bool known = isKnownPayloadType(this_type);

    if (payload_length < 4U) {
      return fail(ErrorCode::PayloadLengthTooSmall,
                  "Payload Length field is smaller than 4");
    }
    if (position + payload_length > length) {
      return fail(ErrorCode::PayloadOutOfBounds,
                  "Payload extends beyond the IKEv2 Length boundary");
    }
    if (!known && critical) {
      return fail(ErrorCode::UnknownCriticalPayload,
                  "Unknown payload type with Critical bit set; RFC 7296 "
                  "requires fail-closed rejection");
    }
    if (isCorePayloadType(this_type)) {
      const unsigned int count = ++core_counts[this_type];
      if (count > 1U) {
        return fail(ErrorCode::DuplicateCorePayload,
                    "Core payload type appears more than once in the chain");
      }
    }

    const std::uint8_t* body = data + position + 4U;
    const std::size_t body_length = payload_length - 4U;
    ErrorCode body_error = ErrorCode::Ok;
    std::string body_detail;
    const bool is_first = message.payloads.empty();
    if (!parsePayloadBody(this_type, is_first, critical, body, body_length,
                          message,
                          body_error, body_detail)) {
      return fail(body_error, std::move(body_detail));
    }

    PayloadRecord record;
    record.type = this_type;
    record.critical = critical;
    record.length = declared_length;
    record.offset = position;
    record.known = known;
    message.payloads.push_back(record);

    position += payload_length;
    expected_type = next_payload_type;
  }

  if (position != length) {
    return fail(ErrorCode::ChainLengthNotClosed,
                "Next-Payload chain does not close exactly at the IKEv2 "
                "Length boundary");
  }

  ParseOutcome outcome;
  outcome.code = ErrorCode::Ok;
  outcome.message = std::move(message);
  return outcome;
}

} // namespace ikev2guard::detail
