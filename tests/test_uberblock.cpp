#include "fixture.h"
#include "test_framework.h"
#include "zfsv/uberblock.h"
#include "zfsv/verifier.h"

using zfsv::BlkptrInfo;
using zfsv::Status;
using zfsv::VerifyOptions;
using zfsv::VerifyResult;

TEST_CASE(uberblock_valid_four_labels) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
    CHECK(r.has_active);
    CHECK_EQ_U64(r.active.txg, 100);
    CHECK_EQ_U64(r.scan.valid, 4);
    CHECK_EQ_U64(r.scan.magic_found, 4);
    CHECK_EQ_U64(r.scan.checksum_rejected, 0);
    CHECK_EQ_U64(r.scan.slots_examined, 4 * 128); // 1KB slots, 4 labels
}

TEST_CASE(uberblock_ashift12_slots) {
    ImageBuilder b(12); // 4KB slot stride -> 32 slots per label
    BlkptrInfo root;
    build_standard_image(b, root, 77);
    VerifyOptions opts;
    opts.ashift = 12;
    const VerifyResult r = zfsv::verify_image(b.mem_image(), opts);
    CHECK_STATUS(r.status, Status::Ok);
    CHECK_EQ_U64(r.active.txg, 77);
    CHECK_EQ_U64(r.scan.valid, 4);
    CHECK_EQ_U64(r.scan.slots_examined, 4 * 32);
}

TEST_CASE(uberblock_forged_high_txg_rejected) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    // Attacker plants an uberblock with a much higher txg but cannot
    // produce a valid Fletcher-4 label checksum for it.
    b.add_uberblock(1, 5, 999999, root, /*corrupt=*/true);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
    CHECK_EQ_U64(r.active.txg, 100); // legitimate uberblock still elected
    CHECK_EQ_U64(r.scan.checksum_rejected, 1);
    CHECK(!r.findings.empty()); // forgery attempt reported
}

TEST_CASE(uberblock_conflicting_roots_same_txg) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    // Rewrite label 2's uberblock at the same txg with a different (but
    // validly checksummed) root blkptr: label split/tamper.
    BlkptrInfo hostile = root;
    hostile.birth = 99;
    hostile.phys_birth = 99;
    b.replace_rootbp(2, 0, hostile);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::UberblockConflict);
}

TEST_CASE(uberblock_none_valid) {
    ImageBuilder b; // all-zero image: no uberblock magic anywhere
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::NoValidUberblock);
    CHECK_EQ_U64(r.scan.valid, 0);
}

TEST_CASE(uberblock_image_too_small) {
    const zfsv::MemoryImage img(std::vector<uint8_t>(0x100000, 0));
    const VerifyResult r = zfsv::verify_image(img);
    CHECK_STATUS(r.status, Status::ImageTooSmall);
}

TEST_CASE(uberblock_highest_valid_txg_wins) {
    ImageBuilder b;
    BlkptrInfo root;
    build_standard_image(b, root, 100);
    // A *validly checksummed* newer uberblock is legitimately elected.
    b.add_uberblock(0, 9, 140, root);
    const VerifyResult r = zfsv::verify_image(b.mem_image());
    CHECK_STATUS(r.status, Status::Ok);
    CHECK_EQ_U64(r.active.txg, 140);
    CHECK_EQ_U64(r.active.label_index, 0);
    CHECK_EQ_U64(r.active.slot, 9);
}
