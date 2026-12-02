#include "ppp_lcp/packet.hpp"

#include <algorithm>

namespace ppp_lcp {

const char* lcpCodeName(LcpCode code) noexcept {
  switch (code) {
    case LcpCode::ConfigureRequest: return "Configure-Request";
    case LcpCode::ConfigureAck: return "Configure-Ack";
    case LcpCode::ConfigureNak: return "Configure-Nak";
    case LcpCode::ConfigureReject: return "Configure-Reject";
    case LcpCode::TerminateRequest: return "Terminate-Request";
    case LcpCode::TerminateAck: return "Terminate-Ack";
    case LcpCode::CodeReject: return "Code-Reject";
    case LcpCode::ProtocolReject: return "Protocol-Reject";
    case LcpCode::EchoRequest: return "Echo-Request";
    case LcpCode::EchoReply: return "Echo-Reply";
    case LcpCode::DiscardRequest: return "Discard-Request";
  }
  return "Unknown";
}

const char* lcpOptionTypeName(std::uint8_t type) noexcept {
  switch (static_cast<LcpOptionType>(type)) {
    case LcpOptionType::MaximumReceiveUnit: return "MRU";
    case LcpOptionType::AsyncControlCharacterMap: return "ACCM";
    case LcpOptionType::AuthenticationProtocol: return "Authentication-Protocol";
    case LcpOptionType::QualityProtocol: return "Quality-Protocol";
    case LcpOptionType::MagicNumber: return "Magic-Number";
    case LcpOptionType::ProtocolFieldCompression: return "Protocol-Field-Compression";
    case LcpOptionType::AddressControlCompression:
      return "Address-and-Control-Field-Compression";
  }
  return "Unknown-Option";
}

ByteVector LcpOption::encode() const {
  ByteVector result;
  const std::uint8_t encodedLength = static_cast<std::uint8_t>(value.size() + 2);
  result.push_back(type);
  result.push_back(length == 0 ? encodedLength : length);
  result.insert(result.end(), value.begin(), value.end());
  return result;
}

ByteVector encodeLcpOptions(const std::vector<LcpOption>& options) {
  ByteVector encoded;
  for (const LcpOption& option : options) {
    ByteVector optionBytes = option.encode();
    encoded.insert(encoded.end(), optionBytes.begin(), optionBytes.end());
  }
  return encoded;
}

LcpOption makeMruOption(std::uint16_t mru) {
  LcpOption option;
  option.type = static_cast<std::uint8_t>(LcpOptionType::MaximumReceiveUnit);
  option.length = 4;
  option.value.resize(2);
  option.value[0] = static_cast<std::uint8_t>((mru >> 8) & 0xFFU);
  option.value[1] = static_cast<std::uint8_t>(mru & 0xFFU);
  return option;
}

LcpOption makeAccmOption(std::uint32_t accm) {
  LcpOption option;
  option.type = static_cast<std::uint8_t>(LcpOptionType::AsyncControlCharacterMap);
  option.length = 6;
  writeBe32(option.value, accm);
  return option;
}

LcpOption makeMagicOption(std::uint32_t magic) {
  LcpOption option;
  option.type = static_cast<std::uint8_t>(LcpOptionType::MagicNumber);
  option.length = 6;
  writeBe32(option.value, magic);
  return option;
}

LcpOption makeAuthenticationOption(std::uint16_t protocol,
                                   const ByteVector& protocolData) {
  LcpOption option;
  option.type =
      static_cast<std::uint8_t>(LcpOptionType::AuthenticationProtocol);
  option.value.reserve(2 + protocolData.size());
  option.value.push_back(static_cast<std::uint8_t>((protocol >> 8) & 0xFFU));
  option.value.push_back(static_cast<std::uint8_t>(protocol & 0xFFU));
  option.value.insert(option.value.end(), protocolData.begin(),
                      protocolData.end());
  option.length = static_cast<std::uint8_t>(option.value.size() + 2);
  return option;
}

bool optionMruValue(const LcpOption& option, std::uint16_t& value) {
  if (option.type != static_cast<std::uint8_t>(LcpOptionType::MaximumReceiveUnit) ||
      option.length != 4 || option.value.size() != 2) {
    return false;
  }
  value = readBe16(option.value.data());
  return true;
}

bool optionAccmValue(const LcpOption& option, std::uint32_t& value) {
  if (option.type !=
          static_cast<std::uint8_t>(LcpOptionType::AsyncControlCharacterMap) ||
      option.length != 6 || option.value.size() != 4) {
    return false;
  }
  value = readBe32(option.value.data());
  return true;
}

bool optionMagicValue(const LcpOption& option, std::uint32_t& value) {
  if (option.type != static_cast<std::uint8_t>(LcpOptionType::MagicNumber) ||
      option.length != 6 || option.value.size() != 4) {
    return false;
  }
  value = readBe32(option.value.data());
  return true;
}

ByteVector LcpPacket::serialize() const {
  ByteVector result;
  const std::uint16_t length = static_cast<std::uint16_t>(4 + data.size());
  result.reserve(length);
  result.push_back(code);
  result.push_back(identifier);
  writeBe16(result, length);
  result.insert(result.end(), data.begin(), data.end());
  return result;
}

bool LcpPacket::parse(const ByteVector& bytes, LcpPacket& packet,
                     std::string* error) {
  auto fail = [&](const char* message) {
    if (error != nullptr) {
      *error = message;
    }
    return false;
  };

  if (bytes.size() < 4) {
    return fail("LCP packet is shorter than the fixed header");
  }

  const std::uint16_t declaredLength = readBe16(bytes.data() + 2);
  if (declaredLength < 4) {
    return fail("LCP Length is smaller than the fixed header");
  }
  if (declaredLength > bytes.size()) {
    return fail("LCP Length exceeds the received information field");
  }
  if (declaredLength != bytes.size()) {
    return fail("LCP Length does not exactly match the information field");
  }

  LcpPacket parsed;
  parsed.code = bytes[0];
  parsed.identifier = bytes[1];
  parsed.data.assign(bytes.begin() + 4, bytes.begin() + declaredLength);

  const LcpCode code = static_cast<LcpCode>(parsed.code);
  if (code == LcpCode::ConfigureRequest || code == LcpCode::ConfigureAck ||
      code == LcpCode::ConfigureNak || code == LcpCode::ConfigureReject) {
    std::size_t offset = 0;
    while (offset < parsed.data.size()) {
      if (parsed.data.size() - offset < 2) {
        return fail("truncated LCP configuration option header");
      }
      const std::uint8_t type = parsed.data[offset];
      const std::uint8_t optionLength = parsed.data[offset + 1];
      if (optionLength < 2) {
        return fail("LCP configuration option length is invalid");
      }
      const std::size_t optionEnd = offset + optionLength;
      if (optionEnd > parsed.data.size()) {
        return fail("LCP configuration option overruns the packet");
      }
      LcpOption option;
      option.type = type;
      option.length = optionLength;
      option.value.assign(parsed.data.data() + offset + 2,
                          parsed.data.data() + optionEnd);
      parsed.options.push_back(std::move(option));
      offset = optionEnd;
    }
  }

  packet = std::move(parsed);
  return true;
}

LcpPacket LcpPacket::makeConfigure(LcpCode code, std::uint8_t identifier,
                                   const std::vector<LcpOption>& options) {
  LcpPacket packet;
  packet.code = static_cast<std::uint8_t>(code);
  packet.identifier = identifier;
  packet.options = options;
  packet.data = encodeLcpOptions(options);
  return packet;
}

LcpPacket LcpPacket::makeControl(LcpCode code, std::uint8_t identifier,
                                 ByteVector data) {
  LcpPacket packet;
  packet.code = static_cast<std::uint8_t>(code);
  packet.identifier = identifier;
  packet.data = std::move(data);
  return packet;
}

LcpPacket LcpPacket::makeTerminateAck(std::uint8_t identifier,
                                      ByteVector data) {
  return makeControl(LcpCode::TerminateAck, identifier, std::move(data));
}

}  // namespace ppp_lcp
