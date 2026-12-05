// Sample image factory for lmdb_audit.  Header-only; shared by the
// lmdb-make-samples tool and the unit tests so the shipped sample files and
// the in-test fixtures are produced by exactly the same builder.
#ifndef LMDB_AUDIT_TOOLS_SAMPLE_FACTORY_H
#define LMDB_AUDIT_TOOLS_SAMPLE_FACTORY_H

#include "lmdb_audit/lmdb_format.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace samplegen {

using lmdb_audit::fmt::store_le_u16;
using lmdb_audit::fmt::store_le_u32;
using lmdb_audit::fmt::store_le_u64;
using namespace lmdb_audit::fmt;

class ImageBuilder {
public:
    uint32_t psize;
    std::vector<uint8_t> bytes;

    explicit ImageBuilder(uint32_t page_size = 4096) : psize(page_size), bytes(size_t(2) * page_size, 0) {}

    void ensure_pages(uint32_t count) {
        size_t needed = size_t(count) * psize;
        if (bytes.size() < needed) bytes.resize(needed, 0);
    }

    uint8_t* page(uint32_t pgno) {
        ensure_pages(pgno + 1);
        return bytes.data() + size_t(pgno) * psize;
    }

    void w16(uint32_t pgno, uint32_t off, uint16_t value) {
        store_le_u16(page(pgno) + off, value);
    }
    void w32(uint32_t pgno, uint32_t off, uint32_t value) {
        store_le_u32(page(pgno) + off, value);
    }
    void w64(uint32_t pgno, uint32_t off, uint64_t value) {
        store_le_u64(page(pgno) + off, value);
    }
    void write_raw(uint32_t pgno, uint32_t off, const void* data, size_t length) {
        std::memcpy(page(pgno) + off, data, length);
    }

    std::vector<uint8_t> take() { return std::move(bytes); }
};

inline std::vector<uint8_t> u32_bytes(uint32_t value) {
    std::vector<uint8_t> out(4);
    store_le_u32(out.data(), value);
    return out;
}

inline std::vector<uint8_t> make_subdb_record(uint32_t root, uint64_t depth = 1,
                                              uint32_t flags = 0, uint64_t entries = 1) {
    std::vector<uint8_t> record(kDbSize, 0);
    store_le_u32(record.data() + kDbFlagsOff, flags);
    store_le_u64(record.data() + kDbDepthOff, depth);
    store_le_u32(record.data() + kDbRootOff, root);
    store_le_u64(record.data() + kDbEntriesOff, entries);
    return record;
}

// Writes the canonical lmdb09 dual-meta record at meta page `meta_pg` (0 or 1).
inline void write_meta_lmdb09(ImageBuilder& b, uint32_t meta_pg, uint64_t txnid,
                              uint32_t free_root, uint32_t main_root, uint64_t last_pg,
                              uint64_t free_depth = 1, uint64_t main_depth = 1,
                              uint32_t psize_override = 0, uint64_t mapsize = 0) {
    uint32_t ps = psize_override != 0 ? psize_override : b.psize;
    uint8_t* meta = b.page(meta_pg);
    store_le_u32(meta + kMetaMagicOff, kMdbMagic);
    store_le_u32(meta + kMetaVersionOff, kMdbDataVersion);
    store_le_u64(meta + kMetaAddressOff, 0);
    // LMDB's default mapsize is 10 MiB (0xA00000, not a power of two); using
    // that realistic value also keeps the flat64 dialect decoy unambiguous.
    store_le_u64(meta + kMetaMapsizeOff, mapsize != 0 ? mapsize : 10ull * 1024 * 1024);

    store_le_u32(meta + kMetaPsizeOff, ps);
    store_le_u32(meta + kMetaFreeFlagsOff, 0);
    store_le_u64(meta + kMetaFreeDepthOff, free_depth);
    store_le_u32(meta + kMetaFreeRootOff, free_root);
    store_le_u64(meta + kMetaFreeEntriesOff, 2);

    store_le_u32(meta + kMetaMainDbOff + kDbPadOff, 0);
    store_le_u32(meta + kMetaMainFlagsOff, 0);
    store_le_u64(meta + kMetaMainDepthOff, main_depth);
    store_le_u32(meta + kMetaMainRootOff, main_root);
    store_le_u64(meta + kMetaMainEntriesOff, 4);

    store_le_u64(meta + kMetaLastPgOff, last_pg);
    store_le_u64(meta + kMetaTxnidOff, txnid);
}

