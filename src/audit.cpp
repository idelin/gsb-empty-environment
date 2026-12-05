#include "internal.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vmdk_audit {

namespace {

void emitIssue(AuditReport& report, Code code, Severity severity, std::string message,
               uint64_t offset, uint64_t sector = 0, std::string detail = {},
               std::string source = "image") {
    Issue issue;
    issue.code = code;
    issue.severity = severity;
    issue.type = codeType(code);
    issue.message = std::move(message);
    issue.source = std::move(source);
    issue.offset = offset;
    issue.sector = sector;
    issue.detail = std::move(detail);
    report.issues.push_back(std::move(issue));
    if (severity == Severity::Critical) {
        ++report.criticalCount;
    } else if (severity == Severity::Warning) {
        ++report.warningCount;
    }
}

void finalizeReport(AuditReport& report) {
    if (report.criticalCount > 0) {
        report.verdict = Verdict::Reject;
    } else if (report.warningCount > 0) {
        report.verdict = Verdict::Review;
    } else {
        report.verdict = Verdict::Admit;
    }
    report.admitted = (report.verdict == Verdict::Admit);
    std::ostringstream summary;
    summary << "VMDK static audit: verdict=" << verdictName(report.verdict)
            << ", critical=" << report.criticalCount
            << ", warning=" << report.warningCount
            << ", gtEntriesScanned=" << report.gtEntriesScanned
            << ", grainAllocations=" << report.grainAllocations
            << ", aliasCount=" << report.aliasCount << ".";
    report.summary = summary.str();
}

std::string toHex(uint64_t value, int width = 16) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%0*llx", width,
                  static_cast<unsigned long long>(value));
    return buffer;
}

// Half-open sector intervals [start, start+count). Overflow is treated as
// overlapping (fail-closed) because the true extent cannot be represented.
bool intervalsOverlap(uint64_t startA, uint64_t countA, uint64_t startB,
                      uint64_t countB) {
    uint64_t endA = 0;
    uint64_t endB = 0;
    if (!checkedAddU64(startA, countA, endA) ||
        !checkedAddU64(startB, countB, endB)) {
        return true;
    }
    return startA < endB && startB < endA;
}

struct MetaRegion {
    std::string name;
    uint64_t start;    // sectors
    uint64_t count;    // sectors
    uint64_t evidence; // absolute image byte offset of the referencing field/entry
};

struct GrainRec {
    uint64_t sector;
    uint64_t gteOffset;
    uint64_t grainSectors;
};

struct GtRef {
    uint32_t sector;
    uint64_t evidence;
    uint64_t gdSlot;
};

struct ChainEdge {
    std::string hint;
    uint64_t hintOffset = 0;       // evidence offset of the hint value
    uint64_t parentCidOffset = 0;  // evidence offset of the parentCID value
    std::string source = "image";
    uint32_t parentCid = kBaseParentCid;
};

