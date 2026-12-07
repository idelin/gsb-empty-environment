// advfs_image_builder.hpp - deterministic builder for crafted AdvFS images.
//
// Test support only. It emits byte streams that follow the same on-disk
// contract documented in include/advfs/advfs.hpp, so unit tests and the
// advfs_mkfixture tool exercise the real parser/engine.

#pragma once

#include "advfs/advfs.hpp"

#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace advfs::test {

using namespace advfs::layout;

struct ExtentEntrySpec {
    std::uint64_t logical_page = 0;
    std::uint64_t vd_blk = 0;
    std::uint32_t block_len = 0;
    std::uint32_t flags = 0;
};

class ImageBuilder {
public:
    ImageBuilder(std::uint32_t rb_pages = 1, std::uint32_t bmt_pages = 1,
                 std::uint32_t sbm_pages = 1, std::uint64_t volume_blocks = 4096,
                 std::uint32_t block_size = 512)
        : rb_pages_(rb_pages), bmt_pages_(bmt_pages), sbm_pages_(sbm_pages),
          volume_blocks_(volume_blocks), block_size_(block_size) {
        total_pages_ = 1u + rb_pages_ + bmt_pages_ + sbm_pages_;
        image_.assign(static_cast<std::size_t>(total_pages_) * kPageSize, 0);
    }

    std::uint32_t rbStartPage() const { return 1u; }
    std::uint32_t bmtStartPage() const { return 1u + rb_pages_; }
    std::uint32_t sbmStartPage() const { return 1u + rb_pages_ + bmt_pages_; }
    std::uint32_t totalPages() const { return total_pages_; }
    std::uint64_t volumeBlocks() const { return volume_blocks_; }
    std::uint32_t blockSize() const { return block_size_; }
    std::uint32_t rbPages() const { return rb_pages_; }
    std::uint32_t bmtPages() const { return bmt_pages_; }
    std::uint32_t sbmPages() const { return sbm_pages_; }

    std::uint8_t* absolutePage(std::uint32_t absolute_page) {
        return image_.data() + static_cast<std::size_t>(absolute_page) * kPageSize;
    }

    std::uint8_t* tablePage(TableKind kind, std::uint32_t page) {
        std::uint32_t start = 0;
        if (kind == TableKind::Rbmt) start = rbStartPage();
        else if (kind == TableKind::Bmt) start = bmtStartPage();
        else if (kind == TableKind::Sbm) start = sbmStartPage();
        else start = 0;
        return absolutePage(start + page);
    }

    std::uint8_t* mcellSlot(TableKind kind, std::uint32_t page, std::uint32_t slot) {
        return tablePage(kind, page) + kTablePageHeaderBytes +
               static_cast<std::size_t>(slot) * kMcellStride;
    }

    std::vector<std::uint8_t> tableBytes(TableKind kind) const {
        std::uint32_t start = 0;
        std::uint32_t pages = 0;
        if (kind == TableKind::Rbmt) { start = rbStartPage(); pages = rb_pages_; }
        else if (kind == TableKind::Bmt) { start = bmtStartPage(); pages = bmt_pages_; }
        else if (kind == TableKind::Sbm) { start = sbmStartPage(); pages = sbm_pages_; }
        const std::size_t offset = static_cast<std::size_t>(start) * kPageSize;
        const std::size_t length = static_cast<std::size_t>(pages) * kPageSize;
        return std::vector<std::uint8_t>(image_.begin() + offset,
                                         image_.begin() + offset + length);
    }

    void writeVolumeHeader() {
        std::uint8_t* header = absolutePage(0);
        std::memset(header, 0, kVolumeHeaderBytes);
        std::memcpy(header + kVolMagicOffset, kVolumeMagic, sizeof(kVolumeMagic));
        storeLe32(header + kVolVersionOffset, kVolumeVersion);
        storeLe32(header + kVolPageSizeOffset, kPageSize);
        storeLe32(header + kVolBlockSizeOffset, block_size_);
        storeLe64(header + kVolVolumeBlocksOffset, volume_blocks_);
        storeLe32(header + kVolRbmtPagesOffset, rb_pages_);
        storeLe32(header + kVolBmtPagesOffset, bmt_pages_);
        storeLe32(header + kVolSbmPagesOffset, sbm_pages_);
        storeLe32(header + kVolRbmtStartOffset, rbStartPage());
        storeLe32(header + kVolBmtStartOffset, bmtStartPage());
        storeLe32(header + kVolSbmStartOffset, sbmStartPage());
        storeLe32(header + kVolFlagsOffset, 0);
    }

