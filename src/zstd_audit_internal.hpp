#pragma once

#include "zstd_audit/zstd_audit.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace zstd_audit::detail {

constexpr std::uint32_t kStandardMagic = 0xFD2FB528u;
constexpr std::uint32_t kSkippableMagicBase = 0x184D2A50u;
constexpr std::uint32_t kSkippableMagicMax = 0x184D2A5Fu;
constexpr std::uint32_t kMaxBlockSize = (1u << 21) - 1;  // 0x1FFFFF

constexpr unsigned kMaxLlSymbol = 35;
constexpr unsigned kMaxOfSymbol = 30;
constexpr unsigned kMaxMlSymbol = 52;
constexpr unsigned kMaxLlLog = 9;
constexpr unsigned kMaxOfLog = 8;
constexpr unsigned kMaxMlLog = 9;
constexpr unsigned kHuffmanMaxWeight = 12;  // zstd Huffman table log ceiling

inline bool in_skippable_range(std::uint32_t magic) noexcept {
    return magic >= kSkippableMagicBase && magic <= kSkippableMagicMax;
}

// Checked unsigned addition for 64-bit offset accumulation.
inline bool checked_add_u64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) noexcept {
    if (a > UINT64_MAX - b) return false;
    out = a + b;
    return true;
}

// Bounds-checked cursor over an absolute sub-range of the input buffer.
// All positions are absolute offsets into the audited buffer so findings
// can report precise offsets without re-base arithmetic.
class Cursor {
public:
    Cursor(const std::uint8_t* buf, std::size_t start, std::size_t end)
        : buf_(buf), start_(start), end_(end), pos_(start) {}

    const std::uint8_t* buffer() const noexcept { return buf_; }
    std::size_t start() const noexcept { return start_; }
    std::size_t end() const noexcept { return end_; }
    std::size_t pos() const noexcept { return pos_; }
    std::size_t remaining() const noexcept { return pos_ <= end_ ? end_ - pos_ : 0; }

    bool seek(std::size_t p) noexcept {
        if (p < start_ || p > end_) return false;
        pos_ = p;
        return true;
    }

    bool need(std::size_t n) const noexcept { return n <= end_ - pos_; }

    bool read_u8(std::uint8_t& out) noexcept {
        if (!need(1)) return false;
        out = buf_[pos_];
        ++pos_;
        return true;
    }

    bool read_le16(std::uint16_t& out) noexcept {
        if (!need(2)) return false;
        out = static_cast<std::uint16_t>(buf_[pos_] |
                                        (static_cast<std::uint16_t>(buf_[pos_ + 1]) << 8));
        pos_ += 2;
        return true;
    }

    bool read_le24(std::uint32_t& out) noexcept {
        if (!need(3)) return false;
        out = static_cast<std::uint32_t>(buf_[pos_]) |
              (static_cast<std::uint32_t>(buf_[pos_ + 1]) << 8) |
              (static_cast<std::uint32_t>(buf_[pos_ + 2]) << 16);
        pos_ += 3;
        return true;
    }

    bool read_le32(std::uint32_t& out) noexcept {
        if (!need(4)) return false;
        out = static_cast<std::uint32_t>(buf_[pos_]) |
              (static_cast<std::uint32_t>(buf_[pos_ + 1]) << 8) |
              (static_cast<std::uint32_t>(buf_[pos_ + 2]) << 16) |
              (static_cast<std::uint32_t>(buf_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    bool read_le64(std::uint64_t& out) noexcept {
        if (!need(8)) return false;
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(buf_[pos_ + i]) << (8 * i);
        out = v;
        pos_ += 8;
        return true;
    }

    const std::uint8_t* take(std::size_t n) noexcept {
        if (!need(n)) return nullptr;
        const std::uint8_t* p = buf_ + pos_;
        pos_ += n;
        return p;
    }

    void skip(std::size_t n) noexcept { pos_ += n; }

private:
    const std::uint8_t* buf_;
    std::size_t start_;
    std::size_t end_;
    std::size_t pos_;
};

// LSB-first bit reader over [base_ + start_bit/8 ...]. Reads assemble the
// first consumed bit as the least significant bit, matching zstd's
// little-endian bit packing.
class BitReader {
public:
    BitReader(const std::uint8_t* buf, std::size_t byte_start, std::size_t byte_end)
        : buf_(buf), byte_start_(byte_start), byte_end_(byte_end) {}

    bool read(unsigned n, std::uint32_t& out) noexcept {
        if (n == 0) { out = 0; return true; }
        if (n > 32) return false;
        std::uint32_t value = 0;
        for (unsigned i = 0; i < n; ++i) {
            std::size_t bit_index = bits_read_ + i;
            std::size_t byte_pos = byte_start_ + (bit_index >> 3);
            if (byte_pos >= byte_end_) return false;
            unsigned bit_in_byte = static_cast<unsigned>(bit_index & 7u);
            std::uint32_t bit = (buf_[byte_pos] >> bit_in_byte) & 1u;
            value |= bit << i;
        }
        bits_read_ += n;
        out = value;
        return true;
    }

    std::size_t bits_read() const noexcept { return bits_read_; }
    std::size_t bytes_consumed() const noexcept { return (bits_read_ + 7) / 8; }

private:
    const std::uint8_t* buf_;
    std::size_t byte_start_;
    std::size_t byte_end_;
    std::size_t bits_read_ = 0;
};

// Cross-block entropy-table inheritance state for one standard frame.
struct FrameEntropyState {
    bool has_huffman_table = false;  // a Compressed_Literals block defined one
    bool has_ll_fse = false;
    bool has_of_fse = false;
    bool has_ml_fse = false;
};

// Append a finding to the frame report and (optionally) the block report.
void emit(FrameReport& frame, BlockReport* block, Code code, std::uint64_t offset,
          int frame_ordinal, int block_index, const std::string& detail);

// Audit an FSE_Table_Description (RFC 8878 4.1.1) at the cursor position.
// On success the cursor is advanced past the description. Returns false and
// fills err_code/err_detail on any malformation.
struct FseTableResult {
    bool ok = false;
    unsigned table_log = 0;
    unsigned symbol_count = 0;
    long long probability_sum = 0;
    std::vector<int> counts;
    Code err_code = Code::Ok;
    std::string err_detail;
};

FseTableResult audit_fse_table(Cursor& cur, unsigned max_symbol, unsigned max_log);

// Audit a Huffman_Tree_Description for a Compressed_Literals block.
// Advances the cursor past the whole description (header + weights).
struct HuffmanTableResult {
    bool ok = false;
    bool fse_compressed_weights = false;
    unsigned table_log = 0;
    unsigned symbol_count = 0;
    bool kraft_ok = false;
    std::vector<unsigned> weights;
    FseTableResult embedded_fse;
    Code err_code = Code::Ok;
    std::string err_detail;
};

HuffmanTableResult audit_huffman_table(Cursor& cur, std::size_t section_end);

// Audit one Compressed_Block payload (literals + sequences). The cursor range
// is exactly the block payload [payload_offset, payload_offset + block_size).
void audit_compressed_block(Cursor& block_cur, FrameReport& frame, BlockReport& block,
                            int frame_ordinal, FrameEntropyState& state,
                            const Options& options);

std::string format_u64(std::uint64_t value);

}  // namespace zstd_audit::detail
