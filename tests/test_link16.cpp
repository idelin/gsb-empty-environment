// Link 16 security engine unit tests (pure C++17, no external test framework).

#include "link16/crypto.hpp"
#include "link16/cvll.hpp"
#include "link16/engine.hpp"
#include "link16/j_frame.hpp"
#include "link16/replay_window.hpp"
#include "link16/scheduler.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void reportCheck(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  CHECK FAILED %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(condition) reportCheck(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected)                                                             \
    do {                                                                                       \
        const auto& actualValue = (actual);                                                    \
        const auto& expectedValue = (expected);                                                \
        reportCheck(actualValue == expectedValue, #actual " == " #expected, __FILE__,         \
                    __LINE__);                                                                 \
    } while (0)

struct TestCase {
    std::string name;
    std::function<void()> function;
};

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        testRegistry().push_back(TestCase{name, [function]() { function(); }});
    }
};

#define TEST_CASE(name)                                                                        \
    static void name();                                                                        \
    static TestRegistrar registrar_##name(#name, name);                                        \
    static void name()

std::string toHex(const uint8_t* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        result.push_back(digits[data[i] >> 4]);
        result.push_back(digits[data[i] & 0x0F]);
    }
    return result;
}

std::string toHex(const std::array<uint8_t, 32>& digest) {
    return toHex(digest.data(), digest.size());
}

link16::RootKeyMaterial makeRoots(uint8_t seed) {
    link16::RootKeyMaterial roots{};
    for (uint32_t i = 0; i < link16::kKeySize; ++i) {
        roots.transportRoot[i] = static_cast<uint8_t>(seed * 31u + i * 7u + 1u);
        roots.messageRoot[i] = static_cast<uint8_t>(seed * 17u + i * 13u + 5u);
    }
    return roots;
}

link16::EngineConfig makeConfig(uint32_t windowSlots = 64, uint64_t txRotation = 1ULL << 40,
                               uint64_t messageRotation = 1ULL << 40) {
    link16::EngineConfig config;
    config.replayWindowSlots = windowSlots;
    config.transportRotationSlots = txRotation;
    config.messageRotationSlots = messageRotation;
    return config;
}

link16::JSeriesHeader makeJHeader(uint8_t family = 3, uint8_t number = 2,
                                 uint16_t source = 101, uint16_t destination = 0,
                                 uint32_t serial = 1) {
    link16::JSeriesHeader header;
    header.family = family;
    header.number = number;
    header.sourceTrack = source;
    header.destinationTrack = destination;
    header.flags = link16::JSeriesHeader::kFlagAckRequested;
    header.serial = serial;
    return header;
}

std::vector<uint8_t> patternPayload(std::size_t length, uint8_t seed = 0x5A) {
    std::vector<uint8_t> payload(length);
    for (std::size_t i = 0; i < length; ++i) {
        payload[i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i * 37u));
    }
    return payload;
}

