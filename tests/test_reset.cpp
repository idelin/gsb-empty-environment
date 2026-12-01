#include "test_helpers.hpp"
#include "test_suites.hpp"

namespace zns_test {

void runResetReclaimTests() {
    {
        const zns::Geometry geometry = testGeometry(2, 4, 2, 2, 128);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        for (uint64_t lba = 10; lba < 14; ++lba) {
            engine->writeToZone(0, lba, testPattern(lba, lba));
        }
        ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Full);
        ZNS_CHECK_EQ(engine->zoneInfo(0).wp_sectors, 4ULL);
        ZNS_CHECK_EQ(data->writeCallCount(), 4ULL);
        ZNS_CHECK_THROWS_CODE(
            engine->writeToZone(0, 99, testPattern(99, 1)), ZoneFull);
        ZNS_CHECK_EQ(engine->zoneInfo(0).wp_sectors, 4ULL);
        ZNS_CHECK_EQ(data->writeCallCount(), 4ULL);
        ZNS_CHECK_THROWS_CODE(engine->resetZone(0), ZoneHasValidData);

        for (uint64_t lba = 10; lba < 14; ++lba) {
            ZNS_CHECK(engine->eraseBlock(lba));
        }
        ZNS_CHECK_EQ(engine->zoneInfo(0).valid_blocks, 0U);
        engine->resetZone(0);
        ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Empty);
        ZNS_CHECK_EQ(engine->zoneInfo(0).wp_sectors, 0ULL);
        ZNS_CHECK_EQ(engine->zoneInfo(0).reset_count, 1ULL);
        engine->sync();
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        ZNS_CHECK_EQ(recovered->zoneInfo(0).state, zns::ZoneState::Empty);
        ZNS_CHECK_EQ(recovered->zoneInfo(0).wp_sectors, 0ULL);
        ZNS_CHECK_EQ(recovered->mappingCount(), 0ULL);

        const std::vector<uint8_t> reused = testPattern(20, 2);
        recovered->writeToZone(0, 20, reused);
        ZNS_CHECK_EQ(recovered->mappingInfo(20)->location.sector, 0U);
        recovered->sync();
        recovered.reset();

        auto recovered_again = reopenEngine(geometry, data, metadata);
        const auto read_back = recovered_again->readBlock(20);
        ZNS_CHECK(read_back.has_value());
        ZNS_CHECK(read_back.value() == reused);
        ZNS_CHECK_EQ(recovered_again->zoneInfo(0).wp_sectors, 1ULL);
        recovered_again->checkInvariants();
    }

    {
        const zns::Geometry geometry = testGeometry(3, 4, 2, 2, 128);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        engine->writeToZone(1, 50, testPattern(50, 1));
        engine->writeToZone(1, 51, testPattern(51, 2));
        ZNS_CHECK_EQ(engine->zoneInfo(1).wp_sectors, 2ULL);
        engine->resetZone(1, true);
        ZNS_CHECK_EQ(engine->zoneInfo(1).state, zns::ZoneState::Empty);
        ZNS_CHECK(!engine->mappingInfo(50).has_value());
        ZNS_CHECK(!engine->mappingInfo(51).has_value());

        engine->writeToZone(1, 52, testPattern(52, 3));
        ZNS_CHECK_EQ(engine->mappingInfo(52)->location.zone_id, 1U);
        ZNS_CHECK_EQ(engine->mappingInfo(52)->location.sector, 0U);
        engine->sync();
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        ZNS_CHECK(!recovered->readBlock(50).has_value());
        ZNS_CHECK(!recovered->readBlock(51).has_value());
        const auto value = recovered->readBlock(52);
        ZNS_CHECK(value.has_value());
        ZNS_CHECK(value.value() == testPattern(52, 3));
        ZNS_CHECK_EQ(recovered->zoneInfo(1).wp_sectors, 1ULL);
        recovered->checkInvariants();
    }

    {
        zns::Geometry geometry = testGeometry(2, 16, 2, 2, 128);
        geometry.block_size = 4096;
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);
        const std::vector<uint8_t> large_block = testPattern(1, 1, 4096);

        engine->writeToZone(0, 1, large_block);
        ZNS_CHECK_EQ(engine->zoneInfo(0).wp_sectors, 8ULL);
        ZNS_CHECK_EQ(engine->mappingInfo(1)->location.sector, 0U);
        ZNS_CHECK_EQ(engine->mappingInfo(1)->location.block_sectors, 8U);

        engine->writeToZone(0, 2, testPattern(2, 2, 4096));
        ZNS_CHECK_EQ(engine->zoneInfo(0).wp_sectors, 16ULL);
        ZNS_CHECK_EQ(engine->zoneInfo(0).state, zns::ZoneState::Full);
        ZNS_CHECK_THROWS_CODE(
            engine->writeToZone(0, 3, testPattern(3, 3, 4096)), ZoneFull);
        engine->checkInvariants();
    }
}

}  // namespace zns_test
