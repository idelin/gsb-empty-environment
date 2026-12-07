#include "pef_security/pef.hpp"
#include "pef_detail.hpp"
#include "pef_reloc.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>

namespace pef {

using detail::BeReader;
using detail::addAlert;
using detail::be16;
using detail::be32;
using detail::fourCcName;
using detail::makeAlert;

// ---------------------------------------------------------------------------
// Metadata / reporting
// ---------------------------------------------------------------------------

const char* alertCodeName(AlertCode code) noexcept {
    switch (code) {
        case AlertCode::None: return "None";
        case AlertCode::TruncatedContainerHeader: return "TruncatedContainerHeader";
        case AlertCode::BadMagicTag1: return "BadMagicTag1";
        case AlertCode::BadMagicTag2: return "BadMagicTag2";
        case AlertCode::UnsupportedArchitecture: return "UnsupportedArchitecture";
        case AlertCode::UnsupportedFormatVersion: return "UnsupportedFormatVersion";
        case AlertCode::SectionTableTruncated: return "SectionTableTruncated";
        case AlertCode::InstantiatedCountExceedsTotal: return "InstantiatedCountExceedsTotal";
        case AlertCode::InvalidAlignment: return "InvalidAlignment";
        case AlertCode::ReservedHeaderFieldNonZero: return "ReservedHeaderFieldNonZero";
        case AlertCode::UnknownSectionKind: return "UnknownSectionKind";
        case AlertCode::InvalidShareKind: return "InvalidShareKind";
        case AlertCode::SectionRangeIntegerOverflow: return "SectionRangeIntegerOverflow";
        case AlertCode::SectionRangeOutOfFile: return "SectionRangeOutOfFile";
        case AlertCode::SectionDataOverlapsMetadata: return "SectionDataOverlapsMetadata";
        case AlertCode::SectionOverlap: return "SectionOverlap";
        case AlertCode::PackedSizeExceedsUnpacked: return "PackedSizeExceedsUnpacked";
        case AlertCode::UnpackedSizeExceedsTotal: return "UnpackedSizeExceedsTotal";
        case AlertCode::WritableExecutableSection: return "WritableExecutableSection";
        case AlertCode::SectionShareContradiction: return "SectionShareContradiction";
        case AlertCode::LoaderSectionMissing: return "LoaderSectionMissing";
        case AlertCode::LoaderHeaderTruncated: return "LoaderHeaderTruncated";
        case AlertCode::LoaderRoutineSectionOutOfRange: return "LoaderRoutineSectionOutOfRange";
        case AlertCode::ImportLibraryTableOutOfBounds: return "ImportLibraryTableOutOfBounds";
        case AlertCode::ImportSymbolTableOutOfBounds: return "ImportSymbolTableOutOfBounds";
        case AlertCode::RelocHeaderTableOutOfBounds: return "RelocHeaderTableOutOfBounds";
        case AlertCode::ImportLibrarySymbolRange: return "ImportLibrarySymbolRange";
        case AlertCode::LoaderStringOffsetOutOfBounds: return "LoaderStringOffsetOutOfBounds";
        case AlertCode::RelocAreaOffsetOutOfBounds: return "RelocAreaOffsetOutOfBounds";
        case AlertCode::RelocHeaderSectionOutOfRange: return "RelocHeaderSectionOutOfRange";
        case AlertCode::RelocStreamOutOfBounds: return "RelocStreamOutOfBounds";
        case AlertCode::RelocInstrOffsetMismatch: return "RelocInstrOffsetMismatch";
        case AlertCode::RelocStreamMisaligned: return "RelocStreamMisaligned";
        case AlertCode::PidataTruncatedInstruction: return "PidataTruncatedInstruction";
        case AlertCode::PidataTruncatedArgument: return "PidataTruncatedArgument";
        case AlertCode::PidataTruncatedLiteralData: return "PidataTruncatedLiteralData";
        case AlertCode::PidataCountOverflow: return "PidataCountOverflow";
        case AlertCode::PidataOutputExceedsUnpacked: return "PidataOutputExceedsUnpacked";
        case AlertCode::PidataBombDetected: return "PidataBombDetected";
        case AlertCode::PidataUnknownOpcode: return "PidataUnknownOpcode";
        case AlertCode::RelocTruncatedInstruction: return "RelocTruncatedInstruction";
        case AlertCode::RelocUnknownOpcode: return "RelocUnknownOpcode";
        case AlertCode::RelocRepeatBlockUnderflow: return "RelocRepeatBlockUnderflow";
        case AlertCode::RelocNestedRepeat: return "RelocNestedRepeat";
        case AlertCode::RelocRepeatBudgetExhausted: return "RelocRepeatBudgetExhausted";
        case AlertCode::RelocSectionIndexOutOfRange: return "RelocSectionIndexOutOfRange";
        case AlertCode::RelocImportIndexOutOfRange: return "RelocImportIndexOutOfRange";
        case AlertCode::RelocWriteOutOfSection: return "RelocWriteOutOfSection";
        case AlertCode::RelocCursorOutOfSection: return "RelocCursorOutOfSection";
    }
    return "UnknownAlert";
}

const char* alertSeverityName(AlertSeverity severity) noexcept {
    switch (severity) {
        case AlertSeverity::Info: return "INFO";
        case AlertSeverity::Warning: return "WARN";
        case AlertSeverity::Error: return "ERROR";
        case AlertSeverity::Critical: return "CRIT";
    }
    return "?";
}

const char* sectionKindName(std::uint8_t kind) noexcept {
    switch (kind) {
        case kSectionCode: return "Code";
        case kSectionUnpackedData: return "UnpackedData";
        case kSectionPackedData: return "PIData";
        case kSectionConstant: return "Constant";
        case kSectionLoader: return "Loader";
        case kSectionDebug: return "Debug";
        case kSectionExecData: return "ExecData";
        case kSectionException: return "Exception";
        case kSectionTraceback: return "Traceback";
        default: return "Unknown";
    }
}

std::string architectureName(std::uint32_t fourcc) {
    if (fourcc == detail::kArchPowerPC) return "PowerPC ('pwpc')";
    if (fourcc == detail::kArchM68K) return "68k ('m68k')";
    return "Unknown architecture '" + fourCcName(fourcc) + "'";
}

bool ScanResult::hasError() const noexcept {
    for (const Alert& alert : alerts) {
        if (alert.isError()) return true;
    }
    return false;
}

std::size_t ScanResult::errorCount() const {
    std::size_t total = 0;
    for (const Alert& alert : alerts) {
        if (alert.isError()) ++total;
    }
    return total;
}

const Alert* ScanResult::find(AlertCode code) const noexcept {
    for (const Alert& alert : alerts) {
        if (alert.code == code) return &alert;
    }
    return nullptr;
}

std::size_t ScanResult::count(AlertCode code) const noexcept {
    std::size_t total = 0;
    for (const Alert& alert : alerts) {
        if (alert.code == code) ++total;
    }
    return total;
}

std::string ScanResult::report() const {
    std::ostringstream out;
    out << "PEF static security scan\n";
    out << "  magic recognized : " << (magicRecognized ? "yes" : "no") << '\n';
    out << "  header parsed    : " << (headerParsed ? "yes" : "no") << '\n';
    out << "  architecture     : " << architectureName(container.architecture) << '\n';
    out << "  format version   : " << container.formatVersion << '\n';
    out << "  sections         : " << static_cast<unsigned>(container.sectionCount)
        << " (instantiated " << static_cast<unsigned>(container.instantiatedSectionCount)
        << ")\n";
    out << "  findings         : " << alerts.size()
        << " (" << errorCount() << " error/critical)\n";
    for (const Alert& alert : alerts) {
        out << "  [" << alertSeverityName(alert.severity) << "] "
            << alertCodeName(alert.code) << ": " << alert.message;
        if (alert.sectionIndex != UINT32_MAX) {
            out << " [section=" << alert.sectionIndex << "]";
        }
        if (alert.offset != 0) {
            out << " @0x" << std::hex << alert.offset << std::dec;
        }
        if (alert.detail != 0) {
            out << " detail=" << alert.detail;
        }
        out << '\n';
    }
    if (alerts.empty()) out << "  No structural or relocation safety violations found.\n";
    return out.str();
}

namespace {

std::string jsonEscape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (char ch : value) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        switch (uc) {
            case '"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\b': escaped += "\\b"; break;
            case '\f': escaped += "\\f"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default:
                if (uc < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", uc);
                    escaped += buffer;
                } else {
                    escaped.push_back(ch);
                }
                break;
        }
    }
    return escaped;
}

