#include <cstdint>
#include <vector>

#include "evtx/evtx.h"
#include "evtx_test_builder.h"
#include "evtx_test_framework.h"

namespace evtxtest {

namespace {

EvtxRecordSpec makeRecord(std::uint64_t id,
                          const std::vector<std::uint8_t>& payload) {
    EvtxRecordSpec spec;
    spec.eventRecordId = id;
    spec.writtenTime = 132000000000000000ULL + id;
    spec.payload = payload;
    return spec;
}

EvtxChunkBuilder makeChunkWithRecords(
    const std::vector<EvtxRecordSpec>& records) {
    EvtxChunkBuilder chunk;
    chunk.records = records;
    return chunk;
}

EvtxFileBuilder makeFileWithChunks(const std::vector<EvtxChunkBuilder>& chunks) {
    EvtxFileBuilder file;
    file.chunks = chunks;
    file.nextRecordIdentifier =
        static_cast<std::uint64_t>(chunks.size()) * 2U + 1U;
    return file;
}

std::vector<std::uint8_t> buildValidTwoChunkFile() {
    EvtxFileBuilder file;
    for (std::uint64_t chunkIndex = 0; chunkIndex < 2U; ++chunkIndex) {
        EvtxChunkBuilder chunk;
        chunk.records.push_back(
            makeRecord(chunkIndex * 2U + 1U, buildSimpleFragment(u"Event", u"login")));
        chunk.records.push_back(
            makeRecord(chunkIndex * 2U + 2U, buildEmptyElementFragment(u"Audit")));
        file.chunks.push_back(chunk);
    }
    file.nextRecordIdentifier = 5;
    return file.build();
}

void putU32At(std::vector<std::uint8_t>& out, std::size_t offset,
              std::uint32_t value) {
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        out[offset + shift / 8U] =
            static_cast<std::uint8_t>((value >> shift) & 0xFFU);
    }
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value);
void appendFragmentHeader(std::vector<std::uint8_t>& out);
std::vector<std::uint8_t> buildTemplateRecordPayload(
    std::uint32_t bodyOffset,
    const std::vector<std::uint8_t>& substitutionValue);
std::vector<std::uint8_t> buildTemplateBody(
    const std::vector<std::uint8_t>& innerBytes,
    std::uint32_t descriptorCount,
    const std::vector<std::uint8_t>* substitutionValue = nullptr);
std::vector<std::uint8_t> buildRawSingleRecordFile(
    const std::vector<std::uint8_t>& payload,
    const std::vector<std::uint8_t>& extraBytesAfterRecord);

}  // namespace

EVTX_TEST(element_nesting_depth_bomb_is_blocked) {
    const std::vector<std::uint8_t> payload = buildNestedFragment(33);
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlDepthExceeded));
}

EVTX_TEST(element_nesting_at_limit_is_accepted) {
    const std::vector<std::uint8_t> payload = buildNestedFragment(32);
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::Ok));
}

EVTX_TEST(custom_depth_limit_is_enforced) {
    const std::vector<std::uint8_t> payload = buildNestedFragment(8);
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    evtx::EvtxParseOptions options;
    options.maxNestingDepth = 4;
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size(), options);
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlDepthExceeded));
}

EVTX_TEST(valid_template_instance_is_parsed) {
    std::vector<std::uint8_t> inner;
    inner.push_back(0x01);
    auto innerName = buildNameString(u"Data");
    inner.insert(inner.end(), innerName.begin(), innerName.end());
    inner.push_back(0x02);
    inner.push_back(0x0D);
    inner.push_back(0x00);
    inner.push_back(0x00);
    inner.push_back(0x04);
    inner.push_back(0x00);

    std::vector<std::uint8_t> placeholder =
        buildTemplateRecordPayload(0, buildNameString(u"value"));
    const std::uint32_t bodyOffset =
        static_cast<std::uint32_t>(512 + 24 + 4 + placeholder.size());
    const std::vector<std::uint8_t> payload =
        buildTemplateRecordPayload(bodyOffset, buildNameString(u"value"));
    const std::vector<std::uint8_t> substitutionValue =
        buildNameString(u"value");
    const std::vector<std::uint8_t> body =
        buildTemplateBody(inner, 1, &substitutionValue);
    const std::vector<std::uint8_t> bytes =
        buildRawSingleRecordFile(payload, body);

    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::Ok));
}

