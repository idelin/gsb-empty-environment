#include "wapi/wpi.hpp"
#include "wapi/modes.hpp"
#include <cstring>

namespace wapi {

namespace {

constexpr uint8_t kKeyIndexMask = 0x1F;
constexpr uint8_t kMulticastBit = 0x80;

}  // namespace

Status parseWpiHeader(const uint8_t* frame, std::size_t frameLen, WpiHeader& out) noexcept {
    if (frame == nullptr) return Status::kInvalidArgument;
    if (frameLen < kWpiHeaderSize) return Status::kShortBuffer;

    const uint8_t keyIdxByte = frame[0];
    out.multicast = (keyIdxByte & kMulticastBit) != 0;
    out.keyIndex = uint8_t(keyIdxByte & kKeyIndexMask);
    out.reserved = frame[1];
    if (out.reserved != 0) return Status::kBadReserved;
    if (out.keyIndex == 0) return Status::kUnknownKey;
    out.packetNumber = U128::fromBytesBe(frame + 2);
    return Status::kOk;
}

Status encodeWpiHeader(const WpiHeader& hdr, uint8_t out[kWpiHeaderSize]) noexcept {
    if (out == nullptr) return Status::kInvalidArgument;
    if (hdr.keyIndex == 0 || hdr.keyIndex > 31) return Status::kUnknownKey;
    out[0] = uint8_t((hdr.multicast ? kMulticastBit : 0) | (hdr.keyIndex & kKeyIndexMask));
    out[1] = 0;
    hdr.packetNumber.toBytesBe(out + 2);
    return Status::kOk;
}

Status WpiEngine::installKey(uint8_t keyIndex, const WpiKey& key) {
    if (keyIndex == 0 || keyIndex > 31) return Status::kUnknownKey;
    KeySlot slot;
    slot.key = key;
    slots_[keyIndex] = slot;
    return Status::kOk;
}

bool WpiEngine::hasKey(uint8_t keyIndex) const {
    return slots_.find(keyIndex) != slots_.end();
}

const PnState* WpiEngine::state(uint8_t keyIndex) const {
    auto it = slots_.find(keyIndex);
    if (it == slots_.end()) return nullptr;
    return &it->second.rx;
}

void WpiEngine::resetState(uint8_t keyIndex) {
    auto it = slots_.find(keyIndex);
    if (it != slots_.end()) {
        it->second.tx = PnState{};
        it->second.rx = PnState{};
    }
}

Status WpiEngine::validateAndAdvance(PnState& st,
                                     bool multicast,
                                     WpiDirection direction,
                                     U128 pn,
                                     bool receive) {
    // Parity partition applies to unicast frames only.
    if (!multicast) {
        const uint8_t wantParity = static_cast<uint8_t>(direction);
        if (pn.leastSignificantBit() != wantParity)
            return Status::kParityViolation;
    }

    if (!st.initialised) {
        st.initialised = true;
        st.lastPn = pn;
        return Status::kOk;
    }

    const uint64_t step = multicast ? 1ull : 2ull;
    if (receive) {
        // Receiver accepts strictly increasing PN; equal PN is a replay.
        if (pn <= st.lastPn)
            return pn == st.lastPn ? Status::kReplay : Status::kPnRollback;
        // Enforce the required increment to catch forged gaps in the unicast parity space
        // and any non-consecutive multicast packet number.
        if (pn != st.lastPn + step)
            return Status::kBadSequence;
    } else {
        if (pn != st.lastPn + step)
            return Status::kBadSequence;
    }
    st.lastPn = pn;
    return Status::kOk;
}

Status WpiEngine::protect(uint8_t keyIndex,
                          bool multicast,
                          WpiDirection direction,
                          const Bytes& headerBytes,
                          const Bytes& payload,
                          Bytes& outFrame) {
    auto it = slots_.find(keyIndex);
    if (it == slots_.end()) return Status::kUnknownKey;
    KeySlot& slot = it->second;

    // Determine next packet number for this key/direction.
    U128 pn;
    if (!slot.tx.initialised) {
        // First PN: even direction starts at 0, odd at 1; multicast starts at 1.
        pn = multicast ? U128(0, 1)
                       : U128(0, static_cast<uint64_t>(direction));
        slot.tx.initialised = true;
        slot.tx.lastPn = pn;
    } else {
        const uint64_t step = multicast ? 1ull : 2ull;
        pn = slot.tx.lastPn + step;
        if (multicast) {
            if (pn <= slot.tx.lastPn) return Status::kPnRollback;
        } else if (pn.leastSignificantBit() != static_cast<uint8_t>(direction)) {
            return Status::kParityViolation;
        }
        slot.tx.lastPn = pn;
    }

    WpiHeader hdr;
    hdr.keyIndex = keyIndex;
    hdr.multicast = multicast;
    hdr.reserved = 0;
    hdr.packetNumber = pn;

    uint8_t rawHdr[kWpiHeaderSize];
    Status st = encodeWpiHeader(hdr, rawHdr);
    if (st != Status::kOk) return st;

    Sm4 dataCipher;
    st = dataCipher.setKey(slot.key.dataKey.data(), slot.key.dataKey.size());
    if (st != Status::kOk) return st;

    // OFB IV is the 16-byte PN block.
    uint8_t iv[16];
    pn.toBytesBe(iv);

    Bytes ciphertext(payload.size(), 0);
    if (!payload.empty()) {
        st = sm4OfbXor(dataCipher, iv, payload.data(), payload.size(), ciphertext.data());
        if (st != Status::kOk) return st;
    }

    // Frame layout: WPI header(18) || headerLen(1) || outer header || ciphertext || MIC(16).
    // CBC-MAC covers WPI header || headerLen || outer header || ciphertext,
    // binding key index, PN, frame header and payload into one tag.
    Sm4 micCipher;
    st = micCipher.setKey(slot.key.micKey.data(), slot.key.micKey.size());
    if (st != Status::kOk) return st;

    if (headerBytes.size() > 255) return Status::kBadLength;
    const uint8_t outerLen = static_cast<uint8_t>(headerBytes.size());

    Bytes authenticated;
    authenticated.reserve(kWpiHeaderSize + 1 + headerBytes.size() + ciphertext.size());
    authenticated.insert(authenticated.end(), rawHdr, rawHdr + kWpiHeaderSize);
    authenticated.push_back(outerLen);
    authenticated.insert(authenticated.end(), headerBytes.begin(), headerBytes.end());
    authenticated.insert(authenticated.end(), ciphertext.begin(), ciphertext.end());

    uint8_t mic[16];
    st = sm4CbcMac(micCipher, authenticated.data(), authenticated.size(), mic);
    if (st != Status::kOk) return st;

    outFrame.clear();
    outFrame.reserve(authenticated.size() + kMicSize);
    outFrame.insert(outFrame.end(), authenticated.begin(), authenticated.end());
    outFrame.insert(outFrame.end(), mic, mic + 16);
    return Status::kOk;
}

Status WpiEngine::unprotect(const Bytes& frame,
                            WpiDirection direction,
                            Bytes& headerBytes,
                            Bytes& payload) {
    if (frame.size() < kWpiHeaderSize + 1 + kMicSize) return Status::kShortBuffer;

    WpiHeader hdr;
    Status st = parseWpiHeader(frame.data(), frame.size(), hdr);
    if (st != Status::kOk) return st;

    auto it = slots_.find(hdr.keyIndex);
    if (it == slots_.end()) return Status::kUnknownKey;
    KeySlot& slot = it->second;

    const std::size_t outerLen = frame[kWpiHeaderSize];
    if (frame.size() < kWpiHeaderSize + 1 + outerLen + kMicSize)
        return Status::kShortBuffer;
    const std::size_t cipherLen =
        frame.size() - kWpiHeaderSize - 1 - outerLen - kMicSize;
    const uint8_t* receivedMic =
        frame.data() + kWpiHeaderSize + 1 + outerLen + cipherLen;

    // Verify MIC before any state mutation so rejected frames cannot poison replay state.
    Sm4 micCipher;
    st = micCipher.setKey(slot.key.micKey.data(), slot.key.micKey.size());
    if (st != Status::kOk) return st;

    uint8_t expectedMic[16];
    st = sm4CbcMac(micCipher, frame.data(),
                   kWpiHeaderSize + 1 + outerLen + cipherLen, expectedMic);
    if (st != Status::kOk) return st;
    if (!constantTimeEqual16(expectedMic, receivedMic)) return Status::kBadMic;

    st = validateAndAdvance(slot.rx, hdr.multicast, direction, hdr.packetNumber, true);
    if (st != Status::kOk) return st;

    Sm4 dataCipher;
    st = dataCipher.setKey(slot.key.dataKey.data(), slot.key.dataKey.size());
    if (st != Status::kOk) return st;

    uint8_t iv[16];
    hdr.packetNumber.toBytesBe(iv);

    payload.assign(cipherLen, 0);
    if (cipherLen > 0) {
        st = sm4OfbXor(dataCipher, iv,
                       frame.data() + kWpiHeaderSize + 1 + outerLen,
                       cipherLen, payload.data());
        if (st != Status::kOk) return st;
    }

    headerBytes.assign(frame.data() + kWpiHeaderSize + 1,
                       frame.data() + kWpiHeaderSize + 1 + outerLen);
    return Status::kOk;
}

}  // namespace wapi
