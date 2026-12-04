#pragma once

#include "bit_reader.hpp"
#include "hevc_guard/hevc_guard.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hevc_guard::detail {

/// Mutable per-NALU parsing context. Parsers report through it and return
/// false when the current NALU cannot be parsed further; the orchestrator
/// then continues with the next NALU.
struct ParseContext {
    std::vector<Finding>& findings;
    std::size_t naluIndex = 0;
    int naluType = -1;
    std::size_t inputOffset = 0;
    std::string location;
    std::size_t bitOffset = 0;

    ParseContext(std::vector<Finding>& outFindings,
                 std::size_t naluIdx,
                 int type,
                 std::size_t headerOffset)
        : findings(outFindings),
          naluIndex(naluIdx),
          naluType(type),
          inputOffset(headerOffset) {}

    void report(FindingCode code, std::string message, std::string loc = {});
};

/// Read a ue(v) field, emitting ExpGolombOverflow / BitstreamOverrun.
bool readUeField(BitReader& reader,
                 ParseContext& ctx,
                 const char* field,
                 std::uint32_t& value);

/// Read an se(v) field, emitting ExpGolombOverflow / BitstreamOverrun.
bool readSeField(BitReader& reader,
                 ParseContext& ctx,
                 const char* field,
                 std::int32_t& value);

/// Read a fixed-width unsigned field (n <= 64).
bool readBitsField(BitReader& reader,
                   unsigned n,
                   ParseContext& ctx,
                   const char* field,
                   std::uint64_t& value);

/// Read a u(1) flag.
bool readFlagField(BitReader& reader,
                   ParseContext& ctx,
                   const char* field,
                   bool& value);

/// Skip a fixed-width field.
bool skipBitsField(BitReader& reader,
                    std::size_t n,
                    ParseContext& ctx,
                    const char* field);

/// Format an unsigned integer as a two-digit uppercase hex byte.
std::string hexByte(std::uint8_t value);

}  // namespace hevc_guard::detail
