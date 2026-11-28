#include "ebmlsafe/ebml_parser.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using ebmlsafe::BlockInfo;
using ebmlsafe::Document;
using ebmlsafe::ElementNode;
using ebmlsafe::ErrorCode;
using ebmlsafe::Lacing;
using ebmlsafe::ParseError;

namespace {

int g_failures = 0;
int g_checks = 0;

#define EXPECT_TRUE(cond)                                                    \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failures;                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
    }                                                                        \
  } while (0)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))

#define EXPECT_EQ(a, b)                                                      \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!((a) == (b))) {                                                     \
      ++g_failures;                                                          \
      std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__,    \
                   #a, #b);                                                  \
    }                                                                        \
  } while (0)

using Bytes = std::vector<uint8_t>;

void append(Bytes& out, const Bytes& part) {
  out.insert(out.end(), part.begin(), part.end());
}

void appendU8(Bytes& out, uint8_t v) { out.push_back(v); }

void appendBe(Bytes& out, uint64_t value, unsigned width) {
  for (unsigned i = width; i-- > 0;) {
    out.push_back(static_cast<uint8_t>((value >> (8u * i)) & 0xFFu));
  }
}

Bytes idBytes(uint32_t id) { return ebmlsafe::encodeElementId(id); }

Bytes elem(uint32_t id, const Bytes& payload) {
  Bytes out = idBytes(id);
  append(out, ebmlsafe::encodeDataSize(payload.size()));
  append(out, payload);
  return out;
}

Bytes elemRawSize(uint32_t id, const Bytes& rawSize, const Bytes& payload) {
  Bytes out = idBytes(id);
  append(out, rawSize);
  append(out, payload);
  return out;
}

Bytes elemUnknownSize(uint32_t id, const Bytes& payload) {
  Bytes out = idBytes(id);
  out.push_back(0xFF);
  append(out, payload);
  return out;
}

Bytes uintElem(uint32_t id, uint64_t value, unsigned width) {
  Bytes payload;
  appendBe(payload, value, width);
  return elem(id, payload);
}

Bytes strElem(uint32_t id, const std::string& text) {
  Bytes payload(text.begin(), text.end());
  return elem(id, payload);
}

Bytes ebmlHeader(const std::string& docType, unsigned maxId = 4,
                 unsigned maxSize = 8) {
  Bytes body;
  append(body, uintElem(ebmlsafe::kIdEbmlMaxIdLength, maxId, 1));
  append(body, uintElem(ebmlsafe::kIdEbmlMaxSizeLength, maxSize, 1));
  append(body, strElem(ebmlsafe::kIdDocType, docType));
  return elem(ebmlsafe::kIdEbml, body);
}

Bytes trackEntry(uint64_t number, uint64_t type) {
  Bytes body;
  append(body, uintElem(ebmlsafe::kIdTrackNumber, number, 1));
  append(body, uintElem(ebmlsafe::kIdTrackType, type, 1));
  return elem(ebmlsafe::kIdTrackEntry, body);
}

// SimpleBlock: track vint, int16 timestamp, flags byte, frame payload.
Bytes simpleBlock(uint64_t track, int16_t timestamp, uint8_t flags,
                  const Bytes& payload) {
  Bytes body;
  append(body, ebmlsafe::encodeDataSize(track));
  uint16_t ts = static_cast<uint16_t>(timestamp);
  appendBe(body, ts, 2);
  appendU8(body, flags);
  append(body, payload);
  return elem(ebmlsafe::kIdSimpleBlock, body);
}

bool parseOk(const Bytes& bytes, Document& doc, ParseError& err) {
  return ebmlsafe::parseBuffer(bytes.data(), bytes.size(), doc, err);
}

