#include <vector>

#include "fixture.h"
#include "test_framework.h"
#include "zfsv/eck.h"
#include "zfsv/fletcher.h"
#include "zfsv/verifier.h"

using zfsv::BlkptrInfo;
using zfsv::Status;
using zfsv::VerifyOptions;
using zfsv::VerifyResult;

namespace {

constexpr uint8_t kTypeObjset = 11;
constexpr uint8_t kTypeUserData = 0x80;

void root_on_all_labels(ImageBuilder& b, const BlkptrInfo& root,
                        uint64_t txg) {
    for (uint32_t label = 0; label < 4; ++label) {
        b.add_uberblock(label, 0, txg, root);
    }
}

} // namespace

TEST_CASE(verifier_valid_two_level_tree) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
    // root(L2) + L1 indirect + 3 leaves
    CHECK_EQ_U64(r.blocks_visited, 5);
}

TEST_CASE(verifier_fletcher4_leaf_tamper_detected) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    // Flip a payload byte of the first leaf (raw sector 0).
    b.image()[ImageBuilder::phys_of(0) + 5] ^= 0x40;
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::BadChecksum);
}

TEST_CASE(verifier_sha256_leaf_tamper_detected) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    // Third leaf (SHA-256) sits at raw sector 4.
    b.image()[ImageBuilder::phys_of(4) + 5] ^= 0x40;
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::BadChecksum);
}

TEST_CASE(verifier_dva_beyond_image_rejected) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    const BlkptrInfo hostile = ImageBuilder::make_bp(
        2, 0, 0x100000, false, 1, 1, zfsv::kCompressOff,
        zfsv::kChecksumFletcher4, kTypeObjset, 0, 100);
    for (uint32_t label = 0; label < 4; ++label) {
        b.replace_rootbp(label, 0, hostile);
    }
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::DvaOutOfBounds);
}

TEST_CASE(verifier_dva_offset_overflow_rejected) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    const BlkptrInfo hostile = ImageBuilder::make_bp(
        2, 0, 0x7FFFFFFFFFFFFFFFULL, false, 1, 1, zfsv::kCompressOff,
        zfsv::kChecksumFletcher4, kTypeObjset, 0, 100);
    for (uint32_t label = 0; label < 4; ++label) {
        b.replace_rootbp(label, 0, hostile);
    }
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::DvaOverflow);
}

TEST_CASE(verifier_dva_covering_tail_labels_rejected) {
    ImageBuilder b; // 0x100000 data bytes = 2048 sectors (raw 0..2047)
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    // Allocation extends past the data region into L2/L3 label space.
    const BlkptrInfo hostile = ImageBuilder::make_bp(
        16, 0, 2040, false, 15, 15, zfsv::kCompressOff,
        zfsv::kChecksumFletcher4, kTypeObjset, 0, 100);
    for (uint32_t label = 0; label < 4; ++label) {
        b.replace_rootbp(label, 0, hostile);
    }
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::DvaOutOfBounds);
}

TEST_CASE(verifier_metadata_checksum_off_rejected) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    const BlkptrInfo bp_leaf = b.add_data_block(
        leaf, zfsv::kChecksumFletcher4, kTypeUserData, 0, 99);
    // Indirect (metadata) block whose checksum is OFF: must be rejected.
    const BlkptrInfo root = b.add_indirect_block(
        {bp_leaf}, 1, 100, zfsv::kChecksumOff);
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::UnsafeMetadataChecksum);
}

TEST_CASE(verifier_indirect_self_cycle_detected) {
    ImageBuilder b;
    const uint64_t raw = b.alloc(512);
    // Indirect block whose only child points back at itself.
    const BlkptrInfo self = ImageBuilder::make_bp(
        1, 0, raw, false, 0, 0, zfsv::kCompressOff, zfsv::kChecksumFletcher4,
        kTypeObjset, 0, 50);
    std::vector<uint8_t> payload(512, 0);
    zfsv::encode_blkptr(self, payload.data());
    b.write_raw(raw, payload.data(), payload.size());
    BlkptrInfo root = ImageBuilder::make_bp(
        1, 0, raw, false, 0, 0, zfsv::kCompressOff, zfsv::kChecksumFletcher4,
        kTypeObjset, 1, 100);
    root.cksum_words = zfsv::fletcher4_le(payload.data(), payload.size());
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::CycleDetected);
}

TEST_CASE(verifier_gang_self_cycle_detected) {
    ImageBuilder b;
    const uint64_t raw = b.alloc(512);
    const uint64_t phys = ImageBuilder::phys_of(raw);
    // Gang header child pointing at the gang block's own DVA.
    const BlkptrInfo child = ImageBuilder::make_bp(
        1, 0, raw, false, 0, 0, zfsv::kCompressOff, zfsv::kChecksumFletcher4,
        kTypeUserData, 0, 50);
    std::vector<uint8_t> gbh(512, 0);
    zfsv::encode_blkptr(child, gbh.data());
    zfsv::seal_eck_tail(gbh.data(), gbh.size(), phys);
    b.write_phys(phys, gbh.data(), gbh.size());
    const BlkptrInfo gang = ImageBuilder::make_bp(
        1, 0, raw, true, 0, 0, zfsv::kCompressOff, zfsv::kChecksumGangHeader,
        kTypeObjset, 0, 100);
    root_on_all_labels(b, gang, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::CycleDetected);
}

