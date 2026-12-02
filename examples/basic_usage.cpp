#include "srdo_guard/srdo_validator.hpp"

#include <iostream>

using namespace srdo_guard;

int main() {
  ChannelConfig config = makeStandardChannel(
      1U, Direction::Receive, 4U, makeByteMapping(0x2001U, 1U, 4U), 100U, 10U);

  SrdoGuard guard({config});

  SignatureBlock signatures;
  signatures.signatures_13ff = {calculateChannelSignature(config)};
  ActivationReport activation = guard.activateAll(signatures);
  if (!activation.allActivated()) {
    std::cerr << "SRDO configuration signature verification failed\n";
    return 1;
  }

  Frame primary{};
  primary.cob_id = config.cob_id1;
  primary.timestamp_us = 0U;
  primary.dlc = 4U;
  primary.data = {0x01U, 0x02U, 0x03U, 0x04U};

  Frame secondary{};
  secondary.cob_id = config.cob_id2;
  secondary.timestamp_us = 1000U;
  secondary.dlc = 4U;
  secondary.data = {0xFEU, 0xFDU, 0xFCU, 0xFBU};

  guard.processFrame(primary);
  FrameReport result = guard.processFrame(secondary);

  if (result.kind == FrameKind::PairVerified && result.output.has_value()) {
    std::cout << "Verified SRDO pair sequence=" << result.output->pair_sequence
              << " first_byte=0x" << std::hex
              << static_cast<unsigned>(result.output->primary_data[0]) << '\n';
    return 0;
  }

  std::cerr << "SRDO validation failed with fault code "
            << static_cast<unsigned>(result.fault) << '\n';
  return 2;
}