// Builds a well-formed webm document; extra segment children (e.g. crafted
// SeekHead structures) can be injected before the Tracks element.
Bytes validWebm(const Bytes& extraSegmentChildren = {},
                const Bytes& clusterChildrenOverride = {},
                bool unknownSegment = false) {
  Bytes tracksBody;
  append(tracksBody, trackEntry(1, 1));   // video track
  append(tracksBody, trackEntry(2, 2));   // audio track
  Bytes tracks = elem(ebmlsafe::kIdTracks, tracksBody);

  Bytes clusterBody;
  if (!clusterChildrenOverride.empty()) {
    append(clusterBody, clusterChildrenOverride);
  } else {
    Bytes frame(16, 0xAA);
    append(clusterBody, simpleBlock(1, 0, 0x80, frame));
  }
  Bytes cluster = elem(ebmlsafe::kIdCluster, clusterBody);

  Bytes info = elem(ebmlsafe::kIdInfo,
                    uintElem(0x2AD7B1u, 1000000, 4));  // TimecodeScale

  Bytes segmentBody;
  append(segmentBody, extraSegmentChildren);
  append(segmentBody, info);
  append(segmentBody, tracks);
  append(segmentBody, cluster);

  Bytes out = ebmlHeader("webm");
  if (unknownSegment) {
    append(out, elemUnknownSize(ebmlsafe::kIdSegment, segmentBody));
  } else {
    append(out, elem(ebmlsafe::kIdSegment, segmentBody));
  }
  return out;
}

void testValidDocuments() {
  {
    Document doc;
    ParseError err;
    EXPECT_TRUE(parseOk(validWebm(), doc, err));
    EXPECT_EQ(err.code, ErrorCode::Ok);
    EXPECT_EQ(doc.docType, std::string("webm"));
    EXPECT_EQ(doc.tracks.size(), size_t{2});
    EXPECT_EQ(doc.tracks[0].number, uint64_t{1});
    EXPECT_EQ(doc.blocks.size(), size_t{1});
    EXPECT_EQ(doc.blocks[0].trackNumber, uint64_t{1});
    EXPECT_EQ(doc.blocks[0].lacing, Lacing::None);
    EXPECT_EQ(doc.blocks[0].frameCount, 1u);
    EXPECT_EQ(doc.blocks[0].frameSizes[0], size_t{16});
  }
  {
    Document doc;
    ParseError err;
    Bytes mkv = validWebm();
    // Swap the header for a matroska DocType.
    Bytes rebuilt = ebmlHeader("matroska");
    rebuilt.insert(rebuilt.end(), mkv.begin() +
                                      static_cast<long>(
                                          ebmlHeader("webm").size()),
                   mkv.end());
    EXPECT_TRUE(parseOk(rebuilt, doc, err));
    EXPECT_EQ(doc.docType, std::string("matroska"));
  }
  {
    // Unknown-sized Segment and Cluster are both legal.
    Document doc;
    ParseError err;
    Bytes clusterBody;
    append(clusterBody, simpleBlock(1, 0, 0x80, Bytes(8, 0x01)));
    Bytes cluster = elemUnknownSize(ebmlsafe::kIdCluster, clusterBody);
    Bytes tracks = elem(ebmlsafe::kIdTracks, trackEntry(1, 1));
    Bytes segBody;
    append(segBody, tracks);
    append(segBody, cluster);
    Bytes bytes = ebmlHeader("webm");
    append(bytes, elemUnknownSize(ebmlsafe::kIdSegment, segBody));
    EXPECT_TRUE(parseOk(bytes, doc, err));
    EXPECT_TRUE(doc.segmentUnknownSize);
    EXPECT_EQ(doc.blocks.size(), size_t{1});
  }
}

// Lacing flag encoding: bits 4:3 of the block flags field.
uint8_t lacingFlags(Lacing mode) {
  return static_cast<uint8_t>(0x80u |
                              (static_cast<unsigned>(mode) << 1));
}

Bytes lacedBlock(Lacing mode, uint8_t frameCountMinusOne,
                 const Bytes& laceHeader, const Bytes& frameData) {
  Bytes payload;
  appendU8(payload, frameCountMinusOne);
  append(payload, laceHeader);
  append(payload, frameData);
  return simpleBlock(1, 0, lacingFlags(mode), payload);
}