EVTX_TEST(self_referencing_template_is_blocked) {
    std::vector<std::uint8_t> inner;
    inner.push_back(0x0C);
    inner.push_back(0x01);
    appendU32(inner, 1);
    appendU32(inner, 0);
    inner.push_back(0x00);

    std::vector<std::uint8_t> placeholder =
        buildTemplateRecordPayload(0, buildNameString(u"value"));
    const std::uint32_t bodyOffset =
        static_cast<std::uint32_t>(512 + 24 + 4 + placeholder.size());
    const std::vector<std::uint8_t> payload =
        buildTemplateRecordPayload(bodyOffset, buildNameString(u"value"));
    const std::vector<std::uint8_t> substitutionValue =
        buildNameString(u"value");
    std::vector<std::uint8_t> body =
        buildTemplateBody(inner, 1, &substitutionValue);
    const std::size_t innerOffsetPatch = 5 + 1 + 1 + 4;
    appendU32(body, 0);
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        body[innerOffsetPatch + shift / 8U] =
            static_cast<std::uint8_t>((bodyOffset >> shift) & 0xFFU);
    }

    const std::vector<std::uint8_t> bytes =
        buildRawSingleRecordFile(payload, body);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlTemplateCycle));
}

EVTX_TEST(mutual_template_cycle_is_blocked) {
    std::vector<std::uint8_t> placeholder =
        buildTemplateRecordPayload(0, buildNameString(u"value"));
    const std::uint32_t bodyAOffset =
        static_cast<std::uint32_t>(512 + 24 + 4 + placeholder.size());

    std::vector<std::uint8_t> innerA;
    innerA.push_back(0x0C);
    innerA.push_back(0x01);
    appendU32(innerA, 2);
    appendU32(innerA, 0);
    innerA.push_back(0x00);

    const std::vector<std::uint8_t> substitutionValue =
        buildNameString(u"value");
    std::vector<std::uint8_t> bodyA =
        buildTemplateBody(innerA, 1, &substitutionValue);

    const std::uint32_t bodyBOffset =
        bodyAOffset + static_cast<std::uint32_t>(bodyA.size());

    const std::size_t innerAOffsetPatch = 5 + 1 + 1 + 4;
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        bodyA[innerAOffsetPatch + shift / 8U] =
            static_cast<std::uint8_t>((bodyBOffset >> shift) & 0xFFU);
    }

    std::vector<std::uint8_t> innerACycle;
    innerACycle.push_back(0x0C);
    innerACycle.push_back(0x01);
    appendU32(innerACycle, 2);
    appendU32(innerACycle, bodyAOffset);
    innerACycle.push_back(0x00);
    std::vector<std::uint8_t> bodyB =
        buildTemplateBody(innerACycle, 0);

    const std::vector<std::uint8_t> payload =
        buildTemplateRecordPayload(bodyAOffset, buildNameString(u"value"));
    std::vector<std::uint8_t> extra = bodyA;
    extra.insert(extra.end(), bodyB.begin(), bodyB.end());
    const std::vector<std::uint8_t> bytes =
        buildRawSingleRecordFile(payload, extra);

    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlTemplateCycle));
}

EVTX_TEST(template_offset_outside_chunk_is_blocked) {
    const std::vector<std::uint8_t> payload = buildTemplateRecordPayload(
        70000U, buildNameString(u"value"));
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlTemplateOutOfBounds));
}

