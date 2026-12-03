#include "lorawan11/crypto.hpp"

#include <cstring>
#include <vector>

namespace lorawan11 {

namespace {

Mic4 truncateMic(const uint8_t cmac[16], std::size_t bytes) {
    Mic4 mic{};
    for (std::size_t i = 0; i < bytes && i < 4; ++i) {
        mic[i] = cmac[i];
    }
    return mic;
}

void computeCmacInto(const Key128& key, const uint8_t* prefix,
                     std::size_t prefixLength, ByteView message,
                     uint8_t mac[16]) {
    // CMAC is a PRF over the concatenation prefix || message. Feed the prefix
    // and the message as one contiguous logical input without copying the
    // (potentially large) frame: use a small wrapper by updating through a
    // temporary concatenation only when the prefix is non-empty. The in-tree
    // aesCmac API takes a single buffer, so build the input here; LoRaWAN
    // frames are small (<= ~256 bytes) and the component targets MAC engines.
    std::vector<uint8_t> input;
    input.reserve(prefixLength + message.size());
    if (prefixLength != 0 && prefix != nullptr) {
        input.insert(input.end(), prefix, prefix + prefixLength);
    }
    input.insert(input.end(), message.data(), message.data() + message.size());
    aesCmac(key, input.data(), input.size(), mac);
}

}  // namespace

Mic4 computeDataMicB0(const Key128& key, Direction direction,
                     uint32_t devAddr, uint32_t fcnt32, ByteView message) {
    uint8_t b0[16] = {};
    b0[0] = 0x49;
    b0[1] = static_cast<uint8_t>(direction);
    b0[2] = 0x00;
    storeLe32(b0 + 3, devAddr);
    storeLe32(b0 + 7, fcnt32);
    b0[11] = 0x00;
    storeLe16(b0 + 12, static_cast<uint16_t>(message.size()));
    // b0[14], b0[15] remain zero.

    uint8_t mac[16];
    computeCmacInto(key, b0, sizeof(b0), message, mac);
    return truncateMic(mac, 4);
}

bool verifyDataMicB0(const Key128& key, Direction direction,
                    uint32_t devAddr, uint32_t fcnt32, ByteView message,
                    ByteView expectedMic) {
    const Mic4 actual = computeDataMicB0(key, direction, devAddr, fcnt32, message);
    return constantTimeEqual(actual.data(), expectedMic.data(), 4);
}

Mic4 computeJoinMic(const Key128& key, ByteView message) {
    uint8_t mac[16];
    aesCmac(key, message.data(), message.size(), mac);
    return truncateMic(mac, 4);
}

bool verifyJoinMic(const Key128& key, ByteView message, ByteView expectedMic) {
    const Mic4 actual = computeJoinMic(key, message);
    return constantTimeEqual(actual.data(), expectedMic.data(), 4);
}

Key128 buildServiceBlockB1(const UplinkMicParams& params) {
    Key128 b1{};
    uint8_t* p = b1.data();
    p[0] = 0x49;
    storeLe16(p + 1, params.confFcnt);
    p[3] = 0x00;  // reserved
    p[4] = params.txDr;
    p[5] = params.txCh;
    p[6] = static_cast<uint8_t>(params.direction);
    p[7] = 0x00;  // reserved
    storeLe32(p + 8, params.devAddr);
    storeLe32(p + 12, params.fcntUp);
    return b1;
}

Key128 buildForwardingBlockB0(const UplinkMicParams& params,
                              std::size_t messageLength) {
    Key128 b0{};
    uint8_t* p = b0.data();
    p[0] = 0x49;
    p[1] = static_cast<uint8_t>(params.direction);
    p[2] = 0x00;
    storeLe32(p + 3, params.devAddr);
    storeLe32(p + 7, params.fcntUp);
    p[11] = 0x00;
    storeLe16(p + 12, static_cast<uint16_t>(messageLength));
    return b0;
}

Mic4 computeUplinkDualMic(const Key128& fNwkSIntKey,
                           const Key128& sNwkSIntKey,
                           const UplinkMicParams& params, ByteView message) {
    const Key128 b0 = buildForwardingBlockB0(params, message.size());
    const Key128 b1 = buildServiceBlockB1(params);

    uint8_t cmacF[16];
    computeCmacInto(fNwkSIntKey, b0.data(), b0.size(), message, cmacF);

    uint8_t cmacS[16];
    computeCmacInto(sNwkSIntKey, b1.data(), b1.size(), message, cmacS);

    Mic4 mic{};
    mic[0] = cmacS[0];  // service half first
    mic[1] = cmacS[1];
    mic[2] = cmacF[0];  // forwarding half second
    mic[3] = cmacF[1];
    return mic;
}

bool verifyForwardingMicHalf(const Key128& fNwkSIntKey,
                             const UplinkMicParams& params, ByteView message,
                             ByteView wireMic) {
    const Key128 b0 = buildForwardingBlockB0(params, message.size());
    uint8_t cmacF[16];
    computeCmacInto(fNwkSIntKey, b0.data(), b0.size(), message, cmacF);
    const uint8_t expected[2] = {cmacF[0], cmacF[1]};
    return wireMic.size() >= 4 &&
           constantTimeEqual(expected, wireMic.data() + 2, 2);
}

bool verifyServiceMicHalf(const Key128& sNwkSIntKey,
                          const UplinkMicParams& params, ByteView message,
                          ByteView wireMic) {
    const Key128 b1 = buildServiceBlockB1(params);
    uint8_t cmacS[16];
    computeCmacInto(sNwkSIntKey, b1.data(), b1.size(), message, cmacS);
    const uint8_t expected[2] = {cmacS[0], cmacS[1]};
    return wireMic.size() >= 2 && constantTimeEqual(expected, wireMic.data(), 2);
}

DualMicCheck verifyUplinkDualMic(const Key128& fNwkSIntKey,
                                 const Key128& sNwkSIntKey,
                                 const UplinkMicParams& params,
                                 ByteView message, ByteView wireMic) {
    DualMicCheck check;
    check.forwardingValid =
        verifyForwardingMicHalf(fNwkSIntKey, params, message, wireMic);
    check.serviceValid =
        verifyServiceMicHalf(sNwkSIntKey, params, message, wireMic);
    return check;
}

Key128 deriveKey11(const Key128& rootKey, uint8_t label, uint32_t joinNonce24,
                   const Eui64& joinEuiWire, uint16_t devNonce) {
    uint8_t block[16] = {};
    block[0] = label;
    block[1] = static_cast<uint8_t>(joinNonce24 & 0xFFu);
    block[2] = static_cast<uint8_t>((joinNonce24 >> 8) & 0xFFu);
    block[3] = static_cast<uint8_t>((joinNonce24 >> 16) & 0xFFu);
    std::memcpy(block + 4, joinEuiWire.data(), 8);
    storeLe16(block + 12, devNonce);
    block[14] = 0x00;
    block[15] = 0x00;
    return aesEcbEncryptBlock(rootKey, block);
}

SessionKeys11 deriveSessionKeys11(const Key128& nwkKey, const Key128& appKey,
                                 uint32_t joinNonce24,
                                 const Eui64& joinEuiWire, uint16_t devNonce) {
    SessionKeys11 keys;
    keys.fNwkSIntKey =
        deriveKey11(nwkKey, 0x01, joinNonce24, joinEuiWire, devNonce);
    keys.sNwkSIntKey =
        deriveKey11(nwkKey, 0x02, joinNonce24, joinEuiWire, devNonce);
    keys.nwkSEncKey =
        deriveKey11(nwkKey, 0x03, joinNonce24, joinEuiWire, devNonce);
    keys.appSKey =
        deriveKey11(appKey, 0x04, joinNonce24, joinEuiWire, devNonce);
    keys.jsEncKey =
        deriveKey11(nwkKey, 0x05, joinNonce24, joinEuiWire, devNonce);
    keys.jsIntKey =
        deriveKey11(nwkKey, 0x06, joinNonce24, joinEuiWire, devNonce);
    return keys;
}

Key128 deriveKey10(const Key128& appKey, uint8_t label, uint32_t appNonce24,
                   const uint8_t netId[3], uint16_t devNonce) {
    uint8_t block[16] = {};
    block[0] = label;
    block[1] = static_cast<uint8_t>(appNonce24 & 0xFFu);
    block[2] = static_cast<uint8_t>((appNonce24 >> 8) & 0xFFu);
    block[3] = static_cast<uint8_t>((appNonce24 >> 16) & 0xFFu);
    block[4] = netId[0];
    block[5] = netId[1];
    block[6] = netId[2];
    storeLe16(block + 7, devNonce);
    // bytes 9..15 are zero padding.
    return aesEcbEncryptBlock(appKey, block);
}

SessionKeys10 deriveSessionKeys10(const Key128& appKey, uint32_t appNonce24,
                                 const uint8_t netId[3], uint16_t devNonce) {
    SessionKeys10 keys;
    keys.nwkSKey = deriveKey10(appKey, 0x01, appNonce24, netId, devNonce);
    keys.appSKey = deriveKey10(appKey, 0x02, appNonce24, netId, devNonce);
    return keys;
}

}  // namespace lorawan11