void testXiphLacing() {
  // 3 frames of sizes 10, 255, 14. Xiph header: 10, FF 00, 14.
  Bytes header{10, 0xFF, 0x00, 14};
  Bytes frames(10 + 255 + 14, 0x33);
  Bytes block = lacedBlock(Lacing::Xiph, 2, header, frames);
  Document doc;
  ParseError err;
  EXPECT_TRUE(parseOk(validWebm({}, block), doc, err));
  const BlockInfo& info = doc.blocks[0];
  EXPECT_EQ(info.lacing, Lacing::Xiph);
  EXPECT_EQ(info.frameCount, 3u);
  EXPECT_EQ(info.frameSizes[0], size_t{10});
  EXPECT_EQ(info.frameSizes[1], size_t{255});
  EXPECT_EQ(info.frameSizes[2], size_t{15});

  // Attack: declared frame size 200 twice but only 10 frame bytes present.
  Bytes badHeader{200, 200};
  Bytes badFrames(10, 0x00);
  Bytes badBlock = lacedBlock(Lacing::Xiph, 2, badHeader, badFrames);
  Document doc2;
  ParseError err2;
  EXPECT_FALSE(parseOk(validWebm({}, badBlock), doc2, err2));
  EXPECT_EQ(err2.code, ErrorCode::LacingFrameOverflow);

  // Attack: Xiph header runs past the block end without a terminator.
  Bytes truncHeader{0x05, 0xFF};
  Bytes truncFrames(5, 0x00);
  Bytes truncBlock =
      lacedBlock(Lacing::Xiph, 2, truncHeader, truncFrames);
  Document doc3;
  ParseError err3;
  EXPECT_FALSE(parseOk(validWebm({}, truncBlock), doc3, err3));
  EXPECT_EQ(err3.code, ErrorCode::LacingFrameOverflow);
}

void testFixedSizeLacing() {
  // 4 equal frames of 5 bytes each -> 20 byte frame region.
  Bytes frames(20, 0x44);
  Bytes block = lacedBlock(Lacing::FixedSize, 3, Bytes{}, frames);
  Document doc;
  ParseError err;
  EXPECT_TRUE(parseOk(validWebm({}, block), doc, err));
  const BlockInfo& info = doc.blocks[0];
  EXPECT_EQ(info.lacing, Lacing::FixedSize);
  EXPECT_EQ(info.frameCount, 4u);
  for (size_t size : info.frameSizes) EXPECT_EQ(size, size_t{5});

  // Attack: 20 bytes cannot be split evenly across 3 frames.
  Bytes badBlock = lacedBlock(Lacing::FixedSize, 2, Bytes{}, frames);
  Document doc2;
  ParseError err2;
  EXPECT_FALSE(parseOk(validWebm({}, badBlock), doc2, err2));
  EXPECT_EQ(err2.code, ErrorCode::LacingFrameOverflow);
}

// Encodes a Matroska EBML-lacing signed delta VINT (1-octet form). The bias
// for one octet is 2^(7-1) - 1 = 63.
Bytes signedLacingVint(int64_t delta) {
  uint64_t raw = static_cast<uint64_t>(delta + 63);
  return ebmlsafe::encodeDataSize(raw);
}

