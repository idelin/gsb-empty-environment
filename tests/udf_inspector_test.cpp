#include "udf_inspector/udf_inspector.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using udfinspect::udfFindingCodeName;

namespace {

int g_failures = 0;

void checkTrue(bool condition, const char* expression, int line) {
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK failed at line " << line << ": " << expression << '\n';
    }
}

#define CHECK(condition) checkTrue((condition), #condition, __LINE__)

void expectCode(const UdfReport& report, UdfFindingCode code, const char* label) {
    if (!report.hasCode(code)) {
        ++g_failures;
        std::cerr << "Expected finding " << udfFindingCodeName(code) << " for " << label
                  << ". Report:\n"
                  << report.toText() << '\n';
    }
}

enum class Scenario {
    Valid,
    TagChecksumTamper,
    TagLocationMisplacement,
    TagCrcTamper,
    PartitionOverlap,
    SparingCycle,
    AdChainLoop,
    AdChainDepth,
    PathTraversal8,
    PathTraversal16,
    EaOffsetOutOfBounds,
    EaZeroRecord,
    CrossFileBlockOverlap,
};

class ImageBuilder {
public:
    static constexpr std::uint32_t BLOCK_SIZE = 512;
    static constexpr std::uint32_t BLOCK_COUNT = 2048;
    std::vector<std::uint8_t> image;

    ImageBuilder() : image(static_cast<std::size_t>(BLOCK_COUNT) * BLOCK_SIZE, 0) {}

    std::uint64_t blockOffset(std::uint32_t block) const {
        return static_cast<std::uint64_t>(block) * BLOCK_SIZE;
    }

    void writeU8(std::uint64_t offset, std::uint8_t value) { image[offset] = value; }

    void writeU16(std::uint64_t offset, std::uint16_t value) {
        image[offset] = static_cast<std::uint8_t>(value);
        image[offset + 1] = static_cast<std::uint8_t>(value >> 8);
    }

    void writeU32(std::uint64_t offset, std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            image[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
        }
    }

    void writeU64(std::uint64_t offset, std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            image[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
        }
    }

    void writeBytes(std::uint64_t offset, const void* data, std::size_t length) {
        std::memcpy(image.data() + offset, data, length);
    }

    void writeCs0(std::uint64_t offset, const std::string& text) {
        image[offset] = 0x08;
        writeBytes(offset + 1, text.data(), text.size());
    }

    void writeTag(std::uint64_t offset, std::uint16_t tagId, std::uint32_t location,
                  std::uint16_t crcLength, std::uint16_t serial = 1) {
        writeU16(offset, tagId);
        writeU16(offset + 2, 2);
        image[offset + 4] = 0;
        image[offset + 5] = 0;
        writeU16(offset + 6, serial);
        writeU16(offset + 8, 0);
        writeU16(offset + 10, crcLength);
        writeU32(offset + 12, location);
        std::uint16_t crc = UdfInspector::crc16Ccitt(image.data() + offset + 16, crcLength);
        writeU16(offset + 8, crc);
        image[offset + 4] = UdfInspector::descriptorTagChecksum(image.data() + offset);
    }

    void writeBlockTag(std::uint32_t block, std::uint16_t tagId,
                       std::uint16_t crcLength = static_cast<std::uint16_t>(BLOCK_SIZE - 16)) {
        writeTag(blockOffset(block), tagId, block, crcLength);
    }
};

std::uint32_t relativeToPartitionZero(std::uint32_t absoluteBlock) {
    return absoluteBlock - 512U;
}

void writeAnchor(ImageBuilder& builder, std::uint32_t anchorBlock) {
    std::uint64_t offset = builder.blockOffset(anchorBlock);
    builder.writeU32(offset + 16, 5U * ImageBuilder::BLOCK_SIZE);
    builder.writeU32(offset + 20, 260);
    builder.writeU32(offset + 24, 5U * ImageBuilder::BLOCK_SIZE);
    builder.writeU32(offset + 28, 320);
    builder.writeBlockTag(anchorBlock, 2);
}

