// dmrpsync test suite: KAT vectors for AES-256 / AES-256-OFB / CRC-16,
// LFSR evolution vectors, PI header policy, EMB fragment framing,
// superframe stream crypto, Late Entry recovery and attack blocking.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "dmrpsync/dmrpsync.hpp"
#include "test_framework.hpp"

using namespace dmrpsync;

namespace {

constexpr uint16_t kTestKeyId = 0x7A11;
constexpr uint32_t kSeedMi = 0x2C1A9E7Bu;
constexpr uint32_t kStreamFrames = 8;

Bytes hexToBytes(const std::string& hex) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return c - 'A' + 10;
    };
    Bytes out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>((nibble(hex[i]) << 4) |
                                           nibble(hex[i + 1])));
    }
    return out;
}

std::string toHex(const Bytes& data) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t byte : data) {
        out.push_back(kDigits[byte >> 4]);
        out.push_back(kDigits[byte & 0x0F]);
    }
    return out;
}

Bytes patternKey(uint8_t base) {
    Bytes key(AES256_KEY_BYTES);
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(base + 13u * i + (i * i) % 7u);
    }
    return key;
}

Bytes voicePayload(uint32_t seq, size_t length) {
    Bytes voice(length);
    for (size_t i = 0; i < length; ++i) {
        voice[i] = static_cast<uint8_t>(0x40u + seq * 17u + 3u * i +
                                       (i & 0x0Fu));
    }
    return voice;
}

struct FeedResult {
    Status status;
    uint32_t mi = 0;
    bool acquired = false;
};

// Feed all four wire fragments of one superframe; return the final
// synchronization status and recovered MI.
FeedResult feedFrame(DmrSyncReceiver& rx, const SuperframeFrame& frame) {
    FeedResult result;
    for (size_t i = 0; i < MI_SHARD_COUNT; ++i) {
        uint32_t recovered = 0;
        bool acquired = false;
        Status status = rx.ingestEmbRaw(
            frame.fragmentWire[i].data(), frame.fragmentWire[i].size(),
            &recovered, &acquired);
        if (i == MI_SHARD_COUNT - 1) {
            result.status = status;
            result.mi = recovered;
            result.acquired = acquired;
        } else {
            DMR_CHECK_OK(status);
        }
    }
    return result;
}

Bytes craftFragmentWire(uint32_t seq, uint32_t mi, uint8_t index) {
    EmbFragment fragment;
    fragment.index = index;
    fragment.total = EmbFragment::SHARD_TOTAL;
    fragment.miShard = EmbFragment::shardOf(mi, index);
    fragment.superframeSeq = seq;
    return fragment.serialize();
}

void feedCraftedSet(DmrSyncReceiver& rx, uint32_t seq, uint32_t mi,
                    FeedResult& result) {
    for (uint8_t i = 0; i < MI_SHARD_COUNT; ++i) {
        Bytes wire = craftFragmentWire(seq, mi, i);
        uint32_t recovered = 0;
        bool acquired = false;
        Status status = rx.ingestEmbRaw(wire.data(), wire.size(), &recovered,
                                        &acquired);
        if (i == MI_SHARD_COUNT - 1) {
            result.status = status;
            result.mi = recovered;
            result.acquired = acquired;
        } else {
            DMR_CHECK_OK(status);
        }
    }
}

KeyRegistry makeRegistry() {
    KeyRegistry registry;
    Status status = registry.registerKey(kTestKeyId, patternKey(0x5A));
    DMR_CHECK_OK(status);
    return registry;
}

} // namespace

void test_crc16_kat() {
    const char* message = "123456789";
    DMR_CHECK_EQ(Crc16Ccitt::compute(
                     reinterpret_cast<const uint8_t*>(message), 9),
                 0x29B1u);
    DMR_CHECK_EQ(Crc16Ccitt::compute(nullptr, 0), 0xFFFFu);

    Crc16Ccitt crc;
    crc.update(reinterpret_cast<const uint8_t*>("1234"), 4);
    crc.update(reinterpret_cast<const uint8_t*>("56789"), 5);
    DMR_CHECK_EQ(crc.checksum(), 0x29B1u);

    const Bytes header = hexToBytes("010203040506");
    const uint16_t checksum = Crc16Ccitt::compute(header.data(), header.size());
    DMR_CHECK(Crc16Ccitt::verify(header.data(), header.size(), checksum));
    Bytes tampered = header;
    tampered[2] ^= 0x01;
    DMR_CHECK(!Crc16Ccitt::verify(tampered.data(), tampered.size(), checksum));
}

