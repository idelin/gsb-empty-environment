#include "jffs2_analyzer.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace jffs2_audit;

int failures = 0;
int checks = 0;

void expect(bool condition, const char* expression, const char* file, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << file << ":" << line << ": expectation failed: " << expression << "\n";
    }
}

#define EXPECT(condition) expect((condition), #condition, __FILE__, __LINE__)

std::size_t align4(std::size_t value) {
    return (value + 3u) & ~static_cast<std::size_t>(3u);
}

std::vector<std::uint8_t> textBytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

class ImageBuilder {
public:
    ImageBuilder(Endianness endianness, std::size_t blockSize)
        : endianness_(endianness), blockSize_(blockSize) {}

    std::size_t addCleanMarker() {
        const std::size_t start = image_.size();
        image_.resize(start + 12, 0x00);
        put16(start + 0, 0x1985);
        put16(start + 2, 0x2003);
        put32(start + 4, 12);
        fixHeaderCrc(start);
        return start;
    }

    std::size_t addInode(std::uint32_t ino, std::uint32_t version, std::uint16_t mode,
                         std::uint32_t isize, std::uint32_t offset,
                         const std::vector<std::uint8_t>& payload, std::uint32_t dsize,
                         bool accurate = true) {
        const std::size_t start = image_.size();
        const std::size_t rawTotal = 64 + payload.size();
        const std::size_t physicalTotal = align4(rawTotal);
        image_.resize(start + physicalTotal, 0x00);
        for (std::size_t i = rawTotal; i < physicalTotal; ++i) {
            image_[start + i] = 0xff;
        }
        put16(start + 0, 0x1985);
        put16(start + 2, accurate ? 0xe002 : 0xc002);
        put32(start + 4, static_cast<std::uint32_t>(rawTotal));
        put32(start + 12, ino);
        put32(start + 16, version);
        put32(start + 20, mode);
        put32(start + 28, isize);
        put32(start + 44, offset);
        put32(start + 48, static_cast<std::uint32_t>(payload.size()));
        put32(start + 52, dsize);
        image_[start + 56] = 0;
        put32(start + 60, crc32Jffs2(payload.data(), payload.size()));
        std::copy(payload.begin(), payload.end(), image_.begin() + static_cast<std::ptrdiff_t>(start + 64));
        fixHeaderCrc(start);
        return start;
    }

    std::size_t addDirent(std::uint32_t pino, std::uint32_t version, std::uint32_t ino,
                          const std::string& name, std::uint8_t type, bool accurate = true) {
        if (name.size() > 255) {
            throw std::runtime_error("test dirent name too long for u8 nsize");
        }
        const std::size_t start = image_.size();
        const std::size_t rawTotal = 40 + name.size();
        const std::size_t physicalTotal = align4(rawTotal);
        image_.resize(start + physicalTotal, 0x00);
        for (std::size_t i = rawTotal; i < physicalTotal; ++i) {
            image_[start + i] = 0xff;
        }
        put16(start + 0, 0x1985);
        put16(start + 2, accurate ? 0xe001 : 0xc001);
        put32(start + 4, static_cast<std::uint32_t>(rawTotal));
        put32(start + 12, pino);
        put32(start + 16, version);
        put32(start + 20, ino);
        put32(start + 24, 0);
        image_[start + 28] = static_cast<std::uint8_t>(name.size());
        image_[start + 29] = type;
        put16(start + 30, 0);
        std::copy(name.begin(), name.end(), image_.begin() + static_cast<std::ptrdiff_t>(start + 40));
        fixHeaderCrc(start);
        put32(start + 36, crc32Jffs2(reinterpret_cast<const std::uint8_t*>(name.data()), name.size()));
        fixDirentNodeCrc(start);
        return start;
    }

    void appendErasedTo(std::size_t targetSize) {
        if (targetSize > image_.size()) {
            image_.insert(image_.end(), targetSize - image_.size(), 0xff);
        } else {
            image_.resize(targetSize);
        }
    }

