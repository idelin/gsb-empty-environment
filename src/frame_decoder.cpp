#include "trillsec/frame_decoder.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace trillsec {

namespace {

std::string hex4(uint16_t value) {
  static const char kDigits[] = "0123456789ABCDEF";
  std::string text(4, '0');
  for (int i = 0; i < 4; ++i) {
    const unsigned shift = static_cast<unsigned>(12 - 4 * i);
    text[static_cast<size_t>(i)] =
        kDigits[(static_cast<unsigned>(value) >> shift) & 0x0FU];
  }
  return text;
}

VerifyResult makeRejection(TrillError code, std::string message,
                           const DecodedFrame& partial) {
  VerifyResult result;
  result.error = code;
  result.message = std::move(message);
  result.frame = partial;
  return result;
}

} // namespace

VerifyResult decodeFrame(const uint8_t* frame, size_t length) {
  DecodedFrame decoded;

  if (length < 14U) {
    return makeRejection(TrillError::FrameTooShort,
                         "frame shorter than 14-byte outer Ethernet header",
                         decoded);
  }

  for (size_t i = 0; i < 6U; ++i) {
    decoded.outerDst.octets[i] = frame[i];
    decoded.outerSrc.octets[i] = frame[6U + i];
  }

  uint16_t outerEtherType = readBe16(frame + 12U);
  size_t trillOffset = 14U;

  if (outerEtherType == kDot1qEtherType) {
    if (length < 18U) {
      return makeRejection(TrillError::OuterVlanTagMalformed,
                           "truncated outer 802.1Q VLAN tag", decoded);
    }
    decoded.outerVlanTagged = true;
    decoded.outerVlanTci = readBe16(frame + 14U);
    outerEtherType = readBe16(frame + 16U);
    trillOffset = 18U;
  } else if (outerEtherType != kTrillEtherType) {
    return makeRejection(
        TrillError::OuterEtherTypeMismatch,
        "outer EtherType 0x" + hex4(outerEtherType) +
            " is not TRILL 0x22F3",
        decoded);
  }

  if (outerEtherType != kTrillEtherType) {
    return makeRejection(
        TrillError::OuterEtherTypeMismatch,
        "EtherType after outer VLAN tag is 0x" + hex4(outerEtherType) +
            ", expected TRILL 0x22F3",
        decoded);
  }
  decoded.outerEtherType = outerEtherType;
  decoded.trillHeaderOffset = trillOffset;

  if (length - trillOffset < 6U) {
    return makeRejection(TrillError::TrillHeaderTooShort,
                         "fewer than 6 bytes for the TRILL header", decoded);
  }

  const uint8_t* trill = frame + trillOffset;
  const uint16_t firstWord = readBe16(trill);
  decoded.version = static_cast<uint8_t>((firstWord >> 14) & 0x3U);
  decoded.reservedBits = static_cast<uint8_t>((firstWord >> 12) & 0x3U);
  decoded.multiDestination = (firstWord & 0x0800U) != 0U;
  decoded.opLength = static_cast<uint8_t>((firstWord >> 6) & 0x1FU);
  decoded.hopCount = static_cast<uint8_t>(firstWord & 0x003FU);
  decoded.egressNickname = readBe16(trill + 2U);
  decoded.ingressNickname = readBe16(trill + 4U);

  if (decoded.version != 0U) {
    return makeRejection(TrillError::BadVersion,
                         "TRILL Version field is " +
                             std::to_string(decoded.version) + ", expected 0",
                         decoded);
  }
  if (decoded.reservedBits != 0U) {
    return makeRejection(TrillError::BadReservedBits,
                         "TRILL Reserved bits are nonzero", decoded);
  }
  if (decoded.hopCount == 0U) {
    return makeRejection(TrillError::HopCountZero,
                         "Hop Count is zero; frame must be dropped immediately",
                         decoded);
  }

  if (isReservedNickname(decoded.ingressNickname)) {
    return makeRejection(
        TrillError::ReservedNickname,
        "illegal reserved Ingress Nickname 0x" +
            hex4(decoded.ingressNickname),
        decoded);
  }
  if (!decoded.multiDestination &&
      isReservedNickname(decoded.egressNickname)) {
    return makeRejection(
        TrillError::ReservedNickname,
        "illegal reserved Egress Nickname 0x" +
            hex4(decoded.egressNickname),
        decoded);
  }
  if (!decoded.multiDestination &&
      decoded.ingressNickname == decoded.egressNickname) {
    return makeRejection(
        TrillError::UnicastIngressEgressEqual,
        "unicast frame has equal Ingress and Egress Nickname 0x" +
            hex4(decoded.ingressNickname),
        decoded);
  }

  const size_t headerEnd = trillOffset + 6U;
  const size_t optionsAreaLength = static_cast<size_t>(decoded.opLength) * 4U;
  decoded.optionsAreaLength = optionsAreaLength;
  size_t optionsEnd = headerEnd;

  if (optionsAreaLength > 0U) {
    if (length - headerEnd < optionsAreaLength) {
      return makeRejection(
          TrillError::OptionsAreaTruncated,
          "Op-Length " + std::to_string(decoded.opLength) +
              " declares " + std::to_string(optionsAreaLength) +
              " option bytes but the frame ends early",
          decoded);
    }

    decoded.hasOptions = true;
    decoded.flagsWord = readBe32(frame + headerEnd);
    decoded.chbhSummary = (decoded.flagsWord & kFlagChbhSummary) != 0U;
    decoded.citeSummary = (decoded.flagsWord & kFlagCiteSummary) != 0U;
    decoded.crsvsSummary = (decoded.flagsWord & kFlagCrsvsSummary) != 0U;
    decoded.criticalChannelAlert =
        (decoded.flagsWord & kFlagCriticalChannelAlert) != 0U;
    decoded.nonCriticalChannelAlert =
        (decoded.flagsWord & kFlagNonCriticalChannelAlert) != 0U;

    const size_t areaEnd = headerEnd + optionsAreaLength;
    size_t cursor = headerEnd + 4U; // skip the Option Flags word

    while (cursor < areaEnd) {
      if (areaEnd - cursor < 2U) {
        return makeRejection(
            TrillError::OptionsAlignmentViolation,
            "options area ends with a non-4-byte-aligned TLV header fragment",
            decoded);
      }

      const uint8_t headerByte0 = frame[cursor];
      const uint8_t headerByte1 = frame[cursor + 1U];

      OptionTlv option;
      option.ingressToEgress = (headerByte0 & 0x80U) != 0U; // IE bit
      option.critical = (headerByte0 & 0x40U) == 0U;         // NC bit == 0
      option.type = static_cast<uint8_t>(
          ((static_cast<uint16_t>(headerByte0) & 0x3FU) << 2) |
          ((static_cast<uint16_t>(headerByte1) >> 6) & 0x03U));
      option.mutableExtension = (headerByte1 & 0x20U) != 0U; // MU bit
      option.lengthUnits = static_cast<uint8_t>(headerByte1 & 0x1FU);

      if (option.lengthUnits == 0U || option.lengthUnits == 31U) {
        return makeRejection(
            TrillError::OptionLengthReserved,
            "TLV type 0x" + formatHexByte(option.type) +
                " carries reserved Length units " +
                std::to_string(option.lengthUnits),
            decoded);
      }

      const size_t tlvLength =
          static_cast<size_t>(option.lengthUnits) * 4U;
      if (cursor + tlvLength > areaEnd) {
        return makeRejection(
            TrillError::OptionTlvTruncated,
            "TLV type 0x" + formatHexByte(option.type) +
                " length " + std::to_string(tlvLength) +
                " exceeds the Op-Length options boundary",
            decoded);
      }

      option.value.assign(frame + cursor + 2U, frame + cursor + tlvLength);
      decoded.options.push_back(std::move(option));
      cursor += tlvLength;
    }

    if (cursor != areaEnd) {
      return makeRejection(TrillError::OptionsAlignmentViolation,
                           "options TLV walk did not consume the full "
                           "Op-Length*4 area",
                           decoded);
    }
    optionsEnd = areaEnd;
  }

  const size_t innerOffset = optionsEnd;
  decoded.innerFrameOffset = innerOffset;
  decoded.innerFrameLength = length - innerOffset;

  if (length - innerOffset < 14U) {
    return makeRejection(TrillError::InnerHeaderTooShort,
                         "fewer than 14 bytes for the inner Ethernet header",
                         decoded);
  }

  for (size_t i = 0; i < 6U; ++i) {
    decoded.innerDst.octets[i] = frame[innerOffset + i];
    decoded.innerSrc.octets[i] = frame[innerOffset + 6U + i];
  }

  const uint16_t innerTpid = readBe16(frame + innerOffset + 12U);

  if (innerTpid == kDot1qEtherType) {
    if (length - innerOffset < 18U) {
      return makeRejection(TrillError::InnerTagMalformed,
                           "truncated inner 802.1Q VLAN tag", decoded);
    }
    const uint16_t tci = readBe16(frame + innerOffset + 14U);
    decoded.innerLabelPresent = true;
    decoded.innerLabel = TenantLabel::vlan(
        static_cast<uint16_t>(tci & 0x0FFFU));
    decoded.innerEtherType = readBe16(frame + innerOffset + 16U);
  } else if (innerTpid == kFglEtherType) {
    if (length - innerOffset < 22U) {
      return makeRejection(TrillError::InnerTagMalformed,
                           "truncated RFC 7172 FGL double tag", decoded);
    }
    const uint16_t highPart = readBe16(frame + innerOffset + 14U);
    const uint16_t secondTpid = readBe16(frame + innerOffset + 16U);
    if (secondTpid != kFglEtherType) {
      return makeRejection(TrillError::InnerTagMalformed,
                          "FGL encoding requires two consecutive 0x893B tags",
                          decoded);
    }
    const uint16_t lowPart = readBe16(frame + innerOffset + 18U);
    const uint32_t fineLabel =
        (static_cast<uint32_t>(highPart & 0x0FFFU) << 12) |
        static_cast<uint32_t>(lowPart & 0x0FFFU);
    decoded.innerLabelPresent = true;
    decoded.innerLabel = TenantLabel::fgl(fineLabel);
    decoded.innerEtherType = readBe16(frame + innerOffset + 20U);
  } else {
    decoded.innerLabelPresent = false;
    decoded.innerLabel = TenantLabel::untagged();
    decoded.innerEtherType = innerTpid;
  }

  // A further tag TPID after the label means stacked tags outside the verified
  // single-label profile; reject rather than silently re-interpreting.
  if (decoded.innerEtherType == kDot1qEtherType ||
      decoded.innerEtherType == kFglEtherType) {
    return makeRejection(TrillError::InnerTagMalformed,
                         "unexpected stacked inner tag after tenant label",
                         decoded);
  }

  if (decoded.innerEtherType == kTrillEtherType) {
    return makeRejection(
        TrillError::TrillNestedEncapsulation,
        "inner EtherType is TRILL 0x22F3: TRILL-in-TRILL nesting blocked",
        decoded);
  }

  decoded.innerFrameLength = length - innerOffset;

  VerifyResult success;
  success.frame = std::move(decoded);
  return success;
}

VerifyResult decodeFrame(const std::vector<uint8_t>& frame) {
  return decodeFrame(frame.data(), frame.size());
}

} // namespace trillsec
