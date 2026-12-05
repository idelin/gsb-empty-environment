// bfs_image_builder.cpp - Deterministic fixture images for the BFS detector.
#include "bfs_image_builder.hpp"

#include "bfs_format.hpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

namespace bfsfixture {

using namespace bfsdetect::fmt;

namespace {

// ---- Valid micro-image geometry ---------------------------------------
constexpr std::uint32_t BS = 512;          // block_size
constexpr std::uint32_t SHIFT = 9;         // 1 << 9 == 512
constexpr std::uint32_t BPAG = 32;         // blocks_per_ag == 1 << AGSHIFT
constexpr std::uint32_t AGSHIFT = 5;
constexpr std::uint32_t NAGS = 8;
constexpr std::uint64_t NBLOCKS = 256;     // 8 AGs * 32 blocks
constexpr std::uint32_t INODE_SIZE = 512;
constexpr std::size_t IMG_SIZE = static_cast<std::size_t>(NBLOCKS) * BS; // 128 KiB

// ---- Deterministic global block map ------------------------------------
constexpr std::uint64_t BLK_BITMAP = 2;
constexpr std::uint64_t BLK_LOG = 3;
constexpr std::uint16_t LOG_LEN = 4; // [3,7)
constexpr std::uint64_t BLK_ROOT_INODE = 8;
constexpr std::uint64_t BT_RUN_BLK = 16;
constexpr std::uint16_t BT_RUN_LEN = 16; // [16,32)
constexpr std::size_t BT_HDR_OFF = BT_RUN_BLK * BS;          // 8192
constexpr std::uint64_t BT_NODE_ROOT = 9216;   // 9 * node_size 1024
constexpr std::uint64_t BT_NODE_L0 = 10240;     // 10 * 1024
constexpr std::uint64_t BT_NODE_L1 = 11264;    // 11 * 1024
constexpr std::uint64_t BT_NODE_OVF = 12288;   // 12 * 1024

constexpr std::uint64_t BLK_A = 32;            // inode 100 (rich file)
constexpr std::uint64_t A_IND_TBL = 45;        // AG1 start 13
constexpr std::uint64_t A_DBL_TOP = 50;        // AG1 start 18
constexpr std::uint64_t A_DBL_L1A = 51;        // AG1 start 19
constexpr std::uint64_t A_DBL_L1B = 52;        // AG1 start 20
constexpr std::uint64_t A_ATTR = 57;           // AG1 start 25

constexpr std::uint64_t D0_BLK = 64;           // root attr directory (AG2 start 0)
constexpr std::uint64_t D1_BLK = 65;           // nested attr directory (AG2 start 1)

constexpr std::uint64_t BLK_B = 96;            // inode 101 (AG3 start 0)
constexpr std::uint64_t B_DIRECT = 97;         // AG3 start 1, len 2 -> [97,99)
constexpr std::uint64_t BLK_SUB = 128;         // inode 102 (AG4)
constexpr std::uint64_t SUB_DIRECT = 129;
constexpr std::uint64_t BLK_GAMMA = 160;       // inode 103 (AG5)
constexpr std::uint64_t GAMMA_DIRECT = 161;
constexpr std::uint64_t BLK_DELTA = 192;       // inode 104 (AG6)
constexpr std::uint64_t DELTA_DIRECT = 193;

constexpr std::uint64_t IND_RUN_BLK = 224;     // indices tree (AG7 start 0)
constexpr std::uint16_t IND_RUN_LEN = 8;      // [224,232)
constexpr std::size_t IND_HDR_OFF = IND_RUN_BLK * BS;       // 114688
constexpr std::uint64_t IND_NODE_ROOT = 115712;             // 113 * 1024

// Absolute descriptor offsets used by mutations.
constexpr std::size_t OFF_SB = kSuperblockOffset;
constexpr std::size_t OFF_ROOT_SD_NAME =
    static_cast<std::size_t>(BLK_ROOT_INODE) * BS + IN_SMALL_DATA + SD_NAME_SIZE; // 4292
constexpr std::size_t OFF_BT_HDR_LEVELS = BT_HDR_OFF + BH_MAX_LEVELS;             // 8200
constexpr std::size_t OFF_BT_HDR_ROOTPTR = BT_HDR_OFF + BH_ROOT_NODE_PTR;          // 8208
constexpr std::size_t OFF_N0_KEYLEN = static_cast<std::size_t>(BT_NODE_ROOT) + BN_KEY_LENGTH;
constexpr std::size_t OFF_L1_LEFT = static_cast<std::size_t>(BT_NODE_L1) + BN_LEFT;
constexpr std::size_t OFF_N0_RIGHT = static_cast<std::size_t>(BT_NODE_ROOT) + BN_RIGHT;
constexpr std::size_t OFF_D1_CHILD =
    static_cast<std::size_t>(D1_BLK) * BS + AD_ENTRY_START + AE_CHILD_RUN;          // 33296
constexpr std::size_t OFF_A_DIRECT0 =
    static_cast<std::size_t>(BLK_A) * BS + IN_DATA_STREAM + DS_DIRECT;             // 16424
constexpr std::size_t OFF_A_DIRECT3 =
    static_cast<std::size_t>(BLK_A) * BS + IN_DATA_STREAM + DS_DIRECT + 3 * kBlockRunSize;
constexpr std::size_t OFF_A_SIZE =
    static_cast<std::size_t>(BLK_A) * BS + IN_DATA_STREAM + DS_SIZE;                // 16560
constexpr std::size_t OFF_A_ATTR =
    static_cast<std::size_t>(BLK_A) * BS + IN_ATTR_RUN;                             // 16568
constexpr std::size_t OFF_A_DBL_D0 = static_cast<std::size_t>(A_DBL_L1A) * BS;      // 26112
constexpr std::size_t OFF_A_DBL_D3 =
    static_cast<std::size_t>(A_DBL_L1B) * BS + kBlockRunSize;                        // 26632

struct RunSpec {
    std::uint32_t ag;
    std::uint16_t start;
    std::uint16_t len;
};

class Img {
public:
    Image bytes;