    void padToBlockBoundary() {
        if (blockSize_ == 0) {
            return;
        }
        const std::size_t remainder = image_.size() % blockSize_;
        if (remainder != 0) {
            image_.insert(image_.end(), blockSize_ - remainder, 0xff);
        }
    }

    void appendRaw(const std::vector<std::uint8_t>& bytes) {
        image_.insert(image_.end(), bytes.begin(), bytes.end());
    }

    void setTotlen(std::size_t node, std::uint32_t totlen) {
        put32(node + 4, totlen);
        fixHeaderCrc(node);
    }

    void fixHeaderCrc(std::size_t node) {
        put32(node + 8, crc32Jffs2(image_.data() + node, 8));
    }

    void fixDirentNodeCrc(std::size_t node) {
        put32(node + 32, crc32Jffs2(image_.data() + node, 32));
    }

    void putU16(std::size_t pos, std::uint16_t value) {
        put16(pos, value);
    }

    void putU32(std::size_t pos, std::uint32_t value) {
        put32(pos, value);
    }

    std::vector<std::uint8_t>& bytes() {
        return image_;
    }

    const std::vector<std::uint8_t>& bytes() const {
        return image_;
    }

private:
    void put16(std::size_t pos, std::uint16_t value) {
        if (endianness_ == Endianness::Little) {
            image_[pos] = static_cast<std::uint8_t>(value & 0xffu);
            image_[pos + 1] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
        } else {
            image_[pos] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
            image_[pos + 1] = static_cast<std::uint8_t>(value & 0xffu);
        }
    }

    void put32(std::size_t pos, std::uint32_t value) {
        if (endianness_ == Endianness::Little) {
            image_[pos] = static_cast<std::uint8_t>(value & 0xffu);
            image_[pos + 1] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
            image_[pos + 2] = static_cast<std::uint8_t>((value >> 16u) & 0xffu);
            image_[pos + 3] = static_cast<std::uint8_t>((value >> 24u) & 0xffu);
        } else {
            image_[pos] = static_cast<std::uint8_t>((value >> 24u) & 0xffu);
            image_[pos + 1] = static_cast<std::uint8_t>((value >> 16u) & 0xffu);
            image_[pos + 2] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
            image_[pos + 3] = static_cast<std::uint8_t>(value & 0xffu);
        }
    }

    Endianness endianness_;
    std::size_t blockSize_;
    std::vector<std::uint8_t> image_;
};

Config baseConfig(std::size_t eraseBlockSize = 2048) {
    Config config;
    config.eraseBlockSize = eraseBlockSize;
    return config;
}

std::vector<std::uint8_t> buildValidImage(Endianness endianness) {
    ImageBuilder builder(endianness, 2048);
    builder.addCleanMarker();
    builder.addInode(1, 1, 040755, 0, 0, {}, 0);
    builder.addInode(2, 1, 0100644, 5, 0, textBytes("hello"), 5);
    builder.addInode(3, 1, 040755, 0, 0, {}, 0);
    builder.addDirent(1, 1, 2, "hello.txt", 8);
    builder.addDirent(1, 2, 3, "etc", 4);
    builder.addDirent(3, 1, 2, "hello.link", 8);
    builder.padToBlockBoundary();
    builder.addCleanMarker();
    builder.addInode(4, 1, 0100644, 4, 0, textBytes("boot"), 4);
    builder.addDirent(1, 3, 4, "boot.bin", 8);
    builder.appendErasedTo(4096);
    return builder.bytes();
}

bool hasFinding(const Report& report, FindingCode code) {
    return std::any_of(report.findings.begin(), report.findings.end(),
                       [code](const Finding& finding) { return finding.code == code; });
}

void testValidLittleEndianImage() {
    const Report report = analyze(buildValidImage(Endianness::Little), baseConfig());
    EXPECT(report.endianness == Endianness::Little);
    EXPECT(report.analysisComplete);
    EXPECT(!report.allErased);
    EXPECT(!report.hasErrors());
    EXPECT(report.isSafe());
    EXPECT(report.findings.empty());
    EXPECT(report.stats.nodeCount == 10);
    EXPECT(report.stats.inodeNodeCount == 4);
    EXPECT(report.stats.direntNodeCount == 4);
    EXPECT(report.stats.cleanMarkerCount == 2);
    EXPECT(report.stats.inodeCount == 4);
    EXPECT(report.stats.direntCount == 4);
    EXPECT(report.stats.unalignedTotlenCount > 0);
}

