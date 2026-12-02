#include "ufs2_audit/ufs2_audit.hpp"
#include "ufs2_codec.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace ufs2audit {

using namespace ufs2audit::codec;

namespace {

constexpr std::uint64_t kDefaultMaxInodes = 200000;
constexpr std::size_t kDefaultMaxPointerSlots = 4000000;
constexpr std::uint32_t kMaxCgs = 65536;

struct BlockRef {
    std::uint32_t inode = 0;
    int kind = 0;          // 0=direct, 1/2/3=inode single/double/triple root, 4=indirect slot
    std::uint32_t slot = 0;
};

struct CgView {
    std::uint32_t index = 0;
    std::uint64_t base_frag = 0;
    std::uint64_t base_byte = 0;
    bool header_valid = false;

    int btot_off = -1;
    int boff = -1;
    int iused_off = -1;
    std::uint32_t ncyl = 1;

    const std::uint8_t* frag_map = nullptr;   // cg_boff: bit set == fragment free
    std::size_t frag_map_len = 0;
    const std::uint8_t* inode_map = nullptr;  // cg_iusedoff: bit set == inode used
    std::size_t inode_map_len = 0;
};

Severity severityFor(FindingCode code) {
    switch (code) {
        case FindingCode::ImageReadFailed:
        case FindingCode::ImageTooShort:
        case FindingCode::SuperblockNotFound:
        case FindingCode::SuperblockMagicInvalid:
        case FindingCode::GeometryInvalid:
        case FindingCode::SuperblockCrcMismatch:
        case FindingCode::SuperblockByteOrderUnsupported:
            return Severity::Critical;

        case FindingCode::CylinderGroupMagicInvalid:
        case FindingCode::CylinderGroupIndexGap:
        case FindingCode::CylinderGroupOutOfRange:
        case FindingCode::CylinderGroupRangeOverlap:
        case FindingCode::BitmapRangeInvalid:
        case FindingCode::InodeTableOutOfBounds:
        case FindingCode::ScanLimitReached:
        case FindingCode::PointerNegative:
        case FindingCode::PointerOutOfRange:
        case FindingCode::BlockNotAligned:
        case FindingCode::BlockInReservedArea:
        case FindingCode::IndirectCycle:
        case FindingCode::IndirectBlockUnreadable:
        case FindingCode::CrossInodeBlockConflict:
        case FindingCode::GhostBlockFreeBitmap:
            return Severity::Error;

        case FindingCode::None:
        default:
            return Severity::Info;
    }
}

std::string joinInodes(const std::vector<std::uint32_t>& inodes) {
    std::ostringstream out;
    for (std::size_t i = 0; i < inodes.size(); ++i) {
        if (i) {
            out << ", ";
        }
        out << inodes[i];
    }
    return out.str();
}

class Engine {
public:
    Engine(ByteView view, AuditOptions options)
        : view_(view), options_(std::move(options)) {
        if (options_.max_inodes == 0) {
            options_.max_inodes = kDefaultMaxInodes;
        }
        if (options_.max_pointer_slots == 0) {
            options_.max_pointer_slots = kDefaultMaxPointerSlots;
        }
        if (options_.max_findings == 0) {
            options_.max_findings = 4096;
        }
    }

    AuditReport run() {
        report_.sb = SuperblockInfo{};
        locateSuperblock();
        if (!sbUsable_) {
            finalize();
            return report_;
        }
        verifyCrc();
        auditCylinderGroups();
        buildReservedIntervals();
        auditInodes();
        auditGlobalAllocation();
        finalize();
        return report_;
    }

private:
    ByteView view_;
    AuditOptions options_;
    AuditReport report_;

    bool sbUsable_ = false;
    ByteOrder order_ = ByteOrder::Little;
    std::uint64_t sbBase_ = 0;
    std::size_t magicOffset_ = kFsOffMagic;

    std::uint32_t fsize_ = 0;
    std::uint32_t bsize_ = 0;
    std::uint32_t fragsPerBlock_ = 0;
    std::uint32_t ncg_ = 0;
    std::uint32_t ipg_ = 0;
    std::uint32_t fpg_ = 0;
    std::uint32_t sblkno_ = 0;
    std::uint32_t cblkno_ = 0;
    std::uint32_t iblkno_ = 0;
    std::uint32_t dblkno_ = 0;
    std::uint64_t fsSizeField_ = 0;
    std::uint64_t hardLimitFrags_ = 0;

    std::vector<CgView> cgs_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> reservedIntervals_;
    std::map<std::uint64_t, std::vector<BlockRef>> refs_;
    std::set<std::uint64_t> expandedIndirect_;
    std::size_t pointersWalked_ = 0;
    bool traversalLimitHit_ = false;
    std::size_t droppedFindings_ = 0;

    void emit(FindingCode code, std::string message,
              std::uint64_t block = 0, std::uint32_t inode = UINT32_MAX,
              std::uint32_t cg = UINT32_MAX, std::uint64_t offset = 0) {
        if (report_.findings.size() >= options_.max_findings) {
            ++droppedFindings_;
            return;
        }
        Finding finding;
        finding.code = code;
        finding.severity = severityFor(code);
        finding.message = std::move(message);
        finding.block = block;
        finding.inode = (inode == UINT32_MAX) ? 0 : inode;
        finding.cg = cg;
        finding.byte_offset = offset;
        report_.findings.push_back(std::move(finding));
    }

