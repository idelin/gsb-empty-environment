#include "ebmlsafe/ebml_parser.hpp"

#include <algorithm>
#include <set>

namespace ebmlsafe {
namespace {

constexpr uint64_t u64AllOnes(unsigned width) {
  return width >= 64 ? ~uint64_t{0}
                     : ((uint64_t{1} << width) - uint64_t{1});
}

bool isKnownMaster(uint32_t id) {
  switch (id) {
    case kIdEbml:
    case kIdSegment:
    case kIdInfo:
    case kIdSeekHead:
    case kIdSeek:
    case kIdTracks:
    case kIdTrackEntry:
    case kIdCluster:
    case kIdBlockGroup:
      return true;
    default:
      return false;
  }
}

unsigned vintLengthFromFirstByte(uint8_t first) {
  if (first & 0x80u) return 1;
  if (first & 0x40u) return 2;
  if (first & 0x20u) return 3;
  if (first & 0x10u) return 4;
  if (first & 0x08u) return 5;
  if (first & 0x04u) return 6;
  if (first & 0x02u) return 7;
  return 8;
}

// Strips the VINT length marker and returns the remaining data payload.
uint64_t vintDataValue(const uint8_t* p, unsigned len) {
  uint64_t value = 0;
  for (unsigned i = 0; i < len; ++i) {
    value = (value << 8) | p[i];
  }
  return value & u64AllOnes(7u * len);
}

bool bytesAllOnes(const uint8_t* p, unsigned len) {
  for (unsigned i = 0; i < len; ++i) {
    if (p[i] != 0xFFu) return false;
  }
  return true;
}

// A VINT is in shortest (canonical) form when its data payload cannot fit into
// one fewer octet, i.e. payload >= 2^(7*(len-1)). Single-byte VINTs always
// pass. This rejects e.g. a 4-byte 0x10000080 re-encoding of ID 0x80.
bool isShortestVint(uint64_t payload, unsigned len) {
  if (len <= 1) return true;
  unsigned minBits = 7u * (len - 1u);
  if (minBits >= 64) return payload != 0;
  return payload >= (uint64_t{1} << minBits);
}

bool addNoOverflow(size_t base, uint64_t add, size_t& result) {
  if (add > static_cast<uint64_t>(~size_t{0} - base)) return false;
  result = base + static_cast<size_t>(add);
  return true;
}

bool readUnsigned(const ElementNode& node, const uint8_t* data,
                  uint64_t& value) {
  size_t len = node.dataEnd - node.dataPos;
  if (len == 0 || len > 8) return false;
  value = 0;
  for (size_t i = node.dataPos; i < node.dataEnd; ++i) {
    value = (value << 8) | data[i];
  }
  return true;
}

bool readString(const ElementNode& node, const uint8_t* data,
                std::string& value) {
  if (node.dataEnd < node.dataPos) return false;
  value.assign(reinterpret_cast<const char*>(data + node.dataPos),
               node.dataEnd - node.dataPos);
  return true;
}

const ElementNode* findFirstChild(const ElementNode& parent, uint32_t id) {
  for (const auto& child : parent.children) {
    if (child.id == id) return &child;
  }
  return nullptr;
}

void collectChildren(const ElementNode& parent, uint32_t id,
                     std::vector<const ElementNode*>& out) {
  for (const auto& child : parent.children) {
    if (child.id == id) out.push_back(&child);
  }
}

}  // namespace

bool decodeElementId(const uint8_t* data, size_t size, size_t pos,
                     uint32_t& id, size_t& length, ParseError& err) noexcept {
  auto fail = [&](ErrorCode code, const char* msg) {
    err.code = code;
    err.message = msg;
    err.offset = pos;
    return false;
  };
  if (pos >= size) return fail(ErrorCode::TruncatedInput, "truncated ID");
  uint8_t first = data[pos];
  if (first == 0x00u)
    return fail(ErrorCode::ElementIdReservedZero,
                "Element ID VINT starts with 0x00");
  unsigned len = vintLengthFromFirstByte(first);
  if (len > kMaxElementIdLength)
    return fail(ErrorCode::ElementIdTooLong,
                "Element ID VINT exceeds 4 octets");
  if (size - pos < len) return fail(ErrorCode::TruncatedInput, "truncated ID");

  uint64_t payload = vintDataValue(data + pos, len);
  if (payload == 0)
    return fail(ErrorCode::ElementIdReservedZero,
                "Element ID with all-zero payload is reserved");
  if (payload == u64AllOnes(7u * len))
    return fail(ErrorCode::ElementIdReservedAllOnes,
                "Element ID with all-ones payload is reserved");
  if (!isShortestVint(payload, len))
    return fail(ErrorCode::NonShortestElementId,
                "Element ID uses a non-shortest VINT encoding");

  uint32_t raw = 0;
  for (unsigned i = 0; i < len; ++i) {
    raw = static_cast<uint32_t>(
        (raw << 8) | data[pos + i]);
  }
  id = raw;
  length = len;
  return true;
}

bool decodeDataSize(const uint8_t* data, size_t size, size_t pos,
                    uint32_t elementId, uint64_t& value, bool& unknownSize,
                    size_t& length, ParseError& err) noexcept {
  auto fail = [&](ErrorCode code, const char* msg) {
    err.code = code;
    err.message = msg;
    err.offset = pos;
    return false;
  };
  if (pos >= size)
    return fail(ErrorCode::TruncatedInput, "truncated data size");
  uint8_t first = data[pos];
  if (first == 0x00u)
    return fail(ErrorCode::InvalidDataSize,
                "Data Size VINT starts with 0x00");
  unsigned len = vintLengthFromFirstByte(first);
  if (len > kMaxDataSizeLength)
    return fail(ErrorCode::InvalidDataSize,
                "Data Size VINT exceeds 8 octets");
  if (size - pos < len)
    return fail(ErrorCode::TruncatedInput, "truncated data size");

  unknownSize = bytesAllOnes(data + pos, len);
  if (unknownSize) {
    if (elementId != kIdSegment && elementId != kIdCluster)
      return fail(ErrorCode::UnknownSizeNotAllowed,
                  "unknown-sized (all-ones) VINT only allowed on "
                  "Segment / Cluster masters");
    value = 0;
    length = len;
    return true;
  }

  uint64_t payload = vintDataValue(data + pos, len);
  if (!isShortestVint(payload, len))
    return fail(ErrorCode::NonShortestDataSize,
                "Data Size uses a non-shortest VINT encoding");
  value = payload;
  length = len;
  return true;
}

std::vector<uint8_t> encodeDataSize(uint64_t value) {
  unsigned needed = 1;
  // Shortest length: value must fit in 7*(len-1) payload bits.
  while (needed < 8 && value >= (uint64_t{1} << (7u * needed))) ++needed;
  std::vector<uint8_t> out;
  for (unsigned i = needed; i-- > 0;) {
    uint8_t byte = static_cast<uint8_t>(
        (value >> (8u * i)) & 0xFFu);
    out.push_back(byte);
  }
  out.front() = static_cast<uint8_t>(
      out.front() | static_cast<uint8_t>(1u << (8u - needed)));
  return out;
}

std::vector<uint8_t> encodeElementId(uint32_t id) {
  std::vector<uint8_t> raw;
  for (int shift = 24; shift >= 0; shift -= 8) {
    uint8_t byte = static_cast<uint8_t>((id >> shift) & 0xFFu);
    if (!raw.empty() || byte != 0) raw.push_back(byte);
  }
  if (raw.empty()) raw.push_back(0);
  return raw;
}

class Parser {
 public:
  Parser(const uint8_t* data, size_t size, ParseError& err)
      : data_(data), size_(size), err_(err) {}

