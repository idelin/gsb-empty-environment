// SPDX-License-Identifier: MIT
//
// ebmlsafe - offline hardening parser for untrusted Matroska / WebM (EBML)
// containers. Zero third-party dependencies, C++17, single static library.
#ifndef EBMLSAFE_EBML_PARSER_HPP
#define EBMLSAFE_EBML_PARSER_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ebmlsafe {

// Well-known Matroska / WebM Element IDs (RFC 8794 VINT marker retained).
inline constexpr uint32_t kIdEbml = 0x1A45DFA3u;
inline constexpr uint32_t kIdDocType = 0x4282u;
inline constexpr uint32_t kIdEbmlMaxIdLength = 0x42F2u;
inline constexpr uint32_t kIdEbmlMaxSizeLength = 0x42F3u;
inline constexpr uint32_t kIdSegment = 0x18538067u;
inline constexpr uint32_t kIdInfo = 0x1549A966u;
inline constexpr uint32_t kIdSeekHead = 0x114D9B74u;
inline constexpr uint32_t kIdSeek = 0x4DBBu;
inline constexpr uint32_t kIdSeekId = 0x53ABu;
inline constexpr uint32_t kIdSeekPosition = 0x53ACu;
inline constexpr uint32_t kIdTracks = 0x1654AE6Bu;
inline constexpr uint32_t kIdTrackEntry = 0xAEu;
inline constexpr uint32_t kIdTrackNumber = 0xD7u;
inline constexpr uint32_t kIdTrackType = 0x83u;
inline constexpr uint32_t kIdCluster = 0x1F43B675u;
inline constexpr uint32_t kIdBlockGroup = 0xA0u;
inline constexpr uint32_t kIdBlock = 0xA1u;
inline constexpr uint32_t kIdSimpleBlock = 0xA3u;

// RFC 8794 bounds and the hardening limits enforced by this parser.
inline constexpr unsigned kMaxElementIdLength = 4;
inline constexpr unsigned kMaxDataSizeLength = 8;
inline constexpr unsigned kMaxMasterDepth = 32;

enum class ErrorCode {
  Ok,
  TruncatedInput,
  InvalidElementId,
  ElementIdTooLong,
  ElementIdReservedZero,
  ElementIdReservedAllOnes,
  NonShortestElementId,
  InvalidDataSize,
  NonShortestDataSize,
  UnknownSizeNotAllowed,
  ChildOutOfParentBounds,
  IntegerOverflow,
  MasterDepthLimitExceeded,
  MissingEbmlHeader,
  UnsupportedDocType,
  MaxIdLengthViolation,
  MaxSizeLengthViolation,
  MissingSegment,
  SeekOutOfRange,
  SeekTargetMismatch,
  SeekCycleDetected,
  DuplicateTrackNumber,
  InvalidTrackNumber,
  MissingTrackMetadata,
  BlockTruncated,
  UnknownTrackReference,
  LacingMalformed,
  LacingFrameOverflow
};

enum class Lacing { None = 0, Xiph = 1, FixedSize = 2, Ebml = 3 };

const char* toString(ErrorCode code) noexcept;
const char* toString(Lacing mode) noexcept;

struct ParseError {
  ErrorCode code = ErrorCode::Ok;
  std::string message;
  size_t offset = 0;
};

// One parsed EBML element. For unknown-sized elements dataEnd is resolved to
// the boundary of the nearest enclosing known-sized ancestor (or end of file).
struct ElementNode {
  uint32_t id = 0;
  size_t headerPos = 0;
  size_t dataPos = 0;
  size_t dataEnd = 0;
  bool unknownSize = false;
  std::vector<ElementNode> children;

  size_t size() const noexcept { return dataEnd - dataPos; }
  bool isMaster() const noexcept;
};

struct TrackInfo {
  uint64_t number = 0;
  uint64_t type = 0;
};

struct BlockInfo {
  size_t headerPos = 0;
  uint64_t trackNumber = 0;
  int16_t relativeTimestamp = 0;
  uint8_t flags = 0;
  Lacing lacing = Lacing::None;
  unsigned frameCount = 0;
  size_t payloadSize = 0;
  std::vector<size_t> frameSizes;
};

struct Document {
  // Synthetic master node spanning the whole input, holding top-level elements.
  ElementNode root;
  std::string docType;
  unsigned ebmlMaxIdLength = 4;
  unsigned ebmlMaxSizeLength = 8;
  size_t segmentDataPos = 0;
  size_t segmentDataEnd = 0;
  bool segmentUnknownSize = false;
  std::vector<TrackInfo> tracks;
  std::vector<BlockInfo> blocks;
};

// Parses and audits a complete Matroska/WebM byte stream. On failure returns
// false and fills err; out is left in an unspecified state. Never throws for
// malformed input (std::bad_alloc on OOM notwithstanding).
bool parseBuffer(const uint8_t* data, size_t size, Document& out,
                 ParseError& err) noexcept;
bool parseBuffer(const std::string& data, Document& out, ParseError& err)
    noexcept;

// Low level strict VINT primitives, exposed for embedding and unit testing.

// Decodes a 1..4 byte Element ID VINT. id receives the full raw ID including
// the VINT marker; length receives the number of bytes consumed.
bool decodeElementId(const uint8_t* data, size_t size, size_t pos,
                     uint32_t& id, size_t& length, ParseError& err) noexcept;

// Decodes a 1..8 byte Data Size VINT. unknownSize is set for the legal
// all-ones encoding. elementId identifies the owning element so that unknown
// sizing can be rejected everywhere except Segment / Cluster.
bool decodeDataSize(const uint8_t* data, size_t size, size_t pos,
                    uint32_t elementId, uint64_t& value, bool& unknownSize,
                    size_t& length, ParseError& err) noexcept;

// Encodes an unsigned value as a shortest-form Data Size VINT (test helper).
std::vector<uint8_t> encodeDataSize(uint64_t value);

// Emits the canonical on-wire bytes of an Element ID (test helper).
std::vector<uint8_t> encodeElementId(uint32_t id);

}  // namespace ebmlsafe

#endif  // EBMLSAFE_EBML_PARSER_HPP