void writePartitionDescriptor(ImageBuilder& builder, std::uint32_t block,
                             std::uint16_t partitionNumber, std::uint32_t start,
                             std::uint32_t length) {
    std::uint64_t offset = builder.blockOffset(block);
    builder.writeU32(offset + 16, 5);
    builder.writeU16(offset + 20, 0);
    builder.writeU16(offset + 22, partitionNumber);
    builder.writeU32(offset + 184, 1);
    builder.writeU32(offset + 188, start);
    builder.writeU32(offset + 192, length);
    builder.writeBlockTag(block, 5);
}

void writeLogicalVolumeDescriptor(ImageBuilder& builder, std::uint32_t block) {
    std::uint64_t offset = builder.blockOffset(block);
    builder.writeU32(offset + 16, 6);
    builder.writeU8(offset + 20, 1);
    builder.writeCs0(offset + 84, "UDF-SEC");
    builder.writeU32(offset + 212, ImageBuilder::BLOCK_SIZE);
    builder.writeBytes(offset + 217, "*OSTA UDF Compliant", 19);
    builder.writeU32(offset + 264, 70);
    builder.writeU32(offset + 268, 2);

    std::uint64_t typeOneMap = offset + 440;
    builder.writeU8(typeOneMap + 0, 1);
    builder.writeU8(typeOneMap + 1, 6);
    builder.writeU16(typeOneMap + 2, 0);

    std::uint64_t spareMap = typeOneMap + 6;
    builder.writeU8(spareMap + 0, 2);
    builder.writeU8(spareMap + 1, 64);
    builder.writeU16(spareMap + 2, 0);
    builder.writeU8(spareMap + 4, 0);
    builder.writeBytes(spareMap + 5, "*UDF Sparable Partition", 23);
    builder.writeU16(spareMap + 36, 1);
    builder.writeU16(spareMap + 38, 1);
    builder.writeU16(spareMap + 40, 32);
    builder.writeU8(spareMap + 42, 1);
    builder.writeU8(spareMap + 43, 0);
    builder.writeU32(spareMap + 44, ImageBuilder::BLOCK_SIZE);
    builder.writeU32(spareMap + 48, 1788);

    builder.writeBlockTag(block, 6);
}

void writeVolumeDescriptorSequence(ImageBuilder& builder, std::uint32_t baseBlock,
                                   Scenario scenario) {
    builder.writeCs0(builder.blockOffset(baseBlock) + 24, "UDF-SEC");
    builder.writeBlockTag(baseBlock, 1);

    std::uint32_t partitionZeroStart = 512;
    std::uint32_t partitionZeroLength = 768;
    std::uint32_t partitionOneStart = 1280;
    std::uint32_t partitionOneLength = 512;
    if (scenario == Scenario::PartitionOverlap) {
        partitionZeroLength = 512;
        partitionOneStart = 900;
        partitionOneLength = 512;
    }

    writePartitionDescriptor(builder, baseBlock + 1, 0, partitionZeroStart, partitionZeroLength);
    writePartitionDescriptor(builder, baseBlock + 2, 1, partitionOneStart, partitionOneLength);
    writeLogicalVolumeDescriptor(builder, baseBlock + 3);
    builder.writeBlockTag(baseBlock + 4, 8);
}

void writeSparingTable(ImageBuilder& builder, Scenario scenario) {
    std::uint64_t offset = builder.blockOffset(1788);
    builder.writeBytes(offset + 17, "*UDF Sparing Table", 19);
    builder.writeU16(offset + 48, 16);
    builder.writeU16(offset + 50, 0);
    builder.writeU32(offset + 52, 1);

    if (scenario == Scenario::SparingCycle) {
        builder.writeU32(offset + 56, 420);
        builder.writeU32(offset + 60, 1710);
        builder.writeU32(offset + 64, 430);
        builder.writeU32(offset + 68, 1700);
    } else {
        builder.writeU32(offset + 56, 100);
        builder.writeU32(offset + 60, 1790);
        builder.writeU32(offset + 64, 200);
        builder.writeU32(offset + 68, 1791);
    }
    builder.writeBlockTag(1788, 0);
}

struct FidSpec {
    std::string name;
    std::uint8_t characteristics = 0;
    std::uint32_t targetBlock = 0;
    bool utf16 = false;
};

