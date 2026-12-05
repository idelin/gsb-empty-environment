#include "zstd_audit_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace zstd_audit {

const char* code_name(Code code) noexcept {
    switch (code) {
        case Code::Ok: return "Ok";
        case Code::InputTruncated: return "InputTruncated";
        case Code::BadMagic: return "BadMagic";
        case Code::SkippableLengthOverflow: return "SkippableLengthOverflow";
        case Code::SkippableTruncated: return "SkippableTruncated";
        case Code::FrameHeaderTruncated: return "FrameHeaderTruncated";
        case Code::ReservedBitSet: return "ReservedBitSet";
        case Code::UnusedBitSet: return "UnusedBitSet";
        case Code::DictionaryIdTruncated: return "DictionaryIdTruncated";
        case Code::ContentSizeTruncated: return "ContentSizeTruncated";
        case Code::WindowDescriptorTruncated: return "WindowDescriptorTruncated";
        case Code::WindowSizeTooLarge: return "WindowSizeTooLarge";
        case Code::ContentSizeTooLarge: return "ContentSizeTooLarge";
        case Code::SingleSegmentSizeConflict: return "SingleSegmentSizeConflict";
        case Code::ChecksumTruncated: return "ChecksumTruncated";
        case Code::BlockHeaderTruncated: return "BlockHeaderTruncated";
        case Code::ReservedBlockType: return "ReservedBlockType";
        case Code::BlockSizeLimitExceeded: return "BlockSizeLimitExceeded";
        case Code::BlockPayloadTruncated: return "BlockPayloadTruncated";
        case Code::RlePayloadTruncated: return "RlePayloadTruncated";
        case Code::LiteralsHeaderTruncated: return "LiteralsHeaderTruncated";
        case Code::LiteralsSectionTruncated: return "LiteralsSectionTruncated";
        case Code::JumpTableTruncated: return "JumpTableTruncated";
        case Code::JumpTableSizeConflict: return "JumpTableSizeConflict";
        case Code::HuffmanHeaderTruncated: return "HuffmanHeaderTruncated";
        case Code::HuffmanFseSeriesTruncated: return "HuffmanFseSeriesTruncated";
        case Code::HuffmanTableInvalid: return "HuffmanTableInvalid";
        case Code::HuffmanWeightOutOfRange: return "HuffmanWeightOutOfRange";
        case Code::HuffmanKraftInvalid: return "HuffmanKraftInvalid";
        case Code::HuffmanTableLogTooLarge: return "HuffmanTableLogTooLarge";
        case Code::TreelessWithoutPreviousTable: return "TreelessWithoutPreviousTable";
        case Code::SequencesHeaderTruncated: return "SequencesHeaderTruncated";
        case Code::SequenceCountInvalid: return "SequenceCountInvalid";
        case Code::CompressionModesReservedBits: return "CompressionModesReservedBits";
        case Code::FseTableTruncated: return "FseTableTruncated";
        case Code::FseAccuracyLogInvalid: return "FseAccuracyLogInvalid";
        case Code::FseAccuracyLogTooLarge: return "FseAccuracyLogTooLarge";
        case Code::FseSymbolOutOfRange: return "FseSymbolOutOfRange";
        case Code::FseTooFewSymbols: return "FseTooFewSymbols";
        case Code::FseProbabilitySumMismatch: return "FseProbabilitySumMismatch";
        case Code::RepeatWithoutPreviousTable: return "RepeatWithoutPreviousTable";
    }
    return "Unknown";
}

