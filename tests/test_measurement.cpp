#include "spdmv_test.hpp"

#include "spdmv/spdmv.hpp"

using namespace spdmv;

SPDMV_TEST(measurement_block_walk_happy_path) {
    Bytes record;
    Bytes v1(16, 0x11);
    Bytes v2(100, 0x22);
    appendBytes(record, buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 0,
                                             v1.data(), v1.size()));
    appendBytes(record, buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 7,
                                             v2.data(), v2.size()));

    std::vector<MeasurementBlock> blocks;
    CHECK_STATUS_OK(walkMeasurementBlocks(record, blocks));
    CHECK_EQ(blocks.size(), 2u);
    CHECK_EQ(blocks[0].measurementIndex, 0);
    CHECK_EQ(blocks[0].measurementValueSize, 16u);
    CHECK_EQ(blocks[0].measurementValue, v1);
    CHECK_EQ(blocks[1].measurementIndex, 7);
    CHECK_EQ(blocks[1].measurementValueSize, 100u);
    CHECK_EQ(blocks[1].measurementValue, v2);
}

SPDMV_TEST(measurement_block_value_size_overflow_rejected) {
    // One block header declares a DMTFSpecMeasurementValueSize far larger
    // than the remaining record bytes -- the core length-overflow attack.
    Bytes record;
    appendByte(record, DMTF_MEASUREMENT_SPECIFICATION);
    appendByte(record, 3);  // measurement index
    appendLe24(record, 0x001000u);  // declared 4096-byte value
    appendBytes(record, Bytes(8, 0xAA));  // only 8 bytes present

    std::vector<MeasurementBlock> blocks;
    Status st = walkMeasurementBlocks(record, blocks);
    CHECK_ERROR_CODE(st, MeasurementBlockOverflow);
    CHECK_TRUE(st.message.find("DMTFSpecMeasurementValueSize") !=
                std::string::npos);

    // The same overflow through the full MEASUREMENTS parser.
    Bytes msg = buildMeasurementsResponse(SPDM_VER_1_2, 1, record, {});
    MeasurementsResponse parsed;
    CHECK_ERROR_CODE(parseMeasurementsResponse(msg, 0, parsed),
                     MeasurementBlockOverflow);
}

SPDMV_TEST(measurement_block_header_truncated_rejected) {
    Bytes record = {DMTF_MEASUREMENT_SPECIFICATION, 1, 0x01, 0x00};  // 4 bytes
    std::vector<MeasurementBlock> blocks;
    CHECK_ERROR_CODE(walkMeasurementBlocks(record, blocks),
                     MeasurementBlockOverflow);
}

SPDMV_TEST(measurement_block_unknown_spec_rejected) {
    Bytes record;
    appendByte(record, 0x02);  // non-DMTF specification
    appendByte(record, 1);
    appendLe24(record, 1);
    appendByte(record, 0x01);
    std::vector<MeasurementBlock> blocks;
    CHECK_ERROR_CODE(walkMeasurementBlocks(record, blocks), BadHeader);
}

SPDMV_TEST(measurement_number_of_blocks_mismatch_rejected) {
    Bytes record = buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 1,
                                         Bytes(4, 0x01).data(), 4);
    // Header claims 3 blocks but the record contains exactly one.
    Bytes msg = buildMeasurementsResponse(SPDM_VER_1_2, 3, record, {});
    MeasurementsResponse parsed;
    CHECK_ERROR_CODE(parseMeasurementsResponse(msg, 0, parsed),
                     MeasurementRecordMismatch);
}

SPDMV_TEST(measurement_record_length_mismatch_rejected) {
    Bytes record = buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 1,
                                         Bytes(4, 0x01).data(), 4);
    Bytes msg = buildMeasurementsResponse(SPDM_VER_1_2, 1, record, {});
    // Corrupt the 24-bit MeasurementRecordLength to a larger value.
    leWrite24(msg.data() + MEAS_OFFSET_RECORD_LENGTH, record.size() + 4);
    MeasurementsResponse parsed;
    CHECK_ERROR_CODE(parseMeasurementsResponse(msg, 0, parsed),
                     LengthMismatch);
}

SPDMV_TEST(measurement_signature_domain_exact_strip) {
    Bytes record = buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION, 0,
                                         Bytes(32, 0x09).data(), 32);
    Bytes signature(96, 0x55);
    Bytes msg = buildMeasurementsResponse(SPDM_VER_1_2, 1, record, signature);

    MeasurementsResponse parsed;
    CHECK_STATUS_OK(parseMeasurementsResponse(msg, 96, parsed));
    CHECK_EQ(parsed.signature.size(), 96u);
    CHECK_EQ(parsed.signature[0], 0x55);
    // The signed body is everything except the final 96 signature bytes.
    CHECK_EQ(msg.size() - parsed.signature.size(),
             MEAS_MSG_PREFIX_SIZE + record.size());
    // Any one flipped signature byte is still parsed (verification is the
    // caller's job); the transcript/signature callback catches it in the
    // handshake tests.
    Bytes tampered = msg;
    tampered.back() ^= 0x01;
    MeasurementsResponse tamperedParsed;
    CHECK_STATUS_OK(parseMeasurementsResponse(tampered, 96, tamperedParsed));
    CHECK_FALSE(constantTimeEqual(tamperedParsed.signature.data(),
                                 parsed.signature.data(), 96));
}
