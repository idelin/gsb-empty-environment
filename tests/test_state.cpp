#include "test_helpers.hpp"
#include "test_suites.hpp"

namespace zns_test {

void runStateMachineTests() {
    ZNS_CHECK(::zns_test::throwsErrorCode(
        [] {
            zns::Geometry invalid = testGeometry(4, 8, 3, 2, 128);
            invalid.validate();
        },
        zns::ErrorCode::InvalidArgument));

    const zns::Geometry geometry = testGeometry(4, 8, 2, 2, 128);
    auto data = makeDataDevice(geometry);
    auto metadata = makeMetadataDevice(geometry);
    auto engine = createEngine(geometry, data, metadata);
    const std::vector<uint8_t> payload = testPattern(0, 7);

    ZNS_CHECK_EQ(engine->openZoneCount(), 0ULL);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 0ULL);
    ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Empty);

    engine->openZone(0, zns::ZoneOpenMode::Explicit);
    ZNS_CHECK_EQ(engine->zoneInfo(0).state,
                 zns::ZoneState::ExplicitlyOpen);
    ZNS_CHECK_EQ(engine->openZoneCount(), 1ULL);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 1ULL);
    engine->openZone(0);

    engine->openZone(1);
    ZNS_CHECK_EQ(engine->openZoneCount(), 2ULL);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
    ZNS_CHECK_THROWS_CODE(engine->openZone(2), OpenZoneLimit);

    engine->writeToZone(0, 0, payload);
    ZNS_CHECK_EQ(engine->zoneInfo(0).state,
                 zns::ZoneState::ExplicitlyOpen);
    ZNS_CHECK_EQ(engine->zoneInfo(0).wp_sectors, 1ULL);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);

    engine->writeToZone(1, 1, testPattern(1, 7));
    ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
    ZNS_CHECK_THROWS_CODE(engine->writeToZone(2, 2, payload),
                          NoEvictableZone);
    ZNS_CHECK_EQ(engine->zoneInfo(2).state, zns::ZoneState::Empty);

    engine->closeZone(0);
    ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Closed);
    ZNS_CHECK_EQ(engine->openZoneCount(), 1ULL);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
    engine->finishZone(0);
    ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Full);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 1ULL);

    engine->openZone(2);
    ZNS_CHECK_EQ(engine->zoneInfo(2).state,
                 zns::ZoneState::ExplicitlyOpen);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);
    engine->writeToZone(2, 2, testPattern(2, 7));
    ZNS_CHECK_EQ(engine->activeZoneCount(), 2ULL);

    ZNS_CHECK_THROWS_CODE(engine->closeZone(3), ZoneStateConflict);
    ZNS_CHECK_THROWS_CODE(engine->finishZone(3), ZoneStateConflict);
    engine->markZoneReadOnly(3);
    ZNS_CHECK_EQ(engine->zoneInfo(3).state, zns::ZoneState::ReadOnly);
    ZNS_CHECK_THROWS_CODE(engine->writeToZone(3, 3, payload),
                          ZoneStateConflict);
    engine->markZoneOffline(3);
    ZNS_CHECK_EQ(engine->zoneInfo(3).state, zns::ZoneState::Offline);
    ZNS_CHECK_THROWS_CODE(engine->resetZone(3), ZoneStateConflict);

    {
        auto lease = engine->acquireWriteLease(2);
        ZNS_CHECK_EQ(engine->zoneInfo(2).in_flight_writes, 1U);
        ZNS_CHECK_THROWS_CODE(engine->closeZone(2), ZoneBusy);
        ZNS_CHECK_THROWS_CODE(engine->finishZone(2), ZoneBusy);
        lease.release();
        ZNS_CHECK_EQ(engine->zoneInfo(2).in_flight_writes, 0U);
    }

    engine->sync();
    engine.reset();

    auto recovered = reopenEngine(geometry, data, metadata);
    ZNS_CHECK_EQ(recovered->zoneInfo(0).state, zns::ZoneState::Full);
    ZNS_CHECK_EQ(recovered->zoneInfo(1).state, zns::ZoneState::ExplicitlyOpen);
    ZNS_CHECK_EQ(recovered->zoneInfo(2).state,
                 zns::ZoneState::ExplicitlyOpen);
    ZNS_CHECK_EQ(recovered->zoneInfo(3).state, zns::ZoneState::Offline);
    ZNS_CHECK_EQ(recovered->zoneInfo(0).wp_sectors, 1ULL);
    ZNS_CHECK_EQ(recovered->zoneInfo(2).valid_blocks, 1U);
    ZNS_CHECK_EQ(recovered->activeZoneCount(), 2ULL);

    const auto recovered_payload = recovered->readBlock(0);
    ZNS_CHECK(recovered_payload.has_value());
    ZNS_CHECK(recovered_payload.value() == payload);
    ZNS_CHECK(recovered->readBlock(1).has_value());
    ZNS_CHECK(recovered->readBlock(2).has_value());
    ZNS_CHECK(!recovered->readBlock(3).has_value());
    recovered->checkInvariants();
}

}  // namespace zns_test
