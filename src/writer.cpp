#include "common.hpp"
#include "reader.hpp"
#include "writer.hpp"

#include <algorithm>
#include <cstring>
#include <set>

namespace isorr {

namespace {
constexpr uint8_t kRelocationDepth = 8;
constexpr char kMovedName[] = "rr_moved";

uint8_t sigHi(uint16_t sig) { return narrow<uint8_t>(sig >> 8); }
uint8_t sigLo(uint16_t sig) { return narrow<uint8_t>(sig & 0xFFu); }

void putEntry(std::vector<uint8_t>& out, uint16_t sig,
              const uint8_t* body, uint8_t bodyLen, uint8_t version = 1) {
    out.push_back(sigHi(sig));
    out.push_back(sigLo(sig));
    out.push_back(narrow<uint8_t>(bodyLen + 4u));
    out.push_back(version);
    out.insert(out.end(), body, body + bodyLen);
}

std::vector<uint8_t> entryPx(uint32_t mode, uint32_t uid, uint32_t gid,
                             uint32_t nlink) {
    std::vector<uint8_t> e(4 + 32);
    e[0] = sigHi(kSigPX);
    e[1] = sigLo(kSigPX);
    e[2] = 36;
    e[3] = 1;
    wr32both(e.data() + 4, mode);
    wr32both(e.data() + 12, uid);
    wr32both(e.data() + 20, gid);
    wr32both(e.data() + 28, nlink);
    return e;
}

std::vector<uint8_t> entryLba(uint16_t sig, uint32_t lba) {
    std::vector<uint8_t> e(12);
    e[0] = sigHi(sig);
    e[1] = sigLo(sig);
    e[2] = 12;
    e[3] = 1;
    wr32both(e.data() + 4, lba);
    return e;
}

void patchCeEntry(std::vector<uint8_t>& areaBytes, size_t pos,
                  uint32_t lba, uint32_t length) {
    wr32both(areaBytes.data() + pos + 4, lba);
    wr32both(areaBytes.data() + pos + 12, 0);
    wr32both(areaBytes.data() + pos + 20, length);
}
}  // namespace

ImageWriter::ImageWriter(const WriteNode& input, const WriteOptions& options)
    : input_(input), opts_(options) {}

bool ImageWriter::validateNode(const WNode& node, std::string& err) const {
    if (node.name.empty() || node.name.size() > 255) {
        err = "invalid node name length";
        return false;
    }
    for (char c : node.name) {
        if (c == '/' || c == '\0') {
            err = "node name contains '/' or NUL";
            return false;
        }
    }
    if (node.type == NodeType::Symlink && node.symlinkTarget.empty()) {
        err = "symlink target is empty";
        return false;
    }
    return true;
}

std::unique_ptr<WNode> ImageWriter::buildTree(const WriteNode& input,
                                              std::string& err, bool isRoot) {
    auto convert = [&](auto&& self, const WriteNode& in, WNode* parent,
                       bool root) -> std::unique_ptr<WNode> {
        auto node = std::make_unique<WNode>();
        node->name = in.name;
        node->type = in.type;
        node->mode = in.mode;
        node->uid = in.uid;
        node->gid = in.gid;
        node->content = in.content;
        node->symlinkTarget = in.symlinkTarget;
        node->parent = parent;
        node->isRoot = root;
        if (!validateNode(*node, err)) return nullptr;
        for (const WriteNode& c : in.children) {
            auto child = self(self, c, node.get(), false);
            if (!child) return nullptr;
            node->children.push_back(std::move(child));
        }
        return node;
    };
    return convert(convert, input, nullptr, isRoot);
}

void ImageWriter::markRelocation(WNode& node, bool atRoot) {
    // Directories whose logical depth exceeds 8 violate ECMA-119 level 1;
    // relocate the whole subtree into /rr_moved, leaving CL placeholders.
    if (!atRoot && node.type == NodeType::Directory && !node.relocated) {
        uint32_t depth = 0;
        for (WNode* p = node.parent; p != nullptr; p = p->parent) ++depth;
        if (depth > kRelocationDepth) {
            node.relocated = true;
            node.logicalParent = node.parent;
        }
    }
    if (node.relocated) {
        for (auto& c : node.children) {
            c->relocated = true;
            if (c->type == NodeType::Directory && c->logicalParent == nullptr) {
                c->logicalParent = &node;
            }
            markRelocation(*c, false);
        }
        return;
    }
    for (auto& c : node.children) markRelocation(*c, false);
}

std::string ImageWriter::isoName(const WNode& node) const {
    std::string base;
    if (node.isRoot) {
        base = "\x00";
    } else if (node.type == NodeType::Directory) {
        base = node.name;
        std::replace(base.begin(), base.end(), ' ', '_');
        for (char& c : base) {
            bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '_';
            if (!ok) c = '_';
        }
        if (base.size() > 31) base.resize(31);
    } else {
        std::string src = node.name;
        std::replace(src.begin(), src.end(), ' ', '_');
        std::string stem;
        std::string ext;
        bool hasDot = false;
        for (char c : src) {
            if (c == '.' && !hasDot) {
                hasDot = true;
                continue;
            }
            bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '_';
            char out = ok ? c : '_';
            if (!hasDot) stem.push_back(out);
            else ext.push_back(out);
        }
        if (stem.size() > 8) stem.resize(8);
        if (ext.size() > 3) ext.resize(3);
        if (stem.empty()) stem = "FILE";
        base = stem;
        if (!ext.empty()) base += "." + ext;
        base += ";1";
    }
    std::string key = node.isRoot ? std::string("\x00", 1) : base;
    int n = isoNameCounts_[key]++;
    if (n > 0 && !node.isRoot) {
        std::string suffix = "_" + std::to_string(n);
        if (node.type == NodeType::Directory) {
            base = base.substr(0, std::min<size_t>(base.size(), 31 - suffix.size())) + suffix;
        } else {
            size_t semi = base.find(';');
            std::string head = base.substr(0, semi);
            std::string ver = base.substr(semi);
            head = head.substr(0, std::min<size_t>(head.size(), 28 - suffix.size())) + suffix;
            base = head + ver;
        }
    }
    return base;
}

void ImageWriter::buildSuspEntries(const WNode& node,
                                   std::vector<std::vector<uint8_t>>& out,
                                   bool placeholder, bool inMovedArea) const {
    auto add = [&](std::vector<uint8_t> e) { out.push_back(std::move(e)); };

    if (node.isRoot) {
        std::vector<uint8_t> sp(7);
        sp[0] = sigHi(kSigSP);
        sp[1] = sigLo(kSigSP);
        sp[2] = 7;
        sp[3] = 1;
        sp[4] = 0xBE;
        sp[5] = 0xEF;
        sp[6] = 0;  // LEN_SKP
        add(std::move(sp));
    }

    uint32_t nlink = 1;
    if (node.type == NodeType::Directory) nlink = node.isRoot ? 1u : 2u;
    uint32_t mode = node.mode;
    if (mode == 0) {
        mode = node.type == NodeType::Directory
                   ? (0555u | 0040000u)
                   : node.type == NodeType::Symlink ? (0777u | 0120000u)
                                                     : 0444u;
    }
    add(entryPx(mode, node.uid, node.gid, nlink));

    // NM: every non-root, named node gets a Rock Ridge name. Dot records use
    // the one-byte 0x00/0x01 file IDs and no NM entry.
    if (!node.isRoot && !node.name.empty()) {
        size_t pos = 0;
        bool first = true;
        while (pos < node.name.size() || first) {
            size_t room = 250u;  // body = 1 flags + up to 250 name bytes.
            size_t take = std::min(room, node.name.size() - pos);
            bool cont = (pos + take) < node.name.size();
            std::vector<uint8_t> e;
            e.push_back(sigHi(kSigNM));
            e.push_back(sigLo(kSigNM));
            e.push_back(narrow<uint8_t>(4u + 1u + take));
            e.push_back(1);
            e.push_back(cont ? kSuspContinue : 0);
            e.insert(e.end(), node.name.begin() + static_cast<long>(pos),
                     node.name.begin() + static_cast<long>(pos + take));
            add(std::move(e));
            pos += take;
            first = false;
        }
    }

    if (node.type == NodeType::Symlink) {
        // SL: break the target into components and split across entries.
        std::vector<SlComponent> comps;
        size_t i = 0;
        const std::string& t = node.symlinkTarget;
        if (!t.empty() && t[0] == '/') {
            comps.push_back(SlComponent{kSuspRoot, ""});
            i = 1;
        }
        while (i < t.size()) {
            while (i < t.size() && t[i] == '/') ++i;
            size_t start = i;
            while (i < t.size() && t[i] != '/') ++i;
            if (i > start) {
                std::string part = t.substr(start, i - start);
                if (part == ".") comps.push_back(SlComponent{kSuspCurrent, ""});
                else if (part == "..") comps.push_back(SlComponent{kSuspParent, ""});
                else comps.push_back(SlComponent{0, part});
            }
        }
        size_t cidx = 0;
        bool firstSl = true;
        while (cidx < comps.size() || firstSl) {
            std::vector<uint8_t> body;
            body.push_back(0);  // flags, patched for CONTINUE
            while (cidx < comps.size()) {
                const SlComponent& c = comps[cidx];
                size_t header = 2;
                size_t need = header + c.name.size();
                if (body.size() + need > 254u) break;
                body.push_back(c.flags);
                body.push_back(narrow<uint8_t>(c.name.size()));
                body.insert(body.end(), c.name.begin(), c.name.end());
                ++cidx;
            }
            bool cont = cidx < comps.size();
            body[0] = cont ? kSuspContinue : 0;
            std::vector<uint8_t> e;
            e.push_back(sigHi(kSigSL));
            e.push_back(sigLo(kSigSL));
            e.push_back(narrow<uint8_t>(4u + body.size()));
            e.push_back(1);
            e.insert(e.end(), body.begin(), body.end());
            add(std::move(e));
            firstSl = false;
            if (!cont) break;
        }
    }

    if (placeholder && node.relocated) {
        add(entryLba(kSigCL, node.dataLba));
        uint32_t plLba = node.logicalParent != nullptr
                             ? node.logicalParent->dataLba
                             : 0;
        add(entryLba(kSigPL, plLba));
    }
    if (inMovedArea) {
        std::vector<uint8_t> re(4);
        re[0] = sigHi(kSigRE);
        re[1] = sigLo(kSigRE);
        re[2] = 4;
        re[3] = 1;
        add(std::move(re));
    }

    if (node.isRoot) {
        static const uint8_t kErBody[20] = {
            10, 6, 1,
            'I', 'S', 'O', '9', '6', '6', '0', ' ', ' ',
            'R', 'O', 'C', 'K',
            'R', 'R', 'I', 'P',
        };
        std::vector<uint8_t> er;
        putEntry(er, kSigER, kErBody, 20);
        add(std::move(er));
    }
}

// Packs SUSP entries. Entries that fit go into `head` (record-relative); the
// remainder is spilled into CE continuation areas. A CE entry referencing the
// first area is appended to the record head.
void ImageWriter::packSusp(const std::vector<std::vector<uint8_t>>& entries,
                           uint8_t capacity, bool inRecord,
                           std::vector<uint8_t>& head,
                           std::vector<std::vector<uint8_t>>& rest,
                           std::vector<CeArea>& cePool,
                           size_t& firstCeIdx) const {
    firstCeIdx = cePool.size();
    head.clear();
    rest.clear();
    // First try to fit every entry with no CE entry at all.
    size_t idx = 0;
    while (idx < entries.size() &&
           head.size() + entries[idx].size() <= capacity) {
        head.insert(head.end(), entries[idx].begin(), entries[idx].end());
        ++idx;
    }
    if (idx >= entries.size()) return;  // Everything fits; no CE needed.

    // A CE entry is required. Rebuild the head while reserving 28 bytes for
    // it (only meaningful for on-record SUSP areas).
    size_t reserved = inRecord ? 28u : 0u;
    if (capacity < reserved) reserved = capacity;
    head.clear();
    idx = 0;
    size_t usable = capacity - reserved;
    while (idx < entries.size() &&
           head.size() + entries[idx].size() <= usable) {
        head.insert(head.end(), entries[idx].begin(), entries[idx].end());
        ++idx;
    }


    // Spill remaining entries across bounded continuation areas. Each record
    // gets a private CE chain so it can never observe another record's data.
    size_t capBytes = opts_.maxCeAreaBytes != 0
                          ? static_cast<size_t>(opts_.maxCeAreaBytes)
                          : static_cast<size_t>(opts_.maxCeAreaBlocks) *
                                kBlockSize;
    std::vector<CeArea> local;
    local.emplace_back();
    size_t areaIdx = 0;
    size_t poolBase = cePool.size();
    while (idx < entries.size()) {
        if (!local[areaIdx].payload.empty() &&
            local[areaIdx].payload.size() + entries[idx].size() + 32u >
                capBytes) {
            local.emplace_back();
            size_t nextIdx = local.size() - 1;
            std::vector<uint8_t> ce(28);
            ce[0] = sigHi(kSigCE);
            ce[1] = sigLo(kSigCE);
            ce[2] = 28;
            ce[3] = 1;
            wr32both(ce.data() + 4,
                     static_cast<uint32_t>(poolBase + nextIdx));
            wr32both(ce.data() + 12, 0);
            wr32both(ce.data() + 20, 0);
            local[areaIdx].payload.insert(local[areaIdx].payload.end(),
                                          ce.begin(), ce.end());
            areaIdx = nextIdx;
        }
        local[areaIdx].payload.insert(local[areaIdx].payload.end(),
                                      entries[idx].begin(),
                                      entries[idx].end());
        ++idx;
    }
    local[areaIdx].payload.push_back(sigHi(kSigST));
    local[areaIdx].payload.push_back(sigLo(kSigST));
    local[areaIdx].payload.push_back(4);
    local[areaIdx].payload.push_back(1);
    for (CeArea& a : local) cePool.push_back(std::move(a));

    if (inRecord) {
        if (head.size() + 28u > capacity) {
            // Cannot happen given the trimming above.
            return;
        }
        std::vector<uint8_t> ce(28);
        ce[0] = sigHi(kSigCE);
        ce[1] = sigLo(kSigCE);
        ce[2] = 28;
        ce[3] = 1;
        // Stash the private CE pool index; translated to an LBA after layout.
        wr32both(ce.data() + 4, static_cast<uint32_t>(firstCeIdx));
        wr32both(ce.data() + 12, 0);
        wr32both(ce.data() + 20, 0);
        head.insert(head.end(), ce.begin(), ce.end());
    }
}

namespace {
uint16_t roundRecordLen(uint16_t n) {
    if ((n & 1u) != 0) return static_cast<uint16_t>(n + 1u);
    return n;
}
}  // namespace

std::vector<uint8_t> ImageWriter::buildEntryBytes(
    const WNode& node, const std::string& fileId,
    const std::vector<std::vector<uint8_t>>* susp,
    std::vector<CeArea>& cePool, size_t& firstCeIdx) const {
    uint8_t flags = node.type == NodeType::Directory ? kFlagDirectory : 0;
    return makeRecord(node, fileId, flags, node.dataLba, node.dataBytes,
                      susp, cePool, firstCeIdx);
}

std::vector<uint8_t> ImageWriter::makeRecord(
    const WNode& node, const std::string& fileId, uint8_t flags,
    uint32_t lba, uint32_t bytes,
    const std::vector<std::vector<uint8_t>>* susp,
    std::vector<CeArea>& cePool, size_t& firstCeIdx) const {
    (void)node;
    uint8_t idLen = narrow<uint8_t>(fileId.size());
    uint8_t areaOff = suspAreaOffset(idLen);

    std::vector<uint8_t> head;
    if (susp != nullptr) {
        // Prefer the configured ceiling so small records force CE usage, but
        // grow up to the 255-byte hard limit so the mandatory CE entry fits.
        uint16_t preferred = opts_.maxRecordLen;
        if (preferred < 34) preferred = 34;
        uint16_t hardCap = static_cast<uint16_t>(255 - areaOff);
        // Use the full on-disk limit so entries stay inline; packSusp itself
        // spills to CE when the total SUSP area cannot fit.
        uint16_t cap = hardCap;
        (void)preferred;
        std::vector<std::vector<uint8_t>> rest;
        packSusp(*susp, narrow<uint8_t>(cap), true, head, rest, cePool,
                 firstCeIdx);
    }
    uint16_t total = static_cast<uint16_t>(areaOff + head.size());
    total = roundRecordLen(total);
    if (total > 255) {
        // Should never happen: packSusp caps at maxRecordLen.
        total = 255;
    }

    std::vector<uint8_t> rec(total, 0);
    rec[0] = narrow<uint8_t>(total);
    rec[1] = 0;  // extended attr length
    wr32both(rec.data() + 2, lba);
    wr32both(rec.data() + 10, bytes);
    rec[25] = flags;
    rec[26] = 0;  // file unit size
    rec[27] = 0;  // interleave gap
    wr16both(rec.data() + 28, 1);  // volume sequence
    rec[32] = idLen;
    std::memcpy(rec.data() + 33, fileId.data(), idLen);
    if (!head.empty()) {
        uint8_t off = suspAreaOffset(idLen);
        std::memcpy(rec.data() + off, head.data(), head.size());
    }
    encodeDirDate(rec.data() + 18);
    return rec;
}

void ImageWriter::computePathIds(WNode& node, uint16_t& counter) {
    node.pathId = counter++;
    for (auto& c : node.children) {
        if (c->relocated) continue;
        c->parentPathId = node.pathId;
        computePathIds(*c, counter);
    }
}

void ImageWriter::serializePathTable(WNode& node, bool littleEndian,
                                     std::vector<uint8_t>& out) const {
    std::string id = isoName(node);
    uint8_t idLen = narrow<uint8_t>(id.size());
    uint8_t padded = narrow<uint8_t>((idLen & 1u) ? idLen + 1u : idLen);
    size_t entryLen = 8u + padded;
    size_t pos = out.size();
    out.resize(pos + entryLen, 0);
    out[pos] = idLen;
    out[pos + 1] = 0;
    if (littleEndian) {
        wr32le(out.data() + pos + 2, node.dataLba);
        wr16le(out.data() + pos + 6, node.parentPathId);
    } else {
        wr32be(out.data() + pos + 2, node.dataLba);
        wr16be(out.data() + pos + 6, node.parentPathId);
    }
    std::memcpy(out.data() + pos + 8, id.data(), idLen);
    for (auto& c : node.children) {
        if (c->type == NodeType::Directory && !c->relocated) {
            serializePathTable(*c, littleEndian, out);
        }
    }
}

void ImageWriter::serializeDirectory(WNode& node,
                                     std::vector<CeArea>& cePool,
                                     std::vector<std::vector<uint8_t>>& sectors,
                                     WriteStats& stats) {
    std::vector<uint8_t> stream;
    auto emitRecord = [&](const std::vector<uint8_t>& rec) {
        // ECMA-119 forbids a directory record from crossing a 2048 boundary.
        size_t inSector = stream.size() % kBlockSize;
        if (inSector + rec.size() > kBlockSize) {
            stream.resize(stream.size() + (kBlockSize - inSector), 0);
        }
        stream.insert(stream.end(), rec.begin(), rec.end());
    };
    auto makeDot = [&](const WNode& target, uint8_t dotId) {
        std::vector<std::vector<uint8_t>> entries;
        buildSuspEntries(target, entries);
        if (dotId == 1) {
            // ".." never carries SP/ER (only the root "." carries them).
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                [](const std::vector<uint8_t>& e) {
                    uint16_t s = static_cast<uint16_t>(
                        (static_cast<uint16_t>(e[0]) << 8) | e[1]);
                    return s == kSigSP || s == kSigER;
                }), entries.end());
        }
        WNode tmp;
        tmp.name = target.name;
        tmp.type = target.type;
        tmp.mode = target.mode;
        tmp.uid = target.uid;
        tmp.gid = target.gid;
        tmp.symlinkTarget = target.symlinkTarget;
        tmp.dataLba = target.dataLba;
        tmp.dataBytes = target.dataBytes;
        tmp.isRoot = (dotId == 0 && target.isRoot);
        tmp.relocated = false;  // CL/PL belong to the placeholder entry only.
        std::string id(1, static_cast<char>(dotId));
        size_t firstCe = 0;
        std::vector<uint8_t> rec = buildEntryBytes(tmp, id, &entries, cePool, firstCe);
        emitRecord(rec);
    };

    makeDot(node, 0);  // "."
    makeDot(node.parent != nullptr ? *node.parent : node, 1);  // ".."

    std::vector<WNode*> physical;
    if (node.isMovedRoot) {
        physical = node.movedLinks;
    } else {
        for (auto& c : node.children) physical.push_back(c.get());
    }
    for (WNode* cptr : physical) {
        WNode& c = *cptr;
        std::vector<std::vector<uint8_t>> entries;
        buildSuspEntries(c, entries, false, node.isMovedRoot);
        std::string id = isoName(c);
        if (c.type == NodeType::File && c.fileExtents.size() > 1) {
            for (size_t i = 0; i < c.fileExtents.size(); ++i) {
                bool last = i + 1 == c.fileExtents.size();
                const Extent& e = c.fileExtents[i];
                size_t firstCe = 0;
                std::vector<uint8_t> rec = makeRecord(
                    c, id, last ? 0 : kFlagMultiExtent, e.lba, e.bytes,
                    last ? &entries : nullptr, cePool, firstCe);
                emitRecord(rec);
            }
        } else {
            uint32_t lba = c.fileExtents.empty()
                               ? c.dataLba : c.fileExtents.front().lba;
            uint32_t bytes = c.fileExtents.empty()
                                 ? c.dataBytes : c.fileExtents.front().bytes;
            size_t firstCe = 0;
            std::vector<uint8_t> rec =
                makeRecord(c, id, c.type == NodeType::Directory
                                     ? kFlagDirectory : 0,
                           lba, bytes, &entries, cePool, firstCe);
            emitRecord(rec);
        }
    }

    // Relocated children stay visible on their logical path via CL
    // placeholders; physical copies live under /rr_moved.
    if (!node.isMovedRoot) {
        for (WNode* ph : node.placeholderChildren) {
            std::vector<std::vector<uint8_t>> entries;
            buildSuspEntries(*ph, entries, true /* placeholder */);
            std::string id = isoName(*ph);
            size_t firstCe = 0;
            std::vector<uint8_t> rec =
                makeRecord(*ph, id, kFlagDirectory, ph->dataLba,
                           ph->dataBytes, &entries, cePool, firstCe);
            emitRecord(rec);
        }
    }

    node.dirBlocks = alignBlocks(stream.size());
    sectors.clear();
    sectors.resize(node.dirBlocks);
    for (auto& s : sectors) s.assign(kBlockSize, 0);
    for (size_t i = 0; i < stream.size(); ++i) {
        sectors[i / kBlockSize][i % kBlockSize] = stream[i];
    }
    (void)stats;
}

