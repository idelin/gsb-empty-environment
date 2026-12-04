#include "hevc_guard/hevc_guard.hpp"

#include "nalu.hpp"
#include "parse_common.hpp"
#include "pps.hpp"
#include "slice.hpp"
#include "sps.hpp"
#include "syntax_model.hpp"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace hevc_guard {

const char* findingCodeName(FindingCode code) noexcept {
    switch (code) {
    case FindingCode::None: return "None";
    case FindingCode::EmptyInput: return "EmptyInput";
    case FindingCode::InputReadError: return "InputReadError";
    case FindingCode::NoStartCode: return "NoStartCode";
    case FindingCode::NaluHeaderTruncated: return "NaluHeaderTruncated";
    case FindingCode::ForbiddenZeroBit: return "ForbiddenZeroBit";
    case FindingCode::ReservedNalUnitType: return "ReservedNalUnitType";
    case FindingCode::NonBaseLayerId: return "NonBaseLayerId";
    case FindingCode::InvalidTemporalId: return "InvalidTemporalId";
    case FindingCode::IllegalEmulationPrevention: return "IllegalEmulationPrevention";
    case FindingCode::BareStartCodeInRbsp: return "BareStartCodeInRbsp";
    case FindingCode::BitstreamOverrun: return "BitstreamOverrun";
    case FindingCode::ExpGolombOverflow: return "ExpGolombOverflow";
    case FindingCode::InvalidSpsId: return "InvalidSpsId";
    case FindingCode::InvalidMaxSubLayersMinus1: return "InvalidMaxSubLayersMinus1";
    case FindingCode::InvalidChromaFormatIdc: return "InvalidChromaFormatIdc";
    case FindingCode::InvalidPictureWidth: return "InvalidPictureWidth";
    case FindingCode::InvalidPictureHeight: return "InvalidPictureHeight";
    case FindingCode::InvalidPictureDimensions: return "InvalidPictureDimensions";
    case FindingCode::InvalidCodingBlockSize: return "InvalidCodingBlockSize";
    case FindingCode::InvalidBitDepth: return "InvalidBitDepth";
    case FindingCode::ScalingListMatrixIndexOutOfRange:
        return "ScalingListMatrixIndexOutOfRange";
    case FindingCode::ScalingListCoefficientOutOfRange:
        return "ScalingListCoefficientOutOfRange";
    case FindingCode::TooManyShortTermRefPicSets:
        return "TooManyShortTermRefPicSets";
    case FindingCode::RefPicSetCountExceedsDpb:
        return "RefPicSetCountExceedsDpb";
    case FindingCode::InvalidRefRpsIndex: return "InvalidRefRpsIndex";
    case FindingCode::MalformedSps: return "MalformedSps";
    case FindingCode::InvalidPpsId: return "InvalidPpsId";
    case FindingCode::DanglingSpsReference: return "DanglingSpsReference";
    case FindingCode::TileGridOverflow: return "TileGridOverflow";
    case FindingCode::InvalidInitQp: return "InvalidInitQp";
    case FindingCode::MalformedPps: return "MalformedPps";
    case FindingCode::DanglingPpsReference: return "DanglingPpsReference";
    case FindingCode::SliceAddressOutOfRange: return "SliceAddressOutOfRange";
    case FindingCode::MalformedSliceHeader: return "MalformedSliceHeader";
    }
    return "Unknown";
}

