#pragma once

#include "ikev2_guard/ikev2_guard.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace ikev2test {

class ByteWriter {
public:
  void writeU8(std::uint8_t value) { buffer_.push_back(value); }

  void writeU16(std::uint16_t value) {
    buffer_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    buffer_.push_back(static_cast<std::uint8_t>(value & 0xffU));
  }

  void writeU32(std::uint32_t value) {
    buffer_.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffU));
    buffer_.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffU));
    buffer_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    buffer_.push_back(static_cast<std::uint8_t>(value & 0xffU));
  }

  void writeU64(std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      buffer_.push_back(static_cast<std::uint8_t>(
          (value >> static_cast<unsigned>(shift)) & 0xffULL));
    }
  }

  void writeBytes(const std::uint8_t* data, std::size_t length) {
    buffer_.insert(buffer_.end(), data, data + length);
  }

  void writeBytes(const std::vector<std::uint8_t>& bytes) {
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
  }

  const std::vector<std::uint8_t>& bytes() const { return buffer_; }
  std::vector<std::uint8_t> take() { return std::move(buffer_); }
  std::size_t size() const { return buffer_.size(); }

private:
  std::vector<std::uint8_t> buffer_;
};

inline std::vector<std::uint8_t> keyLengthAttribute(std::uint16_t bits) {
  ByteWriter writer;
  writer.writeU16(static_cast<std::uint16_t>(0x8000U | 14U)); // KEY_LENGTH
  writer.writeU16(2U);
  writer.writeU16(bits);
  return writer.take();
}

struct TransformSpec {
  std::uint8_t type = ikev2guard::kTransformEncryption;
  std::uint16_t id = 0;
  std::vector<std::uint8_t> attributes;
};

struct ProposalSpec {
  std::uint8_t number = 1;
  std::uint8_t protocol_id = 1; // 1=IKE, 3=ESP
  std::uint8_t spi_size = 0;
  std::vector<std::uint8_t> spi;
  std::vector<TransformSpec> transforms;
};

inline std::vector<std::uint8_t> buildSaBody(
    const std::vector<ProposalSpec>& proposals) {
  ByteWriter writer;
  for (std::size_t proposal_index = 0; proposal_index < proposals.size();
       ++proposal_index) {
    const ProposalSpec& proposal = proposals[proposal_index];
    std::vector<std::vector<std::uint8_t>> transform_blocks;
    std::size_t transforms_length = 0;
    for (std::size_t transform_index = 0;
         transform_index < proposal.transforms.size(); ++transform_index) {
      const TransformSpec& transform = proposal.transforms[transform_index];
      ByteWriter block;
      const std::uint8_t last_flag =
          (transform_index + 1U == proposal.transforms.size()) ? 0U : 1U;
      block.writeU8(last_flag);
      block.writeU8(0U); // reserved
      const std::uint16_t transform_length = static_cast<std::uint16_t>(
          8U + transform.attributes.size());
      block.writeU16(transform_length);
      block.writeU8(transform.type);
      block.writeU8(0U); // reserved
      block.writeU16(transform.id);
      block.writeBytes(transform.attributes);
      transform_blocks.push_back(block.take());
      transforms_length += transform_length;
    }

    const std::uint8_t proposal_last_flag =
        (proposal_index + 1U == proposals.size()) ? 0U : 1U;
    const std::uint16_t proposal_length = static_cast<std::uint16_t>(
        8U + proposal.spi.size() + transforms_length);
    writer.writeU8(proposal_last_flag);
    writer.writeU8(0U); // reserved
    writer.writeU16(proposal_length);
    writer.writeU8(proposal.number);
    writer.writeU8(proposal.protocol_id);
    writer.writeU8(proposal.spi_size);
    writer.writeU8(static_cast<std::uint8_t>(proposal.transforms.size()));
    writer.writeBytes(proposal.spi);
    for (const std::vector<std::uint8_t>& block : transform_blocks) {
      writer.writeBytes(block);
    }
  }
  return writer.take();
}

inline std::vector<std::uint8_t> buildNotifyBody(
    std::uint16_t notify_type, const std::vector<std::uint8_t>& data,
    std::uint8_t protocol_id = 0,
    const std::vector<std::uint8_t>& spi = {}) {
  ByteWriter writer;
  writer.writeU8(protocol_id);
  writer.writeU8(static_cast<std::uint8_t>(spi.size()));
  writer.writeU16(notify_type);
  writer.writeBytes(spi);
  writer.writeBytes(data);
  return writer.take();
}