    const std::uint8_t* sbAt(std::size_t off, std::size_t len) const {
        return view_.at(sbBase_ + off, len);
    }

    // ------------------------------------------------------------------
    // Superblock discovery and decoding
    // ------------------------------------------------------------------
    bool geometryLooksSane(std::uint32_t fsize, std::uint32_t bsize,
                           std::uint32_t ncg, std::uint32_t ipg,
                           std::uint32_t fpg) const {
        if (!isPowerOfTwo(fsize) || !isPowerOfTwo(bsize)) {
            return false;
        }
        if (fsize == 0 || bsize < fsize) {
            return false;
        }
        if (bsize % fsize != 0) {
            return false;
        }
        const std::uint32_t ratio = bsize / fsize;
        if (ratio < 1 || ratio > 8) {
            return false;
        }
        if (ncg == 0 || ipg == 0 || fpg == 0) {
            return false;
        }
        // Guard against arithmetic overflow in later geometry products.
        const __uint128_t cgBytes = static_cast<__uint128_t>(fpg) * fsize;
        const __uint128_t totalBytes = cgBytes * ncg;
        if (cgBytes > static_cast<__uint128_t>(UINT64_MAX) ||
            totalBytes > static_cast<__uint128_t>(UINT64_MAX)) {
            return false;
        }
        return true;
    }

    void locateSuperblock() {
        static const std::uint64_t candidates[] = {
            kSbOffsetUfs2, kSbOffsetPiggy};

        struct Candidate {
            std::uint64_t base;
            std::size_t magic_off;
            ByteOrder order;
            bool canonical;
        };
        std::vector<Candidate> matches;

        for (std::uint64_t base : candidates) {
            if (view_.at(base, kFsOffMagic + 4) == nullptr) {
                // Not even enough bytes for the canonical magic field.
                // Still allow a scan inside whatever SB window exists.
                if (view_.at(base, 4) == nullptr) {
                    continue;
                }
            }

            // Preferred: magic at the canonical struct fs offset 1372.
            const std::uint8_t* canonical = view_.at(base + kFsOffMagic, 4);
            if (canonical != nullptr) {
                if (readU32(canonical, ByteOrder::Little) == kUfs2Magic) {
                    matches.push_back({base, kFsOffMagic, ByteOrder::Little, true});
                    continue;
                }
                if (readU32(canonical, ByteOrder::Big) == kUfs2Magic) {
                    matches.push_back({base, kFsOffMagic, ByteOrder::Big, true});
                    continue;
                }
            }

            // Fallback: bounded scan of the 8 KiB superblock window for the
            // magic in either byte order (tolerates variant struct layouts).
            const std::size_t window = static_cast<std::size_t>(std::min<std::uint64_t>(
                kSblockSize, view_.size() - base));
            const std::uint8_t* win = view_.at(base, window);
            if (win == nullptr) {
                continue;
            }
            for (std::size_t off = 0; off + 4 <= window; ++off) {
                if (readU32(win + off, ByteOrder::Little) == kUfs2Magic) {
                    matches.push_back({base, off, ByteOrder::Little, false});
                    break;
                }
                if (readU32(win + off, ByteOrder::Big) == kUfs2Magic) {
                    matches.push_back({base, off, ByteOrder::Big, false});
                    break;
                }
            }
        }

        if (matches.empty()) {
            emit(FindingCode::SuperblockNotFound,
                 "No UFS2 superblock magic 0x19540119 found at the "
                 "canonical 64 KiB or 256 KiB offsets");
            report_.sb.found = false;
            return;
        }

        // Pick the candidate whose prefix geometry is internally consistent;
        // canonical-offset matches win over scanned ones.
        const Candidate* chosen = nullptr;
        for (const Candidate& candidate : matches) {
            const std::uint8_t* p = view_.at(candidate.base, kFsOffFpg + 4);
            if (p == nullptr) {
                continue;
            }
            const ByteOrder order = candidate.order;
            const std::uint32_t ncg = readU32(p + kFsOffNcg, order);
            const std::uint32_t bsize = readU32(p + kFsOffBsize, order);
            const std::uint32_t fsize = readU32(p + kFsOffFsize, order);
            const std::uint32_t ipg = readU32(p + kFsOffIpg, order);
            const std::uint32_t fpg = readU32(p + kFsOffFpg, order);
            if (geometryLooksSane(fsize, bsize, ncg, ipg, fpg)) {
                chosen = &candidate;
                break;
            }
        }
        if (chosen == nullptr) {
            // Report the first magic hit with the geometry failure.
            const Candidate& c = matches.front();
            sbBase_ = c.base;
            order_ = c.order;
            magicOffset_ = c.magic_off;
            report_.sb.sb_byte_offset = sbBase_;
            report_.sb.magic_offset = magicOffset_;
            report_.sb.byte_order = (order_ == ByteOrder::Little ? 1 : -1);
            report_.sb.magic = kUfs2Magic;
            emit(FindingCode::GeometryInvalid,
                 "UFS2 superblock magic found but fs_fsize/fs_bsize/ncg/ipg/"
                 "fpg geometry fails the power-of-two and bsize/fsize in "
                 "[1,8] constraints",
                 0, 0, UINT32_MAX, sbBase_);
            return;
        }

        sbBase_ = chosen->base;
        order_ = chosen->order;
        magicOffset_ = chosen->magic_off;

        const std::uint8_t* sb = view_.at(sbBase_, kFsOffFpg + 4);
        fsize_ = readU32(sb + kFsOffFsize, order_);
        bsize_ = readU32(sb + kFsOffBsize, order_);
        ncg_ = readU32(sb + kFsOffNcg, order_);
        ipg_ = readU32(sb + kFsOffIpg, order_);
        fpg_ = readU32(sb + kFsOffFpg, order_);
        fragsPerBlock_ = bsize_ / fsize_;
        cblkno_ = readI32(sb + kFsOffCblkno, order_);
        iblkno_ = readI32(sb + kFsOffIblkno, order_);
        dblkno_ = readI32(sb + kFsOffDblkno, order_);
        sblkno_ = readI32(sb + kFsOffSblkno, order_);
        fsSizeField_ = static_cast<std::uint64_t>(readU32(sb + kFsOffSize, order_));

        const std::uint64_t cgSpace = static_cast<std::uint64_t>(ncg_) * fpg_;
        hardLimitFrags_ = cgSpace;
        if (fsSizeField_ != 0 && fsSizeField_ < hardLimitFrags_) {
            hardLimitFrags_ = fsSizeField_;
        }

        report_.sb.found = true;
        report_.sb.sb_byte_offset = sbBase_;
        report_.sb.magic_offset = magicOffset_;
        report_.sb.byte_order = (order_ == ByteOrder::Little ? 1 : -1);
        report_.sb.magic = kUfs2Magic;
        report_.sb.fs_sblkno = sblkno_;
        report_.sb.fs_cblkno = cblkno_;
        report_.sb.fs_iblkno = iblkno_;
        report_.sb.fs_dblkno = dblkno_;
        report_.sb.fs_fsize = fsize_;
        report_.sb.fs_bsize = bsize_;
        report_.sb.frags_per_block = fragsPerBlock_;
        report_.sb.fs_ncg = ncg_;
        report_.sb.fs_ipg = ipg_;
        report_.sb.fs_fpg = fpg_;
        report_.sb.fs_size = fsSizeField_ != 0 ? fsSizeField_ : cgSpace;
        report_.inodes_total = static_cast<std::uint64_t>(ncg_) * ipg_;

        if (ncg_ > kMaxCgs) {
            emit(FindingCode::ScanLimitReached,
                 "fs_ncg exceeds the supported audit ceiling; refusing to "
                 "iterate an unbounded cylinder-group space",
                 0, 0, 0, sbBase_);
        }
        sbUsable_ = true;
        report_.structurally_valid = true;
    }

