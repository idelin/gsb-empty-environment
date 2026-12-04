#include "bpsec/bundle.h"

#include <set>
#include <stdexcept>

namespace bpsec {

Bytes PrimaryBlock::encodeCbor() const {
  Bytes out;
  std::size_t fieldCount = fragmented ? 10 : 8;
  cborAppendArrayHeader(out, fieldCount);
  cborAppendUInt(out, version);
  cborAppendUInt(out, processingFlags);
  cborAppendUInt(out, crcType);
  Bytes dst = destination.encodeCbor();
  out.insert(out.end(), dst.begin(), dst.end());
  Bytes src = source.encodeCbor();
  out.insert(out.end(), src.begin(), src.end());
  Bytes rpt = reportTo.encodeCbor();
  out.insert(out.end(), rpt.begin(), rpt.end());
  Bytes ts = cborEncode(CborValue::makeArray(
      {CborValue::makeUInt(creationTime), CborValue::makeUInt(creationSequence)}));
  out.insert(out.end(), ts.begin(), ts.end());
  cborAppendUInt(out, lifetimeMs);
  if (fragmented) {
    cborAppendUInt(out, fragmentOffset);
    cborAppendUInt(out, totalAduLength);
  }
  return out;
}

PrimaryBlock PrimaryBlock::decode(const CborValue& value) {
  const std::vector<CborValue>& p = value.asArray();
  if (p.size() != 8 && p.size() != 9 && p.size() != 10)
    throw CborError("Primary Block must contain 8 or 10 CBOR fields");
  PrimaryBlock pb;
  pb.version = p[0].asUInt();
  if (pb.version != kBPVersion7)
    throw CborError("Unsupported Bundle Protocol version (expected 7)");
  pb.processingFlags = p[1].asUInt();
  pb.crcType = p[2].asUInt();
  if (pb.crcType != 0)
    throw CborError("CRC-protected Primary Block is not supported by this engine");
  pb.destination = EID::decode(p[3]);
  pb.source = EID::decode(p[4]);
  pb.reportTo = EID::decode(p[5]);
  const std::vector<CborValue>& ts = p[6].asArray();
  if (ts.size() != 2) throw CborError("Creation timestamp must be [time, sequence]");
  pb.creationTime = ts[0].asUInt();
  pb.creationSequence = ts[1].asUInt();
  pb.lifetimeMs = p[7].asUInt();
  if (p.size() >= 9) {
    pb.fragmented = true;
    pb.fragmentOffset = p[8].asUInt();
  }
  if (p.size() >= 10) pb.totalAduLength = p[9].asUInt();
  return pb;
}

Bytes Block::encodeCbor() const {
  CborValue array = CborValue::makeArray({
      CborValue::makeUInt(type),
      CborValue::makeUInt(number),
      CborValue::makeUInt(controlFlags),
      CborValue::makeUInt(crcType),
      CborValue::makeBytes(data),
  });
  return cborEncode(array);
}

Block Block::decode(const CborValue& value) {
  const std::vector<CborValue>& b = value.asArray();
  if (b.size() != 5) throw CborError("Canonical Block must contain exactly 5 CBOR fields");
  Block block;
  block.type = b[0].asUInt();
  block.number = b[1].asUInt();
  block.controlFlags = b[2].asUInt();
  block.crcType = b[3].asUInt();
  if (block.crcType != 0)
    throw CborError("CRC-protected blocks are not supported by this engine");
  block.data = b[4].asBytes();
  return block;
}

Bytes Bundle::encode() const { return encodeBundle(*this); }

Block* Bundle::findBlock(std::uint64_t number) {
  for (Block& block : blocks)
    if (block.number == number) return &block;
  return nullptr;
}

const Block* Bundle::findBlock(std::uint64_t number) const {
  for (const Block& block : blocks)
    if (block.number == number) return &block;
  return nullptr;
}

std::vector<Block*> Bundle::securityBlocks(std::uint64_t type) {
  std::vector<Block*> result;
  for (Block& block : blocks)
    if (block.type == type) result.push_back(&block);
  return result;
}

std::vector<const Block*> Bundle::securityBlocks(std::uint64_t type) const {
  std::vector<const Block*> result;
  for (const Block& block : blocks)
    if (block.type == type) result.push_back(&block);
  return result;
}

Bundle parseBundle(ByteView bytes) {
  CborReader reader(bytes, true);
  Bundle bundle;

  CborValue primaryValue = reader.readValue();
  bundle.primary = PrimaryBlock::decode(primaryValue);

  std::set<std::uint64_t> seenNumbers;
  while (!reader.exhausted()) {
    CborValue blockValue = reader.readValue();
    Block block = Block::decode(blockValue);
    if (!seenNumbers.insert(block.number).second)
      throw CborError("Duplicate block number in bundle: " + std::to_string(block.number));
    bundle.blocks.push_back(std::move(block));
  }
  return bundle;
}

Bytes encodeBundle(const Bundle& bundle) {
  Bytes out = bundle.primary.encodeCbor();
  for (const Block& block : bundle.blocks) {
    Bytes encoded = block.encodeCbor();
    out.insert(out.end(), encoded.begin(), encoded.end());
  }
  return out;
}

}  // namespace bpsec
