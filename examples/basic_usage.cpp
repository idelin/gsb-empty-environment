#include "iec62351_6/guard.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <vector>

int main() {
  using namespace iec62351_6;

  KeyRegistry keys;
  keys.addKey(0x01020304u,
              std::vector<uint8_t>{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                    0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F,
                                    0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
                                    0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F});

  SecurityPolicy policy;
  policy.required_algorithm = Algorithm::HmacSha256_256;
  policy.key_grace_seconds = 30;

  SecureFrameGateway gateway(policy, keys);

  ExtendedSecurityInfo security;
  security.time_of_current_key = 1'700'000'000u;
  security.time_to_next_key_minutes = 60;
  security.algorithm = Algorithm::HmacSha256_256;
  security.key_id = {0x01, 0x02, 0x03, 0x04};
  security.initialization_vector.fill(0);

  GooseFields goose;
  goose.gocb_ref = "PROT/IED1/LLN0$GO$Trip";
  goose.time_allowed_to_live_ms = 4'000;
  goose.event_time_seconds = 1'700'000'000u;
  goose.st_num = 1;
  goose.sq_num = 0;
  goose.simulation = false;
  goose.conf_rev = 1;

  const KeyMaterial key{keys.findKey(0x01020304u)->secret};
  const std::vector<uint8_t> frame =
      buildGooseFrame(0x0001, 1, goose, security, key);

  const VerifyResult first = gateway.verify(frame, 1'700'000'000'000ULL);
  std::cout << "first GOOSE: " << (first.accepted ? "ACCEPT" : "REJECT")
            << " (" << rejectReasonName(first.reason) << ")\n";
  if (!first.accepted) {
    std::cerr << first.message << '\n';
    return 1;
  }

  goose.sq_num = 1;
  const std::vector<uint8_t> retransmission =
      buildGooseFrame(0x0001, 1, goose, security, key);
  const VerifyResult second = gateway.verify(retransmission, 1'700'000'001'000ULL);
  std::cout << "retransmission: " << (second.accepted ? "ACCEPT" : "REJECT")
            << " (" << rejectReasonName(second.reason) << ")\n";
  return second.accepted ? 0 : 1;
}
