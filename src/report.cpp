#include "vmdk_audit/vmdk_audit.hpp"

#include <cstdio>
#include <sstream>

namespace vmdk_audit {

const char* codeName(Code code) {
    switch (code) {
        case Code::None: return "NONE";
        case Code::ImageTooSmall: return "IMAGE_TOO_SMALL";
        case Code::BadMagic: return "BAD_MAGIC";
        case Code::HeaderTruncated: return "HEADER_TRUNCATED";
        case Code::UnsupportedVersion: return "UNSUPPORTED_VERSION";
        case Code::GrainSizeInvalid: return "GRAINSIZE_INVALID";
        case Code::GrainSizeMulOverflow: return "GRAINSIZE_MUL_OVERFLOW";
        case Code::CapacityMulOverflow: return "CAPACITY_MUL_OVERFLOW";
        case Code::OffsetMulOverflow: return "OFFSET_MUL_OVERFLOW";
        case Code::GeometryOverflow: return "GEOMETRY_OVERFLOW";
        case Code::GteCountInvalid: return "GTE_COUNT_INVALID";
        case Code::DescriptorOutOfRange: return "DESCRIPTOR_OUT_OF_RANGE";
        case Code::GdOutOfRange: return "GD_OUT_OF_RANGE";
        case Code::RgdOutOfRange: return "RGD_OUT_OF_RANGE";
        case Code::RegionOutOfBounds: return "REGION_OUT_OF_BOUNDS";
        case Code::DirectoryTruncated: return "DIRECTORY_TRUNCATED";
        case Code::GtTruncated: return "GT_TRUNCATED";
        case Code::GrainOutOfBounds: return "GRAIN_OUT_OF_BOUNDS";
        case Code::MetadataRegionOverlap: return "METADATA_REGION_OVERLAP";
        case Code::GrainOverlapsMetadata: return "GRAIN_OVERLAPS_METADATA";
        case Code::GrainRegionOverlap: return "GRAIN_REGION_OVERLAP";
        case Code::GdEntryAlias: return "GD_ENTRY_ALIAS";
        case Code::AliasedGrain: return "GT_ENTRY_ALIAS";
        case Code::GdRgdMismatch: return "GD_RGD_MISMATCH";
        case Code::ChainSelfReference: return "CHAIN_SELF_REFERENCE";
        case Code::ChainCycle: return "CHAIN_CYCLE";
        case Code::ChainTooDeep: return "CHAIN_TOO_DEEP";
        case Code::ChainPathTraversal: return "CHAIN_PATH_TRAVERSAL";
        case Code::ChainCidMismatch: return "CHAIN_CID_MISMATCH";
        case Code::ChainParentMissing: return "CHAIN_PARENT_MISSING";
        case Code::UnknownCompression: return "UNKNOWN_COMPRESSION";
        case Code::ScanBudgetExceeded: return "SCAN_BUDGET_EXCEEDED";
        case Code::ReadError: return "READ_ERROR";
        case Code::InternalError: return "INTERNAL_ERROR";
    }
    return "UNKNOWN";
}

const char* codeType(Code code) {
    switch (code) {
        case Code::None: return "VMDK/NONE";
        case Code::ImageTooSmall: return "VMDK/HEADER/IMAGE_TOO_SMALL";
        case Code::BadMagic: return "VMDK/HEADER/BAD_MAGIC";
        case Code::HeaderTruncated: return "VMDK/HEADER/TRUNCATED";
        case Code::UnsupportedVersion: return "VMDK/HEADER/VERSION_UNSUPPORTED";
        case Code::GrainSizeInvalid: return "VMDK/ARITH/GRAINSIZE_INVALID";
        case Code::GrainSizeMulOverflow: return "VMDK/ARITH/GRAINSIZE_MUL64_OVERFLOW";
        case Code::CapacityMulOverflow: return "VMDK/ARITH/CAPACITY_MUL64_OVERFLOW";
        case Code::OffsetMulOverflow: return "VMDK/ARITH/OFFSET_MUL64_OVERFLOW";
        case Code::GeometryOverflow: return "VMDK/ARITH/GEOMETRY_OVERFLOW";
        case Code::GteCountInvalid: return "VMDK/HEADER/GTE_COUNT_INVALID";
        case Code::DescriptorOutOfRange: return "VMDK/REGION/DESCRIPTOR_OUT_OF_RANGE";
        case Code::GdOutOfRange: return "VMDK/REGION/GD_OUT_OF_RANGE";
        case Code::RgdOutOfRange: return "VMDK/REGION/RGD_OUT_OF_RANGE";
        case Code::RegionOutOfBounds: return "VMDK/REGION/OUT_OF_BOUNDS";
        case Code::DirectoryTruncated: return "VMDK/TABLE/GD_TRUNCATED";
        case Code::GtTruncated: return "VMDK/TABLE/GT_TRUNCATED";
        case Code::GrainOutOfBounds: return "VMDK/GRAIN/OUT_OF_BOUNDS";
        case Code::MetadataRegionOverlap: return "VMDK/REGION/METADATA_OVERLAP";
        case Code::GrainOverlapsMetadata: return "VMDK/REGION/GRAIN_METADATA_OVERLAP";
        case Code::GrainRegionOverlap: return "VMDK/GRAIN/REGION_OVERLAP";
        case Code::GdEntryAlias: return "VMDK/TABLE/GD_ENTRY_ALIAS";
        case Code::AliasedGrain: return "VMDK/TABLE/GT_ENTRY_ALIAS";
        case Code::GdRgdMismatch: return "VMDK/TABLE/GD_RGD_MISMATCH";
        case Code::ChainSelfReference: return "VMDK/CHAIN/SELF_REFERENCE";
        case Code::ChainCycle: return "VMDK/CHAIN/CYCLE";
        case Code::ChainTooDeep: return "VMDK/CHAIN/TOO_DEEP";
        case Code::ChainPathTraversal: return "VMDK/CHAIN/PATH_TRAVERSAL";
        case Code::ChainCidMismatch: return "VMDK/CHAIN/CID_MISMATCH";
        case Code::ChainParentMissing: return "VMDK/CHAIN/PARENT_MISSING";
        case Code::UnknownCompression: return "VMDK/HEADER/COMPRESSION_UNKNOWN";
        case Code::ScanBudgetExceeded: return "VMDK/TABLE/SCAN_BUDGET_EXCEEDED";
        case Code::ReadError: return "VMDK/IO/READ_ERROR";
        case Code::InternalError: return "VMDK/INTERNAL_ERROR";
    }
    return "VMDK/UNKNOWN";
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "info";
        case Severity::Warning: return "warning";
        case Severity::Critical: return "critical";
    }
    return "unknown";
}