void ImageWriter::serializePvd(MemoryImage& image, uint32_t volumeBlocks,
                               uint32_t rootLba, uint32_t rootBytes,
                               uint32_t ptLLba, uint32_t ptMLba,
                               uint32_t ptSize) {
    uint8_t* p = image.mutableData() + 16u * kBlockSize;
    std::memset(p, 0, kBlockSize);
    p[0] = 1;
    p[1] = 'C'; p[2] = 'D'; p[3] = '0'; p[4] = '0'; p[5] = '1';
    p[6] = 1;
    fillField(p + 8, 32, opts_.systemId);
    fillField(p + 40, 32, opts_.volumeId);
    wr32both(p + 80, volumeBlocks);
    wr16both(p + 120, 1);
    wr16both(p + 124, 1);
    wr16both(p + 128, kBlockSize);
    wr32both(p + 132, ptSize);
    wr32le(p + 140, ptLLba);
    wr32le(p + 144, 0);
    wr32be(p + 148, ptMLba);
    wr32be(p + 152, 0);

    uint8_t* root = p + 156;
    root[0] = 34;
    wr32both(root + 2, rootLba);
    wr32both(root + 10, rootBytes);
    root[25] = kFlagDirectory;
    wr16both(root + 28, 1);
    root[32] = 1;
    root[33] = 0;
    encodeDirDate(root + 18);

    fillField(p + 190, 128, opts_.volumeId);
    fillField(p + 318, 128, "");
    fillField(p + 446, 37, "");
    fillField(p + 483, 37, "");
    encodePvdDate(p + 813);
    encodePvdDate(p + 830);
    p[847] = 1;
}

