// Minimal embedding example: decode a hex-encoded raw UDP payload and run
// the IKEv2 guard. Usage:
//   ikev2_guard_cli <hex-datagram> [udp-destination-port]
// Hex may contain whitespace. Cookie binding is not exercised by this CLI
// because it needs the flow source endpoint and the shared cookie secret;
// the unit tests and the CookieAuthority API cover that path.

#include "ikev2_guard/ikev2_guard.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int hexDigit(char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return ch - 'a' + 10;
  }
  if (ch >= 'A' && ch <= 'F') {
    return ch - 'A' + 10;
  }
  return -1;
}

std::vector<std::uint8_t> decodeHex(const std::string& text, bool& ok) {
  std::vector<std::uint8_t> bytes;
  int high_nibble = -1;
  for (char ch : text) {
    if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') {
      continue;
    }
    const int nibble = hexDigit(ch);
    if (nibble < 0) {
      ok = false;
      return {};
    }
    if (high_nibble < 0) {
      high_nibble = nibble;
    } else {
      bytes.push_back(static_cast<std::uint8_t>((high_nibble << 4) | nibble));
      high_nibble = -1;
    }
  }
  if (high_nibble >= 0) {
    ok = false;
    return {};
  }
  ok = true;
  return bytes;
}

std::string readAllStdin() {
  std::string content;
  char buffer[4096];
  while (std::fgets(buffer, sizeof(buffer), stdin) != nullptr) {
    content += buffer;
  }
  return content;
}

} // namespace

int main(int argc, char** argv) {
  std::string hex_text;
  std::uint16_t destination_port = 500;

  if (argc >= 2) {
    hex_text = argv[1];
  } else {
    hex_text = readAllStdin();
  }
  if (argc >= 3) {
    destination_port = static_cast<std::uint16_t>(
        static_cast<unsigned int>(std::strtoul(argv[2], nullptr, 10)));
  }

  bool hex_ok = false;
  const std::vector<std::uint8_t> datagram = decodeHex(hex_text, hex_ok);
  if (!hex_ok) {
    std::fprintf(stderr, "error: input is not valid hexadecimal bytes\n");
    return 1;
  }

  ikev2guard::GuardConfig config;
  config.cookie_protection = false; // CLI has no cookie secret/flow binding
  ikev2guard::FlowEndpoint flow;
  flow.destination_port = destination_port;

  ikev2guard::Ikev2Gate gate(config);
  const ikev2guard::GuardVerdict verdict =
      gate.inspectUdpPayload(datagram, flow);

  std::printf("verdict: %s (%s)\n",
              verdict.accepted() ? "ACCEPT" : "REJECT",
              ikev2guard::errorCodeName(verdict.code));
  if (!verdict.detail.empty()) {
    std::printf("detail: %s\n", verdict.detail.c_str());
  }
  return verdict.accepted() ? 0 : 2;
}
