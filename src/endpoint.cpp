#include "ppp_lcp/endpoint.hpp"

#include <utility>

namespace ppp_lcp {

LcpEndpoint::LcpEndpoint(LcpNegotiationConfig negotiation_config,
                         LcpMachineConfig machine_config)
    : machine_(std::move(negotiation_config), std::move(machine_config)) {}

void LcpEndpoint::emitRawFrame(const ByteVector& hdlcFrame) {
  raw_output_.push_back(hdlcFrame);
  if (raw_sink_) {
    raw_sink_(hdlcFrame);
  }
}

void LcpEndpoint::pumpMachineOutput() {
  if (machine_.peerParameters().accm_present) {
    transmit_accm_ = machine_.peerParameters().accm;
  }

  std::vector<LcpPacket> packets = machine_.drainOutgoing();
  for (const LcpPacket& packet : packets) {
    const ByteVector lcpBytes = packet.serialize();
    const ByteVector pppFrame =
        buildPppFrame(PPP_PROTOCOL_LCP, lcpBytes);
    const ByteVector hdlcFrame = hdlcEncode(pppFrame, transmit_accm_);
    emitRawFrame(hdlcFrame);
  }
}

void LcpEndpoint::processPppFrame(const ByteVector& frame) {
  std::uint16_t protocol = 0;
  ByteVector information;
  if (!parsePppFrame(frame, protocol, information)) {
    ++malformed_ppp_frames_;
    return;
  }

  if (protocol != PPP_PROTOCOL_LCP) {
    ++non_lcp_frames_;
    return;
  }

  LcpPacket packet;
  std::string error;
  if (!LcpPacket::parse(information, packet, &error)) {
    ++malformed_lcp_packets_;
    return;
  }

  machine_.receiveLcp(packet);
}

void LcpEndpoint::feedBytes(const ByteVector& bytes) {
  std::vector<ByteVector> frames = decoder_.decode(bytes);
  for (const ByteVector& frame : frames) {
    processPppFrame(frame);
  }
  pumpMachineOutput();
}

std::vector<ByteVector> LcpEndpoint::takeRawOutput() {
  return std::move(raw_output_);
}

void LcpEndpoint::open() {
  machine_.open();
  pumpMachineOutput();
}

void LcpEndpoint::close() {
  machine_.close();
  pumpMachineOutput();
}

void LcpEndpoint::lowerUp() {
  machine_.lowerUp();
  pumpMachineOutput();
}

void LcpEndpoint::lowerDown() {
  machine_.lowerDown();
  pumpMachineOutput();
}

void LcpEndpoint::advanceTime(std::uint64_t delta_ms) {
  machine_.advanceTime(delta_ms);
  pumpMachineOutput();
}

void LcpEndpoint::sendEchoRequest(std::uint32_t magic, ByteVector data) {
  machine_.sendEchoRequest(magic, std::move(data));
  pumpMachineOutput();
}

}  // namespace ppp_lcp
