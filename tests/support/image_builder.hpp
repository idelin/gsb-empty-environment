#ifndef CRAMFS_GUARD_TEST_IMAGE_BUILDER_HPP
#define CRAMFS_GUARD_TEST_IMAGE_BUILDER_HPP

#include "cramfs_guard/cramfs_guard.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace cramfs_test {

using cramfs_guard::kCramFsMagic;
using cramfs_guard::kCramFsSignature;
using cramfs_guard::kCramFsSignatureLength;
using cramfs_guard::kInodeRecordSize;
using cramfs_guard::kInodeNamelenMask;
using cramfs_guard::kSuperRecordSize;
using cramfs_guard::kTypeDirectory;
using cramfs_guard::kTypeRegular;
using cramfs_guard::kTypeSymlink;
using cramfs_guard::kTypeCharDevice;

struct Node {
    enum class Type { Directory, Regular, Symlink, CharDevice };

    std::string name;
    Type type = Type::Directory;
    std::vector<Node> children;

    /// Explicit full mode; 0 means derive a sensible default from `type`.
    std::uint16_t mode = 0;
    std::uint16_t uid = 0;
    std::uint8_t gid = 0;

    /// Regular files: uncompressed size and per-block stored spans (one per
    /// 4096-byte block). Empty spans use deterministic realistic values.
    std::uint32_t uncompressedSize = 0;
    std::vector<std::uint32_t> blockSpans;

    /// Symlinks: target bytes (length = target.size() in the inode size).
    std::string target;

    /// Char/block devices: value stored in the 24-bit size/rdev field.
    std::uint32_t rdev = 0;
};

struct BuiltImage {
    std::vector<std::uint8_t> bytes;
    std::map<std::string, std::uint64_t> inodeOffset;   // path -> record offset
    std::map<std::string, std::uint64_t> dataOffset;    // path -> data offset
    std::map<std::string, std::uint64_t> bptOffset;     // regular files only
    std::map<std::string, std::vector<std::uint64_t>> blockEnds;
    std::map<std::string, std::uint64_t> targetOffset;  // symlinks only
    std::uint64_t rootInodeOffset = cramfs_guard::kRootInodeOffset;
    std::uint64_t rootStreamOffset = kSuperRecordSize;
    std::uint32_t declaredSize = 0;
    std::uint64_t nodeCount = 0;
};

/// Independent CRC-32/IEEE oracle used to seal test images (so the library
/// CRC implementation is checked against a separate implementation).
inline std::uint32_t independentCrc32(const std::uint8_t* data,
                                      std::size_t length) {
    static std::uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int b = 0; b < 8; ++b)
                c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < length; ++i)
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFU;
}

