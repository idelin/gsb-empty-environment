#ifndef B6700_ARBITER_WORD_HPP
#define B6700_ARBITER_WORD_HPP

#include "types.hpp"

namespace b6700 {

// One hardware word: 48 data bits (bit 0 = LSB, bit 47 = MSB, matching the
// Burroughs [S:N] field nomenclature) plus the independent 3-bit tag plane.
// Keeping the tag outside `data` is what makes tag forgery mechanically
// impossible through the ordinary 48-bit operand store path.
struct TaggedWord {
  uint64_t data = 0;
  uint8_t tag = static_cast<uint8_t>(TagCode::Data);

  TaggedWord() = default;
  TaggedWord(uint64_t data48, uint8_t tag3) noexcept
      : data(data48 & kDataMask), tag(static_cast<uint8_t>(tag3 & kTagMask)) {}

  uint64_t field(unsigned lsb, unsigned width) const noexcept {
    if (width == 0 || lsb >= kDataBits || lsb + width > kDataBits) return 0;
    const uint64_t mask = (uint64_t{1} << width) - 1;
    return (data >> lsb) & mask;
  }

  void setField(unsigned lsb, unsigned width, uint64_t value) noexcept {
    if (width == 0 || lsb >= kDataBits || lsb + width > kDataBits) return;
    const uint64_t mask = ((uint64_t{1} << width) - 1) << lsb;
    data = (data & ~mask) | ((value << lsb) & mask);
  }