void test_aes256_fips_kat() {
    const Bytes key = hexToBytes(
        "000102030405060708090a0b0c0d0e0f"
        "101112131415161718191a1b1c1d1e1f");
    const Bytes plaintext = hexToBytes("00112233445566778899aabbccddeeff");
    const Bytes expected = hexToBytes("8ea2b7ca516745bfeafc49904b496089");

    Aes256Block aes(key.data());
    uint8_t cipher[16];
    aes.encryptBlock(plaintext.data(), cipher);
    DMR_CHECK(std::string(reinterpret_cast<const char*>(cipher), 16) ==
              std::string(reinterpret_cast<const char*>(expected.data()), 16));
    DMR_CHECK_EQ(toHex(Bytes(cipher, cipher + 16)),
                 std::string("8ea2b7ca516745bfeafc49904b496089"));
}

void test_aes256_ofb_nist_kat() {
    const Bytes key = hexToBytes(
        "603deb1015ca71be2b73aef0857d7781"
        "1f352c073b6108d72d9810a30914dff4");
    const Bytes iv = hexToBytes("000102030405060708090a0b0c0d0e0f");
    const Bytes plaintext = hexToBytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    const std::string expectedCipher =
        "dc7e84bfda79164b7ecd8486985d3860"
        "4febdc6740d20b3ac88f6ad82a4fb08d"
        "71ab47a086e86eedf39d1c5bba97c408"
        "0126141d67f37be8538f5a8be740e484";

    Bytes cipher = plaintext;
    Aes256Ofb engine(key.data(), iv.data());
    engine.apply(cipher.data(), cipher.size());
    DMR_CHECK_EQ(toHex(cipher), expectedCipher);

    uint8_t keystream[16];
    Aes256Ofb ksEngine(key.data(), iv.data());
    ksEngine.generateKeystream(keystream, sizeof(keystream));
    DMR_CHECK_EQ(toHex(Bytes(keystream, keystream + 16)),
                 std::string("b7bf3a5df43989dd97f0fa97ebce2f4a"));

    Bytes oneShot = aes256OfbCrypt(key.data(), iv.data(), plaintext.data(),
                                   plaintext.size());
    DMR_CHECK_EQ(toHex(oneShot), expectedCipher);

    Bytes decrypted = cipher;
    Aes256Ofb reverse(key.data(), iv.data());
    reverse.apply(decrypted.data(), decrypted.size());
    DMR_CHECK(decrypted == plaintext);
}

void test_ofb_stream_properties() {
    const Bytes key = patternKey(0x11);
    const uint32_t miA = 0x01020304u;
    const uint32_t miB = 0x04030201u;

    for (size_t length : {0u, 1u, 15u, 16u, 17u, 64u, 100u}) {
        Bytes plain = voicePayload(7, length);
        uint8_t ivA[AES_BLOCK_BYTES];
        miToIv(miA, ivA);
        Bytes cipher = aes256OfbCrypt(key.data(), ivA, plain.data(),
                                      plain.size());
        DMR_CHECK_EQ(cipher.size(), plain.size());

        uint8_t ivAgain[AES_BLOCK_BYTES];
        miToIv(miA, ivAgain);
        Bytes recovered = aes256OfbCrypt(key.data(), ivAgain, cipher.data(),
                                         cipher.size());
        DMR_CHECK(recovered == plain);

        if (length >= 16) {
            uint8_t ivB[AES_BLOCK_BYTES];
            miToIv(miB, ivB);
            Bytes other = aes256OfbCrypt(key.data(), ivB, plain.data(),
                                          plain.size());
            DMR_CHECK(other != cipher);
        }
    }

    uint8_t iv[16];
    miToIv(0xDEADBEEFu, iv);
    DMR_CHECK_EQ(loadBe32(iv), 0xDEADBEEFu);
    for (size_t i = 4; i < 16; ++i) DMR_CHECK_EQ(iv[i], 0u);
}

