#pragma once

// Test-only / sample-generator helper for constructing synthetic HEVC
// Annex-B streams. Header-only, zero dependencies beyond the standard library.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hgbuild {

class BitWriter {
public:
    void writeBit(std::uint32_t bit) {
        if (bitPosInByte_ == 0) {
            bytes_.push_back(0);
        }
        if (bit != 0) {
            bytes_.back() |= static_cast<std::uint8_t>(
                1u << (7u - bitPosInByte_));
        }
        ++bitPosInByte_;
        if (bitPosInByte_ == 8) {
            bitPosInByte_ = 0;
        }
        ++totalBits_;
    }

    void writeBits(unsigned n, std::uint64_t value) {
        for (unsigned i = n; i > 0; --i) {
            writeBit(static_cast<std::uint32_t>((value >> (i - 1)) & 1u));
        }
    }

    /// Encode an unsigned Exp-Golomb codeNum.
    void writeUe(std::uint32_t codeNum) {
        // m = floor(log2(codeNum + 1))
        std::uint32_t m = 0;
        while ((std::uint64_t{1} << (m + 1)) <=
               static_cast<std::uint64_t>(codeNum) + 1) {
            ++m;
        }
        for (std::uint32_t i = 0; i < m; ++i) {
            writeBit(0);
        }
        writeBit(1);
        const std::uint64_t suffix =
            static_cast<std::uint64_t>(codeNum) - ((std::uint64_t{1} << m) - 1);
        writeBits(m, suffix);
    }

    /// Encode a signed Exp-Golomb value.
    void writeSe(std::int32_t value) {
        std::uint32_t codeNum;
        if (value > 0) {
            codeNum = 2u * static_cast<std::uint32_t>(value) - 1u;
        } else if (value < 0) {
            codeNum = 2u * static_cast<std::uint32_t>(-static_cast<std::int64_t>(value));
        } else {
            codeNum = 0;
        }
        writeUe(codeNum);
    }

    /// Append rbsp_trailing_bits: one 1 bit followed by alignment zeros.
    void writeRbspTrailing() {
        writeBit(1);
        while (bitPosInByte_ != 0) {
            writeBit(0);
        }
    }

    std::size_t bitCount() const { return totalBits_; }
    const std::vector<std::uint8_t>& bytes() const { return bytes_; }
    std::vector<std::uint8_t> takeBytes() { return std::move(bytes_); }

private:
    std::vector<std::uint8_t> bytes_;
    unsigned bitPosInByte_ = 0;
    std::size_t totalBits_ = 0;
};

/// Insert emulation prevention bytes (00 00 03) exactly like an Annex-B
/// encoder would for the byte sequences 00 00 00/01/02/03.
inline std::vector<std::uint8_t> escapeEmulationPrevention(
    const std::vector<std::uint8_t>& rbsp) {
    std::vector<std::uint8_t> out;
    out.reserve(rbsp.size() + rbsp.size() / 8 + 4);
    std::size_t consecutiveZeros = 0;
    for (std::uint8_t byte : rbsp) {
        if (consecutiveZeros >= 2 && byte <= 0x03) {
            out.push_back(0x03);
            consecutiveZeros = 0;
        }
        out.push_back(byte);
        if (byte == 0x00) {
            ++consecutiveZeros;
        } else {
            consecutiveZeros = 0;
        }
    }
    return out;
}

/// Frame an RBSP payload as one Annex-B NAL unit with a 4-byte start code
/// and a decoded 2-byte HEVC NAL header. `payload` is the raw RBSP (EP will
/// be applied unless `escape` is false).
inline std::vector<std::uint8_t> frameNalu(
    std::uint8_t nalUnitType,
    const std::vector<std::uint8_t>& rbsp,
    std::uint8_t nuhLayerId = 0,
    std::uint8_t nuhTemporalIdPlus1 = 1,
    bool escape = true) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + 2 + rbsp.size() + rbsp.size() / 8 + 4);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);

    const std::uint8_t byte0 = static_cast<std::uint8_t>(
        ((nalUnitType & 0x3F) << 1) | ((nuhLayerId >> 5) & 0x01u));
    const std::uint8_t byte1 = static_cast<std::uint8_t>(
        ((nuhLayerId & 0x1F) << 3) | (nuhTemporalIdPlus1 & 0x07u));
    out.push_back(byte0);
    out.push_back(byte1);

    const std::vector<std::uint8_t> payload =
        escape ? escapeEmulationPrevention(rbsp) : rbsp;
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

/// Frame a NALU with an arbitrary already-on-wire payload (used to inject
/// malformed emulation prevention sequences).
inline std::vector<std::uint8_t> frameRawNalu(
    std::uint8_t nalUnitType,
    const std::vector<std::uint8_t>& wirePayload,
    std::uint8_t nuhLayerId = 0,
    std::uint8_t nuhTemporalIdPlus1 = 1,
    bool fourByteStartCode = true) {
    std::vector<std::uint8_t> out;
    if (fourByteStartCode) {
        out.push_back(0x00);
        out.push_back(0x00);
        out.push_back(0x00);
        out.push_back(0x01);
    } else {
        out.push_back(0x00);
        out.push_back(0x00);
        out.push_back(0x01);
    }
    const std::uint8_t byte0 = static_cast<std::uint8_t>(
        ((nalUnitType & 0x3F) << 1) | ((nuhLayerId >> 5) & 0x01u));
    const std::uint8_t byte1 = static_cast<std::uint8_t>(
        ((nuhLayerId & 0x1F) << 3) | (nuhTemporalIdPlus1 & 0x07u));
    out.push_back(byte0);
    out.push_back(byte1);
    out.insert(out.end(), wirePayload.begin(), wirePayload.end());
    return out;
}

inline std::vector<std::uint8_t> concatenate(
    const std::vector<std::vector<std::uint8_t>>& parts) {
    std::vector<std::uint8_t> out;
    std::size_t total = 0;
    for (const auto& part : parts) {
        total += part.size();
    }
    out.reserve(total);
    for (const auto& part : parts) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

}  // namespace hgbuild
