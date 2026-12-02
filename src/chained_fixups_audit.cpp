// Implementation of gsb::chained_audit. See the public header for the contract.

#include "gsb/chained_fixups_audit.hpp"

#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace gsb::chained_audit {

namespace {

constexpr uint64_t kMask11 = (1ULL << 11) - 1;
constexpr uint64_t kMask12 = (1ULL << 12) - 1;
constexpr uint64_t kMask16 = (1ULL << 16) - 1;
constexpr uint64_t kMask19 = (1ULL << 19) - 1;
constexpr uint64_t kMask24 = (1ULL << 24) - 1;
constexpr uint64_t kMask36 = (1ULL << 36) - 1;
constexpr uint64_t kMask43 = (1ULL << 43) - 1;

uint16_t leU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t leU32(const uint8_t* p) {
    return static_cast<uint32_t>(leU16(p)) |
           (static_cast<uint32_t>(leU16(p + 2)) << 16);
}

uint64_t leU64(const uint8_t* p) {
    return static_cast<uint64_t>(leU32(p)) |
           (static_cast<uint64_t>(leU32(p + 4)) << 32);
}

uint32_t beU32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t beU64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) value = (value << 8) | p[i];
    return value;
}

bool checkedAdd(uint64_t a, uint64_t b, uint64_t& result) {
    if (a > UINT64_MAX - b) return false;
    result = a + b;
    return true;
}

std::string hex64(uint64_t value) {
    std::ostringstream oss;
    oss << "0x" << std::hex << value;
    return oss.str();
}

Issue makeIssue(IssueCode code, IssueSeverity severity, std::string message,
                 uint64_t fileOffset = 0, uint32_t segmentIndex = UINT32_MAX,
                 const std::string& segmentName = {}, uint32_t pageIndex = UINT32_MAX,
                 uint64_t slotFileOffset = 0, uint64_t slotVmAddress = 0,
                 uint64_t detail = 0) {
    Issue issue;
    issue.code = code;
    issue.severity = severity;
    issue.message = std::move(message);
    issue.fileOffset = fileOffset;
    issue.segmentIndex = segmentIndex;
    issue.segmentName = segmentName;
    issue.pageIndex = pageIndex;
    issue.slotFileOffset = slotFileOffset;
    issue.slotVmAddress = slotVmAddress;
    issue.detail = detail;
    return issue;
}

ChainEntryInfo decodeChainWord(uint64_t raw, PtrFormatFamily family) {
    ChainEntryInfo entry;
    entry.raw = raw;

    if (family == PtrFormatFamily::kPtr64Vm ||
        family == PtrFormatFamily::kPtr64Offset) {
        entry.bind = ((raw >> 63) & 1ULL) != 0;
        entry.next = static_cast<uint32_t>((raw >> 51) & kMask12);
        entry.strideBytes = 4;
        if (entry.bind) {
            entry.ordinal = raw & kMask24;
            entry.addend = static_cast<int64_t>((raw >> 24) & 0xFFULL);
        } else {
            entry.targetEncoded = (raw & kMask36) | (((raw >> 36) & 0xFFULL) << 36);
            entry.high8 = static_cast<uint8_t>((raw >> 36) & 0xFFULL);
        }
        return entry;
    }

    // ARM64E family (including the 24-bit-bind userland variant).
    entry.auth = ((raw >> 63) & 1ULL) != 0;
    entry.bind = ((raw >> 62) & 1ULL) != 0;
    entry.next = static_cast<uint32_t>((raw >> 51) & kMask11);
    entry.strideBytes = 8;
    if (entry.bind) {
        entry.ordinal = (family == PtrFormatFamily::kArm64eUserland24)
                            ? (raw & kMask24)
                            : (raw & kMask16);
        if (!entry.auth) {
            // dyld_chained_ptr_arm64e_bind / bind24: 19-bit signed addend.
            uint64_t addendBits = (raw >> 32) & kMask19;
            if (addendBits & (1ULL << 18)) addendBits |= ~kMask19; // sign extend
            entry.addend = static_cast<int64_t>(addendBits);
        } else {
            // dyld_chained_ptr_arm64e_auth_bind / auth_bind24 reuse the
            // addend bits for PAC diversity / addrDiv / key.
            entry.diversity = static_cast<uint16_t>((raw >> 32) & 0xFFFFULL);
            entry.addressDiversified = ((raw >> 48) & 1ULL) != 0;
            entry.key = static_cast<uint8_t>((raw >> 49) & 0x3ULL);
        }
    } else {
        if (entry.auth) {
            // dyld_chained_ptr_arm64e_auth_rebase: target is a 32-bit
            // runtime offset relative to the Mach-O image base; the upper
            // bits carry diversity / addrDiv / key.
            entry.targetEncoded = raw & 0xFFFFFFFFULL;
            entry.diversity = static_cast<uint16_t>((raw >> 32) & 0xFFFFULL);
            entry.addressDiversified = ((raw >> 48) & 1ULL) != 0;
            entry.key = static_cast<uint8_t>((raw >> 49) & 0x3ULL);
        } else {
            // dyld_chained_ptr_arm64e_rebase: 43-bit target + 8-bit high8
            // reconstruct the full unslid VM address.
            entry.targetEncoded =
                (raw & kMask43) | (((raw >> 43) & 0xFFULL) << 43);
            entry.high8 = static_cast<uint8_t>((raw >> 43) & 0xFFULL);
        }
    }
    return entry;
}

bool targetInMappedSegments(uint64_t address, const std::vector<SegmentInfo>& segments) {
    for (const SegmentInfo& seg : segments) {
        // __PAGEZERO is the unmapped null-page placeholder, not a real target.
        if (seg.name == "__PAGEZERO") continue;
        if (address >= seg.vmAddr && address < seg.vmAddr + seg.vmSize) return true;
    }
    return false;
}

