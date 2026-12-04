#pragma once

#include <cstddef>
#include <cstdint>

namespace hevc_guard::detail {

enum class UeStatus {
    Ok,
    EndOfStream,
    ExpGolombOverflow,
};

/// Bounds-checked MSB-first bit reader over an RBSP byte buffer.
///
/// The Exp-Golomb decoders deliberately cap leading zero bits at 31 so that
/// the classic `1 << leading_zeros` 32-bit shift overflow is impossible and
/// an attacker-controlled long zero run is reported instead of corrupting
/// memory.
class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size) noexcept;

    bool readBit(std::uint8_t& bit);

    /// Read `n` bits (1..64) into `value`, MSB first.
    bool readBits(unsigned n, std::uint64_t& value);

    /// Skip `n` bits without interpreting them.
    bool skipBits(std::size_t n);

    /// Unsigned Exp-Golomb (ue(v)).
    UeStatus readUe(std::uint32_t& value);

    /// Signed Exp-Golomb (se(v)).
    UeStatus readSe(std::int32_t& value);

    std::size_t bitPosition() const noexcept { return bitPos_; }
    std::size_t totalBits() const noexcept { return size_ * 8; }
    std::size_t remainingBits() const noexcept { return totalBits() - bitPos_; }
    bool atEnd() const noexcept { return bitPos_ >= totalBits(); }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t bitPos_ = 0;
};

}  // namespace hevc_guard::detail