void test_lfsr_vectors() {
    const uint32_t seed = 0x12345678u;
    const uint32_t expected[] = {
        0x12345678u, 0x2468acf0u, 0x48d159e0u, 0x91a2b3c0u,
        0x23056787u, 0x460acf0eu, 0x8c159e1cu, 0x186b3c3fu,
        0x30d6787eu, 0x61acf0fcu, 0xc359e1f8u, 0x86f3c3f7u,
        0x0da787e9u};

    uint32_t mi = seed;
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        DMR_CHECK_EQ(mi, expected[i]);
        DMR_CHECK_EQ(MiLfsr::advance(mi), MiLfsr::advanceReference(mi));
        mi = MiLfsr::advance(mi);
    }
    DMR_CHECK_EQ(MiLfsr::advanceN(seed, 5), expected[5]);
    DMR_CHECK_EQ(MiLfsr::advanceN(seed, 13), MiLfsr::advance(expected[12]));

    uint32_t rolling = 1;
    for (int i = 0; i < 100000; ++i) {
        rolling = MiLfsr::advance(rolling);
    }
    DMR_CHECK(rolling != 0u);

    SuperframeMiClock clock(0xDEADBEEFu);
    DMR_CHECK_EQ(clock.currentMi(), 0xDEADBEEFu);
    DMR_CHECK_EQ(clock.frameIndex(), 0u);
    DMR_CHECK_EQ(clock.advanceBoundary(), MiLfsr::advance(0xDEADBEEFu));
    DMR_CHECK_EQ(clock.frameIndex(), 1u);
    DMR_CHECK_EQ(clock.miAt(7), MiLfsr::advanceN(0xDEADBEEFu, 7));
    DMR_CHECK_EQ(SUPERFRAME_PERIOD_MS, 360u);
}

void test_pi_header_codec() {
    PiHeader header;
    header.algorithmId = ALG_AES256;
    header.keyId = 0x1234;
    header.mi = 0x01020304u;

    Bytes wire = header.serialize();
    DMR_CHECK_EQ(wire.size(), PiHeader::WIRE_SIZE);
    DMR_CHECK_EQ(wire[0], PiHeader::MAGIC0);
    DMR_CHECK_EQ(wire[1], PiHeader::MAGIC1);
    DMR_CHECK_EQ(wire[2], PiHeader::WIRE_VERSION);
    DMR_CHECK_EQ(wire[3], ALG_AES256);
    DMR_CHECK_EQ(loadBe16(wire.data() + 4), 0x1234u);
    DMR_CHECK_EQ(loadBe32(wire.data() + 6), 0x01020304u);
    DMR_CHECK_EQ(loadBe16(wire.data() + 10),
                 Crc16Ccitt::compute(wire.data(), 10));

    PiHeader parsed;
    DMR_CHECK_OK(PiHeader::parse(wire.data(), wire.size(), parsed));
    DMR_CHECK_EQ(parsed.algorithmId, ALG_AES256);
    DMR_CHECK_EQ(parsed.keyId, 0x1234u);
    DMR_CHECK_EQ(parsed.mi, 0x01020304u);
    DMR_CHECK_EQ(parsed.crc, loadBe16(wire.data() + 10));
}

void test_pi_header_tamper_and_length() {
    PiHeader header;
    header.keyId = kTestKeyId;
    header.mi = kSeedMi;
    Bytes wire = header.serialize();

    Bytes tamperedMi = wire;
    tamperedMi[6] ^= 0xFF;
    PiHeader parsed;
    DMR_CHECK_ERR(PiHeader::parse(tamperedMi.data(), tamperedMi.size(), parsed),
                  BadCrc);

    Bytes tamperedCrc = wire;
    tamperedCrc[11] ^= 0x01;
    DMR_CHECK_ERR(
        PiHeader::parse(tamperedCrc.data(), tamperedCrc.size(), parsed),
        BadCrc);

    DMR_CHECK_ERR(PiHeader::parse(wire.data(), wire.size() - 1, parsed),
                  MalformedLength);
    DMR_CHECK_ERR(PiHeader::parse(wire.data(), wire.size() + 1, parsed),
                  MalformedLength);
    DMR_CHECK_ERR(PiHeader::parse(nullptr, wire.size(), parsed),
                  MalformedLength);

    Bytes badMagic = wire;
    badMagic[0] = 0x00;
    DMR_CHECK_ERR(PiHeader::parse(badMagic.data(), badMagic.size(), parsed),
                  BadMagic);

    Bytes badVersion = wire;
    badVersion[2] = 0x02;
    DMR_CHECK_ERR(PiHeader::parse(badVersion.data(), badVersion.size(),
                                   parsed),
                  BadVersion);
}

