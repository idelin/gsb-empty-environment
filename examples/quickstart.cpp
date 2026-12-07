#include "dukpt_aes/auth.hpp"

#include <iostream>
#include <string>

using namespace dukpt;

namespace {

Bytes to_bytes(const std::string& value) {
  return Bytes(value.begin(), value.end());
}

}  // namespace

int main() {
  const Bytes bdk = hex_decode("000102030405060708090a0b0c0d0e0f");
  const Ksn ksn = Ksn::parse_hex("010203041020304000000001");
  const Bytes request_payload = to_bytes("POS_REQUEST_COUNTER_00000001");
  const Bytes response_payload = to_bytes("HOST_RESPONSE_OK_COUNTER_00000001");

  PosTerminal terminal(bdk);
  AcquiringHost host(bdk);

  const Bytes request_mac = terminal.sign_request(ksn, request_payload);
  SignedRequest request{ksn, request_payload, request_mac};

  const SignedResponse response = host.process_request(request, response_payload);
  const bool response_valid =
      terminal.verify_response(ksn, response.payload, response.mac);

  std::cout << "KSN:            " << ksn.to_hex() << '\n';
  std::cout << "Request CMAC:   " << hex_encode(request_mac) << '\n';
  std::cout << "Response CMAC:  " << hex_encode(response.mac) << '\n';
  std::cout << "Response verify: " << (response_valid ? "OK" : "FAILED") << '\n';

  return response_valid ? 0 : 1;
}
