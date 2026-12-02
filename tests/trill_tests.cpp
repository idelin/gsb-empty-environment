// Offline unit tests for the trillsec TRILL verification library.
//
// The test framework is intentionally tiny and self-contained (no third-party
// dependencies, matching the library contract).  Every mandated attack and
// every normal forwarding/decapsulation path is exercised with hand-built
// wire frames that follow the exact RFC 6325 / 7172 / 7179 encodings.

#include <cstdint>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <string>
#include <vector>

#include "trillsec/trillsec.hpp"

using namespace trillsec;

// ---------------------------------------------------------------------------
// Minimal test registry / assertions
// ---------------------------------------------------------------------------

namespace testfw {

struct TestCase {
  const char* name;
  void (*fn)();
};

std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

int& checkCount() {
  static int count = 0;
  return count;
}

int& failureCount() {
  static int failures = 0;
  return failures;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

} // namespace testfw

#define TRILL_TEST_CASE(name)                                                  \
  static void name();                                                         \
  static ::testfw::Registrar registrar_##name(#name, name);                    \
  static void name()

#define CHECK(condition)                                                       \
  do {                                                                         \
    ++::testfw::checkCount();                                                  \
    if (!(condition)) {                                                        \
      ++::testfw::failureCount();                                             \
      std::printf("  [FAIL] %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #condition); \
    }                                                                          \
  } while (0)

#define CHECK_EQ(actual, expected)                                            \
  do {                                                                         \
    ++::testfw::checkCount();                                                  \
    const auto& check_actual_value = (actual);                                \
    const auto& check_expected_value = (expected);                            \
    if (!(check_actual_value == check_expected_value)) {                      \
      ++::testfw::failureCount();                                             \
      std::printf("  [FAIL] %s:%d: CHECK_EQ(%s, %s)\n", __FILE__, __LINE__,    \
                  #actual, #expected);                                         \
    }                                                                          \
  } while (0)

// ---------------------------------------------------------------------------
// Wire-frame builder
// ---------------------------------------------------------------------------

namespace {

void appendMac(std::vector<uint8_t>& out, const MacAddress& mac) {
  for (uint8_t octet : mac.octets) {
    out.push_back(octet);
  }
}

void appendBe16(std::vector<uint8_t>& out, uint16_t value) {
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<uint8_t>(value & 0xFFU));
}

void appendBe32(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
  out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<uint8_t>(value & 0xFFU));
}

// Builds one RFC 7179 TLV using the real two-octet header packing:
//   byte0: IE(1) NC(1) Type[7:2](6)
//   byte1: Type[1:0](2) MU(1) LengthUnits(5, total/4 incl. header)
std::vector<uint8_t> makeTlv(uint8_t type, bool ingressToEgress, bool critical,
                            bool mutableExtension,
                            const std::vector<uint8_t>& value = {}) {
  const size_t totalLength =
      (2U + value.size() + 3U) & ~static_cast<size_t>(3U);
  const uint8_t lengthUnits = static_cast<uint8_t>(totalLength / 4U);
  const uint8_t headerByte0 = static_cast<uint8_t>(
      (ingressToEgress ? 0x80U : 0x00U) | (critical ? 0x00U : 0x40U) |
      ((static_cast<unsigned>(type) >> 2) & 0x3FU));
  const uint8_t headerByte1 = static_cast<uint8_t>(
      ((static_cast<unsigned>(type) & 0x03U) << 6) |
      (mutableExtension ? 0x20U : 0x00U) |
      (static_cast<unsigned>(lengthUnits) & 0x1FU));

  std::vector<uint8_t> tlv{headerByte0, headerByte1};
  tlv.insert(tlv.end(), value.begin(), value.end());
  while (tlv.size() < totalLength) {
    tlv.push_back(0x00U);
  }
  return tlv;
}

// Full RFC 7179 options area: 4-byte flags word followed by TLV bytes.
std::vector<uint8_t> makeOptions(
    uint32_t flagsWord,
    std::initializer_list<std::vector<uint8_t>> tlvs) {
  std::vector<uint8_t> area;
  appendBe32(area, flagsWord);
  for (const std::vector<uint8_t>& tlv : tlvs) {
    area.insert(area.end(), tlv.begin(), tlv.end());
  }
  return area;
}

// Declarative full frame builder covering outer Ethernet, optional outer
// 802.1Q, base TRILL header, raw options area and inner label forms.
struct Packet {
  MacAddress outerDst{0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
  MacAddress outerSrc{0x02, 0x00, 0x00, 0x00, 0x00, 0x10};
  bool outerVlanTagged = false;
  uint16_t outerVlanTci = 0;

  uint8_t version = 0;
  uint8_t reservedBits = 0;
  uint8_t multiDestination = 0;
  uint8_t hopCount = 16;
  int opLengthOverride = -1; // -1 => derive from optionsArea.size()/4
  uint16_t egressNickname = 0x3001U;
  uint16_t ingressNickname = 0x1001U;
  std::vector<uint8_t> optionsArea;

  MacAddress innerDst{0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  MacAddress innerSrc{0x00, 0x66, 0x77, 0x88, 0x99, 0xAA};
  int innerKind = 1; // 0 = untagged, 1 = 0x8100 VLAN, 2 = double 0x893B FGL
  uint16_t innerVlan = 100;
  uint32_t fgl = 0x123456U;
  uint16_t innerEtherType = 0x0800U;
  std::vector<uint8_t> innerPayload{0x45, 0x00, 0x00, 0x1C, 0x00, 0x01};

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> frame;
    appendMac(frame, outerDst);
    appendMac(frame, outerSrc);
    if (outerVlanTagged) {
      appendBe16(frame, kDot1qEtherType);
      appendBe16(frame, outerVlanTci);
    }
    appendBe16(frame, kTrillEtherType);

    const unsigned opLength =
        opLengthOverride >= 0
            ? static_cast<unsigned>(opLengthOverride)
            : static_cast<unsigned>(optionsArea.size() / 4U);
    const uint16_t firstWord = static_cast<uint16_t>(
        (static_cast<unsigned>(version) << 14) |
        (static_cast<unsigned>(reservedBits) << 12) |
        (static_cast<unsigned>(multiDestination) << 11) |
        (opLength << 6) |
        (static_cast<unsigned>(hopCount) & 0x3FU));
    appendBe16(frame, firstWord);
    appendBe16(frame, egressNickname);
    appendBe16(frame, ingressNickname);
    frame.insert(frame.end(), optionsArea.begin(), optionsArea.end());

    appendMac(frame, innerDst);
    appendMac(frame, innerSrc);
    if (innerKind == 1) {
      appendBe16(frame, kDot1qEtherType);
      appendBe16(frame, static_cast<uint16_t>(innerVlan & 0x0FFFU));
      appendBe16(frame, innerEtherType);
    } else if (innerKind == 2) {
      appendBe16(frame, kFglEtherType);
      appendBe16(frame, static_cast<uint16_t>((fgl >> 12) & 0x0FFFU));
      appendBe16(frame, kFglEtherType);
      appendBe16(frame, static_cast<uint16_t>(fgl & 0x0FFFU));
      appendBe16(frame, innerEtherType);
    } else {
      appendBe16(frame, innerEtherType);
    }
    frame.insert(frame.end(), innerPayload.begin(), innerPayload.end());
    return frame;
  }
};

// Shared campus topology used by the policy tests (mirrors tools/trill_check).
struct Topology {
  VerificationEngine engine;
  MacAddress uplinkMac{0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
  MacAddress downlinkMac{0x02, 0x00, 0x00, 0x00, 0x00, 0x02};
  MacAddress rbA{0x02, 0x00, 0x00, 0x00, 0x00, 0x10};
  MacAddress rbB{0x02, 0x00, 0x00, 0x00, 0x00, 0x20};
  MacAddress trillMulticast{0x01, 0x80, 0xC2, 0x00, 0x00, 0x20};

  Topology() : engine(0x3001U) {
    engine.adjacency().addInterface("eth-uplink", uplinkMac);
    engine.adjacency().addInterface("eth-downlink", downlinkMac);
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
  }

  VerifyResult verifyPacket(const Packet& packet,
                            const std::string& interface = "eth-uplink") const {
    const std::vector<uint8_t> frame = packet.build();
    return engine.verify(frame, interface);
  }

  VerifyResult verifyBytes(const std::vector<uint8_t>& frame,
                           const std::string& interface = "eth-uplink") const {
    return engine.verify(frame, interface);
  }
};

} // namespace

// ---------------------------------------------------------------------------
// Basic value types and decoder field extraction
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_mac_address_value_semantics) {
  const MacAddress mac(0x02, 0x00, 0x00, 0x00, 0x00, 0x10);
  CHECK_EQ(mac.toString(), std::string("02:00:00:00:00:10"));

  MacAddress parsed;
  CHECK(MacAddress::tryParse("aa:bb:cc:dd:ee:ff", parsed));
  CHECK_EQ(parsed, MacAddress(0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF));
  CHECK(MacAddress::tryParse("AA-BB-CC-DD-EE-FF", parsed));
  CHECK_EQ(parsed, MacAddress(0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF));
  CHECK(!MacAddress::tryParse("zz:bb:cc:dd:ee:ff", parsed));
  CHECK(!MacAddress::tryParse("aa:bb:cc:dd:ee", parsed));

  CHECK(MacAddress::broadcast().isBroadcast());
  CHECK(MacAddress(0x01, 0x80, 0xC2, 0x00, 0x00, 0x20).isMulticast());
  CHECK(!mac.isMulticast());
  CHECK(mac < MacAddress(0x02, 0x00, 0x00, 0x00, 0x00, 0x11));
}

TRILL_TEST_CASE(test_error_strings_are_stable) {
  CHECK_EQ(std::string(errorToString(TrillError::Ok)), std::string("OK"));
  CHECK_EQ(std::string(errorToString(TrillError::HopCountZero)),
           std::string("HOP_COUNT_ZERO"));
  CHECK_EQ(std::string(errorToString(TrillError::MulticastRpfFailed)),
           std::string("MULTICAST_RPF_FAILED"));
  CHECK_EQ(std::string(errorToString(TrillError::TrillNestedEncapsulation)),
           std::string("TRILL_NESTED_ENCAPSULATION"));
}

TRILL_TEST_CASE(test_decoder_extracts_base_header_fields) {
  Packet packet;
  packet.hopCount = 42;
  packet.egressNickname = 0x3001U;
  packet.ingressNickname = 0x1001U;
  const std::vector<uint8_t> frame = packet.build();

  const VerifyResult result = decodeFrame(frame);
  CHECK(result.ok());
  const DecodedFrame& f = result.frame;
  CHECK_EQ(f.outerDst, packet.outerDst);
  CHECK_EQ(f.outerSrc, packet.outerSrc);
  CHECK_EQ(f.outerEtherType, kTrillEtherType);
  CHECK_EQ(f.trillHeaderOffset, 14U);
  CHECK_EQ(static_cast<unsigned>(f.version), 0U);
  CHECK_EQ(static_cast<unsigned>(f.reservedBits), 0U);
  CHECK(!f.multiDestination);
  CHECK_EQ(static_cast<unsigned>(f.opLength), 0U);
  CHECK_EQ(static_cast<unsigned>(f.hopCount), 42U);
  CHECK_EQ(f.egressNickname, 0x3001U);
  CHECK_EQ(f.ingressNickname, 0x1001U);
  CHECK(!f.hasOptions);
  CHECK(f.innerLabelPresent);
  CHECK_EQ(f.innerLabel.kind, LabelKind::Vlan);
  CHECK_EQ(f.innerLabel.value, 100U);
  CHECK_EQ(f.innerEtherType, 0x0800U);
  CHECK_EQ(f.innerDst, packet.innerDst);
  CHECK_EQ(f.innerSrc, packet.innerSrc);
}

TRILL_TEST_CASE(test_decoder_strips_outer_8021q) {
  Packet packet;
  packet.outerVlanTagged = true;
  packet.outerVlanTci = 0x0064U; // PCP 0, DEI 0, VID 100
  const std::vector<uint8_t> frame = packet.build();

  const VerifyResult result = decodeFrame(frame);
  CHECK(result.ok());
  CHECK(result.frame.outerVlanTagged);
  CHECK_EQ(result.frame.outerVlanTci, 0x0064U);
  CHECK_EQ(result.frame.trillHeaderOffset, 18U);
  CHECK_EQ(result.frame.ingressNickname, 0x1001U);
}

TRILL_TEST_CASE(test_decoder_parses_rfc7172_fgl) {
  Packet packet;
  packet.innerKind = 2;
  packet.fgl = 0xABCDEFU; // high 12 = 0xABC, low 12 = 0xDEF
  const std::vector<uint8_t> frame = packet.build();

  const VerifyResult result = decodeFrame(frame);
  CHECK(result.ok());
  CHECK_EQ(result.frame.innerLabel.kind, LabelKind::Fgl);
  CHECK_EQ(result.frame.innerLabel.value, 0xABCDEFU);
  CHECK_EQ(result.frame.innerEtherType, 0x0800U);
  CHECK_EQ(result.frame.innerLabel.toString(), std::string("fgl:ABCDEF"));
}

TRILL_TEST_CASE(test_decoder_parses_rfc7179_tlv_layout) {
  Packet packet;
  packet.optionsArea = makeOptions(
      kFlagChbhSummary | kFlagCriticalChannelAlert,
      {makeTlv(0x10U, false, true, false, {0x01, 0x02, 0x03}),
       makeTlv(0x20U, true, false, true, {0xAA})});
  const std::vector<uint8_t> frame = packet.build();

  const VerifyResult result = decodeFrame(frame);
  CHECK(result.ok());
  const DecodedFrame& f = result.frame;
  CHECK(f.hasOptions);
  CHECK(f.chbhSummary);
  CHECK(!f.citeSummary);
  CHECK(f.criticalChannelAlert);
  CHECK_EQ(f.optionsAreaLength, 16U); // 4 flags + 8 TLV1 + 4 TLV2
  CHECK_EQ(f.options.size(), 2U);
  CHECK_EQ(f.options[0].type, 0x10U);
  CHECK(!f.options[0].ingressToEgress);
  CHECK(f.options[0].critical);
  CHECK(!f.options[0].mutableExtension);
  CHECK_EQ(f.options[0].lengthUnits, 2U); // total 8 bytes
  CHECK_EQ(f.options[0].value.size(), 6U);
  CHECK_EQ(static_cast<unsigned>(f.options[0].value[0]), 0x01U);
  CHECK_EQ(static_cast<unsigned>(f.options[0].value[2]), 0x03U);
  CHECK_EQ(f.options[1].type, 0x20U);
  CHECK(f.options[1].ingressToEgress);
  CHECK(!f.options[1].critical); // NC=1
  CHECK(f.options[1].mutableExtension);
  CHECK_EQ(f.options[1].lengthUnits, 1U); // total 4 bytes
  CHECK_EQ(f.options[1].value.size(), 2U);
  CHECK_EQ(static_cast<unsigned>(f.options[1].value[0]), 0xAAU);
}

// ---------------------------------------------------------------------------
// Positive paths: unicast decapsulation / transit and multicast forwarding
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_unicast_decapsulation_accepts) {
  Topology topo;
  Packet packet; // defaults: egress=local 0x3001, ingress=0x1001,
                 // outer DA=uplink MAC, outer SA=RB-A, inner VLAN 100
  const VerifyResult result = topo.verifyPacket(packet, "eth-uplink");
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    unexpected rejection: %s\n", result.message.c_str());
  }
  CHECK_EQ(result.error, TrillError::Ok);
}

TRILL_TEST_CASE(test_unicast_transit_forward_accepts) {
  Topology topo;
  Packet packet;
  packet.egressNickname = 0x5005U; // remote egress; this node is transit
  const VerifyResult result = topo.verifyPacket(packet, "eth-uplink");
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    unexpected rejection: %s\n", result.message.c_str());
  }
}

TRILL_TEST_CASE(test_unicast_outer_8021q_tag_accepts) {
  Topology topo;
  Packet packet;
  packet.outerVlanTagged = true;
  packet.outerVlanTci = 0x0064U; // outer service VLAN 100
  const VerifyResult result = topo.verifyPacket(packet, "eth-uplink");
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    unexpected rejection: %s\n", result.message.c_str());
  }
  CHECK(result.frame.outerVlanTagged);
  CHECK_EQ(result.frame.trillHeaderOffset, 18U);
}