void test_algorithm_downgrade_interception() {
    KeyRegistry registry = makeRegistry();
    const uint8_t weakAlgorithms[] = {ALG_PLAINTEXT, ALG_BASIC_PRIVACY,
                                       ALG_AES128, 0x02};

    for (uint8_t algorithm : weakAlgorithms) {
        PiHeader header;
        header.algorithmId = algorithm;
        header.keyId = kTestKeyId;
        header.mi = kSeedMi;
        Bytes wire = header.serialize(); // well-formed, valid CRC

        PiHeader parsed;
        DMR_CHECK_OK(PiHeader::parse(wire.data(), wire.size(), parsed));
        DMR_CHECK_ERR(parsed.validate(registry), UnsupportedAlgorithm);

        DmrSyncReceiver receiver(registry);
        DMR_CHECK_ERR(receiver.ingestPi(wire.data(), wire.size()),
                      UnsupportedAlgorithm);
        DMR_CHECK(!receiver.piAccepted());
    }

    // Flipping the Algorithm ID byte without repairing the CRC is caught at
    // the integrity layer first.
    PiHeader honest;
    honest.keyId = kTestKeyId;
    honest.mi = kSeedMi;
    Bytes downgradedWire = honest.serialize();
    downgradedWire[3] = ALG_PLAINTEXT;
    DmrSyncReceiver receiver(registry);
    DMR_CHECK_ERR(receiver.ingestPi(downgradedWire.data(),
                                    downgradedWire.size()),
                  BadCrc);
    DMR_CHECK(!receiver.piAccepted());

    // A correctly checksummed AES-256 PI with a registered Key ID is accepted.
    PiHeader strong;
    strong.algorithmId = ALG_AES256;
    strong.keyId = kTestKeyId;
    strong.mi = kSeedMi;
    DMR_CHECK_OK(strong.validate(registry));
    Bytes strongWire = strong.serialize();
    DMR_CHECK_OK(receiver.ingestPi(strongWire.data(), strongWire.size()));
    DMR_CHECK(receiver.piAccepted());
    DMR_CHECK_EQ(receiver.acceptedKeyId(), kTestKeyId);
}

void test_key_registry_and_unregistered_key() {
    KeyRegistry registry;
    Bytes key32 = patternKey(0x33);
    DMR_CHECK_OK(registry.registerKey(kTestKeyId, key32));
    DMR_CHECK(registry.has(kTestKeyId));
    DMR_CHECK_EQ(registry.size(), 1u);
    DMR_CHECK(registry.find(kTestKeyId) != nullptr);

    DMR_CHECK_ERR(registry.registerKey(0x0001, key32.data(), 31),
                  BadKeyLength);
    DMR_CHECK_ERR(registry.registerKey(0x0002, nullptr, 32), BadKeyLength);

    PiHeader header;
    header.algorithmId = ALG_AES256;
    header.keyId = 0xEEEE;
    header.mi = kSeedMi;
    DMR_CHECK_ERR(header.validate(registry), UnknownKeyId);

    DmrSyncReceiver receiver(registry);
    Bytes wire = header.serialize();
    DMR_CHECK_ERR(receiver.ingestPi(wire.data(), wire.size()), UnknownKeyId);
    DMR_CHECK(!receiver.piAccepted());

    registry.clear();
    DMR_CHECK_EQ(registry.size(), 0u);
}

void test_emb_fragment_codec_and_length_anomaly() {
    const uint32_t mi = 0xA1B2C3D4u;
    for (uint8_t index = 0; index < MI_SHARD_COUNT; ++index) {
        EmbFragment fragment;
        fragment.index = index;
        fragment.total = MI_SHARD_COUNT;
        fragment.miShard = EmbFragment::shardOf(mi, index);
        fragment.superframeSeq = 0x01020304u;

        Bytes wire = fragment.serialize();
        DMR_CHECK_EQ(wire.size(), EmbFragment::WIRE_SIZE);
        DMR_CHECK_EQ(wire[0], EmbFragment::TAG);
        DMR_CHECK_EQ(wire[1], static_cast<uint8_t>((4 << 4) | index));

        EmbFragment parsed;
        DMR_CHECK_OK(EmbFragment::parse(wire.data(), wire.size(), parsed));
        DMR_CHECK_EQ(parsed.index, index);
        DMR_CHECK_EQ(parsed.total, MI_SHARD_COUNT);
        DMR_CHECK_EQ(parsed.miShard, EmbFragment::shardOf(mi, index));
        DMR_CHECK_EQ(parsed.superframeSeq, 0x01020304u);
    }

    std::array<uint8_t, MI_SHARD_COUNT> shards{};
    for (uint8_t i = 0; i < MI_SHARD_COUNT; ++i) {
        shards[i] = EmbFragment::shardOf(mi, i);
    }
    DMR_CHECK_EQ(EmbFragment::reassemble(shards), mi);

    Bytes valid = craftFragmentWire(1, mi, 0);
    EmbFragment parsed;
    DMR_CHECK_ERR(EmbFragment::parse(valid.data(), valid.size() - 1, parsed),
                  MalformedLength);
    DMR_CHECK_ERR(EmbFragment::parse(valid.data(), valid.size() + 1, parsed),
                  MalformedLength);

    Bytes badTag = valid;
    badTag[0] = 0x00;
    DMR_CHECK_ERR(EmbFragment::parse(badTag.data(), badTag.size(), parsed),
                  BadMagic);

    Bytes badIndex = valid;
    badIndex[1] = 0x44; // total=4, index=4
    DMR_CHECK_ERR(EmbFragment::parse(badIndex.data(), badIndex.size(), parsed),
                  FragmentBounds);

    Bytes badTotal = valid;
    badTotal[1] = 0x30; // total=3
    DMR_CHECK_ERR(EmbFragment::parse(badTotal.data(), badTotal.size(), parsed),
                  FragmentBounds);

    Bytes tamperedShard = valid;
    tamperedShard[2] ^= 0x80;
    DMR_CHECK_ERR(
        EmbFragment::parse(tamperedShard.data(), tamperedShard.size(), parsed),
        BadCrc);

    Bytes tamperedSeq = valid;
    tamperedSeq[4] ^= 0x01;
    DMR_CHECK_ERR(
        EmbFragment::parse(tamperedSeq.data(), tamperedSeq.size(), parsed),
        BadCrc);
}

