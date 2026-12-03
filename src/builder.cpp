#include "nas5g/builder.hpp"

#include "nas5g/bytes.hpp"
#include "nas5g/eia2.hpp"
#include "nas5g/message.hpp"
#include "nas5g/nea2.hpp"

#include <stdexcept>

namespace nas5g {

ByteVector buildProtectedNasMessage(const ProtectedMessageRequest& request) {
  const uint8_t sht = static_cast<uint8_t>(request.headerType);
  if (sht > 0x04) {
    throw std::invalid_argument("security header type must be in 0..4");
  }
  if (request.innerMessage.size() < 3 || request.innerMessage[0] != kEpd5gmm) {
    throw std::invalid_argument(
        "inner message must be a complete 5GMM NAS message starting with 0x7E");
  }
  if (request.algorithms.integrity != IntegrityAlgorithm::EIA2_AesCmac) {
    throw std::runtime_error(
        "builder only supports 128-NIA2 (AES-CMAC) integrity in this build");
  }

  bool ciphered =
      request.headerType ==
          SecurityHeaderType::IntegrityProtectedAndCiphered ||
      request.headerType ==
          SecurityHeaderType::IntegrityProtectedAndCipheredWithNewContext;

  ByteVector inner(request.innerMessage.data(),
                   request.innerMessage.data() + request.innerMessage.size());
  if (ciphered) {
    if (request.algorithms.cipher == CipherAlgorithm::NEA2_AesCtr) {
      applyNasNea2(request.kNasEnc, request.count, request.direction,
                   inner.data(), inner.size());
    } else if (request.algorithms.cipher == CipherAlgorithm::Null) {
      // NEA0: no ciphering; the inner bytes remain plaintext.
    } else {
      throw std::runtime_error(
          "builder only supports 128-NEA2 (AES-CTR) and NEA0 ciphering");
    }
  }

  ByteVector pdu;
  pdu.reserve(10 + inner.size());
  pdu.push_back(kEpd5gmm);
  pdu.push_back(sht & 0x0F);

  size_t macOffset = pdu.size();
  pdu.insert(pdu.end(), 4, 0x00);  // MAC placeholder, zeroed for calculation

  size_t countOffset = pdu.size();
  uint8_t countBytes[4];
  writeBe32(countBytes, request.count);
  pdu.insert(pdu.end(), countBytes, countBytes + 4);
  (void)countOffset;

  pdu.insert(pdu.end(), inner.begin(), inner.end());

  uint8_t mac[kNasMacLength];
  computeNasEia2Mac4(request.kNasInt, request.count, request.direction,
                     pdu.data(), pdu.size(), mac);
  std::memcpy(pdu.data() + macOffset, mac, kNasMacLength);

  return pdu;
}

ByteVector buildSecurityModeCompleteInner(ByteSpan informationElements) {
  return buildPlainNasMessage(kMsgSecurityModeComplete, informationElements);
}

ByteVector buildSecurityModeCommandInner(AlgorithmSelection selection,
                                         ByteSpan trailingIes) {
  ByteVector inner = buildPlainNasMessage(kMsgSecurityModeCommand);
  inner.push_back(encodeNasSecurityAlgorithms(selection.integrity,
                                             selection.cipher));
  inner.insert(inner.end(), trailingIes.data(),
               trailingIes.data() + trailingIes.size());
  return inner;
}

}  // namespace nas5g
