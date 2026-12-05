#include "zstd_audit_internal.hpp"

#include <cstdio>

namespace zstd_audit::detail {

namespace {

std::string huff_detail(const char* kind, unsigned log, unsigned symbols, bool kraft,
                        const std::string& extra) {
    char buf[224];
    std::snprintf(buf, sizeof(buf),
                  "Huffman %s tableLog=%u symbols=%u kraft=%s%s%s",
                  kind, log, symbols, kraft ? "ok" : "fail",
                  extra.empty() ? "" : " — ", extra.c_str());
    return std::string(buf);
}

// Validate the direct 4-bit-weight representation with the same Kraft
// invariant as the reference decoder: explicitly stored weights contribute
// 2^(w-1) on the 2^tableLog scale, and the final (last present) symbol
// weight is implied so the remainder must be a clean power of two.
bool validate_direct_kraft(const std::vector<unsigned>& weights, unsigned& table_log,
                           std::string& error) {
    unsigned max_weight = 0;
    unsigned explicit_nonzero = 0;
    for (unsigned w : weights) {
        if (w > 15) {
            error = "weight outside 4-bit field";
            return false;
        }
        if (w > max_weight) max_weight = w;
        if (w != 0) ++explicit_nonzero;
    }
    if (max_weight == 0) {
        error = "all weights zero";
        return false;
    }
    table_log = max_weight;
    if (table_log > kHuffmanMaxWeight) {
        error = "weight/table log exceeds Huffman ceiling 12";
        return false;
    }

    std::uint64_t weight_total = 0;
    for (unsigned w : weights) {
        if (w != 0) weight_total += (std::uint64_t{1} << (w - 1));
    }
    const std::uint64_t scale = std::uint64_t{1} << table_log;
    if (weight_total >= scale) {
        error = "Kraft sum exceeds scale (no slot for implied last symbol)";
        return false;
    }
    const std::uint64_t rest = scale - weight_total;
    if ((rest & (rest - 1)) != 0) {
        error = "Kraft remainder is not a power of two";
        return false;
    }
    const unsigned last_weight = static_cast<unsigned>(63 - __builtin_clzll(rest)) + 1;
    if (last_weight > table_log) {
        error = "implied last weight exceeds table log";
        return false;
    }
    // The implied final symbol makes the alphabet contain explicit_nonzero+1
    // present symbols; a usable Huffman tree needs at least two.
    if (explicit_nonzero == 0) {
        error = "fewer than two present symbols";
        return false;
    }
    return true;
}

}  // namespace

HuffmanTableResult audit_huffman_table(Cursor& cur, std::size_t section_end) {
    HuffmanTableResult result;
    const std::size_t header_start = cur.pos();

    std::uint8_t header_byte = 0;
    if (!cur.read_u8(header_byte)) {
        result.err_code = Code::HuffmanHeaderTruncated;
        result.err_detail = "missing Huffman_Table_Header";
        return result;
    }

    if (header_byte < 128) {
        // RFC 8878 4.2.1.1: the weight series is FSE-compressed and the
        // FSE series occupies exactly header_byte bytes.
        result.fse_compressed_weights = true;
        const unsigned series_len = header_byte;
        if (cur.remaining() < series_len || header_start + 1 + series_len > section_end) {
            result.err_code = Code::HuffmanFseSeriesTruncated;
            result.err_detail = huff_detail("FSE-weights", 0, 0, false,
                                            "declared series length " + std::to_string(series_len) + " exceeds section");
            return result;
        }

        Cursor series_cur(cur.buffer(), cur.pos(), cur.pos() + series_len);
        FseTableResult fse = audit_fse_table(series_cur, 255, 15);
        result.embedded_fse = fse;
        result.table_log = fse.table_log;
        result.symbol_count = fse.symbol_count;
        if (!fse.ok) {
            result.err_code = fse.err_code == Code::FseAccuracyLogTooLarge
                                  ? Code::HuffmanTableInvalid
                                  : fse.err_code;
            result.err_detail = fse.err_detail;
            return result;
        }
        // The remaining series bytes are the two-state FSE weight bitstream;
        // structural bounds and the distribution table are validated here.
        cur.seek(header_start + 1 + series_len);
        result.kraft_ok = false;  // weights require full FSE decode
        result.ok = true;
        return result;
    }

    // Direct representation: each weight is a 4-bit field, two per byte,
    // first weight in the high nibble. Number of explicit weights is
    // headerByte - 127; the final symbol weight is implied by Kraft.
    const unsigned explicit_count = static_cast<unsigned>(header_byte - 127);
    const unsigned nibble_bytes = (explicit_count + 1) / 2;
    if (explicit_count == 0 || explicit_count > 128) {
        result.err_code = Code::HuffmanWeightOutOfRange;
        result.err_detail = huff_detail("direct", 0, explicit_count + 1, false,
                                        "headerByte encodes an unsupported weight count");
        return result;
    }
    if (cur.remaining() < nibble_bytes || header_start + 1 + nibble_bytes > section_end) {
        result.err_code = Code::HuffmanHeaderTruncated;
        result.err_detail = huff_detail("direct", 0, explicit_count + 1, false,
                                        "need " + std::to_string(nibble_bytes) + " nibble bytes");
        return result;
    }

    const std::uint8_t* nibbles = cur.take(nibble_bytes);
    result.weights.resize(explicit_count);
    for (unsigned i = 0; i < explicit_count; ++i) {
        std::uint8_t byte = nibbles[i / 2];
        result.weights[i] = ((i & 1u) == 0) ? static_cast<unsigned>(byte >> 4)
                                            : static_cast<unsigned>(byte & 0x0Fu);
    }
    result.symbol_count = explicit_count + 1;  // includes the implied last symbol

    unsigned kraft_log = 0;
    std::string kraft_error;
    if (!validate_direct_kraft(result.weights, kraft_log, kraft_error)) {
        const bool log_too_large = kraft_error.find("ceiling") != std::string::npos;
        result.err_code = log_too_large ? Code::HuffmanTableLogTooLarge : Code::HuffmanKraftInvalid;
        result.table_log = kraft_log;
        result.err_detail = huff_detail("direct", kraft_log, result.symbol_count, false, kraft_error);
        return result;
    }
    result.table_log = kraft_log;
    result.kraft_ok = true;
    result.ok = true;
    return result;
}

}  // namespace zstd_audit::detail
