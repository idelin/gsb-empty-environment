#include "squashfs_inspector.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

void appendU16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffu));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
}

void appendU32(Bytes& bytes, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu));
    }
}

void appendU64(Bytes& bytes, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu));
    }
}

void writeU16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes.at(offset) = static_cast<std::uint8_t>(value & 0xffu);
    bytes.at(offset + 1) = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

void writeU32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        bytes.at(offset + i) = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
    }
}

void writeU64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        bytes.at(offset + i) = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
    }
}

struct DirEntry {
    std::string name;
    std::size_t child = 0;
};

struct Node {
    std::uint16_t type = 1;
    std::uint16_t mode = 0040755;
    std::uint32_t inodeNumber = 1;
    std::vector<DirEntry> entries;

    Bytes data;
    std::uint64_t fileSize = 0;
    std::uint32_t fragment = 0xffffffffu;
    std::uint32_t fragmentOffset = 0;
    bool sharedDataBlock = false;

    std::uint64_t blocksStart = 0;
    std::vector<std::uint32_t> blockSizes;

    std::string symlinkTarget;
};

struct BuiltImage {
    Bytes image;
    std::size_t inodeTableStart = 0;
    std::size_t directoryTableStart = 0;
    Bytes inodePayload;
    Bytes directoryPayload;
};

std::size_t encodedInodeSize(const Node& node) {
    std::size_t size = 16;
    switch (node.type) {
    case 1:
        size += 16;
        break;
    case 2:
        size += 16 + node.blockSizes.size() * 4;
        break;
    case 3:
        size += 8 + node.symlinkTarget.size();
        break;
    case 4:
    case 5:
        size += 8;
        break;
    case 6:
    case 7:
        size += 4;
        break;
    case 8:
        size += 24;
        break;
    case 9:
        size += 40 + node.blockSizes.size() * 4;
        break;
    case 10:
        size += 8 + node.symlinkTarget.size();
        break;
    case 11:
    case 12:
        size += 12;
        break;
    case 13:
    case 14:
        size += 8;
        break;
    default:
        throw std::runtime_error("unsupported test inode type");
    }
    return size;
}

void appendBaseInode(Bytes& out, const Node& node) {
    appendU16(out, node.type);
    appendU16(out, node.mode);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU32(out, 0);
    appendU32(out, node.inodeNumber);
}

Bytes encodeInode(const Node& node,
                  std::uint64_t directoryStart,
                  std::uint64_t directorySize,
                  std::uint32_t directoryOffset) {
    Bytes out;
    appendBaseInode(out, node);

    switch (node.type) {
    case 1:
        appendU32(out, static_cast<std::uint32_t>(directoryStart));
        appendU32(out, 2);
        appendU16(out, static_cast<std::uint16_t>(directorySize));
        appendU16(out, static_cast<std::uint16_t>(directoryOffset));
        appendU32(out, 1);
        break;
    case 8:
        appendU32(out, 2);
        appendU32(out, static_cast<std::uint32_t>(directorySize));
        appendU32(out, static_cast<std::uint32_t>(directoryStart));
        appendU32(out, 1);
        appendU16(out, static_cast<std::uint16_t>(node.entries.size()));
        appendU16(out, static_cast<std::uint16_t>(directoryOffset));
        appendU32(out, 0xffffffffu);
        break;
    case 2:
        appendU32(out, static_cast<std::uint32_t>(node.blocksStart));
        appendU32(out, node.fragment);
        appendU32(out, node.fragmentOffset);
        appendU32(out, static_cast<std::uint32_t>(node.fileSize));
        for (std::uint32_t block : node.blockSizes) {
            appendU32(out, block);
        }
        break;
    case 9:
        appendU64(out, node.blocksStart);
        appendU64(out, node.fileSize);
        appendU64(out, 0);
        appendU32(out, 1);
        appendU32(out, node.fragment);
        appendU32(out, node.fragmentOffset);
        appendU32(out, 0xffffffffu);
        for (std::uint32_t block : node.blockSizes) {
            appendU32(out, block);
        }
        break;
    case 3:
    case 10:
        appendU32(out, 1);
        appendU32(out, static_cast<std::uint32_t>(node.symlinkTarget.size()));
        out.insert(out.end(), node.symlinkTarget.begin(), node.symlinkTarget.end());
        break;
    case 4:
    case 5:
        appendU32(out, 1);
        appendU32(out, 0x0103);
        break;
    case 11:
    case 12:
        appendU32(out, 1);
        appendU32(out, 0x0103);
        appendU32(out, 0xffffffffu);
        break;
    case 6:
    case 7:
        appendU32(out, 1);
        break;
    case 13:
    case 14:
        appendU32(out, 1);
        appendU32(out, 0xffffffffu);
        break;
    default:
        throw std::runtime_error("unsupported test inode type");
    }
    return out;
}

