#include "fixture.h"

#include "zfsv/eck.h"
#include "zfsv/fletcher.h"
#include "zfsv/sha256.h"
#include "zfsv/uberblock.h"

namespace {

constexpr uint8_t kTypeObjset = 11;   // DMU_OT_OBJSET (SPA metadata)
constexpr uint8_t kTypeUserData = 0x80; // DMU_OTN_* range (user data)

zfsv::Checksum checksum_of(const std::vector<uint8_t>& payload,
                           uint8_t cksum_type, bool byteorder_le) {
    zfsv::Checksum sum{{0, 0, 0, 0}};
    if (cksum_type == zfsv::kChecksumFletcher4) {
        sum = zfsv::fletcher4(payload.data(), payload.size(),
                              byteorder_le ? zfsv::Endian::kLittle
                                           : zfsv::Endian::kBig);
    } else if (cksum_type == zfsv::kChecksumSha256) {
        const zfsv::Sha256::Digest d =
            zfsv::Sha256::hash(payload.data(), payload.size());
        for (size_t i = 0; i < 4; ++i) {
            sum.word[i] = zfsv::read_le64(d.data() + i * 8);
        }
    }
    return sum;
}

} // namespace

ImageBuilder::ImageBuilder(uint32_t ashift, uint64_t data_bytes)
    : ashift_(ashift) {
    img_.resize(zfsv::kDataRegionBase + data_bytes + zfsv::kTailReserve, 0);
}

uint64_t ImageBuilder::alloc(uint64_t bytes) {
    const uint64_t sectors = bytes >> zfsv::kSectorShift;
    const uint64_t raw = next_sector_;
    next_sector_ += sectors;
    return raw;
}

void ImageBuilder::write_phys(uint64_t phys, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        img_[phys + i] = p[i];
    }
}

zfsv::BlkptrInfo ImageBuilder::make_bp(uint64_t asize_raw, uint32_t vdev,
                                       uint64_t offset_raw, bool gang,
                                       uint64_t lsize_raw, uint64_t psize_raw,
                                       uint8_t comp, uint8_t cksum,
                                       uint8_t type, uint8_t lvl,
                                       uint64_t birth, bool byteorder_le,
                                       bool dedup) {
    zfsv::BlkptrInfo bp;
    bp.empty = false;
    zfsv::DvaInfo& d = bp.dva[0];
    d.empty = false;
    d.asize_raw = asize_raw;
    d.vdev = vdev;
    d.gang = gang;
    d.offset_raw = offset_raw;
    bp.lsize_raw = lsize_raw;
    bp.psize_raw = psize_raw;
    bp.comp = comp;
    bp.cksum = cksum;
    bp.type = type;
    bp.lvl = lvl;
    bp.birth = birth;
    bp.phys_birth = birth;
    bp.byteorder = byteorder_le;
    bp.dedup = dedup;
    return bp;
}

zfsv::BlkptrInfo ImageBuilder::add_data_block(
    const std::vector<uint8_t>& payload, uint8_t cksum_type, uint8_t type,
    uint8_t lvl, uint64_t birth, bool byteorder_le) {
    const uint64_t sectors =
        static_cast<uint64_t>(payload.size()) >> zfsv::kSectorShift;
    const uint64_t raw = alloc(static_cast<uint64_t>(payload.size()));
    write_raw(raw, payload.data(), payload.size());
    zfsv::BlkptrInfo bp =
        make_bp(sectors, 0, raw, false, sectors - 1, sectors - 1,
                zfsv::kCompressOff, cksum_type, type, lvl, birth,
                byteorder_le);
    bp.cksum_words = checksum_of(payload, cksum_type, byteorder_le);
    return bp;
}

zfsv::BlkptrInfo ImageBuilder::add_indirect_block(
    const std::vector<zfsv::BlkptrInfo>& children, uint8_t lvl,
    uint64_t birth, uint8_t cksum_type, uint8_t comp) {
    // Indirect payloads are padded to a whole number of 512-byte sectors.
    size_t payload_len = children.size() * zfsv::kBlkptrSize;
    payload_len = ((payload_len + zfsv::kSectorSize - 1) /
                   zfsv::kSectorSize) *
                  zfsv::kSectorSize;
    std::vector<uint8_t> payload(payload_len, 0);
    for (size_t i = 0; i < children.size(); ++i) {
        zfsv::encode_blkptr(children[i],
                            payload.data() + i * zfsv::kBlkptrSize);
    }
    const uint64_t sectors =
        static_cast<uint64_t>(payload.size()) >> zfsv::kSectorShift;
    const uint64_t raw = alloc(static_cast<uint64_t>(payload.size()));
    write_raw(raw, payload.data(), payload.size());
    zfsv::BlkptrInfo bp =
        make_bp(sectors, 0, raw, false, sectors - 1, sectors - 1, comp,
                cksum_type, kTypeObjset, lvl, birth, true);
    bp.cksum_words = checksum_of(payload, cksum_type, true);
    return bp;
}