EVTX_TEST(template_depth_chain_is_blocked) {
    std::vector<std::uint8_t> placeholder =
        buildTemplateRecordPayload(0, buildNameString(u"value"));
    const std::uint32_t firstBodyOffset =
        static_cast<std::uint32_t>(512 + 24 + 4 + placeholder.size());

    std::vector<std::uint8_t> extra;
    std::uint32_t bodyOffset = firstBodyOffset;
    constexpr unsigned kChainLength = 40U;
    constexpr std::uint32_t kBodySlot = 32U;
    for (unsigned index = 0; index < kChainLength; ++index) {
        std::vector<std::uint8_t> inner;
        if (index + 1U < kChainLength) {
            inner.push_back(0x0C);
            inner.push_back(0x01);
            appendU32(inner, index + 2U);
            const std::uint32_t nextOffset = bodyOffset + kBodySlot;
            appendU32(inner, nextOffset);
            inner.push_back(0x00);
        } else {
            inner.push_back(0x00);
        }
        std::vector<std::uint8_t> body =
            buildTemplateBody(inner, 0);
        body.resize(kBodySlot, 0);
        extra.insert(extra.end(), body.begin(), body.end());
        bodyOffset += kBodySlot;
    }

    const std::vector<std::uint8_t> payload = buildTemplateRecordPayload(
        firstBodyOffset, buildNameString(u"value"));
    const std::vector<std::uint8_t> bytes =
        buildRawSingleRecordFile(payload, extra);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlDepthExceeded));
}

EVTX_TEST(utf16_name_running_past_record_is_blocked) {
    std::vector<std::uint8_t> payload;
    appendFragmentHeader(payload);
    payload.push_back(0x01);
    payload.push_back(0xFF);
    payload.push_back(0x7F);
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlMalformed));
}

EVTX_TEST(unknown_binxml_token_is_rejected) {
    std::vector<std::uint8_t> payload;
    appendFragmentHeader(payload);
    payload.push_back(0x77);
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BinXmlUnknownToken));
}

EVTX_TEST(unclosed_element_is_rejected) {
    std::vector<std::uint8_t> payload;
    appendFragmentHeader(payload);
    payload.push_back(0x01);
    auto name = buildNameString(u"Event");
    payload.insert(payload.end(), name.begin(), name.end());
    payload.push_back(0x02);
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, payload)})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK(static_cast<int>(result.error) ==
                   static_cast<int>(evtx::EvtxError::BinXmlUnbalanced) ||
               static_cast<int>(result.error) ==
                   static_cast<int>(evtx::EvtxError::BinXmlMalformed));
}

EVTX_TEST(valid_file_passes_all_checks) {
    const std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::Ok));
    EVTX_CHECK_EQ(result.fileHeader.numberOfChunks, 2U);
    EVTX_CHECK_EQ(result.fileHeader.majorVersion, 3U);
    EVTX_CHECK_EQ(result.fileHeader.minorVersion, 1U);
    EVTX_CHECK_EQ(result.fileHeader.headerBlockSize, 4096U);
    EVTX_CHECK_EQ(result.chunks.size(), 2U);
    EVTX_CHECK_EQ(result.chunks[0].records.size(), 2U);
    EVTX_CHECK_EQ(result.chunks[1].records.size(), 2U);
    EVTX_CHECK_EQ(result.chunks[0].records[0].eventRecordId, 1U);
    EVTX_CHECK_EQ(result.chunks[1].records[1].eventRecordId, 4U);
    EVTX_CHECK_EQ(result.chunks[0].freeSpaceOffset,
                  512U + result.chunks[0].records[0].size +
                      result.chunks[0].records[1].size);
}

EVTX_TEST(flags_dirty_and_full_are_decoded) {
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, buildSimpleFragment(u"E", u"v"))})});
    file.flags = evtx::kFlagDirty | evtx::kFlagFull;
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::Ok));
    EVTX_CHECK(result.fileHeader.dirty);
    EVTX_CHECK(result.fileHeader.full);
}