// Writes the flat64 meta dialect used by the wrap sample.
inline void write_meta_flat64(ImageBuilder& b, uint32_t meta_pg, uint64_t txnid,
                              uint64_t psize, uint64_t last_pg, uint32_t free_root,
                              uint32_t main_root, uint64_t free_depth = 1,
                              uint64_t main_depth = 1) {
    uint8_t* meta = b.page(meta_pg);
    store_le_u32(meta + kFlatMagicOff, kMdbMagic);
    store_le_u32(meta + kFlatVersionOff, 1);
    store_le_u64(meta + kFlatTxnidOff, txnid);
    store_le_u64(meta + kFlatPsizeOff, psize);
    store_le_u64(meta + kFlatLastPgOff, last_pg);
    store_le_u32(meta + kFlatFreeRootOff, free_root);
    store_le_u32(meta + kFlatMainRootOff, main_root);
    store_le_u64(meta + kFlatFreeDepthOff, free_depth);
    store_le_u64(meta + kFlatMainDepthOff, main_depth);
}

// Builds a well-formed branch/leaf page with a slot array and top-packed nodes.
class PageWriter {
public:
    ImageBuilder& builder;
    uint32_t pgno;
    uint16_t lower = kPagePtrsOff;
    uint32_t upper;

    PageWriter(ImageBuilder& b, uint32_t pg, uint16_t flags) : builder(b), pgno(pg) {
        upper = b.psize;
        builder.w64(pgno, kPagePgnoOff, pgno);
        builder.w16(pgno, kPagePadOff, 0);
        builder.w16(pgno, kPageFlagsOff, flags);
        builder.w16(pgno, kPageLowerOff, lower);
        builder.w16(pgno, kPageUpperOff, static_cast<uint16_t>(upper));
    }

    uint16_t add_node(const std::string& key, const std::vector<uint8_t>& body,
                      uint16_t flags, uint32_t logical_rsize = 0) {
        uint16_t klen = static_cast<uint16_t>(key.size());
        uint32_t rsize = logical_rsize != 0 ? logical_rsize
                                            : static_cast<uint32_t>(body.size());
        uint32_t total = kNodeHeaderSize + klen + static_cast<uint32_t>(body.size());
        upper -= total;
        uint16_t node_off = static_cast<uint16_t>(upper);

        uint8_t* node = builder.page(pgno) + node_off;
        store_le_u16(node + kNodeLoOff, static_cast<uint16_t>(rsize & 0xffffu));
        store_le_u16(node + kNodeHiOff, static_cast<uint16_t>((rsize >> 16) & 0xffffu));
        store_le_u16(node + kNodeFlagsOff, flags);
        store_le_u16(node + kNodeKsizeOff, klen);
        std::memcpy(node + kNodeDataOff, key.data(), klen);
        if (!body.empty()) {
            std::memcpy(node + kNodeDataOff + klen, body.data(), body.size());
        }

        builder.w16(pgno, lower, node_off);
        lower = static_cast<uint16_t>(lower + 2);
        builder.w16(pgno, kPageLowerOff, lower);
        builder.w16(pgno, kPageUpperOff, static_cast<uint16_t>(upper));
        return node_off;
    }

    uint16_t add_branch(const std::string& key, uint64_t child_pgno) {
        uint16_t klen = static_cast<uint16_t>(key.size());
        uint32_t total = kNodeHeaderSize + klen;
        upper -= total;
        uint16_t node_off = static_cast<uint16_t>(upper);

        uint8_t* node = builder.page(pgno) + node_off;
        store_le_u16(node + kNodeLoOff, static_cast<uint16_t>(child_pgno & 0xffffull));
        store_le_u16(node + kNodeHiOff,
                     static_cast<uint16_t>((child_pgno >> 16) & 0xffffull));
        store_le_u16(node + kNodeFlagsOff,
                     static_cast<uint16_t>((child_pgno >> 32) & 0xffffull));
        store_le_u16(node + kNodeKsizeOff, klen);
        std::memcpy(node + kNodeDataOff, key.data(), klen);

        builder.w16(pgno, lower, node_off);
        lower = static_cast<uint16_t>(lower + 2);
        builder.w16(pgno, kPageLowerOff, lower);
        builder.w16(pgno, kPageUpperOff, static_cast<uint16_t>(upper));
        return node_off;
    }
};

inline void write_overflow_page(ImageBuilder& b, uint32_t pgno, uint32_t next_link) {
    b.w64(pgno, kPagePgnoOff, pgno);
    b.w16(pgno, kPagePadOff, 0);
    b.w16(pgno, kPageFlagsOff, kPageOverflow);
    b.w32(pgno, kOverflowLinkOff, next_link);
}