void test_mi_reassembler_order_and_epochs() {
    MiReassembler reassembler;
    const uint32_t mi = 0x11223344u;
    const uint8_t order[] = {3, 0, 2, 1};

    uint32_t recovered = 0;
    bool complete = false;
    for (uint8_t index : order) {
        EmbFragment fragment;
        fragment.index = index;
        fragment.miShard = EmbFragment::shardOf(mi, index);
        fragment.superframeSeq = 11;
        Status status = reassembler.feed(fragment, recovered, complete);
        DMR_CHECK_OK(status);
    }
    DMR_CHECK(complete);
    DMR_CHECK_EQ(recovered, mi);
    DMR_CHECK(!reassembler.hasPartialSet());

    // Identical duplicate shard is idempotent.
    MiReassembler dup;
    EmbFragment first;
    first.index = 0;
    first.miShard = 0xAA;
    first.superframeSeq = 1;
    uint32_t outMi = 0;
    bool done = false;
    DMR_CHECK_OK(dup.feed(first, outMi, done));
    DMR_CHECK_OK(dup.feed(first, outMi, done));
    DMR_CHECK(dup.collectedCount() == 1);

    // Conflicting duplicate shard is rejected.
    EmbFragment conflict = first;
    conflict.miShard = 0xBB;
    DMR_CHECK_ERR(dup.feed(conflict, outMi, done), FragmentEpoch);

    // Mixed superframe epochs are detected and the window restarts.
    MiReassembler mixed;
    EmbFragment epoch1;
    epoch1.index = 0;
    epoch1.miShard = 0x01;
    epoch1.superframeSeq = 100;
    DMR_CHECK_OK(mixed.feed(epoch1, outMi, done));

    EmbFragment epoch2;
    epoch2.index = 0;
    epoch2.miShard = EmbFragment::shardOf(0xCAFEBABEu, 0);
    epoch2.superframeSeq = 101;
    DMR_CHECK_ERR(mixed.feed(epoch2, outMi, done), FragmentEpoch);

    for (uint8_t i = 0; i < MI_SHARD_COUNT; ++i) {
        EmbFragment fragment;
        fragment.index = i;
        fragment.miShard = EmbFragment::shardOf(0xCAFEBABEu, i);
        fragment.superframeSeq = 101;
        DMR_CHECK_OK(mixed.feed(fragment, outMi, done));
    }
    DMR_CHECK(done);
    DMR_CHECK_EQ(outMi, 0xCAFEBABEu);
}