EVTX_TEST(crc32_matches_known_ieee_check_vector) {
    const std::uint8_t input[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    const std::uint32_t checksum =
        evtx::crc32Ieee(input, sizeof(input)) ^ 0xFFFFFFFFU;
    EVTX_CHECK_EQ(checksum, 0xCBF43926U);
}

EVTX_TEST(file_header_single_byte_tamper_is_detected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    flipByte(bytes, 60);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::FileChecksumMismatch));
}

EVTX_TEST(forged_file_checksum_is_still_rejected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    flipByte(bytes, 100);
    const std::uint32_t forged =
        evtx::crc32Ieee(bytes.data(), 120) ^ 0xFFFFFFFFU;
    putU32At(bytes, 124, forged);
    flipByte(bytes, evtx::kFileHeaderSize);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BadChunkSignature));
}

EVTX_TEST(truncated_file_is_rejected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    truncateTo(bytes, bytes.size() - 1);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::SizeMismatch));
}

EVTX_TEST(chunk_count_tamper_triggers_header_checksum_failure) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    putU32At(bytes, 42, 0xFFFFFFFFU);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK(static_cast<int>(result.error) !=
               static_cast<int>(evtx::EvtxError::Ok));
}

EVTX_TEST(declared_chunk_count_greater_than_file_is_rejected) {
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, buildSimpleFragment(u"E", u"v"))})});
    file.numberOfChunksOverride = 2;
    std::vector<std::uint8_t> bytes = file.build();
    bytes.resize(bytes.size() + evtx::kChunkSize, 0);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::SizeMismatch));
}

EVTX_TEST(bad_file_signature_is_rejected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    bytes[0] = 'X';
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BadFileSignature));
}

EVTX_TEST(unsupported_version_is_rejected) {
    EvtxFileBuilder file = makeFileWithChunks(
        {makeChunkWithRecords({makeRecord(1, buildSimpleFragment(u"E", u"v"))})});
    std::vector<std::uint8_t> bytes = file.build();
    bytes[38] = 4;
    const std::uint32_t checksum =
        evtx::crc32Ieee(bytes.data(), 120) ^ 0xFFFFFFFFU;
    putU32At(bytes, 124, checksum);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::UnsupportedVersion));
}

EVTX_TEST(chunk_header_single_byte_tamper_is_detected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    const std::size_t offset = evtx::kFileHeaderSize + 88;
    flipByte(bytes, offset);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::ChunkChecksumMismatch));
    EVTX_CHECK_EQ(result.errorChunkIndex, 0U);
}

EVTX_TEST(bad_chunk_signature_is_detected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    bytes[evtx::kFileHeaderSize] = 'X';
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BadChunkSignature));
}

EVTX_TEST(event_region_single_byte_tamper_is_detected) {
    std::vector<std::uint8_t> bytes = buildValidTwoChunkFile();
    const std::size_t offset = evtx::kFileHeaderSize + 520;
    flipByte(bytes, offset);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::EventRecordsChecksumMismatch));
}

EVTX_TEST(forged_event_region_checksum_still_fails_structure) {
    EvtxChunkBuilder chunk;
    chunk.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"login")));
    EvtxFileBuilder file = makeFileWithChunks({chunk});
    std::vector<std::uint8_t> bytes = file.build();
    const std::size_t chunkBase = evtx::kFileHeaderSize;
    flipByte(bytes, chunkBase + 600);
    const std::uint32_t forgedEventCrc =
        evtx::crc32Ieee(bytes.data() + chunkBase + 512,
                        static_cast<std::size_t>(
                            evtx::kChunkSize - 512)) ^
        0xFFFFFFFFU;
    putU32At(bytes, chunkBase + 120, forgedEventCrc);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK(static_cast<int>(result.error) !=
               static_cast<int>(evtx::EvtxError::Ok));
}