std::size_t writeFileIdentifier(ImageBuilder& builder, std::uint32_t directoryBlock,
                                std::uint32_t& position, const FidSpec& spec,
                                std::uint16_t serial) {
    std::uint64_t offset = builder.blockOffset(directoryBlock) + position;
    std::vector<std::uint8_t> encoded;
    encoded.reserve(1 + spec.name.size() * (spec.utf16 ? 2 : 1));
    encoded.push_back(spec.utf16 ? 0x10 : 0x08);
    for (char character : spec.name) {
        std::uint8_t byte = static_cast<std::uint8_t>(character);
        if (spec.utf16) {
            encoded.push_back(0);
            encoded.push_back(byte);
        } else {
            encoded.push_back(byte);
        }
    }

    std::uint8_t nameLength = static_cast<std::uint8_t>(encoded.size());
    std::size_t recordLength = (28U + nameLength + 3U) & ~static_cast<std::size_t>(3U);

    builder.writeU16(offset + 16, 1);
    builder.writeU8(offset + 18, spec.characteristics);
    builder.writeU8(offset + 19, nameLength);
    builder.writeU32(offset + 20, relativeToPartitionZero(spec.targetBlock));
    builder.writeU16(offset + 24, 0);
    builder.writeU16(offset + 26, 0);
    builder.writeBytes(offset + 28, encoded.data(), encoded.size());
    builder.writeTag(offset, 257, directoryBlock,
                     static_cast<std::uint16_t>(recordLength - 16), serial);

    position += static_cast<std::uint32_t>(recordLength);
    return recordLength;
}

void writeExtendedAttributeBlob(ImageBuilder& builder, std::uint64_t headerOffset,
                               std::uint32_t length, std::uint32_t applicationLocation,
                               bool zeroRecord) {
    builder.writeU32(headerOffset + 16, 24);
    builder.writeU32(headerOffset + 20, applicationLocation);

    if (zeroRecord) {
        builder.writeU32(headerOffset + 24, 2048);
        builder.writeU8(headerOffset + 28, 1);
        builder.writeU32(headerOffset + 32, 0);
    } else {
        builder.writeU32(headerOffset + 24, 2048);
        builder.writeU8(headerOffset + 28, 1);
        builder.writeU32(headerOffset + 32, 16);
        builder.writeBytes(headerOffset + 36, "EA1", 3);

        builder.writeU32(headerOffset + 40, 2049);
        builder.writeU8(headerOffset + 44, 1);
        builder.writeU32(headerOffset + 48, 24);
        builder.writeBytes(headerOffset + 52, "APPLICATION-EA", 14);
    }

    builder.writeTag(headerOffset, 262, 620, static_cast<std::uint16_t>(length - 16), 7);
}

void writeFileEntryHeader(ImageBuilder& builder, std::uint32_t block, std::uint16_t tagId,
                           std::uint8_t fileType, std::uint8_t adType,
                           std::uint64_t informationLength, std::uint32_t eaLength,
                           std::uint32_t adLength) {
    std::uint64_t offset = builder.blockOffset(block);
    builder.writeU16(offset + 20, 4);
    builder.writeU16(offset + 22, 0);
    builder.writeU16(offset + 24, 0);
    builder.writeU8(offset + 27, fileType);
    builder.writeU32(offset + 28, 0);
    builder.writeU16(offset + 32, 0);
    builder.writeU16(offset + 34, adType);
    builder.writeU32(offset + 36, 0);
    builder.writeU32(offset + 40, 0);
    builder.writeU32(offset + 44, 0x1FF);
    builder.writeU16(offset + 48, 1);
    builder.writeU8(offset + 50, 0);
    builder.writeU8(offset + 51, 0);
    builder.writeU32(offset + 52, 0);
    builder.writeU64(offset + 56, informationLength);

    if (tagId == 266) {
        builder.writeU32(offset + 208, eaLength);
        builder.writeU32(offset + 212, adLength);
    } else {
        builder.writeU32(offset + 168, eaLength);
        builder.writeU32(offset + 172, adLength);
    }
}

void writeShortAd(ImageBuilder& builder, std::uint64_t offset, std::uint32_t length,
                  std::uint32_t relativeBlock, std::uint8_t extentType = 0) {
    builder.writeU32(offset, (static_cast<std::uint32_t>(extentType) << 30) |
                                (length & 0x3FFFFFFFU));
    builder.writeU32(offset + 4, relativeBlock);
}