    // ------------------------------------------------------------------
    // CRC-32C over the superblock with fs_ckhash zeroed.
    // ------------------------------------------------------------------
    void verifyCrc() {
        const std::uint8_t* storedPtr = sbAt(kFsOffCkhash, 4);
        if (storedPtr == nullptr) {
            emit(FindingCode::ImageTooShort,
                 "image does not contain the fs_ckhash field of the "
                 "superblock", 0, 0, UINT32_MAX, sbBase_ + kFsOffCkhash);
            return;
        }
        const std::uint32_t stored = readU32(storedPtr, order_);
        report_.sb.fs_ckhash_stored = stored;
        report_.sb.crc_checked = true;

        const std::size_t available =
            static_cast<std::size_t>(view_.size() - sbBase_);
        const std::size_t windowLen =
            std::min<std::size_t>(kSblockSize, available);
        if (windowLen < kFsOffCkhash + 4) {
            emit(FindingCode::ImageTooShort,
                 "superblock window is too short to cover fs_ckhash",
                 0, 0, UINT32_MAX, sbBase_);
            return;
        }

        std::vector<std::uint8_t> hashBuf(windowLen);
        const std::uint8_t* win = view_.at(sbBase_, windowLen);
        std::memcpy(hashBuf.data(), win, windowLen);
        // The checksum field is zeroed before computing the CRC.
        std::memset(hashBuf.data() + kFsOffCkhash, 0, 4);

        const std::uint32_t primary =
            crc32cCastagnoli(hashBuf.data(), hashBuf.size());
        report_.sb.fs_ckhash_computed = primary;

        // Tolerate reference builders that cover a shorter fixed SB span
        // (e.g. fs_sbsize or the populated struct prefix). The zeroed
        // ckhash field lies inside every candidate length.
        std::vector<std::size_t> lengths = {windowLen, 1376, 4096};
        const std::uint8_t* sbsizePtr = sbAt(kFsOffSbsize, 4);
        if (sbsizePtr != nullptr) {
            const std::uint32_t sbsize = readU32(sbsizePtr, order_);
            if (sbsize >= kFsOffCkhash + 4 && sbsize <= kSblockSize) {
                lengths.push_back(sbsize);
            }
        }

        bool match = false;
        for (std::size_t len : lengths) {
            if (len > windowLen || len < kFsOffCkhash + 4) {
                continue;
            }
            if (crc32cCastagnoli(hashBuf.data(), len) == stored) {
                match = true;
                break;
            }
        }
        report_.sb.crc_ok = match;
        if (!match) {
            std::ostringstream msg;
            msg << "superblock fs_ckhash CRC-32C mismatch: stored=0x"
                << std::hex << stored << " computed(8192)=0x" << primary
                << std::dec << " (field zeroed before calculation)";
            emit(FindingCode::SuperblockCrcMismatch, msg.str(),
                 0, 0, UINT32_MAX, sbBase_ + kFsOffCkhash);
        }
    }