const char* code_description(Code code) noexcept {
    switch (code) {
        case Code::Ok: return "no finding";
        case Code::InputTruncated: return "input ends before a complete frame magic";
        case Code::BadMagic: return "neither standard nor skippable zstd magic";
        case Code::SkippableLengthOverflow: return "skippable frame offset accumulation wraps uint64";
        case Code::SkippableTruncated: return "skippable frame declared length exceeds buffer tail";
        case Code::FrameHeaderTruncated: return "Frame_Header_Descriptor is truncated";
        case Code::ReservedBitSet: return "reserved Frame_Header_Descriptor bit is set";
        case Code::UnusedBitSet: return "unused Frame_Header_Descriptor bit is set (bit smuggling)";
        case Code::DictionaryIdTruncated: return "Dictionary_ID field is truncated";
        case Code::ContentSizeTruncated: return "Frame_Content_Size field is truncated";
        case Code::WindowDescriptorTruncated: return "Window_Descriptor byte is missing";
        case Code::WindowSizeTooLarge: return "computed decompression window exceeds policy cap (memory bomb)";
        case Code::ContentSizeTooLarge: return "declared content size exceeds policy cap (memory bomb)";
        case Code::SingleSegmentSizeConflict: return "single-segment FCS conflicts with block sizes";
        case Code::ChecksumTruncated: return "content checksum field is truncated";
        case Code::BlockHeaderTruncated: return "3-byte Block_Header is truncated";
        case Code::ReservedBlockType: return "Block_Type value 3 (reserved)";
        case Code::BlockSizeLimitExceeded: return "Block_Size exceeds the 21-bit RFC limit";
        case Code::BlockPayloadTruncated: return "block payload extends past end of input";
        case Code::RlePayloadTruncated: return "RLE block missing its single repeated byte";
        case Code::LiteralsHeaderTruncated: return "Literals_Section_Header is truncated";
        case Code::LiteralsSectionTruncated: return "literals section overruns its block";
        case Code::JumpTableTruncated: return "4-stream Jump_Table is truncated";
        case Code::JumpTableSizeConflict: return "Jump_Table stream sizes inconsistent";
        case Code::HuffmanHeaderTruncated: return "Huffman_Tree_Description header/weights truncated";
        case Code::HuffmanFseSeriesTruncated: return "FSE-compressed Huffman weight series truncated";
        case Code::HuffmanTableInvalid: return "Huffman weight table is structurally invalid";
        case Code::HuffmanWeightOutOfRange: return "Huffman weight/symbol out of bounds";
        case Code::HuffmanKraftInvalid: return "Huffman weight table fails Kraft completeness";
        case Code::HuffmanTableLogTooLarge: return "Huffman table log exceeds supported ceiling";
        case Code::TreelessWithoutPreviousTable: return "treeless literals block has no prior Huffman table";
        case Code::SequencesHeaderTruncated: return "Sequences_Section header is truncated";
        case Code::SequenceCountInvalid: return "invalid Number_of_Sequences encoding";
        case Code::CompressionModesReservedBits: return "Symbol_Compression_Modes reserved bits set";
        case Code::FseTableTruncated: return "FSE table description bitstream is truncated";
        case Code::FseAccuracyLogInvalid: return "FSE Accuracy_Log out of range";
        case Code::FseAccuracyLogTooLarge: return "FSE Accuracy_Log exceeds per-symbol-type maximum";
        case Code::FseSymbolOutOfRange: return "FSE normalized count references symbol beyond table max";
        case Code::FseTooFewSymbols: return "FSE distribution has fewer than two nonzero symbols";
        case Code::FseProbabilitySumMismatch: return "FSE normalized probabilities do not sum to 2^Accuracy_Log";
        case Code::RepeatWithoutPreviousTable: return "Repeat_Mode references a table not present in earlier block";
    }
    return "unknown code";
}

namespace detail {

void emit(FrameReport& frame, BlockReport* block, Code code, std::uint64_t offset,
          int frame_ordinal, int block_index, const std::string& detail) {
    Finding finding;
    finding.code = code;
    finding.offset = offset;
    finding.frame = frame_ordinal;
    finding.block = block_index;
    finding.detail = detail.empty() ? std::string(code_description(code)) : detail;
    frame.findings.push_back(finding);
    if (block != nullptr) block->findings.push_back(std::move(finding));
}

std::string format_u64(std::uint64_t value) { return std::to_string(value); }

}  // namespace detail