    Img() : bytes(IMG_SIZE, 0) {}

    void w16(std::size_t off, std::uint16_t v) { storeLE16(bytes.data() + off, v); }
    void w32(std::size_t off, std::uint32_t v) { storeLE32(bytes.data() + off, v); }
    void w64(std::size_t off, std::uint64_t v) { storeLE64(bytes.data() + off, v); }
    void runAt(std::size_t off, std::uint32_t ag, std::uint16_t start, std::uint16_t len) {
        w32(off + BR_AG, ag);
        w16(off + BR_START, start);
        w16(off + BR_LEN, len);
    }
    void raw(std::size_t off, const void* p, std::size_t n) {
        std::memcpy(bytes.data() + off, p, n);
    }
};

struct NodeSpec {
    std::uint64_t left = 0;
    std::uint64_t right = 0;
    std::uint64_t overflow = 0;
    std::vector<std::string> keys;
    std::vector<std::uint64_t> values;
};

void writeNode(Img& img, std::uint64_t off, const NodeSpec& spec) {
    const std::uint16_t count = static_cast<std::uint16_t>(spec.keys.size());
    img.w64(static_cast<std::size_t>(off) + BN_LEFT, spec.left);
    img.w64(static_cast<std::size_t>(off) + BN_RIGHT, spec.right);
    img.w64(static_cast<std::size_t>(off) + BN_OVERFLOW, spec.overflow);
    img.w16(static_cast<std::size_t>(off) + BN_KEY_COUNT, count);

    const std::size_t valueRel = alignUp(BN_FIXED_SIZE + std::size_t(count) * 2u, 8);
    const std::size_t keyRel = valueRel + std::size_t(count) * 8u;
    std::uint16_t keyLength = 0;
    std::size_t keyCursor = keyRel;
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::string& key = spec.keys[i];
        img.w16(static_cast<std::size_t>(off) + BN_FIXED_SIZE + std::size_t(i) * 2u,
                static_cast<std::uint16_t>(keyCursor));
        img.raw(static_cast<std::size_t>(off) + keyCursor, key.data(), key.size());
        keyCursor += key.size();
        keyLength = static_cast<std::uint16_t>(keyLength + key.size());
    }
    img.w16(static_cast<std::size_t>(off) + BN_KEY_LENGTH, keyLength);
    for (std::uint16_t i = 0; i < count; ++i) {
        img.w64(static_cast<std::size_t>(off) + valueRel + std::size_t(i) * 8u, spec.values[i]);
    }
}

struct AttrEntrySpec {
    std::string name;
    std::string data;
    std::uint32_t type = 1;
    RunSpec child{0, 0, 0};
};

void writeAttrDir(Img& img, std::uint64_t block, const std::vector<AttrEntrySpec>& entries) {
    const std::size_t off = static_cast<std::size_t>(block) * BS;
    img.w32(off + AD_MAGIC, kAttrDirMagic);
    img.w16(off + AD_ENTRY_COUNT, static_cast<std::uint16_t>(entries.size()));
    img.w16(off + AD_RESERVED, 0);
    std::size_t cur = off + AD_ENTRY_START;
    for (const AttrEntrySpec& e : entries) {
        img.w16(cur + AE_NAME_SIZE, static_cast<std::uint16_t>(e.name.size()));
        img.w16(cur + AE_DATA_SIZE, static_cast<std::uint16_t>(e.data.size()));
        img.w32(cur + AE_TYPE, e.type);
        img.runAt(cur + AE_CHILD_RUN, e.child.ag, e.child.start, e.child.len);
        std::size_t p = cur + AE_HEADER_SIZE;
        img.raw(p, e.name.data(), e.name.size());
        p += e.name.size();
        img.raw(p, e.data.data(), e.data.size());
        cur = p + e.data.size();
    }
}

void writeInodeHeader(Img& img, std::uint64_t block, std::uint32_t num) {
    const std::size_t base = static_cast<std::size_t>(block) * BS;
    img.w32(base + IN_MAGIC, kInodeMagic);
    img.w32(base + IN_NUM, num);
    img.w32(base + IN_UID, 0);
    img.w32(base + IN_GID, 0);
    img.w32(base + IN_MODE, 0100644u);
    img.w32(base + IN_FLAGS, 0);
    img.w64(base + IN_CTIME, 0);
    img.w64(base + IN_MTIME, 0);
}

void writeSmallEntry(Img& img, std::size_t inodeBase, std::size_t& cursor,
                     std::uint32_t type, const std::string& name, const std::string& data) {
    const std::size_t off = inodeBase + cursor;
    img.w32(off + SD_TYPE, type);
    img.w16(off + SD_NAME_SIZE, static_cast<std::uint16_t>(name.size()));
    img.w16(off + SD_DATA_SIZE, static_cast<std::uint16_t>(data.size()));
    std::size_t p = off + SD_HEADER_SIZE;
    img.raw(p, name.data(), name.size());
    p += name.size();
    img.raw(p, data.data(), data.size());
    cursor += SD_HEADER_SIZE + name.size() + data.size();
}

// Mark every block in [start, start+len) as used in the block bitmap.
void markBitmap(std::vector<bool>& used, std::uint64_t start, std::uint64_t len) {
    for (std::uint64_t b = start; b < start + len && b < NBLOCKS; ++b) used[static_cast<std::size_t>(b)] = true;
}

Image buildValidInternal() {
    Img img;
    std::vector<bool> used(static_cast<std::size_t>(NBLOCKS), false);

    // ---- Superblock ----------------------------------------------------
    img.w32(OFF_SB + SB_MAGIC1, kSuperblockMagic1);
    img.w32(OFF_SB + SB_MAGIC2, kSuperblockMagic2);
    img.w32(OFF_SB + SB_MAGIC3, kSuperblockMagic3);
    img.w32(OFF_SB + SB_BLOCK_SIZE, BS);
    img.w32(OFF_SB + SB_BLOCK_SHIFT, SHIFT);
    img.w64(OFF_SB + SB_NUM_BLOCKS, NBLOCKS);
    img.w32(OFF_SB + SB_INODE_SIZE, INODE_SIZE);
    img.w32(OFF_SB + SB_BLOCKS_PER_AG, BPAG);
    img.w32(OFF_SB + SB_AG_SHIFT, AGSHIFT);
    img.w32(OFF_SB + SB_NUM_AGS, NAGS);
    img.runAt(OFF_SB + SB_LOG_RUN, 0, static_cast<std::uint16_t>(BLK_LOG), LOG_LEN);
    img.runAt(OFF_SB + SB_ROOT_RUN, 0, static_cast<std::uint16_t>(BLK_ROOT_INODE), 1);
    img.runAt(OFF_SB + SB_INDICES_RUN, 7, 0, IND_RUN_LEN);

    // ---- Reserved metadata regions ------------------------------------
    markBitmap(used, 0, 2);                 // boot + superblock window
    markBitmap(used, BLK_BITMAP, 1);        // block bitmap
    markBitmap(used, BLK_LOG, LOG_LEN);     // journal/log
    img.raw(static_cast<std::size_t>(BLK_LOG) * BS, "BFS-JOURNAL-v1", 15);

    // Bitmap bits (one bit per block) at BLK_BITMAP.
    for (std::size_t b = 0; b < used.size(); ++b) {
        if (used[b]) img.bytes[static_cast<std::size_t>(BLK_BITMAP) * BS + b / 8] |=
                         static_cast<std::uint8_t>(1u << (b % 8));
    }
    std::uint64_t usedCount = 0;
    for (bool u : used) usedCount += u ? 1 : 0;
    img.w64(OFF_SB + SB_USED_BLOCKS, usedCount);

    // ---- Root directory B+Tree (hosted by root inode direct[0]) --------
    img.w32(BT_HDR_OFF + BH_MAGIC, kBTreeHeaderMagic);
    img.w32(BT_HDR_OFF + BH_NODE_SIZE, 1024);
    img.w32(BT_HDR_OFF + BH_MAX_LEVELS, 2);
    img.w32(BT_HDR_OFF + BH_RESERVED, 0);
    img.w64(BT_HDR_OFF + BH_ROOT_NODE_PTR, BT_NODE_ROOT);
    img.w64(BT_HDR_OFF + BH_FREE_NODE_PTR, 0);

    writeNode(img, BT_NODE_ROOT, NodeSpec{0, 0, 0, {"aa", "mm"}, {BT_NODE_L0, BT_NODE_L1}});
    writeNode(img, BT_NODE_L0,
              NodeSpec{0, BT_NODE_L1, BT_NODE_OVF, {"0a", "0b"}, {100, 101}});
    writeNode(img, BT_NODE_L1, NodeSpec{BT_NODE_L0, 0, 0, {"0c", "0d"}, {102, 103}});
    writeNode(img, BT_NODE_OVF, NodeSpec{0, 0, 0, {"0e"}, {104}});
    markBitmap(used, BT_RUN_BLK, BT_RUN_LEN);

    // ---- Indices B+Tree -----------------------------------------------
    img.w32(IND_HDR_OFF + BH_MAGIC, kBTreeHeaderMagic);
    img.w32(IND_HDR_OFF + BH_NODE_SIZE, 1024);
    img.w32(IND_HDR_OFF + BH_MAX_LEVELS, 1);
    img.w32(IND_HDR_OFF + BH_RESERVED, 0);
    img.w64(IND_HDR_OFF + BH_ROOT_NODE_PTR, IND_NODE_ROOT);
    img.w64(IND_HDR_OFF + BH_FREE_NODE_PTR, 0);
    writeNode(img, IND_NODE_ROOT, NodeSpec{0, 0, 0, {"ix"}, {900}});
    markBitmap(used, IND_RUN_BLK, IND_RUN_LEN);

    // ---- Root inode (number 1) ----------------------------------------
    writeInodeHeader(img, BLK_ROOT_INODE, 1);
    const std::size_t rootBase = static_cast<std::size_t>(BLK_ROOT_INODE) * BS;
    img.runAt(rootBase + IN_DATA_STREAM + DS_DIRECT + 0 * kBlockRunSize,
              0, static_cast<std::uint16_t>(BT_RUN_BLK), BT_RUN_LEN);
    img.w64(rootBase + IN_DATA_STREAM + DS_MAX_DIRECT_RANGE,
            std::uint64_t(BT_RUN_LEN) * BS);
    img.w64(rootBase + IN_DATA_STREAM + DS_SIZE, 2048);
    img.runAt(rootBase + IN_ATTR_RUN, 2, 0, 1); // -> D0 at block 64
    std::size_t sdCursor = IN_SMALL_DATA;
    writeSmallEntry(img, rootBase, sdCursor, 1, "user", "root");
    writeSmallEntry(img, rootBase, sdCursor, 2, "mnt", "v1");
    markBitmap(used, BLK_ROOT_INODE, 1);

    // ---- Rich inode 100 with direct + indirect + double trees ----------
    writeInodeHeader(img, BLK_A, 100);
    const std::size_t aBase = static_cast<std::size_t>(BLK_A) * BS;
    for (std::uint16_t i = 0; i < DS_DIRECT_COUNT; ++i) {
        img.runAt(aBase + IN_DATA_STREAM + DS_DIRECT + std::size_t(i) * kBlockRunSize,
                  1, static_cast<std::uint16_t>(1 + i), 1); // AG1 starts 1..12
    }
    img.w64(aBase + IN_DATA_STREAM + DS_MAX_DIRECT_RANGE,
            std::uint64_t(DS_DIRECT_COUNT) * BS);
    img.runAt(aBase + IN_DATA_STREAM + DS_INDIRECT, 1,
              static_cast<std::uint16_t>(A_IND_TBL - 32), 1); // start 13
    img.w64(aBase + IN_DATA_STREAM + DS_MAX_INDIRECT_RANGE, 4 * BS);
    img.runAt(aBase + IN_DATA_STREAM + DS_DOUBLE_INDIRECT, 1,
              static_cast<std::uint16_t>(A_DBL_TOP - 32), 1); // start 18
    img.w64(aBase + IN_DATA_STREAM + DS_MAX_DOUBLE_RANGE, 4 * BS);
    img.w64(aBase + IN_DATA_STREAM + DS_SIZE, 9000); // mapped cap is 10240
    img.runAt(aBase + IN_ATTR_RUN, 1, static_cast<std::uint16_t>(A_ATTR - 32), 1);
    std::size_t aSd = IN_SMALL_DATA;
    writeSmallEntry(img, aBase, aSd, 1, "x", "y");
    markBitmap(used, BLK_A, 1);
    markBitmap(used, 33, DS_DIRECT_COUNT);    // direct blocks 33..44
    markBitmap(used, A_IND_TBL, 1);
    markBitmap(used, 46, 4);                   // indirect data 46..49
    markBitmap(used, A_DBL_TOP, 1);
    markBitmap(used, A_DBL_L1A, 2);           // L1 blocks 51..52
    markBitmap(used, 53, 4);                   // double data 53..56
    markBitmap(used, A_ATTR, 1);

    // Single-indirect table at block 45.
    const std::size_t indTbl = static_cast<std::size_t>(A_IND_TBL) * BS;
    for (std::uint16_t i = 0; i < 4; ++i) {
        img.runAt(indTbl + std::size_t(i) * kBlockRunSize, 1,
                  static_cast<std::uint16_t>(14 + i), 1); // blocks 46..49
    }

    // Double-indirect top table at block 50 -> L1 tables at 51/52.
    const std::size_t dblTop = static_cast<std::size_t>(A_DBL_TOP) * BS;
    img.runAt(dblTop + 0 * kBlockRunSize, 1, static_cast<std::uint16_t>(A_DBL_L1A - 32), 1);
    img.runAt(dblTop + 1 * kBlockRunSize, 1, static_cast<std::uint16_t>(A_DBL_L1B - 32), 1);
    const std::size_t l1a = static_cast<std::size_t>(A_DBL_L1A) * BS;
    img.runAt(l1a + 0 * kBlockRunSize, 1, 21, 1); // D0 -> block 53
    img.runAt(l1a + 1 * kBlockRunSize, 1, 22, 1); // D1 -> block 54
    const std::size_t l1b = static_cast<std::size_t>(A_DBL_L1B) * BS;
    img.runAt(l1b + 0 * kBlockRunSize, 1, 23, 1); // D2 -> block 55
    img.runAt(l1b + 1 * kBlockRunSize, 1, 24, 1); // D3 -> block 56

    // ---- Attribute directories (valid DAG: D0 -> D1) ------------------
    writeAttrDir(img, D0_BLK, {AttrEntrySpec{"user", "root", 1, RunSpec{2, 1, 1}}});
    writeAttrDir(img, D1_BLK, {AttrEntrySpec{"nest", "deep", 3, RunSpec{0, 0, 0}}});
    writeAttrDir(img, A_ATTR, {AttrEntrySpec{"kind", "file", 2, RunSpec{0, 0, 0}}});
    markBitmap(used, D0_BLK, 2); // D0 + D1

    // ---- Simpler child inodes referenced by the root directory tree ----
    writeInodeHeader(img, BLK_B, 101);
    const std::size_t bBase = static_cast<std::size_t>(BLK_B) * BS;
    img.runAt(bBase + IN_DATA_STREAM + DS_DIRECT, 3,
              static_cast<std::uint16_t>(B_DIRECT - 3 * BPAG), 2); // {3,1,2}
    img.w64(bBase + IN_DATA_STREAM + DS_MAX_DIRECT_RANGE, 2 * BS);
    img.w64(bBase + IN_DATA_STREAM + DS_SIZE, 512);
    markBitmap(used, BLK_B, 1);
    markBitmap(used, B_DIRECT, 2);

    writeInodeHeader(img, BLK_SUB, 102);
    const std::size_t subBase = static_cast<std::size_t>(BLK_SUB) * BS;
    img.runAt(subBase + IN_DATA_STREAM + DS_DIRECT, 4,
              static_cast<std::uint16_t>(SUB_DIRECT - 4 * BPAG), 1);
    img.w64(subBase + IN_DATA_STREAM + DS_SIZE, 128);
    markBitmap(used, BLK_SUB, 1);
    markBitmap(used, SUB_DIRECT, 1);

    writeInodeHeader(img, BLK_GAMMA, 103);
    const std::size_t gBase = static_cast<std::size_t>(BLK_GAMMA) * BS;
    img.runAt(gBase + IN_DATA_STREAM + DS_DIRECT, 5,
              static_cast<std::uint16_t>(GAMMA_DIRECT - 5 * BPAG), 1);
    img.w64(gBase + IN_DATA_STREAM + DS_SIZE, 256);
    markBitmap(used, BLK_GAMMA, 1);
    markBitmap(used, GAMMA_DIRECT, 1);

    writeInodeHeader(img, BLK_DELTA, 104);
    const std::size_t dBase = static_cast<std::size_t>(BLK_DELTA) * BS;
    img.runAt(dBase + IN_DATA_STREAM + DS_DIRECT, 6,
              static_cast<std::uint16_t>(DELTA_DIRECT - 6 * BPAG), 1);
    img.w64(dBase + IN_DATA_STREAM + DS_SIZE, 512);
    markBitmap(used, BLK_DELTA, 1);
    markBitmap(used, DELTA_DIRECT, 1);

    // Refresh bitmap after all marks.
    std::memset(img.bytes.data() + static_cast<std::size_t>(BLK_BITMAP) * BS, 0, BS);
    std::uint64_t finalUsed = 0;
    for (std::size_t b = 0; b < used.size(); ++b) {
        if (used[b]) img.bytes[static_cast<std::size_t>(BLK_BITMAP) * BS + b / 8] |=
                         static_cast<std::uint8_t>(1u << (b % 8));
    }
    for (bool u : used) finalUsed += u ? 1 : 0;
    img.w64(OFF_SB + SB_USED_BLOCKS, finalUsed);
    return img.bytes;
}

Image copyValid() { return buildValidInternal(); }

void writeFile(const std::string& dir, const std::string& name, const Image& img) {
    std::ofstream out(dir + "/" + name, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
}

} // namespace

const char* validFileName() { return "valid.bfs"; }

Image buildValid() { return buildValidInternal(); }

Image makeSuperblockOverflow() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w32(OFF_SB + SB_AG_SHIFT, 33);
    m.w32(OFF_SB + SB_NUM_AGS, 0x80000000u); // 2^31 * 2^33 == 2^64 -> wrap
    return m.bytes;
}