void testEbmlLacing() {
  // 3 frames: first 12 bytes, delta +3 -> 15, last fills the remainder.
  Bytes header;
  append(header, ebmlsafe::encodeDataSize(12));   // unsigned first size
  append(header, signedLacingVint(3));             // +3 -> 15
  size_t firstTwo = 12 + 15;
  Bytes frames(firstTwo + 9, 0x55);
  Bytes block = lacedBlock(Lacing::Ebml, 2, header, frames);
  Document doc;
  ParseError err;
  EXPECT_TRUE(parseOk(validWebm({}, block), doc, err));
  const BlockInfo& info = doc.blocks[0];
  EXPECT_EQ(info.lacing, Lacing::Ebml);
  EXPECT_EQ(info.frameCount, 3u);
  EXPECT_EQ(info.frameSizes[0], size_t{12});
  EXPECT_EQ(info.frameSizes[1], size_t{15});
  EXPECT_EQ(info.frameSizes[2], size_t{9});

  // Attack: negative delta drives the second frame size below zero.
  Bytes badHeader;
  append(badHeader, ebmlsafe::encodeDataSize(10));
  append(badHeader, signedLacingVint(-20));
  Bytes badFrames(40, 0x00);
  Bytes badBlock = lacedBlock(Lacing::Ebml, 2, badHeader, badFrames);
  Document doc2;
  ParseError err2;
  EXPECT_FALSE(parseOk(validWebm({}, badBlock), doc2, err2));
  EXPECT_EQ(err2.code, ErrorCode::LacingFrameOverflow);

  // Attack: first frame alone exceeds the whole payload.
  Bytes hugeHeader;
  append(hugeHeader, ebmlsafe::encodeDataSize(200));
  append(hugeHeader, signedLacingVint(0));
  Bytes hugeBlock = lacedBlock(Lacing::Ebml, 2, hugeHeader, Bytes(10, 0));
  Document doc3;
  ParseError err3;
  EXPECT_FALSE(parseOk(validWebm({}, hugeBlock), doc3, err3));
  EXPECT_EQ(err3.code, ErrorCode::LacingFrameOverflow);
}

void testVintStrictness() {
  // Non-shortest Element ID: 0x80 re-encoded as 4-byte 0x10000080.
  {
    Bytes bytes = ebmlHeader("webm");
    bytes.insert(bytes.end(), {0x10, 0x00, 0x00, 0x80});
    bytes.push_back(0x80);
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::NonShortestElementId);
  }
  // Element ID starting with 0x00 (VINT marker too far out).
  {
    Bytes bytes = ebmlHeader("webm");
    bytes.insert(bytes.end(), {0x00, 0x00, 0x00, 0x00});
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::ElementIdReservedZero);
  }
  // 5-byte Element ID exceeds the 4 octet cap.
  {
    Bytes bytes = ebmlHeader("webm");
    bytes.insert(bytes.end(), {0x08, 0xFF, 0xFF, 0xFF, 0xFF});
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::ElementIdTooLong);
  }
  // All-ones payload Element ID is reserved.
  {
    Document doc;
    ParseError err;
    Bytes bytes{0xFF};
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::ElementIdReservedAllOnes);
  }
  // Unknown-sized all-ones VINT on a leaf element (DocType) is rejected.
  {
    Bytes headerBody;
    append(headerBody,
           elemRawSize(ebmlsafe::kIdDocType, {0xFF},
                       Bytes{'w', 'e', 'b', 'm'}));
    Bytes badHeader = elem(ebmlsafe::kIdEbml, headerBody);
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(badHeader, doc, err));
    EXPECT_EQ(err.code, ErrorCode::UnknownSizeNotAllowed);
  }
  // Non-shortest Data Size encoding (value 1 as 4-byte 0x10000001).
  {
    Bytes badDocType =
        elemRawSize(ebmlsafe::kIdDocType,
                    {0x10, 0x00, 0x00, 0x01}, Bytes{'w', 'e', 'b', 'm'});
    Bytes badHeader = elem(ebmlsafe::kIdEbml, badDocType);
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(badHeader, doc, err));
    EXPECT_EQ(err.code, ErrorCode::NonShortestDataSize);
  }
  // Truncated input inside a VINT.
  {
    Document doc;
    ParseError err;
    Bytes bytes{0x1A};  // 4-byte ID marker with no following bytes
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::TruncatedInput);
  }
  // Non-shortest Element ID in a 2-byte VINT (payload 0x7F fits one byte).
  {
    // 0x407F carries payload 127, already encodable as the 1-byte ID 0xFF
    // (were it not reserved); the 2-byte form is non-shortest regardless.
    Bytes bytes = ebmlHeader("webm");
    bytes.insert(bytes.end(), {0x40, 0x7F, 0x80});
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::NonShortestElementId);
  }
  // Unknown-sized VINT on a leaf inside the Segment (SimpleBlock) rejected.
  {
    Bytes badBlock = elemUnknownSize(ebmlsafe::kIdSimpleBlock,
                                     Bytes{0x81, 0x00, 0x00, 0x00});
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(validWebm({}, badBlock), doc, err));
    EXPECT_EQ(err.code, ErrorCode::UnknownSizeNotAllowed);
  }
}