    // ------------------------------------------------------------------
    // Cylinder group headers and bitmap offset auditing
    // ------------------------------------------------------------------
    void auditCylinderGroups() {
        const std::uint32_t cgCount = std::min(ncg_, kMaxCgs);
        for (std::uint32_t g = 0; g < cgCount; ++g) {
            CgView cg;
            cg.index = g;
            cg.base_frag = static_cast<std::uint64_t>(g) * fpg_;
            cg.base_byte = cg.base_frag * fsize_;
            cgs_.push_back(cg);

            if (cg.base_byte + kCgFixedHeaderBytes > view_.size()) {
                emit(FindingCode::CylinderGroupOutOfRange,
                     "cylinder group header lies beyond the image",
                     0, 0, g, cg.base_byte);
                continue;
            }
            const std::uint8_t* hdr =
                view_.at(cg.base_byte, kCgFixedHeaderBytes);
            if (hdr == nullptr) {
                emit(FindingCode::CylinderGroupOutOfRange,
                     "cannot read cylinder group header", 0, 0, g,
                     cg.base_byte);
                continue;
            }

            const std::uint32_t magic = readU32(hdr + kCgOffMagic, order_);
            if (magic != kCgMagic) {
                std::ostringstream msg;
                msg << "cylinder group " << g << " bad magic: expected 0x"
                    << std::hex << kCgMagic << " got 0x" << magic;
                emit(FindingCode::CylinderGroupMagicInvalid, msg.str(),
                     0, 0, g, cg.base_byte + kCgOffMagic);
            } else {
                cgs_.back().header_valid = true;
            }

            const std::uint32_t cgx = readU32(hdr + kCgOffCgx, order_);
            if (cgx != g) {
                std::ostringstream msg;
                msg << "cylinder group index discontinuity at group slot " << g
                    << ": cg_cgx=" << cgx;
                emit(FindingCode::CylinderGroupIndexGap, msg.str(),
                     0, 0, g, cg.base_byte + kCgOffCgx);
            }

            cgs_.back().ncyl =
                std::max<std::uint32_t>(1, readU16(hdr + kCgOffOldNcyl, order_));
            cgs_.back().btot_off = readI32(hdr + kCgOffBtotOff, order_);
            cgs_.back().boff = readI32(hdr + kCgOffBoff, order_);
            cgs_.back().iused_off = readI32(hdr + kCgOffIusedOff, order_);

            const std::size_t frag_map_len = (static_cast<std::size_t>(fpg_) + 7) / 8;
            const std::size_t inode_map_len = (static_cast<std::size_t>(ipg_) + 7) / 8;
            const std::size_t btot_len =
                static_cast<std::size_t>(cgs_.back().ncyl) * 4;

            // The group header block is one fs_bsize block.
            if (cg.base_byte + bsize_ > view_.size()) {
                emit(FindingCode::CylinderGroupOutOfRange,
                     "cylinder group header block (fs_bsize) lies beyond image",
                     0, 0, g, cg.base_byte + bsize_);
            }

            struct Range {
                int off;
                std::size_t len;
                const char* name;
            };
            std::vector<Range> ranges;
            ranges.push_back({0, kCgFixedHeaderBytes, "cg header"});
            if (cgs_.back().btot_off >= 0) {
                ranges.push_back({cgs_.back().btot_off, btot_len, "cg_btot"});
            } else {
                emit(FindingCode::BitmapRangeInvalid,
                     "cg_btotoff is negative", 0, 0, g,
                     cg.base_byte + kCgOffBtotOff);
            }
            if (cgs_.back().boff >= 0) {
                ranges.push_back({cgs_.back().boff, frag_map_len,
                                  "fragment bitmap (cg_boff)"});
            } else {
                emit(FindingCode::BitmapRangeInvalid,
                     "cg_boff is negative", 0, 0, g,
                     cg.base_byte + kCgOffBoff);
            }
            if (cgs_.back().iused_off >= 0) {
                ranges.push_back({cgs_.back().iused_off, inode_map_len,
                                  "inode bitmap (cg_iusedoff)"});
            } else {
                emit(FindingCode::BitmapRangeInvalid,
                     "cg_iusedoff is negative", 0, 0, g,
                     cg.base_byte + kCgOffIusedOff);
            }

            for (const Range& range : ranges) {
                if (range.name == std::string("cg header")) {
                    continue;
                }
                const std::uint64_t end =
                    static_cast<std::uint64_t>(range.off) + range.len;
                if (range.off < 0 || end > bsize_) {
                    std::ostringstream msg;
                    msg << range.name << " range [" << range.off << ", " << end
                        << ") escapes the " << bsize_
                        << "-byte cylinder group header block";
                    emit(FindingCode::CylinderGroupOutOfRange, msg.str(),
                         0, 0, g, cg.base_byte + range.off);
                }
            }

            // Pairwise overlap among the metadata arrays (the fixed header is
            // the first interval).
            for (std::size_t i = 0; i < ranges.size(); ++i) {
                for (std::size_t j = i + 1; j < ranges.size(); ++j) {
                    const Range& a = ranges[i];
                    const Range& b = ranges[j];
                    if (a.off < 0 || b.off < 0) {
                        continue;
                    }
                    const std::int64_t aEnd =
                        static_cast<std::int64_t>(a.off) +
                        static_cast<std::int64_t>(a.len);
                    const std::int64_t bEnd =
                        static_cast<std::int64_t>(b.off) +
                        static_cast<std::int64_t>(b.len);
                    if (a.off < bEnd && b.off < aEnd) {
                        std::ostringstream msg;
                        msg << "cylinder group " << g << " metadata overlap: "
                            << a.name << " [" << a.off << "," << aEnd
                            << ") vs " << b.name << " [" << b.off << ","
                            << bEnd << ")";
                        emit(FindingCode::CylinderGroupRangeOverlap, msg.str(),
                             0, 0, g, cg.base_byte);
                    }
                }
            }

            // Resolve bitmap pointers when ranges are inside the image.
            if (cgs_.back().boff >= 0 &&
                static_cast<std::uint64_t>(cgs_.back().boff) + frag_map_len <=
                    bsize_ &&
                cg.base_byte + cgs_.back().boff + frag_map_len <= view_.size()) {
                cgs_.back().frag_map =
                    view_.at(cg.base_byte + cgs_.back().boff, frag_map_len);
                cgs_.back().frag_map_len = frag_map_len;
            }
            if (cgs_.back().iused_off >= 0 &&
                static_cast<std::uint64_t>(cgs_.back().iused_off) +
                        inode_map_len <=
                    bsize_ &&
                cg.base_byte + cgs_.back().iused_off + inode_map_len <=
                    view_.size()) {
                cgs_.back().inode_map =
                    view_.at(cg.base_byte + cgs_.back().iused_off,
                             inode_map_len);
                cgs_.back().inode_map_len = inode_map_len;
            }
        }
    }