void testValidBigEndianImage() {
    const Report report = analyze(buildValidImage(Endianness::Big), baseConfig());
    EXPECT(report.endianness == Endianness::Big);
    EXPECT(report.analysisComplete);
    EXPECT(!report.hasErrors());
    EXPECT(report.findings.empty());
    EXPECT(report.stats.nodeCount == 10);
    EXPECT(report.stats.unalignedTotlenCount > 0);
}

void testAllErasedImage() {
    std::vector<std::uint8_t> image(1024, 0xff);
    const Report report = analyze(image, baseConfig());
    EXPECT(report.allErased);
    EXPECT(!report.hasErrors());
    EXPECT(report.isSafe());
    EXPECT(report.stats.erasedBytes == image.size());
}

void testBadHeaderCrc() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addInode(2, 1, 0100644, 4, 0, textBytes("data"), 4);
    builder.putU32(node + 8, 0xdeadbeefu);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::HeaderCrcMismatch));
    EXPECT(!report.isSafe());
}

void testBadInodeDataCrc() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addInode(2, 1, 0100644, 4, 0, textBytes("data"), 4);
    builder.bytes()[node + 64] ^= 0x20u;
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::InodeDataCrcMismatch));
    EXPECT(!report.isSafe());
}

void testBadDirentNameCrc() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addDirent(1, 1, 2, "name", 8);
    builder.bytes()[node + 40] = static_cast<std::uint8_t>('x');
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::DirentNameCrcMismatch));
    EXPECT(!report.isSafe());
}

void testBadDirentNodeCrc() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addDirent(1, 1, 2, "name", 8);
    builder.putU32(node + 32, 0x12345678u);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::DirentNodeCrcMismatch));
    EXPECT(!report.isSafe());
}

void testUnalignedTotlen() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addInode(2, 1, 0100644, 5, 0, textBytes("hello"), 5);
    builder.setTotlen(node, 70);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::NodeLengthUnaligned));
    EXPECT(!report.isSafe());
}

void testStrictTotlenAlignment() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(2, 1, 0100644, 5, 0, textBytes("hello"), 5);
    builder.appendErasedTo(1024);
    Config config = baseConfig(1024);
    config.strictTotlenAlignment = true;
    const Report report = analyze(builder.bytes(), config);
    EXPECT(hasFinding(report, FindingCode::NodeLengthUnaligned));
    EXPECT(!report.isSafe());
}

void testPaddedTotlenAccepted() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addInode(2, 1, 0100644, 5, 0, textBytes("hello"), 5);
    builder.setTotlen(node, 72);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(!report.hasErrors());
    EXPECT(report.findings.empty());
}

void testLinuxUnalignedTotlenAccepted() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(2, 1, 0100644, 4, 0, textBytes("data"), 4);
    builder.addDirent(1, 1, 2, "abcde", 8);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(!report.hasErrors());
    EXPECT(report.findings.empty());
    EXPECT(report.stats.unalignedTotlenCount == 1);
}

void testUnalignedNodeStart() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(2, 1, 0100644, 4, 0, textBytes("data"), 4);
    builder.appendErasedTo(1024);
    builder.bytes().insert(builder.bytes().begin(), 0xff);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::NodeStartUnaligned));
    EXPECT(!report.isSafe());
}

void testTotlenSmallerThanHeader() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addInode(2, 1, 0100644, 4, 0, textBytes("data"), 4);
    builder.setTotlen(node, 40);
    builder.bytes().resize(64);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::NodeLengthTooSmall));
    EXPECT(!report.isSafe());
}

void testInodeDataOutOfBounds() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addInode(2, 1, 0100644, 4, 0, textBytes("data"), 4);
    builder.putU32(node + 48, 100);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::InodeDataOutOfBounds));
    EXPECT(!report.isSafe());
}

