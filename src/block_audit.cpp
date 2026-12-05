#include "zstd_audit_internal.hpp"

#include <cstdio>

namespace zstd_audit::detail {

namespace {

void add_table(BlockReport& block, TableReport table) { block.tables.push_back(std::move(table)); }

}  // namespace

void audit_compressed_block(Cursor& blk, FrameReport& frame, BlockReport& block,
                            int frame_ordinal, FrameEntropyState& state,
                            const Options& options) {
    auto issue = [&](Code code, std::uint64_t offset, const std::string& detail) {
        emit(frame, &block, code, offset, frame_ordinal, block.index, detail);
    };

    if (!options.audit_entropy_tables) {
        return;
    }

    const std::size_t lit_header_start = blk.pos();
    std::uint8_t h0 = 0;
    if (!blk.read_u8(h0)) {
        issue(Code::LiteralsHeaderTruncated, lit_header_start, "missing Literals_Section_Header");
        return;
    }

    const unsigned lit_type = h0 & 0x03u;
    const unsigned size_format = (h0 >> 2) & 0x03u;
    const char* lit_type_name[] = {"Raw", "RLE", "Compressed", "Treeless"};

    // ---- Raw / RLE literals: only Regenerated_Size is present, with the
    // quirky 1/2/3-byte encoding described in RFC 8878 3.1.1.3.1.1.
    if (lit_type == 0 || lit_type == 1) {
        std::uint64_t regenerated = 0;
        if ((h0 & 0x04u) == 0) {
            regenerated = h0 >> 3;  // 5 bits in the top of the byte
        } else if ((h0 & 0x08u) == 0) {
            std::uint8_t b1 = 0;
            if (!blk.read_u8(b1)) {
                issue(Code::LiteralsHeaderTruncated, blk.pos(), "truncated 2-byte literals size");
                return;
            }
            regenerated = static_cast<std::uint64_t>(h0 >> 4) |
                          (static_cast<std::uint64_t>(b1) << 4);
        } else {
            std::uint8_t b1 = 0, b2 = 0;
            if (!blk.read_u8(b1) || !blk.read_u8(b2)) {
                issue(Code::LiteralsHeaderTruncated, blk.pos(), "truncated 3-byte literals size");
                return;
            }
            regenerated = static_cast<std::uint64_t>(h0 >> 4) |
                          (static_cast<std::uint64_t>(b1) << 4) |
                          (static_cast<std::uint64_t>(b2) << 12);
        }

        if (lit_type == 0) {
            if (blk.remaining() < regenerated) {
                issue(Code::LiteralsSectionTruncated, blk.end(),
                      "Raw literals declare " + std::to_string(regenerated) + " bytes but block ends");
                return;
            }
            blk.skip(static_cast<std::size_t>(regenerated));
        } else {
            std::uint8_t repeated = 0;
            if (!blk.read_u8(repeated)) {
                issue(Code::LiteralsSectionTruncated, blk.pos(), "RLE literals missing repeated byte");
                return;
            }
            block.repeated_byte = repeated;
        }
        char note[160];
        std::snprintf(note, sizeof(note), "%s literals regenerated=%llu",
                      lit_type_name[lit_type],
                      static_cast<unsigned long long>(regenerated));
        add_table(block, TableReport{"literals", 0, 0, 0, false, true, note});
    } else {
        // ---- Compressed / Treeless literals: both sizes, LSB bit packing.
        std::uint64_t regenerated = 0;
        std::uint64_t compressed = 0;
        unsigned stream_count = 1;
        unsigned header_extra = 0;

        if (size_format == 0 || size_format == 1) {
            header_extra = 2;
            std::uint8_t b1 = 0, b2 = 0;
            if (!blk.read_u8(b1) || !blk.read_u8(b2)) {
                issue(Code::LiteralsHeaderTruncated, blk.pos(), "truncated 3-byte literals header");
                return;
            }
            const std::uint32_t lhc = static_cast<std::uint32_t>(h0) |
                                      (static_cast<std::uint32_t>(b1) << 8) |
                                      (static_cast<std::uint32_t>(b2) << 16);
            regenerated = (lhc >> 4) & 0x3FFu;
            compressed = (lhc >> 14) & 0x3FFu;
            stream_count = (size_format == 1) ? 4 : 1;
        } else if (size_format == 2) {
            header_extra = 3;
            std::uint8_t b1 = 0, b2 = 0, b3 = 0;
            if (!blk.read_u8(b1) || !blk.read_u8(b2) || !blk.read_u8(b3)) {
                issue(Code::LiteralsHeaderTruncated, blk.pos(), "truncated 4-byte literals header");
                return;
            }
            const std::uint32_t lhc = static_cast<std::uint32_t>(h0) |
                                      (static_cast<std::uint32_t>(b1) << 8) |
                                      (static_cast<std::uint32_t>(b2) << 16) |
                                      (static_cast<std::uint32_t>(b3) << 24);
            regenerated = (lhc >> 4) & 0x3FFFu;
            compressed = lhc >> 18;
            stream_count = 4;
        } else {
            header_extra = 4;
            std::uint8_t hdr[5] = {h0, 0, 0, 0, 0};
            for (unsigned i = 1; i < 5; ++i) {
                if (!blk.read_u8(hdr[i])) {
                    issue(Code::LiteralsHeaderTruncated, blk.pos(), "truncated 5-byte literals header");
                    return;
                }
            }
            std::uint64_t lhc = 0;
            for (unsigned i = 0; i < 5; ++i) lhc |= static_cast<std::uint64_t>(hdr[i]) << (8 * i);
            regenerated = (lhc >> 4) & 0x3FFFFull;
            compressed = (lhc >> 22) & 0x3FFFFull;
            stream_count = 4;
        }
        (void)header_extra;
        (void)regenerated;

        const std::size_t content_start = blk.pos();
        const std::uint64_t content_end64 = static_cast<std::uint64_t>(content_start) + compressed;
        if (content_end64 > static_cast<std::uint64_t>(blk.end())) {
            issue(Code::LiteralsSectionTruncated, blk.end(),
                  "literals Compressed_Size " + std::to_string(compressed) +
                      " overruns block payload (remaining " +
                      std::to_string(blk.end() - content_start) + ")");
            return;
        }
        const std::size_t content_end = static_cast<std::size_t>(content_end64);

        std::size_t huff_desc_end = content_start;
        if (lit_type == 2) {
            const std::size_t table_start = blk.pos();
            HuffmanTableResult huff = audit_huffman_table(blk, content_end);
            huff_desc_end = blk.pos();
            TableReport tr;
            tr.kind = huff.fse_compressed_weights ? "huffman-fse-weights" : "huffman-direct";
            tr.table_log = huff.table_log;
            tr.symbols = huff.symbol_count;
            tr.kraft_ok = huff.kraft_ok;
            tr.valid = huff.ok;
            tr.probability_sum = huff.embedded_fse.probability_sum;
            tr.note = huff.ok ? "Kraft/table checks passed" : huff.err_detail;
            add_table(block, std::move(tr));
            if (!huff.ok) {
                issue(huff.err_code, table_start, huff.err_detail);
            }
            state.has_huffman_table = true;
        } else {
            if (!state.has_huffman_table) {
                issue(Code::TreelessWithoutPreviousTable, lit_header_start,
                      "Treeless_Literals_Block requires a Huffman table from a previous "
                      "Compressed_Literals_Block in the frame (RFC 8878 3.1.1.3.1.1)");
            }
            add_table(block, TableReport{"huffman-treeless", 0, 0, 0, false,
                                         state.has_huffman_table,
                                         state.has_huffman_table ? "reuses previous Huffman table"
                                                                  : "no previous Huffman table"});
        }

        if (stream_count == 4) {
            const std::size_t jump_start = blk.pos();
            std::uint16_t s1 = 0, s2 = 0, s3 = 0;
            if (!blk.read_le16(s1) || !blk.read_le16(s2) || !blk.read_le16(s3)) {
                issue(Code::JumpTableTruncated, jump_start, "truncated 6-byte Jump_Table");
                return;
            }
            const std::uint64_t huff_desc_size =
                static_cast<std::uint64_t>(huff_desc_end - content_start);
            const std::uint64_t total_streams = compressed - huff_desc_size;
            const std::uint64_t accounted = 6ull + s1 + s2 + s3;
            if (accounted > total_streams) {
                issue(Code::JumpTableSizeConflict, jump_start,
                      "Jump_Table stream sizes " + std::to_string(s1) + "," + std::to_string(s2) +
                          "," + std::to_string(s3) + " plus 6 exceed Total_Streams_Size " +
                          std::to_string(total_streams));
            }
            TableReport jt;
            jt.kind = "jump-table-4streams";
            jt.valid = accounted <= total_streams;
            jt.note = "stream sizes " + std::to_string(s1) + "," + std::to_string(s2) + "," +
                      std::to_string(s3) + " (stream4 derived)";
            add_table(block, std::move(jt));
        }

        // Sequences section begins immediately after the whole literals content
        // (Compressed_Size includes the Huffman_Tree_Description, RFC 8878).
        if (!blk.seek(content_end)) {
            issue(Code::LiteralsSectionTruncated, content_end, "internal seek failed");
            return;
        }
    }

    // ---- Sequences_Section ----
    const std::size_t seq_start = blk.pos();
    std::uint8_t count_byte = 0;
    if (!blk.read_u8(count_byte)) {
        issue(Code::SequencesHeaderTruncated, seq_start, "missing Number_of_Sequences");
        return;
    }
    std::uint64_t sequence_count = 0;
    std::size_t modes_offset = seq_start + 1;
    if (count_byte < 0x80) {
        sequence_count = count_byte;
    } else if (count_byte < 0xFF) {
        std::uint8_t second = 0;
        if (!blk.read_u8(second)) {
            issue(Code::SequenceCountInvalid, seq_start, "truncated 2-byte sequence count");
            return;
        }
        sequence_count = (static_cast<std::uint64_t>(count_byte - 0x80) << 8) | second;
        modes_offset = seq_start + 2;
    } else {
        std::uint16_t wide = 0;
        if (!blk.read_le16(wide)) {
            issue(Code::SequenceCountInvalid, seq_start, "truncated 3-byte sequence count");
            return;
        }
        sequence_count = static_cast<std::uint64_t>(wide) + 0x7F00ull;
        modes_offset = seq_start + 3;
    }
    (void)sequence_count;

    std::uint8_t modes = 0;
    if (!blk.read_u8(modes)) {
        issue(Code::SequencesHeaderTruncated, modes_offset, "missing Symbol_Compression_Modes byte");
        return;
    }
    if ((modes & 0x03u) != 0) {
        issue(Code::CompressionModesReservedBits, modes_offset,
              "Symbol_Compression_Modes low 2 reserved bits must be zero (got 0x" +
                  [&] { char b[4]; std::snprintf(b, sizeof(b), "%02x", modes); return std::string(b); }() + ")");
    }

    struct TableSpec {
        const char* name;
        unsigned mode;
        unsigned max_symbol;
        unsigned max_log;
        bool& inherited;
    };
    TableSpec specs[] = {
        {"LL", (modes >> 6) & 0x03u, kMaxLlSymbol, kMaxLlLog, state.has_ll_fse},
        {"OF", (modes >> 4) & 0x03u, kMaxOfSymbol, kMaxOfLog, state.has_of_fse},
        {"ML", (modes >> 2) & 0x03u, kMaxMlSymbol, kMaxMlLog, state.has_ml_fse},
    };
    const char* mode_names[] = {"Predefined", "RLE", "FSE_Compressed", "Repeat"};

    for (TableSpec& spec : specs) {
        if (spec.mode == 0) {
            add_table(block, TableReport{std::string("fse-") + spec.name + "-predefined", 0, 0,
                                         0, false, true, "predefined distribution (RFC appendix)"});
        } else if (spec.mode == 1) {
            const std::size_t sym_offset = blk.pos();
            std::uint8_t symbol = 0;
            if (!blk.read_u8(symbol)) {
                issue(Code::SequencesHeaderTruncated, sym_offset,
                      std::string(spec.name) + " RLE table missing symbol byte");
                return;
            }
            const bool in_range = symbol <= spec.max_symbol;
            if (!in_range) {
                issue(Code::FseSymbolOutOfRange, sym_offset,
                      std::string(spec.name) + " RLE symbol " + std::to_string(symbol) +
                          " exceeds max " + std::to_string(spec.max_symbol));
            }
            TableReport tr{std::string("fse-") + spec.name + "-rle", 0, 1, 1u << 0,
                           false, in_range,
                           "single symbol " + std::to_string(symbol)};
            add_table(block, std::move(tr));
        } else if (spec.mode == 2) {
            const std::size_t table_offset = blk.pos();
            FseTableResult fse = audit_fse_table(blk, spec.max_symbol, spec.max_log);
            TableReport tr;
            tr.kind = std::string("fse-") + spec.name;
            tr.table_log = fse.table_log;
            tr.symbols = fse.symbol_count;
            tr.probability_sum = fse.probability_sum;
            tr.valid = fse.ok;
            tr.note = fse.ok ? "accuracy/probability checks passed" : fse.err_detail;
            add_table(block, std::move(tr));
            if (!fse.ok) {
                issue(fse.err_code, table_offset,
                      std::string(spec.name) + " table: " + fse.err_detail);
            } else {
                spec.inherited = true;
            }
        } else {
            if (!spec.inherited) {
                issue(Code::RepeatWithoutPreviousTable, blk.pos(),
                      std::string(spec.name) + " Repeat_Mode references no table from a previous block");
            }
            add_table(block, TableReport{std::string("fse-") + spec.name + "-repeat", 0, 0, 0,
                                         false, spec.inherited,
                                         spec.inherited ? "inherits previous block table"
                                                        : "repeat with no prior table"});
        }
    }

    (void)mode_names;
}

}  // namespace zstd_audit::detail
