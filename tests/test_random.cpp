#include "test_helpers.hpp"
#include "test_suites.hpp"

#include <random>

namespace zns_test {

namespace {

void runRandomSequence(uint64_t seed, uint32_t operation_count) {
    const zns::Geometry geometry = testGeometry(8, 64, 3, 8, 4096);
    auto data = makeDataDevice(geometry);
    auto metadata = makeMetadataDevice(geometry);
    auto engine = createEngine(geometry, data, metadata);

    ReferenceKeyValueModel reference;
    std::mt19937_64 rng(seed);

    for (uint32_t operation = 1; operation <= operation_count; ++operation) {
        const uint64_t lba = rng() % 64U;
        const std::vector<uint8_t> payload =
            testPattern(lba, seed + static_cast<uint64_t>(operation));

        engine->writeBlock(lba, payload);
        reference.write(lba, payload);

        const auto immediate = engine->readBlock(lba);
        ZNS_CHECK(immediate.has_value());
        ZNS_CHECK(immediate.value() == payload);

        if ((rng() % 4U) == 0U && reference.size() != 0U) {
            std::vector<uint64_t> keys;
            keys.reserve(reference.size());
            for (const auto& pair : reference.snapshot()) {
                keys.push_back(pair.first);
            }
            const uint64_t deleted_lba = keys[rng() % keys.size()];
            ZNS_CHECK(engine->eraseBlock(deleted_lba));
            ZNS_CHECK(reference.erase(deleted_lba));
            ZNS_CHECK(!engine->readBlock(deleted_lba).has_value());
        }

        if (operation % 50U == 0U) {
            const uint32_t zone_id = static_cast<uint32_t>(rng() % 8U);
            std::vector<uint64_t> mapped_lbas;
            for (const zns::MappingEntry& mapping : engine->mappingInfos()) {
                if (mapping.location.zone_id == zone_id) {
                    mapped_lbas.push_back(mapping.lba);
                }
            }
            for (uint64_t mapped_lba : mapped_lbas) {
                reference.erase(mapped_lba);
            }
            engine->resetZone(zone_id, true);
            engine->checkInvariants();
        }

        if (operation % 100U == 0U) {
            engine->sync();
            engine->checkInvariants();
        }
    }

    engine->sync();
    engine->checkInvariants();

    for (uint64_t lba = 0; lba < 64U; ++lba) {
        const auto expected = reference.read(lba);
        const auto actual = engine->readBlock(lba);
        if (expected.has_value()) {
            ZNS_CHECK(actual.has_value());
            ZNS_CHECK(actual.value() == expected.value());
        } else {
            ZNS_CHECK(!actual.has_value());
        }
    }

    engine.reset();
    auto recovered = reopenEngine(geometry, data, metadata);
    recovered->checkInvariants();

    ZNS_CHECK_EQ(recovered->mappingCount(), reference.size());
    for (uint64_t lba = 0; lba < 64U; ++lba) {
        const auto expected = reference.read(lba);
        const auto actual = recovered->readBlock(lba);
        if (expected.has_value()) {
            ZNS_CHECK(actual.has_value());
            ZNS_CHECK(actual.value() == expected.value());
        } else {
            ZNS_CHECK(!actual.has_value());
        }
    }
}

}  // namespace

void runRandomEquivalenceTests() {
    runRandomSequence(20261202ULL, 500);
    runRandomSequence(0x123456789ABCDEF0ULL, 350);
    runRandomSequence(987654321ULL, 250);
}

}  // namespace zns_test
