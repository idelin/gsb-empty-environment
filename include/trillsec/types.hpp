#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace trillsec {

// Protocol constants (RFC 6325, RFC 7172, RFC 7179).
constexpr uint16_t kTrillEtherType = 0x22F3U;
constexpr uint16_t kDot1qEtherType = 0x8100U;
constexpr uint16_t kFglEtherType = 0x893BU;

// RFC 6325 section 3.7 reserved nickname space: 0x0000 and 0xFFC0..0xFFFF.
constexpr uint16_t kReservedNicknameNull = 0x0000U;
constexpr uint16_t kReservedNicknameTopStart = 0xFFC0U;
constexpr uint16_t kMaxNickname = 0xFFFFU;

// RFC 7179 extended flags word bit masks, using RFC bit numbering where bit 0
// is the most significant bit of the first (network-order) octet.
constexpr uint32_t kFlagChbhSummary = 0x80000000U; // bit 0: CHbHS
constexpr uint32_t kFlagCiteSummary = 0x40000000U; // bit 1: CItES
constexpr uint32_t kFlagCrsvsSummary = 0x20000000U; // bit 2: CRSVS
constexpr uint32_t kFlagChbhRangeMask = 0x1F000000U; // bits 3..7 critical HbH flags
constexpr uint32_t kFlagCriticalChannelAlert = 0x01000000U; // bit 7
constexpr uint32_t kFlagNchbhRangeMask = 0x00FC0000U; // bits 8..13 non-critical HbH
constexpr uint32_t kFlagNonCriticalChannelAlert = 0x00800000U; // bit 8
constexpr uint32_t kFlagCrsvRangeMask = 0x00070000U; // bits 14..16
constexpr uint32_t kFlagNcrsvRangeMask = 0x0000F000U; // bits 17..20
constexpr uint32_t kFlagCiteRangeMask = 0x000007E0U; // bits 21..26 critical I2E flags
constexpr uint32_t kFlagNciteRangeMask = 0x0000001FU; // bits 27..31 non-critical I2E

// A 48-bit Ethernet MAC address with value semantics and ordered comparison
// so it can be used as a std::map key.
struct MacAddress {
  std::array<uint8_t, 6> octets{ {0, 0, 0, 0, 0, 0} };

  MacAddress() = default;
  MacAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f)
      : octets{ {a, b, c, d, e, f} } {}

  static MacAddress broadcast() { return MacAddress(0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF); }

  bool isBroadcast() const;
  bool isMulticast() const;
  std::string toString() const;

  // Parses "aa:bb:cc:dd:ee:ff" (colon or dash separated). Returns false on
  // malformed input without modifying `out`.
  static bool tryParse(const std::string& text, MacAddress& out);

  bool operator==(const MacAddress& other) const { return octets == other.octets; }
  bool operator!=(const MacAddress& other) const { return !(*this == other); }
  bool operator<(const MacAddress& other) const { return octets < other.octets; }
};

// Tenant label carried by the inner Ethernet frame.  `Vlan` carries the
// traditional 12-bit Inner VLAN ID (TPID 0x8100); `Fgl` carries the RFC 7172
// 24-bit fine-grained label reconstructed from the two low-12-bit parts of the
// double 0x893B tag; `Untagged` means no inner label was present.
enum class LabelKind : uint8_t { Untagged, Vlan, Fgl };

struct TenantLabel {
  LabelKind kind = LabelKind::Untagged;
  uint32_t value = 0;

  static TenantLabel untagged() { return TenantLabel{ LabelKind::Untagged, 0U }; }
  static TenantLabel vlan(uint16_t vid) {
    return TenantLabel{ LabelKind::Vlan, static_cast<uint32_t>(vid) & 0x0FFFU };
  }
  static TenantLabel fgl(uint32_t fineLabel) {
    return TenantLabel{ LabelKind::Fgl, fineLabel & 0x00FFFFFFU };
  }

