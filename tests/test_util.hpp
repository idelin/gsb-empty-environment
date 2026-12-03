#pragma once

#include "nas5g/nas5g.hpp"

#include <cstdio>
#include <string>

namespace nas5g_test {

inline nas5g::Key128 makeKey(uint8_t seed) {
  nas5g::Key128 key{};
  for (uint8_t& byte : key) {
    byte = seed;
    seed = static_cast<uint8_t>(seed + 1);
  }
  return key;
}

inline nas5g::ByteVector hexBytes(const std::string& text) {
  nas5g::ByteVector bytes;
  for (size_t i = 0; i + 1 < text.size(); i += 2) {
    unsigned int value = 0;
    std::sscanf(text.c_str() + i, "%2x", &value);
    bytes.push_back(static_cast<uint8_t>(value));
  }
  return bytes;
}

inline nas5g::Key128 keyFromHex(const std::string& text) {
  nas5g::ByteVector bytes = hexBytes(text);
  nas5g::Key128 key{};
  for (size_t i = 0; i < key.size() && i < bytes.size(); ++i) {
    key[i] = bytes[i];
  }
  return key;
}

inline nas5g::NasSecurityContext makeContext(
    uint8_t seed = 0x20,
    nas5g::AlgorithmSelection selection = nas5g::AlgorithmSelection{},
    uint32_t firstCount = 0) {
  nas5g::NasSecurityContext context;
  context.establish(makeKey(seed), makeKey(static_cast<uint8_t>(seed + 0x40)),
                    selection, firstCount);
  return context;
}

inline nas5g::ProtectedMessageRequest makeProtectedRequest(
    const nas5g::NasSecurityContext& context,
    nas5g::ByteSpan inner, uint32_t count,
    nas5g::Direction direction = nas5g::Direction::Uplink,
    nas5g::SecurityHeaderType headerType =
        nas5g::SecurityHeaderType::IntegrityProtected) {
  nas5g::ProtectedMessageRequest request;
  request.direction = direction;
  request.headerType = headerType;
  request.count = count;
  request.kNasInt = context.knasInt;
  request.kNasEnc = context.knasEnc;
  request.algorithms = context.algorithms;
  request.innerMessage = inner;
  return request;
}

}  // namespace nas5g_test
