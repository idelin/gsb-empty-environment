#include "bacnet/clause24/key_ring.hpp"

#include "test_framework.hpp"

using namespace bacnet::clause24;

namespace {

struct FakeClock {
    std::uint32_t nowSeconds = 1'700'000'000u;
    std::uint32_t operator()() const { return nowSeconds; }
    void advance(std::uint32_t seconds) { nowSeconds += seconds; }
    void set(std::uint32_t value) { nowSeconds = value; }
};

KeySet makeKey(std::uint16_t id, Byte seed) {
    KeySet key;
    key.keyIdentifier = id;
    for (unsigned i = 0; i < 16; ++i) key.aesKey[i] = static_cast<Byte>(seed + i);
    for (unsigned i = 0; i < 32; ++i) key.hmacKey[i] = static_cast<Byte>(seed + 0x40 + i);
    return key;
}

} // namespace

TEST_CASE("key ring installs initial generation and resolves key ids") {
    FakeClock clock;
    KeyRing ring([&clock] { return clock(); });

    CHECK(!ring.hasCurrent());
    CHECK(ring.installInitial(1, makeKey(100, 0x01)).ok());
    CHECK(ring.hasCurrent());
    CHECK_EQ(ring.currentRevision(), 1u);

    KeyLookup active = ring.find(1, 100);
    CHECK_EQ(active.status, KeyLookupStatus::FoundActive);
    CHECK(active.key != nullptr);
    CHECK_EQ(active.key->keyIdentifier, 100);

    CHECK_EQ(ring.find(1, 999).status, KeyLookupStatus::NotFound);
    CHECK_EQ(ring.find(2, 100).status, KeyLookupStatus::NotFound);

    // Installing a second initial generation is rejected.
    CHECK_EQ(ring.installInitial(2, makeKey(101, 0x02)).error(),
             Error::KeyRevisionExists);
}

TEST_CASE("key rotation keeps old revision in grace then revokes permanently") {
    FakeClock clock;
    KeyRing ring([&clock] { return clock(); });
    ring.installInitial(1, makeKey(1, 0x10));

    const std::uint32_t grace = 300;
    CHECK(ring.rotate(2, makeKey(2, 0x20), grace).ok());
    CHECK_EQ(ring.currentRevision(), 2u);
    CHECK(ring.hasLegacy());
    CHECK_FALSE(ring.legacyRevoked());
    CHECK_EQ(ring.graceDeadline(), clock.nowSeconds + grace);

    // Both generations resolve during the grace window.
    KeyLookup current = ring.find(2, 2);
    CHECK_EQ(current.status, KeyLookupStatus::FoundActive);
    KeyLookup legacy = ring.find(1, 1);
    CHECK_EQ(legacy.status, KeyLookupStatus::FoundLegacy);
    CHECK(legacy.legacy());
    CHECK(legacy.key != nullptr);

    // Inside the window (boundary inclusive: now < deadline).
    clock.advance(299);
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::FoundLegacy);

    // At the deadline the legacy generation is revoked and latched.
    clock.advance(1); // now == deadline
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::Revoked);
    CHECK(ring.legacyRevoked());

    // Moving the clock backwards cannot revive the old key.
    clock.set(1'000'000u);
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::Revoked);
    CHECK(ring.legacyRevoked());

    // New generation remains active throughout.
    CHECK_EQ(ring.find(2, 2).status, KeyLookupStatus::FoundActive);
}

TEST_CASE("key rotation rejects downgrade and duplicate revisions") {
    FakeClock clock;
    KeyRing ring([&clock] { return clock(); });
    ring.installInitial(1, makeKey(1, 0x10));
    ring.rotate(2, makeKey(2, 0x20), 60);

    CHECK_EQ(ring.rotate(1, makeKey(9, 0x90), 60).error(), Error::KeyDowngrade);
    CHECK_EQ(ring.rotate(2, makeKey(3, 0x30), 60).error(), Error::KeyRevisionExists);

    // Failed rotations must not disturb the active generation.
    CHECK_EQ(ring.currentRevision(), 2u);
    CHECK_EQ(ring.find(2, 2).status, KeyLookupStatus::FoundActive);
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::FoundLegacy);
}

TEST_CASE("legacy key can be revoked immediately and older generations are dropped") {
    FakeClock clock;
    KeyRing ring([&clock] { return clock(); });
    ring.installInitial(1, makeKey(1, 0x01));
    ring.rotate(2, makeKey(2, 0x02), 1000);
    ring.revokeLegacyNow();
    CHECK(ring.legacyRevoked());
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::Revoked);
    CHECK_EQ(ring.find(2, 2).status, KeyLookupStatus::FoundActive);

    // Rotating again evicts generation 2-as-legacy? No: current 2 -> legacy,
    // and the previous legacy (rev1) is dropped entirely.
    ring.rotate(3, makeKey(3, 0x03), 1000);
    CHECK_EQ(ring.currentRevision(), 3u);
    CHECK_EQ(ring.find(2, 2).status, KeyLookupStatus::FoundLegacy);
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::NotFound);
}

TEST_CASE("zero grace period expires legacy on first lookup") {
    FakeClock clock;
    KeyRing ring([&clock] { return clock(); });
    ring.installInitial(1, makeKey(1, 0x01));
    ring.rotate(2, makeKey(2, 0x02), 0);
    // now() >= now() + 0 immediately.
    CHECK_EQ(ring.find(1, 1).status, KeyLookupStatus::Revoked);
    CHECK_EQ(ring.find(2, 2).status, KeyLookupStatus::FoundActive);
}