Severity defaultSeverity(FindingCode code) noexcept {
    switch (code) {
    case FindingCode::NonBaseLayerId:
        return Severity::Info;
    case FindingCode::ReservedNalUnitType:
        return Severity::Warning;
    case FindingCode::None:
    case FindingCode::EmptyInput:
    case FindingCode::InputReadError:
    case FindingCode::NoStartCode:
    case FindingCode::NaluHeaderTruncated:
    case FindingCode::ForbiddenZeroBit:
    case FindingCode::InvalidTemporalId:
    case FindingCode::IllegalEmulationPrevention:
    case FindingCode::BareStartCodeInRbsp:
    case FindingCode::BitstreamOverrun:
    case FindingCode::ExpGolombOverflow:
    case FindingCode::InvalidSpsId:
    case FindingCode::InvalidMaxSubLayersMinus1:
    case FindingCode::InvalidChromaFormatIdc:
    case FindingCode::InvalidPictureWidth:
    case FindingCode::InvalidPictureHeight:
    case FindingCode::InvalidPictureDimensions:
    case FindingCode::InvalidCodingBlockSize:
    case FindingCode::InvalidBitDepth:
    case FindingCode::ScalingListMatrixIndexOutOfRange:
    case FindingCode::ScalingListCoefficientOutOfRange:
    case FindingCode::TooManyShortTermRefPicSets:
    case FindingCode::RefPicSetCountExceedsDpb:
    case FindingCode::InvalidRefRpsIndex:
    case FindingCode::MalformedSps:
    case FindingCode::InvalidPpsId:
    case FindingCode::DanglingSpsReference:
    case FindingCode::TileGridOverflow:
    case FindingCode::InvalidInitQp:
    case FindingCode::MalformedPps:
    case FindingCode::DanglingPpsReference:
    case FindingCode::SliceAddressOutOfRange:
    case FindingCode::MalformedSliceHeader:
        return Severity::Error;
    }
    return Severity::Error;
}

const char* severityName(Severity severity) noexcept {
    switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARN";
    case Severity::Error: return "ERROR";
    }
    return "UNKNOWN";
}

bool AnalysisResult::ok() const { return errorCount() == 0; }

bool AnalysisResult::has(FindingCode code) const {
    return first(code) != nullptr;
}

const Finding* AnalysisResult::first(FindingCode code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

std::size_t AnalysisResult::count(FindingCode code) const {
    std::size_t result = 0;
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            ++result;
        }
    }
    return result;
}

std::size_t AnalysisResult::errorCount() const {
    std::size_t result = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) {
            ++result;
        }
    }
    return result;
}

std::size_t AnalysisResult::warningCount() const {
    std::size_t result = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Warning) {
            ++result;
        }
    }
    return result;
}

std::size_t AnalysisResult::infoCount() const {
    std::size_t result = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Info) {
            ++result;
        }
    }
    return result;
}

namespace {

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        const auto uc = static_cast<unsigned char>(ch);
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
                char buffer[7];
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

}  // namespace

std::string AnalysisResult::reportText() const {
    std::ostringstream out;
    out << "hevc_guard analysis: " << nalus.size() << " NALU(s), "
        << findings.size() << " finding(s) (" << errorCount()
        << " error, " << warningCount() << " warning, " << infoCount()
        << " info)\n";
    for (const Finding& finding : findings) {
        out << '[' << severityName(finding.severity) << "] "
            << finding.codeName;
        if (finding.naluType >= 0) {
            out << " (NALU#" << finding.naluIndex << ", type="
                << finding.naluType;
            if (finding.inputOffset != 0 || finding.naluIndex != 0) {
                out << ", offset=" << finding.inputOffset;
            }
            out << ')';
        }
        if (!finding.location.empty()) {
            out << " @ " << finding.location;
        }
        out << "\n    " << finding.message << '\n';
    }
    return out.str();
}