namespace {

using detail::Cursor;
using detail::FrameEntropyState;
using detail::checked_add_u64;
using detail::emit;

void audit_standard_frame(const std::uint8_t* data, std::size_t size, std::uint64_t start,
                          int ordinal, int standard_ordinal, const Options& options,
                          Report& report, FrameReport& frame) {
    frame.ordinal = ordinal;
    frame.standard_ordinal = standard_ordinal;
    frame.skippable = false;
    frame.start = start;

    Cursor fc(data, 0, size);
    if (!fc.seek(static_cast<std::size_t>(start) + 4)) {
        emit(frame, nullptr, Code::FrameHeaderTruncated, start + 4, ordinal, -1, "cannot seek past magic");
        frame.end = size;
        return;
    }

    std::uint8_t fhd = 0;
    const std::uint64_t fhd_offset = static_cast<std::uint64_t>(start) + 4;
    if (!fc.read_u8(fhd)) {
        emit(frame, nullptr, Code::FrameHeaderTruncated, fhd_offset, ordinal, -1,
             "missing Frame_Header_Descriptor");
        frame.end = size;
        return;
    }
    frame.fhd = fhd;

    const unsigned fcs_flag = (fhd >> 6) & 0x03u;
    frame.magic = detail::kStandardMagic;
    frame.single_segment = ((fhd >> 5) & 0x01u) != 0;
    const bool unused_bit = ((fhd >> 4) & 0x01u) != 0;
    const bool reserved_bit = ((fhd >> 3) & 0x01u) != 0;
    frame.content_checksum = ((fhd >> 2) & 0x01u) != 0;
    frame.dictionary_id_flag = static_cast<std::uint8_t>(fhd & 0x03u);

    if (reserved_bit) {
        emit(frame, nullptr, Code::ReservedBitSet, fhd_offset, ordinal, -1,
             "FHD reserved bit (0x08) is set");
    }
    if (unused_bit && options.reject_unused_bit) {
        emit(frame, nullptr, Code::UnusedBitSet, fhd_offset, ordinal, -1,
             "FHD unused bit (0x10) is set");
    }

    static const unsigned kDictIdSize[4] = {0, 1, 2, 4};
    const unsigned dict_size = kDictIdSize[frame.dictionary_id_flag];
    if (dict_size != 0) {
        const std::size_t dict_offset = fc.pos();
        if (dict_size == 1) {
            std::uint8_t id = 0;
            if (!fc.read_u8(id)) {
                emit(frame, nullptr, Code::DictionaryIdTruncated, dict_offset, ordinal, -1, "need 1 Dictionary_ID byte");
                frame.end = size;
                return;
            }
            frame.dictionary_id = id;
        } else if (dict_size == 2) {
            std::uint16_t id = 0;
            if (!fc.read_le16(id)) {
                emit(frame, nullptr, Code::DictionaryIdTruncated, dict_offset, ordinal, -1, "need 2 Dictionary_ID bytes");
                frame.end = size;
                return;
            }
            frame.dictionary_id = id;
        } else {
            std::uint32_t id = 0;
            if (!fc.read_le32(id)) {
                emit(frame, nullptr, Code::DictionaryIdTruncated, dict_offset, ordinal, -1, "need 4 Dictionary_ID bytes");
                frame.end = size;
                return;
            }
            frame.dictionary_id = id;
        }
    }

    // Frame_Content_Size per the FCS_Flag / Single_Segment rules.
    if (frame.single_segment && fcs_flag == 0) {
        std::uint8_t fcs = 0;
        const std::size_t off = fc.pos();
        if (!fc.read_u8(fcs)) {
            emit(frame, nullptr, Code::ContentSizeTruncated, off, ordinal, -1, "need 1-byte FCS");
            frame.end = size;
            return;
        }
        frame.has_content_size = true;
        frame.content_size = fcs;
    } else if (fcs_flag == 1) {
        std::uint16_t raw = 0;
        const std::size_t off = fc.pos();
        if (!fc.read_le16(raw)) {
            emit(frame, nullptr, Code::ContentSizeTruncated, off, ordinal, -1, "need 2-byte FCS");
            frame.end = size;
            return;
        }
        frame.has_content_size = true;
        frame.content_size = static_cast<std::uint64_t>(raw) + 256u;
    } else if (fcs_flag == 2) {
        std::uint32_t raw = 0;
        const std::size_t off = fc.pos();
        if (!fc.read_le32(raw)) {
            emit(frame, nullptr, Code::ContentSizeTruncated, off, ordinal, -1, "need 4-byte FCS");
            frame.end = size;
            return;
        }
        frame.has_content_size = true;
        frame.content_size = raw;
    } else if (fcs_flag == 3) {
        std::uint64_t raw = 0;
        const std::size_t off = fc.pos();
        if (!fc.read_le64(raw)) {
            emit(frame, nullptr, Code::ContentSizeTruncated, off, ordinal, -1, "need 8-byte FCS");
            frame.end = size;
            return;
        }
        frame.has_content_size = true;
        frame.content_size = raw;
    }

    if (frame.has_content_size && frame.content_size > options.max_content_bytes) {
        emit(frame, nullptr, Code::ContentSizeTooLarge, fhd_offset, ordinal, -1,
             "FCS=" + std::to_string(frame.content_size) + " exceeds max_content_bytes=" +
                 std::to_string(options.max_content_bytes));
    }

    if (!frame.single_segment) {
        const std::size_t wd_offset = fc.pos();
        std::uint8_t wd = 0;
        if (!fc.read_u8(wd)) {
            emit(frame, nullptr, Code::WindowDescriptorTruncated, wd_offset, ordinal, -1,
                 "missing Window_Descriptor");
            frame.end = size;
            return;
        }
        frame.has_window = true;
        frame.window_descriptor = wd;
        const unsigned window_log = wd >> 3;
        const unsigned window_base = wd & 0x07u;
        const std::uint64_t window_size =
            (std::uint64_t{1} << (window_log + 10)) +
            (static_cast<std::uint64_t>(window_base) << (window_log + 7));
        frame.window_size = window_size;
        if (window_size > options.max_window_bytes) {
            emit(frame, nullptr, Code::WindowSizeTooLarge, wd_offset, ordinal, -1,
                 "Window_Size=" + std::to_string(window_size) + " (windowLog=" +
                     std::to_string(window_log) + ", base=" + std::to_string(window_base) +
                     ") exceeds max_window_bytes=" + std::to_string(options.max_window_bytes));
        }
    }

    // ---- Block sequence ----
    FrameEntropyState entropy_state;
    std::uint64_t known_uncompressed = 0;
    bool overflow_known = false;
    bool has_compressed_block = false;
    bool aborted = false;
    int block_index = 0;

    while (true) {
        BlockReport block;
        block.index = block_index;
        block.header_offset = fc.pos();

        std::uint32_t header_word = 0;
        if (!fc.read_le24(header_word)) {
            emit(frame, &block, Code::BlockHeaderTruncated, fc.pos(), ordinal, block_index,
                 "need 3-byte Block_Header");
            block.end_offset = size;
            frame.blocks.push_back(std::move(block));
            aborted = true;
            break;
        }
        block.header_word = header_word;
        block.last = (header_word & 0x01u) != 0;
        block.type = static_cast<int>((header_word >> 1) & 0x03u);
        block.block_size = header_word >> 3;

        if (block.block_size > detail::kMaxBlockSize) {
            emit(frame, &block, Code::BlockSizeLimitExceeded, block.header_offset, ordinal,
                 block_index, "Block_Size=" + std::to_string(block.block_size) +
                                 " exceeds 21-bit maximum");
        }

        const std::uint64_t payload_offset = fc.pos();
        block.payload_offset = payload_offset;

        std::uint64_t wire_size = 0;
        if (block.type == 0) {
            wire_size = block.block_size;  // Raw: payload is exactly Block_Size bytes
            std::uint64_t summed = 0;
            if (!checked_add_u64(known_uncompressed, block.block_size, summed)) overflow_known = true;
            else known_uncompressed = summed;
        } else if (block.type == 1) {
            wire_size = 1;  // RLE: only the repeated byte is on the wire; Block_Size is ULP
            std::uint64_t summed = 0;
            if (!checked_add_u64(known_uncompressed, block.block_size, summed)) overflow_known = true;
            else known_uncompressed = summed;
        } else if (block.type == 2) {
            wire_size = block.block_size;  // Compressed: payload is Block_Size bytes
            has_compressed_block = true;
        } else {
            wire_size = block.block_size;  // Reserved type: still use the size for boundary scan
            emit(frame, &block, Code::ReservedBlockType, block.header_offset, ordinal, block_index,
                 "Block_Type=3 is reserved");
        }
        block.wire_size = wire_size;

        std::uint64_t payload_end = 0;
        if (!checked_add_u64(payload_offset, wire_size, payload_end) ||
            payload_end > static_cast<std::uint64_t>(size)) {
            const Code code = (block.type == 1) ? Code::RlePayloadTruncated
                                                 : Code::BlockPayloadTruncated;
            const std::size_t bytes_left = payload_offset <= static_cast<std::uint64_t>(size)
                                                ? size - static_cast<std::size_t>(payload_offset)
                                                : 0;
            emit(frame, &block, code, payload_offset, ordinal, block_index,
                 "block payload needs " + std::to_string(wire_size) + " bytes at offset " +
                     std::to_string(payload_offset) + " but buffer has " +
                     std::to_string(bytes_left) + " bytes left");
            block.end_offset = size;
            frame.blocks.push_back(std::move(block));
            aborted = true;
            break;
        }
        block.end_offset = payload_end;

        if (block.type == 1) {
            block.repeated_byte = data[static_cast<std::size_t>(payload_offset)];
        } else if (block.type == 2 && options.audit_entropy_tables) {
            Cursor block_cur(data, static_cast<std::size_t>(payload_offset),
                             static_cast<std::size_t>(payload_end));
            detail::audit_compressed_block(block_cur, frame, block, ordinal, entropy_state, options);
        }

        frame.blocks.push_back(std::move(block));
        fc.seek(static_cast<std::size_t>(payload_end));
        ++block_index;

        if (frame.blocks.back().last) break;
    }

    if (!aborted) {
        if (frame.content_checksum) {
            std::uint32_t checksum = 0;
            const std::size_t off = fc.pos();
            if (!fc.read_le32(checksum)) {
                emit(frame, nullptr, Code::ChecksumTruncated, off, ordinal, -1,
                     "missing 4-byte Content_Checksum");
            }
        }
        frame.end = fc.pos();

        if (frame.single_segment && frame.has_content_size && !overflow_known) {
            if (!has_compressed_block) {
                if (known_uncompressed != frame.content_size) {
                    emit(frame, nullptr, Code::SingleSegmentSizeConflict, frame.start + 4,
                         ordinal, -1,
                         "Single_Segment FCS=" + std::to_string(frame.content_size) +
                             " but Raw/RLE block declared sizes sum to " +
                             std::to_string(known_uncompressed));
                }
            } else if (known_uncompressed > frame.content_size) {
                emit(frame, nullptr, Code::SingleSegmentSizeConflict, frame.start + 4,
                     ordinal, -1,
                     "Raw/RLE block sizes sum " + std::to_string(known_uncompressed) +
                         " exceed single-segment FCS=" + std::to_string(frame.content_size) +
                         " (compressed blocks may add output)");
            }
        }
    } else {
        frame.end = fc.pos();
    }

    frame.accepted = frame.findings.empty();
    (void)report;
}

}  // namespace