TEST_CASE(verifier_valid_gang_block) {
    ImageBuilder b;
    std::vector<uint8_t> p0(512, 0x77);
    std::vector<uint8_t> p1(512, 0x88);
    const BlkptrInfo c0 = b.add_data_block(
        p0, zfsv::kChecksumFletcher4, kTypeUserData, 0, 99);
    const BlkptrInfo c1 = b.add_data_block(
        p1, zfsv::kChecksumSha256, kTypeUserData, 0, 99);
    const BlkptrInfo empty;
    const BlkptrInfo gang = b.add_gang_block({c0, c1, empty}, 0, 100);
    root_on_all_labels(b, gang, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
    CHECK_EQ_U64(r.blocks_visited, 3); // gang + 2 fragments
}

TEST_CASE(verifier_gang_header_tamper_detected) {
    ImageBuilder b;
    std::vector<uint8_t> p0(512, 0x77);
    const BlkptrInfo c0 = b.add_data_block(
        p0, zfsv::kChecksumFletcher4, kTypeUserData, 0, 99);
    const BlkptrInfo empty;
    const BlkptrInfo gang = b.add_gang_block({c0, empty, empty}, 0, 100);
    root_on_all_labels(b, gang, 100);
    // Corrupt the gang header after sealing (gang header is at raw 1).
    b.image()[ImageBuilder::phys_of(1) + 300] ^= 0x01;
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::BadGangHeader);
}

TEST_CASE(verifier_future_birth_txg_rejected) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    // Leaf "born" in txg 150 while the active uberblock is txg 100.
    const BlkptrInfo bp_leaf = b.add_data_block(
        leaf, zfsv::kChecksumFletcher4, kTypeUserData, 0, 150);
    const BlkptrInfo root = b.add_indirect_block({bp_leaf}, 1, 100);
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::BirthTxgViolation);
}

TEST_CASE(verifier_child_birth_exceeds_parent_rejected) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    // 120 <= ub_txg (130) but exceeds the parent block's birth (100).
    const BlkptrInfo bp_leaf = b.add_data_block(
        leaf, zfsv::kChecksumFletcher4, kTypeUserData, 0, 120);
    const BlkptrInfo root = b.add_indirect_block({bp_leaf}, 1, 100);
    root_on_all_labels(b, root, 130);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::BirthTxgViolation);
}

TEST_CASE(verifier_level_skip_rejected) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    const BlkptrInfo bp_leaf = b.add_data_block(
        leaf, zfsv::kChecksumFletcher4, kTypeUserData, 0, 99);
    // Level-2 block directly referencing a level-0 child (skips level 1).
    const BlkptrInfo root = b.add_indirect_block({bp_leaf}, 2, 100);
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::LevelViolation);
}

TEST_CASE(verifier_foreign_vdev_rejected) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    const BlkptrInfo hostile = ImageBuilder::make_bp(
        1, 7, 0, false, 0, 0, zfsv::kCompressOff, zfsv::kChecksumFletcher4,
        kTypeObjset, 0, 100);
    for (uint32_t label = 0; label < 4; ++label) {
        b.replace_rootbp(label, 0, hostile);
    }
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::BadVdev);
}

TEST_CASE(verifier_unsupported_checksum_on_data_warns_only) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    // User-data block with noparity checksum: cannot be verified, but it
    // is not critical metadata, so it degrades to a warning.
    const BlkptrInfo bp_leaf =
        b.add_data_block(leaf, 10, kTypeUserData, 0, 99);
    const BlkptrInfo root = b.add_indirect_block({bp_leaf}, 1, 100);
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
    CHECK(!r.findings.empty());
}

TEST_CASE(verifier_compressed_indirect_rejected) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    const BlkptrInfo bp_leaf = b.add_data_block(
        leaf, zfsv::kChecksumFletcher4, kTypeUserData, 0, 99);
    const BlkptrInfo root = b.add_indirect_block(
        {bp_leaf}, 1, 100, zfsv::kChecksumFletcher4, /*comp=*/3);
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::UnsupportedCompression);
}

TEST_CASE(verifier_traversal_budget_enforced) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    VerifyOptions opts;
    opts.max_blocks = 2; // tree needs 5
    const VerifyResult r = zfsv::verify_image(b.mem_image(), opts);
    CHECK_STATUS(r.status, Status::TooManyBlocks);
}

TEST_CASE(verifier_empty_root_pointer_rejected) {
    ImageBuilder b;
    const BlkptrInfo empty_root; // all-zero blkptr
    root_on_all_labels(b, empty_root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::InvalidRootPointer);
}

TEST_CASE(verifier_dedup_revisit_allowed) {
    ImageBuilder b;
    std::vector<uint8_t> leaf(512, 0x42);
    BlkptrInfo bp_leaf = b.add_data_block(
        leaf, zfsv::kChecksumFletcher4, kTypeUserData, 0, 99);
    bp_leaf.dedup = true; // legitimately referenced twice (dedup)
    const BlkptrInfo root = b.add_indirect_block({bp_leaf, bp_leaf}, 1, 100);
    root_on_all_labels(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
}
