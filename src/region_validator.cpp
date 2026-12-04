#include "vhdx_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include "vhdx_audit/crc32c.hpp"

namespace vhdx_audit::detail {

namespace {

std::string hex(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

std::uint32_t computeRegionChecksum(const Image& image, std::uint64_t offset) {
    std::vector<std::uint8_t> block(kRegionTableBlockSize);
    const std::uint8_t* source = image.at(offset, kRegionTableBlockSize);
    if (source == nullptr) return 0;
    std::memcpy(block.data(), source, block.size());
    block[kRtChecksum + 0] = 0;
    block[kRtChecksum + 1] = 0;
    block[kRtChecksum + 2] = 0;
    block[kRtChecksum + 3] = 0;
    return crc32c(block.data(), block.size());
}

void checkEntryGeometry(const RegionEntryView& entry, const Image& image,
                        const HeaderView* activeHeader, AuditReport& report) {
    const std::string target = "regionTable[" +
                               std::to_string(entry.tableCopyIndex) + "] entry[" +
                               std::to_string(entry.entryIndex) + "] " +
                               entry.guid.toString();

    if (entry.guid.isZero()) {
        addFinding(report, Code::RegionEntryBadGuid, Severity::Error,
                   "region table entry has a zero GUID", entry.fileOffset, target);
    }

    if (entry.fileOffset % kMiB != 0) {
        addFinding(report, Code::RegionOffsetMisaligned, Severity::Error,
                   "region FileOffset " + hex(entry.fileOffset) +
                       " is not 1 MiB aligned",
                   entry.fileOffset, target);
    }
    if (entry.length == 0 || entry.length % kMiB != 0) {
        addFinding(report, Code::RegionLengthMisaligned, Severity::Error,
                   "region Length " + std::to_string(entry.length) +
                       " must be a non-zero multiple of 1 MiB",
                   entry.fileOffset, target);
    }

    const std::uint64_t length = entry.length;
    if (entry.fileOffset >
        (std::numeric_limits<std::uint64_t>::max)() - length) {
        addFinding(report, Code::RegionOffsetOverflow, Severity::Critical,
                   "region FileOffset " + hex(entry.fileOffset) +
                       " + Length " + std::to_string(length) +
                       " overflows 64 bits",
                   entry.fileOffset, target);
        return;
    }

    const std::uint64_t end = entry.fileOffset + length;
    if (end > image.size()) {
        addFinding(report, Code::RegionOutOfBounds, Severity::Error,
                   "region interval [" + hex(entry.fileOffset) + "," + hex(end) +
                       ") exceeds image size " + std::to_string(image.size()),
                   entry.fileOffset, target);
    }

    if (intervalsOverlap(entry.fileOffset, length, 0, kHeaderSectionSize)) {
        addFinding(report, Code::RegionInvadesHeaderArea, Severity::Error,
                   "region interval intrudes into the first 1 MiB header "
                   "section containing the file identifier, headers and "
                   "region tables",
                   entry.fileOffset, target);
    }

    if (activeHeader != nullptr &&
        intervalsOverlap(entry.fileOffset, length,
                         activeHeader->logOffset, activeHeader->logLength)) {
        addFinding(report, Code::RegionOverlapsLog, Severity::Error,
                   "region interval overlaps the header-described log region [" +
                       hex(activeHeader->logOffset) + ", " +
                       hex(activeHeader->logOffset +
                           static_cast<std::uint64_t>(activeHeader->logLength)) +
                       ")",
                   entry.fileOffset, target);
    }
}

void scanOverlaps(const std::vector<RegionEntryView>& entries,
                  AuditReport& report) {
    std::vector<std::size_t> order;
    order.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) order.push_back(i);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (entries[a].fileOffset != entries[b].fileOffset) {
            return entries[a].fileOffset < entries[b].fileOffset;
        }
        return entries[a].length < entries[b].length;
    });

    for (std::size_t i = 0; i < order.size(); ++i) {
        const RegionEntryView& first = entries[order[i]];
        if (first.length == 0) continue;
        const std::uint64_t firstEnd =
            first.fileOffset + static_cast<std::uint64_t>(first.length);
        for (std::size_t j = i + 1; j < order.size(); ++j) {
            const RegionEntryView& second = entries[order[j]];
            if (second.fileOffset >= firstEnd) break;  // sorted by start
            if (second.length == 0) continue;
            if (!intervalsOverlap(first.fileOffset, first.length,
                                  second.fileOffset, second.length)) {
                continue;
            }
            addFinding(report, Code::RegionOverlap, Severity::Critical,
                       "region overlap: " + first.guid.toString() + " [" +
                           hex(first.fileOffset) + ", " +
                           hex(firstEnd) + ") overlaps " +
                           second.guid.toString() + " [" +
                           hex(second.fileOffset) + ", " +
                           hex(second.fileOffset + second.length) + ")",
                       second.fileOffset,
                       "regionTable[" + std::to_string(first.tableCopyIndex) +
                           "] sorted interval scan");
        }
    }
}

}  // namespace

