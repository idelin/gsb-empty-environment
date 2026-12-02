#pragma once

#include <functional>
#include <vector>

#include "ppp_lcp/machine.hpp"
#include "ppp_lcp/framing.hpp"

namespace ppp_lcp {

using RawFrameSink = std::function<void(const ByteVector&)>;

// Convenience embedding facade: streaming HDLC/FCS decode -> PPP/LCP parse ->
// RFC 1661 automaton -> LCP serialize -> PPP wrap -> HDLC encode.
class LcpEndpoint {
 public:
  LcpEndpoint(LcpNegotiationConfig negotiation_config = {},
              LcpMachineConfig machine_config = {});

  LcpMachine& machine() noexcept { return machine_; }
  const LcpMachine& machine() const noexcept { return machine_; }
  HdlcDecoder& decoder() noexcept { return decoder_; }
  const HdlcDecoder& decoder() const noexcept { return decoder_; }

  LcpState state() const noexcept { return machine_.state(); }

  void setRawOutputSink(RawFrameSink sink) { raw_sink_ = std::move(sink); }

  // Feeds one or more raw asynchronous HDLC octets.
  void feedBytes(const ByteVector& bytes);

  // Returns encoded HDLC frames produced since the previous drain.
  std::vector<ByteVector> takeRawOutput();

  void open();
  void close();
  void lowerUp();
  void lowerDown();
  void advanceTime(std::uint64_t delta_ms);
  void sendEchoRequest(std::uint32_t magic = 0, ByteVector data = {});

  std::uint64_t malformedPppFrames() const noexcept {
    return malformed_ppp_frames_;
  }
  std::uint64_t malformedLcpPackets() const noexcept {
    return malformed_lcp_packets_;
  }
  std::uint64_t nonLcpFrames() const noexcept { return non_lcp_frames_; }

 private:
  void processPppFrame(const ByteVector& frame);
  void pumpMachineOutput();
  void emitRawFrame(const ByteVector& hdlcFrame);

  HdlcDecoder decoder_;
  LcpMachine machine_;
  std::uint32_t transmit_accm_ = 0xFFFFFFFFu;
  std::vector<ByteVector> raw_output_;
  RawFrameSink raw_sink_;
  std::uint64_t malformed_ppp_frames_ = 0;
  std::uint64_t malformed_lcp_packets_ = 0;
  std::uint64_t non_lcp_frames_ = 0;
};

}  // namespace ppp_lcp
