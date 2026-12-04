#include "vhdx_audit/audit.hpp"

#include <fstream>
#include <sstream>

#include "vhdx_internal.hpp"

namespace vhdx_audit {

const char* codeName(Code code) noexcept {
    switch (code) {
        case Code::Ok: return "Ok";
        case Code::FileReadError: return "FileReadError";
        case Code::FileTruncated: return "FileTruncated";
        case Code::FileMagicBad: return "FileMagicBad";
        case Code::HeaderMagicBad: return "HeaderMagicBad";
        case Code::HeaderChecksumMismatch: return "HeaderChecksumMismatch";
        case Code::HeaderVersionUnsupported: return "HeaderVersionUnsupported";
        case Code::HeaderLogVersionInvalid: return "HeaderLogVersionInvalid";
        case Code::HeaderLogAlignmentInvalid: return "HeaderLogAlignmentInvalid";
        case Code::HeaderLogOverflow: return "HeaderLogOverflow";
        case Code::HeaderLogOutOfBounds: return "HeaderLogOutOfBounds";
        case Code::HeaderLogInvadesHeaderArea: return "HeaderLogInvadesHeaderArea";
        case Code::HeaderNoValidActive: return "HeaderNoValidActive";
        case Code::HeaderSequenceFork: return "HeaderSequenceFork";
        case Code::RegionTableMagicBad: return "RegionTableMagicBad";
        case Code::RegionTableChecksumMismatch: return "RegionTableChecksumMismatch";
        case Code::RegionEntryCountTooLarge: return "RegionEntryCountTooLarge";
        case Code::RegionEntryBadGuid: return "RegionEntryBadGuid";
        case Code::RegionOffsetMisaligned: return "RegionOffsetMisaligned";
        case Code::RegionLengthMisaligned: return "RegionLengthMisaligned";
        case Code::RegionOffsetOverflow: return "RegionOffsetOverflow";
        case Code::RegionOutOfBounds: return "RegionOutOfBounds";
        case Code::RegionInvadesHeaderArea: return "RegionInvadesHeaderArea";
        case Code::RegionOverlapsLog: return "RegionOverlapsLog";
        case Code::RegionOverlap: return "RegionOverlap";
        case Code::RegionDuplicateGuid: return "RegionDuplicateGuid";
        case Code::RegionTableNoValid: return "RegionTableNoValid";
        case Code::RegionMissingBat: return "RegionMissingBat";
        case Code::RegionMissingMetadata: return "RegionMissingMetadata";
        case Code::MetadataMagicBad: return "MetadataMagicBad";
        case Code::MetadataEntryCountTooLarge: return "MetadataEntryCountTooLarge";
        case Code::MetadataItemOffsetInvalid: return "MetadataItemOffsetInvalid";
        case Code::MetadataItemOutOfRegion: return "MetadataItemOutOfRegion";
        case Code::MetadataItemOverlap: return "MetadataItemOverlap";
        case Code::MetadataRequiredItemMissing: return "MetadataRequiredItemMissing";
        case Code::FileParametersBlockSizeInvalid: return "FileParametersBlockSizeInvalid";
        case Code::FileParametersFlagsReservedSet: return "FileParametersFlagsReservedSet";
        case Code::HasParentExternalDifferencing: return "HasParentExternalDifferencing";
        case Code::ParentLocatorMissing: return "ParentLocatorMissing";
        case Code::ParentHostPathLeak: return "ParentHostPathLeak";
        case Code::DiskSizeNotSectorAligned: return "DiskSizeNotSectorAligned";
        case Code::DiskSizeQuotaExceeded: return "DiskSizeQuotaExceeded";
        case Code::LogicalSectorSizeInvalid: return "LogicalSectorSizeInvalid";
        case Code::PhysicalSectorSizeInvalid: return "PhysicalSectorSizeInvalid";
        case Code::BatTruncatedForGeometry: return "BatTruncatedForGeometry";
        case Code::BatInvalidState: return "BatInvalidState";
        case Code::BatReservedBitsSet: return "BatReservedBitsSet";
        case Code::BatOffsetOutOfBounds: return "BatOffsetOutOfBounds";
        case Code::BatOverlapsProtectedStructure: return "BatOverlapsProtectedStructure";
        case Code::BatBitmapPresentOnNonDifferencing: return "BatBitmapPresentOnNonDifferencing";
        case Code::BatAliasDuplicateOffset: return "BatAliasDuplicateOffset";
        case Code::BatPhysicalOverlap: return "BatPhysicalOverlap";
    }
    return "Unknown";
}

const char* severityName(Severity severity) noexcept {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARN";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRIT";
    }
    return "?";
}

