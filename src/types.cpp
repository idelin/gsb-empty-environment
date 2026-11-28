#include "zfsv/types.h"

namespace zfsv {

const char* status_string(Status st) {
    switch (st) {
    case Status::Ok: return "ok";
    case Status::ImageTooSmall: return "image too small";
    case Status::IoError: return "image read error";
    case Status::NoValidUberblock: return "no valid uberblock";
    case Status::UberblockConflict: return "conflicting uberblocks";
    case Status::InvalidRootPointer: return "invalid root block pointer";
    case Status::BadVdev: return "unexpected vdev id in DVA";
    case Status::DvaOutOfBounds: return "DVA outside data region";
    case Status::DvaOverflow: return "DVA arithmetic overflow";
    case Status::BadChecksum: return "block checksum mismatch";
    case Status::UnsafeMetadataChecksum: return "metadata without verifiable checksum";
    case Status::UnsupportedChecksum: return "unsupported checksum algorithm";
    case Status::UnsupportedCompression: return "unsupported compression on indirect block";
    case Status::BadGangHeader: return "invalid gang block header";
    case Status::CycleDetected: return "block pointer cycle detected";
    case Status::BirthTxgViolation: return "birth txg monotonicity violation";
    case Status::LevelViolation: return "indirect level violation";
    case Status::TooManyBlocks: return "block traversal budget exhausted";
    case Status::DepthExceeded: return "recursion budget exhausted";
    }
    return "unknown";
}

} // namespace zfsv