Image makeSuperblockExceedsImage() {
    Image img = copyValid();
    img.resize(2048); // still contains the full superblock fields (<=588)
    return img;
}

Image makeDoubleIndirectOverlap() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // Corrupt the D0 double-indirect data descriptor (L1A table entry 0) to
    // alias inode 100's direct[0] run {ag=1,start=1,len=1} at block 33.
    m.runAt(OFF_A_DBL_D0, 1, 1, 1);
    return m.bytes;
}

Image makeDoubleIndirectCrossFile() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // D3 (L1B table entry 1) aliases inode 101's direct run {ag=3,start=1,len=2}.
    m.runAt(OFF_A_DBL_D3, 3, 1, 2);
    return m.bytes;
}

Image makeBTreeCycle() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // Leaf L1's left sibling pointer crosses back to the root node (9216).
    m.w64(OFF_L1_LEFT, BT_NODE_ROOT);
    return m.bytes;
}

Image makeBTreeSelfLoop() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w64(OFF_N0_RIGHT, BT_NODE_ROOT); // root right pointer references itself
    return m.bytes;
}

Image makeBTreeKeyOverflow() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // count=2 -> tables cost 20; keyLength 1005 => total 1025 > node_size 1024.
    m.w16(OFF_N0_KEYLEN, 1005);
    return m.bytes;
}