Report audit(const std::uint8_t* data, std::size_t size, const Options& options) {
    Report report;
    report.input_size = size;

    const std::uint8_t* buf = data;
    if (size == 0) {
        FrameReport frame;
        frame.ordinal = 0;
        frame.start = 0;
        frame.end = 0;
        detail::emit(frame, nullptr, Code::InputTruncated, 0, 0, -1,
                     "empty input buffer contains no zstd frame");
        frame.accepted = false;
        report.frames.push_back(std::move(frame));
        for (const FrameReport& fr : report.frames)
            for (const Finding& f : fr.findings) report.findings.push_back(f);
        report.error_count = report.findings.size();
        report.accepted = false;
        return report;
    }

    std::uint64_t offset = 0;
    int ordinal = 0;
    int standard_ordinal = 0;

    while (offset < static_cast<std::uint64_t>(size)) {
        FrameReport frame;
        frame.ordinal = ordinal;
        frame.start = offset;

        if (static_cast<std::uint64_t>(size) - offset < 4) {
            emit(frame, nullptr, Code::InputTruncated, offset, ordinal, -1,
                 "trailing " + std::to_string(size - static_cast<std::size_t>(offset)) +
                     " byte(s) before magic");
            frame.end = size;
            frame.accepted = false;
            report.frames.push_back(std::move(frame));
            break;
        }

        std::uint32_t magic = static_cast<std::uint32_t>(buf[offset]) |
                             (static_cast<std::uint32_t>(buf[offset + 1]) << 8) |
                             (static_cast<std::uint32_t>(buf[offset + 2]) << 16) |
                             (static_cast<std::uint32_t>(buf[offset + 3]) << 24);
        frame.magic = magic;

        if (detail::in_skippable_range(magic)) {
            frame.skippable = true;
            frame.standard_ordinal = -1;
            const std::uint64_t len_offset = offset + 4;
            if (static_cast<std::uint64_t>(size) - offset < 8) {
                emit(frame, nullptr, Code::SkippableTruncated, len_offset, ordinal, -1,
                     "skippable frame header (magic+length) truncated");
                frame.end = size;
                frame.accepted = false;
                report.frames.push_back(std::move(frame));
                break;
            }
            std::uint32_t length = static_cast<std::uint32_t>(buf[offset + 4]) |
                                   (static_cast<std::uint32_t>(buf[offset + 5]) << 8) |
                                   (static_cast<std::uint32_t>(buf[offset + 6]) << 16) |
                                   (static_cast<std::uint32_t>(buf[offset + 7]) << 24);
            frame.skippable_length = length;

            std::uint64_t after_header = 0;
            std::uint64_t frame_end = 0;
            if (!checked_add_u64(offset, 8, after_header) ||
                !checked_add_u64(after_header, length, frame_end)) {
                emit(frame, nullptr, Code::SkippableLengthOverflow, len_offset, ordinal, -1,
                     "offset+" + std::to_string(8) + "+length(" + std::to_string(length) +
                         ") wraps uint64");
                frame.end = size;
                frame.accepted = false;
                report.frames.push_back(std::move(frame));
                break;
            }
            if (frame_end > static_cast<std::uint64_t>(size)) {
                emit(frame, nullptr, Code::SkippableTruncated, size, ordinal, -1,
                     "skippable length " + std::to_string(length) +
                         " ends at offset " + std::to_string(frame_end) +
                         " but buffer size is " + std::to_string(size));
                frame.end = size;
                frame.accepted = false;
                report.frames.push_back(std::move(frame));
                break;
            }
            frame.end = frame_end;
            frame.accepted = frame.findings.empty();
            report.frames.push_back(std::move(frame));
            offset = frame_end;
            ++ordinal;
            continue;
        }

        if (magic != detail::kStandardMagic) {
            emit(frame, nullptr, Code::BadMagic, offset, ordinal, -1,
                 "magic 0x" + [&] { char b[16]; std::snprintf(b, sizeof(b), "%08x", magic); return std::string(b); }() +
                     " is neither 0xFD2FB528 nor 0x184D2A50..0x184D2A5F");
            frame.end = size;
            frame.accepted = false;
            report.frames.push_back(std::move(frame));
            break;
        }

        audit_standard_frame(buf, size, offset, ordinal, standard_ordinal, options, report, frame);
        const std::uint64_t next_offset = frame.end;
        report.frames.push_back(std::move(frame));
        offset = next_offset;
        ++ordinal;
        ++standard_ordinal;
    }

    for (const FrameReport& fr : report.frames) {
        for (const Finding& f : fr.findings) report.findings.push_back(f);
    }
    report.error_count = report.findings.size();
    report.accepted = report.findings.empty();
    return report;
}