// Walk one chain starting at firstSlotFile. Every safety violation is recorded
// on the report; geometry violations terminate that chain, semantic violations
// (bad ordinal / target) are collected and the walk continues.
void walkChain(AuditReport& report, const AuditOptions& options,
               const uint8_t* data, size_t size, uint64_t imageBase,
               const SegmentInfo& seg, uint32_t segmentIndex, uint32_t pageIndex,
               uint32_t pageSize, const PointerFormatInfo& format,
               uint16_t pageStartRaw, bool multiStart, uint64_t pageFileOffset,
               uint64_t firstSlotFile, uint64_t firstSlotVm) {
    ChainPageResult page;
    page.segmentIndex = segmentIndex;
    page.segmentName = seg.name;
    page.pageIndex = pageIndex;
    page.pageSize = pageSize;
    page.pointerFormatRaw = format.raw;
    page.family = format.family;
    page.pageStartRaw = pageStartRaw;
    page.multiStart = multiStart;
    page.pageFileOffset = pageFileOffset;
    page.firstSlotFileOffset = firstSlotFile;
    page.firstSlotVmAddress = firstSlotVm;

    // The loader writes the resolved pointer into the chain slot itself. A
    // chain whose slots live in the read-only __TEXT code segment is an
    // illegal write primitive.
    if (seg.name == "__TEXT") {
        report.issues.push_back(makeIssue(
            IssueCode::kFixupSlotInTextSegment, IssueSeverity::kError,
            "chained fixup chain slot lies in read-only __TEXT segment; the "
            "loader would write a relocated pointer into executable code",
            firstSlotFile, segmentIndex, seg.name, pageIndex,
            firstSlotFile, firstSlotVm, firstSlotVm));
    } else if ((seg.initProt & 0x2u) == 0) { // VM_PROT_WRITE
        report.issues.push_back(makeIssue(
            IssueCode::kFixupSlotInReadOnlySegment, IssueSeverity::kWarning,
            "chained fixup chain slot lies in a segment without write "
            "permission in its initial protection",
            firstSlotFile, segmentIndex, seg.name, pageIndex,
            firstSlotFile, firstSlotVm, seg.initProt));
    }

    std::unordered_set<uint64_t> visited;
    visited.reserve(512);

    uint64_t currentFile = firstSlotFile;
    uint64_t currentVm = firstSlotVm;
    uint32_t decoded = 0;
    bool limitHit = false;

    for (uint64_t step = 0; step < options.maxChainStepsPerPage; ++step) {
        if (visited.find(currentFile) != visited.end()) {
            report.issues.push_back(makeIssue(
                IssueCode::kChainLoopDetected, IssueSeverity::kError,
                "chain walk revisits a slot (cycle / repeated access)",
                currentFile, segmentIndex, seg.name, pageIndex,
                currentFile, currentVm, currentFile));
            break;
        }
        if (currentFile > size || size - currentFile < 8) {
            report.issues.push_back(makeIssue(
                IssueCode::kChainEntryOutOfFile, IssueSeverity::kError,
                "chain 64-bit entry extends past end of file",
                currentFile, segmentIndex, seg.name, pageIndex,
                currentFile, currentVm, size));
            break;
        }

        ChainEntryInfo entry = decodeChainWord(leU64(data + currentFile), format.family);
        entry.fileOffset = currentFile;
        entry.vmAddress = currentVm;
        entry.strideBytes = format.strideBytes;
        ++decoded;

        if (entry.bind) {
            if (entry.ordinal >= report.fixups.importsCount) {
                report.issues.push_back(makeIssue(
                    IssueCode::kBindOrdinalOutOfRange, IssueSeverity::kError,
                    "bind entry ordinal exceeds imports_count",
                    currentFile, segmentIndex, seg.name, pageIndex,
                    currentFile, currentVm, entry.ordinal));
            }
        } else {
            uint64_t resolvedTarget = entry.targetEncoded;
            const bool imageRelativeOffset =
                format.family == PtrFormatFamily::kPtr64Offset ||
                format.family == PtrFormatFamily::kArm64eUserland24 ||
                (format.family == PtrFormatFamily::kArm64e && entry.auth);
            if (imageRelativeOffset) {
                resolvedTarget = imageBase + entry.targetEncoded;
            }
            entry.targetVmAddress = resolvedTarget;
            entry.targetInMappedSegment =
                targetInMappedSegments(resolvedTarget, report.segments);
            if (!entry.targetInMappedSegment) {
                report.issues.push_back(makeIssue(
                    IssueCode::kRebaseTargetOutsideSegments, IssueSeverity::kError,
                    "rebase target is not inside any mapped segment VM range",
                    currentFile, segmentIndex, seg.name, pageIndex,
                    currentFile, currentVm, resolvedTarget));
            }
        }

        if (entry.next == 0) {
            page.terminatedByNextZero = true;
            if (options.collectEntries) page.entries.push_back(entry);
            break;
        }

        uint64_t delta = static_cast<uint64_t>(entry.next) * format.strideBytes;
        uint64_t nextFile = currentFile + delta;
        uint64_t nextVm = currentVm + delta;
        entry.nextFileOffset = nextFile;
        if (options.collectEntries) page.entries.push_back(entry);

        uint64_t pageEnd = page.pageFileOffset + page.pageSize;
        if (nextFile < page.pageFileOffset || nextFile >= pageEnd) {
            report.issues.push_back(makeIssue(
                IssueCode::kNextStepLeavesPage, IssueSeverity::kError,
                "next stride steps outside the current page boundary",
                currentFile, segmentIndex, seg.name, pageIndex,
                currentFile, currentVm, nextFile));
            break;
        }
        if (seg.fileSize != 0) {
            uint64_t segmentEnd = seg.fileOff + seg.fileSize;
            if (nextFile < seg.fileOff || nextFile >= segmentEnd) {
                report.issues.push_back(makeIssue(
                    IssueCode::kNextStepLeavesSegmentFile, IssueSeverity::kError,
                    "next stride steps outside the segment file interval",
                    currentFile, segmentIndex, seg.name, pageIndex,
                    currentFile, currentVm, nextFile));
                break;
            }
        }
        if (nextFile <= currentFile) {
            report.issues.push_back(makeIssue(
                IssueCode::kBackwardOrZeroStep, IssueSeverity::kError,
                "next stride does not advance forward (backward/zero repeat)",
                currentFile, segmentIndex, seg.name, pageIndex,
                currentFile, currentVm, nextFile));
            break;
        }
        if (visited.find(nextFile) != visited.end()) {
            report.issues.push_back(makeIssue(
                IssueCode::kChainLoopDetected, IssueSeverity::kError,
                "next stride lands on an already visited slot",
                currentFile, segmentIndex, seg.name, pageIndex,
                currentFile, currentVm, nextFile));
            break;
        }

        visited.insert(currentFile);
        currentFile = nextFile;
        currentVm = nextVm;
    }

    if (decoded >= options.maxChainStepsPerPage) limitHit = true;
    if (limitHit) {
        report.issues.push_back(makeIssue(
            IssueCode::kChainStepLimitExceeded, IssueSeverity::kError,
            "chain exceeded the per-page step budget (possible infinite chain)",
            currentFile, segmentIndex, seg.name, pageIndex,
            currentFile, currentVm, options.maxChainStepsPerPage));
    }

    page.entriesDecoded = decoded;
    report.totalChainEntries += decoded;
    report.chains.push_back(std::move(page));
    ++report.pagesWalked;
}

