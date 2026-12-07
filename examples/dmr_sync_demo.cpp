// End-to-end walk-through of dmrpsync:
//   1. provision an AES-256 key and build an 8-frame 360 ms superframe stream
//   2. normal receiver: PI Header + EMB/LC fragments -> decrypt voice
//   3. Late Entry receiver joining at frame 3: recover MI from fragments and
//      verify LFSR evolution of the following superframes
//   4. attack attempts: algorithm downgrade, CRC tamper, MI replay/stall
//
// The process exits non-zero if any internal consistency check fails, which
// makes it usable as a CTest smoke test.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "dmrpsync/dmrpsync.hpp"

using namespace dmrpsync;

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& label) {
    std::printf("  [%s] %s\n", condition ? "PASS" : "FAIL", label.c_str());
    if (!condition) {
        ++g_failures;
    }
}

Bytes demoKey() {
    Bytes key(AES256_KEY_BYTES);
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(0x4B + 17u * i + (i * i) % 11u);
    }
    return key;
}

Bytes demoVoice(uint32_t frame, size_t length) {
    Bytes voice(length);
    for (size_t i = 0; i < length; ++i) {
        voice[i] = static_cast<uint8_t>(0x30 + frame * 13u + 5u * i);
    }
    return voice;
}

void feedFrame(DmrSyncReceiver& rx, const SuperframeFrame& frame) {
    for (size_t i = 0; i < MI_SHARD_COUNT; ++i) {
        const Bytes& wire = frame.fragmentWire[i];
        Status status = rx.ingestEmbRaw(wire.data(), wire.size());
        if (!status.ok()) {
            std::printf("    fragment %zu rejected: %s (%s)\n", i,
                        errorName(status.code), status.detail.c_str());
        }
    }
}

} // namespace

