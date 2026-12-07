#include "uwb_sts/sts_config.h"

#include "uwb_sts/aes128.h"
#include "uwb_sts/codec.h"

#include <utility>

namespace uwb_sts {

const char* stsModeName(StsMode mode) {
    switch (mode) {
        case StsMode::Sp0: return "SP0";
        case StsMode::Sp1: return "SP1";
        case StsMode::Sp2: return "SP2";
        case StsMode::Sp3: return "SP3";
    }
    return "UNKNOWN";
}

std::optional<StsMode> stsModeFromCode(std::uint8_t code) {
    if (code <= 3) {
        return static_cast<StsMode>(code);
    }
    return std::nullopt;
}

std::uint8_t stsSegmentCountForMode(StsMode mode) {
    return static_cast<std::uint8_t>(mode); // SP0=0 ... SP3=3
}

std::size_t StsFrameConfig::totalStsBlocks() const noexcept {
    std::size_t total = 0;
    for (std::uint8_t i = 0; i < segment_count && i < 3; ++i) {
        total += segments[i].sts_blocks;
    }
    return total;
}

std::size_t StsFrameConfig::totalStsBytes() const noexcept {
    return totalStsBlocks() * kAes128BlockSize;
}

bool StsFrameConfig::isValid(std::string* error) const {
    auto fail = [error](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };

    const auto parsed_mode = stsModeFromCode(static_cast<std::uint8_t>(this->mode));
    if (!parsed_mode.has_value()) {
        return fail("unknown STS mode code");
    }
    const std::uint8_t expected_count = stsSegmentCountForMode(*parsed_mode);
    if (segment_count != expected_count) {
        return fail("segment count does not match STS mode");
    }

    for (std::uint8_t i = 0; i < 3; ++i) {
        const StsSegmentLayout& segment = segments[i];
        if (i >= segment_count) {
            if (segment.frame_offset_symbols != 0 || segment.duration_symbols != 0 ||
                segment.sts_blocks != 0) {
                return fail("inactive segment layout must be zero");
            }
            continue;
        }
        if (segment.sts_blocks < 1 || segment.sts_blocks > kMaxStsBlocksPerSegment) {
            return fail("segment STS block count out of range");
        }
        const std::uint32_t expected_duration =
            static_cast<std::uint32_t>(segment.sts_blocks) *
            static_cast<std::uint32_t>(kStsSymbolsPerBlock);
        if (segment.duration_symbols != expected_duration) {
            return fail("segment duration does not match STS block count");
        }
        const std::uint32_t end_symbol =
            static_cast<std::uint32_t>(segment.frame_offset_symbols) +
            static_cast<std::uint32_t>(segment.duration_symbols);
        if (end_symbol > 65535u) {
            return fail("segment layout exceeds 16-bit frame timeline");
        }
    }

    for (std::uint8_t i = 1; i < segment_count; ++i) {
        const StsSegmentLayout& previous = segments[i - 1];
        const StsSegmentLayout& current = segments[i];
        const std::uint32_t previous_end =
            static_cast<std::uint32_t>(previous.frame_offset_symbols) +
            static_cast<std::uint32_t>(previous.duration_symbols);
        if (static_cast<std::uint32_t>(current.frame_offset_symbols) < previous_end) {
            return fail("STS segments overlap or are not ordered");
        }
    }
    return true;
}

std::vector<std::uint8_t> StsFrameConfig::serialize() const {
    std::vector<std::uint8_t> bytes(kConfigDescriptorSize, 0);
    beStore32(bytes.data() + 0, kStsConfigMagic);
    bytes[4] = 1; // descriptor version
    bytes[5] = static_cast<std::uint8_t>(mode);
    bytes[6] = segment_count;
    bytes[7] = 0; // reserved
    for (std::uint8_t i = 0; i < 3; ++i) {
        std::size_t base = 8 + static_cast<std::size_t>(i) * 6;
        beStore16(bytes.data() + base + 0, segments[i].frame_offset_symbols);
        beStore16(bytes.data() + base + 2, segments[i].duration_symbols);
        beStore16(bytes.data() + base + 4, segments[i].sts_blocks);
    }
    return bytes;
}

std::optional<StsFrameConfig> StsFrameConfig::deserialize(const std::uint8_t* data,
                                                         std::size_t size) {
    if (data == nullptr || size != kConfigDescriptorSize) {
        return std::nullopt;
    }
    if (beLoad32(data + 0) != kStsConfigMagic || data[4] != 1 || data[7] != 0) {
        return std::nullopt;
    }
    const auto mode = stsModeFromCode(data[5]);
    if (!mode.has_value()) {
        return std::nullopt;
    }
    StsFrameConfig config;
    config.mode = *mode;
    config.segment_count = data[6];
    for (std::uint8_t i = 0; i < 3; ++i) {
        std::size_t base = 8 + static_cast<std::size_t>(i) * 6;
        config.segments[i].frame_offset_symbols = beLoad16(data + base + 0);
        config.segments[i].duration_symbols = beLoad16(data + base + 2);
        config.segments[i].sts_blocks = beLoad16(data + base + 4);
    }
    if (!config.isValid()) {
        return std::nullopt;
    }
    return config;
}

std::optional<StsFrameConfig> StsFrameConfig::deserialize(
    const std::vector<std::uint8_t>& bytes) {
    return deserialize(bytes.data(), bytes.size());
}

StsFrameConfig makeCanonicalConfig(StsMode mode,
                                   const std::vector<std::uint16_t>& blocks_per_segment) {
    StsFrameConfig config;
    config.mode = mode;
    config.segment_count = stsSegmentCountForMode(mode);
    if (blocks_per_segment.size() != static_cast<std::size_t>(config.segment_count)) {
        return config; // invalid: caller must pass one count per segment
    }
    std::uint32_t cursor = kCanonicalStsBaseOffsetSymbols;
    for (std::uint8_t i = 0; i < config.segment_count; ++i) {
        const std::uint16_t blocks = blocks_per_segment[i];
        if (blocks == 0 || blocks > kMaxStsBlocksPerSegment) {
            return config; // invalid block count
        }
        const std::uint32_t duration =
            static_cast<std::uint32_t>(blocks) * static_cast<std::uint32_t>(kStsSymbolsPerBlock);
        config.segments[i].frame_offset_symbols = static_cast<std::uint16_t>(cursor);
        config.segments[i].duration_symbols = static_cast<std::uint16_t>(duration);
        config.segments[i].sts_blocks = blocks;
        cursor += duration + static_cast<std::uint32_t>(kCanonicalSegmentGapSymbols);
    }
    return config;
}

StsFrameConfig makeCanonicalConfig(StsMode mode,
                                   std::initializer_list<std::uint16_t> blocks_per_segment) {
    return makeCanonicalConfig(mode, std::vector<std::uint16_t>(blocks_per_segment));
}

std::uint32_t encodeStsConfigWord(const StsFrameConfig& config) {
    std::uint32_t word = static_cast<std::uint32_t>(config.mode) & 0x3u;
    for (std::uint8_t i = 0; i < 3; ++i) {
        const std::uint32_t blocks =
            static_cast<std::uint32_t>(config.segments[i].sts_blocks) & 0x3Fu;
        word |= blocks << (2 + 6 * i);
    }
    return word;
}

std::optional<StsFrameConfig> parseStsConfigWord(std::uint32_t word) {
    if ((word & 0xFFF00000u) != 0) { // reserved bits 20..31 must be zero
        return std::nullopt;
    }
    const auto mode = stsModeFromCode(static_cast<std::uint8_t>(word & 0x3u));
    if (!mode.has_value()) {
        return std::nullopt;
    }
    std::vector<std::uint16_t> counts;
    const std::uint8_t active = stsSegmentCountForMode(*mode);
    for (std::uint8_t i = 0; i < 3; ++i) {
        const std::uint16_t count =
            static_cast<std::uint16_t>((word >> (2 + 6 * i)) & 0x3Fu);
        if (i >= active && count != 0) {
            return std::nullopt; // inactive segment fields must be zero
        }
        if (i < active) {
            counts.push_back(count);
        }
    }
    StsFrameConfig config = makeCanonicalConfig(*mode, counts);
    if (!config.isValid()) {
        return std::nullopt;
    }
    return config;
}

} // namespace uwb_sts