    std::vector<std::uint8_t> build() {
        writeVolumeHeader();
        return image_;
    }

    const std::vector<std::uint8_t>& image() const { return image_; }

private:
    std::uint32_t rb_pages_;
    std::uint32_t bmt_pages_;
    std::uint32_t sbm_pages_;
    std::uint32_t total_pages_ = 0;
    std::uint64_t volume_blocks_;
    std::uint32_t block_size_;
    std::vector<std::uint8_t> image_;
};

// Writes the variable bsMRT record array into one Mcell slot payload.
class McellWriter {
public:
    McellWriter(std::uint8_t* slot,
                std::uint32_t next_mcid = kMcidEnd,
                std::uint32_t tag = kTagMcellUsed)
        : slot_(slot), payload_(slot + kMcellPayloadOffset) {
        std::memset(slot_, 0, kMcellStride);
        storeLe32(slot_ + kMcellNextMcidOffset, next_mcid);
        storeLe32(slot_ + kMcellTagOffset, tag);
        storeLe32(slot_ + kMcellFlagsOffset, 0);
        storeLe32(slot_ + kMcellBsmrtBytesOffset, 0);
    }

    std::uint32_t position() const { return pos_; }

    void writeRaw(const std::uint8_t* bytes, std::size_t length) {
        if (static_cast<std::uint64_t>(pos_) + length > kMcellPayloadCap) {
            throw std::runtime_error("McellWriter: payload overflow while building image");
        }
        std::memcpy(payload_ + pos_, bytes, length);
        pos_ += static_cast<std::uint32_t>(length);
    }

    void writeRecordHeader(std::uint32_t b_cnt, std::uint32_t b_type) {
        std::uint8_t header[kBsMrtHeaderSize];
        storeLe32(header + 0, b_cnt);
        storeLe32(header + 4, b_type);
        writeRaw(header, sizeof(header));
    }

    void writeAttr(std::uint64_t bf_id, bool active = true,
                   std::uint32_t file_type = 1, std::uint64_t size_bytes = 0) {
        std::vector<std::uint8_t> record(
            kBsMrtHeaderSize + kAttrPayloadBytes, 0);
        storeLe32(record.data() + 0, static_cast<std::uint32_t>(record.size()));
        storeLe32(record.data() + 4, kBsTypeAttr);
        std::uint8_t* body = record.data() + kBsMrtHeaderSize;
        storeLe64(body + kAttrBfIdOffset, bf_id);
        storeLe32(body + kAttrFlagsOffset, active ? kAttrFlagActive : 0);
        storeLe32(body + kAttrFileTypeOffset, file_type);
        storeLe64(body + kAttrSizeOffset, size_bytes);
        writeRaw(record.data(), record.size());
    }

    void writeExtents(std::uint32_t record_type,
                      const std::vector<ExtentEntrySpec>& entries,
                      std::uint32_t extent_flags = 0) {
        const std::uint32_t b_cnt =
            kBsMrtHeaderSize + kXtEntriesOffset +
            static_cast<std::uint32_t>(entries.size()) * kXtEntrySize;
        std::vector<std::uint8_t> record(b_cnt, 0);
        storeLe32(record.data() + 0, b_cnt);
        storeLe32(record.data() + 4, record_type);
        std::uint8_t* body = record.data() + kBsMrtHeaderSize;
        storeLe32(body + kXtEntryCountOffset, static_cast<std::uint32_t>(entries.size()));
        storeLe32(body + kXtFlagsOffset, extent_flags);
        for (std::uint32_t i = 0; i < entries.size(); ++i) {
            const ExtentEntrySpec& entry = entries[i];
            std::uint8_t* raw = body + kXtEntriesOffset +
                                static_cast<std::size_t>(i) * kXtEntrySize;
            storeLe64(raw + kXtLogicalPageOffset, entry.logical_page);
            storeLe64(raw + kXtVdBlkOffset, entry.vd_blk);
            storeLe32(raw + kXtBlockLenOffset, entry.block_len);
            storeLe32(raw + kXtEntryFlagsOffset, entry.flags);
        }
        writeRaw(record.data(), record.size());
    }