Image makeBTreeUnaligned() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w64(OFF_BT_HDR_ROOTPTR, BT_NODE_ROOT + 1); // 9217 not a multiple of 1024
    return m.bytes;
}

Image makeBTreeDepthExceeded() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w32(OFF_BT_HDR_LEVELS, 1); // real downward path is root->leaf = depth 2
    return m.bytes;
}

Image makeAttrCycle() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // D1's nested child run now points back at D0 (block 64): D0 -> D1 -> D0.
    m.runAt(OFF_D1_CHILD, 2, 0, 1);
    return m.bytes;
}

Image makeAttrSelfLoop() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // Inode 100's attributes run points at its own inode block 32 (AG1 start 0).
    m.runAt(OFF_A_ATTR, 1, 0, 1);
    return m.bytes;
}

Image makeSmallDataOverflow() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w16(OFF_ROOT_SD_NAME, 0xFFFF); // 65535 + data 4 >> inode_size 512
    return m.bytes;
}

Image makeRunLengthZero() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // Inode 100 direct[3] keeps ag/start but sets len == 0.
    m.runAt(OFF_A_DIRECT3, 1, 4, 0);
    return m.bytes;
}

Image makeRunInvadesMetadata() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    // Inode 100 direct[0] is forged to global blocks [0,2), the boot +
    // superblock reserved window.
    m.runAt(OFF_A_DIRECT0, 0, 0, 2);
    return m.bytes;
}