void analyzeChain(AuditReport& report, const AuditOptions& options,
                  const std::vector<uint8_t>& rootDescriptor,
                  uint64_t rootBaseOffset) {
    ParsedDescriptor doc = parseDescriptor(rootDescriptor);
    ChainInfo& chain = report.chain;

    const DescriptorField* cidField = doc.find("CID");
    const DescriptorField* parentCidField = doc.find("parentCID");
    const DescriptorField* hintField = doc.find("parentFileNameHint");

    uint32_t rootCid = 0;
    uint32_t rootParentCid = kBaseParentCid;
    if (cidField != nullptr) {
        parseCidValue(cidField->value, rootCid);
    }
    if (parentCidField != nullptr) {
        parseCidValue(parentCidField->value, rootParentCid);
    }
    chain.rootCid = rootCid;
    chain.rootParentCid = rootParentCid;

    const std::string rootHint = (hintField != nullptr) ? hintField->value : std::string();
    chain.hasParentHint = !rootHint.empty();

    if (hintField != nullptr) {
        std::size_t hit = 0;
        if (detectPathTraversal(hintField->value, hit)) {
            emitIssue(report, Code::ChainPathTraversal, Severity::Critical,
                      "parentFileNameHint 包含路径穿越序列（../ 或编码变体）",
                      rootBaseOffset + hintField->valueOffset + hit, 0,
                      "hint=" + hintField->value);
        }
    }

    if (cidField != nullptr && parentCidField != nullptr && rootCid != 0 &&
        rootParentCid == rootCid) {
        emitIssue(report, Code::ChainSelfReference, Severity::Critical,
                  "描述符 CID 与 parentCID 相同，构成自引用父链",
                  rootBaseOffset + parentCidField->valueOffset, rootParentCid,
                  "cid=" + toHex(rootCid, 8));
    }

    // Base disk marker or no parent hint: chain terminates at the root.
    if (rootHint.empty() || rootParentCid == kBaseParentCid ||
        options.chainTable == nullptr) {
        return;
    }

    ChainEdge edge;
    edge.hint = rootHint;
    edge.hintOffset = rootBaseOffset +
                      (hintField != nullptr ? hintField->valueOffset : 0);
    edge.parentCidOffset =
        rootBaseOffset + (parentCidField != nullptr ? parentCidField->valueOffset : 0);
    edge.source = "image";
    edge.parentCid = rootParentCid;

    std::unordered_set<std::string> visitedHints;
    uint32_t hops = 0;

    while (!edge.hint.empty()) {
        if (visitedHints.count(edge.hint) != 0) {
            emitIssue(report, Code::ChainCycle, Severity::Critical,
                      "父链通过 parentFileNameHint 形成环路（无限递归风险）",
                      edge.hintOffset, edge.parentCid,
                      "repeatedHint=" + edge.hint + " source=" + edge.source, edge.source);
            return;
        }
        visitedHints.insert(edge.hint);

        if (static_cast<uint64_t>(hops) + 1 > options.maxChainDepth) {
            emitIssue(report, Code::ChainTooDeep, Severity::Critical,
                      "父链深度超过安全上限（拒绝挂载以防止递归/资源耗尽）",
                      edge.hintOffset, 0,
                      "maxDepth=" + std::to_string(options.maxChainDepth) +
                          " attemptedHop=" + std::to_string(hops + 1) +
                          " hint=" + edge.hint + " source=" + edge.source,
                      edge.source);
            return;
        }

        const ChainEntry* entry = options.chainTable->findByHint(edge.hint);
        if (entry == nullptr) {
            emitIssue(report, Code::ChainParentMissing, Severity::Warning,
                      "父链镜像表无法解析 parentFileNameHint 指向的父镜像",
                      edge.hintOffset, 0, "hint=" + edge.hint, edge.source);
            return;
        }

        ++hops;
        chain.walkedHints.push_back(entry->hint);

        uint32_t entryCid = entry->cid;
        uint32_t entryParentCid = entry->parentCid;
        std::string entryHint = entry->parentHint;
        uint64_t entryHintOffset = 0;
        uint64_t entryParentCidOffset = 0;
        const std::string entrySource = "chain-table:" + entry->hint;

        if (!entry->descriptor.empty()) {
            ParsedDescriptor entryDoc = parseDescriptor(entry->descriptor);
            if (const DescriptorField* field = entryDoc.find("CID")) {
                uint32_t parsed = 0;
                if (parseCidValue(field->value, parsed)) {
                    entryCid = parsed;
                }
            }
            if (const DescriptorField* field = entryDoc.find("parentCID")) {
                uint32_t parsed = 0;
                if (parseCidValue(field->value, parsed)) {
                    entryParentCid = parsed;
                    entryParentCidOffset = field->valueOffset;
                }
            }
            if (const DescriptorField* field = entryDoc.find("parentFileNameHint")) {
                entryHint = field->value;
                entryHintOffset = field->valueOffset;
            }

            if (entryCid != 0 && entryParentCid == entryCid) {
                emitIssue(report, Code::ChainSelfReference, Severity::Critical,
                          "父描述符 CID/parentCID 自引用",
                          entryParentCidOffset, entryParentCid,
                          "entry=" + entry->hint, entrySource);
            }

            std::size_t traversalHit = 0;
            if (detectPathTraversal(entryHint, traversalHit)) {
                emitIssue(report, Code::ChainPathTraversal, Severity::Critical,
                          "父链 parentFileNameHint 包含路径穿越序列",
                          entryHintOffset + traversalHit, 0,
                          "hint=" + entryHint + " entry=" + entry->hint, entrySource);
            }
        }

        if (edge.parentCid != kBaseParentCid && entryCid != 0 &&
            edge.parentCid != entryCid) {
            emitIssue(report, Code::ChainCidMismatch, Severity::Critical,
                      "引用方 parentCID 与父镜像 CID 不一致（快照链被篡改或错配）",
                      edge.parentCidOffset, edge.parentCid,
                      "parentCID=" + toHex(edge.parentCid, 8) +
                          " resolvedCid=" + toHex(entryCid, 8) +
                          " hint=" + edge.hint + " source=" + edge.source,
                      edge.source);
        }

        chain.validatedDepth = hops;

        if (entryParentCid == kBaseParentCid || entryHint.empty()) {
            return; // reached the base disk
        }

        edge = ChainEdge{entryHint, entryHintOffset, entryParentCidOffset,
                         entrySource, entryParentCid};
    }
}

} // namespace