TRILL_TEST_CASE(test_multicast_fgl_forward_rpf_accepts) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U; // authorized tree root
  packet.ingressNickname = 0x2002U; // RB-B behind eth-downlink
  packet.outerDst = topo.trillMulticast;
  packet.outerSrc = topo.rbB;
  packet.innerKind = 2;
  packet.fgl = 0x123456U; // authorized for ingress 0x2002
  const VerifyResult result = topo.verifyPacket(packet, "eth-downlink");
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    unexpected rejection: %s (%s)\n",
                result.errorName(), result.message.c_str());
  }
  CHECK(result.frame.multiDestination);
  CHECK_EQ(result.frame.innerLabel.value, 0x123456U);
}

TRILL_TEST_CASE(test_multicast_second_authorized_fgl_accepts) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0x2002U;
  packet.outerSrc = topo.rbB;
  packet.innerKind = 2;
  packet.fgl = 0x111111U;
  const VerifyResult result = topo.verifyPacket(packet, "eth-downlink");
  CHECK(result.ok());
}

// ---------------------------------------------------------------------------
// Outer link-layer and EtherType enforcement
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_frame_too_short_rejected) {
  Topology topo;
  const std::vector<uint8_t> tiny(10U, 0x00U);
  const VerifyResult result = topo.verifyBytes(tiny, "eth-uplink");
  CHECK_EQ(result.error, TrillError::FrameTooShort);
}

