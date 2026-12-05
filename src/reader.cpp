#include "common.hpp"
#include "reader.hpp"

#include <algorithm>
#include <cstring>

namespace isorr {

namespace {
constexpr uint8_t kTypePvd = 1;
constexpr uint8_t kTypeTerminator = 255;
constexpr uint32_t kPvdSector = 16;
}  // namespace

TreeReader::TreeReader(const BlockDevice& device) : device_(device) {}

bool TreeReader::open(std::string& err) {
    volumeBlocks_ = device_.blockCount();
    if (volumeBlocks_ < 18) {
        err = "image too small for a Primary Volume Descriptor";
        return false;
    }
    suspParser_ = std::make_unique<SuspParser>(device_, volumeBlocks_);
    return readPvd(err);
}

bool TreeReader::readPvd(std::string& err) {
    std::vector<uint8_t> pvd(kBlockSize);
    if (!device_.readBlocks(kPvdSector, 1, pvd.data())) {
        err = "cannot read PVD sector";
        return false;
    }
    if (pvd[0] != kTypePvd) {
        err = "volume descriptor type 16 is not a PVD";
        return false;
    }
    static const uint8_t kMagic[5] = {'C', 'D', '0', '0', '1'};
    if (std::memcmp(pvd.data() + 1, kMagic, 5) != 0) {
        err = "invalid CD001 magic";
        return false;
    }
    if (pvd[6] != 1) {
        err = "unsupported ECMA-119 version";
        return false;
    }
    uint32_t volumeSpace = 0;
    if (!rd32both(pvd.data() + 80, volumeSpace)) {
        err = "PVD volume space size endian mismatch";
        return false;
    }
    uint16_t volumeSetSize = 0;
    uint16_t volumeSeq = 0;
    uint16_t logicalBlockSize = 0;
    if (!rd16both(pvd.data() + 120, volumeSetSize) || volumeSetSize != 1) {
        err = "multi-volume sets are not supported";
        return false;
    }
    if (!rd16both(pvd.data() + 124, volumeSeq) || volumeSeq != 1) {
        err = "unexpected volume sequence number";
        return false;
    }
    if (!rd16both(pvd.data() + 128, logicalBlockSize) ||
        logicalBlockSize != kBlockSize) {
        err = "logical block size is not 2048";
        return false;
    }
    uint32_t tableL = rd32le(pvd.data() + 140);
    uint32_t optTableL = rd32le(pvd.data() + 144);
    uint32_t tableM = rd32be(pvd.data() + 148);
    uint32_t optTableM = rd32be(pvd.data() + 152);
    (void)optTableL;
    (void)optTableM;
    pathTableL_ = tableL;
    pathTableM_ = tableM;
    if (tableL == 0 || tableM == 0) {
        err = "path table location missing";
        return false;
    }
    const uint8_t* root = pvd.data() + 156;
    if (root[0] != 34) {
        err = "root directory record must be exactly 34 bytes";
        return false;
    }
    if (!rd32both(root + 2, rootLba_) || !rd32both(root + 10, rootBytes_)) {
        err = "root record both-byte-order fields disagree";
        return false;
    }
    if ((root[25] & kFlagDirectory) == 0) {
        err = "root record is not a directory";
        return false;
    }
    uint32_t pathTableBlocks = 0;
    if (!rd32both(pvd.data() + 132, pathTableBlocks)) {
        err = "PVD path table size endian mismatch";
        return false;
    }
    (void)pathTableBlocks;
    if (volumeSpace != volumeBlocks_) {
        err = "PVD volume space size does not match image";
        return false;
    }
    uint64_t rootEnd = static_cast<uint64_t>(rootLba_) +
                       bytesToBlocksCeil(rootBytes_);
    if (rootEnd > volumeBlocks_) {
        err = "root directory extent out of bounds";
        return false;
    }
    // Sanity-check the volume descriptor terminator at sector 17.
    std::vector<uint8_t> term(kBlockSize);
    if (device_.readBlocks(17, 1, term.data()) &&
        (term[0] != kTypeTerminator ||
         std::memcmp(term.data() + 1, kMagic, 5) != 0)) {
        err = "volume descriptor set terminator invalid";
        return false;
    }
    return true;
}

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        size_t start = i;
        while (i < path.size() && path[i] != '/') ++i;
        if (i > start) parts.push_back(path.substr(start, i - start));
    }
    return parts;
}