    void finish() {
        storeLe32(slot_ + kMcellBsmrtBytesOffset, pos_);
    }

private:
    std::uint8_t* slot_;
    std::uint8_t* payload_;
    std::uint32_t pos_ = 0;
};

class SbmWriter {
public:
    SbmWriter(ImageBuilder& builder, std::uint32_t page_index = 0)
        : page_(builder.tablePage(TableKind::Sbm, page_index)) {
        std::memset(page_, 0, kPageSize);
        storeLe32(page_ + kSbmMagicOffset, kSbmMagic);
        storeLe32(page_ + kSbmPageIndexOffset, page_index);
    }

    void setBit(std::uint64_t block, bool used = true) {
        if (block >= kSbmBitsPerPage) {
            throw std::runtime_error("SbmWriter: block outside SBM page coverage");
        }
        std::uint8_t* bitmap = page_ + kSbmBitmapOffset;
        const std::size_t byte_index = static_cast<std::size_t>(block / 8u);
        const std::uint8_t mask = static_cast<std::uint8_t>(1u << (block % 8u));
        if (used) bitmap[byte_index] |= mask;
        else bitmap[byte_index] &= static_cast<std::uint8_t>(~mask);
    }

    void setRange(std::uint64_t lo, std::uint64_t hi, bool used = true) {
        for (std::uint64_t block = lo; block < hi; ++block) setBit(block, used);
    }

    void finalize(std::uint32_t bit_count) {
        storeLe32(page_ + kSbmBitCountOffset, bit_count);
        storeLe32(page_ + kSbmBitmapBytesOffset, (bit_count + 7u) / 8u);
        std::uint32_t checksum = 0;
        const std::uint8_t* bitmap = page_ + kSbmBitmapOffset;
        for (std::uint32_t word = 0; word < kSbmBitmapCapBytes / 4u; ++word) {
            checksum ^= loadLe32(bitmap + word * 4u);
        }
        storeLe32(page_ + kSbmXorCheckOffset, checksum);
    }

    void corruptBitmapByte(std::uint32_t byte_offset, std::uint8_t mask) {
        page_[kSbmBitmapOffset + byte_offset] ^= mask;
    }

    void corruptCheckWord() {
        const std::uint32_t stored = loadLe32(page_ + kSbmXorCheckOffset);
        storeLe32(page_ + kSbmXorCheckOffset, stored ^ 0xFFFFFFFFu);
    }

    std::uint8_t* page() { return page_; }

private:
    std::uint8_t* page_;
};

inline void addFileMcell(ImageBuilder& builder, TableKind table,
                         std::uint32_t page, std::uint32_t slot,
                         std::uint64_t bf_id,
                         const std::vector<ExtentEntrySpec>& entries,
                         std::uint32_t next_mcid = kMcidEnd,
                         bool active = true,
                         std::uint32_t extent_type = kBsTypeXtnts) {
    McellWriter mcell(builder.mcellSlot(table, page, slot), next_mcid);
    mcell.writeAttr(bf_id, active);
    if (!entries.empty()) mcell.writeExtents(extent_type, entries);
    mcell.finish();
}

inline void addEmptyMcell(ImageBuilder& builder, TableKind table,
                          std::uint32_t page, std::uint32_t slot,
                          std::uint32_t next_mcid = kMcidEnd,
                          std::uint32_t tag = kTagMcellUsed) {
    McellWriter mcell(builder.mcellSlot(table, page, slot), next_mcid, tag);
    mcell.finish();
}

