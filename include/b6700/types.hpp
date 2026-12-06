#ifndef B6700_ARBITER_TYPES_HPP
#define B6700_ARBITER_TYPES_HPP

#include <cstdint>
#include <string>
#include <utility>

namespace b6700 {

// Geometry of the modeled Burroughs B6700/B7700 word plane:
// a 48-bit data word plus a separate 3-bit hardware tag plane.
inline constexpr unsigned kDataBits = 48;
inline constexpr uint64_t kDataMask = (uint64_t{1} << 48) - 1;
inline constexpr unsigned kTagBits = 3;
inline constexpr unsigned kTagMask = 0x7u;

// The lexical display file has exactly D0..D31, which caps lexical nesting
// at 32 levels on the real machine.
inline constexpr unsigned kDisplayCount = 32;
inline constexpr uint32_t kAddr20Mask = (uint32_t{1} << 20) - 1;

// 20-bit all-ones marker used as "no predecessor MSCW" (stack history root).
inline constexpr uint32_t kNoLink = kAddr20Mask;

// Raw 3-bit hardware tag encoding used by the B6500/B6700/B7700 family.
// Tag bit 0 is the hardware read-only/control indicator: every odd tag names
// a word created and consumed by hardware / the trusted kernel, and an
// unprivileged instruction stream can never create or rewrite those tags.
enum class TagCode : uint8_t {
  Data = 0,          // 000 ordinary 48-bit operand (even user data plane)
  Irw = 1,           // 001 Indirect Reference Word; SIRW is the stuffed variant
  Control = 3,       // 011 code words and MSCW/RCW/TOSCW stack control words
  Descriptor = 5,    // 101 Data Descriptor (DD) / Segment Descriptor (SD)
  ProgramControl = 7 // 111 Program Control Word (PCW)
};

inline constexpr bool isHardwareControlTag(uint8_t tag) noexcept {
  return (tag & 0x1u) != 0;
}

// Security classification derived from the raw tag plus the control-word
// subtype / variant bits. This is the vocabulary the arbitration rules use.
enum class WordClass : uint8_t {
  Unknown = 0,
  Data,
  Irw,
  Sirw,
  Code,
  Mscw,
  Rcw,
  TosCw,
  DataDescriptor,
  SegmentDescriptor,
  Pcw
};

// Privilege level of the subsystem request being arbitrated.
enum class Privilege : uint8_t {
  User = 0, // non-privileged emulated instruction stream
  Kernel = 1 // simulator kernel / hardware microcode / MCP-equivalent trusted plane
};

enum class AccessMode : uint8_t { Read = 0, Write = 1 };

// Stable denial codes. Tests and the calling execution/call subsystems can
// switch on these to raise the matching B6700-style fault/interrupt.
enum class DenyReason : uint8_t {
  None = 0,
  InvalidAddress,        // address outside modeled word memory
  InvalidRequest,        // malformed arbitration request (e.g. zero count)
  TagForgeDenied,        // unprivileged write attempt to the tag plane
  ControlWordProtected,  // ordinary data store targets an odd-tag control word
  TagMismatch,           // operation expected a tag class found another
  MalformedControlWord,  // control word failed canonical field validation
  DescriptorNotPresent,  // DD presence bit P is clear (not resident)
  DescriptorReadOnly,    // write through a DD with W bit clear
  DescriptorBounds,      // access range crosses base+length
  DescriptorRangeInvalid,// DD base/length itself does not fit memory
  LexicalLevelInvalid,   // lexical level outside 0..31
  DisplaySlotInvalid,    // D[level] is not loaded
  FrameNotVisible,       // target frame is not on the active MSCW chain
  StaleFrame,            // referenced frame marker was extracted
  StackMismatch,         // SIRW stack id does not name the current stack
  StackOverflow,         // new activation does not fit the stack region
  NoActiveFrame,         // call/return requested with an empty mark stack
  PcwNotPresent,         // PCW presence bit clear
  PcwMalformed,          // PCW field/reserved validation failed
  PcwEnvironmentNotVisible, // PCW/owner lies outside the current visibility domain
  PcwEntryOutOfRange,    // entry syllable address outside code region
  PcwEntryNotCode,       // entry word does not carry the code tag
  ChainCorrupt           // MSCW chain/registry disagreement (tamper or bug)
};

inline const char* denyReasonName(DenyReason reason) noexcept {
  switch (reason) {
  case DenyReason::None: return "None";
  case DenyReason::InvalidAddress: return "InvalidAddress";
  case DenyReason::InvalidRequest: return "InvalidRequest";
  case DenyReason::TagForgeDenied: return "TagForgeDenied";
  case DenyReason::ControlWordProtected: return "ControlWordProtected";
  case DenyReason::TagMismatch: return "TagMismatch";
  case DenyReason::MalformedControlWord: return "MalformedControlWord";
  case DenyReason::DescriptorNotPresent: return "DescriptorNotPresent";
  case DenyReason::DescriptorReadOnly: return "DescriptorReadOnly";
  case DenyReason::DescriptorBounds: return "DescriptorBounds";
  case DenyReason::DescriptorRangeInvalid: return "DescriptorRangeInvalid";
  case DenyReason::LexicalLevelInvalid: return "LexicalLevelInvalid";
  case DenyReason::DisplaySlotInvalid: return "DisplaySlotInvalid";
  case DenyReason::FrameNotVisible: return "FrameNotVisible";
  case DenyReason::StaleFrame: return "StaleFrame";
  case DenyReason::StackMismatch: return "StackMismatch";
  case DenyReason::StackOverflow: return "StackOverflow";
  case DenyReason::NoActiveFrame: return "NoActiveFrame";
  case DenyReason::PcwNotPresent: return "PcwNotPresent";
  case DenyReason::PcwMalformed: return "PcwMalformed";
  case DenyReason::PcwEnvironmentNotVisible: return "PcwEnvironmentNotVisible";
  case DenyReason::PcwEntryOutOfRange: return "PcwEntryOutOfRange";
  case DenyReason::PcwEntryNotCode: return "PcwEntryNotCode";
  case DenyReason::ChainCorrupt: return "ChainCorrupt";
  }
  return "Unknown";
}

// Result of an arbitration. Denial decisions never mutate engine state:
// every mutating entry point validates the complete request before commit.
struct Decision {
  bool allowed = false;
  DenyReason reason = DenyReason::None;
  std::string detail;

  static Decision allow() { return Decision{true, DenyReason::None, {}}; }
  static Decision deny(DenyReason reason, std::string detail = {}) {
    return Decision{false, reason, std::move(detail)};
  }
  explicit operator bool() const noexcept { return allowed; }
};

// Memory-map geometry for the modeled kernel instance. Addresses are word
// addresses into one flat 48-bit-word space; the B6700 descriptor/link
// fields are 20 bits wide, so all regions must stay below 2^20.
struct ArbiterConfig {
  uint32_t memoryWords = 1u << 16; // total tagged word memory
  uint32_t stackBase = 0x1000u;    // mark-stack region start (word address)
  uint32_t stackWords = 0x2000u;   // mark-stack region size in words
  uint32_t codeBase = 0x8000u;     // code segment region start
  uint32_t codeWords = 0x1000u;    // code region size in words
  uint32_t stackId = 0;            // identity embedded in stuffed SIRWs
  bool enforceCodeTagOnEntry = true;
};

} // namespace b6700
#endif