void auditThinImage(const uint8_t* data, size_t size, const AuditOptions& options,
                    AuditReport& report) {
    auto add = [&](IssueCode code, IssueSeverity severity, std::string message,
                   uint64_t fileOffset = 0) {
        report.issues.push_back(makeIssue(code, severity, std::move(message), fileOffset));
    };

    if (data == nullptr || size < 32) {
        add(IssueCode::kFileTooSmall, IssueSeverity::kError,
            "input is smaller than the 32-byte mach_header_64");
        return;
    }

    const uint32_t leMagic = leU32(data);
    const uint32_t beMagic = beU32(data);
    if (beMagic == kFatMagicBE || beMagic == kFatMagic64BE ||
        leMagic == 0xbebafecaU || leMagic == 0xbfbebafeU) {
        add(IssueCode::kFatBinaryUseAuditFile, IssueSeverity::kError,
            "fat/universal Mach-O passed to the thin-image auditor; use "
            "gsb::chained_audit::auditMachOFile to audit every slice");
        return;
    }
    if (leMagic == kMachOMagic64Swap) {
        add(IssueCode::kBigEndianUnsupported, IssueSeverity::kError,
            "big-endian 64-bit Mach-O is not supported (this auditor targets "
            "little-endian 64-bit slices)");
        return;
    }
    if (leMagic != kMachOMagic64) {
        add(IssueCode::kBadMachOMagic, IssueSeverity::kError,
            "unexpected Mach-O magic " + hex64(leMagic));
        return;
    }

    report.validThinMachO64 = true;
    report.cputype = leU32(data + 4);
    report.cpusubtype = leU32(data + 8);
    report.filetype = leU32(data + 12);
    report.ncmds = leU32(data + 16);
    const uint32_t sizeofcmds = leU32(data + 20);
    (void)sizeofcmds;

    // --- Load commands -----------------------------------------------------
    size_t cmdOffset = 32;
    for (uint32_t cmdIndex = 0; cmdIndex < report.ncmds; ++cmdIndex) {
        if (cmdOffset + 8 > size) {
            add(IssueCode::kLoadCommandsTruncated, IssueSeverity::kError,
                "load command header extends past end of file", cmdOffset);
            break;
        }
        const uint32_t cmd = leU32(data + cmdOffset);
        const uint32_t cmdSize = leU32(data + cmdOffset + 4);
        if (cmdSize < 8 || cmdOffset + cmdSize > size) {
            add(IssueCode::kLoadCommandOverflow, IssueSeverity::kError,
                "load command at offset " + hex64(cmdOffset) +
                    " has invalid cmdsize " + std::to_string(cmdSize),
                cmdOffset);
            break;
        }

        if (cmd == kLoadSegment64) {
            if (cmdSize < 72 || cmdOffset + 72 > size) {
                add(IssueCode::kSegmentCommandTruncated, IssueSeverity::kError,
                    "LC_SEGMENT_64 command is truncated", cmdOffset);
            } else {
                SegmentInfo seg;
                seg.name = std::string(reinterpret_cast<const char*>(data + cmdOffset + 8),
                                       strnlen(reinterpret_cast<const char*>(data + cmdOffset + 8), 16));
                seg.vmAddr = leU64(data + cmdOffset + 24);
                seg.vmSize = leU64(data + cmdOffset + 32);
                seg.fileOff = leU64(data + cmdOffset + 40);
                seg.fileSize = leU64(data + cmdOffset + 48);
                seg.maxProt = leU32(data + cmdOffset + 56);
                seg.initProt = leU32(data + cmdOffset + 60);
                seg.nsects = leU32(data + cmdOffset + 64);

                uint64_t fileEnd = 0;
                if (!checkedAdd(seg.fileOff, seg.fileSize, fileEnd) || fileEnd > size) {
                    report.issues.push_back(makeIssue(
                        IssueCode::kSegmentFileRangeOutOfBounds,
                        IssueSeverity::kError,
                        "segment '" + seg.name + "' file range " +
                            hex64(seg.fileOff) + "+" + hex64(seg.fileSize) +
                            " exceeds file size " + hex64(size),
                        cmdOffset, static_cast<uint32_t>(report.segments.size()),
                        seg.name));
                }
                report.segments.push_back(std::move(seg));
            }
        } else if (cmd == kLoadDyldChainedFixups) {
            if (cmdSize < 16 || cmdOffset + 16 > size) {
                add(IssueCode::kLoadCommandOverflow, IssueSeverity::kError,
                    "LC_DYLD_CHAINED_FIXUPS command is truncated", cmdOffset);
            } else if (!report.hasChainedFixups) {
                report.hasChainedFixups = true;
                report.fixups.dataOffset = leU32(data + cmdOffset + 8);
                report.fixups.dataSize = leU32(data + cmdOffset + 12);
            }
        }

        cmdOffset += cmdSize;
    }

    if (!report.hasChainedFixups) {
        add(IssueCode::kFixupsCommandMissing, IssueSeverity::kInfo,
            "no LC_DYLD_CHAINED_FIXUPS load command present; nothing to audit");
        return;
    }

    uint64_t imageBase = 0;
    for (const SegmentInfo& seg : report.segments) {
        if (seg.name == "__TEXT") {
            imageBase = seg.vmAddr;
            break;
        }
    }

    // --- Chain-data blob window --------------------------------------------
    const uint64_t blobStart = report.fixups.dataOffset;
    const uint64_t blobSize = report.fixups.dataSize;
    if (blobStart > size || blobSize > static_cast<uint64_t>(size) - blobStart) {
        add(IssueCode::kFixupsBlobOutOfFile, IssueSeverity::kError,
            "LC_DYLD_CHAINED_FIXUPS payload window " + hex64(blobStart) + "+" +
                hex64(blobSize) + " is outside the file of size " + hex64(size),
            blobStart);
        return;
    }
    const uint8_t* blob = data + blobStart;

    if (blobSize < 28) {
        add(IssueCode::kFixupsHeaderTruncated, IssueSeverity::kError,
            "dyld_chained_fixups_header needs 28 bytes, blob has " +
                std::to_string(blobSize),
            blobStart);
        return;
    }

    report.fixups.fixupsVersion = leU32(blob + 0);
    report.fixups.startsOffset = leU32(blob + 4);
    report.fixups.importsOffset = leU32(blob + 8);
    report.fixups.symbolsOffset = leU32(blob + 12);
    report.fixups.importsCount = leU32(blob + 16);
    report.fixups.importsFormat = leU32(blob + 20);
    report.fixups.symbolsFormat = leU32(blob + 24);

    if (report.fixups.fixupsVersion != 0) {
        add(IssueCode::kFixupsVersionUnsupported, IssueSeverity::kError,
            "unsupported dyld_chained_fixups_header.fixups_version " +
                std::to_string(report.fixups.fixupsVersion) + " (expected 0)",
            blobStart);
    }

    const uint32_t importFormat = report.fixups.importsFormat;
    uint32_t importEntrySize = 0;
    if (importFormat == kImportFormatDefault) importEntrySize = 4;
    else if (importFormat == kImportFormatAddend) importEntrySize = 8;
    else if (importFormat == kImportFormatAddend64) importEntrySize = 16;
    else {
        add(IssueCode::kImportsFormatUnsupported, IssueSeverity::kError,
            "unsupported imports_format " + std::to_string(importFormat) +
                " (supported: 1 DYLD_CHAINED_IMPORT, 2 ADDEND, 3 ADDEND64)",
            blobStart + report.fixups.importsOffset);
    }

    if (report.fixups.symbolsFormat != kSymbolsFormatUncompressed) {
        add(IssueCode::kSymbolsFormatCompressed, IssueSeverity::kError,
            "symbols_format " + std::to_string(report.fixups.symbolsFormat) +
                " (zlib) cannot be decoded by the zero-dependency auditor; "
                "symbol-string validation skipped",
            blobStart + report.fixups.symbolsOffset);
    }

    // --- Internal offset / import-table length validation -----------------
    auto regionFits = [&](uint64_t relativeOffset, uint64_t length) -> bool {
        uint64_t end = 0;
        return checkedAdd(relativeOffset, length, end) && end <= blobSize;
    };

    if (report.fixups.startsOffset > blobSize) {
        add(IssueCode::kInternalOffsetOutOfBlob, IssueSeverity::kError,
            "starts_offset " + std::to_string(report.fixups.startsOffset) +
                " outside chain blob of size " + std::to_string(blobSize),
            blobStart + report.fixups.startsOffset);
    }
    if (report.fixups.symbolsOffset > blobSize) {
        add(IssueCode::kInternalOffsetOutOfBlob, IssueSeverity::kError,
            "symbols_offset " + std::to_string(report.fixups.symbolsOffset) +
                " outside chain blob of size " + std::to_string(blobSize),
            blobStart + report.fixups.symbolsOffset);
    }

    bool importsTableFits = false;
    if (importEntrySize != 0) {
        const uint64_t tableBytes =
            static_cast<uint64_t>(report.fixups.importsCount) * importEntrySize;
        uint64_t importsEnd = 0;
        checkedAdd(report.fixups.importsOffset, tableBytes, importsEnd);

        if (tableBytes > UINT32_MAX || importsEnd > UINT32_MAX) {
            report.issues.push_back(makeIssue(
                IssueCode::kOffsetOverflow32, IssueSeverity::kError,
                "import table total length " + hex64(tableBytes) +
                    " overflows 32-bit offset arithmetic",
                blobStart + report.fixups.importsOffset, UINT32_MAX, {},
                UINT32_MAX, 0, 0, tableBytes));
        }
        if (report.fixups.importsOffset > blobSize) {
            add(IssueCode::kInternalOffsetOutOfBlob, IssueSeverity::kError,
                "imports_offset " + std::to_string(report.fixups.importsOffset) +
                    " outside chain blob of size " + std::to_string(blobSize),
                blobStart + report.fixups.importsOffset);
        } else if (!regionFits(report.fixups.importsOffset, tableBytes)) {
            add(IssueCode::kImportTableTruncated, IssueSeverity::kError,
                "import table [" + std::to_string(report.fixups.importsOffset) +
                    ".." + std::to_string(importsEnd) + ") exceeds chain blob "
                    "size " + std::to_string(blobSize),
                blobStart + report.fixups.importsOffset);
        } else {
            importsTableFits = true;
        }
    }

    // --- Import table ------------------------------------------------------
    if (importsTableFits) {
        const bool symbolsReadable =
            report.fixups.symbolsFormat == kSymbolsFormatUncompressed &&
            report.fixups.symbolsOffset <= blobSize;

        for (uint32_t i = 0; i < report.fixups.importsCount; ++i) {
            const uint64_t entryRel =
                report.fixups.importsOffset + static_cast<uint64_t>(i) * importEntrySize;
            const uint8_t* entry = blob + entryRel;

            ImportInfo imp;
            imp.index = i;
            imp.entrySize = importEntrySize;

            if (importFormat == kImportFormatAddend64) {
                const uint64_t word0 = leU64(entry);
                imp.libOrdinal = static_cast<uint32_t>(word0 & 0xFFFFULL);
                imp.weakImport = ((word0 >> 16) & 1ULL) != 0;
                imp.nameOffset = static_cast<uint32_t>(word0 >> 32);
                imp.hasAddend = true;
                imp.addend = static_cast<int64_t>(leU64(entry + 8));
            } else {
                const uint32_t word0 = leU32(entry);
                imp.libOrdinal = word0 & 0xFFu;
                imp.weakImport = ((word0 >> 8) & 1u) != 0;
                imp.nameOffset = (word0 >> 9) & 0x7FFFFFu;
                if (importFormat == kImportFormatAddend) {
                    imp.hasAddend = true;
                    imp.addend = static_cast<int32_t>(leU32(entry + 4));
                }
            }

            if (symbolsReadable) {
                const uint64_t nameRel =
                    static_cast<uint64_t>(report.fixups.symbolsOffset) + imp.nameOffset;
                if (nameRel >= blobSize) {
                    report.issues.push_back(makeIssue(
                        IssueCode::kImportNameOffsetOutOfRange, IssueSeverity::kError,
                        "import[" + std::to_string(i) + "] name_offset " +
                            std::to_string(imp.nameOffset) +
                            " points outside the symbol pool",
                        blobStart + nameRel, UINT32_MAX, {}, UINT32_MAX,
                        blobStart + entryRel, 0, imp.nameOffset));
                } else {
                    const uint8_t* namePtr = blob + nameRel;
                    const uint8_t* blobEnd = blob + blobSize;
                    const uint8_t* nul = namePtr;
                    while (nul < blobEnd && *nul != 0) ++nul;
                    if (nul == blobEnd) {
                        report.issues.push_back(makeIssue(
                            IssueCode::kImportNameTruncated, IssueSeverity::kError,
                            "import[" + std::to_string(i) + "] symbol string at "
                                "name_offset " + std::to_string(imp.nameOffset) +
                                " is not NUL-terminated within the chain blob",
                            blobStart + nameRel, UINT32_MAX, {}, UINT32_MAX,
                            blobStart + entryRel, 0, imp.nameOffset));
                    } else {
                        imp.name.assign(reinterpret_cast<const char*>(namePtr),
                                       static_cast<size_t>(nul - namePtr));
                    }
                }
            }

            report.imports.push_back(std::move(imp));
        }
    }

    // --- dyld_chained_starts_in_image -------------------------------------
    const uint64_t startsImageRel = report.fixups.startsOffset;
    if (startsImageRel + 4 > blobSize) {
        add(IssueCode::kStartsImageTruncated, IssueSeverity::kError,
            "dyld_chained_starts_in_image seg_count is truncated",
            blobStart + startsImageRel);
        return;
    }
    const uint32_t segCount = leU32(blob + startsImageRel);

    for (uint32_t segIndex = 0; segIndex < segCount; ++segIndex) {
        const uint64_t infoPosRel = startsImageRel + 4 + static_cast<uint64_t>(segIndex) * 4;
        if (infoPosRel + 4 > blobSize) {
            add(IssueCode::kStartsImageTruncated, IssueSeverity::kError,
                "seg_info_offset[" + std::to_string(segIndex) + "] array is truncated",
                blobStart + infoPosRel);
            break;
        }
        const uint32_t segInfoRel = leU32(blob + infoPosRel);
        if (segInfoRel == 0) continue; // Segment has no chained starts.

        const uint64_t startsSegRel = startsImageRel + segInfoRel;
        if (startsSegRel + 22 > blobSize) {
            add(IssueCode::kStartsSegmentTruncated, IssueSeverity::kError,
                "dyld_chained_starts_in_segment[" + std::to_string(segIndex) +
                    "] fixed header is truncated",
                blobStart + startsSegRel);
            continue;
        }

        const uint32_t startsSize = leU32(blob + startsSegRel);
        const uint32_t pageSize = leU16(blob + startsSegRel + 4);
        const uint16_t pointerFormatRaw = leU16(blob + startsSegRel + 6);
        const uint64_t segmentOffsetField = leU64(blob + startsSegRel + 8);
        const uint32_t maxValidPointer = leU32(blob + startsSegRel + 16);
        const uint16_t pageCount = leU16(blob + startsSegRel + 20);
        (void)startsSize;
        (void)segmentOffsetField;
        (void)maxValidPointer;

        const uint64_t pageArrayRel = startsSegRel + 22;
        const uint64_t pageArrayBytes = static_cast<uint64_t>(pageCount) * 2;
        if (pageArrayRel + pageArrayBytes > blobSize) {
            add(IssueCode::kStartsSegmentTruncated, IssueSeverity::kError,
                "page_start array for segment " + std::to_string(segIndex) +
                    " is truncated",
                blobStart + pageArrayRel);
            continue;
        }

        if (pageSize != kPageSize4K && pageSize != kPageSize16K) {
            report.issues.push_back(makeIssue(
                IssueCode::kBadPageSize, IssueSeverity::kError,
                "unsupported page_size " + std::to_string(pageSize) +
                    " (expected 4096 or 16384)",
                blobStart + startsSegRel + 4, segIndex));
            continue;
        }

        PointerFormatInfo format =
            resolvePointerFormat(pointerFormatRaw, static_cast<int32_t>(report.cputype));
        if (options.acceptClassicNumbering == false) {
            switch (pointerFormatRaw) {
                case 1: case 2: case 6: case 12: break;
                default: format.family = PtrFormatFamily::kUnknown; break;
            }
        }
        if (format.family == PtrFormatFamily::kUnknown) {
            report.issues.push_back(makeIssue(
                IssueCode::kUnsupportedPointerFormat, IssueSeverity::kError,
                "unsupported pointer_format " + std::to_string(pointerFormatRaw) +
                    " (supported: DYLD_CHAINED_PTR_64 / _64_OFFSET / _ARM64E)",
                blobStart + startsSegRel + 6, segIndex));
            continue;
        }

        if (segIndex >= report.segments.size()) {
            report.issues.push_back(makeIssue(
                IssueCode::kSegmentIndexOutOfRange, IssueSeverity::kError,
                "seg_info_offset[" + std::to_string(segIndex) +
                    "] has no matching LC_SEGMENT_64 command (only " +
                    std::to_string(report.segments.size()) + " segments)",
                blobStart + infoPosRel, segIndex));
            continue;
        }
        const SegmentInfo& segment = report.segments[segIndex];

        for (uint32_t pageIndex = 0; pageIndex < pageCount; ++pageIndex) {
            const uint64_t pageStartPosRel = pageArrayRel + static_cast<uint64_t>(pageIndex) * 2;
            const uint16_t pageStartRaw = leU16(blob + pageStartPosRel);
            if (pageStartRaw == kPageStartNone) continue;

            std::vector<uint16_t> subStarts;
            bool multiStart = false;

            if ((pageStartRaw & kPageStartMulti) != 0) {
                // DYLD_CHAINED_PTR_START_MULTI: low 15 bits index the
                // chain_starts[] list following page_start[]. The final list
                // entry carries DYLD_CHAINED_PTR_START_LAST (same high bit).
                multiStart = true;
                const uint32_t listIndex = pageStartRaw & 0x7fffu;
                const uint64_t chainArrayRel = pageArrayRel + pageArrayBytes;
                uint32_t q = listIndex;
                for (uint32_t guard = 0; guard < 65536; ++guard, ++q) {
                    const uint64_t entryRel = chainArrayRel + static_cast<uint64_t>(q) * 2;
                    if (entryRel + 2 > blobSize) {
                        report.issues.push_back(makeIssue(
                            IssueCode::kMultiStartMalformed, IssueSeverity::kError,
                            "MULTI page chain_starts list is truncated",
                            blobStart + entryRel, segIndex, segment.name, pageIndex));
                        break;
                    }
                    const uint16_t chainStart = leU16(blob + entryRel);
                    const uint32_t offsetInPage = chainStart & 0x7fffu;
                    if (offsetInPage >= pageSize) {
                        report.issues.push_back(makeIssue(
                            IssueCode::kPageStartOffsetOutOfPage, IssueSeverity::kError,
                            "MULTI chain start offset " + std::to_string(offsetInPage) +
                                " is outside page size " + std::to_string(pageSize),
                            blobStart + entryRel, segIndex, segment.name, pageIndex));
                    } else {
                        subStarts.push_back(static_cast<uint16_t>(offsetInPage));
                    }
                    if ((chainStart & kPageStartMulti) != 0) break; // LAST entry
                }
            } else {
                if (pageStartRaw >= pageSize) {
                    report.issues.push_back(makeIssue(
                        IssueCode::kPageStartOffsetOutOfPage, IssueSeverity::kError,
                        "page_start offset " + std::to_string(pageStartRaw) +
                            " is outside page size " + std::to_string(pageSize),
                        blobStart + pageStartPosRel, segIndex, segment.name, pageIndex,
                        0, 0, pageStartRaw));
                    continue;
                }
                subStarts.push_back(pageStartRaw);
            }

            uint64_t pageFileOffset = 0;
            uint64_t pageEndFile = 0;
            uint64_t segmentFileEnd = 0;
            const bool pageOffsetOk = checkedAdd(
                segment.fileOff, static_cast<uint64_t>(pageIndex) * pageSize, pageFileOffset);
            const bool segmentRangeOk =
                checkedAdd(segment.fileOff, segment.fileSize, segmentFileEnd);
            const bool pageEndOk = checkedAdd(pageFileOffset, pageSize, pageEndFile);
            const bool pageBackedByFile =
                pageOffsetOk && pageEndOk && segmentRangeOk && segment.fileSize != 0 &&
                pageFileOffset >= segment.fileOff && pageEndFile <= segmentFileEnd;

            if (!pageBackedByFile) {
                report.issues.push_back(makeIssue(
                    IssueCode::kPageOutsideSegmentFile, IssueSeverity::kError,
                    "page " + std::to_string(pageIndex) + " of segment '" +
                        segment.name + "' at file offset " + hex64(pageFileOffset) +
                        " is not backed by the segment file interval",
                    segment.fileOff, segIndex, segment.name, pageIndex,
                    pageFileOffset));
                continue;
            }

            for (uint16_t startInPage : subStarts) {
                const uint64_t firstSlotFile = pageFileOffset + startInPage;
                const uint64_t firstSlotVm =
                    segment.vmAddr + static_cast<uint64_t>(pageIndex) * pageSize + startInPage;
                walkChain(report, options, data, size, imageBase, segment, segIndex,
                          pageIndex, pageSize, format, pageStartRaw, multiStart,
                          pageFileOffset, firstSlotFile, firstSlotVm);
            }
        }
    }
}