// ---------------------------------------------------------------------------
// Scenario images
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> buildGoodImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 1001,
                 {{0, 100, 8}}); // logicalPg=0, vdBlk=100, len=8
    SbmWriter sbm(builder, 0);
    sbm.setRange(100, 108, true);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildAllRecordTypesImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    McellWriter mcell(builder.mcellSlot(TableKind::Bmt, 0, 0));
    mcell.writeAttr(8001, true);
    mcell.writeExtents(kBsTypeXtnts, {{0, 200, 1}});
    mcell.writeExtents(kBsTypeXtraXtnts, {{1, 201, 1}});
    mcell.writeExtents(kBsTypeShadowXtnts, {{2, 202, 1}});
    mcell.finish();
    SbmWriter sbm(builder, 0);
    sbm.setRange(200, 203, true);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildCycleImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addEmptyMcell(builder, TableKind::Bmt, 0, 0, makeMcid(0, 1));
    addEmptyMcell(builder, TableKind::Bmt, 0, 1, makeMcid(0, 0));
    SbmWriter sbm(builder, 0);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildSelfReferenceImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addEmptyMcell(builder, TableKind::Bmt, 0, 0, makeMcid(0, 0));
    SbmWriter sbm(builder, 0);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildMcidRangeImage() {
    ImageBuilder builder(1, 1, 1, 4096); // exactly one BMT page
    addEmptyMcell(builder, TableKind::Bmt, 0, 0, makeMcid(1, 0));  // page 1 >= 1
    addEmptyMcell(builder, TableKind::Bmt, 0, 1, makeMcid(0, 28));  // slot 28 >= 28
    SbmWriter sbm(builder, 0);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildBsmrtFaultImage() {
    ImageBuilder builder(1, 1, 1, 4096);

    McellWriter zero_len(builder.mcellSlot(TableKind::Bmt, 0, 0));
    zero_len.writeRecordHeader(0, kBsTypeXtnts);
    zero_len.finish();

    McellWriter unaligned(builder.mcellSlot(TableKind::Bmt, 0, 1));
    unaligned.writeRecordHeader(7, kBsTypeXtnts); // 7 is not 4-aligned
    unaligned.finish();

    McellWriter overrun_mid(builder.mcellSlot(TableKind::Bmt, 0, 2));
    overrun_mid.writeAttr(7001, true);                 // 32 bytes at offset 0
    overrun_mid.writeRecordHeader(240, kBsTypeXtnts); // ends at 32 + 240 = 272 > 256
    overrun_mid.finish();

    McellWriter overrun_direct(builder.mcellSlot(TableKind::Bmt, 0, 3));
    overrun_direct.writeRecordHeader(300, kBsTypeXtnts); // 300 > payload cap
    overrun_direct.finish();

    SbmWriter sbm(builder, 0);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildMonotonicBadImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 4001,
                 {{10, 1200, 1}, {9, 1201, 1}, {11, 1202, 1}});
    SbmWriter sbm(builder, 0);
    sbm.setRange(1200, 1203, true);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildMonotonicGoodImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 4002,
                 {{0, 1300, 1}, {1, 1301, 1}, {2, 1302, 1}});
    SbmWriter sbm(builder, 0);
    sbm.setRange(1300, 1303, true);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildWrapImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    const std::uint64_t near_max = std::numeric_limits<std::uint64_t>::max() - 7;
    addFileMcell(builder, TableKind::Bmt, 0, 0, 4003,
                 {{0, near_max, 16}}); // vdBlk + 16 wraps uint64
    SbmWriter sbm(builder, 0);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildOutOfVolumeImage() {
    ImageBuilder builder(1, 1, 1, 1024); // volume boundary at block 1024
    addFileMcell(builder, TableKind::Bmt, 0, 0, 4004,
                 {{0, 1000, 64}}); // [1000, 1064) crosses 1024
    SbmWriter sbm(builder, 0);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildSbmXorImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 1001, {{0, 100, 8}});
    SbmWriter sbm(builder, 0);
    sbm.setRange(100, 108, true);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    sbm.corruptBitmapByte(0, 0xFF); // flip blocks 0..7 after checksum
    return builder.build();
}

inline std::vector<std::uint8_t> buildSbmCheckWordImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 1001, {{0, 100, 8}});
    SbmWriter sbm(builder, 0);
    sbm.setRange(100, 108, true);
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    sbm.corruptCheckWord();
    return builder.build();
}

inline std::vector<std::uint8_t> buildSbmContradictionImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 2001, {{0, 500, 4}});
    SbmWriter sbm(builder, 0);
    sbm.setBit(0, true); // unrelated allocated block; 500..503 deliberately free
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