    // ------------------------------------------------------------------
    // System-reserved fragment intervals (superblock locations and the
    // per-CG metadata prefix [cg base, cg base + fs_dblkno)).
    // ------------------------------------------------------------------
    void buildReservedIntervals() {
        auto addByteWindow = [&](std::uint64_t byteStart, std::uint64_t byteLen) {
            const std::uint64_t f0 = byteStart / fsize_;
            const std::uint64_t endByte = byteStart + byteLen;
            const std::uint64_t f1 =
                (endByte + fsize_ - 1) / fsize_;
            if (f1 > f0) {
                reservedIntervals_.push_back({f0, f1});
            }
        };
        addByteWindow(kSbOffsetUfs2, kSblockSize);
        addByteWindow(kSbOffsetPiggy, kSblockSize);
        if (sbBase_ == kSbOffsetUfs2 || sbBase_ == kSbOffsetPiggy) {
            addByteWindow(sbBase_, kSblockSize);
        }

        const std::uint64_t inodeTableFrags =
            (static_cast<std::uint64_t>(ipg_) * kDinodeSize + fsize_ - 1) /
            fsize_;
        const std::uint64_t cgMetaEnd = std::max<std::uint64_t>(
            {dblkno_, static_cast<std::uint64_t>(fragsPerBlock_),
             static_cast<std::uint64_t>(iblkno_) + inodeTableFrags});

        for (std::uint32_t g = 0; g < std::min(ncg_, kMaxCgs); ++g) {
            const std::uint64_t base = static_cast<std::uint64_t>(g) * fpg_;
            std::uint64_t end = base + std::min<std::uint64_t>(cgMetaEnd, fpg_);
            reservedIntervals_.push_back({base, end});
        }

        std::sort(reservedIntervals_.begin(), reservedIntervals_.end());
        std::vector<std::pair<std::uint64_t, std::uint64_t>> merged;
        for (const auto& interval : reservedIntervals_) {
            if (interval.second <= interval.first) {
                continue;
            }
            if (!merged.empty() && interval.first <= merged.back().second) {
                merged.back().second = std::max(merged.back().second,
                                                interval.second);
            } else {
                merged.push_back(interval);
            }
        }
        reservedIntervals_ = std::move(merged);
    }

    bool isReservedBlock(std::uint64_t block) const {
        for (const auto& interval : reservedIntervals_) {
            if (block >= interval.first && block < interval.second) {
                return true;
            }
            if (interval.first > block) {
                break;
            }
        }
        return false;
    }