  bool operator==(const TenantLabel& other) const {
    return kind == other.kind && value == other.value;
  }
  bool operator!=(const TenantLabel& other) const { return !(*this == other); }
  bool operator<(const TenantLabel& other) const {
    if (kind != other.kind) {
      return static_cast<uint8_t>(kind) < static_cast<uint8_t>(other.kind);
    }
    return value < other.value;
  }
  std::string toString() const;
};

// One RFC 7179 TLV extension.  The two-octet header packs IE / NC / Type (8
// bits) / MU / Length (5-bit units of 4 octets, total including the header).
struct OptionTlv {
  uint8_t type = 0;                 // 8-bit option Type code
  bool ingressToEgress = false;      // IE: true = Ingress-to-Egress, false = hop-by-hop
  bool critical = false;            // NC decoded: true when NC bit is zero
  bool mutableExtension = false;    // MU bit
  uint8_t lengthUnits = 0;          // raw 5-bit Length field
  std::vector<uint8_t> value;        // declared value region (lengthUnits*4 - 2 bytes)
};

// Fully decoded view of one outer Ethernet + TRILL + inner frame.  All fields
// are value types; the result stays valid after the caller's buffer is freed.
struct DecodedFrame {
  // Outer Ethernet header
  MacAddress outerDst;
  MacAddress outerSrc;
  bool outerVlanTagged = false;
  uint16_t outerVlanTci = 0;
  uint16_t outerEtherType = 0;      // always kTrillEtherType on success
  size_t trillHeaderOffset = 0;     // byte offset of the 6-byte TRILL header

  // Base TRILL header
  uint8_t version = 0;
  uint8_t reservedBits = 0;
  bool multiDestination = false;    // M bit
  uint8_t opLength = 0;            // raw 5-bit Op-Length
  uint8_t hopCount = 0;
  uint16_t egressNickname = 0;
  uint16_t ingressNickname = 0;

  // RFC 7179 options area
  bool hasOptions = false;
  size_t optionsAreaLength = 0;     // opLength * 4
  uint32_t flagsWord = 0;
  bool chbhSummary = false;         // flags bit 0 (CHbHS)
  bool citeSummary = false;         // flags bit 1 (CItES)
  bool crsvsSummary = false;        // flags bit 2 (CRSVS)
  bool criticalChannelAlert = false;   // flags bit 7
  bool nonCriticalChannelAlert = false; // flags bit 8
  std::vector<OptionTlv> options;

  // Inner Ethernet header / label
  MacAddress innerDst;
  MacAddress innerSrc;
  bool innerLabelPresent = false;
  TenantLabel innerLabel = TenantLabel::untagged();
  uint16_t innerEtherType = 0;     // EtherType following the inner label
  size_t innerFrameOffset = 0;      // byte offset of the inner Ethernet header
  size_t innerFrameLength = 0;      // remaining bytes from inner header to end
};

// Big-endian readers shared by the decoder and the frame builder tests.
inline uint16_t readBe16(const uint8_t* p) {
  return static_cast<uint16_t>(
      (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

inline uint32_t readBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

inline void writeBe16(uint8_t* p, uint16_t value) {
  p[0] = static_cast<uint8_t>((value >> 8) & 0x00FFU);
  p[1] = static_cast<uint8_t>(value & 0x00FFU);
}

inline void writeBe32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>((value >> 24) & 0xFFU);
  p[1] = static_cast<uint8_t>((value >> 16) & 0xFFU);
  p[2] = static_cast<uint8_t>((value >> 8) & 0xFFU);
  p[3] = static_cast<uint8_t>(value & 0xFFU);
}

inline bool isReservedNickname(uint16_t nickname) {
  return nickname == kReservedNicknameNull || nickname >= kReservedNicknameTopStart;
}

inline std::string formatHexByte(uint8_t value) {
  static const char kDigits[] = "0123456789ABCDEF";
  std::string text(2, '0');
  text[0] = kDigits[(static_cast<unsigned>(value) >> 4) & 0x0FU];
  text[1] = kDigits[static_cast<unsigned>(value) & 0x0FU];
  return text;
}

} // namespace trillsec
