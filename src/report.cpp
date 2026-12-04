#include "cramfs_guard/cramfs_guard.hpp"

#include <cstdio>
#include <iomanip>
#include <sstream>

namespace cramfs_guard {

const char* issueCodeName(IssueCode code) {
    switch (code) {
        case IssueCode::None: return "None";
        case IssueCode::ImageTooShort: return "ImageTooShort";
        case IssueCode::BadMagic: return "BadMagic";
        case IssueCode::BadSignature: return "BadSignature";
        case IssueCode::DeclaredSizeMismatch: return "DeclaredSizeMismatch";
        case IssueCode::CrcMismatch: return "CrcMismatch";
        case IssueCode::RootInodeInvalid: return "RootInodeInvalid";
        case IssueCode::OffsetOutOfBounds: return "OffsetOutOfBounds";
        case IssueCode::InodeTruncated: return "InodeTruncated";
        case IssueCode::NameTruncated: return "NameTruncated";
        case IssueCode::EmptyName: return "EmptyName";
        case IssueCode::ChildIntervalOverlap: return "ChildIntervalOverlap";
        case IssueCode::DirectoryCycle: return "DirectoryCycle";
        case IssueCode::RecursionDepthExceeded: return "RecursionDepthExceeded";
        case IssueCode::BlockTableOutOfBounds: return "BlockTableOutOfBounds";
        case IssueCode::BlockPointerOutOfRange: return "BlockPointerOutOfRange";
        case IssueCode::BlockPointerNotMonotonic: return "BlockPointerNotMonotonic";
        case IssueCode::BlockSpanInvalid: return "BlockSpanInvalid";
        case IssueCode::DataBlockOverlap: return "DataBlockOverlap";
        case IssueCode::HighCompressionRatio: return "HighCompressionRatio";
        case IssueCode::SymlinkTargetTruncated: return "SymlinkTargetTruncated";
        case IssueCode::SymlinkTargetInvalid: return "SymlinkTargetInvalid";
        case IssueCode::SymlinkEscape: return "SymlinkEscape";
        case IssueCode::UnsupportedInodeType: return "UnsupportedInodeType";
        case IssueCode::ZeroSizeOffsetMismatch: return "ZeroSizeOffsetMismatch";
        case IssueCode::IoError: return "IoError";
    }
    return "Unknown";
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARNING";
        case Severity::Error: return "ERROR";
    }
    return "?";
}

bool Report::has(IssueCode code) const {
    return find(code) != nullptr;
}

const Issue* Report::find(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) return &issue;
    }
    return nullptr;
}

int Report::countBySeverity(Severity severity) const {
    int count = 0;
    for (const Issue& issue : issues) {
        if (issue.severity == severity) ++count;
    }
    return count;
}

int Report::errorCount() const { return countBySeverity(Severity::Error); }
int Report::warningCount() const { return countBySeverity(Severity::Warning); }
int Report::infoCount() const { return countBySeverity(Severity::Info); }

bool Report::acceptable(bool warningsAsErrors) const {
    if (errorCount() != 0) return false;
    if (warningsAsErrors && warningCount() != 0) return false;
    return true;
}

namespace {

std::string escapeJson(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned char>(ch));
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string hexOffset(std::uint64_t offset) {
    std::ostringstream stream;
    stream << "0x" << std::hex << offset;
    return stream.str();
}

}  // namespace

std::string Report::toText() const {
    std::ostringstream out;
    out << "CramFS static security validation report\n";
    out << "  image bytes      : " << stats.imageBytes << "\n";
    out << "  declared size    : " << stats.declaredSize << "\n";
    out << "  superblock CRC   : " << (crcOk ? "verified" : "not verified")
        << "\n";
    out << "  traversal        : " << (completed ? "completed" : "aborted early")
        << "\n";
    out << "  result           : "
        << (acceptable(false) ? "PASS (no errors)" : "FAIL (" +
            std::to_string(errorCount()) + " error(s))")
        << "  warnings=" << warningCount() << " info=" << infoCount() << "\n";

    for (const Issue& issue : issues) {
        out << "  [" << severityName(issue.severity) << "] "
            << issueCodeName(issue.code)
            << " path=" << (issue.path.empty() ? "<root>" : issue.path)
            << " offset=" << hexOffset(issue.offset) << "\n";
        out << "      " << issue.message << "\n";
    }

    out << "  stats: inodes=" << stats.inodeRecordsVisited
        << " dirs=" << stats.directories
        << " regular=" << stats.regularFiles
        << " symlinks=" << stats.symlinks
        << " special=" << stats.specialFiles
        << " blockPointers=" << stats.blockPointers
        << " dataBlocks=" << stats.dataBlocks
        << " highRatioBlocks=" << stats.highRatioBlocks
        << " maxRatio=" << std::fixed << std::setprecision(1)
        << stats.maxCompressionRatio << "x"
        << " maxDepth=" << stats.maxDepthReached << "\n";
    return out.str();
}

std::string Report::toJson() const {
    std::ostringstream out;
    out << "{\n";
    out << "  \"passed\": " << (acceptable(false) ? "true" : "false") << ",\n";
    out << "  \"completed\": " << (completed ? "true" : "false") << ",\n";
    out << "  \"crcOk\": " << (crcOk ? "true" : "false") << ",\n";
    out << "  \"errorCount\": " << errorCount() << ",\n";
    out << "  \"warningCount\": " << warningCount() << ",\n";
    out << "  \"infoCount\": " << infoCount() << ",\n";
    out << "  \"stats\": {\n";
    out << "    \"imageBytes\": " << stats.imageBytes << ",\n";
    out << "    \"declaredSize\": " << stats.declaredSize << ",\n";
    out << "    \"inodeRecordsVisited\": " << stats.inodeRecordsVisited << ",\n";
    out << "    \"directories\": " << stats.directories << ",\n";
    out << "    \"regularFiles\": " << stats.regularFiles << ",\n";
    out << "    \"symlinks\": " << stats.symlinks << ",\n";
    out << "    \"specialFiles\": " << stats.specialFiles << ",\n";
    out << "    \"blockPointers\": " << stats.blockPointers << ",\n";
    out << "    \"dataBlocks\": " << stats.dataBlocks << ",\n";
    out << "    \"highRatioBlocks\": " << stats.highRatioBlocks << ",\n";
    out << "    \"maxCompressionRatio\": " << stats.maxCompressionRatio << ",\n";
    out << "    \"maxDepthReached\": " << stats.maxDepthReached << "\n";
    out << "  },\n";
    out << "  \"issues\": [\n";
    for (std::size_t i = 0; i < issues.size(); ++i) {
        const Issue& issue = issues[i];
        out << "    {\"code\":\"" << issueCodeName(issue.code) << "\", "
            << "\"severity\":\"" << severityName(issue.severity) << "\", "
            << "\"path\":\"" << escapeJson(issue.path) << "\", "
            << "\"offset\":" << issue.offset << ", "
            << "\"message\":\"" << escapeJson(issue.message) << "\"}";
        out << (i + 1 == issues.size() ? "\n" : ",\n");
    }
    out << "  ]\n";
    out << "}\n";
    return out.str();
}

}  // namespace cramfs_guard
