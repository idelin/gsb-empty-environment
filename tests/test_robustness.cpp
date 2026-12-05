#include "fixture_builder.hpp"
#include "minitest.hpp"

#include "crc32.hpp"
#include "szguard/sevenzip_guard.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

using namespace fix;
using szguard::IssueCode;
using szguard::Report;
using szguard::scanSpan;
using szguard::detail::crc32;

TEST_CASE(crc_blocks_all_defined_are_skipped) {
    const std::vector<uint8_t> payload =
        simplePayload("crc-block-payload-bytes");
    const uint32_t payloadCrc =
        crc32(payload.data(), payload.size());

    FolderSpec folder;
    folder.coders = {CoderSpec{{0x00}}};
    folder.unpackSizes = {payload.size()};

    const std::vector<uint8_t> pack =
        buildPackInfo(0, {payload.size()}, true, {payloadCrc});
    const std::vector<uint8_t> unpack =
        buildUnpackInfo({folder}, {payloadCrc});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    const std::vector<uint8_t> header = buildHeader(sequence);

    Archive archive;
    archive.addRegion(payload);
    BuiltArchive built = archive.finalize(header);
    Report report = scanBuilt(built);
    if (!report.accepted) {
        for (const auto& issue : report.issues) {
            std::printf("    unexpected [%s] %s\n",
                        szguard::issueCodeName(issue.code),
                        issue.message.c_str());
        }
    }
    CHECK_TRUE(report.accepted);
}

TEST_CASE(crc_sparse_bit_vector_is_skipped) {
    Writer writer;
    writer.u8(0x06);  // kPackInfo
    writer.number(0);  // PackPos
    writer.number(3);  // NumPackStreams
    writer.u8(0x09);   // kSize
    writer.number(1);
    writer.number(2);
    writer.number(3);
    const std::vector<uint8_t> crcBlock = buildSparseCrcBlock(
        {0x11111111u, 0x22222222u, 0x33333333u}, {true, false, true});
    writer.bytes(crcBlock);
    writer.u8(0x00);  // End of PackInfo
    const std::vector<uint8_t> pack = writer.take();

    Archive archive;
    archive.addRegion(std::vector<uint8_t>(6, 0xAA));
    const std::vector<uint8_t> sequence = buildSequence({pack});
    const std::vector<uint8_t> header = buildHeader(sequence);
    BuiltArchive built = archive.finalize(header);

    Report report = scanBuilt(built);
    CHECK_FALSE(report.hasError(IssueCode::MetadataTruncated));
    CHECK_FALSE(report.hasError(IssueCode::UnknownProperty));
    CHECK_TRUE(report.accepted);
}

TEST_CASE(fuzz_random_and_mutated_inputs_never_crash) {
    uint64_t state = 0x123456789ABCDEF0ULL;
    auto nextRandom = [&]() -> uint32_t {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<uint32_t>(state >> 32);
    };

    const BuiltArchive benign =
        buildStoreArchive(simplePayload("fuzz-seed-payload"));
    static const uint8_t magic[6] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C};

    for (int iteration = 0; iteration < 3000; ++iteration) {
        std::vector<uint8_t> buffer;
        const int mode = iteration % 3;
        if (mode == 0) {
            const size_t length = nextRandom() % 400;
            buffer.resize(length);
            for (uint8_t& byte : buffer) byte = static_cast<uint8_t>(nextRandom());
        } else if (mode == 1) {
            buffer = benign.bytes;
            const int mutations = 1 + static_cast<int>(nextRandom() % 8);
            for (int mutation = 0; mutation < mutations; ++mutation) {
                const size_t position = nextRandom() % buffer.size();
                buffer[position] ^= static_cast<uint8_t>(nextRandom() & 0xFFu);
            }
        } else {
            buffer.resize(32 + (nextRandom() % 200));
            for (uint8_t& byte : buffer) byte = static_cast<uint8_t>(nextRandom());
            std::memcpy(buffer.data(), magic, sizeof(magic));
            buffer[6] = 0;
            buffer[7] = static_cast<uint8_t>(2 + (nextRandom() % 3));
        }

        // Must return a well-formed report for every input.
        Report report = scanSpan(buffer);
        (void)report;
    }
    CHECK_TRUE(true);
}