TRILL_TEST_CASE(test_bad_outer_ethertype_rejected) {
  Topology topo;
  Packet packet;
  std::vector<uint8_t> frame = packet.build();
  frame[12] = 0x08U; // overwrite 0x22F3 with IPv4 EtherType 0x0800
  frame[13] = 0x00U;
  const VerifyResult result = topo.verifyBytes(frame, "eth-uplink");
  CHECK_EQ(result.error, TrillError::OuterEtherTypeMismatch);
}

TRILL_TEST_CASE(test_outer_vlan_then_wrong_ethertype_rejected) {
  Topology topo;
  Packet packet;
  packet.outerVlanTagged = true;
  std::vector<uint8_t> frame = packet.build();
  // Outer layout: MACs(12) + 0x8100(2) + TCI(2 at 14) + ethertype(2 at 16)
  frame[16] = 0x08U;
  frame[17] = 0x00U;
  const VerifyResult result = topo.verifyBytes(frame, "eth-uplink");
  CHECK_EQ(result.error, TrillError::OuterEtherTypeMismatch);
}

TRILL_TEST_CASE(test_unknown_ingress_interface_rejected) {
  Topology topo;
  const VerifyResult result = topo.verifyPacket(Packet{}, "eth-unknown");
  CHECK_EQ(result.error, TrillError::UnknownIngressInterface);
}