void test_superframe_stream_encrypt_decrypt() {
    KeyRegistry registry = makeRegistry();
    DmrSender sender(registry, kTestKeyId, kSeedMi);

    const Bytes piWire = sender.callPiHeader();
    PiHeader pi;
    DMR_CHECK_OK(PiHeader::parse(piWire.data(), piWire.size(), pi));
    DMR_CHECK_EQ(pi.algorithmId, ALG_AES256);
    DMR_CHECK_EQ(pi.keyId, kTestKeyId);
    DMR_CHECK_EQ(pi.mi, kSeedMi);

    std::vector<SuperframeFrame> frames(kStreamFrames);
    std::vector<Bytes> voices(kStreamFrames);
    for (uint32_t seq = 0; seq < kStreamFrames; ++seq) {
        voices[seq] = voicePayload(seq, 48);
        frames[seq] = sender.encodeAt(seq, voices[seq]);
        DMR_CHECK_EQ(frames[seq].mi, MiLfsr::advanceN(kSeedMi, seq));
        DMR_CHECK_EQ(frames[seq].cipherVoice.size(), voices[seq].size());
        DMR_CHECK(frames[seq].cipherVoice != voices[seq]);
    }

    DmrSyncReceiver receiver(registry);
    DMR_CHECK_OK(receiver.ingestPi(piWire.data(), piWire.size()));
    DMR_CHECK(receiver.piAccepted());

    for (uint32_t seq = 0; seq < kStreamFrames; ++seq) {
        FeedResult result = feedFrame(receiver, frames[seq]);
        DMR_CHECK_OK(result.status);
        DMR_CHECK_EQ(result.mi, frames[seq].mi);
        DMR_CHECK_EQ(receiver.lastAcceptedMi(), frames[seq].mi);
        DMR_CHECK_EQ(receiver.lastSeq(), seq);
        if (seq == 0) {
            DMR_CHECK(result.acquired);
            DMR_CHECK(receiver.synchronized());
        } else {
            DMR_CHECK(!result.acquired);
        }

        Bytes plain;
        DMR_CHECK_OK(receiver.decryptLatest(frames[seq].cipherVoice, plain));
        DMR_CHECK(plain == voices[seq]);

        Bytes directPlain;
        DMR_CHECK_OK(receiver.decryptVoice(frames[seq].mi,
                                           frames[seq].cipherVoice.data(),
                                           frames[seq].cipherVoice.size(),
                                           directPlain));
        DMR_CHECK(directPlain == voices[seq]);

        Bytes wrongMiPlain;
        DMR_CHECK_OK(receiver.decryptVoice(frames[seq].mi ^ 0x00000001u,
                                           frames[seq].cipherVoice.data(),
                                           frames[seq].cipherVoice.size(),
                                           wrongMiPlain));
        DMR_CHECK(wrongMiPlain != voices[seq]);
    }

    // The clock-driven encodeNext path follows the same boundary recurrence.
    DmrSender clockSender(registry, kTestKeyId, kSeedMi);
    SuperframeFrame first = clockSender.encodeNext(voicePayload(0, 24));
    SuperframeFrame second = clockSender.encodeNext(voicePayload(1, 24));
    DMR_CHECK_EQ(first.seq, 0u);
    DMR_CHECK_EQ(first.mi, kSeedMi);
    DMR_CHECK_EQ(second.seq, 1u);
    DMR_CHECK_EQ(second.mi, MiLfsr::advance(kSeedMi));
    DMR_CHECK_EQ(clockSender.clock().frameIndex(), 2u);
}