  bool operator==(const TaggedWord& other) const noexcept {
    return data == other.data && tag == other.tag;
  }
  bool operator!=(const TaggedWord& other) const noexcept {
    return !(*this == other);
  }
};

// ---------------------------------------------------------------------------
// Data Descriptor (DD), tag 5.
// Modeled fields (semantics follow the B6500/B6700 DD: P residency, W
// write permission, word count / length, 20-bit absolute base address).
//   bits 0..19   base address (20)
//   bits 20..35  length in 48-bit words (16)
//   bits 36..37  element encoding code (2; 0 = 48-bit word array)
//   bits 38..45  reserved, canonical words hold zero
//   bit  46      W: writable through this descriptor
//   bit  47      P: present / resident in main memory
// ---------------------------------------------------------------------------
inline constexpr unsigned kDdBaseLsb = 0;
inline constexpr unsigned kDdBaseWidth = 20;
inline constexpr unsigned kDdLengthLsb = 20;
inline constexpr unsigned kDdLengthWidth = 16;
inline constexpr unsigned kDdElemCodeLsb = 36;
inline constexpr unsigned kDdElemCodeWidth = 2;
inline constexpr unsigned kDdReservedMaskLsb = 38;
inline constexpr unsigned kDdReservedWidth = 8;
inline constexpr unsigned kDdWritableBit = 46;
inline constexpr unsigned kDdPresentBit = 47;

struct DdImage {
  bool present = false;
  bool writable = false;
  unsigned elemCode = 0;
  uint32_t length = 0;
  uint32_t base = 0;
  bool canonical = false; // reserved bits clear
};

inline TaggedWord makeDataDescriptor(bool present, bool writable, uint32_t base,
                                    uint32_t length, unsigned elemCode = 0) {
  TaggedWord word(0, static_cast<uint8_t>(TagCode::Descriptor));
  word.setField(kDdPresentBit, 1, present ? 1u : 0u);
  word.setField(kDdWritableBit, 1, writable ? 1u : 0u);
  word.setField(kDdElemCodeLsb, kDdElemCodeWidth, elemCode & 0x3u);
  word.setField(kDdLengthLsb, kDdLengthWidth, length & 0xFFFFu);
  word.setField(kDdBaseLsb, kDdBaseWidth, base & kAddr20Mask);
  return word;
}

inline DdImage parseDataDescriptor(const TaggedWord& word) {
  DdImage image;
  image.present = word.field(kDdPresentBit, 1) != 0;
  image.writable = word.field(kDdWritableBit, 1) != 0;
  image.elemCode = static_cast<unsigned>(word.field(kDdElemCodeLsb, kDdElemCodeWidth));
  image.length = static_cast<uint32_t>(word.field(kDdLengthLsb, kDdLengthWidth));
  image.base = static_cast<uint32_t>(word.field(kDdBaseLsb, kDdBaseWidth));
  const uint64_t reserved = ((uint64_t{1} << kDdReservedWidth) - 1)
                            << kDdReservedMaskLsb;
  image.canonical = (word.data & reserved) == 0;
  return image;
}

// ---------------------------------------------------------------------------
// Indirect Reference Word (IRW) / Stuffed Indirect Reference Word (SIRW),
// both carried by tag 1 and distinguished by the stuffed variant bit.
//
// Un-stuffed IRW stores an address couple (lexical level, displacement):
//   bit 47      stuffed marker = 0
//   bits 42..46 lexical level (5, selects D[level])
//   bits 0..19  displacement added to D[level] (20)
//   bits 20..41 reserved, canonical words hold zero
//
// Stuffed SIRW carries a stack id plus an absolute word address (the couple
// has been "stuffed" into a direct address so it can name any stack/frame):
//   bit 47      stuffed marker = 1
//   bits 42..46 stack id (5)
//   bits 20..39 absolute target address (20)
//   bits 0..19 and 40..41 reserved, canonical words hold zero
// ---------------------------------------------------------------------------
inline constexpr unsigned kIrwStuffedBit = 47;
inline constexpr unsigned kIrwLevelLsb = 42;
inline constexpr unsigned kIrwLevelWidth = 5;
inline constexpr unsigned kIrwDispLsb = 0;
inline constexpr unsigned kIrwDispWidth = 20;
inline constexpr unsigned kSirwStackLsb = 42;
inline constexpr unsigned kSirwStackWidth = 5;
inline constexpr unsigned kSirwAddrLsb = 20;
inline constexpr unsigned kSirwAddrWidth = 20;

struct IrwImage {
  bool stuffed = false;
  uint8_t levelOrStack = 0;
  uint32_t payload = 0; // IRW displacement or SIRW absolute address
  bool canonical = false;
};

inline TaggedWord makeIrw(uint8_t lexicalLevel, uint32_t displacement) {
  TaggedWord word(0, static_cast<uint8_t>(TagCode::Irw));
  word.setField(kIrwStuffedBit, 1, 0);
  word.setField(kIrwLevelLsb, kIrwLevelWidth, lexicalLevel & 0x1Fu);
  word.setField(kIrwDispLsb, kIrwDispWidth, displacement & kAddr20Mask);
  return word;
}

inline TaggedWord makeSirw(uint8_t stackId, uint32_t absoluteAddress) {
  TaggedWord word(0, static_cast<uint8_t>(TagCode::Irw));
  word.setField(kIrwStuffedBit, 1, 1);
  word.setField(kSirwStackLsb, kSirwStackWidth, stackId & 0x1Fu);
  word.setField(kSirwAddrLsb, kSirwAddrWidth, absoluteAddress & kAddr20Mask);
  return word;
}

inline IrwImage parseIrw(const TaggedWord& word) {
  IrwImage image;
  image.stuffed = word.field(kIrwStuffedBit, 1) != 0;
  image.levelOrStack =
      static_cast<uint8_t>(word.field(kIrwLevelLsb, kIrwLevelWidth));
  if (!image.stuffed) {
    image.payload = static_cast<uint32_t>(word.field(kIrwDispLsb, kIrwDispWidth));
    const uint64_t reserved = ((uint64_t{1} << 22) - 1) << 20; // bits 20..41
    image.canonical = (word.data & reserved) == 0;
  } else {
    image.payload = static_cast<uint32_t>(word.field(kSirwAddrLsb, kSirwAddrWidth));
    const uint64_t lowReserved = (uint64_t{1} << 20) - 1;             // bits 0..19
    const uint64_t highReserved = ((uint64_t{1} << 2) - 1) << 40;   // bits 40..41
    image.canonical = (word.data & (lowReserved | highReserved)) == 0;
  }
  return image;
}

// ---------------------------------------------------------------------------
// Program Control Word (PCW), tag 7: describes a procedure entry point.
//   bits 0..19  entry address / Program Syllable Index (20)
//   bits 20..24 lexical level of the procedure frame (5, D[level])
//   bits 25..46 reserved, canonical words hold zero
//   bit  47     P: segment/entry present
// ---------------------------------------------------------------------------
inline constexpr unsigned kPcwEntryLsb = 0;
inline constexpr unsigned kPcwEntryWidth = 20;
inline constexpr unsigned kPcwLevelLsb = 20;
inline constexpr unsigned kPcwLevelWidth = 5;
inline constexpr unsigned kPcwPresentBit = 47;

struct PcwImage {
  bool present = false;
  uint8_t level = 0;
  uint32_t entry = 0;
  bool canonical = false;
};

inline TaggedWord makePcw(bool present, uint8_t lexicalLevel, uint32_t entry) {
  TaggedWord word(0, static_cast<uint8_t>(TagCode::ProgramControl));
  word.setField(kPcwPresentBit, 1, present ? 1u : 0u);
  word.setField(kPcwLevelLsb, kPcwLevelWidth, lexicalLevel & 0x1Fu);
  word.setField(kPcwEntryLsb, kPcwEntryWidth, entry & kAddr20Mask);
  return word;
}

inline PcwImage parsePcw(const TaggedWord& word) {
  PcwImage image;
  image.present = word.field(kPcwPresentBit, 1) != 0;
  image.level = static_cast<uint8_t>(word.field(kPcwLevelLsb, kPcwLevelWidth));
  image.entry = static_cast<uint32_t>(word.field(kPcwEntryLsb, kPcwEntryWidth));
  const uint64_t reserved = ((uint64_t{1} << 22) - 1) << 25; // bits 25..46
  image.canonical = (word.data & reserved) == 0;
  return image;
}

// ---------------------------------------------------------------------------
// Tag-3 control family: code words and the stack control words MSCW/RCW/
// TOSCW share tag 3 on the real B6500/B6700; the 2-bit subtype field at
// bits 46..47 distinguishes them. The MSCW is the mark at the base of every
// activation frame and its link (DF/history) field chains frames.
//   subtype bits 46..47 : 0 code, 1 MSCW, 2 RCW, 3 TOSCW
//   level   bits 37..41 : lexical level hosted by this marker (5)
//   link    bits 0..19  : absolute address of predecessor MSCW (20)
//   delta   bits 20..35 : frame extent in words from MSCW to frame top (16)
//   reserved: bit 36 and bits 42..45 must be zero in canonical markers
// ---------------------------------------------------------------------------
inline constexpr unsigned kCtlTypeLsb = 46;
inline constexpr unsigned kCtlTypeWidth = 2;
inline constexpr unsigned kCtlTypeCode = 0;
inline constexpr unsigned kCtlTypeMscw = 1;
inline constexpr unsigned kCtlTypeRcw = 2;
inline constexpr unsigned kCtlTypeToscw = 3;
inline constexpr unsigned kMscwLevelLsb = 37;
inline constexpr unsigned kMscwLevelWidth = 5;
inline constexpr unsigned kMscwLinkLsb = 0;
inline constexpr unsigned kMscwLinkWidth = 20;
inline constexpr unsigned kMscwDeltaLsb = 20;
inline constexpr unsigned kMscwDeltaWidth = 16;

struct MscwImage {
  unsigned ctype = kCtlTypeCode;
  uint8_t level = 0;
  uint32_t link = kNoLink;
  uint32_t delta = 0;
  bool canonical = false;
};

inline TaggedWord makeControlWord(unsigned ctype) {
  TaggedWord word(0, static_cast<uint8_t>(TagCode::Control));
  word.setField(kCtlTypeLsb, kCtlTypeWidth, ctype & 0x3u);
  return word;
}

inline TaggedWord makeCodeWord(uint64_t syllableBits = 0) {
  TaggedWord word(syllableBits, static_cast<uint8_t>(TagCode::Control));
  word.setField(kCtlTypeLsb, kCtlTypeWidth, kCtlTypeCode);
  return word;
}

inline TaggedWord makeMscw(uint8_t lexicalLevel, uint32_t link, uint32_t delta) {
  TaggedWord word(0, static_cast<uint8_t>(TagCode::Control));
  word.setField(kCtlTypeLsb, kCtlTypeWidth, kCtlTypeMscw);
  word.setField(kMscwLevelLsb, kMscwLevelWidth, lexicalLevel & 0x1Fu);
  word.setField(kMscwLinkLsb, kMscwLinkWidth, link & kAddr20Mask);
  word.setField(kMscwDeltaLsb, kMscwDeltaWidth, delta & 0xFFFFu);
  return word;
}

inline MscwImage parseMscw(const TaggedWord& word) {
  MscwImage image;
  image.ctype = static_cast<unsigned>(word.field(kCtlTypeLsb, kCtlTypeWidth));
  image.level = static_cast<uint8_t>(word.field(kMscwLevelLsb, kMscwLevelWidth));
  image.link = static_cast<uint32_t>(word.field(kMscwLinkLsb, kMscwLinkWidth));
  image.delta = static_cast<uint32_t>(word.field(kMscwDeltaLsb, kMscwDeltaWidth));
  const uint64_t reserved = (uint64_t{1} << 36) | (((uint64_t{1} << 4) - 1) << 42);
  image.canonical = (word.data & reserved) == 0;
  return image;
}

// Syntactic classification of a tagged word. Semantic validity of the
// embedded fields is checked separately by the arbiter parsers.
inline WordClass classifyWord(const TaggedWord& word) noexcept {
  switch (word.tag) {
  case static_cast<uint8_t>(TagCode::Data):
    return WordClass::Data;
  case static_cast<uint8_t>(TagCode::Irw):
    return word.field(kIrwStuffedBit, 1) != 0 ? WordClass::Sirw : WordClass::Irw;
  case static_cast<uint8_t>(TagCode::Descriptor):
    return WordClass::DataDescriptor;
  case static_cast<uint8_t>(TagCode::ProgramControl):
    return WordClass::Pcw;
  case static_cast<uint8_t>(TagCode::Control): {
    switch (static_cast<unsigned>(word.field(kCtlTypeLsb, kCtlTypeWidth))) {
    case kCtlTypeMscw: return WordClass::Mscw;
    case kCtlTypeRcw: return WordClass::Rcw;
    case kCtlTypeToscw: return WordClass::TosCw;
    default: return WordClass::Code;
    }
  }
  default:
    // Even tags 2/4/6 are user data-format variants; odd reserved tags are
    // unknown hardware control classes and must never be followed blindly.
    return (word.tag & 0x1u) == 0 ? WordClass::Data : WordClass::Unknown;
  }
}

inline const char* wordClassName(WordClass kind) noexcept {
  switch (kind) {
  case WordClass::Unknown: return "Unknown";
  case WordClass::Data: return "Data";
  case WordClass::Irw: return "IRW";
  case WordClass::Sirw: return "SIRW";
  case WordClass::Code: return "Code";
  case WordClass::Mscw: return "MSCW";
  case WordClass::Rcw: return "RCW";
  case WordClass::TosCw: return "TOSCW";
  case WordClass::DataDescriptor: return "DD";
  case WordClass::SegmentDescriptor: return "SD";
  case WordClass::Pcw: return "PCW";
  }
  return "Unknown";
}

} // namespace b6700
#endif