std::string AnalysisResult::toJson() const {
    std::ostringstream out;
    out << '{';
    out << "\"ok\":" << (ok() ? "true" : "false") << ',';
    out << "\"naluCount\":" << nalus.size() << ',';
    out << "\"spsCount\":" << spsCount << ',';
    out << "\"ppsCount\":" << ppsCount << ',';
    out << "\"sliceCount\":" << sliceCount << ',';
    out << "\"hasIdr\":" << (hasIdr ? "true" : "false") << ',';
    out << "\"errorCount\":" << errorCount() << ',';
    out << "\"warningCount\":" << warningCount() << ',';
    out << "\"infoCount\":" << infoCount() << ",\"findings\":[";
    for (std::size_t i = 0; i < findings.size(); ++i) {
        const Finding& f = findings[i];
        if (i != 0) {
            out << ',';
        }
        out << '{';
        out << "\"code\":\"" << jsonEscape(f.codeName) << "\",";
        out << "\"severity\":\"" << severityName(f.severity) << "\",";
        out << "\"message\":\"" << jsonEscape(f.message) << "\",";
        out << "\"location\":\"" << jsonEscape(f.location) << "\",";
        if (f.naluIndex == static_cast<std::size_t>(-1)) {
            out << "\"naluIndex\":null,";
        } else {
            out << "\"naluIndex\":" << f.naluIndex << ',';
        }
        out << "\"naluType\":" << f.naluType << ',';
        out << "\"inputOffset\":" << f.inputOffset << ',';
        out << "\"bitOffset\":" << f.bitOffset;
        out << '}';
    }
    out << "]}";
    return out.str();
}

AnalysisResult Analyzer::analyze(const std::uint8_t* data,
                               std::size_t size) const {
    AnalysisResult result;
    if (data == nullptr || size == 0) {
        Finding finding;
        finding.code = FindingCode::EmptyInput;
        finding.severity = Severity::Error;
        finding.codeName = findingCodeName(finding.code);
        finding.message = "empty Annex-B input";
        result.findings.push_back(std::move(finding));
        return result;
    }

    std::vector<Finding> findings;
    const std::vector<detail::StartCode> startCodes =
        detail::scanStartCodes(data, size);
    if (startCodes.empty()) {
        detail::ParseContext ctx(findings, 0, -1, 0);
        ctx.report(FindingCode::NoStartCode,
                   "no Annex-B start code prefix (00 00 01 or 00 00 00 01) "
                   "found in input");
        result.findings = std::move(findings);
        return result;
    }

    detail::SpsTable spsTable;
    detail::PpsTable ppsTable;

    for (std::size_t naluIndex = 0; naluIndex < startCodes.size();
         ++naluIndex) {
        const detail::StartCode& start = startCodes[naluIndex];
        const std::size_t regionEnd =
            (naluIndex + 1 < startCodes.size())
                ? startCodes[naluIndex + 1].offset
                : size;
        const std::size_t headerOffset = start.offset + start.length;

        NaluRecord record;
        record.index = naluIndex;
        record.startCodeOffset = start.offset;
        record.startCodeLength = start.length;
        record.headerOffset = headerOffset;
        record.length = (regionEnd >= headerOffset)
                            ? regionEnd - headerOffset
                            : 0;

        detail::ParseContext ctx(findings, naluIndex, -1, headerOffset);

        if (record.length < 2) {
            ctx.report(FindingCode::NaluHeaderTruncated,
                       "NALU at input offset " +
                           std::to_string(start.offset) +
                           " has only " + std::to_string(record.length) +
                           " byte(s) after its start code; a 2-byte NAL "
                           "header is required");
            result.nalus.push_back(record);
            continue;
        }

        detail::decodeNaluHeader(data + headerOffset, record.length, record);
        ctx.naluType = static_cast<int>(record.nalUnitType);

        if (record.forbiddenZeroBit != 0) {
            ctx.report(FindingCode::ForbiddenZeroBit,
                       "forbidden_zero_bit is 1 in NALU type " +
                           std::to_string(record.nalUnitType) +
                           " (must be 0)");
        }
        if (record.nuhTemporalIdPlus1 == 0) {
            ctx.report(FindingCode::InvalidTemporalId,
                       "nuh_temporal_id_plus1 is 0 in NALU type " +
                           std::to_string(record.nalUnitType) +
                           " (it must be in 1..7)");
        }
        if (record.nuhLayerId != 0) {
            ctx.report(FindingCode::NonBaseLayerId,
                       "nuh_layer_id=" + std::to_string(record.nuhLayerId) +
                           " indicates a non-base layer (base layer id is 0)");
        }

        // Reserved / unspecified NAL unit types outside the ranges this
        // analyzer understands. VCL slice types 0..21 are dispatched below.
        const unsigned type = record.nalUnitType;
        const bool definedType =
            type <= 21 || (type >= 32 && type <= 40);
        if (!definedType) {
            ctx.report(FindingCode::ReservedNalUnitType,
                       "nal_unit_type=" + std::to_string(type) +
                           " is reserved or unspecified in ITU-T H.265");
        }

        const std::uint8_t* payload = data + headerOffset + 2;
        const std::size_t payloadSize = record.length - 2;
        std::vector<std::uint8_t> rbsp =
            detail::unescapeRbsp(payload, payloadSize, ctx);
        detail::auditBareStartCode(rbsp, ctx);

        result.nalus.push_back(record);

        if (rbsp.empty()) {
            continue;
        }

        switch (record.nalUnitType) {
        case 33: {  // SPS_NUT
            detail::SpsInfo sps;
            sps.naluIndex = naluIndex;
            detail::parseSps(rbsp.data(), rbsp.size(), ctx, sps);
            ++result.spsCount;
            if (sps.spsIdDecoded) {
                spsTable[sps.spsId] = std::move(sps);
            }
            break;
        }
        case 34: {  // PPS_NUT
            detail::PpsInfo pps;
            pps.naluIndex = naluIndex;
            detail::parsePps(rbsp.data(), rbsp.size(), ctx, spsTable, pps);
            ++result.ppsCount;
            if (pps.ppsIdDecoded) {
                ppsTable[pps.ppsId] = std::move(pps);
            }
            break;
        }
        default:
            if (record.nalUnitType <= 21) {  // VCL slice segment headers
                detail::SliceInfo slice;
                slice.naluIndex = naluIndex;
                detail::parseSliceHeader(rbsp.data(), rbsp.size(), ctx,
                                         record.nalUnitType, spsTable,
                                         ppsTable, slice);
                ++result.sliceCount;
                if (record.nalUnitType == 19 || record.nalUnitType == 20) {
                    result.hasIdr = true;
                }
            }
            break;
        }
    }

    result.findings = std::move(findings);
    return result;
}