void writeLongAd(ImageBuilder& builder, std::uint64_t offset, std::uint32_t length,
                 std::uint32_t relativeBlock, std::uint16_t partition = 0) {
    builder.writeU32(offset, length);
    builder.writeU32(offset + 4, relativeBlock);
    builder.writeU16(offset + 8, partition);
}

void writeExtendedAd(ImageBuilder& builder, std::uint64_t offset, std::uint32_t length,
                     std::uint32_t recordedLength, std::uint32_t informationLength,
                     std::uint32_t relativeBlock, std::uint16_t partition = 0) {
    builder.writeU32(offset, length);
    builder.writeU32(offset + 4, recordedLength);
    builder.writeU32(offset + 8, informationLength);
    builder.writeU32(offset + 12, relativeBlock);
    builder.writeU16(offset + 16, partition);
}

std::vector<std::uint8_t> buildImage(Scenario scenario) {
    ImageBuilder builder;

    writeAnchor(builder, 256);
    writeAnchor(builder, 2047);
    writeVolumeDescriptorSequence(builder, 260, scenario);
    writeVolumeDescriptorSequence(builder, 320, scenario);
    writeSparingTable(builder, scenario);

    std::uint32_t rootPosition = 0;
    if (scenario == Scenario::PathTraversal8) {
        writeFileIdentifier(builder, 700, rootPosition, {"../evil", 0, 610, false}, 1);
    } else if (scenario == Scenario::PathTraversal16) {
        writeFileIdentifier(builder, 700, rootPosition, {"../evil", 0, 610, true}, 1);
    } else {
        writeFileIdentifier(builder, 700, rootPosition, {"subdir", 0x02, 610}, 1);
        writeFileIdentifier(builder, 700, rootPosition, {"hello.txt", 0, 620}, 2);
        writeFileIdentifier(builder, 700, rootPosition, {"link", 0, 630}, 3);
        writeFileIdentifier(builder, 700, rootPosition, {"extended.txt", 0, 640}, 4);
        writeFileIdentifier(builder, 700, rootPosition, {"extad.txt", 0, 680}, 5);
    }

    std::uint32_t subDirectoryPosition = 0;
    writeFileIdentifier(builder, 701, subDirectoryPosition, {"inside.txt", 0, 650}, 1);

    writeFileEntryHeader(builder, 600, 261, 4, 1, 512, 0, 16);
    writeLongAd(builder, builder.blockOffset(600) + 176, 512,
                relativeToPartitionZero(700));
    builder.writeBlockTag(600, 261);

    writeFileEntryHeader(builder, 610, 261, 4, 1, 512, 0, 16);
    writeLongAd(builder, builder.blockOffset(610) + 176, 512,
                relativeToPartitionZero(701));
    builder.writeBlockTag(610, 261);

    std::uint32_t applicationLocation = scenario == Scenario::EaOffsetOutOfBounds ? 10000 : 40;
    bool zeroEaRecord = scenario == Scenario::EaZeroRecord;
    writeExtendedAttributeBlob(builder, builder.blockOffset(620) + 176, 64,
                               applicationLocation, zeroEaRecord);
    writeFileEntryHeader(builder, 620, 261, 5, 1, 128, 64, 16);
    writeLongAd(builder, builder.blockOffset(620) + 176 + 64, 128,
                relativeToPartitionZero(800));
    builder.writeBlockTag(620, 261);
    builder.writeBytes(builder.blockOffset(800), "HELLO UDF", 10);

    writeFileEntryHeader(builder, 630, 261, 12, 0, 32, 0, 8);
    writeShortAd(builder, builder.blockOffset(630) + 176, 32,
                 relativeToPartitionZero(801));
    builder.writeBlockTag(630, 261);
    builder.writeBytes(builder.blockOffset(801), "hello.txt", 10);

    writeFileEntryHeader(builder, 640, 266, 5, 0, 64, 0, 8);
    writeShortAd(builder, builder.blockOffset(640) + 216, 64,
                 relativeToPartitionZero(802));
    builder.writeBlockTag(640, 266);
    builder.writeBytes(builder.blockOffset(802), "EXTENDED-FILE-ENTRY", 19);

    std::uint32_t insideDataBlock =
        scenario == Scenario::CrossFileBlockOverlap ? 800 : 803;
    writeFileEntryHeader(builder, 650, 261, 5, 1, 64, 0, 16);
    writeLongAd(builder, builder.blockOffset(650) + 176, 64,
                relativeToPartitionZero(insideDataBlock));
    builder.writeBlockTag(650, 261);
    if (insideDataBlock == 803) {
        builder.writeBytes(builder.blockOffset(803), "INSIDE-DATA", 11);
    }

    writeFileEntryHeader(builder, 680, 261, 5, 2, 64, 0, 20);
    writeExtendedAd(builder, builder.blockOffset(680) + 176, 64, 64, 64,
                    relativeToPartitionZero(804));
    builder.writeBlockTag(680, 261);
    builder.writeBytes(builder.blockOffset(804), "EXT-AD-DATA", 11);

    if (scenario == Scenario::AdChainLoop) {
        writeFileEntryHeader(builder, 660, 261, 5, 0, 0, 0, 8);
        writeShortAd(builder, builder.blockOffset(660) + 176, 0,
                     relativeToPartitionZero(900), 3);
        builder.writeBlockTag(660, 261);

        std::uint64_t aedOffset = builder.blockOffset(900);
        builder.writeU32(aedOffset + 16, 0);
        builder.writeU32(aedOffset + 20, 8);
        writeShortAd(builder, aedOffset + 24, 0,
                     relativeToPartitionZero(900), 3);
        builder.writeBlockTag(900, 258);
    }

    if (scenario == Scenario::AdChainDepth) {
        writeFileEntryHeader(builder, 670, 261, 5, 0, 0, 0, 8);
        writeShortAd(builder, builder.blockOffset(670) + 176, 0,
                     relativeToPartitionZero(910), 3);
        builder.writeBlockTag(670, 261);

        for (std::uint32_t index = 0; index < 8; ++index) {
            std::uint32_t block = 910 + index;
            std::uint64_t offset = builder.blockOffset(block);
            builder.writeU32(offset + 16, index == 0 ? 0 : block - 1);
            builder.writeU32(offset + 20, 8);
            if (index < 7) {
                writeShortAd(builder, offset + 24, 0,
                             relativeToPartitionZero(911 + index), 3);
            } else {
                writeShortAd(builder, offset + 24, 64,
                             relativeToPartitionZero(805), 0);
                builder.writeBytes(builder.blockOffset(805), "DEPTH-DATA", 10);
            }
            builder.writeBlockTag(block, 258);
        }
    }

    return builder.image;
}

