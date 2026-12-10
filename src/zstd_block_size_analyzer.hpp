#ifndef ZSTD_BLOCK_SIZE_ANALYZER_HPP
#define ZSTD_BLOCK_SIZE_ANALYZER_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace zstd_stream::detail {

// Computes the regenerated size of a compressed block by reading its
// literals header, sequence tables, and sequence bitstream.  It never stores
// decoded bytes and never needs a Huffman decoder: the literals header already
// declares the number of regenerated literal bytes, and the sequence stream
// contributes the sum of match lengths.
//
// State is retained only for FSE re-use (Repeat_Mode) between compressed
// blocks in the same frame.
class CompressedBlockSizeAnalyzer {
public:
    struct Entry {
        std::uint32_t baseline = 0;
        std::uint8_t basebits = 0;
        std::uint8_t bits = 0;
        std::uint16_t base = 0;
    };

    static constexpr std::size_t kEntries = 512;

    void reset() noexcept;
    std::optional<std::uint64_t> analyze(std::span<const std::uint8_t> payload);

private:
    struct Table {
        std::array<Entry, kEntries> entries{};
        std::uint16_t size = 0;
        std::uint8_t bits = 0;
        bool valid = false;
    };

    enum class Kind : std::uint8_t { literal_length = 0, offset = 1, match_length = 2 };

    std::optional<std::size_t> set_table(std::span<const std::uint8_t> data,
                                         std::size_t off, Kind kind,
                                         std::uint8_t mode);
    std::array<Table, 3> tables_{};
};

} // namespace zstd_stream::detail

#endif