void testNodeCrossingEraseBlock() {
    ImageBuilder builder(Endianness::Little, 128);
    builder.addInode(2, 1, 0100644, 100, 0, std::vector<std::uint8_t>(100, 0x41), 100);
    builder.appendErasedTo(256);
    const Report report = analyze(builder.bytes(), baseConfig(128));
    EXPECT(hasFinding(report, FindingCode::NodeCrossesEraseBlock));
    EXPECT(!report.isSafe());
}

void testTruncatedNode() {
    ImageBuilder builder(Endianness::Little, 2048);
    builder.addInode(2, 1, 0100644, 100, 0, std::vector<std::uint8_t>(100, 0x42), 100);
    builder.bytes().resize(100);
    const Report report = analyze(builder.bytes(), baseConfig(2048));
    EXPECT(hasFinding(report, FindingCode::NodeTruncated));
    EXPECT(!report.isSafe());
}

void testOverlappingNodes() {
    ImageBuilder builder(Endianness::Little, 256);
    const std::size_t outer = builder.addInode(2, 1, 0100644, 0, 0, {}, 0);
    builder.addInode(3, 1, 0100644, 0, 0, {}, 0);
    builder.setTotlen(outer, 104);
    builder.appendErasedTo(256);
    const Report report = analyze(builder.bytes(), baseConfig(256));
    EXPECT(hasFinding(report, FindingCode::NodeOverlap));
    EXPECT(!report.isSafe());
}

void testOffsetDsizeOverflow() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(2, 1, 0100644, 0xffffffffu, 0xfffffff0u, {}, 0x100);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::InodeOffsetOverflow));
    EXPECT(!report.isSafe());
}

void testCompressionBombRatio() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(2, 1, 0100644, 1000000, 0, std::vector<std::uint8_t>(4, 0x43), 1000000);
    builder.appendErasedTo(1024);
    Config config = baseConfig(1024);
    config.maxCompressionRatio = 100;
    const Report report = analyze(builder.bytes(), config);
    EXPECT(hasFinding(report, FindingCode::InodeCompressionRatio));
    EXPECT(!report.isSafe());
}

void testHoleBomb() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(2, 1, 0100644, 1000000, 0, {}, 1000000);
    builder.appendErasedTo(1024);
    Config config = baseConfig(1024);
    config.maxHoleSize = 4096;
    const Report report = analyze(builder.bytes(), config);
    EXPECT(hasFinding(report, FindingCode::InodeHoleTooLarge));
    EXPECT(!report.isSafe());
}

void testVersionSpan() {
    ImageBuilder builder(Endianness::Little, 2048);
    builder.addInode(2, 1, 0100644, 4, 0, textBytes("abcd"), 4);
    builder.addInode(2, 5000, 0100644, 8, 4, textBytes("efgh"), 4);
    builder.appendErasedTo(2048);
    Config config = baseConfig(2048);
    config.maxVersionSpan = 100;
    const Report report = analyze(builder.bytes(), config);
    EXPECT(hasFinding(report, FindingCode::InodeVersionSpan));
    EXPECT(!report.isSafe());
}

void testTotalDecompressedLimit() {
    ImageBuilder builder(Endianness::Little, 2048);
    for (std::uint32_t i = 0; i < 5; ++i) {
        const std::uint32_t offset = i * 100;
        builder.addInode(2, i + 1, 0100644, 500, offset,
                         std::vector<std::uint8_t>(100, static_cast<std::uint8_t>('a' + i)), 100);
    }
    builder.appendErasedTo(2048);
    Config config = baseConfig(2048);
    config.maxTotalDsizePerInode = 300;
    const Report report = analyze(builder.bytes(), config);
    EXPECT(hasFinding(report, FindingCode::InodeTotalDecompressedTooLarge));
    EXPECT(!report.isSafe());
}

void testFragmentCountLimit() {
    ImageBuilder builder(Endianness::Little, 2048);
    for (std::uint32_t i = 0; i < 5; ++i) {
        builder.addInode(2, i + 1, 0100644, 500, i * 100,
                         std::vector<std::uint8_t>(100, static_cast<std::uint8_t>('a' + i)), 100);
    }
    builder.appendErasedTo(2048);
    Config config = baseConfig(2048);
    config.maxFragmentsPerInode = 3;
    config.maxTotalDsizePerInode = 0;
    const Report report = analyze(builder.bytes(), config);
    EXPECT(hasFinding(report, FindingCode::InodeTooManyFragments));
    EXPECT(!report.isSafe());
}

