#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ppp_lcp {

using ByteVector = std::vector<std::uint8_t>;

inline constexpr std::uint8_t HDLC_FLAG = 0x7E;
inline constexpr std::uint8_t HDLC_ESCAPE = 0x7D;
inline constexpr std::uint8_t HDLC_ESCAPE_XOR = 0x20;

inline constexpr std::uint16_t PPP_PROTOCOL_LCP = 0xC021;
inline constexpr std::uint16_t PPP_PROTOCOL_PAP = 0xC023;
inline constexpr std::uint16_t PPP_PROTOCOL_CHAP = 0xC223;

// RFC 1662 PPP FCS-16 (CRC-16/ISO-HDLC, reflected polynomial 0x8408).
std::uint16_t fcs16(const std::uint8_t* data, std::size_t length,
                    std::uint16_t initial = 0xFFFF) noexcept;

// Returns a copy of frame followed by the little-endian FCS.
ByteVector appendFcs16(const ByteVector& frame);

// The input must include the two FCS octets. A valid frame leaves the
// standard CRC residual 0xF0B8 after processing all octets.
bool verifyFcs16Frame(const ByteVector& frameWithFcs) noexcept;

// Encodes one complete PPP frame (Address/Control/Protocol/Information)
// into an RFC 1662 asynchronous HDLC frame, including FCS and flags.
ByteVector hdlcEncode(const ByteVector& pppFrame,
                      std::uint32_t accm = 0xFFFFFFFFu);

struct HdlcDecoderStats {
  std::uint64_t flagDelimitedFrames = 0;
  std::uint64_t acceptedFrames = 0;
  std::uint64_t fcsErrors = 0;
  std::uint64_t escapeErrors = 0;
  std::uint64_t shortFrames = 0;
};

// Streaming decoder. Feed arbitrary chunks; complete PPP frames are returned
// when a closing flag is observed.
class HdlcDecoder {
 public:
  std::vector<ByteVector> decode(const ByteVector& input);
  const HdlcDecoderStats& stats() const noexcept { return stats_; }
  void reset();

 private:
  void completeFrame(std::vector<ByteVector>& output);
  void resetAccumulator();

  ByteVector accumulated_;
  bool escapePending_ = false;
  bool frameError_ = false;
  HdlcDecoderStats stats_;
};

// Builds the standard FF 03 Address/Control prefix and a big-endian protocol.
ByteVector buildPppFrame(std::uint16_t protocol, const ByteVector& information);

// Validates the standard FF 03 prefix and extracts protocol/information.
bool parsePppFrame(const ByteVector& frame, std::uint16_t& protocol,
                   ByteVector& information);

std::uint16_t readBe16(const std::uint8_t* data) noexcept;
std::uint32_t readBe32(const std::uint8_t* data) noexcept;
void writeBe16(ByteVector& output, std::uint16_t value);
void writeBe32(ByteVector& output, std::uint32_t value);

}  // namespace ppp_lcp