void testBoundsAndDepth() {
  // Child declared larger than its parent (TrackEntry inside Tracks).
  {
    Bytes entryBody;
    append(entryBody, uintElem(ebmlsafe::kIdTrackNumber, 1, 1));
    Bytes bloatedEntry =
        elemRawSize(ebmlsafe::kIdTrackEntry,
                    ebmlsafe::encodeDataSize(200), entryBody);
    Bytes tracks = elem(ebmlsafe::kIdTracks, bloatedEntry);
    Bytes segment = elem(ebmlsafe::kIdSegment, tracks);
    Bytes bytes = ebmlHeader("webm");
    append(bytes, segment);
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::ChildOutOfParentBounds);
  }
  // Master nesting deeper than the 32 level limit.
  {
    Bytes payload = uintElem(ebmlsafe::kIdTrackNumber, 1, 1);
    Bytes nested = elem(ebmlsafe::kIdBlockGroup, payload);
    for (int i = 0; i < 34; ++i) {
      nested = elem(ebmlsafe::kIdBlockGroup, nested);
    }
    Bytes cluster = elem(ebmlsafe::kIdCluster, nested);
    Bytes tracks = elem(ebmlsafe::kIdTracks, trackEntry(1, 1));
    Bytes segBody;
    append(segBody, tracks);
    append(segBody, cluster);
    Bytes bytes = ebmlHeader("webm");
    append(bytes, elem(ebmlsafe::kIdSegment, segBody));
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::MasterDepthLimitExceeded);
  }
  // Header limit violations.
  {
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(ebmlHeader("webm", 5, 8), doc, err));
    EXPECT_EQ(err.code, ErrorCode::MaxIdLengthViolation);
  }
  {
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(ebmlHeader("webm", 4, 9), doc, err));
    EXPECT_EQ(err.code, ErrorCode::MaxSizeLengthViolation);
  }
  {
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(ebmlHeader("avi"), doc, err));
    EXPECT_EQ(err.code, ErrorCode::UnsupportedDocType);
  }
  {
    Document doc;
    ParseError err;
    // 0xEC is a valid 1-byte VINT but not the EBML header ID.
    EXPECT_FALSE(parseOk(Bytes{0xEC, 0x80}, doc, err));
    EXPECT_EQ(err.code, ErrorCode::MissingEbmlHeader);
  }
}

struct SeekSpec {
  uint32_t targetId;
  size_t targetAbsolutePos;
};

Bytes seekEntry(SeekSpec spec, size_t segmentDataPos) {
  Bytes body;
  Bytes idRaw = idBytes(spec.targetId);
  append(body, elem(ebmlsafe::kIdSeekId, idRaw));
  uint64_t relative = spec.targetAbsolutePos - segmentDataPos;
  append(body, uintElem(ebmlsafe::kIdSeekPosition, relative, 4));
  return elem(ebmlsafe::kIdSeek, body);
}

// Wraps pre-built Seek entries (their pointers already resolved) into a head.
Bytes seekHeadFrom(const Bytes& entries) {
  return elem(ebmlsafe::kIdSeekHead, entries);
}