bool ImageWriter::build(MemoryImage& image, WriteStats& stats,
                        std::string& err) {
    if (opts_.maxRecordLen < 34 || opts_.maxRecordLen > 255) {
        err = "maxRecordLen must be within [34,255]";
        return false;
    }
    if (opts_.maxCeAreaBlocks == 0) {
        err = "maxCeAreaBlocks must be positive";
        return false;
    }
    if (opts_.extentSplitBytes == 0 ||
        (opts_.extentSplitBytes % kBlockSize) != 0) {
        err = "extentSplitBytes must be a positive multiple of 2048";
        return false;
    }

    auto root = std::make_unique<WNode>();
    root->name = "";
    root->type = NodeType::Directory;
    root->isRoot = true;
    root->mode = 0555u | 0040000u;
    for (const WriteNode& c : input_.children) {
        auto child = buildTree(c, err);
        if (!child) return false;
        child->parent = root.get();
        root->children.push_back(std::move(child));
    }

    // /rr_moved hosts relocated deep directories.
    auto movedRoot = std::make_unique<WNode>();
    movedRoot->name = kMovedName;
    movedRoot->type = NodeType::Directory;
    movedRoot->mode = 0500u | 0040000u;
    movedRoot->isMovedRoot = true;
    movedRoot->parent = root.get();

    for (auto& c : root->children) markRelocation(*c, false);
    // The logical tree stays intact so CL placeholders can be emitted in
    // place. /rr_moved keeps non-owning links for physical directory output.
    auto collectMoved = [&](auto&& self, WNode& n) -> void {
        for (auto& c : n.children) {
            if (c->relocated) {
                if (c->logicalParent == &n) {
                    n.placeholderChildren.push_back(c.get());
                }
                movedRoot->movedLinks.push_back(c.get());
                self(self, *c);
            } else {
                self(self, *c);
            }
        }
    };
    collectMoved(collectMoved, *root);
    WNode* movedRootPtr = movedRoot.get();
    if (!movedRoot->movedLinks.empty()) {
        movedRoot->parent = root.get();
        root->children.push_back(std::move(movedRoot));
    } else {
        movedRootPtr = nullptr;
    }

    // Precompute file extents and multi-extent splits.
    uint32_t multiFiles = 0;
    uint32_t extentRecords = 0;
    std::vector<WNode*> allNodes;
    auto walk = [&](auto&& self, WNode& n) -> void {
        allNodes.push_back(&n);
        if (n.type == NodeType::File) {
            uint32_t split = opts_.extentSplitBytes;
            uint32_t left = narrow<uint32_t>(n.content.size());
            if (left > split) ++multiFiles;
            while (left > 0) {
                uint32_t take = std::min(split, left);
                n.fileExtents.push_back(Extent{0, take});
                ++extentRecords;
                left -= take;
            }
            if (n.fileExtents.empty()) {
                n.fileExtents.push_back(Extent{0, 0});
                ++extentRecords;
            }
            n.dataBytes = narrow<uint32_t>(n.content.size());
        }
        for (auto& c : n.children) {
            if (c->relocated) continue;  // Reached through rr_moved.
            self(self, *c);
        }
    };
    walk(walk, *root);
    // Relocated subtrees are still real files/directories that need extents.
    if (movedRootPtr != nullptr) {
        for (WNode* link : movedRootPtr->movedLinks) walk(walk, *link);
    }

    // Pass 1: build every directory's record stream to measure its size. CE
    // areas are collected; their payload is stable, only LBAs need patching.
    std::vector<CeArea> cePool;
    struct DirBuild {
        WNode* node;
        std::vector<std::vector<uint8_t>> sectors;
    };
    std::vector<DirBuild> dirBuilds;
    auto measure = [&](auto&& self, WNode& n) -> void {
        if (n.type != NodeType::Directory) return;
        DirBuild db;
        db.node = &n;
        serializeDirectory(n, cePool, db.sectors, stats);
        n.dirBlocks = narrow<uint32_t>(db.sectors.size());
        n.dataBytes = narrow<uint32_t>(
            n.dirBlocks * static_cast<uint32_t>(kBlockSize));
        dirBuilds.push_back(std::move(db));
        for (auto& c : n.children) {
            if (c->relocated) continue;
            self(self, *c);
        }
    };
    measure(measure, *root);
    if (movedRootPtr != nullptr) {
        for (WNode* link : movedRootPtr->movedLinks) measure(measure, *link);
    }

    // Path table IDs (depth-first order matches directory numbering).
    uint16_t idCounter = 1;
    computePathIds(*root, idCounter);

    // Layout: 16 system/descriptor sectors, L & M path tables (each doubled
    // for optional-extension slots), directories, file extents, CE areas.
    uint32_t cursor = 16;
    cursor += 2;  // VDS terminator occupies sectors 16-17 conceptually; PVD 16.

    std::vector<uint8_t> ptL;
    serializePathTable(*root, true, ptL);
    std::vector<uint8_t> ptM;
    serializePathTable(*root, false, ptM);
    uint32_t ptBlocks = alignBlocks(ptL.size());
    uint32_t ptLLba = cursor;
    cursor += ptBlocks;
    cursor += ptBlocks;  // optional L path table
    uint32_t ptMLba = cursor;
    cursor += ptBlocks;
    cursor += ptBlocks;  // optional M path table

    for (DirBuild& db : dirBuilds) {
        db.node->dataLba = cursor;
        cursor += db.node->dirBlocks;
    }
    // File extents.
    for (WNode* n : allNodes) {
        if (n->type != NodeType::File) continue;
        for (Extent& e : n->fileExtents) {
            e.lba = cursor;
            uint32_t blocks = narrow<uint32_t>(bytesToBlocksCeil(e.bytes));
            cursor += blocks == 0 ? 1u : blocks;
        }
    }
    // CE pool areas.
    for (CeArea& area : cePool) {
        area.lba = cursor;
        cursor += narrow<uint32_t>(
            bytesToBlocksCeil(area.payload.size()));
    }
    uint32_t volumeBlocks = cursor;

    // Pass 2: patch CE references using assigned LBAs.
    for (size_t a = 0; a < cePool.size(); ++a) {
        CeArea& area = cePool[a];
        size_t pos = area.payload.size();
        // Locate a trailing CE entry (28 bytes) if present.
        if (pos >= 28) {
            const uint8_t* tail = area.payload.data() + pos - 28u;
            uint16_t s = static_cast<uint16_t>(
                (static_cast<uint16_t>(tail[0]) << 8) | tail[1]);
            if (s == kSigCE && tail[2] == 28) {
                uint32_t targetIdx = rd32le(tail + 4);
                if (targetIdx >= cePool.size()) {
                    err = "internal CE chain index error";
                    return false;
                }
                patchCeEntry(area.payload, pos - 28u,
                             cePool[targetIdx].lba,
                             narrow<uint32_t>(cePool[targetIdx].payload.size()));
            }
        }
    }

    // Re-serialize directories now that all LBAs are known and CE targets set.
    std::vector<CeArea> cePool2;
    for (DirBuild& db : dirBuilds) {
        std::vector<std::vector<uint8_t>> sectors;
        serializeDirectory(*db.node, cePool2, sectors, stats);
        if (sectors.size() != db.sectors.size()) {
            err = "directory layout changed between passes";
            return false;
        }
        db.sectors = std::move(sectors);
    }
    if (cePool2.size() != cePool.size()) {
        err = "CE area count changed between passes";
        return false;
    }
    for (size_t i = 0; i < cePool.size(); ++i) {
        if (cePool2[i].payload.size() != cePool[i].payload.size()) {
            err = "CE area layout changed between passes";
            return false;
        }
        cePool2[i].lba = cePool[i].lba;
    }
    // Patch pass-2 CE chain entries with assigned LBAs.
    for (size_t a = 0; a < cePool2.size(); ++a) {
        CeArea& area = cePool2[a];
        size_t pos = area.payload.size();
        if (pos >= 28) {
            const uint8_t* tail = area.payload.data() + pos - 28u;
            uint16_t s = static_cast<uint16_t>(
                (static_cast<uint16_t>(tail[0]) << 8) | tail[1]);
            if (s == kSigCE && tail[2] == 28) {
                uint32_t targetIdx = rd32le(tail + 4);
                patchCeEntry(area.payload, pos - 28u,
                             cePool2[targetIdx].lba,
                             narrow<uint32_t>(
                                 cePool2[targetIdx].payload.size()));
            }
        }
    }

    // Patch all record-head CE entries before writing sectors.
    if (!cePool2.empty()) {
        for (DirBuild& db : dirBuilds) {
            for (auto& sector : db.sectors) {
                for (size_t pos = 0; pos + 28u <= sector.size();) {
                    uint8_t rl = sector[pos];
                    if (rl == 0) break;
                    uint8_t idLen = sector[pos + 32];
                    uint8_t off = suspAreaOffset(idLen);
                    size_t sp = pos + off;
                    size_t end = pos + rl;
                    while (sp + 4u <= end) {
                        uint16_t sg = static_cast<uint16_t>(
                            (static_cast<uint16_t>(sector[sp]) << 8) |
                            sector[sp + 1]);
                        uint8_t el = sector[sp + 2];
                        if (el < 4) break;
                        if (sg == kSigCE && el == 28) {
                            uint32_t idx = rd32le(sector.data() + sp + 4);
                            if (idx >= cePool2.size()) {
                                err = "record CE index out of range";
                                return false;
                            }
                            patchCeEntry(sector, sp, cePool2[idx].lba,
                                         narrow<uint32_t>(
                                             cePool2[idx].payload.size()));
                        }
                        if (sg == kSigST) break;
                        sp += el;
                    }
                    pos += rl;
                }
            }
        }
    }

    // Assemble the image.
    image.resizeBlocks(volumeBlocks);
    std::memset(image.mutableData(), 0,
                static_cast<size_t>(volumeBlocks) * kBlockSize);
    serializePvd(image, volumeBlocks, root->dataLba, root->dataBytes,
                 ptLLba, ptMLba, narrow<uint32_t>(ptL.size()));
    // Terminator at sector 17.
    uint8_t* term = image.mutableData() + 17u * kBlockSize;
    term[0] = 255;
    term[1] = 'C'; term[2] = 'D'; term[3] = '0'; term[4] = '0'; term[5] = '1';
    term[6] = 1;

    auto writeBlock = [&](uint32_t lba, const uint8_t* src, uint32_t bytes) {
        std::memcpy(image.mutableData() +
                        static_cast<size_t>(lba) * kBlockSize,
                    src, bytes);
    };
    for (size_t i = 0; i < ptL.size(); ++i)
        image.mutableData()[static_cast<size_t>(ptLLba) * kBlockSize + i] = ptL[i];
    for (size_t i = 0; i < ptM.size(); ++i)
        image.mutableData()[static_cast<size_t>(ptMLba) * kBlockSize + i] = ptM[i];
    for (DirBuild& db : dirBuilds) {
        for (size_t i = 0; i < db.sectors.size(); ++i) {
            writeBlock(db.node->dataLba + narrow<uint32_t>(i),
                       db.sectors[i].data(), kBlockSize);
        }
    }
    for (WNode* n : allNodes) {
        if (n->type != NodeType::File) continue;
        size_t contentPos = 0;
        for (const Extent& e : n->fileExtents) {
            if (e.bytes > 0) {
                std::memcpy(image.mutableData() +
                                static_cast<size_t>(e.lba) * kBlockSize,
                            n->content.data() + contentPos, e.bytes);
            }
            contentPos += e.bytes;
        }
    }
    for (const CeArea& area : cePool2) {
        writeBlock(area.lba, area.payload.data(),
                   narrow<uint32_t>(area.payload.size()));
    }

    stats.volumeBlocks = volumeBlocks;
    stats.ceAreaCount = narrow<uint32_t>(cePool.size());
    stats.ceAreaLbas.clear();
    for (const CeArea& a : cePool) stats.ceAreaLbas.push_back(a.lba);
    stats.multiExtentFileCount = multiFiles;
    stats.extentRecordCount = extentRecords;
    stats.relocatedDirectoryCount = 0;
    stats.relocatedPaths.clear();
    for (WNode* n : allNodes) {
        if (n->relocated) {
            ++stats.relocatedDirectoryCount;
            std::string path;
            for (WNode* p = n; p != nullptr && !p->isRoot; p = p->parent) {
                path = "/" + p->name + path;
            }
            stats.relocatedPaths.push_back(path);
        }
    }
    stats.rrMovedLba = movedRootPtr != nullptr ? movedRootPtr->dataLba : 0;
    return true;
}

bool writeImage(const WriteNode& root, const WriteOptions& options,
                MemoryImage& image, WriteStats& stats, std::string& err) {
    ImageWriter writer(root, options);
    return writer.build(image, stats, err);
}

}  // namespace isorr
