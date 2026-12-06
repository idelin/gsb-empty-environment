#include "cbfs_audit/cbfs_audit.hpp"

#include <fstream>
#include <iomanip>
#include <sstream>

namespace cbfs_audit {

const char* findingCodeName(FindingCode code) noexcept {
    switch (code) {
        case FindingCode::IoError: return "CBFS_IO_ERROR";
        case FindingCode::ImageTooSmall: return "CBFS_IMAGE_TOO_SMALL";
        case FindingCode::HeaderNotFound: return "CBFS_HEADER_NOT_FOUND";
        case FindingCode::HeaderMagicMismatch: return "CBFS_HEADER_MAGIC_MISMATCH";
        case FindingCode::HeaderVersionUnsupported: return "CBFS_HEADER_VERSION_UNSUPPORTED";
        case FindingCode::HeaderTruncated: return "CBFS_HEADER_TRUNCATED";
        case FindingCode::HeaderOffsetOutOfBounds: return "CBFS_HEADER_OFFSET_OUT_OF_BOUNDS";
        case FindingCode::HeaderPointerSelfReference: return "CBFS_HEADER_POINTER_SELF_REFERENCE";
        case FindingCode::HeaderPointerOutOfBounds: return "CBFS_HEADER_POINTER_OUT_OF_BOUNDS";
        case FindingCode::HeaderFieldInvalid: return "CBFS_HEADER_FIELD_INVALID";
        case FindingCode::HeaderAlignmentNonPowerOfTwo: return "CBFS_HEADER_ALIGNMENT_NON_POWER_OF_TWO";
        case FindingCode::HeaderRomSizeMismatch: return "CBFS_HEADER_ROMSIZE_MISMATCH";
        case FindingCode::FileHeaderTruncated: return "CBFS_FILE_HEADER_TRUNCATED";
        case FindingCode::FileMagicMismatch: return "CBFS_FILE_MAGIC_MISMATCH";
        case FindingCode::FileRangeWrap: return "CBFS_FILE_RANGE_WRAP";
        case FindingCode::FileRangeOutOfBounds: return "CBFS_FILE_RANGE_OUT_OF_BOUNDS";
        case FindingCode::FileMetadataOffsetInvalid: return "CBFS_FILE_METADATA_OFFSET_INVALID";
        case FindingCode::WalkZeroStep: return "CBFS_WALK_ZERO_STEP";
        case FindingCode::WalkBackward: return "CBFS_WALK_BACKWARD";
        case FindingCode::WalkLoopLimit: return "CBFS_WALK_LOOP_LIMIT";
        case FindingCode::FilenameUnterminated: return "CBFS_FILENAME_UNTERMINATED";
        case FindingCode::FilenamePathTraversal: return "CBFS_FILENAME_PATH_TRAVERSAL";
        case FindingCode::AttributeOffsetInvalid: return "CBFS_ATTRIBUTE_OFFSET_INVALID";
        case FindingCode::AttributeChainCycle: return "CBFS_ATTRIBUTE_CHAIN_CYCLE";
        case FindingCode::AttributeLengthOutOfRange: return "CBFS_ATTRIBUTE_LENGTH_OUT_OF_RANGE";
        case FindingCode::AttributeTruncated: return "CBFS_ATTRIBUTE_TRUNCATED";
        case FindingCode::AttributeLengthInvalid: return "CBFS_ATTRIBUTE_LENGTH_INVALID";
        case FindingCode::AttributeAlignment: return "CBFS_ATTRIBUTE_ALIGNMENT";
        case FindingCode::StageHeaderTruncated: return "CBFS_STAGE_HEADER_TRUNCATED";
        case FindingCode::StageLengthOutOfRange: return "CBFS_STAGE_LENGTH_OUT_OF_RANGE";
        case FindingCode::StageCompressionUnknown: return "CBFS_STAGE_COMPRESSION_UNKNOWN";
        case FindingCode::PayloadOverlap: return "CBFS_PAYLOAD_OVERLAP";
        case FindingCode::CompressionBomb: return "CBFS_COMPRESSION_BOMB";
    }
    return "CBFS_UNKNOWN";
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

bool AuditResult::hasCode(FindingCode code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t AuditResult::countCode(FindingCode code) const {
    std::size_t count = 0;
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            ++count;
        }
    }
    return count;
}

bool AuditResult::hasBlockers() const {
    for (const Finding& finding : findings) {
        if (finding.severity >= Severity::Error) {
            return true;
        }
    }
    return false;
}

namespace {

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setfill('0') << std::setw(0) << value;
    return out.str();
}

const char* flavorName(HeaderFlavor flavor) {
    switch (flavor) {
        case HeaderFlavor::ModernLara: return "LARA/modern";
        case HeaderFlavor::LegacyOrbc: return "ORBC/legacy";
        case HeaderFlavor::Unknown: return "unknown";
    }
    return "unknown";
}

const char* discoveryName(HeaderDiscoveryMethod method) {
    switch (method) {
        case HeaderDiscoveryMethod::Explicit: return "explicit";
        case HeaderDiscoveryMethod::TrailingPointer: return "trailing-pointer";
        case HeaderDiscoveryMethod::MagicScan: return "magic-scan";
        case HeaderDiscoveryMethod::None: return "none";
    }
    return "none";
}

std::string safeName(const std::string& name) {
    std::string result;
    result.reserve(name.size());
    for (char c : name) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (c == '\n' || c == '\r' || c == '\t' || uc < 0x20 || uc == 0x7F) {
            result += '?';
        } else {
            result.push_back(c);
        }
    }
    return result;
}

} // namespace

