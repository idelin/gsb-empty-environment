#include "test_helpers.hpp"
#include "test_suites.hpp"

namespace zns_test {

void runTornWriteRecoveryTests() {
    {
        zns::TransactionRecord transaction;
        transaction.sequence = 17;
        zns::MappingDeltaRecord delta;
        delta.lba = 7;
        delta.deleted = false;
        delta.location = zns::PhysicalLocation{1, 2, 1};
        delta.allocation_sequence = 9;
        transaction.mappings.push_back(delta);
        zns::ZoneEventRecord event;
        event.zone_id = 1;
        event.old_state = zns::ZoneState::Empty;
        event.new_state = zns::ZoneState::ImplicitlyOpen;
        event.wp_sectors_after = 1;
        event.valid_blocks_after = 1;
        transaction.zone_events.push_back(event);

        std::vector<uint8_t> frame =
            zns::encodeTransactionFrame(transaction, 512);
        const zns::TransactionRecord decoded =
            zns::decodeTransactionFrame(frame.data(), frame.size(), 512);
        ZNS_CHECK_EQ(decoded.sequence, 17ULL);
        ZNS_CHECK_EQ(decoded.mappings.size(), 1U);
        ZNS_CHECK_EQ(decoded.zone_events.size(), 1U);

        frame[60] ^= 0x5AU;
        ZNS_CHECK(::zns_test::throwsErrorCode(
            [&] {
                (void)zns::decodeTransactionFrame(frame.data(), frame.size(),
                                                  512);
            },
            zns::ErrorCode::CorruptMetadata));

        std::vector<uint8_t> superblock =
            zns::encodeSuperblockRecord(zns::SuperblockCheckpoint{});
        superblock[10] ^= 0x01U;
        zns::SuperblockCheckpoint corrupted_checkpoint;
        ZNS_CHECK(!zns::decodeSuperblockRecord(
            superblock.data(), superblock.size(), corrupted_checkpoint));
    }

    const std::vector<uint8_t> payload0 = testPattern(0, 1);
    const std::vector<uint8_t> payload1 = testPattern(1, 2);
    const std::vector<uint8_t> payload2 = testPattern(2, 3);
    const std::vector<uint8_t> payload3 = testPattern(3, 4);

    for (std::size_t tear_prefix = 0;
         tear_prefix < zns::MetadataLog::kSuperblockRecordBytes;
         ++tear_prefix) {
        const zns::Geometry geometry = testGeometry(4, 8, 4, 4, 64);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        engine->writeToZone(0, 0, payload0);
        engine->writeToZone(1, 1, payload1);
        engine->sync();

        engine->writeToZone(2, 2, payload2);
        metadata->setTornNextWrite(tear_prefix);
        engine->sync();
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        const auto read0 = recovered->readBlock(0);
        const auto read1 = recovered->readBlock(1);
        ZNS_CHECK(read0.has_value() && read0.value() == payload0);
        ZNS_CHECK(read1.has_value() && read1.value() == payload1);
        ZNS_CHECK(!recovered->readBlock(2).has_value());
        ZNS_CHECK_EQ(recovered->zoneInfo(0).wp_sectors, 1ULL);
        ZNS_CHECK_EQ(recovered->zoneInfo(1).wp_sectors, 1ULL);
        ZNS_CHECK_EQ(recovered->zoneInfo(2).state,
                     zns::ZoneState::Empty);
        recovered->checkInvariants();

        recovered->writeToZone(3, 3, payload3);
        recovered->sync();
        recovered.reset();

        auto final_engine = reopenEngine(geometry, data, metadata);
        ZNS_CHECK(final_engine->readBlock(0).has_value());
        ZNS_CHECK(final_engine->readBlock(1).has_value());
        ZNS_CHECK(final_engine->readBlock(3).has_value());
        ZNS_CHECK(!final_engine->readBlock(2).has_value());
        ZNS_CHECK_EQ(final_engine->zoneInfo(3).wp_sectors, 1ULL);
        final_engine->checkInvariants();
    }

    for (std::size_t tear_prefix = 0; tear_prefix < 128; ++tear_prefix) {
        const zns::Geometry geometry = testGeometry(5, 8, 4, 4, 64);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        engine->writeToZone(0, 0, payload0);
        engine->writeToZone(1, 1, payload1);
        engine->sync();

        metadata->setTornNextWrite(tear_prefix);
        engine->writeToZone(2, 2, payload2);
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        ZNS_CHECK(recovered->readBlock(0).value() == payload0);
        ZNS_CHECK(recovered->readBlock(1).value() == payload1);
        ZNS_CHECK(!recovered->readBlock(2).has_value());
        ZNS_CHECK_EQ(recovered->zoneInfo(2).state,
                     zns::ZoneState::Empty);
        recovered->checkInvariants();

        recovered->writeToZone(3, 3, payload3);
        recovered->sync();
        recovered.reset();

        auto final_engine = reopenEngine(geometry, data, metadata);
        ZNS_CHECK(final_engine->readBlock(0).value() == payload0);
        ZNS_CHECK(final_engine->readBlock(1).value() == payload1);
        ZNS_CHECK(final_engine->readBlock(3).value() == payload3);
        ZNS_CHECK(!final_engine->readBlock(2).has_value());
        final_engine->checkInvariants();
    }

    {
        const zns::Geometry geometry = testGeometry(5, 8, 4, 4, 64);
        auto data = makeDataDevice(geometry);
        auto metadata = makeMetadataDevice(geometry);
        auto engine = createEngine(geometry, data, metadata);

        engine->writeToZone(0, 0, payload0);
        engine->sync();
        engine->writeToZone(1, 1, payload1);
        engine->writeToZone(2, 2, payload2);
        engine.reset();

        auto recovered = reopenEngine(geometry, data, metadata);
        ZNS_CHECK(recovered->readBlock(0).value() == payload0);
        ZNS_CHECK(!recovered->readBlock(1).has_value());
        ZNS_CHECK(!recovered->readBlock(2).has_value());
        recovered->writeToZone(3, 3, payload3);
        recovered->sync();
        recovered.reset();

        auto final_engine = reopenEngine(geometry, data, metadata);
        ZNS_CHECK(final_engine->readBlock(0).value() == payload0);
        ZNS_CHECK(final_engine->readBlock(3).value() == payload3);
        ZNS_CHECK(!final_engine->readBlock(1).has_value());
        ZNS_CHECK(!final_engine->readBlock(2).has_value());
        final_engine->checkInvariants();
    }
}

}  // namespace zns_test