Bytes makeDirectoryListing(const std::vector<Node>& nodes,
                           std::size_t directoryIndex,
                           const std::vector<std::size_t>& inodeOffsets) {
    const Node& directory = nodes.at(directoryIndex);
    Bytes listing;
    if (directory.entries.empty()) {
        return listing;
    }

    appendU32(listing, static_cast<std::uint32_t>(directory.entries.size() - 1));
    appendU32(listing, 0);
    const std::uint32_t base = nodes.at(directory.entries.front().child).inodeNumber;
    appendU32(listing, base);

    for (const DirEntry& entry : directory.entries) {
        const Node& child = nodes.at(entry.child);
        const std::int64_t delta = static_cast<std::int64_t>(child.inodeNumber) -
                                   static_cast<std::int64_t>(base);
        if (delta < -32768 || delta > 32767) {
            throw std::runtime_error("test directory inode delta is out of range");
        }
        appendU16(listing, static_cast<std::uint16_t>(inodeOffsets.at(entry.child)));
        appendU16(listing, static_cast<std::uint16_t>(static_cast<std::int16_t>(delta)));
        appendU16(listing, child.type);
        appendU16(listing, static_cast<std::uint16_t>(entry.name.size() - 1));
        listing.insert(listing.end(), entry.name.begin(), entry.name.end());
    }
    return listing;
}

