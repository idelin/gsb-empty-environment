// trill_check: offline single-frame TRILL security verification CLI.
//
// Reads a full outer Ethernet frame as hex text (whitespace and "0x"
// prefixes are ignored) from a file or stdin and verifies it against a small
// built-in demo policy that mirrors the unit-test topology.  This is both a
// manual probe and an executable example of the trillsec public API.
//
// Exit codes: 0 = frame accepted, 2 = frame rejected by the policy engine,
// 3 = usage / input error.

#include <cctype>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "trillsec/trillsec.hpp"

namespace {

using trillsec::MacAddress;
using trillsec::VerificationEngine;

bool isHexChar(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

int hexNibble(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return c - 'A' + 10;
}

std::vector<uint8_t> parseHexFrame(const std::string& text) {
  std::string hex;
  hex.reserve(text.size());
  for (char c : text) {
    if (isHexChar(c)) {
      hex.push_back(c);
    }
  }
  if ((hex.size() % 2U) != 0U) {
    return {};
  }
  std::vector<uint8_t> bytes;
  bytes.reserve(hex.size() / 2U);
  for (size_t i = 0; i < hex.size(); i += 2U) {
    const int high = hexNibble(hex[i]);
    const int low = hexNibble(hex[i + 1U]);
    bytes.push_back(static_cast<uint8_t>((high << 4) | low));
  }
  return bytes;
}

std::string readAll(const std::string& path) {
  if (path == "-") {
    std::ostringstream buffer;
    buffer << std::cin.rdbuf();
    return buffer.str();
  }
  std::ifstream input(path);
  if (!input.is_open()) {
    return {};
  }
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

VerificationEngine buildDemoEngine() {
  VerificationEngine engine(0x3001U);

  const MacAddress ourUplink(0x02, 0x00, 0x00, 0x00, 0x00, 0x01);
  const MacAddress ourDownlink(0x02, 0x00, 0x00, 0x00, 0x00, 0x02);
  const MacAddress rbA(0x02, 0x00, 0x00, 0x00, 0x00, 0x10);
  const MacAddress rbB(0x02, 0x00, 0x00, 0x00, 0x00, 0x20);

  engine.adjacency().addInterface("eth-uplink", ourUplink);
  engine.adjacency().addInterface("eth-downlink", ourDownlink);
  engine.adjacency().addAdjacency("eth-uplink", rbA, 0x1001U);
  engine.adjacency().addAdjacency("eth-downlink", rbB, 0x2002U);

  engine.topology().addUpstreamIngress("eth-uplink", 0x1001U);
  engine.topology().addUpstreamIngress("eth-uplink", 0x1002U);
  engine.topology().addUpstreamIngress("eth-downlink", 0x2002U);
  engine.topology().addUnicastRoute(0x5005U, "eth-uplink");

  engine.trees().authorizeRoot(0x4001U);
  engine.trees().addRpfEntry(0x4001U, 0x2002U, "eth-downlink");

  engine.tenants().authorizeVlan(0x1001U, 100U);
  engine.tenants().authorizeVlan(0x1001U, 200U);
  engine.tenants().authorizeFgl(0x2002U, 0x123456U);
  engine.tenants().authorizeFgl(0x2002U, 0x111111U);

  engine.options().supportHbhType(0x10U);
  engine.options().supportIteType(0x20U);
  return engine;
}

void printUsage(const char* program) {
  std::cout
      << "Usage: " << program
      << " <hex-frame-file|-> [--iface <name>]\n"
      << "  Hex text with optional whitespace/0x prefixes. Demo interfaces:\n"
      << "    eth-uplink   local MAC 02:00:00:00:00:01, peer RB-A "
         "02:00:00:00:00:10 (ingress nick 0x1001/0x1002)\n"
      << "    eth-downlink local MAC 02:00:00:00:00:02, peer RB-B "
         "02:00:00:00:00:20 (ingress nick 0x2002)\n"
      << "  Demo tree root 0x4001 with RPF (0x4001, 0x2002, eth-downlink).\n";
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2 || std::string(argv[1]) == "--help" ||
      std::string(argv[1]) == "-h") {
    printUsage(argv[0]);
    return argc < 2 ? 3 : 0;
  }

  std::string path = argv[1];
  std::string iface = "eth-uplink";
  for (int i = 2; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--iface" && i + 1 < argc) {
      iface = argv[++i];
    } else if (argument == "--help" || argument == "-h") {
      printUsage(argv[0]);
      return 0;
    } else {
      std::cerr << "Unknown argument: " << argument << '\n';
      printUsage(argv[0]);
      return 3;
    }
  }

  const std::string text = readAll(path);
  if (text.empty() && path != "-") {
    std::cerr << "Cannot read frame file: " << path << '\n';
    return 3;
  }

  const std::vector<uint8_t> frame = parseHexFrame(text);
  if (frame.empty()) {
    std::cerr << "No valid hex bytes found in input\n";
    return 3;
  }

  const VerificationEngine engine = buildDemoEngine();
  const trillsec::VerifyResult result = engine.verify(frame, iface);

  const auto& f = result.frame;
  std::cout << "frame bytes: " << frame.size() << '\n';
  std::cout << "outer: dst=" << f.outerDst.toString()
            << " src=" << f.outerSrc.toString()
            << (f.outerVlanTagged ? " outer-vlan" : "") << '\n';
  std::cout << "trill: version=" << static_cast<unsigned>(f.version)
            << " M=" << (f.multiDestination ? 1 : 0)
            << " opLen=" << static_cast<unsigned>(f.opLength)
            << " hop=" << static_cast<unsigned>(f.hopCount)
            << " egress=0x" << trillsec::formatHexByte(
                   static_cast<uint8_t>((f.egressNickname >> 8) & 0xFFU))
            << trillsec::formatHexByte(
                   static_cast<uint8_t>(f.egressNickname & 0xFFU))
            << " ingress=0x" << trillsec::formatHexByte(
                   static_cast<uint8_t>((f.ingressNickname >> 8) & 0xFFU))
            << trillsec::formatHexByte(
                   static_cast<uint8_t>(f.ingressNickname & 0xFFU))
            << " options=" << f.options.size() << '\n';
  std::cout << "inner: label=" << f.innerLabel.toString()
            << " ethertype=0x" << trillsec::formatHexByte(
                   static_cast<uint8_t>((f.innerEtherType >> 8) & 0xFFU))
            << trillsec::formatHexByte(
                   static_cast<uint8_t>(f.innerEtherType & 0xFFU))
            << '\n';

  if (result.ok()) {
    std::cout << "ACCEPT on interface " << iface << '\n';
    return 0;
  }
  std::cout << "REJECT " << result.errorName() << ": " << result.message << '\n';
  return 2;
}
