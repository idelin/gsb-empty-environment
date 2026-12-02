#include "ppp_lcp/framing.hpp"

#include <array>

namespace ppp_lcp {

namespace {

const std::array<std::uint16_t, 256>& fcsTable() {
  static const std::array<std::uint16_t, 256> table = [] {
    std::array<std::uint16_t, 256> generated{};
    for (std::uint32_t index = 0; index < generated.size(); ++index) {
      std::uint16_t value = static_cast<std::uint16_t>(index);
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 0x0001U) != 0
                    ? static_cast<std::uint16_t>((value >> 1) ^ 0x8408U)
                    : static_cast<std::uint16_t>(value >> 1);
      }
      generated[index] = value;
    }
    return generated;
  }();
  return table;
}

}  // namespace

std::uint16_t fcs16(const std::uint8_t* data, std::size_t length,
                    std::uint16_t initial) noexcept {
  std::uint16_t fcs = initial;
  const auto& table = fcsTable();
  for (std::size_t index = 0; index < length; ++index) {
    const std::uint8_t byte = data[index];
    fcs = static_cast<std::uint16_t>((fcs >> 8) ^
                                     table[(fcs ^ byte) & 0x00FFU]);
  }
  return fcs;
}

ByteVector appendFcs16(const ByteVector& frame) {
  const std::uint16_t fcs =
      static_cast<std::uint16_t>(fcs16(frame.data(), frame.size(), 0xFFFF) ^
                                  0xFFFFU);
  ByteVector result = frame;
  result.push_back(static_cast<std::uint8_t>(fcs & 0xFFU));
  result.push_back(static_cast<std::uint8_t>((fcs >> 8) & 0xFFU));
  return result;
}

bool verifyFcs16Frame(const ByteVector& frameWithFcs) noexcept {
  if (frameWithFcs.size() < 2) {
    return false;
  }
  return fcs16(frameWithFcs.data(), frameWithFcs.size(), 0xFFFF) == 0xF0B8U;
}

ByteVector hdlcEncode(const ByteVector& pppFrame, std::uint32_t accm) {
  const ByteVector withFcs = appendFcs16(pppFrame);
  ByteVector encoded;
  encoded.reserve(withFcs.size() * 2 + 2);
  encoded.push_back(HDLC_FLAG);

  for (std::uint8_t octet : withFcs) {
    const bool inAccm = octet < 0x20 &&
                        ((accm >> static_cast<unsigned>(octet)) & 1U) != 0;
    if (octet == HDLC_FLAG || octet == HDLC_ESCAPE || inAccm) {
      encoded.push_back(HDLC_ESCAPE);
      encoded.push_back(static_cast<std::uint8_t>(octet ^ HDLC_ESCAPE_XOR));
    } else {
      encoded.push_back(octet);
    }
  }

  encoded.push_back(HDLC_FLAG);
  return encoded;
}

void HdlcDecoder::resetAccumulator() {
  accumulated_.clear();
  escapePending_ = false;
  frameError_ = false;
}

void HdlcDecoder::reset() {
  resetAccumulator();
  stats_ = HdlcDecoderStats{};
}

void HdlcDecoder::completeFrame(std::vector<ByteVector>& output) {
  ++stats_.flagDelimitedFrames;

  if (frameError_) {
    ++stats_.escapeErrors;
    return;
  }
  if (accumulated_.size() < 2) {
    ++stats_.shortFrames;
    return;
  }
  if (!verifyFcs16Frame(accumulated_)) {
    ++stats_.fcsErrors;
    return;
  }

  output.emplace_back(accumulated_.begin(), accumulated_.end() - 2);
  ++stats_.acceptedFrames;
}

std::vector<ByteVector> HdlcDecoder::decode(const ByteVector& input) {
  std::vector<ByteVector> frames;

  for (std::uint8_t octet : input) {
    if (escapePending_) {
      escapePending_ = false;
      if (octet == 0x5E) {
        accumulated_.push_back(HDLC_FLAG);
      } else if (octet == 0x5D) {
        accumulated_.push_back(HDLC_ESCAPE);
      } else if (octet >= 0x20 && octet <= 0x3F) {
        accumulated_.push_back(
            static_cast<std::uint8_t>(octet ^ HDLC_ESCAPE_XOR));
      } else {
        frameError_ = true;
      }
      continue;
    }

    if (octet == HDLC_ESCAPE) {
      escapePending_ = true;
      continue;
    }

    if (octet == HDLC_FLAG) {
      if (!accumulated_.empty() || escapePending_ || frameError_) {
        completeFrame(frames);
      }
      resetAccumulator();
      continue;
    }

    accumulated_.push_back(octet);
  }

  return frames;
}

ByteVector buildPppFrame(std::uint16_t protocol,
                         const ByteVector& information) {
  ByteVector frame;
  frame.reserve(4 + information.size());
  frame.push_back(0xFF);  // All-Stations address.
  frame.push_back(0x03);  // Unnumbered Information control.
  writeBe16(frame, protocol);
  frame.insert(frame.end(), information.begin(), information.end());
  return frame;
}

bool parsePppFrame(const ByteVector& frame, std::uint16_t& protocol,
                   ByteVector& information) {
  if (frame.size() < 4 || frame[0] != 0xFF || frame[1] != 0x03) {
    return false;
  }
  protocol = readBe16(frame.data() + 2);
  information.assign(frame.begin() + 4, frame.end());
  return true;
}

std::uint16_t readBe16(const std::uint8_t* data) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) |
                                    data[1]);
}

std::uint32_t readBe32(const std::uint8_t* data) noexcept {
  return (static_cast<std::uint32_t>(data[0]) << 24) |
         (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) |
         static_cast<std::uint32_t>(data[3]);
}

void writeBe16(ByteVector& output, std::uint16_t value) {
  output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void writeBe32(ByteVector& output, std::uint32_t value) {
  output.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
  output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

}  // namespace ppp_lcp