BuiltImage buildImage(std::vector<Node> nodes,
                      std::uint32_t blockSize = 4096,
                      std::uint32_t fragmentCount = 0,
                      bool fragmentTablePresent = false) {
    if (nodes.empty() || (nodes.front().type != 1 && nodes.front().type != 8)) {
        throw std::runtime_error("test image needs a directory root");
    }

    BuiltImage result;
    result.image.assign(96, 0);

    std::size_t sharedStart = 0;
    bool haveSharedStart = false;
    for (Node& node : nodes) {
        if (node.type == 2 || node.type == 9) {
            if (node.sharedDataBlock) {
                if (!haveSharedStart) {
                    sharedStart = result.image.size();
                    for (unsigned i = 0; i < 8; ++i) {
                        result.image.push_back(static_cast<std::uint8_t>(i));
                    }
                    haveSharedStart = true;
                }
                node.blocksStart = sharedStart;
                node.blockSizes = {8u};
                continue;
            }

            if (node.fragment != 0xffffffffu) {
                continue;
            }

            if (node.fileSize == 0 && !node.data.empty()) {
                node.fileSize = node.data.size();
            }
            node.blocksStart = result.image.size();
            node.blockSizes.clear();
            std::size_t position = 0;
            while (position < node.data.size()) {
                const std::size_t amount = std::min<std::size_t>(blockSize, node.data.size() - position);
                result.image.insert(result.image.end(),
                                    node.data.begin() + static_cast<std::ptrdiff_t>(position),
                                    node.data.begin() + static_cast<std::ptrdiff_t>(position + amount));
                node.blockSizes.push_back(
                    static_cast<std::uint32_t>(amount) | 0x01000000u);
                position += amount;
            }
        }
    }

    std::vector<std::size_t> inodeOffsets(nodes.size(), 0);
    std::size_t inodeCursor = 0;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        inodeOffsets[i] = inodeCursor;
        inodeCursor += encodedInodeSize(nodes[i]);
    }

    std::vector<std::size_t> directoryOffsets(nodes.size(), 0);
    std::vector<std::size_t> directorySizes(nodes.size(), 0);
    result.directoryPayload.clear();
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].type != 1 && nodes[i].type != 8) {
            continue;
        }
        directoryOffsets[i] = result.directoryPayload.size();
        Bytes listing = makeDirectoryListing(nodes, i, inodeOffsets);
        // SquashFS includes three virtual bytes for "." and ".." in the
        // directory inode's file_size, but those bytes are not stored.
        directorySizes[i] = listing.size() + 3;
        result.directoryPayload.insert(
            result.directoryPayload.end(), listing.begin(), listing.end());
    }

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        Bytes encoded = encodeInode(
            nodes[i], 0, directorySizes[i], static_cast<std::uint32_t>(directoryOffsets[i]));
        if (encoded.size() != encodedInodeSize(nodes[i])) {
            throw std::runtime_error("test inode size calculation is inconsistent");
        }
        result.inodePayload.insert(result.inodePayload.end(), encoded.begin(), encoded.end());
    }

    if (result.inodePayload.size() > 8192 || result.directoryPayload.size() > 8192) {
        throw std::runtime_error("test metadata exceeds one metadata block");
    }

    result.inodeTableStart = result.image.size();
    appendU16(result.image, static_cast<std::uint16_t>(0x8000u | result.inodePayload.size()));
    result.image.insert(result.image.end(), result.inodePayload.begin(), result.inodePayload.end());

    result.directoryTableStart = result.image.size();
    if (!result.directoryPayload.empty()) {
        appendU16(result.image,
                  static_cast<std::uint16_t>(0x8000u | result.directoryPayload.size()));
        result.image.insert(
            result.image.end(), result.directoryPayload.begin(), result.directoryPayload.end());
    }

    std::uint64_t fragmentTableStart = 0xffffffffffffffffull;
    if (fragmentTablePresent || fragmentCount != 0) {
        fragmentTableStart = result.image.size();
        for (unsigned i = 0; i < 16; ++i) {
            result.image.push_back(0);
        }
    }

    const std::uint64_t bytesUsed = result.image.size();
    writeU32(result.image, 0, 0x73717368u);
    writeU32(result.image, 4, static_cast<std::uint32_t>(nodes.size()));
    writeU32(result.image, 8, 0);
    writeU32(result.image, 12, blockSize);
    writeU32(result.image, 16, fragmentCount);
    writeU16(result.image, 20, 1);
    std::uint16_t blockLog = 12;
    while ((1u << blockLog) < blockSize) {
        ++blockLog;
    }
    writeU16(result.image, 22, blockLog);
    writeU16(result.image, 24, 0);
    writeU16(result.image, 26, 0);
    writeU16(result.image, 28, 4);
    writeU16(result.image, 30, 0);
    writeU64(result.image, 32, inodeOffsets.front());
    writeU64(result.image, 40, bytesUsed);
    writeU64(result.image, 48, 0xffffffffffffffffull);
    writeU64(result.image, 56, 0xffffffffffffffffull);
    writeU64(result.image, 64, result.inodeTableStart);
    writeU64(result.image, 72, result.directoryTableStart);
    writeU64(result.image, 80, fragmentTableStart);
    writeU64(result.image, 88, 0xffffffffffffffffull);
    return result;
}

Node makeDirectory(std::uint32_t inodeNumber,
                   std::uint16_t type = 1,
                   std::uint16_t mode = 0040755) {
    Node node;
    node.type = type;
    node.mode = mode;
    node.inodeNumber = inodeNumber;
    return node;
}