TRILL_TEST_CASE(test_unauthenticated_source_mac_rejected) {
  Topology topo;
  Packet packet;
  packet.outerSrc = MacAddress(0x02, 0x00, 0x00, 0x00, 0x00, 0x99);
  const VerifyResult result = topo.verifyPacket(packet, "eth-uplink");
  CHECK_EQ(result.error, TrillError::SourceMacUnauthenticated);
}

TRILL_TEST_CASE(test_unicast_dest_mac_mismatch_rejected) {
  Topology topo;
  Packet packet;
  packet.outerDst = MacAddress(0x02, 0x00, 0x00, 0x00, 0x00, 0x77);
  const VerifyResult result = topo.verifyPacket(packet, "eth-uplink");
  CHECK_EQ(result.error, TrillError::UnicastDestMacMismatch);
}

TRILL_TEST_CASE(test_unicast_ingress_path_mismatch_rejected) {
  Topology topo;
  Packet packet;
  // 0x2002 is only reachable via eth-downlink; frame arrives on eth-uplink
  // authenticated as RB-A with the correct uplink port destination MAC.
  packet.ingressNickname = 0x2002U;
  const VerifyResult result = topo.verifyPacket(packet, "eth-uplink");
  CHECK_EQ(result.error, TrillError::UnicastIngressPathMismatch);
}

