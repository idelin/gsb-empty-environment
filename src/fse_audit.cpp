#include "zstd_audit_internal.hpp"

#include <cstdio>

namespace zstd_audit::detail {

namespace {

std::string fse_detail(unsigned log, unsigned symbols, long long sum, const char* extra) {
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "FSE tableLog=%u symbols=%u probabilitySum=%lld scale=%u%s%s",
                  log, symbols, static_cast<long long>(sum), 1u << log,
                  extra ? " " : "", extra ? extra : "");
    return std::string(buf);
}

}  // namespace

FseTableResult audit_fse_table(Cursor& cur, unsigned max_symbol, unsigned max_log) {
    FseTableResult result;
    const std::size_t start = cur.pos();
    BitReader bits(cur.buffer(), start, cur.end());

    std::uint32_t nibble = 0;
    if (!bits.read(4, nibble)) {
        result.err_code = Code::FseTableTruncated;
        result.err_detail = "truncated FSE table header";
        return result;
    }

    const unsigned table_log = nibble + 5u;  // Accuracy_Log = low4 + 5
    result.table_log = table_log;

    if (table_log > 15u) {
        result.err_code = Code::FseAccuracyLogInvalid;
        result.err_detail = fse_detail(table_log, 0, 0, "accuracy log out of range (5..15)");
        return result;
    }
    if (table_log > max_log) {
        result.err_code = Code::FseAccuracyLogTooLarge;
        result.err_detail = fse_detail(table_log, 0, 0,
                                      ("exceeds per-table maximum " + std::to_string(max_log)).c_str());
        return result;
    }

    const std::uint32_t table_size = 1u << table_log;
    int remaining = static_cast<int>(table_size) + 1;  // +1 for extra accuracy
    int threshold = static_cast<int>(table_size);
    unsigned nb_bits = table_log + 1;
    unsigned charnum = 0;
    const unsigned max_symbols = max_symbol + 1;
    bool previous_zero = false;

    while (remaining > 1 && charnum < max_symbols) {
        if (previous_zero) {
            // RFC 8878 4.1.1 / FSE NCount shorthand: after a zero-count
            // symbol, runs of further zero symbols are encoded as 2-bit
            // repeat codes. Code 0b11 means "add 3 zeros and continue";
            // the terminating code (0..2) adds that many zeros.
            unsigned zero_end = charnum;
            for (;;) {
                std::uint32_t repeat_code = 0;
                if (!bits.read(2, repeat_code)) {
                    result.err_code = Code::FseTableTruncated;
                    result.err_detail = fse_detail(table_log, charnum, 0,
                                                   "truncated zero-repeat code");
                    return result;
                }
                if (repeat_code == 3) {
                    zero_end += 3;
                } else {
                    zero_end += repeat_code;
                    break;
                }
            }
            if (zero_end > max_symbols) {
                result.err_code = Code::FseSymbolOutOfRange;
                result.err_detail = fse_detail(table_log, charnum, 0,
                                               "zero-repeat run exceeds symbol maximum");
                return result;
            }
            while (charnum < zero_end) {
                result.counts.push_back(0);
                ++charnum;
            }
            previous_zero = false;
            continue;
        }

        const int max_count = (2 * threshold - 1) - remaining;
        if (max_count < 0 || nb_bits < 2 || nb_bits > 32) {
            result.err_code = Code::FseProbabilitySumMismatch;
            result.err_detail = fse_detail(table_log, charnum, 0, "count state machine invariant failed");
            return result;
        }

        std::uint32_t low = 0;
        if (!bits.read(nb_bits - 1, low)) {
            result.err_code = Code::FseTableTruncated;
            result.err_detail = fse_detail(table_log, charnum, 0, "truncated normalized-count bitstream");
            return result;
        }

        int encoded_count;
        if (static_cast<int>(low) < max_count) {
            encoded_count = static_cast<int>(low);
        } else {
            std::uint32_t extra_bit = 0;
            if (!bits.read(1, extra_bit)) {
                result.err_code = Code::FseTableTruncated;
                result.err_detail = fse_detail(table_log, charnum, 0, "truncated wide count field");
                return result;
            }
            encoded_count = static_cast<int>(low | (extra_bit << (nb_bits - 1)));
            if (encoded_count >= threshold) encoded_count -= max_count;
        }

        // The wire value is normalized count + 1 ("extra accuracy").
        const int count = encoded_count - 1;
        // Per-symbol counts live on the original 2^Accuracy_Log scale; the
        // adaptive `threshold` only controls variable bit widths and may
        // shrink below a valid count, so it must not be used as the bound.
        if (count < -1 || count > static_cast<int>(table_size)) {
            result.err_code = Code::FseProbabilitySumMismatch;
            result.err_detail = fse_detail(table_log, charnum, 0, "decoded count outside scale");
            return result;
        }

        if (count < 0) remaining -= -count;  // -1 marker contributes one unit
        else remaining -= count;
        result.counts.push_back(count);
        ++charnum;
        previous_zero = (count == 0);

        while (remaining < threshold) {
            --nb_bits;
            threshold >>= 1;
            if (threshold <= 0 || nb_bits < 1) {
                result.err_code = Code::FseProbabilitySumMismatch;
                result.err_detail = fse_detail(table_log, charnum, 0, "adaptive width underflow");
                return result;
            }
        }
    }

    result.symbol_count = charnum;

    if (charnum >= max_symbols && remaining > 1) {
        result.err_code = Code::FseSymbolOutOfRange;
        result.err_detail = fse_detail(table_log, charnum, 0,
                                      ("more than max symbol " + std::to_string(max_symbol)).c_str());
        return result;
    }
    if (remaining != 1) {
        result.err_code = Code::FseProbabilitySumMismatch;
        result.err_detail = fse_detail(table_log, charnum, 0,
                                       "normalized counts do not sum to 2^Accuracy_Log");
        return result;
    }

    // Normalized counts are on the 2^Accuracy_Log scale. The wire encoding
    // additionally uses -1 as a special low-probability marker (encoded as
    // field value 0); the decoder bookkeeping treats it as one probability
    // unit, so the sum invariant is over absolute counts.
    long long sum = 0;
    unsigned nonzero = 0;
    for (int count : result.counts) {
        sum += (count < 0 ? -static_cast<long long>(count) : static_cast<long long>(count));
        if (count != 0) ++nonzero;
    }
    result.probability_sum = sum;

    if (nonzero < 2) {
        result.err_code = Code::FseTooFewSymbols;
        result.err_detail = fse_detail(table_log, charnum, sum, "FSE distribution needs >= 2 nonzero symbols");
        return result;
    }
    if (sum != static_cast<long long>(table_size)) {
        result.err_code = Code::FseProbabilitySumMismatch;
        result.err_detail = fse_detail(table_log, charnum, sum, "probability sum mismatch");
        return result;
    }

    const std::size_t consumed = bits.bytes_consumed();
    if (!cur.seek(start + consumed)) {
        result.err_code = Code::FseTableTruncated;
        result.err_detail = "table consumption exceeds block";
        return result;
    }
    result.ok = true;
    return result;
}

}  // namespace zstd_audit::detail
