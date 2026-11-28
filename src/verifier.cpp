#include "zfsv/verifier.h"

#include <cstdarg>
#include <cstdio>
#include <set>
#include <utility>
#include <vector>

#include "zfsv/blkptr.h"
#include "zfsv/eck.h"
#include "zfsv/fletcher.h"
#include "zfsv/sha256.h"
#include "zfsv/uberblock.h"

namespace zfsv {

namespace {

std::string fmt_msg(const char* format, ...) {
    char buf[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return buf;
}

struct WalkCtx {
    const IImage& img;
    const VerifyOptions& opts;
    uint64_t ub_txg;
    uint64_t data_end; // exclusive end of the allocatable data region
    std::set<std::pair<uint64_t, uint64_t>> visited; // (vdev, offset_raw)
    uint64_t blocks = 0;
    std::vector<Finding>& findings;
};

class Walker {
  public:
    explicit Walker(WalkCtx& ctx) : ctx_(ctx) {}

    Status walk(const BlkptrInfo& bp, uint64_t parent_birth,
                uint32_t expected_lvl, uint32_t depth) {
        if (bp.empty) {
            return Status::Ok;
        }
        if (depth > ctx_.opts.max_depth) {
            return fail(Status::DepthExceeded,
                        "gang/indirect nesting too deep");
        }
        if (bp.birth > ctx_.ub_txg) {
            return fail(Status::BirthTxgViolation,
                        fmt_msg("block birth txg %llu exceeds active "
                                "uberblock txg %llu (forged future txg)",
                                ull(bp.birth), ull(ctx_.ub_txg)));
        }
        if (bp.birth > parent_birth) {
            return fail(Status::BirthTxgViolation,
                        fmt_msg("child birth txg %llu exceeds parent birth "
                                "txg %llu",
                                ull(bp.birth), ull(parent_birth)));
        }
        if (bp.lvl != expected_lvl) {
            return fail(Status::LevelViolation,
                        fmt_msg("block level %u does not match expected "
                                "level %u (levels must decrease strictly)",
                                bp.lvl, expected_lvl));
        }
        if (bp.lvl > ctx_.opts.max_level) {
            return fail(Status::LevelViolation,
                        fmt_msg("block level %u exceeds policy maximum %u",
                                bp.lvl, ctx_.opts.max_level));
        }
        if (bp.embedded) {
            return Status::Ok; // payload lives inside the blkptr itself
        }

        // (a) Bounds-check every non-empty DVA against the data region.
        uint64_t phys = 0;
        bool any_dva = false;
        for (size_t i = 0; i < kDvaCount; ++i) {
            const DvaInfo& d = bp.dva[i];
            if (d.empty) {
                continue;
            }
            any_dva = true;
            uint64_t dva_phys = 0;
            const Status st = check_dva(d, dva_phys);
            if (st != Status::Ok) {
                return st;
            }
            if (i == 0) {
                phys = dva_phys;
            }
        }
        if (!any_dva || bp.dva[0].empty) {
            return fail(Status::DvaOutOfBounds,
                        "non-empty blkptr without identity DVA");
        }
        const DvaInfo& id = bp.dva[0];
        if (bp.psize_bytes() > id.asize_bytes()) {
            return fail(Status::DvaOutOfBounds,
                        "physical size exceeds allocated size");
        }

        // Cycle / double-visit detection. Dedup blocks may legitimately be
        // referenced many times; they are verified once and not re-walked.
        const auto key =
            std::make_pair(static_cast<uint64_t>(id.vdev), id.offset_raw);
        if (!ctx_.visited.insert(key).second) {
            if (bp.dedup) {
                return Status::Ok;
            }
            return fail(Status::CycleDetected,
                        fmt_msg("block pointer cycle: vdev %u offset "
                                "0x%llx revisited",
                                id.vdev, ull(id.offset_raw << kSectorShift)));
        }
        ++ctx_.blocks;
        if (ctx_.blocks > ctx_.opts.max_blocks) {
            return fail(Status::TooManyBlocks, "traversal budget exhausted");
        }

        if (id.gang) {
            return walk_gang(bp, phys, depth);
        }

        // Read the physical (possibly compressed) payload once.
        const uint64_t psize = bp.psize_bytes();
        std::vector<uint8_t> buf(psize);
        if (!ctx_.img.read_at(phys, buf.data(), buf.size())) {
            return fail(Status::IoError,
                        fmt_msg("failed to read %llu bytes at 0x%llx",
                                ull(psize), ull(phys)));
        }

        const Status cst = verify_payload_checksum(bp, buf);
        if (cst != Status::Ok) {
            return cst;
        }

        if (bp.lvl > 0) {
            if (bp.comp != kCompressOff) {
                return fail(Status::UnsupportedCompression,
                            fmt_msg("indirect block uses compression id %u; "
                                    "only uncompressed indirect blocks are "
                                    "traversable",
                                    bp.comp));
            }
            const size_t children = buf.size() / kBlkptrSize;
            for (size_t i = 0; i < children; ++i) {
                const BlkptrInfo child =
                    parse_blkptr(buf.data() + i * kBlkptrSize);
                const Status st =
                    walk(child, bp.birth, bp.lvl - 1, depth + 1);
                if (st != Status::Ok) {
                    return st;
                }
            }
        }
        return Status::Ok;
    }

    const std::string& message() const { return message_; }

  private:
    static unsigned long long ull(uint64_t v) {
        return static_cast<unsigned long long>(v);
    }

    Status fail(Status st, std::string msg) {
        if (message_.empty()) {
            message_ = std::move(msg);
        }
        return st;
    }

    Status check_dva(const DvaInfo& d, uint64_t& phys_out) {
        if (d.vdev != ctx_.opts.expected_vdev) {
            return fail(Status::BadVdev,
                        fmt_msg("DVA references vdev %u, expected %u",
                                d.vdev, ctx_.opts.expected_vdev));
        }
        if (d.offset_raw >
            (UINT64_MAX - kDataRegionBase) >> kSectorShift) {
            return fail(Status::DvaOverflow,
                        "DVA offset overflows 64-bit physical address");
        }
        const uint64_t phys =
            kDataRegionBase + (d.offset_raw << kSectorShift);
        if (d.asize_raw == 0) {
            return fail(Status::DvaOutOfBounds,
                        "DVA with zero allocation size");
        }
        if (d.asize_raw > (UINT64_MAX - phys) >> kSectorShift) {
            return fail(Status::DvaOverflow,
                        "DVA asize overflows 64-bit physical address");
        }
        const uint64_t end = phys + (d.asize_raw << kSectorShift);
        if (end > ctx_.data_end) {
            return fail(Status::DvaOutOfBounds,
                        fmt_msg("DVA range [0x%llx, 0x%llx) escapes data "
                                "region [0x%llx, 0x%llx) or covers vdev "
                                "labels",
                                ull(phys), ull(end), ull(kDataRegionBase),
                                ull(ctx_.data_end)));
        }
        phys_out = phys;
        return Status::Ok;
    }

    Status walk_gang(const BlkptrInfo& bp, uint64_t phys, uint32_t depth) {
        uint8_t gbh[kGangHeaderSize];
        if (!ctx_.img.read_at(phys, gbh, sizeof(gbh))) {
            return fail(Status::IoError, "failed to read gang header");
        }
        if (!verify_eck_tail(gbh, sizeof(gbh), phys)) {
            return fail(Status::BadGangHeader,
                        fmt_msg("gang header at 0x%llx failed zio_eck_t "
                                "verification",
                                ull(phys)));
        }
        for (size_t i = 0; i < kGangHeaderBlkptrs; ++i) {
            const BlkptrInfo child = parse_blkptr(gbh + i * kBlkptrSize);
            // Gang children are fragments of the same logical block: they
            // keep the parent's level.
            const Status st = walk(child, bp.birth, bp.lvl, depth + 1);
            if (st != Status::Ok) {
                return st;
            }
        }
        return Status::Ok;
    }

    Status verify_payload_checksum(const BlkptrInfo& bp,
                                   const std::vector<uint8_t>& buf) {
        const bool metadata = bp.lvl > 0 || is_metadata_type(bp.type);
        if (bp.cksum == kChecksumFletcher4) {
            const Checksum got =
                fletcher4(buf.data(), buf.size(),
                          bp.byteorder ? Endian::kLittle : Endian::kBig);
            if (got != bp.cksum_words) {
                return fail(Status::BadChecksum,
                            "Fletcher-4 mismatch on physical block");
            }
            return Status::Ok;
        }
        if (bp.cksum == kChecksumSha256) {
            const Sha256::Digest digest = Sha256::hash(buf.data(), buf.size());
            uint8_t stored[Sha256::kDigestSize];
            for (size_t i = 0; i < 4; ++i) {
                write_le64(stored + i * 8, bp.cksum_words.word[i]);
            }
            if (!bp.byteorder) {
                // Big-endian payload convention: words stored byteswapped.
                for (size_t i = 0; i < 4; ++i) {
                    for (size_t j = 0; j < 4; ++j) {
                        std::swap(stored[i * 8 + j], stored[i * 8 + 7 - j]);
                    }
                }
            }
            for (size_t i = 0; i < Sha256::kDigestSize; ++i) {
                if (digest[i] != stored[i]) {
                    return fail(Status::BadChecksum,
                                "SHA-256 mismatch on physical block");
                }
            }
            return Status::Ok;
        }
        if (metadata && ctx_.opts.require_metadata_checksum) {
            return fail(Status::UnsafeMetadataChecksum,
                        fmt_msg("metadata block (type %u, level %u) uses "
                                "unverifiable checksum id %u (OFF/NONE "
                                "rejected)",
                                bp.type, bp.lvl, bp.cksum));
        }
        ctx_.findings.push_back(
            {Severity::kWarning, Status::UnsupportedChecksum, 0,
             fmt_msg("block (type %u, level %u) uses unsupported checksum "
                     "id %u; payload not verified",
                     bp.type, bp.lvl, bp.cksum)});
        return Status::Ok;
    }

    WalkCtx& ctx_;
    std::string message_;
};

} // namespace

VerifyResult verify_image(const IImage& img, const VerifyOptions& opts) {
    VerifyResult result;

    if (img.size() < kDataRegionBase + kTailReserve) {
        result.status = Status::ImageTooSmall;
        result.message = fmt_msg(
            "image size 0x%llx smaller than minimum vdev layout 0x%llx",
            static_cast<unsigned long long>(img.size()),
            static_cast<unsigned long long>(kDataRegionBase + kTailReserve));
        return result;
    }

    // Phase 1: uberblock arrays of all four vdev labels.
    const UberblockScanResult scan =
        scan_uberblocks(img, opts.ashift, result.findings);
    result.scan = scan.stats;

    std::string select_msg;
    const Status sst =
        select_active_uberblock(scan.valid, result.active, select_msg);
    if (sst != Status::Ok) {
        result.status = sst;
        result.message = select_msg;
        return result;
    }
    result.has_active = true;

    // Phase 2: root block pointer of the active uberblock.
    const BlkptrInfo root = parse_blkptr(result.active.rootbp.data());
    if (root.empty) {
        result.status = Status::InvalidRootPointer;
        result.message = "active uberblock carries an empty root blkptr";
        return result;
    }

    // Phase 3: recursive tree audit.
    WalkCtx ctx{img,
                opts,
                result.active.txg,
                img.size() - kTailReserve,
                {},
                0,
                result.findings};
    Walker walker(ctx);
    const Status wst = walker.walk(root, result.active.txg, root.lvl, 0);
    result.blocks_visited = ctx.blocks;
    if (wst != Status::Ok) {
        result.status = wst;
        result.message = walker.message();
        return result;
    }

    result.status = Status::Ok;
    return result;
}

} // namespace zfsv
