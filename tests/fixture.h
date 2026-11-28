// Synthetic vdev image builder used by the unit tests. Produces
// well-formed (or deliberately corrupted) ZFS label / uberblock / block
// tree layouts using the library's own checksum primitives.
#ifndef ZFSV_TEST_FIXTURE_H
#define ZFSV_TEST_FIXTURE_H

#include <array>
#include <cstdint>
#include <vector>

#include "zfsv/blkptr.h"
#include "zfsv/image.h"
#include "zfsv/types.h"

class ImageBuilder {
  public:
    explicit ImageBuilder(uint32_t ashift = 9, uint64_t data_bytes = 0x100000);

    // Allocates `bytes` (multiple of 512) in the data region; returns the
    // raw DVA offset in 512-byte sectors.
    uint64_t alloc(uint64_t bytes);

    static uint64_t phys_of(uint64_t raw_offset) {
        return zfsv::kDataRegionBase + (raw_offset << zfsv::kSectorShift);
    }

    void write_phys(uint64_t phys, const void* data, size_t len);

    void write_raw(uint64_t raw_offset, const void* data, size_t len) {
        write_phys(phys_of(raw_offset), data, len);
    }

    // Writes a leaf/indirect payload block and returns its blkptr with a
    // correctly computed checksum (fletcher4 / sha256 / none).
    zfsv::BlkptrInfo add_data_block(const std::vector<uint8_t>& payload,
                                    uint8_t cksum_type, uint8_t type,
                                    uint8_t lvl, uint64_t birth,
                                    bool byteorder_le = true);

    // Writes an indirect block containing `children` and returns its bp.
    zfsv::BlkptrInfo add_indirect_block(
        const std::vector<zfsv::BlkptrInfo>& children, uint8_t lvl,
        uint64_t birth, uint8_t cksum_type = zfsv::kChecksumFletcher4,
        uint8_t comp = zfsv::kCompressOff);

    // Writes a 512-byte gang header (with sealed zio_eck_t) referencing
    // `children` and returns the gang blkptr.
    zfsv::BlkptrInfo add_gang_block(
        const std::array<zfsv::BlkptrInfo, 3>& children, uint8_t lvl,
        uint64_t birth);

    // Writes a fully sealed uberblock into `label`/`slot`. When `corrupt`
    // is set a payload byte is flipped after sealing, breaking the
    // Fletcher-4 label checksum.
    void add_uberblock(uint32_t label, uint32_t slot, uint64_t txg,
                       const zfsv::BlkptrInfo& root, bool corrupt = false);

    // Builds a hostile blkptr by hand (no payload is written).
    static zfsv::BlkptrInfo make_bp(uint64_t asize_raw, uint32_t vdev,
                                    uint64_t offset_raw, bool gang,
                                    uint64_t lsize_raw, uint64_t psize_raw,
                                    uint8_t comp, uint8_t cksum,
                                    uint8_t type, uint8_t lvl, uint64_t birth,
                                    bool byteorder_le = true,
                                    bool dedup = false);

    // Overwrites the blkptr stored inside an already-written uberblock and
    // re-seals that uberblock's checksum.
    void replace_rootbp(uint32_t label, uint32_t slot,
                        const zfsv::BlkptrInfo& root);

    zfsv::MemoryImage mem_image() const { return zfsv::MemoryImage(img_); }
    std::vector<uint8_t>& image() { return img_; }
    uint64_t size() const { return img_.size(); }
    uint32_t ashift() const { return ashift_; }

  private:
    std::vector<uint8_t> img_;
    uint32_t ashift_;
    uint64_t next_sector_ = 0;
};

// Convenience: builds the standard valid image (4 labels, uberblock txg
// 100, two-level indirect tree with fletcher4 + sha256 leaves).
void build_standard_image(ImageBuilder& b, zfsv::BlkptrInfo& root_out,
                          uint64_t ub_txg = 100);

#endif // ZFSV_TEST_FIXTURE_H