Report audit(const std::vector<std::uint8_t>& data, const Options& options) {
    return audit(data.data(), data.size(), options);
}

Report audit_file(const std::string& path, const Options& options) {
    std::ifstream in(path, std::ios::binary);
    Report report;
    if (!in) {
        report.input_size = 0;
        report.accepted = false;
        report.error_count = 1;
        Finding f;
        f.code = Code::InputTruncated;
        f.offset = 0;
        f.frame = -1;
        f.block = -1;
        f.detail = "cannot open file: " + path;
        report.findings.push_back(f);
        return report;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    return audit(bytes, options);
}

std::string Report::describe() const {
    std::ostringstream out;
    out << "zstd-audit report: input=" << input_size << " bytes, frames=" << frames.size()
        << ", findings=" << error_count << ", verdict=" << (accepted ? "ACCEPT" : "REJECT") << "\n";
    for (const FrameReport& fr : frames) {
        out << "  frame #" << fr.ordinal;
        if (fr.skippable) {
            out << " SKIPPABLE magic=0x" << std::hex << fr.magic << std::dec
                << " offset=" << fr.start << ".." << fr.end
                << " length=" << fr.skippable_length
                << " verdict=" << (fr.accepted ? "ok" : "reject") << "\n";
            continue;
        }
        if (fr.magic != detail::kStandardMagic) {
            out << " BAD-MAGIC magic=0x" << std::hex << fr.magic << std::dec
                << " offset=" << fr.start << ".." << fr.end
                << " verdict=" << (fr.accepted ? "ok" : "reject") << "\n";
            continue;
        }
        out << " standard(ord=" << fr.standard_ordinal << ") magic=0x" << std::hex << fr.magic
            << std::dec << " offset=" << fr.start << ".." << fr.end
            << " blocks=" << fr.blocks.size()
            << " single=" << (fr.single_segment ? 1 : 0)
            << " checksum=" << (fr.content_checksum ? 1 : 0);
        if (fr.has_content_size) out << " fcs=" << fr.content_size;
        if (fr.has_window) out << " window=" << fr.window_size;
        if (fr.dictionary_id_flag) out << " dictId=" << fr.dictionary_id;
        out << " verdict=" << (fr.accepted ? "ok" : "reject") << "\n";
        for (const BlockReport& br : fr.blocks) {
            out << "    block #" << br.index << " type=" << br.type
                << " header@" << br.header_offset << " payload@" << br.payload_offset
                << " size21=" << br.block_size << " wire=" << br.wire_size
                << " last=" << (br.last ? 1 : 0) << "\n";
            for (const TableReport& tr : br.tables) {
                out << "      table " << tr.kind << " log=" << tr.table_log
                    << " symbols=" << tr.symbols << " sum=" << tr.probability_sum
                    << " kraft=" << (tr.kraft_ok ? 1 : 0) << " valid=" << (tr.valid ? 1 : 0);
                if (!tr.note.empty()) out << " — " << tr.note;
                out << "\n";
            }
        }
    }
    for (const Finding& f : findings) {
        out << "  FINDING [" << code_name(f.code) << "]";
        if (f.frame >= 0) out << " frame=" << f.frame;
        if (f.block >= 0) out << " block=" << f.block;
        out << " offset=" << f.offset << " — " << f.detail << "\n";
    }
    return out.str();
}

}  // namespace zstd_audit