inline std::vector<std::uint8_t> buildNonceBody(
    const std::vector<std::uint8_t>& nonce) {
  return nonce;
}

inline std::vector<std::uint8_t> buildKeBody(
    std::uint16_t dh_group, const std::vector<std::uint8_t>& key_data) {
  ByteWriter writer;
  writer.writeU16(dh_group);
  writer.writeU16(0U); // reserved
  writer.writeBytes(key_data);
  return writer.take();
}

inline std::vector<std::uint8_t> buildIdBody(std::uint8_t id_type,
                                             const std::vector<std::uint8_t>& id) {
  ByteWriter writer;
  writer.writeU8(id_type);
  writer.writeU8(0U);
  writer.writeU8(0U);
  writer.writeU8(0U);
  writer.writeBytes(id);
  return writer.take();
}

struct TsSpec {
  std::uint8_t ts_type = ikev2guard::kTsIpv4AddrRange;
  std::uint8_t ip_protocol = 0; // 0 = any
  std::uint16_t start_port = 0;
  std::uint16_t end_port = 65535;
  std::array<std::uint8_t, 16> start_address{};
  std::array<std::uint8_t, 16> end_address{};
};

inline TsSpec ipv4Ts(std::uint8_t s0, std::uint8_t s1, std::uint8_t s2,
                     std::uint8_t s3, std::uint8_t e0, std::uint8_t e1,
                     std::uint8_t e2, std::uint8_t e3,
                     std::uint16_t start_port = 0,
                     std::uint16_t end_port = 65535) {
  TsSpec spec;
  spec.ts_type = ikev2guard::kTsIpv4AddrRange;
  spec.start_port = start_port;
  spec.end_port = end_port;
  spec.start_address = {s0, s1, s2, s3, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 0, 0, 0};
  spec.end_address = {e0, e1, e2, e3, 0, 0, 0, 0,
                      0, 0, 0, 0, 0, 0, 0, 0};
  return spec;
}

inline TsSpec ipv6Ts(const std::array<std::uint8_t, 16>& start,
                     const std::array<std::uint8_t, 16>& end,
                     std::uint16_t start_port = 0,
                     std::uint16_t end_port = 65535) {
  TsSpec spec;
  spec.ts_type = ikev2guard::kTsIpv6AddrRange;
  spec.start_port = start_port;
  spec.end_port = end_port;
  spec.start_address = start;
  spec.end_address = end;
  return spec;
}

inline std::array<std::uint8_t, 16> ipv6Bytes(std::uint16_t group0,
                                               std::uint16_t group1,
                                               std::uint16_t group2,
                                               std::uint16_t group3,
                                               std::uint16_t group4,
                                               std::uint16_t group5,
                                               std::uint16_t group6,
                                               std::uint16_t group7) {
  std::array<std::uint8_t, 16> raw{};
  const std::uint16_t groups[8] = {group0, group1, group2, group3,
                                   group4, group5, group6, group7};
  for (unsigned int i = 0; i < 8U; ++i) {
    raw[i * 2U] = static_cast<std::uint8_t>((groups[i] >> 8) & 0xffU);
    raw[i * 2U + 1U] = static_cast<std::uint8_t>(groups[i] & 0xffU);
  }
  return raw;
}

inline std::vector<std::uint8_t> buildTsBody(const std::vector<TsSpec>& specs) {
  ByteWriter writer;
  writer.writeU8(static_cast<std::uint8_t>(specs.size()));
  writer.writeU8(0U);
  writer.writeU8(0U);
  writer.writeU8(0U);
  for (const TsSpec& spec : specs) {
    const std::size_t address_length =
        (spec.ts_type == ikev2guard::kTsIpv6AddrRange) ? 16U : 4U;
    const std::uint16_t selector_length =
        static_cast<std::uint16_t>(8U + 2U * address_length);
    writer.writeU8(spec.ts_type);
    writer.writeU8(spec.ip_protocol);
    writer.writeU16(selector_length);
    writer.writeU16(spec.start_port);
    writer.writeU16(spec.end_port);
    for (std::size_t i = 0; i < address_length; ++i) {
      writer.writeU8(spec.start_address[i]);
    }
    for (std::size_t i = 0; i < address_length; ++i) {
      writer.writeU8(spec.end_address[i]);
    }
  }
  return writer.take();
}