  bool parse(Document& doc) {
    doc.root.headerPos = 0;
    doc.root.dataPos = 0;
    doc.root.dataEnd = size_;
    if (!parseChildren(doc.root, 0, size_, /*depth=*/0)) return false;
    if (doc.root.children.empty())
      return fail(ErrorCode::MissingEbmlHeader, "empty input", 0);
    if (doc.root.children.front().id != kIdEbml)
      return fail(ErrorCode::MissingEbmlHeader,
                  "input does not start with an EBML header", 0);

    if (!auditEbmlHeader(doc)) return false;
    if (!resolveSegment(doc)) return false;
    if (!auditSeekHeads(doc)) return false;
    if (!auditTracks(doc)) return false;
    if (!auditBlocks(doc)) return false;
    return true;
  }

 private:
  const uint8_t* data_;
  size_t size_;
  ParseError& err_;

  bool fail(ErrorCode code, std::string msg, size_t offset) {
    err_.code = code;
    err_.message = std::move(msg);
    err_.offset = offset;
    return false;
  }

  // Decodes one element starting at pos; advances pos to the following
  // element. limit bounds the enclosing parent's data region.
  bool parseOne(size_t& pos, size_t limit, unsigned depth,
                ElementNode& nodeOut) {
    if (pos >= limit)
      return fail(ErrorCode::TruncatedInput,
                  "expected element but reached boundary", pos);
    size_t idLen = 0;
    if (!decodeElementId(data_, size_, pos, nodeOut.id, idLen, err_))
      return false;
    size_t sizePos = pos + idLen;
    if (sizePos > size_)
      return fail(ErrorCode::TruncatedInput, "truncated data size", sizePos);

    size_t sizeLen = 0;
    uint64_t dataSize = 0;
    if (!decodeDataSize(data_, size_, sizePos, nodeOut.id, dataSize,
                        nodeOut.unknownSize, sizeLen, err_))
      return false;

    nodeOut.headerPos = pos;
    nodeOut.dataPos = sizePos + sizeLen;
    if (nodeOut.dataPos > limit)
      return fail(ErrorCode::ChildOutOfParentBounds,
                  "element header crosses parent boundary", pos);

    if (nodeOut.unknownSize) {
      if (!isKnownMaster(nodeOut.id))
        return fail(ErrorCode::UnknownSizeNotAllowed,
                    "unknown-sized VINT on non-master / leaf element",
                    sizePos);
      nodeOut.dataEnd = limit;
      if (!parseChildren(nodeOut, nodeOut.dataPos, nodeOut.dataEnd,
                         depth + 1))
        return false;
      // An unknown-sized element consumes the remainder of the region.
      pos = limit;
      return true;
    }

    if (!addNoOverflow(nodeOut.dataPos, dataSize, nodeOut.dataEnd))
      return fail(ErrorCode::IntegerOverflow,
                  "data end exceeds 64-bit address space", pos);
    if (nodeOut.dataEnd > limit)
      return fail(ErrorCode::ChildOutOfParentBounds,
                  "element data range crosses parent boundary", pos);

    if (isKnownMaster(nodeOut.id)) {
      if (!parseChildren(nodeOut, nodeOut.dataPos, nodeOut.dataEnd,
                         depth + 1))
        return false;
    }
    pos = nodeOut.dataEnd;
    return true;
  }