void testSeekHeadValid() {
  // Layout: SeekHead -> Info. The head points at the Info header.
  Bytes tracks = elem(ebmlsafe::kIdTracks, trackEntry(1, 1));
  Bytes info = elem(ebmlsafe::kIdInfo, Bytes{});
  Bytes cluster = elem(ebmlsafe::kIdCluster,
                       simpleBlock(1, 0, 0x80, Bytes(4, 0xCC)));

  // First estimate with a zero position, then rebuild with the real offset.
  Bytes placeholder = seekEntry({ebmlsafe::kIdInfo, 0}, 0);
  size_t headSize = seekHeadFrom(placeholder).size();
  Bytes segmentPrefix = ebmlHeader("webm");
  size_t segmentHeaderSize =
      idBytes(ebmlsafe::kIdSegment).size() +
      ebmlsafe::encodeDataSize(headSize + info.size() + tracks.size() +
                               cluster.size())
          .size();
  size_t segmentDataPos = segmentPrefix.size() + segmentHeaderSize;
  size_t infoPos = segmentDataPos + headSize;

  Bytes entries = seekEntry({ebmlsafe::kIdInfo, infoPos}, segmentDataPos);
  Bytes head = seekHeadFrom(entries);
  EXPECT_EQ(head.size(), headSize);

  Bytes segBody;
  append(segBody, head);
  append(segBody, info);
  append(segBody, tracks);
  append(segBody, cluster);
  Bytes bytes = segmentPrefix;
  append(bytes, elem(ebmlsafe::kIdSegment, segBody));

  Document doc;
  ParseError err;
  EXPECT_TRUE(parseOk(bytes, doc, err));

  // Wrong target ID at the pointed location -> mismatch.
  Bytes wrongEntries =
      seekEntry({ebmlsafe::kIdTracks, infoPos}, segmentDataPos);
  Bytes wrongHead = seekHeadFrom(wrongEntries);
  Bytes wrongBody;
  append(wrongBody, wrongHead);
  append(wrongBody, info);
  append(wrongBody, tracks);
  append(wrongBody, cluster);
  Bytes wrongBytes = segmentPrefix;
  append(wrongBytes, elem(ebmlsafe::kIdSegment, wrongBody));
  Document doc2;
  ParseError err2;
  EXPECT_FALSE(parseOk(wrongBytes, doc2, err2));
  EXPECT_EQ(err2.code, ErrorCode::SeekTargetMismatch);

  // Position beyond the Segment range.
  Bytes oobEntries =
      seekEntry({ebmlsafe::kIdInfo, segmentDataPos + 4096},
                segmentDataPos);
  Bytes oobHead = seekHeadFrom(oobEntries);
  Bytes oobBody;
  append(oobBody, oobHead);
  append(oobBody, info);
  append(oobBody, tracks);
  Bytes oobBytes = segmentPrefix;
  append(oobBytes, elem(ebmlsafe::kIdSegment, oobBody));
  Document doc3;
  ParseError err3;
  EXPECT_FALSE(parseOk(oobBytes, doc3, err3));
  EXPECT_EQ(err3.code, ErrorCode::SeekOutOfRange);
}

// Builds two heads where each Seek entry's pointer is supplied explicitly.
Bytes rawHead(const std::vector<std::pair<uint32_t, uint64_t>>& entries,
              size_t segmentDataPos) {
  Bytes body;
  for (const auto& entry : entries) {
    Bytes seekBody;
    append(seekBody, elem(ebmlsafe::kIdSeekId, idBytes(entry.first)));
    append(seekBody,
           uintElem(ebmlsafe::kIdSeekPosition, entry.second, 4));
    append(body, elem(ebmlsafe::kIdSeek, seekBody));
  }
  (void)segmentDataPos;
  return elem(ebmlsafe::kIdSeekHead, body);
}