Image makeStreamSizeTooLarge() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w64(OFF_A_SIZE, 1'000'000u); // mapped data cap is 10240 bytes
    return m.bytes;
}

Image makeSuperblockMagic() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w32(OFF_SB + SB_MAGIC1, 0xDEADBEEFu);
    return m.bytes;
}

Image makeInvalidBlockSize() {
    Image img = copyValid();
    Img m;
    m.bytes = std::move(img);
    m.w32(OFF_SB + SB_BLOCK_SIZE, 1000); // not a power of two
    return m.bytes;
}

int writeFixtures(const std::string& dir) {
    // Best-effort directory creation (the caller normally creates it).
    (void)std::system(("mkdir -p " + dir).c_str());
    int n = 0;
    struct Fixture { const char* name; Image (*fn)(); };
    const Fixture fixtures[] = {
        {"valid.bfs", buildValid},
        {"bad_superblock_overflow.bfs", makeSuperblockOverflow},
        {"bad_superblock_exceeds_image.bfs", makeSuperblockExceedsImage},
        {"bad_double_indirect_overlap.bfs", makeDoubleIndirectOverlap},
        {"bad_double_indirect_cross_file.bfs", makeDoubleIndirectCrossFile},
        {"bad_btree_cycle.bfs", makeBTreeCycle},
        {"bad_btree_self_loop.bfs", makeBTreeSelfLoop},
        {"bad_btree_key_overflow.bfs", makeBTreeKeyOverflow},
        {"bad_btree_unaligned.bfs", makeBTreeUnaligned},
        {"bad_btree_depth_exceeded.bfs", makeBTreeDepthExceeded},
        {"bad_attr_cycle.bfs", makeAttrCycle},
        {"bad_attr_self_loop.bfs", makeAttrSelfLoop},
        {"bad_small_data_overflow.bfs", makeSmallDataOverflow},
        {"bad_run_length_zero.bfs", makeRunLengthZero},
        {"bad_run_invades_metadata.bfs", makeRunInvadesMetadata},
        {"bad_stream_size_too_large.bfs", makeStreamSizeTooLarge},
        {"bad_superblock_magic.bfs", makeSuperblockMagic},
        {"bad_invalid_block_size.bfs", makeInvalidBlockSize},
    };
    for (const Fixture& f : fixtures) {
        writeFile(dir, f.name, f.fn());
        ++n;
    }
    return n;
}

} // namespace bfsfixture