  bool parseChildren(ElementNode& parent, size_t start, size_t limit,
                     unsigned depth) {
    if (depth > kMaxMasterDepth)
      return fail(ErrorCode::MasterDepthLimitExceeded,
                  "master element nesting exceeds depth limit", start);
    size_t pos = start;
    while (pos < limit) {
      ElementNode child;
      if (!parseOne(pos, limit, depth, child)) return false;
      parent.children.push_back(std::move(child));
    }
    return true;
  }

  bool auditEbmlHeader(Document& doc) {
    const ElementNode& header = doc.root.children.front();
    for (const auto& child : header.children) {
      if (child.id == kIdDocType) {
        if (!readString(child, data_, doc.docType))
          return fail(ErrorCode::UnsupportedDocType, "unreadable DocType",
                      child.headerPos);
      } else if (child.id == kIdEbmlMaxIdLength) {
        uint64_t value = 0;
        if (!readUnsigned(child, data_, value) || value == 0)
          return fail(ErrorCode::MaxIdLengthViolation,
                      "invalid EBMLMaxIDLength", child.headerPos);
        doc.ebmlMaxIdLength = static_cast<unsigned>(value);
      } else if (child.id == kIdEbmlMaxSizeLength) {
        uint64_t value = 0;
        if (!readUnsigned(child, data_, value) || value == 0)
          return fail(ErrorCode::MaxSizeLengthViolation,
                      "invalid EBMLMaxSizeLength", child.headerPos);
        doc.ebmlMaxSizeLength = static_cast<unsigned>(value);
      }
    }
    if (doc.docType != "matroska" && doc.docType != "webm")
      return fail(ErrorCode::UnsupportedDocType,
                  "DocType must be \"matroska\" or \"webm\"",
                  header.headerPos);
    if (doc.ebmlMaxIdLength > kMaxElementIdLength)
      return fail(ErrorCode::MaxIdLengthViolation,
                  "EBMLMaxIDLength exceeds 4", header.headerPos);
    if (doc.ebmlMaxSizeLength > kMaxDataSizeLength)
      return fail(ErrorCode::MaxSizeLengthViolation,
                  "EBMLMaxSizeLength exceeds 8", header.headerPos);
    return true;
  }