EVTX_TEST(trailing_size_mismatch_is_detected) {
    EvtxRecordSpec record =
        makeRecord(1, buildSimpleFragment(u"Event", u"login"));
    record.trailingSizeOverride = 999;
    EvtxFileBuilder file =
        makeFileWithChunks({makeChunkWithRecords({record})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::TrailingSizeMismatch));
}

EVTX_TEST(record_size_below_minimum_is_detected) {
    EvtxRecordSpec record =
        makeRecord(1, buildSimpleFragment(u"Event", u"login"));
    record.sizeOverride = 24;
    EvtxFileBuilder file =
        makeFileWithChunks({makeChunkWithRecords({record})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::RecordSizeTooSmall));
}

EVTX_TEST(bad_record_magic_is_detected) {
    const std::vector<std::uint8_t> payload =
        buildSimpleFragment(u"E", u"v");
    std::vector<std::uint8_t> bytes =
        buildRawSingleRecordFile(payload, {});
    const std::size_t chunkBase = evtx::kFileHeaderSize;
    putU32At(bytes, chunkBase + 512U, 0xDEADBEEFU);
    const std::uint32_t freeSpace =
        evtx::kChunkCommonStringOffset +
        static_cast<std::uint32_t>(24U + payload.size() + 4U);
    const std::uint32_t forgedEventCrc =
        evtx::crc32Ieee(bytes.data() + chunkBase + 512,
                        static_cast<std::size_t>(freeSpace) - 512U) ^
        0xFFFFFFFFU;
    putU32At(bytes, chunkBase + 120U, forgedEventCrc);
    std::uint32_t headerCrc = 0xFFFFFFFFU;
    headerCrc = evtx::crc32Ieee(bytes.data() + chunkBase, 120, headerCrc);
    headerCrc = evtx::crc32Ieee(bytes.data() + chunkBase + 128, 384,
                                headerCrc);
    putU32At(bytes, chunkBase + 124U, headerCrc ^ 0xFFFFFFFFU);
    std::uint64_t zeroId = 0;
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        bytes[chunkBase + 8U + shift / 8U] =
            static_cast<std::uint8_t>((zeroId >> shift) & 0xFFU);
        bytes[chunkBase + 16U + shift / 8U] =
            static_cast<std::uint8_t>((zeroId >> shift) & 0xFFU);
        bytes[chunkBase + 24U + shift / 8U] =
            static_cast<std::uint8_t>((zeroId >> shift) & 0xFFU);
        bytes[chunkBase + 32U + shift / 8U] =
            static_cast<std::uint8_t>((zeroId >> shift) & 0xFFU);
    }
    headerCrc = 0xFFFFFFFFU;
    headerCrc = evtx::crc32Ieee(bytes.data() + chunkBase, 120, headerCrc);
    headerCrc = evtx::crc32Ieee(bytes.data() + chunkBase + 128, 384,
                                headerCrc);
    putU32At(bytes, chunkBase + 124U, headerCrc ^ 0xFFFFFFFFU);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BadRecordMagic));
}

EVTX_TEST(declared_record_size_extending_region_is_detected) {
    EvtxRecordSpec record =
        makeRecord(1, buildSimpleFragment(u"Event", u"login"));
    record.sizeOverride = 65536;
    record.trailingSizeOverride = 65536;
    EvtxFileBuilder file =
        makeFileWithChunks({makeChunkWithRecords({record})});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::RecordOutOfRange));
}

EVTX_TEST(record_id_decrease_within_chunk_is_detected) {
    EvtxChunkBuilder chunk;
    chunk.records.push_back(
        makeRecord(2, buildSimpleFragment(u"Event", u"a")));
    chunk.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"b")));
    EvtxFileBuilder file = makeFileWithChunks({chunk});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::RecordIdNotStrictlyIncreasing));
}

EVTX_TEST(record_id_gap_is_detected) {
    EvtxChunkBuilder chunk;
    chunk.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"a")));
    chunk.records.push_back(
        makeRecord(5, buildSimpleFragment(u"Event", u"b")));
    EvtxFileBuilder file = makeFileWithChunks({chunk});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::RecordIdJump));
}