AuditReport auditReader(std::shared_ptr<IImageReader> reader,
                        const AuditOptions& options) {
    AuditReport report;
    if (!reader) {
        emitIssue(report, Code::ReadError, Severity::Critical,
                  "镜像读取器为空，无法执行审计", 0);
        finalizeReport(report);
        return report;
    }

    const uint64_t imageBytes = reader->size();
    report.imageSize = imageBytes;

    if (imageBytes < 4) {
        emitIssue(report, Code::ImageTooSmall, Severity::Critical,
                  "镜像小于 4 字节，无法读取 VMDK 魔数", 0, imageBytes,
                  "imageSize=" + std::to_string(imageBytes));
        finalizeReport(report);
        return report;
    }

    // Load the 512-byte header window; fall back to a short read for truncated
    // images so field-level evidence offsets remain available.
    std::vector<uint8_t> header(kHeaderSize, 0);
    bool fullHeader = reader->readAt(0, header.data(), kHeaderSize);
    std::size_t headerLength = kHeaderSize;
    if (!fullHeader) {
        headerLength = static_cast<std::size_t>(imageBytes);
        header.resize(headerLength);
        if (!reader->readAt(0, header.data(), headerLength)) {
            emitIssue(report, Code::ReadError, Severity::Critical,
                      "读取 SparseExtentHeader 失败", 0);
            finalizeReport(report);
            return report;
        }
    }

    auto getU8 = [&](std::size_t offset, uint8_t& value) -> bool {
        if (offset + 1 > header.size()) {
            return false;
        }
        value = header[offset];
        return true;
    };
    auto getU16 = [&](std::size_t offset, uint16_t& value) -> bool {
        if (offset + 2 > header.size()) {
            return false;
        }
        value = readLe16(header.data() + offset);
        return true;
    };
    auto getU32 = [&](std::size_t offset, uint32_t& value) -> bool {
        if (offset + 4 > header.size()) {
            return false;
        }
        value = readLe32(header.data() + offset);
        return true;
    };
    auto getU64 = [&](std::size_t offset, uint64_t& value) -> bool {
        if (offset + 8 > header.size()) {
            return false;
        }
        value = readLe64(header.data() + offset);
        return true;
    };
    (void)getU8;

    uint32_t magic = 0;
    getU32(layout::kOffMagic, magic);
    report.header.magic = magic;
    report.header.magicOk = (magic == kMagicKdmv);
    if (!report.header.magicOk) {
        emitIssue(report, Code::BadMagic, Severity::Critical,
                  "魔数不匹配：不是 HostedSparseExtent（期望 KDMV/0x564D444B）",
                  layout::kOffMagic, magic,
                  "actual=" + toHex(magic, 8) + " expected=0x564d444b");
        finalizeReport(report);
        return report;
    }

    if (imageBytes < kHeaderSize) {
        emitIssue(report, Code::HeaderTruncated, Severity::Critical,
                  "SparseExtentHeader 不足 512 字节", headerLength, imageBytes,
                  "headerBytes=" + std::to_string(headerLength));
    }

    HeaderInfo& headerInfo = report.header;
    getU32(layout::kOffVersion, headerInfo.version);
    getU32(layout::kOffFlags, headerInfo.flags);
    getU64(layout::kOffCapacity, headerInfo.capacity);
    getU64(layout::kOffGrainSize, headerInfo.grainSize);
    getU64(layout::kOffDescriptorOffset, headerInfo.descriptorOffset);
    getU64(layout::kOffDescriptorSize, headerInfo.descriptorSize);
    getU32(layout::kOffNumGTEsPerGT, headerInfo.numGTEsPerGT);
    getU64(layout::kOffRgdOffset, headerInfo.rgdOffset);
    getU64(layout::kOffGdOffset, headerInfo.gdOffset);
    getU64(layout::kOffOverHead, headerInfo.overHead);
    getU8(layout::kOffSingleLineEnd, headerInfo.singleLineEndChar);
    getU16(layout::kOffCompressAlgorithm, headerInfo.compressAlgorithm);

    if (headerInfo.version != 1 && headerInfo.version != 2 &&
        headerInfo.version != 3) {
        emitIssue(report, Code::UnsupportedVersion, Severity::Warning,
                  "未知的 VMDK 稀疏头版本（仅接受 1..3）", layout::kOffVersion,
                  headerInfo.version, "version=" + std::to_string(headerInfo.version));
    }
    if (headerInfo.compressAlgorithm != 0 && headerInfo.compressAlgorithm != 1) {
        emitIssue(report, Code::UnknownCompression, Severity::Warning,
                  "未知的压缩算法标识（本审计聚焦未压缩 Grain 结构）",
                  layout::kOffCompressAlgorithm, headerInfo.compressAlgorithm,
                  "compressAlgorithm=" + std::to_string(headerInfo.compressAlgorithm));
    }

    // ---- Integer geometry / overflow invariants ---------------------------
    const bool grainPowerOfTwo = isPowerOfTwoU64(headerInfo.grainSize);
    const bool grainSizeValid =
        headerInfo.grainSize >= 8 && grainPowerOfTwo;
    if (!grainSizeValid) {
        emitIssue(report, Code::GrainSizeInvalid, Severity::Critical,
                  "grainSize 非法：必须 >= 8 且为 2 的幂，否则粒度除法/步长计算"
                  "可导致除零与越界",
                  layout::kOffGrainSize, headerInfo.grainSize,
                  "grainSize=" + std::to_string(headerInfo.grainSize) +
                      " powerOfTwo=" + (grainPowerOfTwo ? "true" : "false"));
    }

    uint64_t grainByteSpan = 0;
    const bool grainByteOk =
        checkedMulU64(headerInfo.grainSize, kSectorSize, grainByteSpan);
    if (!grainByteOk) {
        emitIssue(report, Code::GrainSizeMulOverflow, Severity::Critical,
                  "grainSize * 512 的扇区->字节乘法发生 64 位溢出",
                  layout::kOffGrainSize, headerInfo.grainSize,
                  "expression=grainSize*512");
    }

    uint64_t capacityBytes = 0;
    if (!checkedMulU64(headerInfo.capacity, kSectorSize, capacityBytes)) {
        emitIssue(report, Code::CapacityMulOverflow, Severity::Critical,
                  "capacity * 512 的容量乘法发生 64 位溢出（磁盘膨胀/越界）",
                  layout::kOffCapacity, headerInfo.capacity,
                  "expression=capacity*512");
    }

    if (headerInfo.numGTEsPerGT == 0) {
        emitIssue(report, Code::GteCountInvalid, Severity::Critical,
                  "numGTEsPerGT 为 0，GT 覆盖步长为零（除零风险）",
                  layout::kOffNumGTEsPerGT, 0,
                  "numGTEsPerGT=0");
    }

    uint64_t coveragePerGt = 0;
    bool coverageOk = false;
    if (grainSizeValid && headerInfo.numGTEsPerGT != 0) {
        coverageOk =
            checkedMulU64(headerInfo.grainSize, headerInfo.numGTEsPerGT, coveragePerGt);
        if (!coverageOk) {
            emitIssue(report, Code::GeometryOverflow, Severity::Critical,
                      "grainSize * numGTEsPerGT 溢出，GD 条目数无法安全推导",
                      layout::kOffGrainSize, headerInfo.grainSize,
                      "expression=grainSize*numGTEsPerGT");
        }
    }
    if (coverageOk && coveragePerGt > 0) {
        headerInfo.gdEntryCount =
            headerInfo.capacity / coveragePerGt +
            (headerInfo.capacity % coveragePerGt != 0 ? 1 : 0);
    }
    headerInfo.gtSectorCount =
        (static_cast<uint64_t>(headerInfo.numGTEsPerGT) + 127u) / 128u;
    if (headerInfo.gdEntryCount != 0) {
        uint64_t gdTableBytes = 0;
        if (checkedMulU64(headerInfo.gdEntryCount, 4, gdTableBytes)) {
            headerInfo.gdSectorCount = (gdTableBytes + 511u) / kSectorSize;
        }
    }

    // ---- Sector offset fields: checked sector*512 and image bounds ---------
    struct FieldLocation {
        uint64_t byteStart = 0;
        bool usable = false;
    };
    auto checkSectorField = [&](const char* fieldName, uint64_t sectors,
                                size_t fieldOffset) -> FieldLocation {
        uint64_t byteStart = 0;
        if (!checkedMulU64(sectors, kSectorSize, byteStart)) {
            emitIssue(report, Code::OffsetMulOverflow, Severity::Critical,
                      std::string("字段 ") + fieldName +
                          " 的扇区偏移乘以 512 时发生 64 位溢出",
                      fieldOffset, sectors,
                      std::string("field=") + fieldName + " value=" +
                          std::to_string(sectors) +
                          " expression=sector*512");
            return {};
        }
        if (byteStart > imageBytes) {
            emitIssue(report, Code::RegionOutOfBounds, Severity::Critical,
                      std::string("字段 ") + fieldName + " 指向的起始字节超出镜像末尾",
                      fieldOffset, sectors,
                      std::string("field=") + fieldName + " byteStart=" +
                          std::to_string(byteStart) + " imageSize=" +
                          std::to_string(imageBytes));
            return {byteStart, false};
        }
        return {byteStart, true};
    };

    FieldLocation descriptorLoc = checkSectorField(
        "descriptorOffset", headerInfo.descriptorOffset,
        layout::kOffDescriptorOffset);
    FieldLocation gdLoc = checkSectorField("gdOffset", headerInfo.gdOffset,
                                          layout::kOffGdOffset);
    FieldLocation rgdLoc = checkSectorField("rgdOffset", headerInfo.rgdOffset,
                                           layout::kOffRgdOffset);
    if (!checkedMulU64(headerInfo.overHead, kSectorSize, capacityBytes)) {
        emitIssue(report, Code::OffsetMulOverflow, Severity::Critical,
                  "overHead（元数据总扇区数）乘以 512 发生 64 位溢出",
                  layout::kOffOverHead, headerInfo.overHead,
                  "field=overHead expression=overHead*512");
    }

    // Descriptor span validation + bounded text extraction.
    uint64_t descriptorBytes = 0;
    bool descriptorUsable = false;
    if (descriptorLoc.usable) {
        if (!checkedMulU64(headerInfo.descriptorSize, kSectorSize, descriptorBytes)) {
            emitIssue(report, Code::OffsetMulOverflow, Severity::Critical,
                      "descriptorSize * 512 发生 64 位溢出",
                      layout::kOffDescriptorSize, headerInfo.descriptorSize,
                      "field=descriptorSize");
        } else {
            uint64_t descriptorEnd = 0;
            if (!checkedAddU64(descriptorLoc.byteStart, descriptorBytes,
                               descriptorEnd) ||
                descriptorEnd > imageBytes) {
                emitIssue(report, Code::DescriptorOutOfRange, Severity::Critical,
                          "descriptor 区间 [descriptorOffset, +descriptorSize) 超出镜像",
                          layout::kOffDescriptorSize, headerInfo.descriptorSize,
                          "descriptorOffset=" +
                              std::to_string(headerInfo.descriptorOffset) +
                              " descriptorSize=" +
                              std::to_string(headerInfo.descriptorSize));
            } else {
                descriptorUsable = true;
            }
        }
    }

    // ---- Directory tables (GD / RGD) --------------------------------------
    std::vector<uint32_t> gdEntries;
    std::vector<uint32_t> rgdEntries;
    const uint64_t gdByte = gdLoc.byteStart;
    const uint64_t rgdByte = rgdLoc.byteStart;
    bool scanBudgetWarned = false;
    auto warnScanBudget = [&](uint64_t evidenceOffset) {
        if (scanBudgetWarned) {
            return;
        }
        scanBudgetWarned = true;
        emitIssue(report, Code::ScanBudgetExceeded, Severity::Warning,
                  "表条目扫描达到安全预算上限，超出部分未遍历（已有 Critical "
                  "发现仍足以拒绝准入）",
                  evidenceOffset, 0,
                  "maxScanEntries=" + std::to_string(options.maxScanEntries));
    };

    auto readDirectory = [&](const FieldLocation& location, uint64_t expectedCount,
                             size_t fieldOffset, const char* tableName,
                             std::vector<uint32_t>& out) -> uint64_t {
        if (!location.usable) {
            return 0;
        }
        const uint64_t readableEntries = (imageBytes - location.byteStart) / 4;
        const uint64_t imageCount =
            expectedCount == 0 ? readableEntries
                               : std::min(expectedCount, readableEntries);
        const uint64_t count = std::min(imageCount, options.maxScanEntries);
        out.resize(static_cast<std::size_t>(count));
        if (count != 0 &&
            !reader->readAt(location.byteStart, out.data(),
                            static_cast<std::size_t>(count) * 4)) {
            emitIssue(report, Code::ReadError, Severity::Critical,
                      std::string("读取 ") + tableName + " 条目失败",
                      fieldOffset);
            return 0;
        }
        if (expectedCount > imageCount) {
            emitIssue(report, Code::DirectoryTruncated, Severity::Critical,
                      std::string(tableName) + " 条目超出镜像可读范围（表被截断/长度伪造）",
                      fieldOffset, 0,
                      "expectedEntries=" + std::to_string(expectedCount) +
                          " readableEntries=" + std::to_string(count));
        }
        if (count < imageCount) {
            warnScanBudget(fieldOffset);
        }
        return count;
    };

    readDirectory(gdLoc, headerInfo.gdEntryCount, layout::kOffGdOffset,
                  "主 GD", gdEntries);
    readDirectory(rgdLoc, headerInfo.gdEntryCount, layout::kOffRgdOffset,
                  "冗余 RGD", rgdEntries);

    // ---- Build the metadata interval map ----------------------------------
    std::vector<MetaRegion> meta;
    auto addRegion = [&](const std::string& name, uint64_t startSectors,
                         uint64_t countSectors, uint64_t evidenceOffset) {
        const uint64_t effectiveCount = countSectors == 0 ? 1 : countSectors;
        meta.push_back({name, startSectors, effectiveCount, evidenceOffset});
        RegionInfo info;
        info.name = name;
        info.sectorStart = startSectors;
        info.sectorCount = effectiveCount;
        uint64_t byteStart = 0;
        uint64_t byteLength = 0;
        if (checkedMulU64(startSectors, kSectorSize, byteStart)) {
            info.byteStart = byteStart;
        }
        if (checkedMulU64(effectiveCount, kSectorSize, byteLength)) {
            info.byteLength = byteLength;
        }
        report.regions.push_back(std::move(info));
    };

    addRegion("SparseExtentHeader", 0, 1, 0);
    if (descriptorUsable) {
        addRegion("Descriptor", headerInfo.descriptorOffset,
                  headerInfo.descriptorSize, layout::kOffDescriptorOffset);
    }
    if (gdLoc.usable) {
        addRegion("PrimaryGD", headerInfo.gdOffset,
                  headerInfo.gdSectorCount ? headerInfo.gdSectorCount : 1,
                  layout::kOffGdOffset);
    }
    if (rgdLoc.usable) {
        addRegion("RedundantGD", headerInfo.rgdOffset,
                  headerInfo.gdSectorCount ? headerInfo.gdSectorCount : 1,
                  layout::kOffRgdOffset);
    }

    std::vector<GtRef> primaryGts;
    std::unordered_set<uint64_t> primaryGtSectors;
    std::unordered_set<uint64_t> metadataGtIntervals;
    std::unordered_set<uint32_t> gdPointerValues;

    for (std::size_t slot = 0; slot < gdEntries.size(); ++slot) {
        const uint32_t gtSector = gdEntries[slot];
        if (gtSector == 0) {
            continue; // unused GD slot
        }
        const uint64_t evidence = gdByte + static_cast<uint64_t>(slot) * 4;
        if (!gdPointerValues.insert(gtSector).second) {
            emitIssue(report, Code::GdEntryAlias, Severity::Warning,
                      "多个 GD 条目指向同一个 GT 扇区（目录别名）", evidence, gtSector,
                      "gdSlot=" + std::to_string(slot));
        }
        primaryGts.push_back({gtSector, evidence, static_cast<uint64_t>(slot)});
        if (primaryGtSectors.insert(gtSector).second) {
            addRegion("PrimaryGT@sector" + std::to_string(gtSector), gtSector,
                     headerInfo.gtSectorCount ? headerInfo.gtSectorCount : 1,
                     evidence);
            metadataGtIntervals.insert(static_cast<uint64_t>(gtSector) << 32 |
                                      (headerInfo.gtSectorCount ? headerInfo.gtSectorCount : 1));
        }
    }
    for (std::size_t slot = 0; slot < rgdEntries.size(); ++slot) {
        const uint32_t gtSector = rgdEntries[slot];
        if (gtSector == 0) {
            continue;
        }
        const uint64_t count =
            headerInfo.gtSectorCount ? headerInfo.gtSectorCount : 1;
        const uint64_t intervalKey = static_cast<uint64_t>(gtSector) << 32 | count;
        if (metadataGtIntervals.insert(intervalKey).second) {
            addRegion("RedundantGT@sector" + std::to_string(gtSector), gtSector, count,
                      rgdByte + static_cast<uint64_t>(slot) * 4);
        }
    }

    // Partition metadata into the small fixed core (header/descriptor/GD/RGD)
    // and the (potentially numerous) GT intervals.
    std::vector<MetaRegion> coreMeta;
    std::vector<MetaRegion> gtMeta;
    for (const MetaRegion& region : meta) {
        if (region.name.compare(0, 10, "PrimaryGT@") == 0 ||
            region.name.compare(0, 12, "RedundantGT@") == 0) {
            gtMeta.push_back(region);
        } else {
            coreMeta.push_back(region);
        }
    }
    std::stable_sort(gtMeta.begin(), gtMeta.end(),
                     [](const MetaRegion& a, const MetaRegion& b) {
                         return a.start < b.start;
                     });
    std::vector<uint64_t> gtStarts;
    gtStarts.reserve(gtMeta.size());
    for (const MetaRegion& region : gtMeta) {
        gtStarts.push_back(region.start);
    }
    const uint64_t gtIntervalCount =
        headerInfo.gtSectorCount != 0 ? headerInfo.gtSectorCount : 1;

    // Metadata overlap sweep: sorted by start (stable order keeps insertion
    // order for equal starts). An interval overlaps some previous interval iff
    // its start is before the largest previous end. O(n log n) total.
    {
        std::vector<MetaRegion> sortedMeta = meta;
        std::stable_sort(sortedMeta.begin(), sortedMeta.end(),
                         [](const MetaRegion& a, const MetaRegion& b) {
                             return a.start < b.start;
                         });
        uint64_t bestEnd = 0;
        const MetaRegion* best = nullptr;
        for (const MetaRegion& current : sortedMeta) {
            if (best != nullptr && current.start < bestEnd) {
                uint64_t currentEnd = 0;
                checkedAddU64(current.start, current.count, currentEnd);
                emitIssue(report, Code::MetadataRegionOverlap, Severity::Critical,
                          "元数据区间互相重叠，解析器/虚拟化层可能把元数据当作数据或"
                          "互相覆盖",
                          current.evidence, current.start,
                          best->name + "=[" + std::to_string(best->start) + "," +
                              std::to_string(bestEnd) + ") vs " + current.name +
                              "=[" + std::to_string(current.start) + "," +
                              std::to_string(currentEnd) + ")");
            }
            uint64_t currentEnd = 0;
            const uint64_t endForBest =
                checkedAddU64(current.start, current.count, currentEnd)
                    ? currentEnd
                    : UINT64_MAX;
            if (endForBest > bestEnd) {
                bestEnd = endForBest;
                best = &current;
            }
        }
    }

    // ---- GD vs RGD mapping consistency ------------------------------------
    if (options.compareRedundantGd && gdLoc.usable && rgdLoc.usable) {
        const std::size_t compared = std::min(gdEntries.size(), rgdEntries.size());
        for (std::size_t slot = 0; slot < compared; ++slot) {
            if (gdEntries[slot] != rgdEntries[slot]) {
                emitIssue(report, Code::GdRgdMismatch, Severity::Critical,
                          "主 GD 与冗余 RGD 在同一槽位的 GT 扇区映射不一致",
                          rgdByte + static_cast<uint64_t>(slot) * 4,
                          rgdEntries[slot],
                          "slot=" + std::to_string(slot) +
                              " primaryGD=" + std::to_string(gdEntries[slot]) +
                              " redundantRGD=" + std::to_string(rgdEntries[slot]));
            }
        }
    }

    // ---- Walk primary GTs: grain bounds / overlap / aliasing --------------
    std::vector<GrainRec> grains;
    std::unordered_map<uint32_t, uint64_t> aliasFirstOffset;
    std::unordered_set<uint64_t> scannedGtSectors;
    uint64_t gteBudgetRemaining = options.maxScanEntries;
    bool gtBudgetExhausted = false;

    for (const GtRef& gtRef : primaryGts) {
        if (gtBudgetExhausted) {
            break;
        }
        if (!scannedGtSectors.insert(gtRef.sector).second) {
            continue; // same GT referenced by several GD slots: scan once
        }
        uint64_t gtByte = 0;
        if (!checkedMulU64(gtRef.sector, kSectorSize, gtByte)) {
            emitIssue(report, Code::OffsetMulOverflow, Severity::Critical,
                      "GT 扇区指针 * 512 溢出", gtRef.evidence, gtRef.sector);
            continue;
        }
        if (gtByte > imageBytes) {
            emitIssue(report, Code::GtTruncated, Severity::Critical,
                      "GD 指向的 GT 起始扇区超出镜像", gtRef.evidence, gtRef.sector,
                      "gtByte=" + std::to_string(gtByte));
            continue;
        }

        const uint64_t readableEntries = (imageBytes - gtByte) / 4;
        const uint64_t imageEntries =
            std::min<uint64_t>(headerInfo.numGTEsPerGT, readableEntries);
        const uint64_t entriesToRead = std::min(imageEntries, gteBudgetRemaining);
        std::vector<uint32_t> gte(static_cast<std::size_t>(entriesToRead));
        if (entriesToRead != 0 &&
            !reader->readAt(gtByte, gte.data(),
                             static_cast<std::size_t>(entriesToRead) * 4)) {
            emitIssue(report, Code::ReadError, Severity::Critical,
                      "读取 GT 条目失败", gtRef.evidence);
            continue;
        }
        if (imageEntries < headerInfo.numGTEsPerGT) {
            emitIssue(report, Code::GtTruncated, Severity::Critical,
                      "GT 表不足 numGTEsPerGT 个条目（表尾超出镜像）",
                      gtRef.evidence, gtRef.sector,
                      "expectedEntries=" +
                          std::to_string(headerInfo.numGTEsPerGT) +
                          " readableEntries=" + std::to_string(entriesToRead));
        }
        if (entriesToRead < imageEntries) {
            warnScanBudget(gtRef.evidence);
            gtBudgetExhausted = true;
        }

        for (uint64_t slot = 0; slot < entriesToRead; ++slot) {
            const uint32_t grainSector = gte[static_cast<std::size_t>(slot)];
            ++report.gtEntriesScanned;
            const uint64_t gteOffset = gtByte + slot * 4;

            // Sentinel values 0 and 1 denote unallocated / zero (sparse) grains.
            if (grainSector <= 1) {
                continue;
            }
            ++report.grainAllocations;

            uint64_t grainByteStart = 0;
            checkedMulU64(grainSector, kSectorSize, grainByteStart);
            uint64_t grainEndByte = 0;
            const bool spanBoundsOk =
                grainByteOk &&
                checkedAddU64(grainByteStart, grainByteSpan, grainEndByte);
            if (spanBoundsOk && grainEndByte > imageBytes) {
                emitIssue(report, Code::GrainOutOfBounds, Severity::Critical,
                          "Grain 数据区间超出镜像末尾（越界读风险）", gteOffset,
                          grainSector,
                          "gtSector=" + std::to_string(gtRef.sector) +
                              " slot=" + std::to_string(slot) +
                              " grainEndByte=" + std::to_string(grainEndByte) +
                              " imageSize=" + std::to_string(imageBytes));
            }

            if (grainSizeValid) {
                std::vector<std::string> conflicts;
                auto collectConflict = [&](const MetaRegion& region) {
                    if (intervalsOverlap(static_cast<uint64_t>(grainSector),
                                         headerInfo.grainSize, region.start,
                                         region.count)) {
                        uint64_t regionEnd = 0;
                        checkedAddU64(region.start, region.count, regionEnd);
                        conflicts.push_back(
                            region.name + "[" + std::to_string(region.start) + "," +
                            std::to_string(regionEnd) + ")");
                    }
                };
                for (const MetaRegion& region : coreMeta) {
                    collectConflict(region);
                }
                // GT intervals share gtIntervalCount sectors; only those whose
                // start lies in the grain overlap window can conflict.
                uint64_t grainEndSec = 0;
                if (!checkedAddU64(static_cast<uint64_t>(grainSector),
                                   headerInfo.grainSize, grainEndSec)) {
                    for (const MetaRegion& region : gtMeta) {
                        collectConflict(region);
                    }
                } else {
                    uint64_t threshold = 0;
                    if (static_cast<uint64_t>(grainSector) + 1 > gtIntervalCount) {
                        threshold =
                            static_cast<uint64_t>(grainSector) + 1 - gtIntervalCount;
                    }
                    auto gtIt = std::lower_bound(gtStarts.begin(), gtStarts.end(),
                                                  threshold);
                    for (; gtIt != gtStarts.end(); ++gtIt) {
                        if (*gtIt >= grainEndSec) {
                            break;
                        }
                        const std::size_t gtIndex =
                            static_cast<std::size_t>(gtIt - gtStarts.begin());
                        collectConflict(gtMeta[gtIndex]);
                    }
                }
                if (!conflicts.empty()) {
                    std::string joined;
                    for (std::size_t i = 0; i < conflicts.size(); ++i) {
                        if (i) joined += "; ";
                        joined += conflicts[i];
                    }
                    emitIssue(report, Code::GrainOverlapsMetadata, Severity::Critical,
                              "Grain 数据区间与元数据区间重叠：数据可覆盖 GD/GT/描述符"
                              "（挂载后元数据被破坏）",
                              gteOffset, grainSector,
                              "gtSector=" + std::to_string(gtRef.sector) +
                                  " slot=" + std::to_string(slot) +
                                  " overHeadSectors=" +
                                  std::to_string(headerInfo.overHead) +
                                  " conflicts=" + joined);
                }
                grains.push_back({grainSector, gteOffset, headerInfo.grainSize});
            } else {
                grains.push_back({grainSector, gteOffset, 0});
            }

            auto insertion = aliasFirstOffset.emplace(grainSector, gteOffset);
            if (!insertion.second) {
                ++report.aliasCount;
                emitIssue(report, Code::AliasedGrain, Severity::Critical,
                          "多个 GT 条目别名指向同一物理 Grain 扇区（写时复制破坏/"
                          "信息交叉风险）",
                          gteOffset, grainSector,
                          "gtSector=" + std::to_string(gtRef.sector) +
                              " slot=" + std::to_string(slot) +
                              " firstEvidenceOffset=" +
                              std::to_string(insertion.first->second) +
                              " duplicateEvidenceOffset=" + std::to_string(gteOffset));
            }
        }

        gteBudgetRemaining -= entriesToRead;
        if (gteBudgetRemaining == 0) {
            gtBudgetExhausted = true;
        }
    }

    // Grain-vs-grain interval overlap sweep (exact same-start duplicates are
    // already reported as AliasedGrain).
    std::vector<GrainRec> sortedGrains = grains;
    std::sort(sortedGrains.begin(), sortedGrains.end(),
              [](const GrainRec& a, const GrainRec& b) {
                  return a.sector < b.sector;
              });
    uint64_t sweepEnd = 0;
    uint64_t sweepEvidence = 0;
    uint64_t sweepSector = 0;
    for (const GrainRec& grain : sortedGrains) {
        uint64_t end = 0;
        if (grain.grainSectors != 0 &&
            checkedAddU64(grain.sector, grain.grainSectors, end)) {
            if (sweepEvidence != 0 && grain.sector < sweepEnd &&
                grain.sector != sweepSector) {
                emitIssue(report, Code::GrainRegionOverlap, Severity::Critical,
                          "两个不同 GT 条目引用的 Grain 区间互相重叠",
                          grain.gteOffset, grain.sector,
                          "overlapsEarlierGrainAtOffset=" +
                              std::to_string(sweepEvidence));
            }
            if (end > sweepEnd) {
                sweepEnd = end;
                sweepEvidence = grain.gteOffset;
                sweepSector = grain.sector;
            }
        }
    }

    // ---- Embedded descriptor + parent chain checks ------------------------
    if (descriptorUsable && descriptorBytes != 0) {
        const uint64_t boundedLength = std::min<uint64_t>(
            descriptorBytes,
            std::min<uint64_t>(1u << 20, imageBytes - descriptorLoc.byteStart));
        std::vector<uint8_t> descriptorBuffer(static_cast<std::size_t>(boundedLength));
        if (boundedLength != 0 &&
            reader->readAt(descriptorLoc.byteStart, descriptorBuffer.data(),
                           descriptorBuffer.size())) {
            analyzeChain(report, options, descriptorBuffer, descriptorLoc.byteStart);
        } else if (boundedLength != 0) {
            emitIssue(report, Code::ReadError, Severity::Critical,
                      "读取嵌入描述符失败", layout::kOffDescriptorOffset);
        }
    }

    finalizeReport(report);
    return report;
}

} // namespace vmdk_audit
