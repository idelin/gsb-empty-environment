#include "test_helpers.hpp"
#include "test_suites.hpp"

namespace zns_test {

void runEvictionPolicyTests() {
    const zns::Geometry geometry = testGeometry(5, 8, 3, 5, 256);
    auto data = makeDataDevice(geometry);
    auto metadata = makeMetadataDevice(geometry);
    auto engine = createEngine(geometry, data, metadata);

    auto write = [&](uint32_t zone, uint64_t lba, uint64_t tag) {
        const std::vector<uint8_t> payload = testPattern(lba, tag);
        engine->writeToZone(zone, lba, payload);
    };

    write(0, 100, 1);
    write(0, 101, 2);
    write(0, 102, 3);
    write(1, 103, 4);
    write(2, 104, 5);
    write(2, 105, 6);

    ZNS_CHECK_EQ(engine->zoneInfo(0).valid_blocks, 3U);
    ZNS_CHECK_EQ(engine->zoneInfo(1).valid_blocks, 1U);
    ZNS_CHECK_EQ(engine->zoneInfo(2).valid_blocks, 2U);
    ZNS_CHECK_EQ(engine->openZoneCount(), 3ULL);

    {
        zns::ZnsEngine::WriteLease lease = engine->acquireWriteLease(1);
        ZNS_CHECK_EQ(engine->zoneInfo(1).in_flight_writes, 1U);

        write(3, 200, 7);

        ZNS_CHECK_EQ(engine->zoneInfo(2).state, zns::ZoneState::Closed);
        ZNS_CHECK_EQ(engine->zoneInfo(1).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(engine->zoneInfo(1).in_flight_writes, 1U);
        ZNS_CHECK_EQ(engine->zoneInfo(0).state,
                     zns::ZoneState::ImplicitlyOpen);
        ZNS_CHECK_EQ(engine->zoneInfo(3).state,
                     zns::ZoneState::ImplicitlyOpen);

        const auto mapping_104 = engine->mappingInfo(104);
        ZNS_CHECK(mapping_104.has_value());
        ZNS_CHECK_EQ(mapping_104->location.zone_id, 2U);
        ZNS_CHECK_EQ(mapping_104->location.sector, 0U);
        const auto mapping_105 = engine->mappingInfo(105);
        ZNS_CHECK(mapping_105.has_value());
        ZNS_CHECK_EQ(mapping_105->location.sector, 1U);

        lease.release();
        ZNS_CHECK_EQ(engine->zoneInfo(1).in_flight_writes, 0U);
    }

    write(4, 201, 8);
    ZNS_CHECK_EQ(engine->zoneInfo(1).state, zns::ZoneState::Closed);
    ZNS_CHECK_EQ(engine->zoneInfo(3).state, zns::ZoneState::ImplicitlyOpen);
    ZNS_CHECK_EQ(engine->zoneInfo(4).state, zns::ZoneState::ImplicitlyOpen);
    ZNS_CHECK_EQ(engine->openZoneCount(), 3ULL);
    ZNS_CHECK_EQ(engine->activeZoneCount(), 5ULL);
    engine->checkInvariants();

    engine->sync();
    engine.reset();

    auto recovered = reopenEngine(geometry, data, metadata);
    ZNS_CHECK_EQ(recovered->zoneInfo(0).state,
                 zns::ZoneState::ImplicitlyOpen);
    ZNS_CHECK_EQ(recovered->zoneInfo(0).wp_sectors, 3ULL);
    ZNS_CHECK_EQ(recovered->zoneInfo(1).state, zns::ZoneState::Closed);
    ZNS_CHECK_EQ(recovered->zoneInfo(1).wp_sectors, 1ULL);
    ZNS_CHECK_EQ(recovered->zoneInfo(2).state, zns::ZoneState::Closed);
    ZNS_CHECK_EQ(recovered->zoneInfo(2).wp_sectors, 2ULL);
    ZNS_CHECK_EQ(recovered->zoneInfo(3).state,
                 zns::ZoneState::ImplicitlyOpen);
    ZNS_CHECK_EQ(recovered->zoneInfo(4).state,
                 zns::ZoneState::ImplicitlyOpen);
    ZNS_CHECK_EQ(recovered->activeZoneCount(), 5ULL);

    const uint64_t expected_lbas[] = {100, 101, 102, 103,
                                      104, 105, 200, 201};
    const uint64_t expected_tags[] = {1, 2, 3, 4, 5, 6, 7, 8};
    for (std::size_t index = 0; index < sizeof(expected_lbas) /
                                        sizeof(expected_lbas[0]);
         ++index) {
        const auto actual = recovered->readBlock(expected_lbas[index]);
        ZNS_CHECK(actual.has_value());
        ZNS_CHECK(actual.value() ==
                  testPattern(expected_lbas[index], expected_tags[index]));
    }
    recovered->checkInvariants();
}

}  // namespace zns_test