EVTX_TEST(cross_chunk_record_id_gap_is_detected) {
    EvtxChunkBuilder first;
    first.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"a")));
    EvtxChunkBuilder second;
    second.records.push_back(
        makeRecord(7, buildSimpleFragment(u"Event", u"b")));
    EvtxFileBuilder file = makeFileWithChunks({first, second});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::RecordIdJump));
    EVTX_CHECK_EQ(result.errorChunkIndex, 1U);
}

EVTX_TEST(header_record_id_mismatch_is_detected) {
    EvtxChunkBuilder chunk;
    chunk.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"a")));
    chunk.records.push_back(
        makeRecord(2, buildSimpleFragment(u"Event", u"b")));
    chunk.overrideRecordIds = true;
    chunk.firstRecordIdOverride = 1;
    chunk.lastRecordIdOverride = 99;
    EvtxFileBuilder file = makeFileWithChunks({chunk});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::RecordIdHeaderMismatch));
}

EVTX_TEST(free_space_offset_below_512_is_detected) {
    EvtxChunkBuilder chunk;
    chunk.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"a")));
    chunk.freeSpaceOverride = 256;
    EvtxFileBuilder file = makeFileWithChunks({chunk});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BadFreeSpaceOffset));
}

EVTX_TEST(free_space_offset_above_65536_is_detected) {
    EvtxChunkBuilder chunk;
    chunk.records.push_back(
        makeRecord(1, buildSimpleFragment(u"Event", u"a")));
    chunk.freeSpaceOverride = 70000U;
    EvtxFileBuilder file = makeFileWithChunks({chunk});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::BadFreeSpaceOffset));
}

EVTX_TEST(empty_chunk_with_zero_ids_is_accepted) {
    EvtxFileBuilder file = makeFileWithChunks({EvtxChunkBuilder{}});
    const std::vector<std::uint8_t> bytes = file.build();
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::Ok));
    EVTX_CHECK_EQ(result.chunks[0].records.size(), 0U);
    EVTX_CHECK_EQ(result.chunks[0].freeSpaceOffset, 512U);
}

EVTX_TEST(null_input_is_rejected) {
    const evtx::EvtxParseResult result = evtx::parseEvtx(nullptr, 16);
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::NullInput));
}

EVTX_TEST(buffer_smaller_than_file_header_is_truncated) {
    const std::vector<std::uint8_t> bytes(64, 0);
    const evtx::EvtxParseResult result =
        evtx::parseEvtx(bytes.data(), bytes.size());
    EVTX_CHECK_EQ(static_cast<int>(result.error),
                  static_cast<int>(evtx::EvtxError::Truncated));
}