Node makeRegular(std::uint32_t inodeNumber,
                 std::string data,
                 std::uint16_t type = 2,
                 std::uint16_t mode = 0100644) {
    Node node;
    node.type = type;
    node.mode = mode;
    node.inodeNumber = inodeNumber;
    node.data = Bytes(data.begin(), data.end());
    node.fileSize = node.data.size();
    return node;
}

Node makeSymlink(std::uint32_t inodeNumber,
                 std::string target,
                 std::uint16_t type = 3,
                 std::uint16_t mode = 0120777) {
    Node node;
    node.type = type;
    node.mode = mode;
    node.inodeNumber = inodeNumber;
    node.symlinkTarget = std::move(target);
    return node;
}

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void testValidImage() {
    std::vector<Node> nodes(3);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"hello", 1}, {"safe", 2}};
    nodes[1] = makeRegular(2, "hello");
    nodes[2] = makeSymlink(3, "hello");

    BuiltImage built = buildImage(nodes);
    squashfs::SquashFsInspector inspector;
    squashfs::InspectionSummary summary = inspector.inspect(built.image);
    check(summary.superblock_valid, "valid image superblock accepted");
    check(summary.tree_valid, "valid image tree traversed");
    check(summary.ok, "valid image has no errors");
    check(summary.admitted, "valid image admitted");
    check(summary.directories == 1, "valid image directory count");
    check(summary.regular_files == 1, "valid image regular-file count");
    check(summary.symlinks == 1, "valid image symlink count");
    check(summary.total_logical_bytes == 5, "valid image logical bytes");
    check(!summary.hasFinding(squashfs::FindingCode::SymlinkEscape),
          "valid relative symlink is not an escape");
}

void testEmptyRootDirectory() {
    std::vector<Node> nodes(1);
    nodes[0] = makeDirectory(1);
    const BuiltImage built = buildImage(nodes);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(built.image);
    check(summary.superblock_valid, "empty-root superblock accepted");
    check(summary.tree_valid, "empty root is a complete traversal");
    check(summary.ok, "empty root image accepted");
}

void testExtendedInodes() {
    std::vector<Node> nodes(4);
    nodes[0] = makeDirectory(1, 8);
    nodes[0].entries = {{"x", 1}, {"link", 2}, {"dev", 3}};
    nodes[1] = makeRegular(2, "x", 9);
    nodes[2] = makeSymlink(3, "x", 10);
    nodes[3].type = 11;
    nodes[3].mode = 0060600;
    nodes[3].inodeNumber = 4;

    BuiltImage built = buildImage(nodes);
    squashfs::SquashFsInspector inspector;
    squashfs::InspectionSummary summary = inspector.inspect(built.image);
    check(summary.superblock_valid, "extended-inode image superblock accepted");
    check(summary.tree_valid, "extended-inode image tree traversed");
    check(summary.ok, "extended-inode image has no errors");
    check(summary.directories == 1, "extended directory is counted");
    check(summary.regular_files == 1, "extended regular file is counted");
    check(summary.symlinks == 1, "extended symlink is counted");
    check(summary.device_nodes == 1, "extended device is counted");
    check(summary.hasFinding(squashfs::FindingCode::DeviceNode),
          "device node warning is emitted");
}

