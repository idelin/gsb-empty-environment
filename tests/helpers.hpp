#pragma once

#include "fixtures.hpp"
#include "test_framework.hpp"

#include "bissca/biss_messages.hpp"
#include "bissca/ca_host.hpp"
#include "bissca/ts_packet.hpp"

using namespace bissca;

namespace bissca_test::helpers {

constexpr uint16_t VIDEO_PID = 0x0100;
constexpr uint16_t AUDIO_PID = 0x0101;
constexpr uint16_t FOREIGN_PID = 0x0200;
constexpr uint16_t CLEAR_PID = 0x0000;

inline const Bytes& testEsw() {
    static const Bytes esw = bissca::fromHex("112233445566778899aabbccddeeff00");
    return esw;
}

inline Bytes makeCw(uint8_t tag) {
    Bytes cw(CW_LEN);
    for (size_t i = 0; i < CW_LEN; ++i) {
        cw[i] = static_cast<uint8_t>(tag * 17 + i * 7 + (i * i) * 3 + 1);
    }
    return cw;
}

inline bissca::CaHost provisionedHost(const std::vector<uint16_t>& encryptedPids,
                                      uint64_t emmRngSeed = 4242) {
    bissca::ReceiverConfig config{bissca_test::fixtures::receiver(),
                                  bissca_test::fixtures::privateKey()};
    bissca::CaHost host(std::move(config), encryptedPids);
    bissca::Bytes bitmap(16, 0x00);
    bissca::Rng rng(emmRngSeed);
    bissca::Bytes emm = bissca::buildEmm(bissca_test::fixtures::publicKey(),
                                        bissca_test::fixtures::receiver(),
                                        /*emmSeq=*/1, bitmap, testEsw(), rng);
    host.processEmm(emm);
    return host;
}

// Build + accept an ECM for the given PID/CP/CWs; returns the raw ECM bytes
// (kept by callers for replay tests).
inline bissca::Bytes installEcm(bissca::CaHost& host, uint32_t cp, uint16_t pid,
                                 const bissca::Bytes& cwEven,
                                 const bissca::Bytes& cwOdd,
                                 uint64_t rngSeed = 1000) {
    bissca::EcmPlaintext ecm{cp, pid, cwEven, cwOdd};
    bissca::Rng rng(rngSeed + cp * 131 + pid);
    bissca::Bytes message = bissca::buildEcm(testEsw(), ecm, rng, /*ecmSeq=*/cp);
    host.processEcm(message);
    return message;
}

// Build an 188-byte TS packet whose payload is encrypted with the given CW using
// the same per-packet IV derivation the host uses. Length-preserving CTS keeps
// the payload region exactly `plain.size()` bytes.
inline bissca::Bytes scrambledPacket(uint16_t pid, uint8_t tsc, uint8_t cc,
                                     const bissca::Bytes& plain,
                                     const bissca::Bytes* adaptation,
                                     const bissca::Bytes& cw) {
    bissca::Bytes placeholder = bissca::ts::buildPacket(pid, tsc, cc, plain, adaptation);
    bissca::ts::TsPacket headerPacket = bissca::ts::parsePacket(placeholder);
    bissca::Bytes cipher =
        bissca::ts::scramblePayload(headerPacket.header, cw, plain);
    return bissca::ts::buildPacket(pid, tsc, cc, cipher, adaptation);
}

inline bissca::Bytes plainPacket(uint16_t pid, uint8_t tsc, uint8_t cc,
                                 const bissca::Bytes& payload,
                                 const bissca::Bytes* adaptation = nullptr) {
    return bissca::ts::buildPacket(pid, tsc, cc, payload, adaptation);
}

inline bissca::Bytes patternPayload(size_t length, uint8_t salt) {
    bissca::Bytes payload(length);
    for (size_t i = 0; i < length; ++i) {
        payload[i] = static_cast<uint8_t>(salt + (i % 251) + (i * 3) % 17);
    }
    return payload;
}

} // namespace bissca_test::helpers
