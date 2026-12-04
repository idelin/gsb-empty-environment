#include "parse_common.hpp"

#include <cstdio>
#include <utility>

namespace hevc_guard::detail {

void ParseContext::report(FindingCode code, std::string message, std::string loc) {
    Finding finding;
    finding.code = code;
    finding.severity = defaultSeverity(code);
    finding.codeName = findingCodeName(code);
    finding.message = std::move(message);
    finding.location = loc.empty() ? location : std::move(loc);
    finding.naluIndex = naluIndex;
    finding.naluType = naluType;
    finding.inputOffset = inputOffset;
    finding.bitOffset = bitOffset;
    findings.push_back(std::move(finding));
}

bool readUeField(BitReader& reader,
                ParseContext& ctx,
                const char* field,
                std::uint32_t& value) {
    const UeStatus status = reader.readUe(value);
    if (status == UeStatus::Ok) {
        return true;
    }
    ctx.bitOffset = reader.bitPosition();
    if (status == UeStatus::ExpGolombOverflow) {
        ctx.report(
            FindingCode::ExpGolombOverflow,
            std::string("ue(v) field '") + field +
                "' contains more than 31 leading zero bits; the 32-bit "
                "Exp-Golomb shift would overflow");
    } else {
        ctx.report(FindingCode::BitstreamOverrun,
                   std::string("truncated RBSP while decoding ue(v) field '") +
                       field + "'");
    }
    return false;
}

bool readSeField(BitReader& reader,
                 ParseContext& ctx,
                 const char* field,
                 std::int32_t& value) {
    const UeStatus status = reader.readSe(value);
    if (status == UeStatus::Ok) {
        return true;
    }
    ctx.bitOffset = reader.bitPosition();
    if (status == UeStatus::ExpGolombOverflow) {
        ctx.report(
            FindingCode::ExpGolombOverflow,
            std::string("se(v) field '") + field +
                "' contains more than 31 leading zero bits; the 32-bit "
                "Exp-Golomb shift would overflow");
    } else {
        ctx.report(FindingCode::BitstreamOverrun,
                   std::string("truncated RBSP while decoding se(v) field '") +
                       field + "'");
    }
    return false;
}

bool readBitsField(BitReader& reader,
                   unsigned n,
                   ParseContext& ctx,
                   const char* field,
                   std::uint64_t& value) {
    if (reader.readBits(n, value)) {
        return true;
    }
    ctx.bitOffset = reader.bitPosition();
    ctx.report(FindingCode::BitstreamOverrun,
               std::string("truncated RBSP while reading u(") +
                   std::to_string(n) + ") field '" + field + "'");
    return false;
}

bool readFlagField(BitReader& reader,
                   ParseContext& ctx,
                   const char* field,
                   bool& value) {
    std::uint8_t bit = 0;
    if (reader.readBit(bit)) {
        value = (bit != 0);
        return true;
    }
    ctx.bitOffset = reader.bitPosition();
    ctx.report(FindingCode::BitstreamOverrun,
               std::string("truncated RBSP while reading flag '") + field + "'");
    return false;
}

bool skipBitsField(BitReader& reader,
                   std::size_t n,
                   ParseContext& ctx,
                   const char* field) {
    if (reader.skipBits(n)) {
        return true;
    }
    ctx.bitOffset = reader.bitPosition();
    ctx.report(FindingCode::BitstreamOverrun,
               std::string("truncated RBSP while skipping ") +
                   std::to_string(n) + " bits of '" + field + "'");
    return false;
}

std::string hexByte(std::uint8_t value) {
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "0x%02X", static_cast<unsigned>(value));
    return std::string(buffer);
}

}  // namespace hevc_guard::detail