void test_late_entry_recovery_and_evolution() {
    KeyRegistry registry = makeRegistry();
    DmrSender sender(registry, kTestKeyId, kSeedMi);

    std::vector<SuperframeFrame> frames(kStreamFrames);
    std::vector<Bytes> voices(kStreamFrames);
    for (uint32_t seq = 0; seq < kStreamFrames; ++seq) {
        voices[seq] = voicePayload(seq, 64);
        frames[seq] = sender.encodeAt(seq, voices[seq]);
    }

    constexpr uint32_t kJoinFrame = 3;
    const uint32_t expectedJoinMi = MiLfsr::advanceN(kSeedMi, kJoinFrame);
    DMR_CHECK_EQ(frames[kJoinFrame].mi, expectedJoinMi);

    // Case A: EMB-only late entry. No PI has been seen yet; the receiver must
    // reconstruct MI_3 from four consecutive fragments and anchor the chain.
    DmrSyncReceiver lateRx(registry);
    FeedResult join = feedFrame(lateRx, frames[kJoinFrame]);
    DMR_CHECK_OK(join.status);
    DMR_CHECK(join.acquired);
    DMR_CHECK_EQ(join.mi, expectedJoinMi);
    DMR_CHECK(lateRx.synchronized());
    DMR_CHECK(lateRx.acquiredViaLateEntry());
    DMR_CHECK_EQ(lateRx.lastSeq(), kJoinFrame);
    DMR_CHECK_EQ(lateRx.lastAcceptedMi(), expectedJoinMi);

    // The join-frame PI binds Algorithm 0x25 and the registered Key ID and is
    // consistent with the EMB-recovered MI, before any later frame advances.
    Bytes joinPi = sender.piHeaderForMi(frames[kJoinFrame].mi);
    DMR_CHECK_OK(lateRx.ingestPi(joinPi.data(), joinPi.size()));
    DMR_CHECK(lateRx.piAccepted());

    Bytes plainJoin;
    DMR_CHECK_OK(lateRx.decryptVoice(frames[kJoinFrame].mi,
                                    frames[kJoinFrame].cipherVoice.data(),
                                    frames[kJoinFrame].cipherVoice.size(),
                                    plainJoin));
    DMR_CHECK(plainJoin == voices[kJoinFrame]);

    // The recovered MI must immediately agree with the mandated evolution of
    // the following superframes.
    DMR_CHECK_EQ(MiLfsr::advance(expectedJoinMi), frames[4].mi);
    DMR_CHECK_EQ(MiLfsr::advanceN(expectedJoinMi, 2), frames[5].mi);
    for (uint32_t seq = 4; seq <= 5; ++seq) {
        FeedResult next = feedFrame(lateRx, frames[seq]);
        DMR_CHECK_OK(next.status);
        DMR_CHECK_EQ(next.mi, frames[seq].mi);
        DMR_CHECK(!next.acquired);
    }

    Bytes plainFive;
    DMR_CHECK_OK(lateRx.decryptLatest(frames[5].cipherVoice, plainFive));
    DMR_CHECK(plainFive == voices[5]);

    // Case B: late entry with a PI header presented at the join boundary;
    // PI MI and reassembled EMB MI must cross-check.
    DmrSyncReceiver piLateRx(registry);
    Bytes piAtJoin = sender.piHeaderForMi(frames[kJoinFrame].mi);
    DMR_CHECK_OK(piLateRx.ingestPi(piAtJoin.data(), piAtJoin.size()));
    FeedResult piJoin = feedFrame(piLateRx, frames[kJoinFrame]);
    DMR_CHECK_OK(piJoin.status);
    DMR_CHECK(piJoin.acquired);
    DMR_CHECK_EQ(piJoin.mi, frames[kJoinFrame].mi);
    FeedResult piNext = feedFrame(piLateRx, frames[4]);
    DMR_CHECK_OK(piNext.status);
    DMR_CHECK_EQ(piNext.mi, frames[4].mi);
}

void test_replay_stall_and_evolution_blocking() {
    KeyRegistry registry = makeRegistry();
    DmrSender sender(registry, kTestKeyId, kSeedMi);
    std::vector<SuperframeFrame> frames(kStreamFrames);
    for (uint32_t seq = 0; seq < kStreamFrames; ++seq) {
        frames[seq] = sender.encodeAt(seq, voicePayload(seq, 32));
    }

    DmrSyncReceiver rx(registry);
    Bytes callPi = sender.callPiHeader();
    DMR_CHECK_OK(rx.ingestPi(callPi.data(), callPi.size()));
    for (uint32_t seq = 0; seq <= 5; ++seq) {
        FeedResult result = feedFrame(rx, frames[seq]);
        DMR_CHECK_OK(result.status);
    }
    DMR_CHECK_EQ(rx.lastSeq(), 5u);
    const uint32_t mi5 = frames[5].mi;

    // A valid-CRC but non-evolving MI at boundary 6 is an evolution attack.
    FeedResult badEvolution;
    feedCraftedSet(rx, 6, 0x12345678u, badEvolution);
    DMR_CHECK_ERR(badEvolution.status, MiEvolution);
    DMR_CHECK_EQ(rx.lastSeq(), 5u); // failed candidate does not advance state

    // MI stall: new sequence number but the same MI as the last accepted frame.
    FeedResult stall;
    feedCraftedSet(rx, 6, mi5, stall);
    DMR_CHECK_ERR(stall.status, MiStall);

    // Replay of an older complete superframe (sequence backwards).
    FeedResult oldReplay;
    feedFrame(rx, frames[3]);
    DMR_CHECK_ERR(rx.lastStatus(), MiReplay);

    // Duplicate delivery of the latest superframe.
    FeedResult duplicate;
    feedFrame(rx, frames[5]);
    DMR_CHECK_ERR(rx.lastStatus(), MiReplay);

    // Recycling an MI seen on an earlier frame at a later sequence.
    FeedResult recycled;
    feedCraftedSet(rx, 7, frames[4].mi, recycled);
    DMR_CHECK_ERR(recycled.status, MiReplay);

    // CRC tampering on a real fragment is rejected before the state machine.
    Bytes tampered = frames[6].fragmentWire[0];
    tampered[2] ^= 0xFF;
    DMR_CHECK_ERR(rx.ingestEmbRaw(tampered.data(), tampered.size()), BadCrc);

    // Fragment length / bounds anomalies at the receiver boundary.
    Bytes tooShort(8, 0x00);
    Bytes tooLong(10, 0x00);
    DMR_CHECK_ERR(rx.ingestEmbRaw(tooShort.data(), tooShort.size()),
                  MalformedLength);
    DMR_CHECK_ERR(rx.ingestEmbRaw(tooLong.data(), tooLong.size()),
                  MalformedLength);
    Bytes badIndex = craftFragmentWire(6, frames[6].mi, 0);
    badIndex[1] = 0x44;
    DMR_CHECK_ERR(rx.ingestEmbRaw(badIndex.data(), badIndex.size()),
                  FragmentBounds);

    // A genuine frame 6 still verifies after all the rejected attacks.
    FeedResult goodSix = feedFrame(rx, frames[6]);
    DMR_CHECK_OK(goodSix.status);
    DMR_CHECK_EQ(goodSix.mi, frames[6].mi);
}