namespace {

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

void appendFragmentHeader(std::vector<std::uint8_t>& out) {
    out.push_back(0x0F);
    out.push_back(0x02);
    out.push_back(0x03);
    out.push_back(0x01);
    out.push_back(0x00);
}

std::vector<std::uint8_t> buildTemplateRecordPayload(
    std::uint32_t bodyOffset,
    const std::vector<std::uint8_t>&) {
    std::vector<std::uint8_t> payload;
    appendFragmentHeader(payload);
    payload.push_back(0x01);
    auto name = buildNameString(u"Event");
    payload.insert(payload.end(), name.begin(), name.end());
    payload.push_back(0x02);

    payload.push_back(0x0C);
    payload.push_back(0x01);
    appendU32(payload, 1);
    appendU32(payload, bodyOffset);

    payload.push_back(0x04);
    payload.push_back(0x00);
    return payload;
}

std::vector<std::uint8_t> buildTemplateBody(
    const std::vector<std::uint8_t>& innerBytes,
    std::uint32_t descriptorCount,
    const std::vector<std::uint8_t>* substitutionValue) {
    std::vector<std::uint8_t> body;
    appendFragmentHeader(body);
    body.insert(body.end(), innerBytes.begin(), innerBytes.end());
    appendU32(body, descriptorCount);
    for (std::uint32_t index = 0; index < descriptorCount; ++index) {
        body.push_back(0x10);
        body.push_back(0x00);
        body.push_back(0x01);
        body.push_back(0x00);
    }
    if (substitutionValue != nullptr) {
        body.insert(body.end(), substitutionValue->begin(),
                    substitutionValue->end());
    }
    return body;
}

std::vector<std::uint8_t> buildRecordBytes(
    std::uint64_t recordId,
    const std::vector<std::uint8_t>& payload,
    std::vector<std::uint8_t>& recordOut) {
    EvtxRecordSpec spec = makeRecord(recordId, payload);
    recordOut.clear();
    appendU32(recordOut, static_cast<std::uint32_t>(evtx::kRecordMagic));
    appendU32(recordOut,
              static_cast<std::uint32_t>(24 + payload.size() + 4));
    appendU64(recordOut, spec.eventRecordId);
    appendU64(recordOut, spec.writtenTime);
    recordOut.insert(recordOut.end(), payload.begin(), payload.end());
    appendU32(recordOut, static_cast<std::uint32_t>(24 + payload.size() + 4));
    return recordOut;
}

std::vector<std::uint8_t> buildRawSingleRecordFile(
    const std::vector<std::uint8_t>& payload,
    const std::vector<std::uint8_t>& extraBytesAfterRecord) {
    EvtxFileBuilder file;
    EvtxChunkBuilder chunk;
    file.chunks.push_back(chunk);
    std::vector<std::uint8_t> bytes = file.build();

    std::vector<std::uint8_t> record;
    buildRecordBytes(1, payload, record);
    const std::size_t recordOffset = evtx::kFileHeaderSize + 512;
    for (std::size_t index = 0; index < record.size(); ++index) {
        bytes[recordOffset + index] = record[index];
    }
    for (std::size_t index = 0; index < extraBytesAfterRecord.size(); ++index) {
        bytes[recordOffset + record.size() + index] =
            extraBytesAfterRecord[index];
    }

    const std::size_t chunkBase = evtx::kFileHeaderSize;
    const std::uint32_t freeSpace =
        static_cast<std::uint32_t>(512 + record.size() +
                                   extraBytesAfterRecord.size());
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        bytes[chunkBase + 48 + shift / 8U] =
            static_cast<std::uint8_t>((freeSpace >> shift) & 0xFFU);
    }
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
        bytes[chunkBase + 8 + shift / 8U] = 0;
        bytes[chunkBase + 16 + shift / 8U] = 0;
        bytes[chunkBase + 24 + shift / 8U] = 0;
        bytes[chunkBase + 32 + shift / 8U] = 0;
    }
    bytes[chunkBase + 8] = 1;
    bytes[chunkBase + 16] = 1;
    bytes[chunkBase + 24] = 1;
    bytes[chunkBase + 32] = 1;

    const std::uint32_t eventCrc =
        evtx::crc32Ieee(bytes.data() + chunkBase + 512,
                        static_cast<std::size_t>(freeSpace) - 512U) ^
        0xFFFFFFFFU;
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        bytes[chunkBase + 120 + shift / 8U] =
            static_cast<std::uint8_t>((eventCrc >> shift) & 0xFFU);
    }
    std::uint32_t headerCrc = 0xFFFFFFFFU;
    headerCrc = evtx::crc32Ieee(bytes.data() + chunkBase, 120, headerCrc);
    headerCrc = evtx::crc32Ieee(bytes.data() + chunkBase + 128, 384,
                                headerCrc);
    const std::uint32_t finalHeaderCrc = headerCrc ^ 0xFFFFFFFFU;
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
        bytes[chunkBase + 124 + shift / 8U] =
            static_cast<std::uint8_t>((finalHeaderCrc >> shift) & 0xFFU);
    }
    return bytes;
}

}  // namespace

}  // namespace evtxtest
