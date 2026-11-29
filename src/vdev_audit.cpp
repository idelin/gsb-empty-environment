#include "internal.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>

namespace vdev_audit {
namespace {

constexpr std::uint64_t kMaxIndirectLevel = 19;
constexpr std::uint8_t kMaxDnodeLevels = 20;
constexpr std::uint8_t kMinIndirectBlockShift = 9;
constexpr std::uint8_t kMaxIndirectBlockShift = 17;
constexpr std::uint64_t kDnodeSize = 512;
constexpr std::uint64_t kBlkptrSize = 128;

std::string hex_value(std::uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

std::string decimal_value(std::uint64_t value) {
    std::ostringstream stream;
    stream << value;
    return stream.str();
}

bool same_block_pointer(const BlockPointer& left,
                        const BlockPointer& right) noexcept {
    if (left.prop != right.prop || left.phys_birth != right.phys_birth ||
        left.birth != right.birth || left.fill != right.fill ||
        left.blk_cksum != right.blk_cksum) {
        return false;
    }
    for (std::size_t i = 0; i < left.dva.size(); ++i) {
        if (left.dva[i].raw_word0 != right.dva[i].raw_word0 ||
            left.dva[i].raw_word1 != right.dva[i].raw_word1) {
            return false;
        }
    }
    return true;
}

std::array<std::uint64_t, 4> label_offsets(std::uint64_t image_size) {
    return {
        0,
        kLabelSize,
        image_size - 2ULL * kLabelSize,
        image_size - kLabelSize,
    };
}

}  // namespace

bool AuditReport::has_error() const noexcept {
    return std::any_of(
        findings.begin(), findings.end(),
        [](const Finding& finding) {
            return finding.severity == Severity::Error;
        });
}

const Finding* AuditReport::first_error() const noexcept {
    const auto it = std::find_if(
        findings.begin(), findings.end(),
        [](const Finding& finding) {
            return finding.severity == Severity::Error;
        });
    return it == findings.end() ? nullptr : &(*it);
}

const char* to_string(ByteOrder value) noexcept {
    return value == ByteOrder::Little ? "little-endian" : "big-endian";
}

const char* to_string(ChecksumAlgorithm value) noexcept {
    switch (value) {
        case ChecksumAlgorithm::None:
            return "none";
        case ChecksumAlgorithm::Fletcher4:
            return "fletcher4";
        case ChecksumAlgorithm::Sha256:
            return "sha256";
    }
    return "unknown";
}

const char* to_string(Severity value) noexcept {
    switch (value) {
        case Severity::Info:
            return "info";
        case Severity::Warning:
            return "warning";
        case Severity::Error:
            return "error";
    }
    return "unknown";
}

const char* to_string(FindingCode value) noexcept {
    switch (value) {
        case FindingCode::FileReadError:
            return "file_read_error";
        case FindingCode::ImageTooSmall:
            return "image_too_small";
        case FindingCode::NoValidUberblock:
            return "no_valid_uberblock";
        case FindingCode::UberblockChecksumInvalid:
            return "uberblock_checksum_invalid";
        case FindingCode::ForgedHighTxgUberblock:
            return "forged_high_txg_uberblock";
        case FindingCode::AmbiguousActiveUberblock:
            return "ambiguous_active_uberblock";
        case FindingCode::ByteOrderMismatch:
            return "byte_order_mismatch";
        case FindingCode::InvalidBlockPointer:
            return "invalid_block_pointer";
        case FindingCode::UnsupportedEmbeddedBlock:
            return "unsupported_embedded_block";
        case FindingCode::UnsupportedChecksum:
            return "unsupported_checksum";
        case FindingCode::UnsupportedCompression:
            return "unsupported_compression";
        case FindingCode::InvalidBlockLevel:
            return "invalid_block_level";
        case FindingCode::PsizeExceedsAsize:
            return "psize_exceeds_asize";
        case FindingCode::LsizePsizeMismatch:
            return "lsize_psize_mismatch";
        case FindingCode::InvalidDva:
            return "invalid_dva";
        case FindingCode::DvaVdevMismatch:
            return "dva_vdev_mismatch";
        case FindingCode::DvaOutsideImage:
            return "dva_outside_image";
        case FindingCode::DvaOverlapsLabel:
            return "dva_overlaps_label";
        case FindingCode::BlockChecksumMismatch:
            return "block_checksum_mismatch";
        case FindingCode::DvaReplicaMismatch:
            return "dva_replica_mismatch";
        case FindingCode::InvalidObjsetPointer:
            return "invalid_objset_pointer";
        case FindingCode::InvalidDnodeType:
            return "invalid_dnode_type";
        case FindingCode::InvalidDnodeGeometry:
            return "invalid_dnode_geometry";
        case FindingCode::TxgOrderViolation:
            return "txg_order_violation";
        case FindingCode::PointerLoop:
            return "pointer_loop";
        case FindingCode::PhysicalRangeOverlap:
            return "physical_range_overlap";
        case FindingCode::RecursionLimit:
            return "recursion_limit";
        case FindingCode::BlockLimitExceeded:
            return "block_limit_exceeded";
    }
    return "unknown";
}

namespace internal {

Auditor::Auditor(const std::uint8_t* image, std::size_t size,
                 const AuditOptions& options)
    : image_(image), image_size_(size), options_(options) {
    report_.image_size = size;
}

void Auditor::add_finding(Severity severity, FindingCode code,
                          std::string message,
                          std::uint64_t image_offset,
                          std::uint32_t label, std::uint32_t slot,
                          std::uint32_t dva, std::uint64_t txg) {
    if (report_.findings.size() >= options_.max_findings) {
        report_.findings_truncated = true;
        return;
    }
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.message = std::move(message);
    finding.image_offset = image_offset;
    finding.label = label;
    finding.slot = slot;
    finding.dva = dva;
    finding.txg = txg;
    report_.findings.push_back(std::move(finding));
}

AuditReport Auditor::run() {
    if (image_ == nullptr || image_size_ < kDataStart + kTailReserve) {
        add_finding(
            Severity::Error, FindingCode::ImageTooSmall,
            "image is smaller than the 4 MiB data start plus 512 KiB "
            "tail-label reserve");
        report_.ok = false;
        return report_;
    }

    scan_labels();
    elect_uberblock();
    report_invalid_candidates();

    if (report_.active_uberblock.has_value() && options_.audit_mos) {
        audit_mos(*report_.active_uberblock);
    }

    report_.ok = !report_.has_error() && !report_.findings_truncated;
    return report_;
}

std::array<std::uint8_t, kUberblockSlotSize> Auditor::read_slot(
    std::uint64_t offset) const {
    std::array<std::uint8_t, kUberblockSlotSize> slot{};
    if (offset <= image_size_ &&
        kUberblockSlotSize <= image_size_ - offset) {
        std::memcpy(slot.data(),
                    image_ + static_cast<std::size_t>(offset),
                    slot.size());
    }
    return slot;
}

bool Auditor::slot_magic(
    const std::array<std::uint8_t, kUberblockSlotSize>& slot,
    ByteOrder* order) const noexcept {
    const auto magic32 = static_cast<std::uint32_t>(kUberblockMagic);
    if (read_u64(slot.data(), ByteOrder::Little) == kUberblockMagic ||
        read_u32(slot.data(), ByteOrder::Little) == magic32) {
        *order = ByteOrder::Little;
        return true;
    }
    if (read_u64(slot.data(), ByteOrder::Big) == kUberblockMagic ||
        read_u32(slot.data(), ByteOrder::Big) == magic32 ||
        read_u32(slot.data() + 4U, ByteOrder::Big) == magic32) {
        *order = ByteOrder::Big;
        return true;
    }
    return false;
}

std::optional<ChecksumAlgorithm> Auditor::verify_slot_eck(
    const std::array<std::uint8_t, kUberblockSlotSize>& slot,
    ByteOrder order) const {
    const std::size_t footer_offset =
        static_cast<std::size_t>(slot.size() - kZioEckSize);
    const std::uint8_t* footer = slot.data() + footer_offset;
    if (read_u64(footer, order) != kZioEckMagic) {
        return std::nullopt;
    }

    std::array<std::uint8_t, 32> stored{};
    std::memcpy(stored.data(), footer + 8U, stored.size());

    auto zeroed = slot;
    std::fill(zeroed.begin() +
                  static_cast<std::ptrdiff_t>(footer_offset + 8U),
              zeroed.begin() +
                  static_cast<std::ptrdiff_t>(footer_offset + 40U),
              0U);

    const auto sha = compute_checksum(
        zeroed.data(), zeroed.size(), ChecksumAlgorithm::Sha256, order);
    if (checksum_equals(sha.bytes, stored, ChecksumAlgorithm::Sha256,
                        order)) {
        return ChecksumAlgorithm::Sha256;
    }

    const auto fletcher = compute_checksum(
        zeroed.data(), zeroed.size(), ChecksumAlgorithm::Fletcher4, order);
    if (checksum_equals(fletcher.bytes, stored,
                        ChecksumAlgorithm::Fletcher4, order)) {
        return ChecksumAlgorithm::Fletcher4;
    }
    return std::nullopt;
}

UberblockInfo Auditor::parse_uberblock(
    const std::array<std::uint8_t, kUberblockSlotSize>& slot,
    ByteOrder order, ChecksumAlgorithm checksum, std::uint32_t label,
    std::uint32_t slot_index, std::uint64_t image_offset) const {
    UberblockInfo info;
    info.byte_order = order;
    info.checksum_algorithm = checksum;
    info.label = label;
    info.slot = slot_index;
    info.image_offset = image_offset;
    info.version = read_u64(slot.data() + 8U, order);
    info.txg = read_u64(slot.data() + 16U, order);
    info.guid_sum = read_u64(slot.data() + 24U, order);
    info.timestamp = read_u64(slot.data() + 32U, order);
    info.root = parse_blkptr(slot.data() + 40U, order, image_offset + 40U);
    return info;
}

void Auditor::scan_labels() {
    const auto offsets = label_offsets(image_size_);
    for (std::size_t label = 0; label < offsets.size(); ++label) {
        const auto label_index = static_cast<std::uint32_t>(label);
        LabelInfo& info = report_.labels[label];
        info.index = label_index;
        info.offset = offsets[label];
        if (offsets[label] <= image_size_ &&
            kLabelSize <= image_size_ - offsets[label]) {
            info.present = true;
        } else {
            continue;
        }
        const std::uint64_t ring_start =
            offsets[label] + kUberblockRingOffset;
        if (ring_start > image_size_ ||
            kUberblockRingSize > image_size_ - ring_start) {
            add_finding(
                Severity::Error, FindingCode::ImageTooSmall,
                "uberblock ring for label " + decimal_value(label_index) +
                    " is outside the image",
                offsets[label], label_index);
            continue;
        }

        for (std::uint32_t slot_index = 0;
             slot_index < kUberblockSlotCount; ++slot_index) {
            const std::uint64_t slot_offset =
                ring_start +
                static_cast<std::uint64_t>(slot_index) * kUberblockSlotSize;
            const auto slot = read_slot(slot_offset);
            ByteOrder order = ByteOrder::Little;
            if (!slot_magic(slot, &order)) {
                continue;
            }
            const auto checksum = verify_slot_eck(slot, order);
            auto info = parse_uberblock(
                slot, order,
                checksum.value_or(ChecksumAlgorithm::None), label_index,
                slot_index, slot_offset);
            info.checksum_valid = checksum.has_value();
            report_.uberblocks.push_back(info);
            if (info.checksum_valid) {
                ++report_.labels[label].valid_slots;
            } else {
                ++report_.labels[label].invalid_slots;
            }
        }
    }
}

void Auditor::elect_uberblock() {
    const UberblockInfo* best = nullptr;
    for (const auto& candidate : report_.uberblocks) {
        if (!candidate.checksum_valid) {
            continue;
        }
        if (best == nullptr || candidate.txg > best->txg) {
            best = &candidate;
        }
    }
    if (best == nullptr) {
        add_finding(
            Severity::Error, FindingCode::NoValidUberblock,
            "no uberblock with a valid zio_eck_t checksum was found");
        return;
    }

    bool ambiguous = false;
    for (const auto& candidate : report_.uberblocks) {
        if (!candidate.checksum_valid || candidate.txg != best->txg) {
            continue;
        }
        if (!same_block_pointer(candidate.root, best->root)) {
            ambiguous = true;
            break;
        }
    }
    report_.active_uberblock = *best;
    if (ambiguous) {
        add_finding(
            Severity::Error, FindingCode::AmbiguousActiveUberblock,
            "multiple checksum-valid uberblocks share the highest txg "
            "but disagree on ub_rootbp",
            best->image_offset, best->label, best->slot, UINT32_MAX,
            best->txg);
    }
}

void Auditor::report_invalid_candidates() {
    const std::uint64_t active_txg =
        report_.active_uberblock.has_value()
            ? report_.active_uberblock->txg
            : 0;
    for (const auto& candidate : report_.uberblocks) {
        if (candidate.checksum_valid) {
            continue;
        }
        if (candidate.txg > active_txg) {
            report_.forged_uberblocks.push_back(candidate);
            add_finding(
                Severity::Error, FindingCode::ForgedHighTxgUberblock,
                "uberblock at txg " + decimal_value(candidate.txg) +
                    " has a higher txg than the active txg " +
                    decimal_value(active_txg) +
                    " but its zio_eck_t checksum is invalid",
                candidate.image_offset, candidate.label, candidate.slot,
                UINT32_MAX, candidate.txg);
        } else {
            add_finding(
                Severity::Warning, FindingCode::UberblockChecksumInvalid,
                "checksum-invalid uberblock at txg " +
                    decimal_value(candidate.txg) +
                    " is older than, or equal to, the active uberblock",
                candidate.image_offset, candidate.label, candidate.slot,
                UINT32_MAX, candidate.txg);
        }
    }
}

BlockPointer Auditor::parse_blkptr(const std::uint8_t* data,
                                   ByteOrder order,
                                   std::uint64_t image_offset) const {
    (void)image_offset;
    BlockPointer bp;
    bp.prop = read_u64(data + 48U, order);
    bp.lsize = ((bp.prop & 0xffffULL) + 1ULL) << 9ULL;
    bp.psize = (((bp.prop >> 16U) & 0xffffULL) + 1ULL) << 9ULL;
    bp.comp = static_cast<std::uint8_t>((bp.prop >> 32U) & 0x7fULL);
    bp.embedded = ((bp.prop >> 39U) & 1ULL) != 0;
    bp.cksum = static_cast<std::uint8_t>((bp.prop >> 40U) & 0xffULL);
    bp.type = static_cast<std::uint8_t>((bp.prop >> 48U) & 0xffULL);
    bp.level = static_cast<std::uint8_t>((bp.prop >> 56U) & 0x1fULL);
    bp.dedup = ((bp.prop >> 62U) & 1ULL) != 0;
    bp.endian_big = ((bp.prop >> 63U) & 1ULL) != 0;

    if (bp.cksum == kChecksumFletcher4) {
        bp.checksum_algorithm = ChecksumAlgorithm::Fletcher4;
    } else if (bp.cksum == kChecksumSha256) {
        bp.checksum_algorithm = ChecksumAlgorithm::Sha256;
    }

    bool any_dva = false;
    for (std::size_t i = 0; i < bp.dva.size(); ++i) {
        DvaInfo& dva = bp.dva[i];
        dva.raw_word0 = read_u64(data + i * 16U, order);
        dva.raw_word1 = read_u64(data + i * 16U + 8U, order);
        dva.present = dva.raw_word0 != 0 || dva.raw_word1 != 0;
        if (!dva.present) {
            continue;
        }
        any_dva = true;
        dva.vdev = (dva.raw_word0 >> 32U) & 0xffffffffULL;
        dva.asize = (dva.raw_word0 & 0xffffffULL) << 9U;
        dva.gang = ((dva.raw_word1 >> 63U) & 1ULL) != 0;
        const std::uint64_t offset_sectors =
            dva.raw_word1 & 0x7fffffffffffffffULL;
        if (offset_sectors >
            std::numeric_limits<std::uint64_t>::max() >> 9U) {
            dva.offset = std::numeric_limits<std::uint64_t>::max();
        } else {
            dva.offset = offset_sectors << 9U;
        }
        if (dva.offset >
            std::numeric_limits<std::uint64_t>::max() - kDataStart) {
            dva.physical = std::numeric_limits<std::uint64_t>::max();
        } else {
            dva.physical = kDataStart + dva.offset;
        }
    }

    for (std::size_t i = 0; i < bp.blk_cksum.size(); ++i) {
        bp.blk_cksum[i] = read_u64(data + 72U + i * 8U, order);
    }
    bp.phys_birth = read_u64(data + 104U, order);
    bp.birth = read_u64(data + 112U, order);
    bp.fill = read_u64(data + 120U, order);
    bp.hole = !any_dva && bp.prop == 0 && bp.phys_birth == 0 &&
              bp.birth == 0 && bp.fill == 0;
    return bp;
}

bool Auditor::labels_overlap(std::uint64_t start,
                             std::uint64_t end) const noexcept {
    if (start >= end) {
        return false;
    }
    const std::uint64_t first_labels_end = 2ULL * kLabelSize;
    if (start < first_labels_end && end > 0U) {
        return true;
    }
    if (image_size_ >= kTailReserve) {
        const std::uint64_t tail_start = image_size_ - kTailReserve;
        if (start < image_size_ && end > tail_start) {
            return true;
        }
    }
    return false;
}

bool Auditor::validate_blkptr(const BlockPointer& bp,
                              ByteOrder expected_order,
                              std::uint64_t image_offset,
                              std::uint32_t label, std::uint32_t slot,
                              const std::string& context) {
    const std::uint64_t txg =
        report_.active_uberblock.has_value()
            ? report_.active_uberblock->txg
            : 0;
    const auto fail = [&](FindingCode code, const std::string& detail) {
        add_finding(Severity::Error, code,
                    context + ": " + detail, image_offset, label, slot,
                    UINT32_MAX, txg);
        return false;
    };

    if (bp.hole) {
        return fail(FindingCode::InvalidBlockPointer,
                    "unexpected hole block pointer");
    }
    if (bp.embedded) {
        return fail(FindingCode::UnsupportedEmbeddedBlock,
                    "embedded block pointers are outside the MOS audit");
    }
    if (bp.endian_big != (expected_order == ByteOrder::Big)) {
        return fail(FindingCode::ByteOrderMismatch,
                    "blkptr endian bit disagrees with its containing "
                    "metadata byte order");
    }
    if (bp.level > kMaxIndirectLevel) {
        return fail(FindingCode::InvalidBlockLevel,
                    "blkptr level " + decimal_value(bp.level) +
                        " exceeds the supported ZFS level");
    }
    if (bp.psize == 0U || bp.psize > kMaxBlockSize) {
        return fail(FindingCode::InvalidBlockPointer,
                    "invalid psize " + decimal_value(bp.psize));
    }
    if ((bp.psize & 511U) != 0U) {
        return fail(FindingCode::InvalidBlockPointer,
                    "psize is not a multiple of 512 bytes");
    }
    if (bp.lsize == 0U || bp.lsize > kMaxBlockSize) {
        return fail(FindingCode::InvalidBlockPointer,
                    "invalid lsize " + decimal_value(bp.lsize));
    }
    if (bp.comp == kCompressOff && bp.lsize != bp.psize) {
        return fail(FindingCode::LsizePsizeMismatch,
                    "uncompressed block has lsize " +
                        decimal_value(bp.lsize) + " but psize " +
                        decimal_value(bp.psize));
    }
    if (bp.checksum_algorithm == ChecksumAlgorithm::None) {
        return fail(FindingCode::UnsupportedChecksum,
                    "unsupported blk_cksum algorithm " +
                        decimal_value(bp.cksum));
    }

    std::size_t present_dvas = 0;
    for (std::size_t i = 0; i < bp.dva.size(); ++i) {
        const DvaInfo& dva = bp.dva[i];
        if (!dva.present) {
            continue;
        }
        ++present_dvas;
        if (dva.gang) {
            return fail(FindingCode::InvalidDva,
                        "gang DVA " + decimal_value(i) +
                            " is outside the supported MOS format");
        }
        if (dva.vdev != options_.required_vdev) {
            return fail(FindingCode::DvaVdevMismatch,
                        "DVA " + decimal_value(i) + " names vdev " +
                            decimal_value(dva.vdev) + " but this image is "
                            "vdev " + decimal_value(options_.required_vdev));
        }
        if (dva.asize == 0U) {
            return fail(FindingCode::InvalidDva,
                        "DVA " + decimal_value(i) +
                            " has a zero asize");
        }
        if (bp.psize > dva.asize) {
            return fail(FindingCode::PsizeExceedsAsize,
                        "psize " + decimal_value(bp.psize) +
                            " exceeds DVA " + decimal_value(i) +
                            " asize " + decimal_value(dva.asize));
        }
        if (dva.physical == std::numeric_limits<std::uint64_t>::max() ||
            dva.asize >
                std::numeric_limits<std::uint64_t>::max() - dva.physical) {
            return fail(FindingCode::DvaOutsideImage,
                        "DVA " + decimal_value(i) +
                            " physical range overflows");
        }
        const std::uint64_t start = dva.physical;
        const std::uint64_t end = start + dva.asize;
        if (labels_overlap(start, end)) {
            return fail(FindingCode::DvaOverlapsLabel,
                        "DVA " + decimal_value(i) + " range [" +
                            hex_value(start) + ", " + hex_value(end) +
                            ") overlaps a Vdev Label");
        }
        const std::uint64_t data_end = image_size_ - kTailReserve;
        if (start < kDataStart || end > data_end) {
            return fail(FindingCode::DvaOutsideImage,
                        "DVA " + decimal_value(i) + " range [" +
                            hex_value(start) + ", " + hex_value(end) +
                            ") is outside [" + hex_value(kDataStart) +
                            ", " + hex_value(data_end) + ")");
        }
    }
    if (present_dvas == 0U) {
        return fail(FindingCode::InvalidDva,
                    "non-embedded block pointer has no DVA");
    }
    return true;
}

bool Auditor::reserve_blkptr_ranges(const BlockPointer& bp,
                                    std::uint64_t owner,
                                    std::uint64_t image_offset,
                                    const std::string& context) {
    const std::uint64_t txg =
        report_.active_uberblock.has_value()
            ? report_.active_uberblock->txg
            : 0;
    std::vector<Range> own;
    own.reserve(bp.dva.size());
    for (std::size_t i = 0; i < bp.dva.size(); ++i) {
        const DvaInfo& dva = bp.dva[i];
        if (!dva.present) {
            continue;
        }
        own.push_back(Range{dva.physical, dva.physical + dva.asize, owner});
    }
    for (std::size_t i = 0; i < own.size(); ++i) {
        for (std::size_t j = i + 1U; j < own.size(); ++j) {
            if (own[i].start < own[j].end &&
                own[j].start < own[i].end) {
                add_finding(
                    Severity::Error, FindingCode::DvaReplicaMismatch,
                    context +
                        ": two DVA copies of the same blkptr overlap "
                        "physically",
                    image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
                return false;
            }
        }
    }

    for (const Range& range : own) {
        const auto conflict =
            ranges_.find_conflict(range.start, range.end);
        if (!conflict.found) {
            continue;
        }
        const FindingCode code =
            conflict.exact_match ? FindingCode::PointerLoop
                                 : FindingCode::PhysicalRangeOverlap;
        add_finding(
            Severity::Error, code,
            context + ": physical range [" + hex_value(range.start) +
                ", " + hex_value(range.end) +
                ") overlaps or repeats previously visited range [" +
                hex_value(conflict.existing.start) + ", " +
                hex_value(conflict.existing.end) + ")",
            image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
        return false;
    }
    for (const Range& range : own) {
        ranges_.add(range.start, range.end, owner);
    }
    return true;
}

Auditor::BlockReadResult Auditor::read_blkptr(
    const BlockPointer& bp, std::uint64_t image_offset,
    const std::string& context) {
    BlockReadResult result;
    if (bp.checksum_algorithm == ChecksumAlgorithm::None) {
        return result;
    }
    const auto stored = checksum_to_bytes(bp.blk_cksum,
                                          bp.endian_big
                                              ? ByteOrder::Big
                                              : ByteOrder::Little);
    std::vector<std::uint8_t> first_payload;
    bool all_checksums_ok = true;
    bool all_replicas_equal = true;

    for (std::size_t i = 0; i < bp.dva.size(); ++i) {
        const DvaInfo& dva = bp.dva[i];
        if (!dva.present) {
            continue;
        }
        ++result.copies;
        if (dva.physical > image_size_ ||
            static_cast<std::uint64_t>(bp.psize) >
                static_cast<std::uint64_t>(image_size_) - dva.physical) {
            add_finding(
                Severity::Error, FindingCode::DvaOutsideImage,
                context + ": DVA " + decimal_value(i) +
                    " payload is beyond the image",
                image_offset, UINT32_MAX, UINT32_MAX,
                static_cast<std::uint32_t>(i));
            all_checksums_ok = false;
            continue;
        }
        const std::size_t physical =
            static_cast<std::size_t>(dva.physical);
        std::vector<std::uint8_t> payload(
            static_cast<std::size_t>(bp.psize));
        std::memcpy(payload.data(), image_ + physical, payload.size());
        const auto computed = compute_checksum(
            payload.data(), payload.size(), bp.checksum_algorithm,
            bp.endian_big ? ByteOrder::Big : ByteOrder::Little);
        if (!checksum_equals(computed.bytes, stored,
                             bp.checksum_algorithm,
                             bp.endian_big ? ByteOrder::Big
                                           : ByteOrder::Little)) {
            all_checksums_ok = false;
            add_finding(
                Severity::Error, FindingCode::BlockChecksumMismatch,
                context + ": DVA " + decimal_value(i) +
                    " does not match blk_cksum (" +
                    to_string(bp.checksum_algorithm) + ")",
                image_offset, UINT32_MAX, UINT32_MAX,
                static_cast<std::uint32_t>(i));
        }
        if (first_payload.empty()) {
            first_payload = payload;
        } else if (first_payload != payload) {
            all_replicas_equal = false;
            add_finding(
                Severity::Error, FindingCode::DvaReplicaMismatch,
                context + ": DVA " + decimal_value(i) +
                    " payload differs from DVA 0",
                image_offset, UINT32_MAX, UINT32_MAX,
                static_cast<std::uint32_t>(i));
        }
    }

    report_.mos.copies_verified += result.copies;
    result.payload = std::move(first_payload);
    result.ok = all_checksums_ok && all_replicas_equal &&
                result.copies != 0U && !result.payload.empty();
    return result;
}

bool Auditor::parse_objset_dnode(
    const std::vector<std::uint8_t>& payload, ByteOrder order,
    std::uint64_t image_offset, std::uint8_t* dn_type,
    std::uint8_t* dn_indblkshift, std::uint8_t* dn_nlevels,
    std::uint8_t* dn_nblkptr) const {
    (void)image_offset;
    if (payload.size() < kDnodeSize) {
        return false;
    }
    *dn_type = payload[0];
    *dn_indblkshift = payload[1];
    *dn_nlevels = payload[2];
    *dn_nblkptr = payload[3];
    (void)order;
    return true;
}

void Auditor::audit_mos(const UberblockInfo& uberblock) {
    const BlockPointer& root = uberblock.root;
    if (root.hole) {
        add_finding(
            Severity::Error, FindingCode::InvalidObjsetPointer,
            "active uberblock has an empty ub_rootbp",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
        return;
    }
    report_.mos.audited = true;
    if (root.level != 0U) {
        add_finding(
            Severity::Error, FindingCode::InvalidObjsetPointer,
            "ub_rootbp must be a level-0 objset_phys_t block pointer",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
        return;
    }
    if (root.phys_birth > uberblock.txg) {
        add_finding(
            Severity::Error, FindingCode::TxgOrderViolation,
            "ub_rootbp phys_birth " + decimal_value(root.phys_birth) +
                " exceeds active ub_txg " +
                decimal_value(uberblock.txg),
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
        return;
    }
    if (root.comp != kCompressOff) {
        add_finding(
            Severity::Error, FindingCode::UnsupportedCompression,
            "ub_rootbp is compressed; objset_phys_t must be decoded before "
            "MOS traversal",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
        return;
    }
    if (!validate_blkptr(root, uberblock.byte_order,
                         uberblock.image_offset, uberblock.label,
                         uberblock.slot, "ub_rootbp")) {
        return;
    }
    if (!reserve_blkptr_ranges(root, ++range_owner_,
                               uberblock.image_offset, "ub_rootbp")) {
        return;
    }
    const auto objset = read_blkptr(root, uberblock.image_offset,
                                    "ub_rootbp");
    if (!objset.ok) {
        return;
    }

    std::uint8_t dn_type = 0;
    std::uint8_t dn_indblkshift = 0;
    std::uint8_t dn_nlevels = 0;
    std::uint8_t dn_nblkptr = 0;
    if (!parse_objset_dnode(objset.payload, uberblock.byte_order,
                            uberblock.image_offset, &dn_type,
                            &dn_indblkshift, &dn_nlevels,
                            &dn_nblkptr)) {
        add_finding(
            Severity::Error, FindingCode::InvalidObjsetPointer,
            "objset block is smaller than os_meta_dnode",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
        return;
    }
    report_.mos.dn_type = dn_type;
    report_.mos.dn_indblkshift = dn_indblkshift;
    report_.mos.dn_nlevels = dn_nlevels;
    report_.mos.dn_nblkptr = dn_nblkptr;

    if (dn_type != kDmuOtDnode) {
        add_finding(
            Severity::Error, FindingCode::InvalidDnodeType,
            "os_meta_dnode.dn_type is " + decimal_value(dn_type) +
                ", expected DMU_OT_DNODE (10)",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
    }
    if (dn_nlevels < 1U || dn_nlevels > kMaxDnodeLevels) {
        add_finding(
            Severity::Error, FindingCode::InvalidDnodeGeometry,
            "os_meta_dnode.dn_nlevels " + decimal_value(dn_nlevels) +
                " is outside [1, " + decimal_value(kMaxDnodeLevels) + "]",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
    }
    if (dn_indblkshift < kMinIndirectBlockShift ||
        dn_indblkshift > kMaxIndirectBlockShift) {
        add_finding(
            Severity::Error, FindingCode::InvalidDnodeGeometry,
            "os_meta_dnode.dn_indblkshift " +
                decimal_value(dn_indblkshift) + " is outside [9, 17]",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
    }
    if (dn_nblkptr == 0U || dn_nblkptr > 3U) {
        add_finding(
            Severity::Error, FindingCode::InvalidDnodeGeometry,
            "os_meta_dnode.dn_nblkptr " + decimal_value(dn_nblkptr) +
                " is outside [1, 3]",
            uberblock.image_offset, uberblock.label, uberblock.slot,
            UINT32_MAX, uberblock.txg);
    }
    if (dn_type != kDmuOtDnode || dn_nlevels < 1U ||
        dn_nlevels > kMaxDnodeLevels ||
        dn_indblkshift < kMinIndirectBlockShift ||
        dn_indblkshift > kMaxIndirectBlockShift || dn_nblkptr == 0U ||
        dn_nblkptr > 3U) {
        return;
    }

    const std::uint8_t root_level =
        static_cast<std::uint8_t>(dn_nlevels - 1U);
    for (std::uint8_t i = 0; i < dn_nblkptr; ++i) {
        const std::size_t offset =
            64U + static_cast<std::size_t>(i) * kBlkptrSize;
        if (objset.payload.size() < offset + kBlkptrSize) {
            add_finding(
                Severity::Error, FindingCode::InvalidObjsetPointer,
                "objset block does not contain dn_blkptr[" +
                    decimal_value(i) + "]",
                uberblock.image_offset, uberblock.label, uberblock.slot,
                UINT32_MAX, uberblock.txg);
            continue;
        }
        const BlockPointer child = parse_blkptr(
            objset.payload.data() + offset, root.endian_big
                                                ? ByteOrder::Big
                                                : ByteOrder::Little,
            uberblock.image_offset + 64U +
                static_cast<std::uint64_t>(i) * kBlkptrSize);
        if (child.hole) {
            continue;
        }
        const std::string path =
            "os_meta_dnode.dn_blkptr[" + decimal_value(i) + "]";
        if (child.level != root_level) {
            add_finding(
                Severity::Error, FindingCode::InvalidBlockLevel,
                path + " has level " + decimal_value(child.level) +
                    ", expected " + decimal_value(root_level) +
                    " from dn_nlevels",
                uberblock.image_offset, uberblock.label, uberblock.slot,
                UINT32_MAX, uberblock.txg);
            continue;
        }
        audit_tree(
            child, uberblock.txg, root_level, 0,
            root.endian_big ? ByteOrder::Big : ByteOrder::Little,
            uberblock.image_offset, path);
    }
}

void Auditor::audit_tree(
    const BlockPointer& bp, std::uint64_t parent_phys_birth,
    std::uint8_t expected_level, std::size_t depth,
    ByteOrder expected_order, std::uint64_t image_offset,
    const std::string& path) {
    if (depth > options_.max_tree_depth) {
        add_finding(
            Severity::Error, FindingCode::RecursionLimit,
            path + ": indirect tree exceeds max_tree_depth",
            image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX,
            report_.active_uberblock.has_value()
                ? report_.active_uberblock->txg
                : 0);
        return;
    }
    if (blocks_seen_ >= options_.max_blocks) {
        if (!block_limit_reported_) {
            add_finding(
                Severity::Error, FindingCode::BlockLimitExceeded,
                "MOS tree audit exceeded max_blocks",
                image_offset);
            block_limit_reported_ = true;
        }
        return;
    }
    ++blocks_seen_;

    const std::uint64_t txg =
        report_.active_uberblock.has_value()
            ? report_.active_uberblock->txg
            : 0;
    if (bp.level != expected_level) {
        add_finding(
            Severity::Error, FindingCode::InvalidBlockLevel,
            path + ": level " + decimal_value(bp.level) +
                " does not equal expected level " +
                decimal_value(expected_level),
            image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
        return;
    }
    if (bp.phys_birth > parent_phys_birth || bp.phys_birth > txg) {
        add_finding(
            Severity::Error, FindingCode::TxgOrderViolation,
            path + ": phys_birth " + decimal_value(bp.phys_birth) +
                " exceeds parent/uberblock birth " +
                decimal_value(std::min(parent_phys_birth, txg)),
            image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
        return;
    }
    if (!validate_blkptr(bp, expected_order, image_offset, UINT32_MAX,
                         UINT32_MAX, path)) {
        return;
    }
    if (!reserve_blkptr_ranges(bp, ++range_owner_, image_offset, path)) {
        return;
    }
    const auto block = read_blkptr(bp, image_offset, path);
    if (!block.ok) {
        return;
    }
    if (bp.level == 0U) {
        ++report_.mos.data_blocks;
        return;
    }

    ++report_.mos.indirect_blocks;
    if (bp.comp != kCompressOff) {
        add_finding(
            Severity::Error, FindingCode::UnsupportedCompression,
            path + ": indirect MOS block uses compression " +
                decimal_value(bp.comp) + "; cannot decode child pointers",
            image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
        return;
    }
    if (block.payload.size() < kBlkptrSize ||
        block.payload.size() % kBlkptrSize != 0U) {
        add_finding(
            Severity::Error, FindingCode::InvalidBlockPointer,
            path + ": indirect block size is not a multiple of 128",
            image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
        return;
    }

    const std::size_t pointer_count =
        block.payload.size() / static_cast<std::size_t>(kBlkptrSize);
    const ByteOrder child_order =
        bp.endian_big ? ByteOrder::Big : ByteOrder::Little;
    for (std::size_t i = 0; i < pointer_count; ++i) {
        const std::size_t offset =
            i * static_cast<std::size_t>(kBlkptrSize);
        const BlockPointer child = parse_blkptr(
            block.payload.data() + offset, child_order,
            image_offset + static_cast<std::uint64_t>(offset));
        if (child.hole) {
            continue;
        }
        const std::string child_path =
            path + "[" + decimal_value(i) + "]";
        if (child.level != static_cast<std::uint8_t>(bp.level - 1U)) {
            add_finding(
                Severity::Error, FindingCode::InvalidBlockLevel,
                child_path + ": child level " +
                    decimal_value(child.level) + " does not decrease from "
                    "parent level " + decimal_value(bp.level),
                image_offset, UINT32_MAX, UINT32_MAX, UINT32_MAX, txg);
            continue;
        }
        audit_tree(
            child, bp.phys_birth,
            static_cast<std::uint8_t>(bp.level - 1U), depth + 1U,
            child_order,
            image_offset + static_cast<std::uint64_t>(offset),
            child_path);
    }
}

}  // namespace internal

AuditReport audit(const void* image, std::size_t image_size,
                  const AuditOptions& options) {
    internal::Auditor auditor(
        static_cast<const std::uint8_t*>(image), image_size, options);
    return auditor.run();
}

AuditReport audit_file(const std::string& path,
                       const AuditOptions& options) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        AuditReport report;
        Finding finding;
        finding.severity = Severity::Error;
        finding.code = FindingCode::FileReadError;
        finding.message = "unable to open image file: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    const std::streamoff end = stream.tellg();
    if (end < 0 ||
        static_cast<std::uint64_t>(end) >
            static_cast<std::uint64_t>(
                std::numeric_limits<std::size_t>::max())) {
        AuditReport report;
        Finding finding;
        finding.severity = Severity::Error;
        finding.code = FindingCode::FileReadError;
        finding.message = "unable to determine image file size: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(end));
    stream.seekg(0, std::ios::beg);
    if (!image.empty()) {
        stream.read(reinterpret_cast<char*>(image.data()),
                    static_cast<std::streamsize>(image.size()));
        if (!stream) {
            AuditReport report;
            Finding finding;
            finding.severity = Severity::Error;
            finding.code = FindingCode::FileReadError;
            finding.message = "unable to read image file: " + path;
            report.findings.push_back(std::move(finding));
            return report;
        }
    }
    return audit(image.data(), image.size(), options);
}

}  // namespace vdev_audit