  bool resolveSegment(Document& doc) {
    const ElementNode* segment = nullptr;
    for (const auto& child : doc.root.children) {
      if (child.id == kIdSegment) {
        segment = &child;
        break;
      }
    }
    if (!segment)
      return fail(ErrorCode::MissingSegment, "no Segment element found",
                  doc.root.dataEnd);
    doc.segmentDataPos = segment->dataPos;
    doc.segmentDataEnd = segment->dataEnd;
    doc.segmentUnknownSize = segment->unknownSize;
    return true;
  }

  // Locates the element whose header starts at absPos and verifies its ID.
  bool findSegmentElementAt(size_t absPos, uint32_t expectedId,
                            const ElementNode*& found,
                            const ElementNode& scope) {
    for (const auto& child : scope.children) {
      if (child.headerPos == absPos) {
        found = &child;
        return child.id == expectedId;
      }
      if (isKnownMaster(child.id) && absPos >= child.dataPos &&
          absPos < child.dataEnd &&
          findSegmentElementAt(absPos, expectedId, found, child)) {
        return true;
      }
    }
    found = nullptr;
    return false;
  }

  bool auditSeekEntry(const ElementNode& seek, const ElementNode& segment,
                      std::set<size_t>& pathSet) {
    const ElementNode* idNode = findFirstChild(seek, kIdSeekId);
    const ElementNode* posNode = findFirstChild(seek, kIdSeekPosition);
    if (!idNode || !posNode)
      return fail(ErrorCode::SeekTargetMismatch,
                  "Seek entry missing SeekID or SeekPosition",
                  seek.headerPos);

    uint32_t targetId = 0;
    size_t idLen = idNode->dataEnd - idNode->dataPos;
    if (idLen == 0 || idLen > 4)
      return fail(ErrorCode::SeekTargetMismatch, "malformed SeekID",
                  idNode->headerPos);
    for (size_t i = idNode->dataPos; i < idNode->dataEnd; ++i) {
      targetId = static_cast<uint32_t>((targetId << 8) | data_[i]);
    }

    uint64_t relative = 0;
    if (!readUnsigned(*posNode, data_, relative))
      return fail(ErrorCode::SeekTargetMismatch,
                  "malformed SeekPosition", posNode->headerPos);

    size_t targetAbs = 0;
    if (!addNoOverflow(segment.dataPos, relative, targetAbs))
      return fail(ErrorCode::IntegerOverflow,
                  "SeekPosition overflows address space",
                  posNode->headerPos);
    if (targetAbs < segment.dataPos || targetAbs >= segment.dataEnd)
      return fail(ErrorCode::SeekOutOfRange,
                  "SeekPosition outside Segment data range",
                  posNode->headerPos);

    const ElementNode* found = nullptr;
    if (!findSegmentElementAt(targetAbs, targetId, found, segment) ||
        found == nullptr)
      return fail(ErrorCode::SeekTargetMismatch,
                  "SeekPosition does not point at the declared SeekID element",
                  targetAbs);

    // Cycle audit: following a SeekHead pointer must never revisit an offset
    // already on the current traversal path. Self pointers, mutual pointers
    // and longer loops all collapse onto this single visited-set check.
    if (targetId == kIdSeekHead) {
      if (!pathSet.insert(targetAbs).second)
        return fail(ErrorCode::SeekCycleDetected,
                    "SeekHead reference forms a cycle", targetAbs);
      for (const auto& child : found->children) {
        if (child.id == kIdSeek &&
            !auditSeekEntry(child, segment, pathSet))
          return false;
      }
      pathSet.erase(targetAbs);
    }
    return true;
  }

