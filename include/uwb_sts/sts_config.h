#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace uwb_sts {

// IEEE 802.15.4z HRP UWB STS protection mode signalled by the frame
// configuration field. SP0 is the legacy unauthenticated mode; SP1..SP3
// carry one to three scrambled timestamp sequence segments.
enum class StsMode : std::uint8_t {
    Sp0 = 0,
    Sp1 = 1,
    Sp2 = 2,
    Sp3 = 3,
};

const char* stsModeName(StsMode mode);
std::optional<StsMode> stsModeFromCode(std::uint8_t code);

// SP0 -> 0 segments, SP1 -> 1, SP2 -> 2, SP3 -> 3.
std::uint8_t stsSegmentCountForMode(StsMode mode);

// Modeling constant of the component: each 128-bit DRBG STS block maps to 128
// STS modulation symbols (one sequence bit per symbol in the abstract model).
constexpr std::size_t kStsSymbolsPerBlock = 128;
constexpr std::uint16_t kCanonicalStsBaseOffsetSymbols = 128;
constexpr std::uint16_t kCanonicalSegmentGapSymbols = 64;
constexpr std::size_t kMaxStsBlocksPerSegment = 128;
constexpr std::size_t kConfigDescriptorSize = 26;
constexpr std::uint32_t kStsConfigMagic = 0x53545343u; // "STSC"

// Placement of one STS segment on the HRP frame timeline (symbol units counted
// from the start of the SYNC/preamble) plus the number of 128-bit STS blocks
// transported by that segment.
struct StsSegmentLayout {
    std::uint16_t frame_offset_symbols = 0;
    std::uint16_t duration_symbols = 0;
    std::uint16_t sts_blocks = 0;

    bool operator==(const StsSegmentLayout& other) const noexcept {
        return frame_offset_symbols == other.frame_offset_symbols &&
               duration_symbols == other.duration_symbols &&
               sts_blocks == other.sts_blocks;
    }
    bool operator!=(const StsSegmentLayout& other) const noexcept {
        return !(*this == other);
    }
};

struct StsFrameConfig {
    StsMode mode = StsMode::Sp0;
    std::uint8_t segment_count = 0;
    std::array<StsSegmentLayout, 3> segments{};

    // Total number of 128-bit STS blocks across the active segments.
    std::size_t totalStsBlocks() const noexcept;
    std::size_t totalStsBytes() const noexcept;

    // Full semantic validation: mode/segment-count agreement, block/duration
    // coherence, ordered non-overlapping placements and u16 timeline bounds.
    bool isValid(std::string* error = nullptr) const;

    // Stable 26-byte big-endian descriptor for host<->component import.
    std::vector<std::uint8_t> serialize() const;
    static std::optional<StsFrameConfig> deserialize(const std::uint8_t* data,
                                                     std::size_t size);
    static std::optional<StsFrameConfig> deserialize(const std::vector<std::uint8_t>& bytes);
};

// Build a canonical, validated layout with consecutive segments separated by
// kCanonicalSegmentGapSymbols. blocksPerSegment.size() must equal the mode's
// segment count (SP0 uses an empty list).
StsFrameConfig makeCanonicalConfig(StsMode mode,
                                   const std::vector<std::uint16_t>& blocks_per_segment);
StsFrameConfig makeCanonicalConfig(StsMode mode,
                                   std::initializer_list<std::uint16_t> blocks_per_segment);

// Compact 32-bit PHY configuration word:
//   bits  0..1  mode code (0..3)
//   bits  2..7  segment 0 block count (6 bit)
//   bits  8..13 segment 1 block count
//   bits 14..19 segment 2 block count
//   bits 20..31 reserved, must be zero
// Parsing reconstructs the canonical symbol layout for the block counts.
std::uint32_t encodeStsConfigWord(const StsFrameConfig& config);
std::optional<StsFrameConfig> parseStsConfigWord(std::uint32_t word);

} // namespace uwb_sts