std::string isoFallbackName(const uint8_t* id, uint8_t len) {
    if (len == 1 && id[0] == 0) return ".";
    if (len == 1 && id[0] == 1) return "..";
    std::string name(reinterpret_cast<const char*>(id), len);
    // Strip the ISO ";1" version suffix for regular files.
    size_t semi = name.find(';');
    if (semi != std::string::npos) name.resize(semi);
    return name;
}

bool TreeReader::readRecordChain(uint32_t lba, uint32_t pos,
                                 std::vector<uint8_t>& block,
                                 RawRecord& rec, uint32_t& nextLba,
                                 uint32_t& nextPos, std::string& err) const {
    if (pos >= kBlockSize) {
        err = "record position past sector boundary";
        return false;
    }
    uint8_t firstLen = block[pos];
    if (firstLen < 34) {
        err = "directory record shorter than 34 bytes";
        return false;
    }
    if (pos + firstLen > kBlockSize) {
        err = "directory record crosses a sector boundary";
        return false;
    }
    const uint8_t* first = block.data() + pos;
    rec = RawRecord();
    rec.flags = first[25];
    if (!rd32both(first + 2, rec.dataLba) ||
        !rd32both(first + 10, rec.dataBytes)) {
        err = "directory record both-byte-order fields disagree";
        return false;
    }
    rec.extents.push_back(Extent{rec.dataLba, rec.dataBytes});
    rec.body.assign(first, first + firstLen);
    rec.recordLen = firstLen;

    bool more = (rec.flags & kFlagMultiExtent) != 0;
    uint32_t curPos = pos + firstLen;
    while (more) {
        ++readerStats_.multiExtentMerges;
        // Skip zero padding to the next 2048-byte sector start.
        if (curPos >= kBlockSize || block[curPos] == 0) {
            lba += 1;
            if (!device_.readBlocks(lba, 1, block.data())) {
                err = "multi-extent continuation sector read failed";
                return false;
            }
            curPos = 0;
        }
        uint8_t len = block[curPos];
        if (len < 34) {
            err = "continuation record shorter than 34 bytes";
            return false;
        }
        if (curPos + len > kBlockSize) {
            err = "continuation record crosses a sector boundary";
            return false;
        }
        const uint8_t* part = block.data() + curPos;
        uint8_t partFlags = part[25];
        uint32_t partLba = 0;
        uint32_t partBytes = 0;
        if (!rd32both(part + 2, partLba) || !rd32both(part + 10, partBytes)) {
            err = "continuation record endian mismatch";
            return false;
        }
        rec.extents.push_back(Extent{partLba, partBytes});
        rec.body.assign(part, part + len);
        rec.recordLen = len;
        more = (partFlags & kFlagMultiExtent) != 0;
        curPos += len;
    }
    nextLba = lba;
    nextPos = curPos;
    return true;
}

void TreeReader::syncSuspStats() const {
    readerStats_.ceEntriesFollowed = suspParser_->stats().ceEntriesFollowed;
    readerStats_.maxCeChainDepth = suspParser_->stats().maxCeChainDepth;
    readerStats_.suspSpSeen = suspParser_->stats().suspSpSeen;
}

bool TreeReader::fillNode(const RawRecord& rec, DirNode& node,
                          std::string& err) const {
    node = DirNode();
    if (!suspParser_->parseRecord(rec.body.data(), rec.recordLen,
                                  node.susp, err)) {
        return false;
    }
    syncSuspStats();
    node.extents = rec.extents;
    const SuspData& s = node.susp;
    bool isDir = (rec.flags & kFlagDirectory) != 0;
    if (s.hasSl) {
        node.stat.type = NodeType::Symlink;
    } else if (isDir) {
        node.stat.type = NodeType::Directory;
    } else {
        node.stat.type = NodeType::File;
    }
    if (s.hasPx) {
        node.stat.mode = s.mode;
        node.stat.uid = s.uid;
        node.stat.gid = s.gid;
        node.stat.nlink = s.nlink;
    } else {
        node.stat.mode = isDir ? 0555u : 0444u;
        node.stat.nlink = 1;
    }
    node.stat.relocated = s.hasRe;
    node.stat.clLba = s.hasCl ? s.clLba : 0;
    node.stat.plLba = s.hasPl ? s.plLba : 0;
    node.stat.firstLba = rec.extents.front().lba;
    uint64_t total = 0;
    for (const Extent& e : rec.extents) total += e.bytes;
    node.stat.size = total;
    return true;
}