struct PayloadSpec {
  std::uint8_t type = 0;
  bool critical = false;
  std::vector<std::uint8_t> body;
};

struct IkeMessageSpec {
  std::uint64_t initiator_spi = 0x1122334455667788ULL;
  std::uint64_t responder_spi = 0U;
  std::uint8_t exchange_type = ikev2guard::kExchangeIkeSaInit;
  std::uint8_t flags = 0x08U; // Initiator bit
  std::uint32_t message_id = 0U;
  std::vector<PayloadSpec> payloads;
  bool prepend_non_esp_marker = false;

  // When non-zero, override the Length field instead of computing it.
  std::uint32_t length_override = 0U;
};

inline std::vector<std::uint8_t> buildIkeMessage(const IkeMessageSpec& spec) {
  std::uint32_t computed_length = static_cast<std::uint32_t>(
      ikev2guard::kIkeHeaderSize);
  for (const PayloadSpec& payload : spec.payloads) {
    computed_length += static_cast<std::uint32_t>(4U + payload.body.size());
  }
  const std::uint32_t length_field =
      (spec.length_override != 0U) ? spec.length_override : computed_length;

  ByteWriter writer;
  writer.writeU64(spec.initiator_spi);
  writer.writeU64(spec.responder_spi);
  writer.writeU8(spec.payloads.empty()
                     ? ikev2guard::kPayloadNone
                     : spec.payloads.front().type);
  writer.writeU8(ikev2guard::kIkeVersion);
  writer.writeU8(spec.exchange_type);
  writer.writeU8(spec.flags);
  writer.writeU32(spec.message_id);
  writer.writeU32(length_field);

  for (std::size_t i = 0; i < spec.payloads.size(); ++i) {
    const PayloadSpec& payload = spec.payloads[i];
    const std::uint8_t next_type =
        (i + 1U < spec.payloads.size()) ? spec.payloads[i + 1U].type
                                        : ikev2guard::kPayloadNone;
    writer.writeU8(next_type);
    writer.writeU8(payload.critical ? 0x80U : 0x00U);
    writer.writeU16(static_cast<std::uint16_t>(4U + payload.body.size()));
    writer.writeBytes(payload.body);
  }

  std::vector<std::uint8_t> message = writer.take();
  if (spec.prepend_non_esp_marker) {
    message.insert(message.begin(), 4U, 0x00U);
  }
  return message;
}

// Strong, modern SA proposal used by all positive fixtures.
inline ProposalSpec strongIkeProposal() {
  ProposalSpec proposal;
  proposal.protocol_id = 1; // IKE
  proposal.spi_size = 0;
  proposal.transforms = {
      TransformSpec{ikev2guard::kTransformEncryption,
                    ikev2guard::kEncrAesGcm16, {}},
      TransformSpec{ikev2guard::kTransformPrf,
                    ikev2guard::kPrfHmacSha256, {}},
      TransformSpec{ikev2guard::kTransformIntegrity,
                    ikev2guard::kIntegHmacSha256128, {}},
      TransformSpec{ikev2guard::kTransformDh,
                    ikev2guard::kDhEcp256, {}},
  };
  return proposal;
}

inline ProposalSpec strongEspProposal() {
  ProposalSpec proposal;
  proposal.protocol_id = 3; // ESP
  proposal.spi_size = 4;
  proposal.spi = {0xde, 0xad, 0xbe, 0xef};
  proposal.transforms = {
      TransformSpec{ikev2guard::kTransformEncryption,
                    ikev2guard::kEncrAesCbc,
                    keyLengthAttribute(256)}, // AES-CBC-256
      TransformSpec{ikev2guard::kTransformIntegrity,
                    ikev2guard::kIntegHmacSha256128, {}},
      TransformSpec{ikev2guard::kTransformDh,
                    ikev2guard::kDhEcp256, {}},
  };
  return proposal;
}

inline std::vector<std::uint8_t> deterministicNonce(std::uint8_t seed) {
  std::vector<std::uint8_t> nonce(32);
  for (std::size_t i = 0; i < nonce.size(); ++i) {
    nonce[i] = static_cast<std::uint8_t>(seed + static_cast<std::uint8_t>(i));
  }
  return nonce;
}

inline std::vector<std::uint8_t> deterministicKeData(std::uint8_t seed) {
  std::vector<std::uint8_t> data(32);
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] = static_cast<std::uint8_t>(seed + static_cast<std::uint8_t>(i * 2U));
  }
  return data;
}

} // namespace ikev2test