void testCrcAndChecksumVectors() {
    const std::uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(UdfInspector::crc16Ccitt(digits, sizeof(digits)) == 0x31C3U);
    CHECK(UdfInspector::crc16Ccitt(nullptr, 0) == 0);

    std::uint8_t tag[16];
    std::memset(tag, 1, sizeof(tag));
    tag[4] = 99;
    CHECK(UdfInspector::descriptorTagChecksum(tag) == 15U);
}

void testValidSyntheticImageAndFileApi() {
    std::vector<std::uint8_t> image = buildImage(Scenario::Valid);
    UdfInspector inspector;
    UdfReport report = inspector.inspect(image);

    if (!report.findings.empty()) {
        ++g_failures;
        std::cerr << "Valid image produced findings:\n" << report.toText() << '\n';
    }
    CHECK(report.accepted());
    CHECK(report.validUdf);
    CHECK(report.logicalBlockSize == 512);
    CHECK(report.logicalBlockCount == 2048);
    CHECK(report.anchorBlock == 256);
    CHECK(report.metadata.count("main_vds_block") == 1);

    const std::string path = "udf_inspector_sample.udf";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    CHECK(output.good());
    output.write(reinterpret_cast<const char*>(image.data()),
                 static_cast<std::streamsize>(image.size()));
    output.close();

    UdfReport fileReport = inspector.inspectFile(path);
    if (!fileReport.accepted()) {
        ++g_failures;
        std::cerr << "File API report:\n" << fileReport.toText() << '\n';
    }
    CHECK(fileReport.accepted());
    std::remove(path.c_str());

    UdfReport missing = inspector.inspectFile("does-not-exist-udf-image.udf");
    CHECK(!missing.accepted());
    CHECK(missing.hasCode(UdfFindingCode::ReadFailed));
}