bool TreeReader::probeRe(uint32_t dataLba, bool& hidden) const {
    std::vector<uint8_t> block(kBlockSize);
    if (!device_.readBlocks(dataLba, 1, block.data())) return false;
    uint8_t len = block[0];
    if (len < 34) return false;
    SuspData s;
    std::string err;
    if (!suspParser_->parseRecord(block.data(), len, s, err)) return false;
    syncSuspStats();
    hidden = s.hasRe;
    return true;
}

bool TreeReader::buildDir(uint32_t dataLba, CachedDir& cache) const {
    cache = CachedDir();
    std::vector<uint8_t> block(kBlockSize);
    if (!device_.readBlocks(dataLba, 1, block.data())) {
        lastErr_ = "directory sector read failed";
        return false;
    }
    uint32_t lba = dataLba;
    uint32_t pos = 0;
    bool sawDot = false;
    bool sawDotDot = false;
    uint32_t dotBytes = 0;
    bool gotDotBytes = false;
    while (true) {
        if (gotDotBytes &&
            (static_cast<uint64_t>(lba) - dataLba) * kBlockSize + pos >=
                dotBytes) {
            break;
        }
        bool atPadding = pos >= kBlockSize || block[pos] == 0;
        if (atPadding) {
            uint64_t consumed =
                (static_cast<uint64_t>(lba) - dataLba) * kBlockSize + pos;
            if (consumed >= dotBytes) break;
            // A zero length byte marks unused space; continue on the next
            // 2048-byte sector until the directory extent is exhausted.
            lba += 1;
            pos = 0;
            if (static_cast<uint64_t>(lba - dataLba) * kBlockSize >= dotBytes) {
                break;
            }
            if (!device_.readBlocks(lba, 1, block.data())) {
                lastErr_ = "directory continuation sector read failed";
                return false;
            }
            continue;
        }
        RawRecord rec;
        uint32_t nextLba = lba;
        uint32_t nextPos = pos;
        std::string err;
        if (!readRecordChain(lba, pos, block, rec, nextLba, nextPos, err)) {
            lastErr_ = err;
            return false;
        }
        uint8_t idLen = rec.body[32];
        const uint8_t* id = rec.body.data() + 33;
        if (idLen == 1 && id[0] == 0) {
            sawDot = true;
            dotBytes = rec.dataBytes;
            gotDotBytes = true;
        } else if (idLen == 1 && id[0] == 1) {
            sawDotDot = true;
        } else {
            CachedDir::CachedEntry entry;
            if (!fillNode(rec, entry.node, err)) {
                lastErr_ = err;
                return false;
            }
            if (entry.node.susp.hasNm) {
                entry.name = entry.node.susp.nm;
            } else {
                entry.name = isoFallbackName(id, idLen);
            }
            if (entry.node.stat.type == NodeType::Directory &&
                !entry.node.susp.hasRe && !entry.node.susp.hasCl) {
                bool hidden = false;
                if (probeRe(rec.extents.front().lba, hidden) && hidden) {
                    entry.node.stat.relocated = true;
                    entry.node.reHidden = true;
                }
            }
            if (entry.node.susp.hasRe) {
                entry.node.reHidden = true;
            }
            if (!entry.node.reHidden) {
                size_t idx = cache.entries.size();
                cache.index[entry.name] = idx;
                cache.entries.push_back(std::move(entry));
            }
        }
        lba = nextLba;
        pos = nextPos;
    }
    if (!sawDot || !sawDotDot) {
        lastErr_ = "directory missing '.' or '..' record";
        return false;
    }
    return true;
}

const TreeReader::CachedDir* TreeReader::getDir(uint32_t dataLba) const {
    auto it = dirCache_.find(dataLba);
    if (it != dirCache_.end()) return it->second.get();
    auto cache = std::make_unique<CachedDir>();
    if (!buildDir(dataLba, *cache)) return nullptr;
    CachedDir* ptr = cache.get();
    dirCache_[dataLba] = std::move(cache);
    return ptr;
}

