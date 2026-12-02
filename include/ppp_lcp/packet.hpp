#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ppp_lcp/framing.hpp"

namespace ppp_lcp {

enum class LcpCode : std::uint8_t {
  ConfigureRequest = 1,
  ConfigureAck = 2,
  ConfigureNak = 3,
  ConfigureReject = 4,
  TerminateRequest = 5,
  TerminateAck = 6,
  CodeReject = 7,
  ProtocolReject = 8,
  EchoRequest = 9,
  EchoReply = 10,
  DiscardRequest = 11,
};

enum class LcpOptionType : std::uint8_t {
  MaximumReceiveUnit = 1,
  AsyncControlCharacterMap = 2,
  AuthenticationProtocol = 3,
  QualityProtocol = 4,
  MagicNumber = 5,
  ProtocolFieldCompression = 7,
  AddressControlCompression = 8,
};

const char* lcpCodeName(LcpCode code) noexcept;
const char* lcpOptionTypeName(std::uint8_t type) noexcept;

struct LcpOption {
  std::uint8_t type = 0;
  std::uint8_t length = 2;  // Includes type and length octets.
  ByteVector value;

  ByteVector encode() const;
  bool valid() const noexcept {
    return length >= 2 &&
           value.size() == static_cast<std::size_t>(length - 2);
  }
};

ByteVector encodeLcpOptions(const std::vector<LcpOption>& options);

LcpOption makeMruOption(std::uint16_t mru);
LcpOption makeAccmOption(std::uint32_t accm);
LcpOption makeMagicOption(std::uint32_t magic);
LcpOption makeAuthenticationOption(std::uint16_t protocol,
                                   const ByteVector& protocolData = {});

bool optionMruValue(const LcpOption& option, std::uint16_t& value);
bool optionAccmValue(const LcpOption& option, std::uint32_t& value);
bool optionMagicValue(const LcpOption& option, std::uint32_t& value);

struct LcpPacket {
  std::uint8_t code = static_cast<std::uint8_t>(LcpCode::ConfigureRequest);
  std::uint8_t identifier = 0;
  ByteVector data;
  std::vector<LcpOption> options;

  ByteVector serialize() const;

  // Strictly parses an LCP Information field. The Length field must equal the
  // supplied byte count and configuration options must be self-consistent.
  static bool parse(const ByteVector& bytes, LcpPacket& packet,
                    std::string* error = nullptr);

  static LcpPacket makeConfigure(LcpCode code, std::uint8_t identifier,
                                 const std::vector<LcpOption>& options);
  static LcpPacket makeControl(LcpCode code, std::uint8_t identifier,
                              ByteVector data = {});
  static LcpPacket makeTerminateAck(std::uint8_t identifier,
                                    ByteVector data = {});
};

}  // namespace ppp_lcp