inline void putU32(std::vector<std::uint8_t>& buffer, std::uint64_t offset,
                   std::uint32_t value) {
    const std::size_t base = static_cast<std::size_t>(offset);
    buffer[base + 0] = static_cast<std::uint8_t>(value & 0xFFU);
    buffer[base + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    buffer[base + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    buffer[base + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

inline std::uint32_t getU32(const std::vector<std::uint8_t>& buffer,
                             std::uint64_t offset) {
    const std::size_t base = static_cast<std::size_t>(offset);
    return static_cast<std::uint32_t>(buffer[base + 0]) |
           (static_cast<std::uint32_t>(buffer[base + 1]) << 8) |
           (static_cast<std::uint32_t>(buffer[base + 2]) << 16) |
           (static_cast<std::uint32_t>(buffer[base + 3]) << 24);
}

inline void putU16(std::vector<std::uint8_t>& buffer, std::uint64_t offset,
                   std::uint16_t value) {
    const std::size_t base = static_cast<std::size_t>(offset);
    buffer[base + 0] = static_cast<std::uint8_t>(value & 0xFFU);
    buffer[base + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

inline std::uint64_t alignUp4(std::uint64_t value) { return (value + 3U) & ~3ULL; }

inline std::uint32_t nameWordsFor(const std::string& name) {
    return static_cast<std::uint32_t>((name.size() + 3) / 4);
}

inline std::uint32_t strideFor(const Node& node) {
    return static_cast<std::uint32_t>(kInodeRecordSize +
                                      nameWordsFor(node.name) * 4);
}

inline std::uint32_t directoryStreamSize(const Node& directory) {
    std::uint32_t total = 0;
    for (const Node& child : directory.children) total += strideFor(child);
    return total;
}

inline std::uint16_t defaultMode(const Node& node) {
    if (node.mode != 0) return node.mode;
    switch (node.type) {
        case Node::Type::Directory: return 0x41ED;  // S_IFDIR | 0755
        case Node::Type::Regular: return 0x81A4;     // S_IFREG | 0644
        case Node::Type::Symlink: return 0xA1FF;      // S_IFLNK | 0777
        case Node::Type::CharDevice: return 0x21B6;  // S_IFCHR | 0666
    }
    return 0;
}

class ImageBuilder {
public:
    ImageBuilder& setTree(Node root) {
        root_ = std::move(root);
        return *this;
    }

    BuiltImage build() const {
        BuiltImage image;
        image.inodeOffset["/"] = cramfs_guard::kRootInodeOffset;
        image.dataOffset["/"] = kSuperRecordSize;

        LayoutNode rootLayout;
        rootLayout.node = &root_;
        rootLayout.path = "/";
        rootLayout.inodeOff = cramfs_guard::kRootInodeOffset;
        rootLayout.namelenWords = 0;
        rootLayout.nameRec = 0;
        rootLayout.streamOff = kSuperRecordSize;
        rootLayout.streamSize = directoryStreamSize(root_);

        std::uint64_t cursor = kSuperRecordSize + rootLayout.streamSize;
        layoutDirectory(rootLayout, rootLayout.streamOff,
                        rootLayout.streamSize, cursor, image);

        image.bytes.assign(static_cast<std::size_t>(cursor), 0);
        image.declaredSize = static_cast<std::uint32_t>(cursor);

        serializeSuper(image.bytes, static_cast<std::uint32_t>(cursor),
                       rootLayout);
        serializeDirectory(rootLayout, image.bytes, image);
        collectMaps(rootLayout, image);

        sealCrc(image.bytes);
        return image;
    }

    // ---- mutation helpers (operate on BuiltImage::bytes) ------------------

    static void patchByte(std::vector<std::uint8_t>& bytes, std::uint64_t off,
                          std::uint8_t value) {
        bytes[static_cast<std::size_t>(off)] = value;
    }

    static void resealCrc(std::vector<std::uint8_t>& bytes) { sealCrc(bytes); }

    static void setDeclaredSize(std::vector<std::uint8_t>& bytes,
                                std::uint32_t size, bool reseal = true) {
        putU32(bytes, 4, size);
        if (reseal) sealCrc(bytes);
    }

    static void setInodeOffsetUnits(std::vector<std::uint8_t>& bytes,
                                    std::uint64_t inodeOff,
                                    std::uint32_t units) {
        std::uint32_t word2 = getU32(bytes, inodeOff + 8);
        word2 = (word2 & kInodeNamelenMask) |
                ((units & cramfs_guard::kInodeOffsetFieldMask)
                 << cramfs_guard::kInodeOffsetFieldShift);
        putU32(bytes, inodeOff + 8, word2);
    }

    static std::uint32_t getInodeOffsetUnits(
            const std::vector<std::uint8_t>& bytes, std::uint64_t inodeOff) {
        return (getU32(bytes, inodeOff + 8) >>
                cramfs_guard::kInodeOffsetFieldShift) &
               cramfs_guard::kInodeOffsetFieldMask;
    }

    static void setInodeSize(std::vector<std::uint8_t>& bytes,
                             std::uint64_t inodeOff, std::uint32_t size) {
        std::uint32_t word1 = getU32(bytes, inodeOff + 4);
        word1 = (word1 & 0xFF000000U) | (size & cramfs_guard::kInodeSizeMask);
        putU32(bytes, inodeOff + 4, word1);
    }

    static void setNamelenWords(std::vector<std::uint8_t>& bytes,
                                std::uint64_t inodeOff, std::uint32_t words) {
        std::uint32_t word2 = getU32(bytes, inodeOff + 8);
        word2 = (word2 & 0xFFFFFFC0U) | (words & kInodeNamelenMask);
        putU32(bytes, inodeOff + 8, word2);
    }

    static void patchBlockPointer(std::vector<std::uint8_t>& bytes,
                                  std::uint64_t bptOff, std::uint32_t index,
                                  std::uint32_t rawValue) {
        putU32(bytes, bptOff + static_cast<std::uint64_t>(index) * 4,
               rawValue);
    }

private:
    struct LayoutNode {
        const Node* node = nullptr;
        std::string path;
        std::uint64_t inodeOff = 0;
        std::uint32_t namelenWords = 0;
        std::uint64_t nameRec = 0;
        std::uint64_t streamOff = 0;
        std::uint32_t streamSize = 0;
        std::uint64_t bptOff = 0;
        std::uint32_t blockCount = 0;
        std::uint64_t targetOff = 0;
        std::vector<std::uint64_t> blockEnds;
        std::vector<LayoutNode> children;
    };

    Node root_;

    static void sealCrc(std::vector<std::uint8_t>& bytes) {
        if (bytes.size() < kSuperRecordSize) return;
        std::uint8_t record[kSuperRecordSize];
        std::memcpy(record, bytes.data(), kSuperRecordSize);
        record[cramfs_guard::kFsidCrcOffset + 0] = 0;
        record[cramfs_guard::kFsidCrcOffset + 1] = 0;
        record[cramfs_guard::kFsidCrcOffset + 2] = 0;
        record[cramfs_guard::kFsidCrcOffset + 3] = 0;
        const std::uint32_t crc = independentCrc32(record, kSuperRecordSize);
        putU32(bytes, cramfs_guard::kFsidCrcOffset, crc);
    }

    static std::string joinPath(const std::string& parent,
                                 const std::string& name) {
        if (parent == "/") return "/" + name;
        return parent + "/" + name;
    }

    void layoutPayload(LayoutNode& node, std::uint64_t& cursor,
                        BuiltImage& image) const {
        const Node& model = *node.node;
        switch (model.type) {
            case Node::Type::Directory: {
                node.streamSize = directoryStreamSize(model);
                node.streamOff = alignUp4(cursor);
                cursor = node.streamOff + node.streamSize;
                layoutDirectory(node, node.streamOff, node.streamSize, cursor,
                                 image);
                break;
            }
            case Node::Type::Regular: {
                const std::uint32_t size = model.uncompressedSize;
                if (size == 0) {
                    node.blockCount = 0;
                    node.bptOff = 0;
                    break;
                }
                node.blockCount = (size + cramfs_guard::kDefaultBlockSize - 1) /
                                   cramfs_guard::kDefaultBlockSize;
                const std::uint64_t tableBytes =
                    static_cast<std::uint64_t>(node.blockCount) * 4;
                node.bptOff = alignUp4(cursor);
                cursor = node.bptOff + tableBytes;
                std::uint64_t dataCursor = cursor;
                for (std::uint32_t i = 0; i < node.blockCount; ++i) {
                    std::uint32_t span;
                    if (i < model.blockSpans.size()) {
                        span = model.blockSpans[i];
                    } else {
                        const std::uint64_t uncompressed =
                            std::min<std::uint64_t>(
                                cramfs_guard::kDefaultBlockSize,
                                size - static_cast<std::uint64_t>(i) *
                                           cramfs_guard::kDefaultBlockSize);
                        span = static_cast<std::uint32_t>(
                            alignUp4(std::max<std::uint64_t>(16, uncompressed / 8)));
                    }
                    if (span == 0) span = 4;
                    span = static_cast<std::uint32_t>(alignUp4(span));
                    const std::uint64_t end = dataCursor + span;
                    node.blockEnds.push_back(end);
                    dataCursor = end;
                    cursor = end;
                }
                break;
            }
            case Node::Type::Symlink: {
                node.targetOff = alignUp4(cursor);
                cursor = node.targetOff + model.target.size();
                break;
            }
            case Node::Type::CharDevice:
                break;
        }
        (void)image;
    }

    void layoutDirectory(LayoutNode& directory, std::uint64_t streamOff,
                         std::uint32_t streamSize, std::uint64_t& cursor,
                         BuiltImage& image) const {
        directory.streamOff = streamOff;
        directory.streamSize = streamSize;
        std::uint64_t recordCursor = streamOff;
        for (const Node& childModel : directory.node->children) {
            LayoutNode child;
            child.node = &childModel;
            child.path = joinPath(directory.path, childModel.name);
            child.inodeOff = recordCursor;
            child.namelenWords = nameWordsFor(childModel.name);
            child.nameRec = static_cast<std::uint64_t>(child.namelenWords) * 4;
            recordCursor += kInodeRecordSize + child.nameRec;
            ++image.nodeCount;
            layoutPayload(child, cursor, image);
            directory.children.push_back(std::move(child));
        }
    }

    static void writeInode(std::vector<std::uint8_t>& bytes,
                           std::uint64_t offset, std::uint16_t mode,
                           std::uint16_t uid, std::uint8_t gid,
                           std::uint32_t size, std::uint32_t namelenWords,
                           std::uint32_t offsetUnits) {
        putU32(bytes, offset + 0,
               static_cast<std::uint32_t>(mode) |
                   (static_cast<std::uint32_t>(uid) << 16));
        putU32(bytes, offset + 4,
               (size & cramfs_guard::kInodeSizeMask) |
                   (static_cast<std::uint32_t>(gid) << 24));
        putU32(bytes, offset + 8,
               (namelenWords & kInodeNamelenMask) |
                   ((offsetUnits & cramfs_guard::kInodeOffsetFieldMask)
                    << cramfs_guard::kInodeOffsetFieldShift));
    }

    void serializeSuper(std::vector<std::uint8_t>& bytes,
                        std::uint32_t totalSize,
                        const LayoutNode& root) const {
        putU32(bytes, 0, kCramFsMagic);
        putU32(bytes, 4, totalSize);
        putU32(bytes, 8, 0x00000003U);  // FSID_VERSION_2 | SORTED_DIRS
        putU32(bytes, 12, 0);           // future
        std::memcpy(bytes.data() + 16, kCramFsSignature,
                    kCramFsSignatureLength);
        putU32(bytes, cramfs_guard::kFsidCrcOffset, 0);
        putU32(bytes, 36, 2);           // version / edition

        writeInode(bytes, cramfs_guard::kRootInodeOffset,
                   defaultMode(*root.node), root.node->uid, root.node->gid,
                   root.streamSize, 0,
                   static_cast<std::uint32_t>(root.streamOff >>
                                               cramfs_guard::kOffsetUnitShift));
    }

    void serializeDirectory(const LayoutNode& directory,
                            std::vector<std::uint8_t>& bytes,
                            BuiltImage& image) const {
        for (const LayoutNode& child : directory.children) {
            const Node& model = *child.node;
            std::uint32_t sizeField = 0;
            std::uint32_t offsetUnits = 0;
            switch (model.type) {
                case Node::Type::Directory:
                    sizeField = child.streamSize;
                    offsetUnits = static_cast<std::uint32_t>(
                        child.streamOff >> cramfs_guard::kOffsetUnitShift);
                    break;
                case Node::Type::Regular:
                    sizeField = model.uncompressedSize;
                    offsetUnits = static_cast<std::uint32_t>(
                        child.bptOff >> cramfs_guard::kOffsetUnitShift);
                    for (std::uint32_t i = 0; i < child.blockEnds.size(); ++i) {
                        putU32(bytes,
                               child.bptOff + static_cast<std::uint64_t>(i) * 4,
                               static_cast<std::uint32_t>(child.blockEnds[i]));
                    }
                    break;
                case Node::Type::Symlink:
                    sizeField = static_cast<std::uint32_t>(model.target.size());
                    offsetUnits = static_cast<std::uint32_t>(
                        child.targetOff >> cramfs_guard::kOffsetUnitShift);
                    std::memcpy(bytes.data() + static_cast<std::size_t>(child.targetOff),
                                model.target.data(), model.target.size());
                    break;
                case Node::Type::CharDevice:
                    sizeField = model.rdev;
                    offsetUnits = 0;
                    break;
            }

            writeInode(bytes, child.inodeOff, defaultMode(model), model.uid,
                       model.gid, sizeField, child.namelenWords, offsetUnits);
            std::memcpy(bytes.data() +
                            static_cast<std::size_t>(child.inodeOff +
                                                       kInodeRecordSize),
                        model.name.data(), model.name.size());

            if (model.type == Node::Type::Directory) {
                serializeDirectory(child, bytes, image);
            }
        }
    }

    void collectMaps(const LayoutNode& directory, BuiltImage& image) const {
        for (const LayoutNode& child : directory.children) {
            image.inodeOffset[child.path] = child.inodeOff;
            const Node& model = *child.node;
            switch (model.type) {
                case Node::Type::Directory:
                    image.dataOffset[child.path] = child.streamOff;
                    collectMaps(child, image);
                    break;
                case Node::Type::Regular:
                    image.dataOffset[child.path] = child.bptOff;
                    image.bptOffset[child.path] = child.bptOff;
                    image.blockEnds[child.path] = child.blockEnds;
                    break;
                case Node::Type::Symlink:
                    image.dataOffset[child.path] = child.targetOff;
                    image.targetOffset[child.path] = child.targetOff;
                    break;
                case Node::Type::CharDevice:
                    image.dataOffset[child.path] = 0;
                    break;
            }
        }
    }
};

/// Low-level writer for hand-crafted adversarial layouts (overlap fixtures).
class RawCramfs {
public:
    explicit RawCramfs(std::size_t size = 1024) : bytes_(size, 0) {}

    std::vector<std::uint8_t>& bytes() { return bytes_; }
    const std::vector<std::uint8_t>& bytes() const { return bytes_; }
    void resize(std::size_t size) { bytes_.resize(size, 0); }

    void u8(std::uint64_t off, std::uint8_t value) {
        bytes_[static_cast<std::size_t>(off)] = value;
    }
    void u16(std::uint64_t off, std::uint16_t value) {
        putU16(bytes_, off, value);
    }
    void u32(std::uint64_t off, std::uint32_t value) {
        putU32(bytes_, off, value);
    }
    void writeBytes(std::uint64_t off, const void* data, std::size_t length) {
        std::memcpy(bytes_.data() + static_cast<std::size_t>(off), data, length);
    }
    void writeName(std::uint64_t off, const std::string& name) {
        writeBytes(off, name.data(), name.size());
    }
    void inode(std::uint64_t off, std::uint16_t mode, std::uint32_t size,
               std::uint32_t namelenWords, std::uint32_t offsetUnits,
               std::uint16_t uid = 0, std::uint8_t gid = 0) {
        cramfs_test::putU32(bytes_, off + 0,
                             static_cast<std::uint32_t>(mode) |
                                 (static_cast<std::uint32_t>(uid) << 16));
        cramfs_test::putU32(bytes_, off + 4,
                             (size & cramfs_guard::kInodeSizeMask) |
                                 (static_cast<std::uint32_t>(gid) << 24));
        cramfs_test::putU32(
            bytes_, off + 8,
            (namelenWords & cramfs_guard::kInodeNamelenMask) |
                ((offsetUnits & cramfs_guard::kInodeOffsetFieldMask)
                 << cramfs_guard::kInodeOffsetFieldShift));
    }
    void sealSuper(std::uint32_t totalSize) {
        u32(0, kCramFsMagic);
        u32(4, totalSize);
        u32(8, 0x3);
        u32(12, 0);
        writeBytes(16, kCramFsSignature, kCramFsSignatureLength);
        u32(cramfs_guard::kFsidCrcOffset, 0);
        u32(36, 2);
        ImageBuilder::resealCrc(bytes_);
    }

private:
    std::vector<std::uint8_t> bytes_;
};

// ---------------------------------------------------------------------------
// Ready-made tree scenarios
// ---------------------------------------------------------------------------

inline Node makeDefaultTree() {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;

    Node bin;
    bin.name = "bin";
    bin.type = Node::Type::Directory;
    Node sh;
    sh.name = "sh";
    sh.type = Node::Type::Regular;
    sh.mode = 0x81ED;  // S_IFREG | 0755
    sh.uncompressedSize = 4096;
    sh.blockSpans = {512};
    Node ls;
    ls.name = "ls";
    ls.type = Node::Type::Regular;
    ls.mode = 0x81ED;
    ls.uncompressedSize = 8192;
    ls.blockSpans = {400, 384};
    Node shLink;
    shLink.name = "sh.link";
    shLink.type = Node::Type::Symlink;
    shLink.target = "sh";
    Node busybox;
    busybox.name = "busybox";
    busybox.type = Node::Type::Symlink;
    busybox.target = "/bin/sh";
    bin.children = {sh, ls, shLink, busybox};

    Node etc;
    etc.name = "etc";
    etc.type = Node::Type::Directory;
    Node passwd;
    passwd.name = "passwd";
    passwd.type = Node::Type::Regular;
    passwd.uncompressedSize = 128;
    passwd.blockSpans = {64};
    Node passwdLink;
    passwdLink.name = "passwd.link";
    passwdLink.type = Node::Type::Symlink;
    passwdLink.target = "passwd";
    etc.children = {passwd, passwdLink};

    Node lib;
    lib.name = "lib";
    lib.type = Node::Type::Directory;
    Node libc;
    libc.name = "libc.so.1";
    libc.type = Node::Type::Regular;
    libc.uncompressedSize = 4096;
    libc.blockSpans = {768};
    lib.children = {libc};

    Node dev;
    dev.name = "dev";
    dev.type = Node::Type::Directory;
    Node nullDevice;
    nullDevice.name = "null";
    nullDevice.type = Node::Type::CharDevice;
    nullDevice.rdev = 0x0103;
    dev.children = {nullDevice};

    Node evil;
    evil.name = "evil";
    evil.type = Node::Type::Directory;
    Node okLink;
    okLink.name = "ok";
    okLink.type = Node::Type::Symlink;
    okLink.target = "../etc/passwd";
    evil.children = {okLink};

    root.children = {bin, etc, lib, dev, evil};
    return root;
}

inline BuiltImage buildDefaultImage() {
    ImageBuilder builder;
    builder.setTree(makeDefaultTree());
    return builder.build();
}

/// Tree used by the sibling-offset ring test:
///   /ringA/ringC  and  /ringB/ringD  are directories whose offsets are
///   cross-patched so traversal re-enters ringC's record.
inline Node makeRingTree() {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;

    Node ringA;
    ringA.name = "ringA";
    ringA.type = Node::Type::Directory;
    Node ringC;
    ringC.name = "ringC";
    ringC.type = Node::Type::Directory;
    Node cFile;
    cFile.name = "c.txt";
    cFile.type = Node::Type::Regular;
    cFile.uncompressedSize = 64;
    cFile.blockSpans = {16};
    ringC.children = {cFile};
    ringA.children = {ringC};

    Node ringB;
    ringB.name = "ringB";
    ringB.type = Node::Type::Directory;
    Node ringD;
    ringD.name = "ringD";
    ringD.type = Node::Type::Directory;
    Node dFile;
    dFile.name = "d.txt";
    dFile.type = Node::Type::Regular;
    dFile.uncompressedSize = 64;
    dFile.blockSpans = {16};
    ringD.children = {dFile};
    ringB.children = {ringD};

    root.children = {ringA, ringB};
    return root;
}

inline Node makeEscapeTree(const std::string& target) {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;
    Node evil;
    evil.name = "evil";
    evil.type = Node::Type::Directory;
    Node link;
    link.name = "link";
    link.type = Node::Type::Symlink;
    link.target = target;
    evil.children = {link};
    root.children = {evil};
    return root;
}

}  // namespace cramfs_test

#endif