const char* severityText(IssueSeverity severity) {
    switch (severity) {
        case IssueSeverity::kInfo: return "INFO";
        case IssueSeverity::kWarning: return "WARN";
        case IssueSeverity::kError: return "ERROR";
    }
    return "?";
}

} // namespace

// --- Public API ------------------------------------------------------------

PointerFormatInfo resolvePointerFormat(uint16_t raw, int32_t cputype) {
    switch (raw) {
        case 0:
            // Historical ABI: DYLD_CHAINED_PTR_64 (target is a full VM addr).
            return {raw, PtrFormatFamily::kPtr64Vm, "DYLD_CHAINED_PTR_64", 12, 4};
        case 2:
            // Current SDK enumeration: DYLD_CHAINED_PTR_64.
            return {raw, PtrFormatFamily::kPtr64Vm, "DYLD_CHAINED_PTR_64", 12, 4};
        case 6:
            // Current SDK enumeration: DYLD_CHAINED_PTR_64_OFFSET.
            return {raw, PtrFormatFamily::kPtr64Offset, "DYLD_CHAINED_PTR_64_OFFSET", 12, 4};
        case 1:
            // Collision: classic DYLD_CHAINED_PTR_64_OFFSET vs current
            // DYLD_CHAINED_PTR_ARM64E. Resolve via the Mach-O cputype.
            if (cputype == kCpuTypeArm64) {
                return {raw, PtrFormatFamily::kArm64e, "DYLD_CHAINED_PTR_ARM64E", 11, 8};
            }
            return {raw, PtrFormatFamily::kPtr64Offset, "DYLD_CHAINED_PTR_64_OFFSET", 12, 4};
        case 5:
            // Historical ABI: DYLD_CHAINED_PTR_ARM64E.
            return {raw, PtrFormatFamily::kArm64e, "DYLD_CHAINED_PTR_ARM64E", 11, 8};
        case 12:
            return {raw, PtrFormatFamily::kArm64eUserland24,
                    "DYLD_CHAINED_PTR_ARM64E_USERLAND24", 11, 8};
        case 9:
            // Historical value for DYLD_CHAINED_PTR_ARM64E_USERLAND24.
            return {raw, PtrFormatFamily::kArm64eUserland24,
                    "DYLD_CHAINED_PTR_ARM64E_USERLAND24", 11, 8};
        case 8:
            return {raw, PtrFormatFamily::kArm64e,
                    "DYLD_CHAINED_PTR_ARM64E_USERLAND", 11, 8};
        default:
            return {raw, PtrFormatFamily::kUnknown, "UNKNOWN", 0, 0};
    }
}