  bool auditSeekHeads(Document& doc) {
    const ElementNode* segment = nullptr;
    for (const auto& child : doc.root.children) {
      if (child.id == kIdSegment) segment = &child;
    }
    if (!segment) return false;

    std::vector<const ElementNode*> heads;
    collectChildren(*segment, kIdSeekHead, heads);
    for (const ElementNode* head : heads) {
      std::set<size_t> pathSet;
      // The root head is visited up front so an entry pointing back at it
      // (self reference) trips the cycle check immediately.
      pathSet.insert(head->headerPos);
      for (const auto& seek : head->children) {
        if (seek.id == kIdSeek &&
            !auditSeekEntry(seek, *segment, pathSet))
          return false;
      }
    }
    return true;
  }

  bool auditTracks(Document& doc) {
    const ElementNode* segment = nullptr;
    for (const auto& child : doc.root.children) {
      if (child.id == kIdSegment) segment = &child;
    }
    if (!segment) return false;

    std::set<uint64_t> seenNumbers;
    for (const auto& tracksNode : segment->children) {
      if (tracksNode.id != kIdTracks) continue;
      for (const auto& entry : tracksNode.children) {
        if (entry.id != kIdTrackEntry) continue;
        const ElementNode* numNode =
            findFirstChild(entry, kIdTrackNumber);
        const ElementNode* typeNode =
            findFirstChild(entry, kIdTrackType);
        if (!numNode || !typeNode)
          return fail(ErrorCode::MissingTrackMetadata,
                      "TrackEntry missing TrackNumber or TrackType",
                      entry.headerPos);
        TrackInfo info;
        if (!readUnsigned(*numNode, data_, info.number) ||
            info.number == 0)
          return fail(ErrorCode::InvalidTrackNumber,
                      "TrackNumber must be a non-zero unsigned integer",
                      numNode->headerPos);
        if (!readUnsigned(*typeNode, data_, info.type))
          return fail(ErrorCode::MissingTrackMetadata,
                      "unreadable TrackType", typeNode->headerPos);
        if (!seenNumbers.insert(info.number).second)
          return fail(ErrorCode::DuplicateTrackNumber,
                      "duplicate TrackNumber across TrackEntry elements",
                      numNode->headerPos);
        doc.tracks.push_back(info);
      }
    }
    if (doc.tracks.empty())
      return fail(ErrorCode::MissingTrackMetadata,
                  "no TrackEntry elements found in Tracks", 0);
    return true;
  }