TEST_CASE(test_sha256_known_vectors) {
    CHECK_EQ(toHex(link16::crypto::Sha256::hash(nullptr, 0)),
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::string abc = "abc";
    CHECK_EQ(toHex(link16::crypto::Sha256::hash(
                 reinterpret_cast<const uint8_t*>(abc.data()), abc.size())),
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string longInput =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(toHex(link16::crypto::Sha256::hash(
                 reinterpret_cast<const uint8_t*>(longInput.data()), longInput.size())),
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST_CASE(test_hmac_sha256_rfc4231_vectors) {
    {
        std::array<uint8_t, 20> key{};
        key.fill(0x0b);
        const std::string data = "Hi There";
        link16::crypto::HmacSha256 mac(key.data(), key.size());
        mac.update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
        CHECK_EQ(toHex(mac.finalize()),
                 "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    }
    {
        const std::string key = "Jefe";
        const std::string data = "what do ya want for nothing?";
        link16::crypto::HmacSha256 mac(
            reinterpret_cast<const uint8_t*>(key.data()), key.size());
        mac.update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
        CHECK_EQ(toHex(mac.finalize()),
                 "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    }
    {
        std::array<uint8_t, 20> key{};
        key.fill(0xAA);
        std::vector<uint8_t> data(50, 0xDD);
        link16::crypto::HmacSha256 mac(key.data(), key.size());
        mac.update(data.data(), data.size());
        CHECK_EQ(toHex(mac.finalize()),
                 "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
    }
}

TEST_CASE(test_constant_time_compare) {
    std::array<uint8_t, 32> a{};
    std::array<uint8_t, 32> b{};
    CHECK(link16::crypto::constantTimeEqual(a, b));
    b[31] = 0x01;
    CHECK(!link16::crypto::constantTimeEqual(a, b));
    CHECK(!link16::crypto::constantTimeEqual(a.data(), b.data(), 32));
    a.fill(0);
    b.fill(0);
    a[0] = 0xFF;
    b[0] = 0xFF;
    CHECK(link16::crypto::constantTimeEqual(a.data(), b.data(), 32));
}

TEST_CASE(test_coordinate_three_level_roundtrip) {
    const link16::TimeGeometry geometry;
    const link16::SlotCoordinate coordinate{0, 0, 7};
    CHECK_EQ(coordinate.linear(geometry), 7ULL);
    const link16::SlotCoordinate frameBoundary{0, 1, 0};
    CHECK_EQ(frameBoundary.linear(geometry),
             static_cast<uint64_t>(link16::kDefaultSlotsPerFrame));
    const link16::SlotCoordinate epochBoundary{1, 0, 0};
    CHECK_EQ(epochBoundary.linear(geometry), link16::kDefaultSlotsPerEpoch);

    std::mt19937_64 rng(12345);
    for (uint32_t i = 0; i < 200; ++i) {
        const uint64_t linear = rng() % (link16::kDefaultSlotsPerEpoch * 4 + 1000);
        const link16::SlotCoordinate restored =
            link16::SlotCoordinate::fromLinear(linear, geometry);
        CHECK(restored.isValid(geometry));
        CHECK_EQ(restored.linear(geometry), linear);
    }
    const link16::SlotCoordinate invalidFrameCoordinate{0, 64, 0};
    CHECK(!invalidFrameCoordinate.isValid(geometry));
    const link16::SlotCoordinate invalidSlotCoordinate{0, 0, 1536};
    CHECK(!invalidSlotCoordinate.isValid(geometry));
}

TEST_CASE(test_replay_window_basic_sliding) {
    link16::SlidingReplayWindow window(8);
    CHECK(!window.hasHighWater());
    CHECK_EQ(window.probe(0), link16::SlidingReplayWindow::Probe::Accept);
    window.commit(0);
    CHECK_EQ(window.probe(0), link16::SlidingReplayWindow::Probe::Duplicate);

    window.commit(1);
    window.commit(2);
    CHECK_EQ(window.probe(2), link16::SlidingReplayWindow::Probe::Duplicate);
    CHECK_EQ(window.probe(3), link16::SlidingReplayWindow::Probe::Accept);

    CHECK_EQ(window.probe(10), link16::SlidingReplayWindow::Probe::Accept);
    window.commit(10);
    CHECK_EQ(window.highWater(), 10ULL);
    CHECK_EQ(window.probe(1), link16::SlidingReplayWindow::Probe::TooOld);
    CHECK_EQ(window.probe(2), link16::SlidingReplayWindow::Probe::TooOld);
    CHECK_EQ(window.probe(3), link16::SlidingReplayWindow::Probe::Accept);
    window.commit(3);
    CHECK_EQ(window.probe(3), link16::SlidingReplayWindow::Probe::Duplicate);
    CHECK(window.contains(10));
    CHECK(!window.contains(2));
    CHECK_EQ(window.committedSlots(), 5ULL);

    window.reset();
    CHECK(!window.hasHighWater());
    CHECK_EQ(window.probe(100), link16::SlidingReplayWindow::Probe::Accept);
}

TEST_CASE(test_replay_window_randomized_model) {
    std::mt19937_64 rng(987654321ULL);
    for (uint32_t capacity : {1u, 2u, 3u, 7u, 8u, 9u, 16u, 64u, 128u}) {
        link16::SlidingReplayWindow window(capacity);
        struct Model {
            uint64_t high = 0;
            bool initialized = false;
            std::set<uint64_t> committed;
            link16::SlidingReplayWindow::Probe probe(uint64_t seq, uint32_t cap) const {
                if (!initialized || seq > high) {
                    return link16::SlidingReplayWindow::Probe::Accept;
                }
                if (high - seq >= cap) {
                    return link16::SlidingReplayWindow::Probe::TooOld;
                }
                return committed.count(seq) ? link16::SlidingReplayWindow::Probe::Duplicate
                                             : link16::SlidingReplayWindow::Probe::Accept;
            }
            void commit(uint64_t seq) {
                if (!initialized) {
                    initialized = true;
                    high = seq;
                } else if (seq > high) {
                    high = seq;
                }
                committed.insert(seq);
            }
        } model;

        uint64_t cursor = 0;
        for (uint32_t step = 0; step < 4000; ++step) {
            uint64_t sequence;
            const uint32_t kind = static_cast<uint32_t>(rng() % 4);
            if (kind == 0 || !model.initialized) {
                cursor += static_cast<uint64_t>(rng() % 5) + 1;
                sequence = cursor;
            } else if (kind == 1) {
                sequence = model.high; // exact duplicate of watermark
            } else if (kind == 2 && model.high > 0) {
                sequence = model.high - static_cast<uint64_t>(rng() % (capacity + 4));
            } else {
                sequence = cursor + static_cast<uint64_t>(rng() % 3);
            }

            const auto expected = model.probe(sequence, capacity);
            const auto actual = window.probe(sequence);
            if (expected != actual) {
                std::printf("  model mismatch cap=%u step=%u seq=%llu expected=%d actual=%d\n",
                            capacity, step, static_cast<unsigned long long>(sequence),
                            static_cast<int>(expected), static_cast<int>(actual));
                CHECK(false);
                return;
            }
            if (actual == link16::SlidingReplayWindow::Probe::Accept) {
                window.commit(sequence);
                model.commit(sequence);
            }
        }
        CHECK_EQ(window.highWater(), model.high);
    }
}

TEST_CASE(test_cvll_dual_layer_lifecycle) {
    const link16::RootKeyMaterial roots = makeRoots(11);
    link16::CvllManager manager(roots, 100, 250);

    std::vector<link16::CvllRotationEvent> events = manager.advanceClock(0);
    CHECK(events.empty());
    CHECK_EQ(manager.transport().active().periodId, 0u);
    CHECK_EQ(manager.message().active().periodId, 0u);
    CHECK_EQ(manager.transport().active().state, link16::CvllState::Active);

    link16::CvllManager twin(roots, 100, 250);
    CHECK_EQ(manager.transportKey(0), twin.transportKey(0));
    CHECK_EQ(manager.messageKey(2), twin.messageKey(2));
    link16::RootKeyMaterial otherRoots = makeRoots(22);
    link16::CvllManager other(otherRoots, 100, 250);
    CHECK(manager.transportKey(0) != other.transportKey(0));

    events = manager.advanceClock(150);
    CHECK_EQ(events.size(), 1u);
    CHECK_EQ(events[0].layer, link16::KeyLayer::Transport);
    CHECK_EQ(events[0].oldPeriodId, 0u);
    CHECK_EQ(events[0].newPeriodId, 1u);
    CHECK_EQ(events[0].atLinearSlot, 100ULL);
    CHECK_EQ(manager.transport().active().periodId, 1u);
    CHECK_EQ(manager.message().active().periodId, 0u);
    const link16::CvllGeneration* expired = manager.transport().generation(0);
    CHECK(expired != nullptr);
    CHECK_EQ(expired->state, link16::CvllState::Expired);
    CHECK(manager.transportKey(0) != manager.transportKey(1));
    CHECK(manager.checkPeriods(1, 0, 150));
    CHECK(!manager.checkPeriods(0, 0, 150));

    events = manager.advanceClock(300);
    CHECK_EQ(events.size(), 3u); // transport 1->2, 2->3; message 0->1
    CHECK_EQ(manager.transport().active().periodId, 3u);
    CHECK_EQ(manager.message().active().periodId, 1u);
    CHECK(manager.checkPeriods(3, 1, 300));
    CHECK(!manager.checkPeriods(3, 0, 300));
    CHECK(!manager.checkPeriods(2, 1, 300));

    manager.reset();
    CHECK_EQ(manager.transport().active().periodId, 0u); // active() returns static empty?
}

TEST_CASE(test_engine_seal_open_roundtrip) {
    const link16::TimeGeometry geometry;
    const std::vector<uint64_t> linearSlots = {0, 1, 2, 7, 100, 1536, 98304, 200000};
    const std::vector<std::vector<uint8_t>> payloads = {
        {},
        {0x00},
        patternPayload(1, 0x11),
        patternPayload(37),
        patternPayload(1000, 0x77),
    };
    uint32_t caseIndex = 0;
    for (uint64_t linear : linearSlots) {
        for (const auto& payload : payloads) {
            link16::Link16SecurityEngine engine(makeConfig(), makeRoots(7));
            const link16::SlotCoordinate coordinate =
                link16::SlotCoordinate::fromLinear(linear, geometry);
            const link16::JSeriesHeader header = makeJHeader(
                static_cast<uint8_t>(caseIndex % 8), static_cast<uint8_t>(caseIndex % 10),
                static_cast<uint16_t>(200 + caseIndex), 0, caseIndex + 1);
            const std::vector<uint8_t> wire = engine.seal(header, payload, coordinate);
            CHECK_EQ(wire.size(),
                     static_cast<std::size_t>(link16::kOuterHeaderSize) +
                         link16::kJHeaderSize + payload.size() + 2 * link16::kTagSize);

            const link16::OpenResult result = engine.open(wire);
            if (!result.accepted) {
                std::printf("  roundtrip case %u linear=%llu failed: %s\n", caseIndex,
                            static_cast<unsigned long long>(linear),
                            link16::rejectReasonName(result.reason));
            }
            CHECK(result.accepted);
            CHECK_EQ(result.reason, link16::RejectReason::None);
            CHECK_EQ(result.payload, payload);
            CHECK_EQ(result.jHeader.family, header.family);
            CHECK_EQ(result.jHeader.number, header.number);
            CHECK_EQ(result.jHeader.sourceTrack, header.sourceTrack);
            CHECK_EQ(result.jHeader.destinationTrack, header.destinationTrack);
            CHECK_EQ(result.jHeader.serial, header.serial);
            CHECK_EQ(result.coordinate, coordinate);
            CHECK_EQ(result.linearSlot, linear);
            CHECK(result.payload.empty() == payload.empty());
            ++caseIndex;
        }
    }
}

TEST_CASE(test_engine_replay_is_rejected_and_window_stable) {
    link16::Link16SecurityEngine engine(makeConfig(64), makeRoots(3));
    const link16::SlotCoordinate coordinate{0, 0, 50};
    const std::vector<uint8_t> payload = patternPayload(64);
    const std::vector<uint8_t> wire = engine.seal(makeJHeader(), payload, coordinate);

    const link16::OpenResult first = engine.open(wire);
    CHECK(first.accepted);
    CHECK_EQ(engine.replayWindow().highWater(), 50ULL);
    CHECK_EQ(engine.replayWindow().committedSlots(), 1ULL);

    const link16::OpenResult replay = engine.open(wire);
    CHECK(!replay.accepted);
    CHECK_EQ(replay.reason, link16::RejectReason::Replay);
    CHECK(replay.payload.empty());
    CHECK_EQ(engine.replayWindow().highWater(), 50ULL);
    CHECK_EQ(engine.replayWindow().committedSlots(), 1ULL);
    CHECK_EQ(engine.stats().rejectedSlot, 1ULL);

    // A different byte payload bound to the same slot coordinate is also a
    // duplicate slot and must not be delivered.
    const std::vector<uint8_t> otherWire =
        engine.seal(makeJHeader(3, 2, 101, 0, 2), patternPayload(64, 0x12), coordinate);
    const link16::OpenResult second = engine.open(otherWire);
    CHECK(!second.accepted);
    CHECK_EQ(second.reason, link16::RejectReason::Replay);
    CHECK_EQ(engine.replayWindow().committedSlots(), 1ULL);
}

TEST_CASE(test_engine_tamper_every_byte_then_genuine_recovers) {
    link16::Link16SecurityEngine engine(makeConfig(64), makeRoots(5));
    const link16::SlotCoordinate coordinate{0, 0, 10};
    const std::vector<uint8_t> payload = patternPayload(48);
    const std::vector<uint8_t> original = engine.seal(makeJHeader(3, 2, 7, 0, 9), payload,
                                                      coordinate);
    CHECK(engine.open(original).accepted);

    for (std::size_t index = 0; index < original.size(); ++index) {
        std::vector<uint8_t> mutated = original;
        mutated[index] = static_cast<uint8_t>(mutated[index] ^ 0x01u);
        const link16::OpenResult result = engine.open(mutated);
        if (result.accepted) {
            std::printf("  tamper byte %zu was accepted!\n", index);
        }
        CHECK(!result.accepted);
    }

    // All tampered attempts left the window and key state untouched.
    CHECK_EQ(engine.replayWindow().highWater(), 10ULL);
    CHECK_EQ(engine.replayWindow().committedSlots(), 1ULL);

    // The genuine frame at the same coordinate is now a replay because the
    // first open committed it; prove a fresh coordinate still processes.
    const link16::SlotCoordinate freshCoordinate{0, 0, 11};
    const std::vector<uint8_t> freshWire =
        engine.seal(makeJHeader(3, 2, 7, 0, 10), payload, freshCoordinate);
    const link16::OpenResult fresh = engine.open(freshWire);
    CHECK(fresh.accepted);
    CHECK_EQ(fresh.payload, payload);
    CHECK_EQ(engine.replayWindow().committedSlots(), 2ULL);
}

TEST_CASE(test_engine_stale_slot_dropped) {
    link16::Link16SecurityEngine engine(makeConfig(16), makeRoots(9));
    const link16::TimeGeometry geometry;

    const link16::SlotCoordinate far = link16::SlotCoordinate::fromLinear(100, geometry);
    const std::vector<uint8_t> farWire = engine.seal(makeJHeader(), patternPayload(16), far);
    CHECK(engine.open(farWire).accepted);
    CHECK_EQ(engine.replayWindow().highWater(), 100ULL);

    const link16::SlotCoordinate old = link16::SlotCoordinate::fromLinear(10, geometry);
    const std::vector<uint8_t> oldWire = engine.seal(makeJHeader(2, 3), patternPayload(16), old);
    const link16::OpenResult stale = engine.open(oldWire);
    CHECK(!stale.accepted);
    CHECK_EQ(stale.reason, link16::RejectReason::StaleSlot);
    CHECK_EQ(engine.replayWindow().highWater(), 100ULL);

    const link16::OpenResult replayFar = engine.open(farWire);
    CHECK_EQ(replayFar.reason, link16::RejectReason::Replay);
    CHECK_EQ(engine.stats().rejectedSlot, 2ULL);
}

TEST_CASE(test_engine_plaintext_downgrade_rejected) {
    link16::Link16SecurityEngine engine(makeConfig(64), makeRoots(13));
    const link16::SlotCoordinate coordinate{0, 0, 20};
    std::vector<uint8_t> wire = engine.seal(makeJHeader(), patternPayload(32), coordinate);

    // Rogue/legacy peer flips the frame into an explicit plaintext downgrade.
    wire[5] = link16::kFlagPlaintextDowngrade;
    const link16::OpenResult downgrade = engine.open(wire);
    CHECK(!downgrade.accepted);
    CHECK_EQ(downgrade.reason, link16::RejectReason::PlaintextDowngrade);
    CHECK_EQ(engine.stats().rejectedDowngrade, 1ULL);
    CHECK(!engine.replayWindow().hasHighWater());

    // A frame with no security bits at all is also an illegal plaintext frame.
    std::vector<uint8_t> bare = engine.seal(makeJHeader(), patternPayload(32),
                                            link16::SlotCoordinate{0, 0, 21});
    bare[5] = 0x00;
    const link16::OpenResult bareResult = engine.open(bare);
    CHECK_EQ(bareResult.reason, link16::RejectReason::PlaintextDowngrade);
}

TEST_CASE(test_engine_key_period_schedule_mismatch) {
    const link16::RootKeyMaterial roots = makeRoots(31);
    link16::EngineConfig senderConfig = makeConfig(256, 100000, 100000);
    link16::EngineConfig receiverConfig = makeConfig(256, 10, 10);
    link16::Link16SecurityEngine sender(senderConfig, roots);
    link16::Link16SecurityEngine receiver(receiverConfig, roots);

    const link16::SlotCoordinate coordinate = link16::SlotCoordinate::fromLinear(50,
                                                                                senderConfig.geometry);
    const std::vector<uint8_t> wire =
        sender.seal(makeJHeader(4, 1), patternPayload(24), coordinate);

    const link16::OpenResult result = receiver.open(wire);
    CHECK(!result.accepted);
    CHECK_EQ(result.reason, link16::RejectReason::KeyPeriodInvalid);
    CHECK_EQ(receiver.stats().rejectedKeyPeriod, 1ULL);
    CHECK(!receiver.replayWindow().hasHighWater());
}

TEST_CASE(test_engine_cross_root_forgery_rejected) {
    link16::Link16SecurityEngine sender(makeConfig(), makeRoots(41));
    link16::Link16SecurityEngine receiver(makeConfig(), makeRoots(42));
    const std::vector<uint8_t> wire =
        sender.seal(makeJHeader(), patternPayload(40), link16::SlotCoordinate{0, 0, 5});
    const link16::OpenResult result = receiver.open(wire);
    CHECK(!result.accepted);
    CHECK_EQ(result.reason, link16::RejectReason::TransportAuthFailed);
}

TEST_CASE(test_engine_inner_message_key_mismatch) {
    link16::RootKeyMaterial senderRoots = makeRoots(51);
    link16::RootKeyMaterial receiverRoots = makeRoots(51);
    receiverRoots.messageRoot = makeRoots(52).messageRoot; // transport roots match

    link16::Link16SecurityEngine sender(makeConfig(), senderRoots);
    link16::Link16SecurityEngine receiver(makeConfig(), receiverRoots);
    const std::vector<uint8_t> wire =
        sender.seal(makeJHeader(), patternPayload(40), link16::SlotCoordinate{0, 0, 6});
    const link16::OpenResult result = receiver.open(wire);
    CHECK(!result.accepted);
    CHECK_EQ(result.reason, link16::RejectReason::MessageAuthFailed);
    CHECK_EQ(receiver.stats().rejectedAuth, 1ULL);
}

TEST_CASE(test_engine_garbage_and_truncation_safe) {
    link16::Link16SecurityEngine engine(makeConfig(128), makeRoots(61));
    std::mt19937 rng(20240607);

    const std::vector<std::vector<uint8_t>> garbage = {
        {},
        {0x00},
        {0xFF, 0xFE, 0xFD},
    };
    for (const auto& bytes : garbage) {
        CHECK(!engine.open(bytes).accepted);
    }
    for (uint32_t length = 1; length <= 200; ++length) {
        std::vector<uint8_t> random(length);
        for (uint8_t& byte : random) {
            byte = static_cast<uint8_t>(rng() % 256);
        }
        CHECK(!engine.open(random).accepted);
    }

    const std::vector<uint8_t> valid = engine.seal(
        makeJHeader(), patternPayload(128), link16::SlotCoordinate{0, 0, 7});
    for (std::size_t cut = 0; cut < valid.size(); ++cut) {
        std::vector<uint8_t> prefix(
            valid.begin(), valid.begin() + static_cast<std::ptrdiff_t>(cut));
        CHECK(!engine.open(prefix).accepted);
    }

    const link16::OpenResult recovered = engine.open(valid);
    CHECK(recovered.accepted);
    CHECK_EQ(recovered.payload, patternPayload(128));
}

TEST_CASE(test_seal_is_deterministic) {
    const link16::SlotCoordinate coordinate{0, 2, 300};
    const std::vector<uint8_t> payload = patternPayload(72, 0x33);
    link16::Link16SecurityEngine first(makeConfig(), makeRoots(71));
    link16::Link16SecurityEngine second(makeConfig(), makeRoots(71));
    const std::vector<uint8_t> firstWire = first.seal(makeJHeader(5, 4, 9, 8, 3), payload,
                                                      coordinate);
    const std::vector<uint8_t> secondWire = second.seal(makeJHeader(5, 4, 9, 8, 3), payload,
                                                       coordinate);
    CHECK_EQ(firstWire, secondWire);
}

TEST_CASE(test_scheduler_delivers_only_authenticated) {
    link16::Link16SecurityEngine engine(makeConfig(256), makeRoots(81));
    link16::PayloadScheduler scheduler(engine);

    int exactDeliveries = 0;
    int familyDeliveries = 0;
    int defaultDeliveries = 0;
    std::vector<uint8_t> exactPayload;
    scheduler.registerHandler(3, 2, [&](const link16::DeliveredPayload& delivery) {
        ++exactDeliveries;
        exactPayload = delivery.payload;
        CHECK_EQ(delivery.jHeader.label(), std::string("J3.2"));
    });
    scheduler.registerFamilyHandler(2, [&](const link16::DeliveredPayload&) {
        ++familyDeliveries;
    });
    scheduler.setDefaultHandler([&](const link16::DeliveredPayload&) { ++defaultDeliveries; });

    const std::vector<uint8_t> payloadOne = patternPayload(32, 0x01);
    const std::vector<uint8_t> payloadTwo = patternPayload(32, 0x02);
    const std::vector<uint8_t> frameOne =
        engine.seal(makeJHeader(3, 2, 11, 0, 1), payloadOne,
                    link16::SlotCoordinate{0, 0, 1});
    const std::vector<uint8_t> frameTwo =
        engine.seal(makeJHeader(2, 3, 12, 0, 2), payloadTwo,
                    link16::SlotCoordinate{0, 0, 2});

    const link16::OpenResult r1 = scheduler.dispatch(frameOne);
    CHECK(r1.accepted);
    CHECK_EQ(r1.payload, payloadOne);
    const link16::OpenResult r2 = scheduler.dispatch(frameTwo);
    CHECK(r2.accepted);
    CHECK_EQ(r2.payload, payloadTwo);
    CHECK_EQ(scheduler.dispatch(frameOne).reason, link16::RejectReason::Replay);

    std::vector<uint8_t> tampered = frameTwo;
    tampered[60] = static_cast<uint8_t>(tampered[60] ^ 0x02u);
    CHECK(!scheduler.dispatch(tampered).accepted);

    std::vector<uint8_t> downgrade = engine.seal(makeJHeader(6, 1), patternPayload(16),
                                                link16::SlotCoordinate{0, 0, 3});
    downgrade[5] = link16::kFlagPlaintextDowngrade;
    CHECK(!scheduler.dispatch(downgrade).accepted);

    CHECK_EQ(scheduler.deliveredCount(), 2ULL);
    CHECK_EQ(exactDeliveries, 1);
    CHECK_EQ(familyDeliveries, 1);
    CHECK_EQ(defaultDeliveries, 0);
    CHECK_EQ(exactPayload, payloadOne);
    CHECK_EQ(scheduler.deliveries().size(), 2ULL);
}

TEST_CASE(test_config_validation) {
    link16::EngineConfig badGeometry = makeConfig();
    badGeometry.geometry.slotsPerFrame = 0;
    bool threw = false;
    try {
        link16::Link16SecurityEngine engine(badGeometry, makeRoots(1));
        (void)engine;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    link16::EngineConfig badWindow = makeConfig(0);
    threw = false;
    try {
        link16::Link16SecurityEngine engine(badWindow, makeRoots(1));
        (void)engine;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    link16::Link16SecurityEngine engine(makeConfig(), makeRoots(1));
    bool sealThrew = false;
    try {
        link16::JSeriesHeader badHeader = makeJHeader(9, 0);
        engine.seal(badHeader, std::vector<uint8_t>{1, 2, 3},
                    link16::SlotCoordinate{0, 0, 1});
    } catch (const std::invalid_argument&) {
        sealThrew = true;
    }
    CHECK(sealThrew);
}

} // namespace

int main() {
    std::printf("Link 16 security engine test suite\n");
    std::printf("Running %zu test cases\n", testRegistry().size());

    int passedCases = 0;
    for (const TestCase& testCase : testRegistry()) {
        const int failuresBefore = g_failures;
        std::printf("[ RUN  ] %s\n", testCase.name.c_str());
        try {
            testCase.function();
        } catch (const std::exception& exception) {
            ++g_failures;
            std::printf("  EXCEPTION: %s\n", exception.what());
        } catch (...) {
            ++g_failures;
            std::printf("  UNKNOWN EXCEPTION\n");
        }
        if (g_failures == failuresBefore) {
            ++passedCases;
            std::printf("[ PASS ] %s\n", testCase.name.c_str());
        } else {
            std::printf("[ FAIL ] %s\n", testCase.name.c_str());
        }
    }

    std::printf("\nChecks: %d, failures: %d, cases passed: %d/%zu\n", g_checks, g_failures,
                passedCases, testRegistry().size());
    return g_failures == 0 ? 0 : 1;
}