void testSuperblockFailures() {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"x", 1}};
    nodes[1] = makeRegular(2, "x");
    const BuiltImage valid = buildImage(nodes);
    squashfs::SquashFsInspector inspector;

    Bytes badMagic = valid.image;
    badMagic[0] = 0;
    auto magicSummary = inspector.inspect(badMagic);
    check(!magicSummary.superblock_valid, "bad magic rejected");
    check(magicSummary.hasFinding(squashfs::FindingCode::InvalidMagic),
          "bad magic finding emitted");

    Bytes badLog = valid.image;
    writeU16(badLog, 22, 11);
    auto logSummary = inspector.inspect(badLog);
    check(!logSummary.superblock_valid, "bad block_log rejected");
    check(logSummary.hasFinding(squashfs::FindingCode::BlockLogMismatch),
          "block_log mismatch finding emitted");

    Bytes badSize = valid.image;
    writeU32(badSize, 12, 8192);
    auto sizeSummary = inspector.inspect(badSize);
    check(!sizeSummary.superblock_valid, "block_size/block_log mismatch rejected");
    check(sizeSummary.hasFinding(squashfs::FindingCode::BlockLogMismatch),
          "block_size/block_log mismatch finding emitted");

    Bytes outOfRange = valid.image;
    writeU64(outOfRange, 40, outOfRange.size() + 1);
    auto rangeSummary = inspector.inspect(outOfRange);
    check(rangeSummary.hasFinding(squashfs::FindingCode::BytesUsedOutOfRange),
          "bytes_used beyond image rejected");

    Bytes overlap = valid.image;
    writeU64(overlap, 64, valid.directoryTableStart);
    auto overlapSummary = inspector.inspect(overlap);
    check(overlapSummary.hasFinding(squashfs::FindingCode::TableOverlap),
          "overlapping metadata tables rejected");
}

void testUnsafeDirectoryName(bool useNul) {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    const std::string name = useNul ? std::string("bad\0name", 8) : std::string("../evil");
    nodes[0].entries = {{name, 1}};
    nodes[1] = makeRegular(2, "x");
    const BuiltImage built = buildImage(nodes);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(built.image);
    check(!summary.ok, useNul ? "NUL directory name rejected" : "slash directory name rejected");
    check(summary.hasFinding(squashfs::FindingCode::PathTraversal),
          useNul ? "NUL name emits path traversal" : "dot-dot name emits path traversal");
}

void testDuplicateDirectoryName() {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"same", 1}, {"same", 1}};
    nodes[1] = makeRegular(2, "x");
    const BuiltImage built = buildImage(nodes);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(built.image);
    check(summary.hasFinding(squashfs::FindingCode::DuplicateDirectoryEntry),
          "duplicate directory entry detected");
    check(!summary.ok, "duplicate directory entry fails inspection");
}

void testDirectoryLoop() {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"loop", 1}};
    nodes[1] = makeDirectory(2);
    nodes[1].entries = {{"back", 0}};
    const BuiltImage built = buildImage(nodes);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(built.image);
    check(summary.hasFinding(squashfs::FindingCode::DirectoryLoop),
          "directory reference loop detected");
    check(!summary.ok, "directory loop rejected");
}

void testSymlinkEscapes() {
    auto inspectTarget = [](std::string target) {
        std::vector<Node> nodes(2);
        nodes[0] = makeDirectory(1);
        nodes[0].entries = {{"link", 1}};
        nodes[1] = makeSymlink(2, std::move(target));
        const BuiltImage built = buildImage(nodes);
        squashfs::SquashFsInspector inspector;
        return inspector.inspect(built.image);
    };

    auto absolute = inspectTarget("/etc/passwd");
    check(absolute.hasFinding(squashfs::FindingCode::SymlinkEscape),
          "absolute symlink target rejected");

    auto aboveRoot = inspectTarget("../../outside");
    check(aboveRoot.hasFinding(squashfs::FindingCode::SymlinkEscape),
          "relative symlink above root rejected");

    auto nulTarget = inspectTarget(std::string("safe\0../../outside", 19));
    check(nulTarget.hasFinding(squashfs::FindingCode::UnsafeSymlinkTarget),
          "NUL in symlink target rejected");
}

void testSafeRelativeSymlink() {
    std::vector<Node> nodes(4);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"hello", 1}, {"sub", 2}};
    nodes[1] = makeRegular(2, "hello");
    nodes[2] = makeDirectory(3);
    nodes[2].entries = {{"up", 3}};
    nodes[3] = makeSymlink(4, "../hello");
    const BuiltImage built = buildImage(nodes);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(built.image);
    check(summary.ok, "safe relative symlink accepted");
    check(!summary.hasFinding(squashfs::FindingCode::SymlinkEscape),
          "safe relative symlink does not escape");
}