void testSeekHeadCycles() {
  Bytes tracks = elem(ebmlsafe::kIdTracks, trackEntry(1, 1));
  Bytes cluster = elem(ebmlsafe::kIdCluster,
                       simpleBlock(1, 0, 0x80, Bytes(4, 0)));

  auto assemble = [&](const Bytes& headA, const Bytes& headB) {
    Bytes segBody;
    append(segBody, headA);
    append(segBody, headB);
    append(segBody, tracks);
    append(segBody, cluster);
    Bytes out = ebmlHeader("webm");
    append(out, elem(ebmlsafe::kIdSegment, segBody));
    return out;
  };

  // Resolve segment / head offsets with placeholder heads first.
  Bytes placeholder = rawHead({{ebmlsafe::kIdInfo, 0}}, 0);
  size_t headSize = placeholder.size();
  Bytes prefix = ebmlHeader("webm");
  size_t segHeader =
      idBytes(ebmlsafe::kIdSegment).size() +
      ebmlsafe::encodeDataSize(2 * headSize + tracks.size() +
                               cluster.size())
          .size();
  size_t segData = prefix.size() + segHeader;
  size_t headAPos = segData;
  size_t headBPos = segData + headSize;

  // Self reference: head A points at its own header start.
  Bytes selfHead =
      rawHead({{ebmlsafe::kIdSeekHead, headAPos - segData}}, segData);
  Bytes otherHead =
      rawHead({{ebmlsafe::kIdTracks,
                headBPos + headSize - segData}},
              segData);
  Document doc;
  ParseError err;
  EXPECT_FALSE(parseOk(assemble(selfHead, otherHead), doc, err));
  EXPECT_EQ(err.code, ErrorCode::SeekCycleDetected);

  // Mutual reference: A -> B -> A.
  Bytes headA =
      rawHead({{ebmlsafe::kIdSeekHead, headBPos - segData}}, segData);
  Bytes headB =
      rawHead({{ebmlsafe::kIdSeekHead, headAPos - segData}}, segData);
  Document doc2;
  ParseError err2;
  EXPECT_FALSE(parseOk(assemble(headA, headB), doc2, err2));
  EXPECT_EQ(err2.code, ErrorCode::SeekCycleDetected);

  // Sanity: a head chain A -> B where B points onward to a real leaf is fine.
  Bytes leafHead =
      rawHead({{ebmlsafe::kIdTracks,
                headBPos + headSize - segData}},
              segData);
  Bytes chainHead =
      rawHead({{ebmlsafe::kIdSeekHead, headBPos - segData}}, segData);
  Document doc3;
  ParseError err3;
  EXPECT_TRUE(parseOk(assemble(chainHead, leafHead), doc3, err3));
}

