#include <openexr_guard/openexr_guard.hpp>

#include <fstream>
#include <sstream>

namespace openexr_guard {

const char* codeName(Code code) {
    switch (code) {
    case Code::None: return "None";
    case Code::FileTooShort: return "FileTooShort";
    case Code::MagicMismatch: return "MagicMismatch";
    case Code::UnsupportedFileVersion: return "UnsupportedFileVersion";
    case Code::UnknownVersionFlag: return "UnknownVersionFlag";
    case Code::VersionFlagConflict: return "VersionFlagConflict";
    case Code::MultiPartHeaderTerminatorMissing:
        return "MultiPartHeaderTerminatorMissing";
    case Code::MultiPartMissingRequiredAttribute:
        return "MultiPartMissingRequiredAttribute";
    case Code::DeepFlagWithoutDeepPart: return "DeepFlagWithoutDeepPart";
    case Code::DeepPartWithoutDeepFlag: return "DeepPartWithoutDeepFlag";
    case Code::PartNameDuplicate: return "PartNameDuplicate";
    case Code::AttributeNameNotTerminated:
        return "AttributeNameNotTerminated";
    case Code::AttributeTypeNotTerminated:
        return "AttributeTypeNotTerminated";
    case Code::AttributeLengthNegative: return "AttributeLengthNegative";
    case Code::AttributeLengthOutOfBounds:
        return "AttributeLengthOutOfBounds";
    case Code::DuplicateAttribute: return "DuplicateAttribute";
    case Code::TooManyAttributes: return "TooManyAttributes";
    case Code::MissingRequiredAttribute: return "MissingRequiredAttribute";
    case Code::AttributeValueSizeMismatch:
        return "AttributeValueSizeMismatch";
    case Code::InvalidChannelList: return "InvalidChannelList";
    case Code::DuplicateChannel: return "DuplicateChannel";
    case Code::UnknownCompression: return "UnknownCompression";
    case Code::LongAttributeNameWithoutFlag:
        return "LongAttributeNameWithoutFlag";
    case Code::InvalidTileDescriptor: return "InvalidTileDescriptor";
    case Code::InvalidLineOrder: return "InvalidLineOrder";
    case Code::WindowReversed: return "WindowReversed";
    case Code::WindowSpanOverflow: return "WindowSpanOverflow";
    case Code::PixelAreaOverflow: return "PixelAreaOverflow";
    case Code::PixelAreaLimitExceeded: return "PixelAreaLimitExceeded";
    case Code::DataWindowOutsideDisplay: return "DataWindowOutsideDisplay";
    case Code::ChunkCountOverflow: return "ChunkCountOverflow";
    case Code::ChunkCountLimitExceeded: return "ChunkCountLimitExceeded";
    case Code::OffsetTableTruncated: return "OffsetTableTruncated";
    case Code::ChunkCountAttributeInvalid:
        return "ChunkCountAttributeInvalid";
    case Code::OffsetOutOfBounds: return "OffsetOutOfBounds";
    case Code::OffsetPointsBeforeTables: return "OffsetPointsBeforeTables";
    case Code::OffsetTableReversed: return "OffsetTableReversed";
    case Code::OffsetEntryDuplicate: return "OffsetEntryDuplicate";
    case Code::ChunkRangeOverlap: return "ChunkRangeOverlap";
    case Code::ChunkPartIndexMismatch: return "ChunkPartIndexMismatch";
    case Code::ChunkHeaderTruncated: return "ChunkHeaderTruncated";
    case Code::ChunkSizeNegative: return "ChunkSizeNegative";
    case Code::ChunkDataOutOfBounds: return "ChunkDataOutOfBounds";
    case Code::ScanlineCoordinateOutOfRange:
        return "ScanlineCoordinateOutOfRange";
    case Code::ScanlineCoordinateSequenceMismatch:
        return "ScanlineCoordinateSequenceMismatch";
    case Code::TileCoordinateOutOfRange: return "TileCoordinateOutOfRange";
    case Code::TileCoordinateSequenceMismatch:
        return "TileCoordinateSequenceMismatch";
    case Code::ChunkDecompressedSizeTooLarge:
        return "ChunkDecompressedSizeTooLarge";
    case Code::ChunkDeclaredSizeInconsistent:
        return "ChunkDeclaredSizeInconsistent";
    case Code::FileTooLarge: return "FileTooLarge";
    case Code::IoError: return "IoError";
    }
    return "UnknownCode";
}

const char* severityName(Severity severity) {
    switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARN";
    case Severity::Error: return "ERROR";
    }
    return "?";
}

