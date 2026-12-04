#pragma once

#include "bpsec/cbor.h"
#include "bpsec/eid.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bpsec {

constexpr std::uint64_t kBPVersion7 = 7;
constexpr std::uint64_t kBlockTypePayload = 1;
constexpr std::uint64_t kBlockTypeBib = 11;
constexpr std::uint64_t kBlockTypeBcb = 12;
constexpr std::uint64_t kPayloadBlockNumber = 1;

struct PrimaryBlock {
  std::uint64_t version = kBPVersion7;
  std::uint64_t processingFlags = 0;
  std::uint64_t crcType = 0;
  EID destination;
  EID source;
  EID reportTo;
  std::uint64_t creationTime = 0;
  std::uint64_t creationSequence = 0;
  std::uint64_t lifetimeMs = 0;
  bool fragmented = false;
  std::uint64_t fragmentOffset = 0;
  std::uint64_t totalAduLength = 0;

  Bytes encodeCbor() const;
  static PrimaryBlock decode(const CborValue& value);
};

struct Block {
  std::uint64_t type = 0;
  std::uint64_t number = 0;
  std::uint64_t controlFlags = 0;
  std::uint64_t crcType = 0;
  Bytes data;

  Bytes encodeCbor() const;
  static Block decode(const CborValue& value);

  bool isSecurityBlock() const { return type == kBlockTypeBib || type == kBlockTypeBcb; }
};

struct Bundle {
  PrimaryBlock primary;
  std::vector<Block> blocks;

  Bytes encode() const;

  Block* findBlock(std::uint64_t number);
  const Block* findBlock(std::uint64_t number) const;

  std::vector<Block*> securityBlocks(std::uint64_t type);
  std::vector<const Block*> securityBlocks(std::uint64_t type) const;
};

// Parses a concatenation of canonical CBOR arrays: Primary Block followed by
// zero or more canonical Blocks. Strict canonical integer rules apply.
Bundle parseBundle(ByteView bytes);

// Encodes a bundle to the canonical concatenated CBOR byte sequence.
Bytes encodeBundle(const Bundle& bundle);

}  // namespace bpsec