void testDirentCycle() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(1, 1, 040755, 0, 0, {}, 0);
    builder.addInode(2, 1, 040755, 0, 0, {}, 0);
    builder.addDirent(1, 1, 2, "etc", 4);
    builder.addDirent(2, 1, 1, "up", 4);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::DirentCycle));
    EXPECT(!report.isSafe());
}

void testDotDirentDoesNotCreateCycle() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addInode(1, 1, 040755, 0, 0, {}, 0);
    builder.addDirent(1, 1, 1, ".", 4);
    builder.addDirent(1, 1, 1, "..", 4);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(!report.hasErrors());
    EXPECT(report.isSafe());
}

void testOverlongName() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addDirent(1, 1, 2, std::string(255, 'n'), 8);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::DirentNameTooLong));
    EXPECT(!report.isSafe());
}

void testNameOutOfBounds() {
    ImageBuilder builder(Endianness::Little, 1024);
    const std::size_t node = builder.addDirent(1, 1, 2, "abcde", 8);
    builder.setTotlen(node, 40);
    builder.fixDirentNodeCrc(node);
    builder.bytes().resize(40);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::DirentNameOutOfBounds));
    EXPECT(!report.isSafe());
}

void testIllegalPathCharacter() {
    ImageBuilder builder(Endianness::Little, 1024);
    builder.addDirent(1, 1, 2, "foo/bar", 8);
    builder.appendErasedTo(1024);
    const Report report = analyze(builder.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::DirentIllegalPathCharacter));
    EXPECT(!report.isSafe());
}

void testMixedEndianness() {
    ImageBuilder little(Endianness::Little, 1024);
    little.addCleanMarker();
    ImageBuilder big(Endianness::Big, 1024);
    big.addCleanMarker();
    little.appendRaw(big.bytes());
    little.appendErasedTo(1024);
    const Report report = analyze(little.bytes(), baseConfig(1024));
    EXPECT(hasFinding(report, FindingCode::MixedEndianness));
    EXPECT(!report.isSafe());
}

void testNonJffs2Input() {
    std::vector<std::uint8_t> image(64, 0x00);
    const Report report = analyze(image, baseConfig());
    EXPECT(hasFinding(report, FindingCode::NoJffs2Node));
    EXPECT(!report.isSafe());
}

void testCrcKnownVector() {
    const std::vector<std::uint8_t> bytes = textBytes("123456789");
    EXPECT(crc32Jffs2(bytes.data(), bytes.size()) == 0x2dfd2d88u);
}

}

int main() {
    testValidLittleEndianImage();
    testValidBigEndianImage();
    testAllErasedImage();
    testCrcKnownVector();
    testBadHeaderCrc();
    testBadInodeDataCrc();
    testBadDirentNameCrc();
    testBadDirentNodeCrc();
    testUnalignedTotlen();
    testStrictTotlenAlignment();
    testPaddedTotlenAccepted();
    testLinuxUnalignedTotlenAccepted();
    testUnalignedNodeStart();
    testTotlenSmallerThanHeader();
    testInodeDataOutOfBounds();
    testNodeCrossingEraseBlock();
    testTruncatedNode();
    testOverlappingNodes();
    testOffsetDsizeOverflow();
    testCompressionBombRatio();
    testHoleBomb();
    testVersionSpan();
    testTotalDecompressedLimit();
    testFragmentCountLimit();
    testDirentCycle();
    testDotDirentDoesNotCreateCycle();
    testOverlongName();
    testNameOutOfBounds();
    testIllegalPathCharacter();
    testMixedEndianness();
    testNonJffs2Input();

    if (failures != 0) {
        std::cerr << failures << " of " << checks << " checks failed\n";
        return 1;
    }
    std::cout << "all " << checks << " checks passed\n";
    return 0;
}
