#include "ldacs/nonce.hpp"

namespace ldacs {

Nonce buildNonce(const FrameHeader& header) {
    Nonce nonce{};
    putBe24(nonce.data() + 0, header.icaoAddress);
    putBe16(nonce.data() + 3, header.gsId);
    nonce[5] = header.channelId;
    nonce[6] = static_cast<uint8_t>((header.direction == Direction::Uplink ? 0x01u : 0x00u) |
                                   ((header.keyEpoch & 0x01u) << 1));
    putBe24(nonce.data() + 7, header.superframe & 0xFFFFFFu);
    putBe16(nonce.data() + 10, header.multiframe);
    return nonce;
}

Bytes nonceContext(const FrameHeader& header) {
    Nonce nonce = buildNonce(header);
    return Bytes(nonce.begin(), nonce.end());
}

} // namespace ldacs