void testFragments() {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"frag", 1}};
    nodes[1].type = 2;
    nodes[1].mode = 0100644;
    nodes[1].inodeNumber = 2;
    nodes[1].fileSize = 10;
    nodes[1].fragment = 1;
    const BuiltImage badIndex = buildImage(nodes, 4096, 0, false);
    squashfs::SquashFsInspector inspector;
    auto indexSummary = inspector.inspect(badIndex.image);
    check(indexSummary.hasFinding(squashfs::FindingCode::FragmentOutOfRange),
          "fragment index beyond fragment count rejected");

    nodes[1].fragment = 0;
    nodes[1].fragmentOffset = 4096;
    const BuiltImage badOffset = buildImage(nodes, 4096, 1, true);
    auto offsetSummary = inspector.inspect(badOffset.image);
    check(offsetSummary.hasFinding(squashfs::FindingCode::FragmentOffsetOutOfRange),
          "fragment offset beyond block_size rejected");
}

void testSharedBlockBomb() {
    std::vector<Node> nodes(3);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"a", 1}, {"b", 2}};
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        nodes[i].type = 2;
        nodes[i].mode = 0100644;
        nodes[i].inodeNumber = static_cast<std::uint32_t>(i + 1);
        nodes[i].fileSize = 4096;
        nodes[i].sharedDataBlock = true;
    }

    const BuiltImage built = buildImage(nodes);
    squashfs::InspectionPolicy policy;
    policy.max_expansion_ratio = 4.0;
    squashfs::SquashFsInspector inspector(policy);
    auto summary = inspector.inspect(built.image);
    check(summary.hasFinding(squashfs::FindingCode::SharedDataBlock),
          "shared physical data block detected");
    check(summary.hasFinding(squashfs::FindingCode::ExpansionRatioExceeded),
          "logical expansion ratio exceeded");
    check(summary.hasFinding(squashfs::FindingCode::BlockSharingBomb),
          "block-sharing bomb classified");
    check(!summary.ok, "block-sharing bomb rejected");
}

void testWeaponWarnings() {
    std::vector<Node> nodes(3);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"dev", 1}, {"suid", 2}};
    nodes[1].type = 5;
    nodes[1].mode = 0020600;
    nodes[1].inodeNumber = 2;
    nodes[2] = makeRegular(3, "x", 2, 0104755);
    const BuiltImage built = buildImage(nodes);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(built.image);
    check(summary.ok, "device and SUID findings are warnings");
    check(summary.admitted, "warnings admitted by default");
    check(summary.hasFinding(squashfs::FindingCode::DeviceNode),
          "device node warning emitted");
    check(summary.hasFinding(squashfs::FindingCode::PrivilegedMode),
          "SUID warning emitted");

    squashfs::InspectionPolicy strict;
    strict.treat_warnings_as_errors = true;
    squashfs::SquashFsInspector strictInspector(strict);
    auto strictSummary = strictInspector.inspect(built.image);
    check(strictSummary.ok, "strict warnings do not create parse errors");
    check(!strictSummary.admitted, "strict policy rejects warnings");
}