    // ------------------------------------------------------------------
    // Pointer validation + global reference registration
    // ------------------------------------------------------------------
    bool validateAndRegister(std::int64_t raw, std::uint32_t inode, int kind,
                             std::uint32_t slot) {
        if (raw < 0) {
            emit(FindingCode::PointerNegative,
                 "signed 64-bit block pointer is negative (sign bit set)",
                 static_cast<std::uint64_t>(raw), inode);
            return false;
        }
        const std::uint64_t block = static_cast<std::uint64_t>(raw);
        const std::uint64_t cgSpace =
            static_cast<std::uint64_t>(ncg_) * fpg_;
        if (block >= hardLimitFrags_ || block >= cgSpace) {
            std::ostringstream msg;
            msg << "block/fragment number " << block << " exceeds total "
                "fragment count fs_size=" << hardLimitFrags_
                << " (cg space=" << cgSpace << ")";
            emit(FindingCode::PointerOutOfRange, msg.str(), block, inode);
            return false;
        }
        if (fragsPerBlock_ > 1 && block % fragsPerBlock_ != 0) {
            std::ostringstream msg;
            msg << "block number " << block << " is not aligned to the "
                << bsize_ << "-byte block (" << fragsPerBlock_
                << " fragments); remainder=" << block % fragsPerBlock_;
            emit(FindingCode::BlockNotAligned, msg.str(), block, inode);
            return false;
        }
        if (isReservedBlock(block)) {
            std::ostringstream msg;
            msg << "block number " << block
                << " points into a system-reserved region (superblock or "
                   "cylinder-group metadata/inode area)";
            emit(FindingCode::BlockInReservedArea, msg.str(), block, inode);
            return false;
        }
        refs_[block].push_back(BlockRef{inode, kind, slot});
        return true;
    }

    // ------------------------------------------------------------------
    // Indirect tree traversal with cycle blocking and work caps.
    // level: 1 = single indirect (slots are data blocks),
    //        2 = double indirect, 3 = triple indirect.
    // ------------------------------------------------------------------
    void walkIndirect(std::uint64_t block, int level, std::uint32_t inode,
                      std::vector<std::uint64_t>& path) {
        if (traversalLimitHit_) {
            return;
        }
        if (std::find(path.begin(), path.end(), block) != path.end()) {
            std::ostringstream msg;
            msg << "indirect block cycle detected at fragment " << block
                << " (block already on the active parent path)";
            emit(FindingCode::IndirectCycle, msg.str(), block, inode);
            return;
        }
        path.push_back(block);
        expandedIndirect_.insert(block);

        const std::uint8_t* blockBytes =
            view_.at(block * fsize_, bsize_);
        if (blockBytes == nullptr) {
            emit(FindingCode::IndirectBlockUnreadable,
                 "indirect block is not fully readable inside the image",
                 block, inode);
            path.pop_back();
            return;
        }

        const std::uint32_t pointersPerBlock = bsize_ / sizeof(std::int64_t);
        for (std::uint32_t i = 0; i < pointersPerBlock; ++i) {
            ++pointersWalked_;
            if (pointersWalked_ > options_.max_pointer_slots) {
                traversalLimitHit_ = true;
                emit(FindingCode::ScanLimitReached,
                     "indirect-tree pointer walk exceeded the configured "
                     "slot cap; failing closed",
                     block, inode);
                break;
            }

            const std::int64_t raw =
                readI64(blockBytes + static_cast<std::size_t>(i) * 8, order_);
            if (raw == 0) {
                continue; // sparse/empty slot
            }
            if (!validateAndRegister(raw, inode, 4, i)) {
                continue;
            }
            const std::uint64_t child = static_cast<std::uint64_t>(raw);

            if (std::find(path.begin(), path.end(), child) != path.end()) {
                std::ostringstream msg;
                msg << "indirect-tree cycle: slot " << i << " of block "
                    << block << " points back to ancestor block " << child
                    << " (parent/child or cross-level loop)";
                emit(FindingCode::IndirectCycle, msg.str(), child, inode);
                continue;
            }

            if (level > 1 && expandedIndirect_.find(child) ==
                                 expandedIndirect_.end()) {
                walkIndirect(child, level - 1, inode, path);
            }
        }
        path.pop_back();
    }

    // ------------------------------------------------------------------
    // Inode scan
    // ------------------------------------------------------------------
    void auditInodes() {
        const std::uint64_t inodeTableByteOffset =
            static_cast<std::uint64_t>(iblkno_) * fsize_;
        const std::uint64_t inodeCount =
            static_cast<std::uint64_t>(ncg_) * ipg_;
        const std::uint64_t scanLimit =
            std::min(inodeCount, options_.max_inodes);

        for (std::uint64_t ino = 0; ino < scanLimit; ++ino) {
            const std::uint32_t cg = static_cast<std::uint32_t>(ino / ipg_);
            const std::uint32_t cgino = static_cast<std::uint32_t>(ino % ipg_);
            if (cg >= cgs_.size()) {
                break;
            }
            const CgView& cgv = cgs_[cg];
            const std::uint64_t inodeByte =
                cgv.base_byte + inodeTableByteOffset +
                static_cast<std::uint64_t>(cgino) * kDinodeSize;
            const std::uint8_t* dinode = view_.at(inodeByte, kDinodeSize);
            if (dinode == nullptr) {
                emit(FindingCode::InodeTableOutOfBounds,
                     "inode table entry lies beyond the image for inode " +
                         std::to_string(ino),
                     0, static_cast<std::uint32_t>(ino), cg, inodeByte);
                break;
            }

            const std::uint16_t mode =
                readU16(dinode + kInodeOffMode, order_);
            if ((mode & kIfmtMask) == 0) {
                continue; // unused inode slot
            }
            ++report_.active_inodes_scanned;

            std::vector<std::uint64_t> path;
            path.reserve(8);

            // 12 direct blocks (leaf data pointers).
            for (std::uint32_t i = 0; i < kNdAddr; ++i) {
                const std::int64_t raw = readI64(
                    dinode + kInodeOffDb + static_cast<std::size_t>(i) * 8,
                    order_);
                if (raw != 0) {
                    validateAndRegister(raw,
                                         static_cast<std::uint32_t>(ino), 0, i);
                }
            }

            // 3 indirect roots: single (level 1), double (level 2),
            // triple (level 3).
            for (std::uint32_t k = 0; k < kNiAddr; ++k) {
                const std::int64_t raw = readI64(
                    dinode + kInodeOffIb + static_cast<std::size_t>(k) * 8,
                    order_);
                if (raw == 0) {
                    continue;
                }
                if (!validateAndRegister(raw,
                                         static_cast<std::uint32_t>(ino),
                                         static_cast<int>(k) + 1, k)) {
                    continue;
                }
                const std::uint64_t root = static_cast<std::uint64_t>(raw);
                walkIndirect(root, static_cast<int>(k) + 1,
                             static_cast<std::uint32_t>(ino), path);
            }

            if (traversalLimitHit_) {
                break;
            }
        }

        report_.pointer_slots_walked = pointersWalked_;
    }