  static bool readBlockVint(const uint8_t* data, size_t end, size_t& pos,
                            uint64_t& value) {
    if (pos >= end) return false;
    unsigned len = vintLengthFromFirstByte(data[pos]);
    if (len > 8 || end - pos < len) return false;
    value = vintDataValue(data + pos, len);
    pos += len;
    return true;
  }

  static int64_t applySignedVintBias(uint64_t raw, unsigned len) {
    // Matroska signed VINT mapping (RFC 8794): subtract 2^(7n-1) - 1.
    uint64_t bits = 7u * len;
    uint64_t bias = (uint64_t{1} << (bits - 1u)) - 1u;
    return static_cast<int64_t>(raw) - static_cast<int64_t>(bias);
  }

  // Validates one SimpleBlock / Block payload, including every lacing mode.
  bool auditBlockPayload(const ElementNode& block, Document& doc,
                         BlockInfo& info) {
    size_t blockEnd = block.dataEnd;
    size_t pos = block.dataPos;
    uint64_t trackRaw = 0;
    if (!readBlockVint(data_, blockEnd, pos, trackRaw))
      return fail(ErrorCode::BlockTruncated,
                  "block header track number truncated", block.headerPos);
    info.trackNumber = trackRaw;
    info.headerPos = block.headerPos;

    if (blockEnd - pos < 3)
      return fail(ErrorCode::BlockTruncated,
                  "block header missing timestamp / flags", block.headerPos);
    uint16_t tsRaw = static_cast<uint16_t>(
        (static_cast<uint16_t>(data_[pos]) << 8) | data_[pos + 1]);
    info.relativeTimestamp = static_cast<int16_t>(tsRaw);
    info.flags = data_[pos + 2];
    pos += 3;

    bool trackKnown = std::any_of(
        doc.tracks.begin(), doc.tracks.end(),
        [&](const TrackInfo& t) { return t.number == info.trackNumber; });
    if (!trackKnown)
      return fail(ErrorCode::UnknownTrackReference,
                  "block references a TrackNumber absent from Tracks",
                  block.headerPos);

    unsigned lacingBits = (info.flags >> 1) & 0x03u;
    info.lacing = static_cast<Lacing>(lacingBits);
    size_t payloadSize = blockEnd - pos;
    info.payloadSize = payloadSize;

    if (lacingBits == static_cast<unsigned>(Lacing::None)) {
      info.frameCount = 1;
      info.frameSizes.push_back(payloadSize);
      doc.blocks.push_back(info);
      return true;
    }
    if (payloadSize == 0)
      return fail(ErrorCode::LacingMalformed,
                  "laced block has no lacing header", block.headerPos);
    uint8_t frameCountMinusOne = data_[pos];
    ++pos;
    unsigned frameCount = static_cast<unsigned>(frameCountMinusOne) + 1u;
    info.frameCount = frameCount;
    size_t frameDataStart = pos;
    size_t laceDataSize = blockEnd - pos;

    std::vector<size_t> sizes;
    sizes.reserve(frameCount);

    if (info.lacing == Lacing::Xiph) {
      // Each of the first (n-1) sizes is a sequence of 0xFF bytes followed by
      // a terminating remainder byte; the last frame fills what is left.
      size_t headerStart = pos;
      for (unsigned idx = 0; idx + 1 < frameCount; ++idx) {
        size_t frameSize = 0;
        bool gotTerminator = false;
        while (pos < blockEnd) {
          uint8_t byte = data_[pos++];
          frameSize += byte;
          if (byte != 0xFFu) {
            gotTerminator = true;
            break;
          }
          if (frameSize > laceDataSize + (pos - headerStart))
            return fail(ErrorCode::LacingFrameOverflow,
                        "Xiph lacing size exceeds block payload",
                        block.headerPos);
        }
        if (!gotTerminator)
          return fail(ErrorCode::LacingMalformed,
                      "Xiph lacing header truncated", block.headerPos);
        sizes.push_back(frameSize);
      }
    } else if (info.lacing == Lacing::FixedSize) {
      // Every frame has the same size; zero remainder means empty last frame.
      if (frameCount == 0 || laceDataSize % frameCount != 0)
        return fail(ErrorCode::LacingFrameOverflow,
                    "fixed-size lacing payload is not an integer multiple",
                    block.headerPos);
      size_t each = laceDataSize / frameCount;
      for (unsigned idx = 0; idx < frameCount; ++idx) sizes.push_back(each);
    } else {
      // EBML lacing: first size is an unsigned VINT, each following delta
      // (except the final frame) is a signed VINT relative to the previous.
      uint64_t first = 0;
      if (!readBlockVint(data_, blockEnd, pos, first))
        return fail(ErrorCode::LacingMalformed,
                    "EBML lacing first-size VINT truncated",
                    block.headerPos);
      if (first > laceDataSize)
        return fail(ErrorCode::LacingFrameOverflow,
                    "EBML lacing first frame exceeds payload",
                    block.headerPos);
      sizes.push_back(static_cast<size_t>(first));
      for (unsigned idx = 1; idx + 1 < frameCount; ++idx) {
        size_t before = pos;
        uint64_t raw = 0;
        if (!readBlockVint(data_, blockEnd, pos, raw))
          return fail(ErrorCode::LacingMalformed,
                      "EBML lacing delta VINT truncated", block.headerPos);
        int64_t delta = applySignedVintBias(
            raw, static_cast<unsigned>(pos - before));
        int64_t next = static_cast<int64_t>(sizes.back()) + delta;
        if (next < 0)
          return fail(ErrorCode::LacingFrameOverflow,
                      "EBML lacing delta produces a negative frame size",
                      block.headerPos);
        sizes.push_back(static_cast<size_t>(next));
      }
    }

    // Whatever the mode, the last frame is bounded by the remaining bytes.
    size_t declaredSum = 0;
    for (size_t frameSize : sizes) {
      if (frameSize > laceDataSize)
        return fail(ErrorCode::LacingFrameOverflow,
                    "laced frame size exceeds block payload",
                    block.headerPos);
      declaredSum += frameSize;
    }
    size_t laceHeaderBytes = pos - frameDataStart;
    if (laceHeaderBytes > laceDataSize)
      return fail(ErrorCode::LacingFrameOverflow,
                  "lacing header overruns block payload", block.headerPos);
    size_t remaining = laceDataSize - laceHeaderBytes;
    if (sizes.size() == frameCount) {
      if (declaredSum != remaining)
        return fail(ErrorCode::LacingFrameOverflow,
                    "fixed-size lacing frames do not fill payload exactly",
                    block.headerPos);
    } else {
      if (sizes.size() != frameCount - 1)
        return fail(ErrorCode::LacingMalformed,
                    "lacing header produced wrong frame count",
                    block.headerPos);
      if (declaredSum > remaining)
        return fail(ErrorCode::LacingFrameOverflow,
                    "laced frame sizes overflow the block payload",
                    block.headerPos);
      sizes.push_back(remaining - declaredSum);
    }

    info.frameSizes = std::move(sizes);
    doc.blocks.push_back(info);
    return true;
  }