// ---------------------------------------------------------------------------
// Base TRILL header attacks
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_bad_version_rejected) {
  Topology topo;
  Packet packet;
  packet.version = 1;
  CHECK_EQ(topo.verifyPacket(packet).error, TrillError::BadVersion);
}

TRILL_TEST_CASE(test_bad_reserved_bits_rejected) {
  Topology topo;
  Packet packet;
  packet.reservedBits = 1;
  CHECK_EQ(topo.verifyPacket(packet).error, TrillError::BadReservedBits);
}

TRILL_TEST_CASE(test_hop_count_zero_unicast_rejected) {
  Topology topo;
  Packet packet;
  packet.hopCount = 0;
  CHECK_EQ(topo.verifyPacket(packet).error, TrillError::HopCountZero);
}

TRILL_TEST_CASE(test_hop_count_zero_multicast_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.hopCount = 0;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0x2002U;
  CHECK_EQ(topo.verifyPacket(packet, "eth-downlink").error,
           TrillError::HopCountZero);
}

TRILL_TEST_CASE(test_reserved_ingress_nickname_zero_rejected) {
  Topology topo;
  Packet packet;
  packet.ingressNickname = 0x0000U;
  CHECK_EQ(topo.verifyPacket(packet).error, TrillError::ReservedNickname);
}

TRILL_TEST_CASE(test_reserved_egress_nickname_range_rejected) {
  Topology topo;
  for (uint16_t reserved : {uint16_t{0xFFC0U}, uint16_t{0xFFF0U},
                            uint16_t{0xFFFFU}}) {
    Packet packet;
    packet.egressNickname = reserved;
    const VerifyResult result = topo.verifyPacket(packet);
    CHECK_EQ(result.error, TrillError::ReservedNickname);
  }
}