std::string jsonU64(std::uint64_t value) { return std::to_string(value); }

}  // namespace

std::string ScanResult::toJson() const {
    std::ostringstream out;
    out << '{';
    out << "\"magicRecognized\":" << (magicRecognized ? "true" : "false") << ',';
    out << "\"headerParsed\":" << (headerParsed ? "true" : "false") << ',';
    out << "\"architecture\":\"" << jsonEscape(fourCcName(container.architecture)) << "\",";
    out << "\"formatVersion\":" << container.formatVersion << ',';
    out << "\"sectionCount\":" << container.sectionCount << ',';
    out << "\"instantiatedSectionCount\":" << container.instantiatedSectionCount << ',';
    out << "\"safeToLoad\":" << (safeToLoad() ? "true" : "false") << ',';
    out << "\"alertCount\":" << alerts.size() << ",\"alerts\":[";
    for (std::size_t i = 0; i < alerts.size(); ++i) {
        const Alert& a = alerts[i];
        if (i) out << ',';
        out << '{'
            << "\"code\":" << static_cast<std::uint32_t>(a.code) << ','
            << "\"name\":\"" << jsonEscape(alertCodeName(a.code)) << "\","
            << "\"severity\":\"" << jsonEscape(alertSeverityName(a.severity)) << "\","
            << "\"message\":\"" << jsonEscape(a.message) << "\","
            << "\"section\":" << (a.sectionIndex == UINT32_MAX
                                     ? "null" : jsonU64(a.sectionIndex)) << ','
            << "\"offset\":" << jsonU64(a.offset) << ','
            << "\"detail\":" << jsonU64(a.detail) << '}';
    }
    out << "]}";
    return out.str();
}