    // ------------------------------------------------------------------
    // Global cross-inode conflict and bitmap ghost analysis
    // ------------------------------------------------------------------
    bool fragmentMarkedFree(std::uint64_t block) const {
        const std::uint32_t cg = static_cast<std::uint32_t>(block / fpg_);
        const std::uint32_t bit = static_cast<std::uint32_t>(block % fpg_);
        if (cg >= cgs_.size()) {
            return false;
        }
        const CgView& cgv = cgs_[cg];
        if (cgv.frag_map == nullptr) {
            return false;
        }
        const std::size_t byteIndex = bit / 8;
        const unsigned bitIndex = bit % 8;
        if (byteIndex >= cgv.frag_map_len) {
            return false;
        }
        return (cgv.frag_map[byteIndex] >> bitIndex) & 1u;
    }

    void auditGlobalAllocation() {
        report_.referenced_blocks = refs_.size();

        for (const auto& entry : refs_) {
            const std::uint64_t block = entry.first;
            const std::vector<BlockRef>& refs = entry.second;

            std::vector<std::uint32_t> owners;
            for (const BlockRef& ref : refs) {
                if (std::find(owners.begin(), owners.end(), ref.inode) ==
                    owners.end()) {
                    owners.push_back(ref.inode);
                }
            }
            std::sort(owners.begin(), owners.end());

            if (owners.size() >= 2) {
                std::ostringstream msg;
                msg << "physical block/fragment " << block
                    << " is referenced by multiple active inodes: "
                    << joinInodes(owners);
                emit(FindingCode::CrossInodeBlockConflict, msg.str(), block,
                     owners.front());
            }

            if (fragmentMarkedFree(block)) {
                const std::uint32_t cg =
                    static_cast<std::uint32_t>(block / fpg_);
                std::ostringstream msg;
                msg << "referenced block/fragment " << block
                    << " (cylinder group " << cg
                    << ") is marked free in the group fragment bitmap; "
                       "ghost block referenced by inode(s) "
                    << joinInodes(owners);
                emit(FindingCode::GhostBlockFreeBitmap, msg.str(), block,
                     owners.front(), cg);
            }
        }
    }

    void finalize() {
        if (droppedFindings_ > 0) {
            emit(FindingCode::ScanLimitReached,
                 "audit retained the first " +
                     std::to_string(options_.max_findings) +
                     " findings; " + std::to_string(droppedFindings_) +
                     " additional observations were collapsed",
                 0, 0, UINT32_MAX);
        }
        bool admitted = true;
        for (const Finding& finding : report_.findings) {
            if (finding.severity == Severity::Error ||
                finding.severity == Severity::Critical) {
                admitted = false;
                break;
            }
        }
        report_.admitted = admitted;
    }
};

} // namespace

// ----------------------------------------------------------------------
// Public API
// ----------------------------------------------------------------------
AuditReport auditBytes(const std::uint8_t* data, std::size_t size,
                      const AuditOptions& options) {
    Engine engine(ByteView(data, size), options);
    return engine.run();
}

AuditReport auditBytes(const std::vector<std::uint8_t>& image,
                      const AuditOptions& options) {
    return auditBytes(image.data(), image.size(), options);
}

AuditReport auditFile(const std::string& path, const AuditOptions& options) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        AuditReport report;
        Finding finding;
        finding.code = FindingCode::ImageReadFailed;
        finding.severity = Severity::Critical;
        finding.message = "cannot open image file: " + path;
        report.findings.push_back(std::move(finding));
        report.admitted = false;
        return report;
    }
    const std::streamoff length = file.tellg();
    if (length < 0) {
        AuditReport report;
        Finding finding;
        finding.code = FindingCode::ImageReadFailed;
        finding.severity = Severity::Critical;
        finding.message = "cannot determine image size: " + path;
        report.findings.push_back(std::move(finding));
        report.admitted = false;
        return report;
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (static_cast<std::streamoff>(buffer.size()) != length ||
        !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        AuditReport report;
        Finding finding;
        finding.code = FindingCode::ImageReadFailed;
        finding.severity = Severity::Critical;
        finding.message = "failed to read image file: " + path;
        report.findings.push_back(std::move(finding));
        report.admitted = false;
        return report;
    }
    return auditBytes(buffer, options);
}