AnalysisResult Analyzer::analyze(const std::vector<std::uint8_t>& data) const {
    return analyze(data.empty() ? nullptr : data.data(), data.size());
}

AnalysisResult Analyzer::analyzeFile(const std::string& path) const {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        AnalysisResult result;
        Finding finding;
        finding.code = FindingCode::InputReadError;
        finding.severity = Severity::Error;
        finding.codeName = findingCodeName(finding.code);
        finding.message = "failed to open input file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    const std::streamsize length = file.tellg();
    if (length < 0) {
        AnalysisResult result;
        Finding finding;
        finding.code = FindingCode::InputReadError;
        finding.severity = Severity::Error;
        finding.codeName = findingCodeName(finding.code);
        finding.message = "failed to determine size of input file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    file.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0 &&
        !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        AnalysisResult result;
        Finding finding;
        finding.code = FindingCode::InputReadError;
        finding.severity = Severity::Error;
        finding.codeName = findingCodeName(finding.code);
        finding.message = "failed to read input file: " + path;
        result.findings.push_back(std::move(finding));
        return result;
    }
    return analyze(buffer);
}

AnalysisResult analyzeAnnexB(const std::uint8_t* data, std::size_t size) {
    return Analyzer{}.analyze(data, size);
}

AnalysisResult analyzeAnnexB(const std::vector<std::uint8_t>& data) {
    return Analyzer{}.analyze(data);
}

}  // namespace hevc_guard