inline std::vector<std::uint8_t> buildBlockAliasImage() {
    ImageBuilder builder(1, 1, 1, 4096);
    addFileMcell(builder, TableKind::Bmt, 0, 0, 3001, {{0, 700, 4}}); // [700,704)
    addFileMcell(builder, TableKind::Bmt, 0, 1, 3002, {{0, 702, 2}}); // [702,704)
    SbmWriter sbm(builder, 0);
    sbm.setRange(700, 704, true); // SBM agrees the blocks are used
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    return builder.build();
}

// One malicious image containing every detection class (CLI end-to-end fixture).
inline std::vector<std::uint8_t> buildKitchenSinkImage() {
    ImageBuilder builder(1, 2, 2, 4096); // two BMT pages, two SBM pages

    // Page 0: Mcell chain ring (slots 0 <-> 1).
    addEmptyMcell(builder, TableKind::Bmt, 0, 0, makeMcid(0, 1));
    addEmptyMcell(builder, TableKind::Bmt, 0, 1, makeMcid(0, 0));
    // Self-reference.
    addEmptyMcell(builder, TableKind::Bmt, 0, 2, makeMcid(0, 2));
    // nextMCId page out of range (BMT has 2 pages; page 2 is invalid).
    addEmptyMcell(builder, TableKind::Bmt, 0, 3, makeMcid(2, 0));

    // bsMRT structural faults.
    McellWriter zero_len(builder.mcellSlot(TableKind::Bmt, 0, 4));
    zero_len.writeRecordHeader(0, kBsTypeXtnts);
    zero_len.finish();

    McellWriter unaligned(builder.mcellSlot(TableKind::Bmt, 0, 5));
    unaligned.writeRecordHeader(6, kBsTypeXtnts); // 6 not 4-aligned
    unaligned.finish();

    McellWriter overrun(builder.mcellSlot(TableKind::Bmt, 0, 6));
    overrun.writeAttr(5000, true);
    overrun.writeRecordHeader(240, kBsTypeXtnts);
    overrun.finish();

    // Logical-page monotonicity violation (physical ranges stay valid).
    addFileMcell(builder, TableKind::Bmt, 0, 7, 5001,
                 {{5, 1200, 1}, {4, 1201, 1}});

    // 64-bit physical wrap.
    const std::uint64_t near_max = std::numeric_limits<std::uint64_t>::max() - 7;
    addFileMcell(builder, TableKind::Bmt, 0, 8, 5002, {{0, near_max, 16}});

    // Physical extent beyond volume boundary.
    addFileMcell(builder, TableKind::Bmt, 0, 9, 5003, {{0, 4000, 128}});

    // Active file whose blocks the SBM marks free (SBM contradiction).
    addFileMcell(builder, TableKind::Bmt, 0, 10, 5004, {{0, 500, 4}});

    // Two distinct bit files aliasing blocks 702..703.
    addFileMcell(builder, TableKind::Bmt, 0, 11, 5005, {{0, 700, 4}});
    addFileMcell(builder, TableKind::Bmt, 0, 12, 5006, {{0, 702, 2}});

    // A well-formed file on BMT page 1 exercises multi-page decoding.
    addFileMcell(builder, TableKind::Bmt, 1, 0, 5007, {{0, 900, 2}});

    SbmWriter sbm(builder, 0);
    sbm.setRange(1200, 1202, true); // monotonic-bad file's valid extents
    sbm.setRange(700, 704, true);   // aliased blocks are marked used
    sbm.setRange(900, 902, true);   // page-1 file
    // Blocks 500..503 (bf 5004) are intentionally left free.
    sbm.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));

    // Corrupt a *different* SBM page so its XOR fails while page 0 (which
    // carries the SBM contradiction and alias evidence) stays trustworthy.
    SbmWriter sbm_corrupt(builder, 1);
    sbm_corrupt.finalize(static_cast<std::uint32_t>(builder.volumeBlocks()));
    sbm_corrupt.corruptBitmapByte(4, 0xFF); // flip page-1 bitmap after XOR

    return builder.build();
}

} // namespace advfs::test