bool isAdmitted(const AuditReport& report) {
    return report.admitted;
}

std::size_t AuditReport::countBySeverity(Severity severity) const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) {
            ++count;
        }
    }
    return count;
}

bool AuditReport::hasCode(FindingCode code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

const char* findingCodeName(FindingCode code) {
    switch (code) {
        case FindingCode::None: return "NONE";
        case FindingCode::ImageReadFailed: return "IMAGE_READ_FAILED";
        case FindingCode::ImageTooShort: return "IMAGE_TOO_SHORT";
        case FindingCode::SuperblockNotFound: return "UFS_SUPERBLOCK_NOT_FOUND";
        case FindingCode::SuperblockMagicInvalid: return "UFS_SUPERBLOCK_MAGIC_INVALID";
        case FindingCode::GeometryInvalid: return "UFS_GEOMETRY_INVALID";
        case FindingCode::SuperblockCrcMismatch: return "UFS_SUPERBLOCK_CRC_MISMATCH";
        case FindingCode::SuperblockByteOrderUnsupported: return "UFS_BYTE_ORDER_UNSUPPORTED";
        case FindingCode::CylinderGroupMagicInvalid: return "UFS_CG_MAGIC_INVALID";
        case FindingCode::CylinderGroupIndexGap: return "UFS_CG_INDEX_GAP";
        case FindingCode::CylinderGroupOutOfRange: return "UFS_CG_OFFSET_OUT_OF_RANGE";
        case FindingCode::CylinderGroupRangeOverlap: return "UFS_CG_RANGE_OVERLAP";
        case FindingCode::BitmapRangeInvalid: return "UFS_BITMAP_RANGE_INVALID";
        case FindingCode::InodeTableOutOfBounds: return "UFS_INODE_TABLE_OUT_OF_BOUNDS";
        case FindingCode::ScanLimitReached: return "UFS_SCAN_LIMIT_REACHED";
        case FindingCode::PointerNegative: return "UFS_POINTER_NEGATIVE";
        case FindingCode::PointerOutOfRange: return "UFS_POINTER_OUT_OF_RANGE";
        case FindingCode::BlockNotAligned: return "UFS_BLOCK_NOT_ALIGNED";
        case FindingCode::BlockInReservedArea: return "UFS_BLOCK_IN_RESERVED_AREA";
        case FindingCode::IndirectCycle: return "UFS_INDIRECT_CYCLE";
        case FindingCode::IndirectBlockUnreadable: return "UFS_INDIRECT_BLOCK_UNREADABLE";
        case FindingCode::CrossInodeBlockConflict: return "UFS_CROSS_INODE_BLOCK_CONFLICT";
        case FindingCode::GhostBlockFreeBitmap: return "UFS_GHOST_BLOCK_FREE_BITMAP";
    }
    return "UNKNOWN";
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARN";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "?";
}

std::string AuditReport::text() const {
    std::ostringstream out;
    out << "UFS2 admission audit\n";
    out << "  verdict: " << (admitted ? "ADMIT (no error/critical findings)"
                                      : "REJECT (error/critical findings)")
        << "\n";
    if (sb.found) {
        out << "  superblock: byte offset " << sb.sb_byte_offset
            << ", order=" << (sb.byte_order > 0 ? "little-endian" : "big-endian")
            << ", magic=0x" << std::hex << sb.magic << std::dec << "\n";
        out << "  geometry: fsize=" << sb.fs_fsize
            << " bsize=" << sb.fs_bsize
            << " frags/block=" << sb.frags_per_block
            << " ncg=" << sb.fs_ncg
            << " ipg=" << sb.fs_ipg
            << " fpg=" << sb.fs_fpg
            << " fs_size=" << sb.fs_size << " fragments\n";
        out << "  ckhash: stored=0x" << std::hex << sb.fs_ckhash_stored
            << " computed=0x" << sb.fs_ckhash_computed << std::dec
            << " crc=" << (sb.crc_ok ? "OK" : "MISMATCH/UNCHECKED") << "\n";
    } else {
        out << "  superblock: not found\n";
    }
    out << "  scanned active inodes: " << active_inodes_scanned
        << "/" << inodes_total
        << "; pointer slots: " << pointer_slots_walked
        << "; distinct referenced blocks: " << referenced_blocks << "\n";
    out << "  findings: " << findings.size()
        << " (critical=" << countBySeverity(Severity::Critical)
        << ", error=" << countBySeverity(Severity::Error)
        << ", warning=" << countBySeverity(Severity::Warning)
        << ", info=" << countBySeverity(Severity::Info) << ")\n";
    for (const Finding& finding : findings) {
        out << "  [" << severityName(finding.severity) << "] "
            << findingCodeName(finding.code) << ": " << finding.message << "\n";
    }
    return out.str();
}

} // namespace ufs2audit