int main() {
    constexpr uint16_t keyId = 0x4D52; // "MR"
    constexpr uint32_t seedMi = 0x51A7C0DEu;
    constexpr uint32_t frameCount = 8;
    constexpr uint32_t joinFrame = 3;

    std::printf("=== dmrpsync DMR PI / EMB-LC AES-256-OFB sync demo ===\n");
    std::printf("superframe period: %u ms, LFSR: x^32+x^22+x^2+x+1, "
                "algorithm: AES-256 (0x%02X)\n\n",
                SUPERFRAME_PERIOD_MS, ALG_AES256);

    KeyRegistry registry;
    Status registered = registry.registerKey(keyId, demoKey());
    expect(registered.ok(), "Key ID registered with 32-byte AES-256 key");

    DmrSender sender(registry, keyId, seedMi);
    std::vector<SuperframeFrame> frames(frameCount);
    std::vector<Bytes> voices(frameCount);
    for (uint32_t seq = 0; seq < frameCount; ++seq) {
        voices[seq] = demoVoice(seq, 56);
        frames[seq] = sender.encodeAt(seq, voices[seq]);
        std::printf("  t=%4u ms  frame=%u  MI=0x%08X  cipher=%zu bytes\n",
                    seq * SUPERFRAME_PERIOD_MS, seq, frames[seq].mi,
                    frames[seq].cipherVoice.size());
    }

    std::printf("\n[1] Normal start: PI Header then EMB/LC fragments\n");
    DmrSyncReceiver normalRx(registry);
    Bytes callPi = sender.callPiHeader();
    Status piStatus = normalRx.ingestPi(callPi.data(), callPi.size());
    expect(piStatus.ok(), std::string("PI accepted: ") +
                              (piStatus.ok() ? "AES-256/key registered"
                                             : errorName(piStatus.code)));

    bool allDecrypted = true;
    for (uint32_t seq = 0; seq < frameCount; ++seq) {
        feedFrame(normalRx, frames[seq]);
        Bytes plain;
        Status dec = normalRx.decryptLatest(frames[seq].cipherVoice, plain);
        if (!dec.ok() || plain != voices[seq]) {
            allDecrypted = false;
            std::printf("  frame %u decrypt failed: %s\n", seq,
                        errorName(dec.code));
        }
    }
    expect(normalRx.synchronized() && allDecrypted,
           "all 8 superframes synchronized and decrypted correctly");

    std::printf("\n[2] Late Entry at frame %u (no prior PI/frames)\n",
                joinFrame);
    DmrSyncReceiver lateRx(registry);
    const SuperframeFrame& join = frames[joinFrame];
    uint32_t recoveredMi = 0;
    bool acquired = false;
    for (uint8_t i = 0; i < MI_SHARD_COUNT; ++i) {
        uint32_t mi = 0;
        bool acq = false;
        Status st = lateRx.ingestEmbRaw(join.fragmentWire[i].data(),
                                         join.fragmentWire[i].size(), &mi,
                                         &acq);
        if (i == MI_SHARD_COUNT - 1) {
            recoveredMi = mi;
            acquired = acq;
            expect(st.ok(), "consecutive EMB shards reassembled into MI");
        }
    }
    std::printf("  recovered MI=0x%08X expected=0x%08X acquired=%s\n",
                recoveredMi, join.mi, acquired ? "true" : "false");
    expect(recoveredMi == join.mi && acquired,
           "Late Entry recovered the current MI from embedded signalling");

    Bytes joinPi = sender.piHeaderForMi(join.mi);
    expect(lateRx.ingestPi(joinPi.data(), joinPi.size()).ok(),
           "join-frame PI validated (Algorithm 0x25 + registered Key ID)");
    Bytes latePlain;
    expect(lateRx.decryptVoice(join.mi, join.cipherVoice.data(),
                               join.cipherVoice.size(), latePlain).ok() &&
               latePlain == voices[joinFrame],
           "Late Entry frame voice decrypted after key binding");

    bool evolutionOk = true;
    for (uint32_t seq = joinFrame + 1; seq < frameCount; ++seq) {
        feedFrame(lateRx, frames[seq]);
        if (lateRx.lastAcceptedMi() != frames[seq].mi) {
            evolutionOk = false;
        }
    }
    expect(evolutionOk && lateRx.lastSeq() == frameCount - 1,
           "subsequent superframes follow the LFSR evolution chain");

    std::printf("\n[3] Attack interception\n");
    PiHeader downgrade;
    downgrade.algorithmId = ALG_PLAINTEXT;
    downgrade.keyId = keyId;
    downgrade.mi = seedMi;
    Bytes downgradeWire = downgrade.serialize();
    DmrSyncReceiver attackRx(registry);
    Status downgradeStatus =
        attackRx.ingestPi(downgradeWire.data(), downgradeWire.size());
    expect(downgradeStatus.code == Error::UnsupportedAlgorithm,
           "plaintext downgrade (0x00) rejected: " +
               std::string(errorName(downgradeStatus.code)));

    PiHeader weak;
    weak.algorithmId = ALG_BASIC_PRIVACY;
    weak.keyId = keyId;
    weak.mi = seedMi;
    Status weakStatus =
        attackRx.ingestPi(weak.serialize().data(), weak.serialize().size());
    expect(weakStatus.code == Error::UnsupportedAlgorithm,
           "Basic Privacy downgrade (0x01) rejected");

    Bytes tamperedPi = callPi;
    tamperedPi[6] ^= 0x01;
    Status crcStatus = normalRx.ingestPi(tamperedPi.data(),
                                         tamperedPi.size());
    expect(crcStatus.code == Error::BadCrc,
           "tampered PI header blocked by CRC-16");

    {
        DmrSyncReceiver replayRx(registry);
        Bytes pi = sender.callPiHeader();
        replayRx.ingestPi(pi.data(), pi.size());
        for (uint32_t seq = 0; seq <= 4; ++seq) {
            feedFrame(replayRx, frames[seq]);
        }
        feedFrame(replayRx, frames[3]); // replay an older superframe
        expect(replayRx.lastStatus().code == Error::MiReplay,
               "replayed older superframe blocked: " +
                   std::string(errorName(replayRx.lastStatus().code)));

        // Stall: new sequence but identical MI.
        for (uint8_t i = 0; i < MI_SHARD_COUNT; ++i) {
            EmbFragment f;
            f.index = i;
            f.miShard = EmbFragment::shardOf(frames[4].mi, i);
            f.superframeSeq = 5;
            Bytes w = f.serialize();
            replayRx.ingestEmbRaw(w.data(), w.size());
        }
        expect(replayRx.lastStatus().code == Error::MiStall,
               "stalled MI across boundary blocked: " +
                   std::string(errorName(replayRx.lastStatus().code)));
    }

    std::printf("\n=== demo %s (%d check failures) ===\n",
                g_failures == 0 ? "PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