const char* issueCodeName(IssueCode code) {
    switch (code) {
        case IssueCode::kNone: return "NONE";
        case IssueCode::kFileTooSmall: return "FILE_TOO_SMALL";
        case IssueCode::kBadMachOMagic: return "BAD_MACHO_MAGIC";
        case IssueCode::kBigEndianUnsupported: return "BIG_ENDIAN_UNSUPPORTED";
        case IssueCode::kFatBinaryUseAuditFile: return "FAT_BINARY_USE_AUDIT_FILE";
        case IssueCode::kLoadCommandsTruncated: return "LOAD_COMMANDS_TRUNCATED";
        case IssueCode::kLoadCommandOverflow: return "LOAD_COMMAND_OVERFLOW";
        case IssueCode::kSegmentCommandTruncated: return "SEGMENT_COMMAND_TRUNCATED";
        case IssueCode::kSegmentFileRangeOutOfBounds: return "SEGMENT_FILE_RANGE_OUT_OF_BOUNDS";
        case IssueCode::kFixupsCommandMissing: return "FIXUPS_COMMAND_MISSING";
        case IssueCode::kFixupsBlobOutOfFile: return "FIXUPS_BLOB_OUT_OF_FILE";
        case IssueCode::kFixupsHeaderTruncated: return "FIXUPS_HEADER_TRUNCATED";
        case IssueCode::kFixupsVersionUnsupported: return "FIXUPS_VERSION_UNSUPPORTED";
        case IssueCode::kOffsetOverflow32: return "OFFSET_OVERFLOW_32";
        case IssueCode::kInternalOffsetOutOfBlob: return "INTERNAL_OFFSET_OUT_OF_BLOB";
        case IssueCode::kImportsFormatUnsupported: return "IMPORTS_FORMAT_UNSUPPORTED";
        case IssueCode::kSymbolsFormatCompressed: return "SYMBOLS_FORMAT_COMPRESSED";
        case IssueCode::kImportTableTruncated: return "IMPORT_TABLE_TRUNCATED";
        case IssueCode::kImportEntryTruncated: return "IMPORT_ENTRY_TRUNCATED";
        case IssueCode::kImportNameOffsetOutOfRange: return "IMPORT_NAME_OFFSET_OUT_OF_RANGE";
        case IssueCode::kImportNameTruncated: return "IMPORT_NAME_TRUNCATED";
        case IssueCode::kStartsImageTruncated: return "STARTS_IMAGE_TRUNCATED";
        case IssueCode::kSegmentInfoOffsetOutOfRange: return "SEGMENT_INFO_OFFSET_OUT_OF_RANGE";
        case IssueCode::kStartsSegmentTruncated: return "STARTS_SEGMENT_TRUNCATED";
        case IssueCode::kSegmentIndexOutOfRange: return "SEGMENT_INDEX_OUT_OF_RANGE";
        case IssueCode::kPageOutsideSegmentFile: return "PAGE_OUTSIDE_SEGMENT_FILE";
        case IssueCode::kBadPageSize: return "BAD_PAGE_SIZE";
        case IssueCode::kUnsupportedPointerFormat: return "UNSUPPORTED_POINTER_FORMAT";
        case IssueCode::kPageStartOffsetOutOfPage: return "PAGE_START_OFFSET_OUT_OF_PAGE";
        case IssueCode::kMultiStartMalformed: return "MULTI_START_MALFORMED";
        case IssueCode::kChainEntryOutOfFile: return "CHAIN_ENTRY_OUT_OF_FILE";
        case IssueCode::kNextStepLeavesPage: return "NEXT_STEP_LEAVES_PAGE";
        case IssueCode::kNextStepLeavesSegmentFile: return "NEXT_STEP_LEAVES_SEGMENT_FILE";
        case IssueCode::kBackwardOrZeroStep: return "BACKWARD_OR_ZERO_STEP";
        case IssueCode::kChainLoopDetected: return "CHAIN_LOOP_DETECTED";
        case IssueCode::kChainStepLimitExceeded: return "CHAIN_STEP_LIMIT_EXCEEDED";
        case IssueCode::kFixupSlotInTextSegment: return "FIXUP_SLOT_IN_TEXT_SEGMENT";
        case IssueCode::kFixupSlotInReadOnlySegment: return "FIXUP_SLOT_IN_READONLY_SEGMENT";
        case IssueCode::kBindOrdinalOutOfRange: return "BIND_ORDINAL_OUT_OF_RANGE";
        case IssueCode::kRebaseTargetOutsideSegments: return "REBASE_TARGET_OUTSIDE_SEGMENTS";
        case IssueCode::kFileReadError: return "FILE_READ_ERROR";
    }
    return "UNKNOWN_ISSUE";
}