bool TreeReader::rootNode(DirNode& node) const {
    std::vector<uint8_t> block(kBlockSize);
    if (!device_.readBlocks(rootLba_, 1, block.data())) return false;
    uint8_t len = block[0];
    if (len < 34) return false;
    RawRecord rec;
    rec.flags = block[25];
    rd32both(block.data() + 2, rec.dataLba);
    rd32both(block.data() + 10, rec.dataBytes);
    rec.extents.push_back(Extent{rec.dataLba, rec.dataBytes});
    rec.body.assign(block.data(), block.data() + len);
    rec.recordLen = len;
    std::string err;
    if (!fillNode(rec, node, err)) {
        lastErr_ = err;
        return false;
    }
    node.stat.type = NodeType::Directory;
    node.stat.size = rootBytes_;
    return true;
}

bool TreeReader::lookup(const std::string& path, DirNode& out) const {
    std::vector<std::string> parts = splitPath(path);
    if (!rootNode(out)) return false;
    uint32_t curLba = rootLba_;
    for (const std::string& part : parts) {
        if (part == ".") continue;
        if (part == "..") {
            lastErr_ = "'..' above root is not supported";
            return false;
        }
        const CachedDir* dir = getDir(curLba);
        if (dir == nullptr) return false;
        auto it = dir->index.find(part);
        if (it == dir->index.end()) {
            lastErr_ = "no such file or directory: " + part;
            return false;
        }
        const DirNode& child = dir->entries[it->second].node;
        if (child.stat.type == NodeType::Directory) {
            uint32_t target = child.susp.hasCl ? child.susp.clLba
                                               : child.stat.firstLba;
            curLba = target;
        }
        out = child;
    }
    return true;
}

bool TreeReader::listDir(const std::string& path,
                         std::vector<DirEntry>& out) const {
    DirNode node;
    if (!lookup(path, node)) return false;
    if (node.stat.type != NodeType::Directory) {
        lastErr_ = "not a directory: " + path;
        return false;
    }
    uint32_t lba = node.susp.hasCl ? node.susp.clLba : node.stat.firstLba;
    const CachedDir* dir = getDir(lba);
    if (dir == nullptr) return false;
    out.clear();
    out.reserve(dir->entries.size());
    for (const CachedDir::CachedEntry& e : dir->entries) {
        DirEntry de;
        de.name = e.name;
        de.stat = e.node.stat;
        out.push_back(std::move(de));
    }
    return true;
}

bool TreeReader::readRange(const DirNode& node, uint64_t offset, uint8_t* dst,
                           uint32_t bytes, uint32_t& readBytes) const {
    readBytes = 0;
    if (node.stat.type != NodeType::File) {
        lastErr_ = "not a regular file";
        return false;
    }
    if (offset >= node.stat.size) return true;
    uint64_t remain = std::min<uint64_t>(bytes, node.stat.size - offset);
    uint64_t done = 0;
    uint64_t skip = offset;
    for (const Extent& e : node.extents) {
        if (remain == 0) break;
        if (skip >= e.bytes) {
            skip -= e.bytes;
            continue;
        }
        uint64_t chunk = std::min<uint64_t>(remain, e.bytes - skip);
        uint64_t startByte = static_cast<uint64_t>(e.lba) * kBlockSize + skip;
        // Writes are block-aligned on disk; read the enclosing blocks.
        uint32_t firstBlock = narrow<uint32_t>(startByte / kBlockSize);
        uint32_t inOff = narrow<uint32_t>(startByte % kBlockSize);
        uint32_t blocks = narrow<uint32_t>(
            bytesToBlocksCeil(inOff + chunk));
        std::vector<uint8_t> buf(static_cast<size_t>(blocks) * kBlockSize);
        if (!device_.readBlocks(firstBlock, blocks, buf.data())) {
            lastErr_ = "file extent read failed";
            return false;
        }
        std::memcpy(dst + done, buf.data() + inOff,
                    static_cast<size_t>(chunk));
        done += chunk;
        remain -= chunk;
        skip = 0;
    }
    readBytes = narrow<uint32_t>(done);
    return true;
}

}  // namespace isorr