std::string AuditResult::report() const {
    std::ostringstream out;
    out << "CBFS static audit report\n";
    out << "image_size=" << image_size << " bytes\n";

    if (header.present) {
        out << "master_header: " << flavorName(header.flavor)
            << " version=" << hex64(header.version)
            << " @ " << hex64(header.image_offset)
            << " discovery=" << discoveryName(header.discovery) << '\n';
        out << "  region=[" << hex64(header.region_base) << ", "
            << hex64(header.region_base + header.region_size) << ")"
            << " align=" << header.align
            << " rom_size=" << header.rom_size
            << " bootblock_size=" << header.bootblock_size
            << " first_file_offset=" << header.first_file_offset << '\n';
        if (header.trailing_pointer_slot != 0 || header.trailing_pointer_value != 0) {
            out << "  trailing_pointer: slot=" << hex64(header.trailing_pointer_slot)
                << " value=" << hex64(header.trailing_pointer_value) << '\n';
        }
    } else {
        out << "master_header: not located\n";
    }

    out << "files=" << files.size() << '\n';
    for (const FileRecord& file : files) {
        out << "  - header=" << hex64(file.header_offset)
            << " type=" << hex64(file.type)
            << " name=\"" << safeName(file.name) << "\""
            << " data=[" << hex64(file.data_abs) << ", " << hex64(file.data_end_abs) << ")"
            << " len=" << file.data_length
            << " attrs=" << file.attributes.size();
        if (file.stage) {
            const StageInfo& stage = *file.stage;
            out << " stage{comp=" << stage.compression
                << " entry=" << hex64(stage.entry)
                << " load=" << hex64(stage.load)
                << " len=" << stage.length
                << " memlen=" << stage.memlen << '}';
        }
        out << '\n';
    }

    out << "findings=" << findings.size() << '\n';
    for (const Finding& finding : findings) {
        out << "  [" << severityName(finding.severity) << "] "
            << findingCodeName(finding.code)
            << " @ " << hex64(finding.offset) << ": " << finding.message << '\n';
    }

    out << "verdict=" << (accepted ? "PASS" : "REJECT") << '\n';
    return out.str();
}

AuditResult auditBuffer(const std::vector<std::uint8_t>& image,
                        const AuditOptions& options) {
    if (image.empty()) {
        return auditBytes(nullptr, 0, options);
    }
    return auditBytes(image.data(), image.size(), options);
}

AuditResult auditFile(const std::string& path, const AuditOptions& options) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        AuditResult result;
        result.accepted = false;
        result.findings.push_back({
            FindingCode::IoError, Severity::Error, 0,
            "cannot open image file: " + path});
        return result;
    }
    std::vector<std::uint8_t> image;
    stream.seekg(0, std::ios::end);
    const std::streamoff length = stream.tellg();
    if (length < 0) {
        AuditResult result;
        result.findings.push_back({
            FindingCode::IoError, Severity::Error, 0,
            "cannot determine image size: " + path});
        return result;
    }
    image.resize(static_cast<std::size_t>(length));
    stream.seekg(0, std::ios::beg);
    if (length > 0 && !stream.read(reinterpret_cast<char*>(image.data()), length)) {
        AuditResult result;
        result.findings.push_back({
            FindingCode::IoError, Severity::Error, 0,
            "failed to read image file: " + path});
        return result;
    }
    return auditBuffer(image, options);
}

} // namespace cbfs_audit