const char* issueSeverityName(IssueSeverity severity) {
    return severityText(severity);
}

AuditReport auditMachO(const uint8_t* data, size_t size, const AuditOptions& options) {
    AuditReport report;
    report.source = "<memory-buffer>";
    auditThinImage(data, size, options, report);
    return report;
}

AuditReport auditMachO(const std::vector<uint8_t>& bytes, const AuditOptions& options) {
    return auditMachO(bytes.empty() ? nullptr : bytes.data(), bytes.size(), options);
}

std::vector<AuditReport> auditMachOFile(const std::string& path, const AuditOptions& options) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        AuditReport report;
        report.source = path;
        report.issues.push_back(makeIssue(IssueCode::kFileReadError, IssueSeverity::kError,
                                          "cannot open file: " + path));
        return {std::move(report)};
    }
    const std::streamoff length = file.tellg();
    if (length < 0) {
        AuditReport report;
        report.source = path;
        report.issues.push_back(makeIssue(IssueCode::kFileReadError, IssueSeverity::kError,
                                          "cannot determine file size: " + path));
        return {std::move(report)};
    }
    std::vector<uint8_t> buffer(static_cast<size_t>(length));
    if (length > 0) {
        file.seekg(0, std::ios::beg);
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file) {
            AuditReport report;
            report.source = path;
            report.issues.push_back(makeIssue(IssueCode::kFileReadError, IssueSeverity::kError,
                                              "failed to read file: " + path));
            return {std::move(report)};
        }
    }

    std::vector<AuditReport> reports;
    if (buffer.size() >= 4) {
        const uint32_t fatMagic = beU32(buffer.data());
        if (fatMagic == kFatMagicBE || fatMagic == kFatMagic64BE) {
            const uint32_t archCount = buffer.size() >= 8 ? beU32(buffer.data() + 4) : 0;
            const size_t archEntrySize = (fatMagic == kFatMagicBE) ? 20u : 32u;
            for (uint32_t i = 0; i < archCount; ++i) {
                const size_t entryOffset = 8 + static_cast<size_t>(i) * archEntrySize;
                if (entryOffset + archEntrySize > buffer.size()) break;
                const int32_t cpuType = static_cast<int32_t>(beU32(buffer.data() + entryOffset));
                uint64_t sliceOffset = 0;
                uint64_t sliceSize = 0;
                if (fatMagic == kFatMagicBE) {
                    sliceOffset = beU32(buffer.data() + entryOffset + 8);
                    sliceSize = beU32(buffer.data() + entryOffset + 12);
                } else {
                    sliceOffset = beU64(buffer.data() + entryOffset + 8);
                    sliceSize = beU64(buffer.data() + entryOffset + 16);
                }
                AuditReport sliceReport;
                sliceReport.source = path + "#arch" + std::to_string(i) +
                                     " cputype=0x" + [cpuType] {
                                         std::ostringstream oss;
                                         oss << std::hex << static_cast<uint32_t>(cpuType);
                                         return oss.str();
                                     }();
                if (sliceOffset > buffer.size() || sliceSize > buffer.size() - sliceOffset) {
                    sliceReport.issues.push_back(makeIssue(
                        IssueCode::kLoadCommandOverflow, IssueSeverity::kError,
                        "fat slice " + std::to_string(i) + " bounds out of file"));
                    reports.push_back(std::move(sliceReport));
                    continue;
                }
                sliceReport = auditMachO(buffer.data() + sliceOffset,
                                         static_cast<size_t>(sliceSize), options);
                sliceReport.source = path + "#arch" + std::to_string(i) +
                                     " cputype=0x" + [cpuType] {
                                         std::ostringstream oss;
                                         oss << std::hex << static_cast<uint32_t>(cpuType);
                                         return oss.str();
                                     }();
                reports.push_back(std::move(sliceReport));
            }
            if (reports.empty()) {
                AuditReport report;
                report.source = path;
                report.issues.push_back(makeIssue(IssueCode::kBadMachOMagic, IssueSeverity::kError,
                                                  "fat header contains no usable slices"));
                reports.push_back(std::move(report));
            }
            return reports;
        }
    }

    AuditReport report = auditMachO(buffer, options);
    report.source = path;
    reports.push_back(std::move(report));
    return reports;
}

