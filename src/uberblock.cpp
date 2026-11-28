#include "zfsv/uberblock.h"

#include <cstdio>

#include "zfsv/eck.h"

namespace zfsv {

std::array<uint64_t, 4> vdev_label_offsets(uint64_t image_size) {
    return {0ULL, kLabelSize, image_size - 2 * kLabelSize,
            image_size - kLabelSize};
}

uint64_t uberblock_slot_stride(uint32_t ashift) {
    const uint64_t sector = 1ULL << (ashift < 31 ? ashift : 31);
    return sector > kUberblockSize ? sector : kUberblockSize;
}

UberblockParseResult parse_uberblock(const uint8_t* block,
                                     uint64_t phys_offset,
                                     UberblockInfo& out) {
    if (read_le64(block) != kUberblockMagic) {
        return UberblockParseResult::kBadMagic;
    }
    const uint8_t* eck = block + (kUberblockSize - kEckSize);
    if (read_le64(eck) != kEckMagic) {
        return UberblockParseResult::kBadEckMagic;
    }
    if (!verify_eck_tail(block, kUberblockSize, phys_offset)) {
        return UberblockParseResult::kBadChecksum;
    }
    out.version = read_le64(block + 8);
    out.txg = read_le64(block + 16);
    out.guid_sum = read_le64(block + 24);
    out.timestamp = read_le64(block + 32);
    for (size_t i = 0; i < kBlkptrSize; ++i) {
        out.rootbp[i] = block[40 + i];
    }
    out.software_version = read_le64(block + 168);
    out.phys_offset = phys_offset;
    return UberblockParseResult::kOk;
}

UberblockScanResult scan_uberblocks(const IImage& img, uint32_t ashift,
                                    std::vector<Finding>& findings) {
    UberblockScanResult result;
    const uint64_t stride = uberblock_slot_stride(ashift);
    const uint32_t slots =
        static_cast<uint32_t>(kUberblockArraySize / stride);
    const auto labels = vdev_label_offsets(img.size());

    uint8_t buf[kUberblockSize];
    for (size_t li = 0; li < labels.size(); ++li) {
        for (uint32_t slot = 0; slot < slots; ++slot) {
            const uint64_t off = labels[li] + kUberblockArrayOffset +
                                 static_cast<uint64_t>(slot) * stride;
            ++result.stats.slots_examined;
            if (!img.read_at(off, buf, sizeof(buf))) {
                continue;
            }
            if (read_le64(buf) != kUberblockMagic) {
                continue;
            }
            ++result.stats.magic_found;
            UberblockInfo ub;
            const UberblockParseResult r = parse_uberblock(buf, off, ub);
            if (r != UberblockParseResult::kOk) {
                ++result.stats.checksum_rejected;
                char msg[160];
                std::snprintf(msg, sizeof(msg),
                              "uberblock rejected (label %zu, slot %u, "
                              "txg candidate: %s): possible forgery",
                              li, slot,
                              r == UberblockParseResult::kBadEckMagic
                                  ? "bad eck magic"
                                  : "checksum mismatch");
                findings.push_back(
                    {Severity::kWarning, Status::BadChecksum, off, msg});
                continue;
            }
            ub.label_index = static_cast<uint32_t>(li);
            ub.slot = slot;
            ++result.stats.valid;
            result.valid.push_back(ub);
        }
    }
    return result;
}

Status select_active_uberblock(const std::vector<UberblockInfo>& valid,
                               UberblockInfo& active, std::string& message) {
    if (valid.empty()) {
        message = "no cryptographically valid uberblock found";
        return Status::NoValidUberblock;
    }
    uint64_t max_txg = 0;
    for (const UberblockInfo& ub : valid) {
        if (ub.txg > max_txg) {
            max_txg = ub.txg;
        }
    }
    const UberblockInfo* first = nullptr;
    for (const UberblockInfo& ub : valid) {
        if (ub.txg != max_txg) {
            continue;
        }
        if (first == nullptr) {
            first = &ub;
            continue;
        }
        if (ub.rootbp != first->rootbp) {
            char msg[192];
            std::snprintf(msg, sizeof(msg),
                          "conflicting root block pointers for txg %llu: "
                          "label %u slot %u vs label %u slot %u "
                          "(label split/tamper detected)",
                          static_cast<unsigned long long>(max_txg),
                          first->label_index, first->slot, ub.label_index,
                          ub.slot);
            message = msg;
            return Status::UberblockConflict;
        }
    }
    active = *first;
    return Status::Ok;
}

} // namespace zfsv