bool Report::accepted() const { return !hasErrors(); }

bool Report::hasErrors() const {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) return true;
    }
    return false;
}

bool Report::hasWarnings() const {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Warning) return true;
    }
    return false;
}

std::size_t Report::count(Severity severity) const {
    std::size_t result = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) ++result;
    }
    return result;
}

std::size_t Report::errorCount() const { return count(Severity::Error); }

std::size_t Report::warningCount() const {
    return count(Severity::Warning);
}

bool Report::hasCode(Code code) const {
    return findCode(code) != nullptr;
}

const Finding* Report::findCode(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) return &finding;
    }
    return nullptr;
}

std::string Report::text() const {
    std::ostringstream out;
    out << "OpenEXR static safety report\n";
    out << "  file size: " << fileSize << " bytes";
    if (magicValid) {
        out << " | version field: 0x" << std::hex << versionField
            << " (format v" << std::dec << versionNumber
            << ", flags 0x" << std::hex << flags << std::dec << ")";
    }
    out << "\n  parts: " << std::dec << parts.size()
        << (tablesParsed ? " | offset tables parsed"
                         : " | offset tables not reached");
    out << "\n";

    for (const Finding& finding : findings) {
        out << "  [" << severityName(finding.severity) << "] "
            << codeName(finding.code);
        if (finding.partIndex >= 0) {
            out << " (part " << finding.partIndex;
            if (finding.chunkIndex >= 0) {
                out << ", chunk " << finding.chunkIndex;
            }
            out << ")";
        }
        if (finding.offset != 0) {
            out << " @0x" << std::hex << finding.offset << std::dec;
        }
        out << ": " << finding.message << "\n";
    }

    out << std::dec << "  summary: " << errorCount() << " error(s), "
        << warningCount() << " warning(s), " << count(Severity::Info)
        << " info";
    if (findingsTruncated) out << " (findings truncated)";
    out << " -> verdict: " << (accepted() ? "ACCEPT" : "REJECT") << "\n";
    return out.str();
}

Report scanVector(const std::vector<std::uint8_t>& data,
                  const Config& config) {
    return scanBytes(data.data(), data.size(), config);
}

Report scanString(const std::string& data, const Config& config) {
    return scanBytes(reinterpret_cast<const std::uint8_t*>(data.data()),
                     data.size(), config);
}

Report scanFile(const std::string& path, const Config& config) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        Report report;
        Finding finding;
        finding.severity = Severity::Error;
        finding.code = Code::IoError;
        finding.message = "failed to open file '" + path + "'";
        report.findings.push_back(std::move(finding));
        return report;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    if (length < 0) {
        Report report;
        Finding finding;
        finding.severity = Severity::Error;
        finding.code = Code::IoError;
        finding.message = "failed to determine size of file '" + path + "'";
        report.findings.push_back(std::move(finding));
        return report;
    }

    const std::size_t size = static_cast<std::size_t>(length);
    Report oversized;
    oversized.fileSize = size;
    if (size > config.maxFileSize) {
        Finding finding;
        finding.severity = Severity::Error;
        finding.code = Code::FileTooLarge;
        finding.message = "file '" + path + "' is " + std::to_string(size) +
                          " bytes, exceeding maxFileSize " +
                          std::to_string(config.maxFileSize);
        oversized.findings.push_back(std::move(finding));
        return oversized;
    }

    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(size);
    if (size != 0) {
        file.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(size));
        if (!file) {
            Report report;
            Finding finding;
            finding.severity = Severity::Error;
            finding.code = Code::IoError;
            finding.message = "failed to read file '" + path + "'";
            report.findings.push_back(std::move(finding));
            return report;
        }
    }
    return scanBytes(buffer.data(), buffer.size(), config);
}

} // namespace openexr_guard