bool AuditReport::hasErrors() const {
    for (const Issue& issue : issues) {
        if (issue.severity == IssueSeverity::kError) return true;
    }
    return false;
}

bool AuditReport::hasWarnings() const {
    for (const Issue& issue : issues) {
        if (issue.severity == IssueSeverity::kWarning) return true;
    }
    return false;
}

size_t AuditReport::errorCount() const {
    size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == IssueSeverity::kError) ++count;
    }
    return count;
}

size_t AuditReport::warningCount() const {
    size_t count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == IssueSeverity::kWarning) ++count;
    }
    return count;
}

const Issue* AuditReport::findFirst(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) return &issue;
    }
    return nullptr;
}

bool AuditReport::hasIssue(IssueCode code) const {
    return findFirst(code) != nullptr;
}

std::string AuditReport::oneLineSummary() const {
    std::ostringstream oss;
    oss << source << ": " << issues.size() << " finding(s) (" << errorCount()
        << " error, " << warningCount() << " warning); " << chains.size()
        << " chain(s), " << totalChainEntries << " entry/entries, "
        << imports.size() << " import(s)";
    return oss.str();
}

std::string formatReport(const AuditReport& report) {
    std::ostringstream out;
    out << "============================================================\n";
    out << " Mach-O chained-fixups audit: " << report.source << "\n";
    out << "============================================================\n";
    if (report.validThinMachO64) {
        out << "mach_header_64: cputype=0x" << std::hex << report.cputype
            << " cpusubtype=0x" << report.cpusubtype << " filetype=" << std::dec
            << report.filetype << " ncmds=" << report.ncmds << "\n";
    }
    out << "segments (" << report.segments.size() << "):\n";
    for (const SegmentInfo& seg : report.segments) {
        out << "  " << seg.name << " vm=[" << hex64(seg.vmAddr) << ","
            << hex64(seg.vmAddr + seg.vmSize) << ") file=[" << hex64(seg.fileOff)
            << "," << hex64(seg.fileOff + seg.fileSize) << ") prot=0x" << std::hex
            << seg.initProt << std::dec << "\n";
    }
    if (report.hasChainedFixups) {
        const FixupsHeaderInfo& h = report.fixups;
        out << "chained_fixups_header: version=" << h.fixupsVersion
            << " starts_off=" << h.startsOffset << " imports_off=" << h.importsOffset
            << " symbols_off=" << h.symbolsOffset << " imports_count=" << h.importsCount
            << " imports_format=" << h.importsFormat << " symbols_format=" << h.symbolsFormat
            << " blob=[" << hex64(h.dataOffset) << "," << hex64(h.dataOffset + h.dataSize)
            << ")\n";
        out << "imports decoded: " << report.imports.size() << "\n";
        for (const ImportInfo& imp : report.imports) {
            out << "  [" << imp.index << "] lib_ordinal=" << imp.libOrdinal
                << (imp.weakImport ? " weak" : "") << " name_offset=" << imp.nameOffset
                << " name=" << imp.name;
            if (imp.hasAddend) out << " addend=" << imp.addend;
            out << "\n";
        }
        out << "chains: " << report.chains.size() << " walk(s), "
            << report.totalChainEntries << " decoded entries\n";
        for (const ChainPageResult& chain : report.chains) {
            out << "  seg=" << chain.segmentName << " page=" << chain.pageIndex
                << " page_size=0x" << std::hex << chain.pageSize
                << " pfmt=" << std::dec << chain.pointerFormatRaw << " ("
                << resolvePointerFormat(chain.pointerFormatRaw,
                                        static_cast<int32_t>(report.cputype)).name
                << ") start=0x" << std::hex << chain.pageStartRaw
                << " slots=" << std::dec << chain.entriesDecoded
                << (chain.terminatedByNextZero ? " terminated" : " incomplete") << "\n";
        }
    }
    out << "findings: " << report.issues.size()
        << " (" << report.errorCount() << " error, " << report.warningCount()
        << " warning)\n";
    for (const Issue& issue : report.issues) {
        out << "  [" << issueSeverityName(issue.severity) << "] "
            << issueCodeName(issue.code) << ": " << issue.message;
        if (issue.fileOffset != 0 || issue.code == IssueCode::kFileTooSmall) {
            out << " @file=" << hex64(issue.fileOffset);
        }
        if (issue.slotFileOffset != 0) {
            out << " slot=" << hex64(issue.slotFileOffset)
                << " vm=" << hex64(issue.slotVmAddress);
        }
        if (issue.detail != 0) out << " detail=" << hex64(issue.detail);
        out << "\n";
    }
    out << "result: " << (report.hasErrors() ? "MALFORMED / TAMPERED" : "CLEAN")
        << "\n";
    return out.str();
}

} // namespace gsb::chained_audit