inline std::map<std::string, std::vector<uint8_t>> build_all_samples() {
    std::map<std::string, std::vector<uint8_t>> samples;

    // ------------------------------------------------------------------
    // benign/clean_kv_4k.mdb : full compliant image with MAIN leaf, FREE
    // leaf, one F_SUBDATA database and a two-page F_BIGDATA overflow chain.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("alpha", std::vector<uint8_t>{'1'}, 0);
            main.add_node("big", u32_bytes(5), kNodeBigData, 5000);
            main.add_node("hello", std::vector<uint8_t>{'w', 'o', 'r', 'l', 'd'}, 0);
            main.add_node("mydb", make_subdb_record(4, 1, 0, 2), kNodeSubData);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("free-0005", std::vector<uint8_t>{0x05, 0x00, 0x00, 0x00}, 0);
            free_tree.add_node("free-0006", std::vector<uint8_t>{0x06, 0x00, 0x00, 0x00}, 0);
        }
        {
            PageWriter sub(b, 4, kPageLeaf);
            sub.add_node("k1", std::vector<uint8_t>{'v', '1'}, 0);
            sub.add_node("k2", std::vector<uint8_t>{'v', '2'}, 0);
        }
        write_overflow_page(b, 5, 6);
        write_overflow_page(b, 6, 0);
        write_meta_lmdb09(b, 0, 2, 3, 2, 6, 1, 1);
        write_meta_lmdb09(b, 1, 3, 3, 2, 6, 1, 1);
        samples["benign/clean_kv_4k.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // benign/clean_kv_8k_branch.mdb : 8 KiB pages with a real branch root
    // fanning out to two leaf pages and a separate FREE tree.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(8192);
        {
            PageWriter root(b, 2, kPageBranch);
            root.add_branch("a", 3);
            root.add_branch("m", 4);
        }
        {
            PageWriter left(b, 3, kPageLeaf);
            left.add_node("a1", std::vector<uint8_t>{'v', '1'}, 0);
            left.add_node("a2", std::vector<uint8_t>{'v', '2'}, 0);
        }
        {
            PageWriter right(b, 4, kPageLeaf);
            right.add_node("m1", std::vector<uint8_t>{'v', '1'}, 0);
            right.add_node("m2", std::vector<uint8_t>{'v', '2'}, 0);
        }
        {
            PageWriter free_tree(b, 5, kPageLeaf);
            free_tree.add_node("free-root", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 5, 2, 5, 1, 2);
        write_meta_lmdb09(b, 1, 3, 5, 2, 5, 1, 2);
        samples["benign/clean_kv_8k_branch.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/bad_magic.mdb : page 0 meta magic corrupted; page 1 is the
    // valid newer snapshot and the tree itself is intact.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("hello", std::vector<uint8_t>{'w', 'o', 'r', 'l', 'd'}, 0);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("free", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 3, 2, 3);
        write_meta_lmdb09(b, 1, 3, 3, 2, 3);
        b.w32(0, kMetaMagicOff, 0x12345678u);
        samples["malicious/bad_magic.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/bad_pagesize.mdb : mm_psize is not a power of two.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("k", std::vector<uint8_t>{'v'}, 0);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 3, 2, 3);
        write_meta_lmdb09(b, 1, 3, 3, 2, 3);
        b.w32(0, kMetaPsizeOff, 2000);
        b.w32(1, kMetaPsizeOff, 2000);
        samples["malicious/bad_pagesize.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/pgno_wrap.mdb : flat64 meta with u64 mm_psize = 2^60 and a
    // MAIN root pgno 16, so pgno * psize wraps uint64 to zero.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);  // physical buffer is only two 4 KiB pages
        write_meta_flat64(b, 0, 7, 1ULL << 60, 0x1234, 3, 16);
        samples["malicious/pgno_wrap.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/page_oob.mdb : MAIN root points far beyond the file.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 3, 999, 3);
        write_meta_lmdb09(b, 1, 3, 3, 999, 3);
        samples["malicious/page_oob.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/slot_out_of_range.mdb : slot 0 of the MAIN leaf holds 0xFFFF.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("k", std::vector<uint8_t>{'v'}, 0);
            b.w16(2, kPagePtrsOff, 0xFFFF);  // hijack slot[0]
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 3, 2, 3);
        write_meta_lmdb09(b, 1, 3, 3, 2, 3);
        samples["malicious/slot_out_of_range.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/node_overlap.mdb : two slots alias the same node range.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        uint16_t first_node_off = 0;
        {
            PageWriter main(b, 2, kPageLeaf);
            first_node_off = main.add_node("a", std::vector<uint8_t>{'x'}, 0);
            main.add_node("b", std::vector<uint8_t>{'y'}, 0);
            b.w16(2, kPagePtrsOff + 2, first_node_off);  // slot[1] -> slot[0] node
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 3, 2, 3);
        write_meta_lmdb09(b, 1, 3, 3, 2, 3);
        samples["malicious/node_overlap.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/branch_cycle.mdb : MAIN branch page has a child edge back
    // to itself.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter root(b, 2, kPageBranch);
            root.add_branch("a", 3);
            root.add_branch("b", 2);  // self cycle
        }
        {
            PageWriter leaf(b, 3, kPageLeaf);
            leaf.add_node("a1", std::vector<uint8_t>{'v'}, 0);
        }
        {
            PageWriter free_tree(b, 4, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 4, 2, 4, 1, 2);
        write_meta_lmdb09(b, 1, 3, 4, 2, 4, 1, 2);
        samples["malicious/branch_cycle.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/subdb_cycle.mdb : F_SUBDATA record root is a branch page
    // whose only edge loops back to the sub-database root.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("loopdb", make_subdb_record(4, 1, 0, 1), kNodeSubData);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        {
            PageWriter sub_root(b, 4, kPageBranch);
            sub_root.add_branch("x", 4);  // sub-tree self cycle
        }
        write_meta_lmdb09(b, 0, 2, 3, 2, 4);
        write_meta_lmdb09(b, 1, 3, 3, 2, 4);
        samples["malicious/subdb_cycle.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/overflow_cycle.mdb : BIGDATA -> overflow page 5 -> 6 -> 5.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("big", u32_bytes(5), kNodeBigData, 4096);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_overflow_page(b, 5, 6);
        write_overflow_page(b, 6, 5);  // cycle
        write_meta_lmdb09(b, 0, 2, 3, 2, 6);
        write_meta_lmdb09(b, 1, 3, 3, 2, 6);
        samples["malicious/overflow_cycle.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/db_alias.mdb : FREE_DBI and MAIN_DBI roots are both page 2.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter shared(b, 2, kPageLeaf);
            shared.add_node("k", std::vector<uint8_t>{'v'}, 0);
        }
        write_meta_lmdb09(b, 0, 8, 2, 2, 2);
        write_meta_lmdb09(b, 1, 9, 2, 2, 2);  // active newer meta
        samples["malicious/db_alias.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/overflow_covers_live.mdb : overflow chain link points at the
    // live MAIN root leaf page 2.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("big", u32_bytes(5), kNodeBigData, 100);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_overflow_page(b, 5, 2);  // chain covers live MAIN page 2
        write_meta_lmdb09(b, 0, 2, 3, 2, 5);
        write_meta_lmdb09(b, 1, 3, 3, 2, 5);
        samples["malicious/overflow_covers_live.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/depth_chain.mdb : 79 distinct branch pages forming a long
    // descent that exceeds the depth bomb limit (trigger at page 66).
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        for (uint32_t pg = 2; pg <= 80; ++pg) {
            PageWriter branch(b, pg, kPageBranch);
            branch.add_branch("k", pg + 1);
        }
        {
            PageWriter terminal(b, 81, kPageLeaf);
            terminal.add_node("end", std::vector<uint8_t>{'z'}, 0);
        }
        {
            PageWriter free_tree(b, 83, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 83, 2, 83, 1, 1);
        write_meta_lmdb09(b, 1, 3, 83, 2, 83, 1, 1);
        samples["malicious/depth_chain.mdb"] = b.take();
    }

    // ------------------------------------------------------------------
    // malicious/depth_bomb_meta.mdb : active meta advertises md_depth huge.
    // ------------------------------------------------------------------
    {
        ImageBuilder b(4096);
        {
            PageWriter main(b, 2, kPageLeaf);
            main.add_node("k", std::vector<uint8_t>{'v'}, 0);
        }
        {
            PageWriter free_tree(b, 3, kPageLeaf);
            free_tree.add_node("f", std::vector<uint8_t>{'x'}, 0);
        }
        write_meta_lmdb09(b, 0, 2, 3, 2, 3, 1, 1);
        write_meta_lmdb09(b, 1, 3, 3, 2, 3, 1, 100000);
        samples["malicious/depth_bomb_meta.mdb"] = b.take();
    }

    return samples;
}

}  // namespace samplegen

#endif  // LMDB_AUDIT_TOOLS_SAMPLE_FACTORY_H