TRILL_TEST_CASE(test_reserved_multicast_ingress_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0xFFC0U;
  packet.outerSrc = topo.rbB;
  CHECK_EQ(topo.verifyPacket(packet, "eth-downlink").error,
           TrillError::ReservedNickname);
}

TRILL_TEST_CASE(test_unicast_ingress_equals_egress_rejected) {
  Topology topo;
  Packet packet;
  packet.ingressNickname = 0x1001U;
  packet.egressNickname = 0x1001U;
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::UnicastIngressEgressEqual);
}

// ---------------------------------------------------------------------------
// RFC 7179 options: bounds, alignment and critical option capabilities
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_options_area_beyond_frame_rejected) {
  Topology topo;
  Packet packet;
  packet.optionsArea = makeOptions(0U, {}); // 4-byte flags word, Op-Length=1
  std::vector<uint8_t> frame = packet.build();
  // Outer(14) + TRILL header(6) = 20; keep only 2 option bytes.
  frame.resize(22U);
  CHECK_EQ(topo.verifyBytes(frame).error, TrillError::OptionsAreaTruncated);
}

TRILL_TEST_CASE(test_option_tlv_overrun_rejected) {
  Topology topo;
  Packet packet;
  // flags word + a TLV header declaring Length units=7 (28 bytes) inside an
  // 8-byte options area (Op-Length=2), plus 2 pad bytes.
  std::vector<uint8_t> area = makeOptions(kFlagChbhSummary, {});
  area.push_back(0x00U); // TLV byte0: IE=0 NC=0(critical) Type high bits 0
  area.push_back(0x07U); // TLV byte1: Type low=0 MU=0 LengthUnits=7
  area.push_back(0x00U);
  area.push_back(0x00U);
  packet.optionsArea = area;
  CHECK_EQ(topo.verifyPacket(packet).error, TrillError::OptionTlvTruncated);
}

TRILL_TEST_CASE(test_option_length_units_31_reserved_rejected) {
  Topology topo;
  Packet packet;
  std::vector<uint8_t> area = makeOptions(0U, {});
  area.push_back(0x00U);
  area.push_back(0x1FU); // LengthUnits = 31 (reserved by RFC 7179)
  area.push_back(0x00U);
  area.push_back(0x00U);
  packet.optionsArea = area;
  CHECK_EQ(topo.verifyPacket(packet).error, TrillError::OptionLengthReserved);
}

TRILL_TEST_CASE(test_chbh_unknown_critical_tlv_rejected_at_egress) {
  Topology topo;
  Packet packet;
  packet.optionsArea =
      makeOptions(kFlagChbhSummary, {makeTlv(0x2AU, false, true, false)});
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::UnsupportedCriticalHopByHop);
}

TRILL_TEST_CASE(test_chbh_unknown_critical_tlv_rejected_at_transit) {
  Topology topo;
  Packet packet;
  packet.egressNickname = 0x5005U; // this node is transit
  packet.optionsArea =
      makeOptions(kFlagChbhSummary, {makeTlv(0x2AU, false, true, false)});
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::UnsupportedCriticalHopByHop);
}

TRILL_TEST_CASE(test_chbh_unsupported_flag_bit_rejected) {
  Topology topo; // default capability mask supports no CHbH flag bits
  Packet packet;
  packet.optionsArea =
      makeOptions(kFlagChbhSummary | kFlagCriticalChannelAlert, {});
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::UnsupportedCriticalHopByHop);
}

TRILL_TEST_CASE(test_chbh_known_critical_option_accepted) {
  Topology topo; // supports HBH TLV type 0x10
  Packet packet;
  packet.optionsArea =
      makeOptions(kFlagChbhSummary, {makeTlv(0x10U, false, true, false,
                                            {0xDE, 0xAD})});
  const VerifyResult result = topo.verifyPacket(packet);
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    unexpected rejection: %s\n", result.message.c_str());
  }
  CHECK_EQ(result.frame.options.size(), 1U);
  CHECK_EQ(result.frame.options[0].type, 0x10U);
  CHECK(result.frame.options[0].critical);
}

TRILL_TEST_CASE(test_cite_unknown_critical_tlv_rejected_at_egress) {
  Topology topo;
  Packet packet; // egress defaults to local nickname 0x3001
  packet.optionsArea =
      makeOptions(kFlagCiteSummary, {makeTlv(0x3BU, true, true, false)});
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::UnsupportedCriticalIngressToEgress);
}

TRILL_TEST_CASE(test_cite_known_critical_tlv_accepted_at_egress) {
  Topology topo;
  topo.engine.options().supportIteType(0x3BU);
  Packet packet;
  packet.optionsArea =
      makeOptions(kFlagCiteSummary, {makeTlv(0x3BU, true, true, false)});
  const VerifyResult result = topo.verifyPacket(packet);
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    unexpected rejection: %s\n", result.message.c_str());
  }
}

