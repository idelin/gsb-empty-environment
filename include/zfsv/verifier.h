// Top-level forensic verification pipeline for an untrusted OpenZFS vdev
// image:
//
//   1. scan the 4 vdev labels' uberblock arrays, cryptographically verify
//      every candidate and elect the active uberblock (highest valid txg,
//      conflict detection across labels);
//   2. parse and bounds-check the root block pointer;
//   3. recursively walk the indirect block tree and gang blocks with
//      - strict DVA bounds checking inside [0x400000, size - 0x80000),
//      - Fletcher-4 / SHA-256 recomputation of every block that claims a
//        verifiable checksum (metadata blocks MUST claim one),
//      - (vdev, offset) cycle detection,
//      - strict level decrease and birth_txg monotonicity auditing.
#ifndef ZFSV_VERIFIER_H
#define ZFSV_VERIFIER_H

#include "zfsv/image.h"
#include "zfsv/types.h"

namespace zfsv {

// Runs the full verification pipeline. Never throws; all failure modes are
// reported through VerifyResult::status and ::findings.
VerifyResult verify_image(const IImage& img,
                          const VerifyOptions& opts = VerifyOptions{});

} // namespace zfsv

#endif // ZFSV_VERIFIER_H
