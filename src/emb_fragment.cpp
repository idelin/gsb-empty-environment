#include "dmrpsync/emb_fragment.hpp"

#include "dmrpsync/crc16.hpp"

namespace dmrpsync {

Bytes EmbFragment::serialize() const {
    Bytes wire(WIRE_SIZE, 0);
    wire[0] = TAG;
    wire[1] = static_cast<uint8_t>(((total & 0x0Fu) << 4) |
                                   (index & 0x0Fu));
    wire[2] = miShard;
    storeBe32(wire.data() + 3, superframeSeq);
    const uint16_t checksum = Crc16Ccitt::compute(wire.data(), WIRE_SIZE - 2);
    storeBe16(wire.data() + 7, checksum);
    return wire;
}

Status EmbFragment::parse(const uint8_t* data, size_t length,
                          EmbFragment& out) {
    if (data == nullptr || length != WIRE_SIZE) {
        return Status::failure(Error::MalformedLength,
                               "EMB fragment must be exactly 9 octets");
    }
    if (data[0] != TAG) {
        return Status::failure(Error::BadMagic, "EMB fragment tag mismatch");
    }

    const uint8_t info = data[1];
    const uint8_t total = static_cast<uint8_t>((info >> 4) & 0x0Fu);
    const uint8_t index = static_cast<uint8_t>(info & 0x0Fu);
    if (total != SHARD_TOTAL || index >= total) {
        return Status::failure(Error::FragmentBounds,
                               "EMB fragment index/total out of range");
    }

    const uint16_t expectedCrc = loadBe16(data + 7);
    const uint16_t actualCrc = Crc16Ccitt::compute(data, WIRE_SIZE - 2);
    if (expectedCrc != actualCrc) {
        return Status::failure(Error::BadCrc, "EMB fragment CRC-16 mismatch");
    }

    out.index = index;
    out.total = total;
    out.miShard = data[2];
    out.superframeSeq = loadBe32(data + 3);
    out.crc = expectedCrc;
    return Status::success();
}

uint8_t EmbFragment::shardOf(uint32_t mi, uint8_t index) {
    if (index >= MI_SHARD_COUNT) {
        return 0;
    }
    const unsigned shift = 24u - 8u * static_cast<unsigned>(index);
    return static_cast<uint8_t>((mi >> shift) & 0xFFu);
}

uint32_t EmbFragment::reassemble(const std::array<uint8_t, MI_SHARD_COUNT>& shards) {
    return reassemble(shards.data());
}

uint32_t EmbFragment::reassemble(const uint8_t shards[MI_SHARD_COUNT]) {
    return (static_cast<uint32_t>(shards[0]) << 24) |
           (static_cast<uint32_t>(shards[1]) << 16) |
           (static_cast<uint32_t>(shards[2]) << 8) |
           static_cast<uint32_t>(shards[3]);
}

} // namespace dmrpsync