std::string Finding::describe() const {
    std::ostringstream out;
    out << '[' << severityName(severity) << "] " << codeName(code);
    if (!target.empty()) out << ' ' << target;
    if (offset != 0) out << " @0x" << std::hex << offset << std::dec;
    out << ": " << message;
    return out.str();
}

bool AuditReport::accepted() const noexcept {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error || finding.severity == Severity::Critical) {
            return false;
        }
    }
    return true;
}

const Finding* AuditReport::find(Code code) const noexcept {
    for (const Finding& finding : findings) {
        if (finding.code == code) return &finding;
    }
    return nullptr;
}

bool AuditReport::hasCode(Code code) const noexcept {
    return find(code) != nullptr;
}

std::string AuditReport::summary() const {
    std::ostringstream out;
    out << "VHDX admission audit: " << (accepted() ? "ACCEPTED" : "REJECTED")
        << " (" << findings.size() << " finding(s), fileSize=" << fileSize << ")\n";
    for (const Finding& finding : findings) {
        out << "  " << finding.describe() << '\n';
    }
    return out.str();
}

AuditReport auditBytes(const std::uint8_t* data, std::size_t size,
                      const AuditOptions& options) {
    AuditReport report;
    report.options = options;
    report.fileSize = size;

    detail::Image image(data, size);
    detail::validateFileMagic(image, report);
    detail::validateHeaders(image, report);
    detail::validateRegionTables(image, report);
    detail::auditMetadataAndBat(image, report);
    return report;
}

AuditReport auditBytes(const std::vector<std::uint8_t>& image,
                       const AuditOptions& options) {
    return auditBytes(image.data(), image.size(), options);
}

AuditReport auditFile(const std::string& path, const AuditOptions& options) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        AuditReport report;
        report.options = options;
        detail::addFinding(report, Code::FileReadError, Severity::Critical,
                           "cannot open VHDX image for reading: " + path, 0, path);
        return report;
    }

    const std::streamoff endPosition = file.tellg();
    if (endPosition < 0) {
        AuditReport report;
        report.options = options;
        detail::addFinding(report, Code::FileReadError, Severity::Critical,
                           "cannot determine VHDX image size: " + path, 0, path);
        return report;
    }

    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(endPosition));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(buffer.data()),
                   static_cast<std::streamsize>(buffer.size()))) {
        AuditReport report;
        report.options = options;
        detail::addFinding(report, Code::FileReadError, Severity::Critical,
                           "failed reading VHDX image bytes: " + path, 0, path);
        return report;
    }
    return auditBytes(buffer, options);
}

namespace detail {

void addFinding(AuditReport& report, Code code, Severity severity,
                std::string message, std::uint64_t offset, std::string target) {
    report.findings.push_back(Finding{code, severity, std::move(message),
                                     std::move(target), offset});
}

bool intervalsOverlap(std::uint64_t startA, std::uint64_t lengthA,
                     std::uint64_t startB, std::uint64_t lengthB) {
    if (lengthA == 0 || lengthB == 0) return false;
    const std::uint64_t endA = startA + lengthA;  // callers guard overflow
    const std::uint64_t endB = startB + lengthB;
    return startA < endB && startB < endA;
}

}  // namespace detail

}  // namespace vhdx_audit