TRILL_TEST_CASE(test_cite_unknown_critical_not_enforced_at_transit) {
  Topology topo;
  Packet packet;
  packet.egressNickname = 0x5005U; // not our node => transit for CItE
  packet.optionsArea =
      makeOptions(kFlagCiteSummary, {makeTlv(0x3BU, true, true, false)});
  const VerifyResult result = topo.verifyPacket(packet);
  CHECK(result.ok());
  if (!result.ok()) {
    std::printf("    CItE transit frame was rejected: %s\n",
                result.message.c_str());
  }
}

TRILL_TEST_CASE(test_non_critical_unknown_option_ignored) {
  Topology topo;
  Packet packet;
  packet.optionsArea =
      makeOptions(0U, {makeTlv(0x77U, false, false, true)}); // NC=1, MU=1
  const VerifyResult result = topo.verifyPacket(packet);
  CHECK(result.ok());
  CHECK_EQ(result.frame.options.size(), 1U);
  CHECK(!result.frame.options[0].critical);
  CHECK(result.frame.options[0].mutableExtension);
}

// ---------------------------------------------------------------------------
// Multicast distribution tree authorization and strict RPF
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_multicast_unauthorized_tree_root_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4002U; // not in authorized root set
  packet.ingressNickname = 0x2002U;
  packet.outerSrc = topo.rbB;
  packet.innerKind = 2;
  packet.fgl = 0x123456U;
  CHECK_EQ(topo.verifyPacket(packet, "eth-downlink").error,
           TrillError::MulticastRootNotAuthorized);
}

TRILL_TEST_CASE(test_multicast_rpf_failed_wrong_interface_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0x2002U;
  // Frame is authenticated as RB-A on eth-uplink although the RPF entry for
  // (root 0x4001, ingress 0x2002) expects eth-downlink.
  packet.outerSrc = topo.rbA;
  packet.outerDst = topo.uplinkMac;
  packet.innerKind = 2;
  packet.fgl = 0x123456U;
  CHECK_EQ(topo.verifyPacket(packet, "eth-uplink").error,
           TrillError::MulticastRpfFailed);
}

TRILL_TEST_CASE(test_multicast_rpf_failed_unknown_triple_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0x9999U; // no RPF entry for this ingress
  packet.outerSrc = topo.rbB;
  packet.innerKind = 2;
  packet.fgl = 0x123456U;
  CHECK_EQ(topo.verifyPacket(packet, "eth-downlink").error,
           TrillError::MulticastRpfFailed);
}

// ---------------------------------------------------------------------------
// Inner label / tenant isolation and TRILL-in-TRILL blocking
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_inner_header_too_short_rejected) {
  Topology topo;
  Packet packet;
  std::vector<uint8_t> frame = packet.build();
  frame.resize(30U); // outer 14 + TRILL 6 + only 10 inner bytes
  CHECK_EQ(topo.verifyBytes(frame).error, TrillError::InnerHeaderTooShort);
}

TRILL_TEST_CASE(test_inner_fgl_second_tag_wrong_tpid_rejected) {
  Topology topo;
  Packet packet;
  packet.innerKind = 2;
  std::vector<uint8_t> frame = packet.build();
  // Inner header starts at offset 20; second 0x893B TPID is at 20+16 = 36.
  frame[36] = 0x81U;
  frame[37] = 0x00U;
  CHECK_EQ(topo.verifyBytes(frame).error, TrillError::InnerTagMalformed);
}

TRILL_TEST_CASE(test_cross_tenant_fgl_unauthorized_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0x2002U;
  packet.outerSrc = topo.rbB;
  packet.innerKind = 2;
  packet.fgl = 0x222222U; // not in 0x2002 authorized FGL set
  CHECK_EQ(topo.verifyPacket(packet, "eth-downlink").error,
           TrillError::InnerTenantNotAuthorized);
}

TRILL_TEST_CASE(test_cross_tenant_vlan_unauthorized_rejected) {
  Topology topo;
  Packet packet;
  packet.innerKind = 1;
  packet.innerVlan = 300U; // 0x1001 only authorized for VLAN 100 and 200
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::InnerTenantNotAuthorized);
}

TRILL_TEST_CASE(test_trill_in_trill_after_vlan_rejected) {
  Topology topo;
  Packet packet;
  packet.innerKind = 1;
  packet.innerEtherType = kTrillEtherType; // nested TRILL
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::TrillNestedEncapsulation);
}

