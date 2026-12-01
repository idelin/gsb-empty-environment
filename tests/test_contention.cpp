#include "test_helpers.hpp"
#include "test_suites.hpp"

namespace zns_test {

void runContentionTests() {
    {
        const zns::Geometry geometry = testGeometry(3, 8, 2, 3, 128);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        engine->openZone(0, zns::ZoneOpenMode::Explicit);
        engine->writeToZone(0, 0, testPattern(0, 1));
        engine->writeToZone(1, 1, testPattern(1, 2));

        ZNS_CHECK_EQ(engine->zoneInfo(0).state,
                     zns::ZoneState::ExplicitlyOpen);
        ZNS_CHECK_EQ(engine->zoneInfo(1).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(engine->openZoneCount(), 2ULL);
        ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
        ZNS_CHECK_THROWS_CODE(engine->openZone(2), OpenZoneLimit);

        engine->writeToZone(2, 2, testPattern(2, 3));
        ZNS_CHECK_EQ(engine->zoneInfo(0).state,
                     zns::ZoneState::ExplicitlyOpen);
        ZNS_CHECK_EQ(engine->zoneInfo(1).state, zns::ZoneState::Closed);
        ZNS_CHECK_EQ(engine->zoneInfo(2).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(engine->openZoneCount(), 2ULL);
        ZNS_CHECK_EQ(engine->activeZoneCount(), 3ULL);
        engine->checkInvariants();

        engine->sync();
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        ZNS_CHECK_EQ(recovered->zoneInfo(0).state,
                     zns::ZoneState::ExplicitlyOpen);
        ZNS_CHECK_EQ(recovered->zoneInfo(1).state, zns::ZoneState::Closed);
        ZNS_CHECK_EQ(recovered->zoneInfo(2).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(recovered->activeZoneCount(), 3ULL);
        ZNS_CHECK(recovered->readBlock(0).has_value());
        ZNS_CHECK(recovered->readBlock(1).has_value());
        ZNS_CHECK(recovered->readBlock(2).has_value());
        recovered->checkInvariants();
    }

    {
        const zns::Geometry geometry = testGeometry(3, 8, 2, 2, 128);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        engine->writeToZone(0, 0, testPattern(0, 1));
        ZNS_CHECK_EQ(engine->openZoneCount(), 1ULL);
        ZNS_CHECK_EQ(engine->activeZoneCount(), 1ULL);

        engine->openZone(1, zns::ZoneOpenMode::Explicit);
        ZNS_CHECK_EQ(engine->openZoneCount(), 2ULL);
        ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
        engine->writeToZone(1, 1, testPattern(1, 2));

        ZNS_CHECK_THROWS_CODE(engine->writeToZone(2, 2, testPattern(2, 3)),
                              ActiveZoneLimit);
        ZNS_CHECK_EQ(engine->zoneInfo(0).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(engine->zoneInfo(2).state, zns::ZoneState::Empty);

        engine->finishZone(0);
        ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Full);
        ZNS_CHECK_EQ(engine->openZoneCount(), 1ULL);
        ZNS_CHECK_EQ(engine->activeZoneCount(), 1ULL);

        engine->writeToZone(2, 2, testPattern(2, 3));
        ZNS_CHECK_EQ(engine->zoneInfo(2).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(engine->openZoneCount(), 2ULL);
        ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
        ZNS_CHECK(engine->readBlock(0).has_value());
        ZNS_CHECK(engine->readBlock(1).has_value());
        ZNS_CHECK(engine->readBlock(2).has_value());
        engine->checkInvariants();

        engine->sync();
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        ZNS_CHECK_EQ(recovered->zoneInfo(0).state, zns::ZoneState::Full);
        ZNS_CHECK_EQ(recovered->zoneInfo(1).state,
                     zns::ZoneState::ExplicitlyOpen);
        ZNS_CHECK_EQ(recovered->zoneInfo(2).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(recovered->activeZoneCount(), 2ULL);
        ZNS_CHECK(recovered->readBlock(0).has_value());
        ZNS_CHECK(recovered->readBlock(1).has_value());
        ZNS_CHECK(recovered->readBlock(2).has_value());
        recovered->checkInvariants();
    }
}

}  // namespace zns_test
