#include "udif_guard/udif_guard.hpp"

#include <fstream>
#include <iterator>
#include <sstream>

namespace udif_guard {

AuditReport audit_file(const std::string& path,
                       const AuditOptions& options) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        AuditReport report;
        Finding finding;
        finding.code = FindingCode::FileReadError;
        finding.severity = Severity::Error;
        finding.message = "cannot open image file: " + path;
        finding.table_index = kInvalidIndex;
        finding.chunk_index = kInvalidIndex;
        report.findings.push_back(std::move(finding));
        report.safe = false;
        return report;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        AuditReport report;
        Finding finding;
        finding.code = FindingCode::FileReadError;
        finding.severity = Severity::Error;
        finding.message = "cannot determine image size: " + path;
        finding.table_index = kInvalidIndex;
        finding.chunk_index = kInvalidIndex;
        report.findings.push_back(std::move(finding));
        report.safe = false;
        return report;
    }
    file.seekg(0, std::ios::beg);

    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file.good()) {
            AuditReport report;
            Finding finding;
            finding.code = FindingCode::FileReadError;
            finding.severity = Severity::Error;
            finding.message = "failed reading image bytes: " + path;
            finding.table_index = kInvalidIndex;
            finding.chunk_index = kInvalidIndex;
            report.findings.push_back(std::move(finding));
            report.safe = false;
            return report;
        }
    }
    return audit_image(buffer, options);
}

}  // namespace udif_guard