TRILL_TEST_CASE(test_trill_in_trill_after_fgl_rejected) {
  Topology topo;
  Packet packet;
  packet.multiDestination = 1;
  packet.egressNickname = 0x4001U;
  packet.ingressNickname = 0x2002U;
  packet.outerSrc = topo.rbB;
  packet.innerKind = 2;
  packet.fgl = 0x123456U;
  packet.innerEtherType = kTrillEtherType;
  CHECK_EQ(topo.verifyPacket(packet, "eth-downlink").error,
           TrillError::TrillNestedEncapsulation);
}

TRILL_TEST_CASE(test_untagged_inner_denied_by_default) {
  Topology topo;
  Packet packet;
  packet.innerKind = 0;
  packet.innerEtherType = 0x0800U;
  CHECK_EQ(topo.verifyPacket(packet).error,
           TrillError::InnerTenantNotAuthorized);
}

TRILL_TEST_CASE(test_untagged_inner_accepted_when_policy_allows) {
  Topology topo;
  topo.engine.tenants().allowUntagged(0x1001U);
  Packet packet;
  packet.innerKind = 0;
  packet.innerEtherType = 0x0800U;
  CHECK(topo.verifyPacket(packet).ok());
}

// ---------------------------------------------------------------------------
// Table APIs as standalone components
// ---------------------------------------------------------------------------

TRILL_TEST_CASE(test_policy_tables_direct_api) {
  AdjacencyTable adjacency;
  const MacAddress local(0x02, 0x00, 0x00, 0x00, 0x00, 0x01);
  const MacAddress peer(0x02, 0x00, 0x00, 0x00, 0x00, 0x10);
  adjacency.addInterface("eth0", local);
  CHECK(adjacency.findInterface("eth0") != nullptr);
  CHECK(adjacency.addAdjacency("eth0", peer, 0x1001U));
  CHECK(adjacency.isAuthenticatedSource("eth0", peer));
  CHECK(!adjacency.isAuthenticatedSource("eth0",
                                         MacAddress(0x02, 0, 0, 0, 0, 0x11)));
  CHECK_EQ(adjacency.localMac("eth0"), &adjacency.findInterface("eth0")->localMac);
  CHECK_EQ(adjacency.adjacencyCount("eth0"), 1U);
  CHECK(!adjacency.addAdjacency("missing", peer));

  DistributionTreeTable trees;
  trees.authorizeRoot(0x4001U);
  trees.addRpfEntry(0x4001U, 0x2002U, "eth0");
  CHECK(trees.isAuthorizedRoot(0x4001U));
  CHECK(!trees.isAuthorizedRoot(0x4002U));
  CHECK(trees.checkRpf(0x4001U, 0x2002U, "eth0"));
  CHECK(!trees.checkRpf(0x4001U, 0x2002U, "eth1"));
  CHECK_EQ(trees.rpfCount(), 1U);

  TenantFglPolicy tenants;
  tenants.authorizeFgl(0x2002U, 0x123456U);
  CHECK(tenants.isAuthorized(0x2002U, TenantLabel::fgl(0x123456U)));
  CHECK(!tenants.isAuthorized(0x2002U, TenantLabel::fgl(0x999999U)));
  CHECK(!tenants.isAuthorized(0x9999U, TenantLabel::vlan(100U)));

  TopologyTable topology;
  topology.addUpstreamIngress("eth0", 0x1001U);
  topology.addUnicastRoute(0x5005U, "eth0");
  CHECK(topology.isIngressAllowed("eth0", 0x1001U));
  CHECK(!topology.isIngressAllowed("eth0", 0x1003U));
  CHECK_EQ(*topology.egressInterfaceFor(0x5005U), std::string("eth0"));
}

int main() {
  std::printf("trillsec offline unit tests: %zu test cases registered\n",
              testfw::registry().size());
  for (const testfw::TestCase& testCase : testfw::registry()) {
    std::printf("[RUN ] %s\n", testCase.name);
    try {
      testCase.fn();
    } catch (const std::exception& exception) {
      ++testfw::failureCount();
      std::printf("  [FAIL] %s: uncaught exception: %s\n", testCase.name,
                 exception.what());
    } catch (...) {
      ++testfw::failureCount();
      std::printf("  [FAIL] %s: unknown exception\n", testCase.name);
    }
  }
  std::printf("summary: %d checks, %d failures\n", testfw::checkCount(),
              testfw::failureCount());
  return testfw::failureCount() == 0 ? 0 : 1;
}