// ---------------------------------------------------------------------------
// Loader section analysis
// ---------------------------------------------------------------------------

void analyzeLoader(const std::uint8_t* fileData,
                   const SectionInfo& section, const ScanOptions& options,
                   ScanResult& result) {
    LoaderInfo& loader = result.container.loader;
    loader.present = true;
    loader.sectionIndex = section.index;
    loader.dataSize = section.packedSize;

    if (!section.rangeWithinFile) {
        // The section interval itself is out of file bounds; the structural
        // checker already reported it.  Do not dereference the buffer.
        return;
    }

    const std::uint8_t* loaderBytes = fileData + section.containerOffset;

    if (section.packedSize < detail::kLoaderInfoHeaderSize) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::LoaderHeaderTruncated, AlertSeverity::Error,
                           "Loader section is smaller than the 56-byte "
                           "PEFLoaderInfoHeader",
                           section.index, section.containerOffset,
                           section.packedSize));
        return;
    }

    loader.mainSection = static_cast<std::int32_t>(be32(loaderBytes + 0));
    loader.mainOffset = be32(loaderBytes + 4);
    loader.initSection = static_cast<std::int32_t>(be32(loaderBytes + 8));
    loader.initOffset = be32(loaderBytes + 12);
    loader.termSection = static_cast<std::int32_t>(be32(loaderBytes + 16));
    loader.termOffset = be32(loaderBytes + 20);
    loader.importedLibraryCount = be32(loaderBytes + 24);
    loader.totalImportedSymbolCount = be32(loaderBytes + 28);
    loader.relocSectionCount = be32(loaderBytes + 32);
    loader.relocInstrOffset = be32(loaderBytes + 36);
    loader.loaderStringsOffset = be32(loaderBytes + 40);
    loader.exportHashOffset = be32(loaderBytes + 44);
    loader.exportHashTablePower = be32(loaderBytes + 48);
    loader.exportedSymbolCount = be32(loaderBytes + 52);

    const std::uint32_t sectionCount = result.container.sectionCount;
    auto checkRoutine = [&](const char* name, std::int32_t index) {
        if (index >= 0 && static_cast<std::uint32_t>(index) >= sectionCount) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::LoaderRoutineSectionOutOfRange,
                               AlertSeverity::Error,
                               std::string("Loader ") + name +
                                   " routine references section index outside "
                                   "[0, sectionCount)",
                               section.index, section.containerOffset,
                               static_cast<std::uint64_t>(index)));
        }
    };
    checkRoutine("main", loader.mainSection);
    checkRoutine("init", loader.initSection);
    checkRoutine("term", loader.termSection);

    const std::uint64_t loaderSize = section.packedSize;
    const std::uint64_t libTableStart = detail::kLoaderInfoHeaderSize;
    const std::uint64_t libTableEnd =
        libTableStart +
        static_cast<std::uint64_t>(loader.importedLibraryCount) *
            detail::kImportedLibrarySize;
    const std::uint64_t symTableStart = libTableEnd;
    const std::uint64_t symTableEnd =
        symTableStart +
        static_cast<std::uint64_t>(loader.totalImportedSymbolCount) *
            detail::kImportedSymbolSize;
    const std::uint64_t relocHdrStart = symTableEnd;
    const std::uint64_t relocHdrEnd =
        relocHdrStart +
        static_cast<std::uint64_t>(loader.relocSectionCount) *
            detail::kRelocHeaderSize;

    if (libTableEnd > loaderSize) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::ImportLibraryTableOutOfBounds,
                           AlertSeverity::Error,
                           "Imported library table extends past the loader section",
                           section.index, section.containerOffset + libTableStart,
                           libTableEnd));
    }
    if (symTableEnd > loaderSize) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::ImportSymbolTableOutOfBounds,
                           AlertSeverity::Error,
                           "Imported symbol table extends past the loader section",
                           section.index, section.containerOffset + symTableStart,
                           symTableEnd));
    }
    if (relocHdrEnd > loaderSize) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::RelocHeaderTableOutOfBounds,
                           AlertSeverity::Error,
                           "Relocation header table extends past the loader section",
                           section.index, section.containerOffset + relocHdrStart,
                           relocHdrEnd));
    }

    // Imported library entries (24 bytes each).
    if (libTableEnd <= loaderSize) {
        BeReader reader(loaderBytes, section.packedSize);
        reader.seek(static_cast<std::size_t>(libTableStart));
        for (std::uint32_t i = 0; i < loader.importedLibraryCount; ++i) {
            ImportedLibraryInfo lib;
            reader.readU32(lib.nameOffset);
            reader.readU32(lib.oldImpVersion);
            reader.readU32(lib.currentVersion);
            reader.readU32(lib.symbolCount);
            reader.readU32(lib.firstSymbol);
            reader.readU8(lib.options);
            std::uint8_t reservedA = 0;
            std::uint16_t reservedB = 0;
            reader.readU8(reservedA);
            reader.readU16(reservedB);
            loader.libraries.push_back(lib);

            const std::uint64_t symbolEnd =
                static_cast<std::uint64_t>(lib.firstSymbol) + lib.symbolCount;
            if (symbolEnd > loader.totalImportedSymbolCount) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::ImportLibrarySymbolRange,
                                   AlertSeverity::Error,
                                   "Imported library symbol range exceeds the "
                                   "global imported symbol table",
                                   section.index,
                                   section.containerOffset + libTableStart +
                                       static_cast<std::uint64_t>(i) * 24u,
                                   symbolEnd));
            }
            if (lib.nameOffset >= section.packedSize) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::LoaderStringOffsetOutOfBounds,
                                   AlertSeverity::Warning,
                                   "Imported library name offset is outside the "
                                   "loader section",
                                   section.index,
                                   section.containerOffset + libTableStart +
                                       static_cast<std::uint64_t>(i) * 24u,
                                   lib.nameOffset));
            }
        }
    }

    // Imported symbol entries (4 bytes each: class << 24 | nameOffset24).
    if (symTableEnd <= loaderSize) {
        BeReader reader(loaderBytes, section.packedSize);
        reader.seek(static_cast<std::size_t>(symTableStart));
        for (std::uint32_t i = 0; i < loader.totalImportedSymbolCount; ++i) {
            std::uint32_t classAndName = 0;
            if (!reader.readU32(classAndName)) break;
            ImportedSymbolInfo symbol;
            symbol.symbolClass = static_cast<std::uint8_t>(classAndName >> 24);
            symbol.nameOffset = classAndName & 0x00FFFFFFu;
            loader.symbols.push_back(symbol);
        }
    }

    // Relocation headers (12 bytes each) followed by the bytecode streams.
    if (relocHdrEnd <= loaderSize) {
        BeReader reader(loaderBytes, section.packedSize);
        reader.seek(static_cast<std::size_t>(relocHdrStart));
        for (std::uint32_t r = 0; r < loader.relocSectionCount; ++r) {
            RelocHeaderInfo header;
            reader.readU16(header.sectionIndex);
            reader.readU16(header.reservedA);
            reader.readU32(header.relocChunkCount);
            reader.readU32(header.firstRelocOffset);
            loader.relocHeaders.push_back(header);

            const std::uint64_t areaStart = loader.relocInstrOffset;
            const std::uint64_t streamStart = areaStart + header.firstRelocOffset;
            const std::uint64_t streamBytes =
                static_cast<std::uint64_t>(header.relocChunkCount) * 2ull;
            const std::uint64_t streamEnd = streamStart + streamBytes;

            if (areaStart > loaderSize) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::RelocAreaOffsetOutOfBounds,
                                   AlertSeverity::Error,
                                   "Loader relocInstrOffset is outside the loader section",
                                   section.index,
                                   section.containerOffset + areaStart,
                                   areaStart));
                continue;
            }
            if ((header.firstRelocOffset & 1u) != 0) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::RelocStreamMisaligned,
                                   AlertSeverity::Warning,
                                   "Relocation stream firstRelocOffset is not 2-byte aligned",
                                   section.index,
                                   section.containerOffset + streamStart,
                                   header.firstRelocOffset));
            }
            if (header.sectionIndex >= sectionCount) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::RelocHeaderSectionOutOfRange,
                                   AlertSeverity::Error,
                                   "Relocation header targets a section number "
                                   "outside [0, sectionCount)",
                                   section.index,
                                   section.containerOffset + relocHdrStart +
                                       static_cast<std::uint64_t>(r) * 12u,
                                   header.sectionIndex));
                continue;
            }
            if (header.sectionIndex >= result.container.sections.size()) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::RelocHeaderSectionOutOfRange,
                                   AlertSeverity::Error,
                                   "Relocation header targets a section header "
                                   "that was not fully parsed",
                                   section.index,
                                   section.containerOffset + relocHdrStart +
                                       static_cast<std::uint64_t>(r) * 12u,
                                   header.sectionIndex));
                continue;
            }
            if (streamEnd > loaderSize) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::RelocStreamOutOfBounds,
                                   AlertSeverity::Error,
                                   "Relocation chunk stream extends past the loader section",
                                   static_cast<std::uint32_t>(header.sectionIndex),
                                   section.containerOffset + streamStart,
                                   streamEnd));
                continue;
            }

            detail::RelocStreamContext context;
            context.loaderBytes = loaderBytes;
            context.loaderSize = section.packedSize;
            context.loaderContainerOffset = section.containerOffset;
            context.relocAreaOffset = loader.relocInstrOffset;
            context.streamFirstOffset = header.firstRelocOffset;
            context.chunkCount = header.relocChunkCount;
            context.relocHeaderIndex = r;
            context.targetSectionIndex = header.sectionIndex;
            context.targetTotalSize =
                result.container.sections[header.sectionIndex].totalSize;
            context.sectionCount = sectionCount;
            context.importedSymbolCount = loader.totalImportedSymbolCount;
            context.options = &options;
            context.alerts = &result.alerts;
            loader.relocStats.push_back(detail::analyzeRelocStream(context));
        }

        if (static_cast<std::uint64_t>(loader.relocInstrOffset) != relocHdrEnd) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::RelocInstrOffsetMismatch,
                               AlertSeverity::Warning,
                               "relocInstrOffset does not immediately follow the "
                               "relocation header table",
                               section.index,
                               section.containerOffset + loader.relocInstrOffset,
                               relocHdrEnd));
        }
    }
}