void testTrackAndBlockValidation() {
  // Duplicate TrackNumber across two TrackEntry elements.
  {
    Bytes tracksBody;
    append(tracksBody, trackEntry(1, 1));
    append(tracksBody, trackEntry(1, 2));
    Bytes tracks = elem(ebmlsafe::kIdTracks, tracksBody);
    Bytes cluster = elem(ebmlsafe::kIdCluster,
                         simpleBlock(1, 0, 0x80, Bytes(4, 0)));
    Bytes segBody;
    append(segBody, tracks);
    append(segBody, cluster);
    Bytes bytes = ebmlHeader("webm");
    append(bytes, elem(ebmlsafe::kIdSegment, segBody));
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::DuplicateTrackNumber);
  }
  // Zero TrackNumber is invalid.
  {
    Bytes tracks =
        elem(ebmlsafe::kIdTracks, trackEntry(0, 1));
    Bytes bytes = ebmlHeader("webm");
    append(bytes, elem(ebmlsafe::kIdSegment, tracks));
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(bytes, doc, err));
    EXPECT_EQ(err.code, ErrorCode::InvalidTrackNumber);
  }
  // SimpleBlock referencing an undeclared track.
  {
    Bytes badBlock = simpleBlock(99, 0, 0x80, Bytes(4, 0));
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(validWebm({}, badBlock), doc, err));
    EXPECT_EQ(err.code, ErrorCode::UnknownTrackReference);
  }
  // Truncated block header (track vint + 2 bytes only).
  {
    Bytes blockBody;
    append(blockBody, ebmlsafe::encodeDataSize(1));
    appendU8(blockBody, 0x00);
    appendU8(blockBody, 0x10);
    Bytes truncated = elem(ebmlsafe::kIdSimpleBlock, blockBody);
    Document doc;
    ParseError err;
    EXPECT_FALSE(parseOk(validWebm({}, truncated), doc, err));
    EXPECT_EQ(err.code, ErrorCode::BlockTruncated);
  }
  // Plain Block inside BlockGroup is audited as well.
  {
    Bytes frame(6, 0x77);
    Bytes blockPayload;
    append(blockPayload, ebmlsafe::encodeDataSize(2));
    appendBe(blockPayload, 0, 2);
    appendU8(blockPayload, 0x00);
    append(blockPayload, frame);
    Bytes block = elem(ebmlsafe::kIdBlock, blockPayload);
    Bytes group = elem(ebmlsafe::kIdBlockGroup, block);
    Bytes cluster = elem(ebmlsafe::kIdCluster, group);
    Bytes tracks = elem(ebmlsafe::kIdTracks, trackEntry(2, 2));
    Bytes segBody;
    append(segBody, tracks);
    append(segBody, cluster);
    Bytes bytes = ebmlHeader("webm");
    append(bytes, elem(ebmlsafe::kIdSegment, segBody));
    Document doc;
    ParseError err;
    EXPECT_TRUE(parseOk(bytes, doc, err));
    EXPECT_EQ(doc.blocks.size(), size_t{1});
    EXPECT_EQ(doc.blocks[0].trackNumber, uint64_t{2});
  }
}

void testVintHelpers() {
  // Round-trip shortest Data Size encoding across width boundaries.
  // Note: 2^(7n)-1 values (e.g. 127) collide with the all-ones unknown-size
  // VINT and are excluded from ordinary round-trip samples.
  const uint64_t samples[] = {0,   1,   126,  128,  16383, 16384,
                              255, 256, 65535, 1u << 28,
                              (uint64_t{1} << 56) - 2};
  for (uint64_t sample : samples) {
    Bytes encoded = ebmlsafe::encodeDataSize(sample);
    ParseError err;
    uint64_t decoded = 0;
    bool unknown = true;
    size_t len = 0;
    EXPECT_TRUE(ebmlsafe::decodeDataSize(
        encoded.data(), encoded.size(), 0, ebmlsafe::kIdCluster, decoded,
        unknown, len, err));
    EXPECT_FALSE(unknown);
    EXPECT_EQ(decoded, sample);
    EXPECT_EQ(len, encoded.size());
  }
  // Unknown size only survives on Segment / Cluster.
  {
    Bytes ff{0xFF};
    uint64_t value = 1;
    bool unknown = false;
    size_t len = 0;
    ParseError err;
    EXPECT_TRUE(ebmlsafe::decodeDataSize(
        ff.data(), 1, 0, ebmlsafe::kIdCluster, value, unknown, len, err));
    EXPECT_TRUE(unknown);
    ParseError err2;
    EXPECT_FALSE(ebmlsafe::decodeDataSize(
        ff.data(), 1, 0, ebmlsafe::kIdDocType, value, unknown, len, err2));
    EXPECT_EQ(err2.code, ErrorCode::UnknownSizeNotAllowed);
  }
}

}  // namespace

int main() {
  testValidDocuments();
  testXiphLacing();
  testFixedSizeLacing();
  testEbmlLacing();
  testVintStrictness();
  testBoundsAndDepth();
  testSeekHeadValid();
  testSeekHeadCycles();
  testTrackAndBlockValidation();
  testVintHelpers();

  std::printf("ebmlsafe tests: %d checks, %d failures\n", g_checks,
              g_failures);
  return g_failures == 0 ? 0 : 1;
}