void testDescriptorTagAttacks() {
    std::vector<std::uint8_t> base = buildImage(Scenario::Valid);
    UdfInspector inspector;

    ImageBuilder builderForOffsets;
    std::uint64_t pvdOffset = builderForOffsets.blockOffset(260);

    std::vector<std::uint8_t> crcTampered = base;
    crcTampered[pvdOffset + 100] ^= 0xFFU;
    UdfReport crcReport = inspector.inspect(crcTampered);
    expectCode(crcReport, UdfFindingCode::TagCrcMismatch, "DescriptorCRC tamper");
    CHECK(!crcReport.accepted());

    std::vector<std::uint8_t> checksumTampered = base;
    checksumTampered[pvdOffset + 4] ^= 0xFFU;
    UdfReport checksumReport = inspector.inspect(checksumTampered);
    expectCode(checksumReport, UdfFindingCode::TagChecksumMismatch, "TagChecksum tamper");
    CHECK(!checksumReport.accepted());

    std::vector<std::uint8_t> locationMisplaced = base;
    std::uint32_t wrongLocation = 261;
    std::memcpy(locationMisplaced.data() + pvdOffset + 12, &wrongLocation, sizeof(wrongLocation));
    locationMisplaced[pvdOffset + 4] = 0;
    locationMisplaced[pvdOffset + 4] =
        UdfInspector::descriptorTagChecksum(locationMisplaced.data() + pvdOffset);
    UdfReport locationReport = inspector.inspect(locationMisplaced);
    expectCode(locationReport, UdfFindingCode::TagLocationMismatch, "TagLocation misplacement");
    CHECK(!locationReport.hasCode(UdfFindingCode::TagChecksumMismatch));
    CHECK(!locationReport.hasCode(UdfFindingCode::TagCrcMismatch));
    CHECK(!locationReport.accepted());
}

void testStructuralAttackSamples() {
    auto runCase = [](Scenario scenario, UdfFindingCode expected, const char* label,
                      const UdfPolicy* policy = nullptr) {
        std::vector<std::uint8_t> image = buildImage(scenario);
        UdfInspector inspector(policy == nullptr ? UdfPolicy{} : *policy);
        UdfReport report = inspector.inspect(image);
        expectCode(report, expected, label);
        CHECK(!report.accepted());
        if (!report.hasCode(expected)) {
            std::cerr << report.toText() << '\n';
        }
    };

    runCase(Scenario::PartitionOverlap, UdfFindingCode::PartitionOverlap,
            "overlapping partition maps");
    runCase(Scenario::SparingCycle, UdfFindingCode::SparingCycle,
            "sparing remap cycle");
    runCase(Scenario::AdChainLoop, UdfFindingCode::AdChainCycle,
            "Allocation Extent self-loop");

    UdfPolicy depthPolicy;
    depthPolicy.maxAdChainDepth = 4;
    runCase(Scenario::AdChainDepth, UdfFindingCode::AdChainDepth,
            "over-deep AD chain", &depthPolicy);

    runCase(Scenario::PathTraversal8, UdfFindingCode::FidPathTraversal,
            "CS0 8-bit path traversal");
    runCase(Scenario::PathTraversal16, UdfFindingCode::FidPathTraversal,
            "CS0 16-bit path traversal");
    runCase(Scenario::EaOffsetOutOfBounds, UdfFindingCode::EaLocationOrder,
            "EA location offset out of bounds");
    runCase(Scenario::EaZeroRecord, UdfFindingCode::EaRecordLength,
            "zero-length EA record");
    runCase(Scenario::CrossFileBlockOverlap, UdfFindingCode::PhysicalBlockOverlap,
            "cross-file physical block overlap");
}

} // namespace

int main() {
    testCrcAndChecksumVectors();
    testValidSyntheticImageAndFileApi();
    testDescriptorTagAttacks();
    testStructuralAttackSamples();

    if (g_failures != 0) {
        std::cerr << g_failures << " UDF test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All UDF inspector tests passed\n";
    return 0;
}