// ---------------------------------------------------------------------------
// Top-level scan
// ---------------------------------------------------------------------------

ScanResult scanPeF(const std::uint8_t* data, std::size_t size,
                   const ScanOptions& options) {
    ScanResult result;

    if (data == nullptr) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::TruncatedContainerHeader,
                           AlertSeverity::Critical,
                           "Null container buffer"));
        return result;
    }
    if (size < detail::kContainerHeaderSize) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::TruncatedContainerHeader,
                           AlertSeverity::Critical,
                           "Container is shorter than the fixed 40-byte "
                           "PEFContainerHeader",
                           UINT32_MAX, 0, size));
        return result;
    }

    ContainerInfo& container = result.container;
    std::memcpy(container.tag1, data + 0, 4);
    std::memcpy(container.tag2, data + 4, 4);

    const std::uint32_t tag1 = be32(data + 0);
    const std::uint32_t tag2 = be32(data + 4);
    if (tag1 != detail::kTag1Joy) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::BadMagicTag1, AlertSeverity::Critical,
                           "First magic tag is not 'Joy!' (0x4A6F7921)",
                           UINT32_MAX, 0, tag1));
        return result;
    }
    result.magicRecognized = true;
    if (tag2 != detail::kTag2Peff) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::BadMagicTag2, AlertSeverity::Critical,
                           "Second magic tag is not 'peff' (0x70656666)",
                           UINT32_MAX, 4, tag2));
        return result;
    }

    container.architecture = be32(data + 8);
    container.formatVersion = be32(data + 12);
    container.dateTimeStamp = be32(data + 16);
    container.oldDefVersion = be32(data + 20);
    container.oldImpVersion = be32(data + 24);
    container.currentVersion = be32(data + 28);
    container.sectionCount = be16(data + 32);
    container.instantiatedSectionCount = be16(data + 34);
    container.reservedA = be32(data + 36);
    result.headerParsed = true;

    if (container.formatVersion != detail::kFormatVersionOne) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::UnsupportedFormatVersion,
                           AlertSeverity::Error,
                           "PEF formatVersion must be 1",
                           UINT32_MAX, 12, container.formatVersion));
    }
    if (container.reservedA != 0) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::ReservedHeaderFieldNonZero,
                           AlertSeverity::Warning,
                           "PEFContainerHeader.reservedA must be zero",
                           UINT32_MAX, 36, container.reservedA));
    }
    if (container.architecture != detail::kArchPowerPC &&
        container.architecture != detail::kArchM68K) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::UnsupportedArchitecture,
                           options.strictArchitecture ? AlertSeverity::Error
                                                      : AlertSeverity::Warning,
                           "Unrecognized PEF architecture FourCC",
                           UINT32_MAX, 8, container.architecture));
    }
    if (container.instantiatedSectionCount > container.sectionCount) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::InstantiatedCountExceedsTotal,
                           AlertSeverity::Error,
                           "instantiatedSectionCount exceeds sectionCount",
                           UINT32_MAX, 34,
                           static_cast<std::uint64_t>(
                               container.instantiatedSectionCount)
                                   << 16 |
                               container.sectionCount));
    }

    const std::uint64_t sectionTableEnd =
        detail::kContainerHeaderSize +
        static_cast<std::uint64_t>(container.sectionCount) *
            detail::kSectionHeaderSize;

    std::uint32_t headersAvailable = container.sectionCount;
    if (sectionTableEnd > size) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::SectionTableTruncated, AlertSeverity::Error,
                           "Section header array (28 bytes each) is truncated by "
                           "the end of the container",
                           UINT32_MAX, detail::kContainerHeaderSize,
                           sectionTableEnd));
        if (size > detail::kContainerHeaderSize) {
            headersAvailable = static_cast<std::uint32_t>(
                (size - detail::kContainerHeaderSize) /
                detail::kSectionHeaderSize);
        } else {
            headersAvailable = 0;
        }
    }

    // Parse the section header array.
    for (std::uint32_t i = 0; i < headersAvailable; ++i) {
        const std::size_t headerOffset =
            detail::kContainerHeaderSize +
            static_cast<std::size_t>(i) * detail::kSectionHeaderSize;
        const std::uint8_t* sh = data + headerOffset;

        SectionInfo section;
        section.index = i;
        section.nameOffset = static_cast<std::int32_t>(be32(sh + 0));
        section.defaultAddress = be32(sh + 4);
        section.totalSize = be32(sh + 8);
        section.unpackedSize = be32(sh + 12);
        section.packedSize = be32(sh + 16);
        section.containerOffset = be32(sh + 20);
        section.kind = sh[24];
        section.shareKind = sh[25];
        section.alignment = sh[26];
        section.reservedA = sh[27];

        const std::uint64_t intervalEnd =
            static_cast<std::uint64_t>(section.containerOffset) +
            section.packedSize;
        section.dataEnd = intervalEnd;
        section.rangeOverflow32 = intervalEnd > 0xFFFFFFFFull;
        section.rangeWithinFile = intervalEnd <= size;

        if (section.alignment > 31) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::InvalidAlignment, AlertSeverity::Error,
                               "Section alignment is expressed as log2 and must "
                               "not exceed 31",
                               i, headerOffset + 26, section.alignment));
        }
        if (section.kind > kSectionTraceback) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::UnknownSectionKind, AlertSeverity::Warning,
                               "Unknown PEF sectionKind value",
                               i, headerOffset + 24, section.kind));
        }
        if (section.shareKind != kSectionShareDefault &&
            section.shareKind != kSectionShareProcess &&
            section.shareKind != kSectionShareGlobal &&
            section.shareKind != kSectionShareProtected) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::InvalidShareKind, AlertSeverity::Warning,
                               "Unknown PEF shareKind value",
                               i, headerOffset + 25, section.shareKind));
        }

        // Size invariant chain: packed <= unpacked <= total.
        if (section.packedSize > section.unpackedSize) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::PackedSizeExceedsUnpacked,
                               AlertSeverity::Error,
                               "Section packedSize (containerLength) is larger "
                               "than unpackedSize",
                               i, headerOffset + 16,
                               static_cast<std::uint64_t>(section.packedSize)
                                   << 32 |
                                   section.unpackedSize));
        }
        if (section.unpackedSize > section.totalSize) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::UnpackedSizeExceedsTotal,
                               AlertSeverity::Error,
                               "Section unpackedSize is larger than totalSize",
                               i, headerOffset + 12,
                               static_cast<std::uint64_t>(section.unpackedSize)
                                   << 32 |
                                   section.totalSize));
        }

        // Container file interval: 32-bit addition overflow and file bounds.
        if (section.rangeOverflow32) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::SectionRangeIntegerOverflow,
                               AlertSeverity::Error,
                               "containerOffset + packedSize overflows 32 bits",
                               i, section.containerOffset, intervalEnd));
        }
        if (!section.rangeWithinFile) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::SectionRangeOutOfFile,
                               AlertSeverity::Error,
                               "Section file interval [containerOffset, "
                               "containerOffset+packedSize) is outside the "
                               "container bytes",
                               i, section.containerOffset, intervalEnd));
        }
        if (section.packedSize > 0 &&
            static_cast<std::uint64_t>(section.containerOffset) < sectionTableEnd) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::SectionDataOverlapsMetadata,
                               AlertSeverity::Warning,
                               "Section raw data starts inside the section "
                               "header/name-table metadata region",
                               i, section.containerOffset, sectionTableEnd));
        }

        container.sections.push_back(section);
    }

    // Pairwise overlap of distinct sections' container file intervals.
    for (std::uint32_t i = 0; i < container.sections.size(); ++i) {
        for (std::uint32_t j = i + 1; j < container.sections.size(); ++j) {
            const SectionInfo& a = container.sections[i];
            const SectionInfo& b = container.sections[j];
            if (a.packedSize == 0 || b.packedSize == 0) continue;
            const std::uint64_t start =
                std::max(static_cast<std::uint64_t>(a.containerOffset),
                         static_cast<std::uint64_t>(b.containerOffset));
            const std::uint64_t end = std::min(a.dataEnd, b.dataEnd);
            if (start < end) {
                addAlert(result.alerts,
                         makeAlert(AlertCode::SectionOverlap, AlertSeverity::Error,
                                   "Container file intervals of sections " +
                                       std::to_string(i) + " (" +
                                       sectionKindName(a.kind) + ") and " +
                                       std::to_string(j) + " (" +
                                       sectionKindName(b.kind) + ") overlap",
                                   i, start, end - start));
            }
        }
    }

    // Permission / W^X policy.
    for (const SectionInfo& section : container.sections) {
        const bool executable =
            section.kind == kSectionCode || section.kind == kSectionExecData;
        const bool writableByKind =
            section.kind == kSectionUnpackedData ||
            section.kind == kSectionPackedData ||
            section.kind == kSectionExecData;
        const bool writableByShare =
            section.shareKind == kSectionShareProcess ||
            section.shareKind == kSectionShareGlobal;

        if (options.enforceWritableExecutable && executable &&
            (writableByKind || writableByShare)) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::WritableExecutableSection,
                               AlertSeverity::Error,
                               "Section " + std::to_string(section.index) + " (" +
                                   sectionKindName(section.kind) +
                                   ") is both writable and executable; this "
                                   "violates the W^X policy",
                               section.index, section.containerOffset));
        } else if (!executable &&
                   (section.kind == kSectionConstant ||
                    section.kind == kSectionLoader ||
                    section.kind == kSectionDebug ||
                    section.kind == kSectionException ||
                    section.kind == kSectionTraceback) &&
                   writableByShare) {
            addAlert(result.alerts,
                     makeAlert(AlertCode::SectionShareContradiction,
                               AlertSeverity::Warning,
                               "Read-only section " +
                                   std::to_string(section.index) + " (" +
                                   sectionKindName(section.kind) +
                                   ") carries a writable shareKind marker",
                               section.index, section.containerOffset,
                               section.shareKind));
        }
    }

    // PIData pattern streams for packed-data sections.
    for (const SectionInfo& section : container.sections) {
        if (section.kind != kSectionPackedData) continue;
        if (!section.rangeWithinFile) continue;
        const std::uint8_t* stream = data + section.containerOffset;
        PidataExpandResult pidata =
            expandPidata(stream, section.packedSize, section.unpackedSize,
                         options, section.index);
        for (Alert& alert : pidata.alerts) {
            alert.offset += static_cast<std::uint64_t>(section.containerOffset);
            result.alerts.push_back(std::move(alert));
        }
    }

    // Loader section tables and relocation bytecode.
    int loaderIndex = -1;
    for (const SectionInfo& section : container.sections) {
        if (section.kind == kSectionLoader) {
            loaderIndex = static_cast<int>(section.index);
            break;
        }
    }
    if (loaderIndex < 0) {
        addAlert(result.alerts,
                 makeAlert(AlertCode::LoaderSectionMissing, AlertSeverity::Info,
                           "Container has no Loader section; import/relocation "
                           "checks skipped",
                           UINT32_MAX));
    } else {
        analyzeLoader(data,
                      container.sections[static_cast<std::size_t>(loaderIndex)],
                      options, result);
    }

    return result;
}

ScanResult scanPeF(const std::vector<std::uint8_t>& bytes,
                   const ScanOptions& options) {
    return scanPeF(bytes.empty() ? nullptr : bytes.data(), bytes.size(), options);
}

}  // namespace pef