void testCompressedMetadata() {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"x", 1}};
    nodes[1] = makeRegular(2, "x");
    const BuiltImage built = buildImage(nodes);

    Bytes compressed = built.image;
    std::uint16_t header = static_cast<std::uint16_t>(
        compressed.at(built.inodeTableStart) |
        (static_cast<std::uint16_t>(compressed.at(built.inodeTableStart + 1)) << 8));
    writeU16(compressed, built.inodeTableStart, static_cast<std::uint16_t>(header & 0x7fff));

    squashfs::SquashFsInspector noCallback;
    auto missingSummary = noCallback.inspect(compressed);
    check(missingSummary.hasFinding(squashfs::FindingCode::UnsupportedCompression),
          "compressed metadata without callback fails closed");

    squashfs::SquashFsInspector callbackInspector;
    const Bytes expected = built.inodePayload;
    callbackInspector.setDecompressionCallback(
        [expected](std::uint16_t, const std::uint8_t*, std::size_t, std::size_t,
                   Bytes& output) {
            output = expected;
            return true;
        });
    auto callbackSummary = callbackInspector.inspect(compressed);
    check(callbackSummary.ok, "injected decompression callback is used");
    check(callbackSummary.admitted, "compressed metadata image admitted");

    Bytes oneByte = built.image;
    writeU16(oneByte, built.inodeTableStart, 1);
    squashfs::InspectionPolicy budget;
    budget.max_metadata_expansion_ratio = 2.0;
    squashfs::SquashFsInspector budgetInspector(budget);
    budgetInspector.setDecompressionCallback(
        [expected](std::uint16_t, const std::uint8_t*, std::size_t, std::size_t,
                   Bytes& output) {
            output = expected;
            return true;
        });
    auto budgetSummary = budgetInspector.inspect(oneByte);
    check(budgetSummary.hasFinding(squashfs::FindingCode::MetadataExpansionLimit),
          "compressed metadata expansion budget enforced");
}

void testEmptyMetadataBlock() {
    std::vector<Node> nodes(2);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"x", 1}};
    nodes[1] = makeRegular(2, "x");
    const BuiltImage built = buildImage(nodes);
    Bytes bad = built.image;
    writeU16(bad, built.inodeTableStart, 0x8000u);

    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(bad);
    check(summary.hasFinding(squashfs::FindingCode::MetadataBlockEmpty),
          "zero-length metadata block rejected");
}

void testTruncatedImage() {
    const Bytes shortImage(32, 0);
    squashfs::SquashFsInspector inspector;
    auto summary = inspector.inspect(shortImage);
    check(summary.hasFinding(squashfs::FindingCode::TruncatedImage),
          "short image rejected");
    check(!summary.ok, "short image is not admitted");
}

void testMutatedImagesDoNotCrash() {
    std::vector<Node> nodes(4);
    nodes[0] = makeDirectory(1);
    nodes[0].entries = {{"file", 1}, {"link", 2}, {"sub", 3}};
    nodes[1] = makeRegular(2, "content");
    nodes[2] = makeSymlink(3, "../file");
    nodes[3] = makeDirectory(4);
    nodes[3].entries = {{"back", 0}};
    const BuiltImage built = buildImage(nodes);

    std::mt19937 generator(0x5a17u);
    squashfs::SquashFsInspector inspector;
    for (unsigned iteration = 0; iteration < 2000; ++iteration) {
        Bytes mutated = built.image;
        const unsigned changes = 1 + generator() % 8;
        for (unsigned change = 0; change < changes; ++change) {
            const std::size_t position = generator() % mutated.size();
            mutated[position] ^= static_cast<std::uint8_t>(1u << (generator() % 8));
        }
        const auto summary = inspector.inspect(mutated);
        check(summary.image_size == mutated.size(), "mutated image summary size is stable");
    }
}

} // namespace

int main() {
    try {
        testValidImage();
        testEmptyRootDirectory();
        testExtendedInodes();
        testSuperblockFailures();
        testUnsafeDirectoryName(false);
        testUnsafeDirectoryName(true);
        testDuplicateDirectoryName();
        testDirectoryLoop();
        testSymlinkEscapes();
        testSafeRelativeSymlink();
        testFragments();
        testSharedBlockBomb();
        testWeaponWarnings();
        testCompressedMetadata();
        testEmptyMetadataBlock();
        testTruncatedImage();
        testMutatedImagesDoNotCrash();
    } catch (const std::exception& error) {
        std::cerr << "FATAL: " << error.what() << '\n';
        return 2;
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All SquashFS inspector tests passed\n";
    return 0;
}