  bool auditBlocks(Document& doc) {
    const ElementNode* segment = nullptr;
    for (const auto& child : doc.root.children) {
      if (child.id == kIdSegment) segment = &child;
    }
    if (!segment) return false;

    for (const auto& top : segment->children) {
      if (top.id != kIdCluster) continue;
      for (const auto& clusterChild : top.children) {
        if (clusterChild.id == kIdSimpleBlock) {
          BlockInfo info;
          if (!auditBlockPayload(clusterChild, doc, info))
            return false;
        } else if (clusterChild.id == kIdBlockGroup) {
          for (const auto& bgChild : clusterChild.children) {
            if (bgChild.id == kIdBlock) {
              BlockInfo info;
              if (!auditBlockPayload(bgChild, doc, info))
                return false;
            }
          }
        }
      }
    }
    return true;
  }
};

bool ElementNode::isMaster() const noexcept {
  switch (id) {
    case kIdEbml:
    case kIdSegment:
    case kIdInfo:
    case kIdSeekHead:
    case kIdSeek:
    case kIdTracks:
    case kIdTrackEntry:
    case kIdCluster:
    case kIdBlockGroup:
      return true;
    default:
      return false;
  }
}

const char* toString(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::TruncatedInput: return "TruncatedInput";
    case ErrorCode::InvalidElementId: return "InvalidElementId";
    case ErrorCode::ElementIdTooLong: return "ElementIdTooLong";
    case ErrorCode::ElementIdReservedZero: return "ElementIdReservedZero";
    case ErrorCode::ElementIdReservedAllOnes:
      return "ElementIdReservedAllOnOnes";
    case ErrorCode::NonShortestElementId: return "NonShortestElementId";
    case ErrorCode::InvalidDataSize: return "InvalidDataSize";
    case ErrorCode::NonShortestDataSize: return "NonShortestDataSize";
    case ErrorCode::UnknownSizeNotAllowed: return "UnknownSizeNotAllowed";
    case ErrorCode::ChildOutOfParentBounds: return "ChildOutOfParentBounds";
    case ErrorCode::IntegerOverflow: return "IntegerOverflow";
    case ErrorCode::MasterDepthLimitExceeded:
      return "MasterDepthLimitExceeded";
    case ErrorCode::MissingEbmlHeader: return "MissingEbmlHeader";
    case ErrorCode::UnsupportedDocType: return "UnsupportedDocType";
    case ErrorCode::MaxIdLengthViolation: return "MaxIdLengthViolation";
    case ErrorCode::MaxSizeLengthViolation: return "MaxSizeLengthViolation";
    case ErrorCode::MissingSegment: return "MissingSegment";
    case ErrorCode::SeekOutOfRange: return "SeekOutOfRange";
    case ErrorCode::SeekTargetMismatch: return "SeekTargetMismatch";
    case ErrorCode::SeekCycleDetected: return "SeekCycleDetected";
    case ErrorCode::DuplicateTrackNumber: return "DuplicateTrackNumber";
    case ErrorCode::InvalidTrackNumber: return "InvalidTrackNumber";
    case ErrorCode::MissingTrackMetadata: return "MissingTrackMetadata";
    case ErrorCode::BlockTruncated: return "BlockTruncated";
    case ErrorCode::UnknownTrackReference: return "UnknownTrackReference";
    case ErrorCode::LacingMalformed: return "LacingMalformed";
    case ErrorCode::LacingFrameOverflow: return "LacingFrameOverflow";
  }
  return "Unknown";
}

const char* toString(Lacing mode) noexcept {
  switch (mode) {
    case Lacing::None: return "None";
    case Lacing::Xiph: return "Xiph";
    case Lacing::FixedSize: return "FixedSize";
    case Lacing::Ebml: return "EBML";
  }
  return "Unknown";
}

bool parseBuffer(const uint8_t* data, size_t size, Document& out,
                 ParseError& err) noexcept {
  err = ParseError{};
  if (data == nullptr && size != 0) {
    err.code = ErrorCode::TruncatedInput;
    err.message = "null input buffer";
    return false;
  }
  Parser parser(data, size, err);
  return parser.parse(out);
}

bool parseBuffer(const std::string& data, Document& out,
                 ParseError& err) noexcept {
  return parseBuffer(reinterpret_cast<const uint8_t*>(data.data()),
                     data.size(), out, err);
}

}  // namespace ebmlsafe