zfsv::BlkptrInfo ImageBuilder::add_gang_block(
    const std::array<zfsv::BlkptrInfo, 3>& children, uint8_t lvl,
    uint64_t birth) {
    const uint64_t raw = alloc(zfsv::kGangHeaderSize);
    const uint64_t phys = phys_of(raw);
    std::vector<uint8_t> gbh(zfsv::kGangHeaderSize, 0);
    for (size_t i = 0; i < children.size(); ++i) {
        zfsv::encode_blkptr(children[i], gbh.data() + i * zfsv::kBlkptrSize);
    }
    zfsv::seal_eck_tail(gbh.data(), gbh.size(), phys);
    write_phys(phys, gbh.data(), gbh.size());
    return make_bp(1, 0, raw, true, 0, 0, zfsv::kCompressOff,
                   zfsv::kChecksumGangHeader, kTypeObjset, lvl, birth, true);
}

void ImageBuilder::add_uberblock(uint32_t label, uint32_t slot, uint64_t txg,
                                 const zfsv::BlkptrInfo& root, bool corrupt) {
    const uint64_t stride = zfsv::uberblock_slot_stride(ashift_);
    const uint64_t label_base =
        zfsv::vdev_label_offsets(img_.size())[label];
    const uint64_t phys = label_base + zfsv::kUberblockArrayOffset +
                          static_cast<uint64_t>(slot) * stride;
    std::vector<uint8_t> ub(zfsv::kUberblockSize, 0);
    zfsv::write_le64(ub.data() + 0, zfsv::kUberblockMagic);
    zfsv::write_le64(ub.data() + 8, 5000); // ub_version (SPA_VERSION)
    zfsv::write_le64(ub.data() + 16, txg);
    zfsv::write_le64(ub.data() + 24, 0x5a5a5a5a); // ub_guid_sum
    zfsv::write_le64(ub.data() + 32, 1764000000); // ub_timestamp
    zfsv::encode_blkptr(root, ub.data() + 40);
    zfsv::write_le64(ub.data() + 168, 0x0000000000000001); // software version
    zfsv::seal_eck_tail(ub.data(), ub.size(), phys);
    if (corrupt) {
        ub[200] ^= 0xFF; // break the Fletcher-4 label checksum
    }
    write_phys(phys, ub.data(), ub.size());
}

void ImageBuilder::replace_rootbp(uint32_t label, uint32_t slot,
                                  const zfsv::BlkptrInfo& root) {
    const uint64_t stride = zfsv::uberblock_slot_stride(ashift_);
    const uint64_t label_base =
        zfsv::vdev_label_offsets(img_.size())[label];
    const uint64_t phys = label_base + zfsv::kUberblockArrayOffset +
                          static_cast<uint64_t>(slot) * stride;
    std::vector<uint8_t> ub(zfsv::kUberblockSize, 0);
    for (size_t i = 0; i < ub.size(); ++i) {
        ub[i] = img_[phys + i];
    }
    zfsv::encode_blkptr(root, ub.data() + 40);
    zfsv::seal_eck_tail(ub.data(), ub.size(), phys);
    write_phys(phys, ub.data(), ub.size());
}

void build_standard_image(ImageBuilder& b, zfsv::BlkptrInfo& root_out,
                          uint64_t ub_txg) {
    // Three leaf blocks: two Fletcher-4, one SHA-256.
    std::vector<uint8_t> d0(1024, 0x11);
    std::vector<uint8_t> d1(1024, 0x22);
    std::vector<uint8_t> d2(512, 0x33);
    const zfsv::BlkptrInfo bp_d0 = b.add_data_block(
        d0, zfsv::kChecksumFletcher4, kTypeUserData, 0, ub_txg - 2);
    const zfsv::BlkptrInfo bp_d1 = b.add_data_block(
        d1, zfsv::kChecksumFletcher4, kTypeUserData, 0, ub_txg - 2);
    const zfsv::BlkptrInfo bp_d2 = b.add_data_block(
        d2, zfsv::kChecksumSha256, kTypeUserData, 0, ub_txg - 1);

    // Level-1 indirect block over the three leaves.
    const zfsv::BlkptrInfo bp_l1 = b.add_indirect_block(
        {bp_d0, bp_d1, bp_d2}, 1, ub_txg - 1);

    // Level-2 root indirect block (two-level tree above the leaves).
    root_out = b.add_indirect_block({bp_l1}, 2, ub_txg);

    // Same uberblock replicated into all four labels.
    for (uint32_t label = 0; label < 4; ++label) {
        b.add_uberblock(label, 0, ub_txg, root_out);
    }
}