void validateRegionTables(const Image& image, AuditReport& report) {
    const std::uint64_t offsets[2] = {kRegionTable1Offset, kRegionTable2Offset};
    std::vector<std::vector<RegionEntryView>> parsedEntries(2);

    const HeaderView* activeHeader = nullptr;
    if (report.activeHeader >= 0 &&
        static_cast<std::size_t>(report.activeHeader) < report.headers.size()) {
        activeHeader = &report.headers[static_cast<std::size_t>(report.activeHeader)];
    }

    for (std::size_t copy = 0; copy < 2; ++copy) {
        const std::uint64_t offset = offsets[copy];
        RegionTableView table;
        table.copyIndex = copy;
        table.fileOffset = offset;

        if (!image.hasRange(offset, kRegionTableBlockSize)) {
            table.present = false;
            addFinding(report, Code::FileTruncated, Severity::Critical,
                       "Region Table copy at " + hex(offset) +
                           " is not fully present in the image",
                       offset, "regionTable[" + std::to_string(copy) + "]");
            report.regionTables.push_back(table);
            continue;
        }

        table.present = true;
        const std::uint8_t* sig = image.at(offset + kRtSig, 4);
        table.magicOk = sig != nullptr && std::memcmp(sig, "regi", 4) == 0;
        if (!table.magicOk) {
            addFinding(report, Code::RegionTableMagicBad, Severity::Error,
                       "Region Table signature must be \"regi\" (0x69676572)",
                       offset + kRtSig,
                       "regionTable[" + std::to_string(copy) + "]");
        }

        table.storedChecksum = image.u32(offset + kRtChecksum).value_or(0);
        table.computedChecksum = computeRegionChecksum(image, offset);
        table.checksumOk = table.computedChecksum == table.storedChecksum;
        if (table.magicOk && !table.checksumOk) {
            addFinding(report, Code::RegionTableChecksumMismatch, Severity::Error,
                       "Region Table CRC-32C mismatch: stored 0x" +
                           [](std::uint32_t v) {
                               char b[16];
                               std::snprintf(b, sizeof(b), "%08x", v);
                               return std::string(b);
                           }(table.storedChecksum) +
                           " computed 0x" +
                           [](std::uint32_t v) {
                               char b[16];
                               std::snprintf(b, sizeof(b), "%08x", v);
                               return std::string(b);
                           }(table.computedChecksum),
                       offset + kRtChecksum,
                       "regionTable[" + std::to_string(copy) + "]");
        }

        table.entryCount = image.u32(offset + kRtEntryCount).value_or(0);
        if (table.entryCount > kMaxRegionEntries) {
            addFinding(report, Code::RegionEntryCountTooLarge, Severity::Error,
                       "Region Table EntryCount " +
                           std::to_string(table.entryCount) +
                           " exceeds the maximum of " +
                           std::to_string(kMaxRegionEntries),
                       offset + kRtEntryCount,
                       "regionTable[" + std::to_string(copy) + "]");
        }

        const std::uint32_t physicalCapacity =
            (kRegionTableBlockSize - kRtEntries) / kRegionEntrySize;  // 2048
        const std::uint32_t parseCount =
            std::min(table.entryCount, physicalCapacity);

        std::vector<RegionEntryView>& entries = parsedEntries[copy];
        for (std::uint32_t i = 0; i < parseCount; ++i) {
            const std::uint64_t entryOffset =
                offset + kRtEntries +
                static_cast<std::uint64_t>(i) * kRegionEntrySize;
            if (!image.hasRange(entryOffset, kRegionEntrySize)) break;

            RegionEntryView entry;
            entry.tableCopyIndex = copy;
            entry.entryIndex = i;
            entry.guid = image.guidAt(entryOffset + kReGuid);
            entry.fileOffset = image.u64(entryOffset + kReFileOffset).value_or(0);
            entry.length = image.u32(entryOffset + kReLength).value_or(0);
            entry.required = image.u32(entryOffset + kReRequired).value_or(0);

            bool duplicate = false;
            for (const RegionEntryView& previous : entries) {
                if (previous.guid == entry.guid && !entry.guid.isZero()) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) {
                addFinding(report, Code::RegionDuplicateGuid, Severity::Error,
                           "region GUID " + entry.guid.toString() +
                               " appears more than once in the table",
                           entry.fileOffset,
                           "regionTable[" + std::to_string(copy) +
                               "] entry[" + std::to_string(i) + "]");
            }

            checkEntryGeometry(entry, image, activeHeader, report);
            entries.push_back(entry);
        }

        scanOverlaps(entries, report);
        report.regionTables.push_back(table);
    }

    int active = -1;
    for (std::size_t copy = 0; copy < report.regionTables.size(); ++copy) {
        const RegionTableView& table = report.regionTables[copy];
        if (table.present && table.magicOk && table.checksumOk) {
            active = static_cast<int>(copy);
            break;  // prefer the first valid copy at 0x30000
        }
    }
    report.activeRegionTable = active;

    if (active < 0) {
        addFinding(report, Code::RegionTableNoValid, Severity::Critical,
                   "neither Region Table copy has a valid \"regi\" signature "
                   "and CRC-32C; Metadata and BAT cannot be located",
                   kRegionTable1Offset, "regionTables");
        return;
    }

    report.regions = parsedEntries[static_cast<std::size_t>(active)];

    bool hasBat = false;
    bool hasMetadata = false;
    for (const RegionEntryView& region : report.regions) {
        if (region.guid == guidBatRegion()) hasBat = true;
        if (region.guid == guidMetadataRegion()) hasMetadata = true;
    }
    if (!hasBat) {
        addFinding(report, Code::RegionMissingBat, Severity::Critical,
                   "active Region Table does not contain the BAT region GUID " +
                       guidBatRegion().toString(),
                   report.regionTables[static_cast<std::size_t>(active)].fileOffset,
                   "regionTable[" + std::to_string(active) + "]");
    }
    if (!hasMetadata) {
        addFinding(report, Code::RegionMissingMetadata, Severity::Critical,
                   "active Region Table does not contain the Metadata region "
                   "GUID " + guidMetadataRegion().toString(),
                   report.regionTables[static_cast<std::size_t>(active)].fileOffset,
                   "regionTable[" + std::to_string(active) + "]");
    }
}

}  // namespace vhdx_audit::detail