void test_pi_emb_mi_mismatch_and_policy_gate() {
    KeyRegistry registry = makeRegistry();
    DmrSender sender(registry, kTestKeyId, kSeedMi);
    SuperframeFrame frame0 = sender.encodeAt(0, voicePayload(0, 32));

    // PI advertises a different MI than the EMB reassembly for frame 0.
    DmrSyncReceiver rx(registry);
    PiHeader wrongPi;
    wrongPi.algorithmId = ALG_AES256;
    wrongPi.keyId = kTestKeyId;
    wrongPi.mi = kSeedMi ^ 0xFFFFFFFFu;
    Bytes wrongWire = wrongPi.serialize();
    DMR_CHECK_OK(rx.ingestPi(wrongWire.data(), wrongWire.size()));

    FeedResult result = feedFrame(rx, frame0);
    DMR_CHECK_ERR(result.status, PiMiMismatch);
    DMR_CHECK(!rx.synchronized());

    // Without an accepted policy PI the receiver must not decrypt voice.
    DmrSyncReceiver unsecured(registry);
    Bytes plain;
    DMR_CHECK_ERR(unsecured.decryptLatest(frame0.cipherVoice, plain),
                  NotSynchronized);
    DMR_CHECK_ERR(unsecured.decryptVoice(frame0.mi,
                                         frame0.cipherVoice.data(),
                                         frame0.cipherVoice.size(), plain),
                  NotSynchronized);

    // A downgraded PI never opens the key path.
    PiHeader downgraded;
    downgraded.algorithmId = ALG_BASIC_PRIVACY;
    downgraded.keyId = kTestKeyId;
    downgraded.mi = kSeedMi;
    Bytes downgradedWire = downgraded.serialize();
    DMR_CHECK_ERR(unsecured.ingestPi(downgradedWire.data(),
                                     downgradedWire.size()),
                  UnsupportedAlgorithm);
    DMR_CHECK_ERR(unsecured.decryptLatest(frame0.cipherVoice, plain),
                  NotSynchronized);
}

int main() {
    std::printf("dmrpsync unit test suite (C++17, standard library only)\n");
    DMR_RUN(test_crc16_kat);
    DMR_RUN(test_aes256_fips_kat);
    DMR_RUN(test_aes256_ofb_nist_kat);
    DMR_RUN(test_ofb_stream_properties);
    DMR_RUN(test_lfsr_vectors);
    DMR_RUN(test_pi_header_codec);
    DMR_RUN(test_pi_header_tamper_and_length);
    DMR_RUN(test_algorithm_downgrade_interception);
    DMR_RUN(test_key_registry_and_unregistered_key);
    DMR_RUN(test_emb_fragment_codec_and_length_anomaly);
    DMR_RUN(test_mi_reassembler_order_and_epochs);
    DMR_RUN(test_superframe_stream_encrypt_decrypt);
    DMR_RUN(test_late_entry_recovery_and_evolution);
    DMR_RUN(test_replay_stall_and_evolution_blocking);
    DMR_RUN(test_pi_emb_mi_mismatch_and_policy_gate);

    std::printf("\n%d checks, %d failures\n", dmrtest::g_checks,
                dmrtest::g_failures);
    return dmrtest::g_failures == 0 ? 0 : 1;
}