const char* verdictName(Verdict verdict) {
    switch (verdict) {
        case Verdict::Admit: return "admit";
        case Verdict::Review: return "review";
        case Verdict::Reject: return "reject";
    }
    return "unknown";
}

bool AuditReport::hasCode(Code code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

const Issue* AuditReport::findIssue(Code code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            return &issue;
        }
    }
    return nullptr;
}

namespace {

std::string jsonEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char ch : text) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uc < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", uc);
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string hexU64(uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%016llx",
                   static_cast<unsigned long long>(value));
    return buffer;
}

} // namespace

std::string AuditReport::toJson() const {
    std::ostringstream out;
    out << "{\n";
    out << "  \"verdict\": \"" << verdictName(verdict) << "\",\n";
    out << "  \"admitted\": " << (admitted ? "true" : "false") << ",\n";
    out << "  \"imageSize\": " << imageSize << ",\n";
    out << "  \"summary\": \"" << jsonEscape(summary) << "\",\n";
    out << "  \"counts\": {\"critical\": " << criticalCount
        << ", \"warning\": " << warningCount
        << ", \"issues\": " << issues.size() << "},\n";
    out << "  \"header\": {\n";
    out << "    \"magic\": \"" << hexU64(header.magic) << "\",\n";
    out << "    \"magicOk\": " << (header.magicOk ? "true" : "false") << ",\n";
    out << "    \"version\": " << header.version << ",\n";
    out << "    \"flags\": " << header.flags << ",\n";
    out << "    \"capacitySectors\": " << header.capacity << ",\n";
    out << "    \"grainSizeSectors\": " << header.grainSize << ",\n";
    out << "    \"descriptorOffsetSectors\": " << header.descriptorOffset << ",\n";
    out << "    \"descriptorSizeSectors\": " << header.descriptorSize << ",\n";
    out << "    \"numGTEsPerGT\": " << header.numGTEsPerGT << ",\n";
    out << "    \"rgdOffsetSectors\": " << header.rgdOffset << ",\n";
    out << "    \"gdOffsetSectors\": " << header.gdOffset << ",\n";
    out << "    \"overHeadSectors\": " << header.overHead << ",\n";
    out << "    \"compressAlgorithm\": " << header.compressAlgorithm << ",\n";
    out << "    \"gdEntryCount\": " << header.gdEntryCount << ",\n";
    out << "    \"gtSectorCount\": " << header.gtSectorCount << ",\n";
    out << "    \"gdSectorCount\": " << header.gdSectorCount << "\n";
    out << "  },\n";
    out << "  \"chain\": {\"hasParentHint\": " << (chain.hasParentHint ? "true" : "false")
        << ", \"rootCid\": \"" << hexU64(chain.rootCid)
        << "\", \"rootParentCid\": \"" << hexU64(chain.rootParentCid)
        << "\", \"validatedDepth\": " << chain.validatedDepth << ", \"walkedHints\": [";
    for (std::size_t i = 0; i < chain.walkedHints.size(); ++i) {
        if (i) out << ", ";
        out << '"' << jsonEscape(chain.walkedHints[i]) << '"';
    }
    out << "]},\n";
    out << "  \"regions\": [\n";
    for (std::size_t i = 0; i < regions.size(); ++i) {
        const RegionInfo& region = regions[i];
        out << "    {\"name\": \"" << jsonEscape(region.name) << "\", \"sectorStart\": "
            << region.sectorStart << ", \"sectorCount\": " << region.sectorCount
            << ", \"byteStart\": " << region.byteStart << ", \"byteLength\": "
            << region.byteLength << "}";
        if (i + 1 < regions.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";
    out << "  \"scan\": {\"gtEntriesScanned\": " << gtEntriesScanned
        << ", \"grainAllocations\": " << grainAllocations
        << ", \"aliasCount\": " << aliasCount << "},\n";
    out << "  \"issues\": [\n";
    for (std::size_t i = 0; i < issues.size(); ++i) {
        const Issue& issue = issues[i];
        out << "    {\"code\": \"" << codeName(issue.code) << "\", \"type\": \""
            << codeType(issue.code) << "\", \"severity\": \""
            << severityName(issue.severity) << "\", \"message\": \""
            << jsonEscape(issue.message) << "\", \"source\": \""
            << jsonEscape(issue.source) << "\", \"offset\": " << issue.offset
            << ", \"sector\": " << issue.sector
            << ", \"detail\": \"" << jsonEscape(issue.detail) << "\"}";
        if (i + 1 < issues.size()) out << ",";
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
    return out.str();
}

std::string AuditReport::toText() const {
    std::ostringstream out;
    out << "VMDK audit verdict: " << verdictName(verdict)
        << " (critical=" << criticalCount << ", warning=" << warningCount
        << ", imageSize=" << imageSize << ")\n";
    out << summary << "\n";
    for (const Issue& issue : issues) {
        out << '[' << severityName(issue.severity) << "] " << codeName(issue.code)
            << " (" << codeType(issue.code) << ")\n";
        out << "  message: " << issue.message << "\n";
        out << "  evidence: source=" << issue.source << " offset=" << issue.offset
            << " (0x" << std::hex << issue.offset << std::dec << ")"
            << " sector=" << issue.sector << "\n";
        if (!issue.detail.empty()) {
            out << "  detail: " << issue.detail << "\n";
        }
    }
    if (issues.empty()) {
        out << "No security findings; image passed static admission checks.\n";
    }
    return out.str();
}

const ChainEntry* ParentChainTable::findByHint(const std::string& hint) const {
    if (hint.empty()) {
        return nullptr;
    }
    for (const ChainEntry& entry : entries) {
        if (entry.hint == hint) {
            return &entry;
        }
    }
    auto basenameOf = [](const std::string& path) {
        std::size_t pos = path.find_last_of("/\\");
        return pos == std::string::npos ? path : path.substr(pos + 1);
    };
    const std::string wantedBase = basenameOf(hint);
    for (const ChainEntry& entry : entries) {
        if (basenameOf(entry.hint) == wantedBase) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace vmdk_audit
