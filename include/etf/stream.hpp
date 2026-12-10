#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace etf {

inline constexpr std::uint8_t ETF_VERSION = 131;

inline constexpr std::uint8_t TAG_SMALL_INTEGER = 97;
inline constexpr std::uint8_t TAG_INTEGER = 98;
inline constexpr std::uint8_t TAG_FLOAT = 99;
inline constexpr std::uint8_t TAG_ATOM = 100;
inline constexpr std::uint8_t TAG_REFERENCE = 101;
inline constexpr std::uint8_t TAG_PORT = 102;
inline constexpr std::uint8_t TAG_PID = 103;
inline constexpr std::uint8_t TAG_SMALL_TUPLE = 104;
inline constexpr std::uint8_t TAG_LARGE_TUPLE = 105;
inline constexpr std::uint8_t TAG_NIL = 106;
inline constexpr std::uint8_t TAG_STRING = 107;
inline constexpr std::uint8_t TAG_LIST = 108;
inline constexpr std::uint8_t TAG_BINARY = 109;
inline constexpr std::uint8_t TAG_SMALL_BIG = 110;
inline constexpr std::uint8_t TAG_LARGE_BIG = 111;
inline constexpr std::uint8_t TAG_FUN = 112;
inline constexpr std::uint8_t TAG_EXPORT = 113;
inline constexpr std::uint8_t TAG_NEW_REFERENCE = 114;
inline constexpr std::uint8_t TAG_SMALL_ATOM = 115;
inline constexpr std::uint8_t TAG_MAP = 116;
inline constexpr std::uint8_t TAG_ATOM_UTF8 = 118;
inline constexpr std::uint8_t TAG_SMALL_ATOM_UTF8 = 119;
inline constexpr std::uint8_t TAG_NEW_FLOAT = 70;
inline constexpr std::uint8_t TAG_BIT_BINARY = 77;
inline constexpr std::uint8_t TAG_COMPRESSED = 80;
inline constexpr std::uint8_t TAG_ATOM_CACHE_REF = 82;
inline constexpr std::uint8_t TAG_NEW_PID = 88;
inline constexpr std::uint8_t TAG_NEW_PORT = 89;
inline constexpr std::uint8_t TAG_DISTRIBUTION_HEADER = 68;
inline constexpr std::uint8_t TAG_FRAGMENT_DISTRIBUTION_HEADER = 69;

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    Truncated,
    UnsupportedVersion,
    InvalidTag,
    UnknownAtomCacheReference,
    InvalidBitWidth,
    InvalidAtomEncoding,
    InvalidLength,
    InvalidHeader,
    InvalidSign,
    InvalidFloat,
    DepthLimit,
    UnsupportedFeature,
    InvalidState
};

inline const char* error_code_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "ok";
    case ErrorCode::Truncated: return "truncated";
    case ErrorCode::UnsupportedVersion: return "unsupported_version";
    case ErrorCode::InvalidTag: return "invalid_tag";
    case ErrorCode::UnknownAtomCacheReference: return "unknown_atom_cache_reference";
    case ErrorCode::InvalidBitWidth: return "invalid_bit_width";
    case ErrorCode::InvalidAtomEncoding: return "invalid_atom_encoding";
    case ErrorCode::InvalidLength: return "invalid_length";
    case ErrorCode::InvalidHeader: return "invalid_header";
    case ErrorCode::InvalidSign: return "invalid_big_integer_sign";
    case ErrorCode::InvalidFloat: return "invalid_float";
    case ErrorCode::DepthLimit: return "depth_limit";
    case ErrorCode::UnsupportedFeature: return "unsupported_feature";
    case ErrorCode::InvalidState: return "invalid_parser_state";
    }
    return "unknown_error";
}

struct ParseError {
    ErrorCode code = ErrorCode::Ok;
    std::uint64_t offset = 0;
    std::string message;

    explicit operator bool() const noexcept { return code != ErrorCode::Ok; }
};

enum class EventKind : std::uint8_t {
    DocumentStart,
    Version,
    DocumentEnd,
    DistributionHeaderStart,
    AtomCacheUpdate,
    DistributionHeaderEnd,
    AtomCacheRef,
    SmallInteger,
    Integer,
    BigIntegerBegin,
    BigIntegerDigits,
    BigIntegerEnd,
    Float,
    Atom,
    Nil,
    String,
    TupleBegin,
    TupleEnd,
    ListBegin,
    ListTail,
    ListEnd,
    MapBegin,
    MapEnd,
    BinaryBegin,
    BinaryData,
    BinaryEnd,
    BitBinaryBegin,
    BitBinaryData,
    BitBinaryEnd
};

inline const char* event_kind_name(EventKind kind) {
    switch (kind) {
    case EventKind::DocumentStart: return "document_start";
    case EventKind::Version: return "version";
    case EventKind::DocumentEnd: return "document_end";
    case EventKind::DistributionHeaderStart: return "distribution_header_start";
    case EventKind::AtomCacheUpdate: return "atom_cache_update";
    case EventKind::DistributionHeaderEnd: return "distribution_header_end";
    case EventKind::AtomCacheRef: return "atom_cache_ref";
    case EventKind::SmallInteger: return "small_integer";
    case EventKind::Integer: return "integer";
    case EventKind::BigIntegerBegin: return "big_integer_begin";
    case EventKind::BigIntegerDigits: return "big_integer_digits";
    case EventKind::BigIntegerEnd: return "big_integer_end";
    case EventKind::Float: return "float";
    case EventKind::Atom: return "atom";
    case EventKind::Nil: return "nil";
    case EventKind::String: return "string";
    case EventKind::TupleBegin: return "tuple_begin";
    case EventKind::TupleEnd: return "tuple_end";
    case EventKind::ListBegin: return "list_begin";
    case EventKind::ListTail: return "list_tail";
    case EventKind::ListEnd: return "list_end";
    case EventKind::MapBegin: return "map_begin";
    case EventKind::MapEnd: return "map_end";
    case EventKind::BinaryBegin: return "binary_begin";
    case EventKind::BinaryData: return "binary_data";
    case EventKind::BinaryEnd: return "binary_end";
    case EventKind::BitBinaryBegin: return "bit_binary_begin";
    case EventKind::BitBinaryData: return "bit_binary_data";
    case EventKind::BitBinaryEnd: return "bit_binary_end";
    }
    return "unknown_event";
}

struct AtomCacheEntry {
    std::uint8_t reference_index = 0;
    std::uint8_t segment_index = 0;
    std::uint8_t internal_index = 0;
    bool is_new_entry = false;
    bool utf8_valid = true;
    std::string name;
    std::uint64_t name_offset = 0;
};

struct Event {
    EventKind kind = EventKind::DocumentStart;
    std::uint64_t offset = 0;
    std::uint64_t end_offset = 0;
    std::uint32_t depth = 0;
    std::uint64_t count = 0;
    std::uint32_t index = 0;
    std::uint8_t flags = 0;
    std::uint8_t sign = 0;
    std::uint8_t trailing_bits = 0;
    bool utf8 = false;
    std::int64_t integer = 0;
    double real = 0.0;
    std::span<const std::uint8_t> data;
    std::string_view text;
    const AtomCacheEntry* cache_entry = nullptr;
};

using EventCallback = std::function<void(const Event&)>;

enum class Framing : std::uint8_t {
    VersionedStream,
    RawTerms
};

struct Options {
    Framing framing = Framing::VersionedStream;
    std::uint32_t max_depth = 4096;
    bool validate_utf8_atoms = true;
    std::size_t payload_chunk_bytes = 64U * 1024U;
};

struct FeedResult {
    bool ok = true;
    bool needs_more = true;
    const ParseError* error = nullptr;
};

struct ParseResult {
    bool ok = false;
    ParseError error;
};

namespace detail {

inline bool validate_utf8(std::span<const std::uint8_t> bytes, std::size_t* first_bad = nullptr) {
    std::size_t i = 0;
    while (i < bytes.size()) {
        const std::uint8_t first = bytes[i];
        std::size_t width = 1;
        std::uint32_t codepoint = first;

        if (first < 0x80U) {
            width = 1;
            codepoint = first;
        } else if ((first & 0xE0U) == 0xC0U) {
            width = 2;
            codepoint = first & 0x1FU;
            if (codepoint < 0x02U) goto invalid;
        } else if ((first & 0xF0U) == 0xE0U) {
            width = 3;
            codepoint = first & 0x0FU;
        } else if ((first & 0xF8U) == 0xF0U) {
            width = 4;
            codepoint = first & 0x07U;
            if (codepoint > 0x10U) goto invalid;
        } else {
            goto invalid;
        }

        if (i + width > bytes.size()) goto invalid;
        for (std::size_t j = 1; j < width; ++j) {
            const std::uint8_t continuation = bytes[i + j];
            if ((continuation & 0xC0U) != 0x80U) goto invalid;
            codepoint = (codepoint << 6) | (continuation & 0x3FU);
        }
        if (codepoint >= 0xD800U && codepoint <= 0xDFFFU) goto invalid;
        if (codepoint > 0x10FFFFU) goto invalid;
        if (width == 3 && codepoint < 0x0800U) goto invalid;
        if (width == 4 && codepoint < 0x10000U) goto invalid;
        i += width;
    }
    if (first_bad) *first_bad = bytes.size();
    return true;

invalid:
    if (first_bad) *first_bad = i;
    return false;
}

class Reader {
public:
    Reader(std::span<const std::uint8_t> old_region,
           std::span<const std::uint8_t> current_region,
           std::uint64_t old_base,
           std::uint64_t current_base)
        : old_(old_region), current_(current_region), old_base_(old_base), current_base_(current_base) {}

    std::size_t position() const noexcept { return position_; }
    std::size_t available() const noexcept { return old_.size() + current_.size() - position_; }
    bool has(std::size_t count) const noexcept { return available() >= count; }

    std::uint64_t offset() const noexcept {
        if (position_ < old_.size()) return old_base_ + position_;
        return current_base_ + (position_ - old_.size());
    }

    std::uint8_t peek() const {
        return position_ < old_.size() ? old_[position_] : current_[position_ - old_.size()];
    }

    std::uint8_t take_u8() {
        const std::uint8_t value = peek();
        ++position_;
        return value;
    }

    std::uint16_t take_be16() {
        const std::uint16_t high = take_u8();
        const std::uint16_t low = take_u8();
        return static_cast<std::uint16_t>((high << 8) | low);
    }

    std::uint32_t take_be32() {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) value = (value << 8) | take_u8();
        return value;
    }

    std::uint64_t take_be64() {
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) value = (value << 8) | take_u8();
        return value;
    }

    std::span<const std::uint8_t> take_contiguous(std::size_t maximum) {
        if (position_ < old_.size()) {
            const std::size_t count = std::min(maximum, old_.size() - position_);
            auto result = old_.subspan(position_, count);
            position_ += count;
            return result;
        }
        const std::size_t local = position_ - old_.size();
        const std::size_t count = std::min(maximum, current_.size() - local);
        auto result = current_.subspan(local, count);
        position_ += count;
        return result;
    }

    std::span<const std::uint8_t> current_region() const noexcept { return current_; }
    std::uint64_t current_base() const noexcept { return current_base_; }

private:
    std::span<const std::uint8_t> old_;
    std::span<const std::uint8_t> current_;
    std::uint64_t old_base_;
    std::uint64_t current_base_;
    std::size_t position_ = 0;
};

} // namespace detail

class StreamParser {
public:
    StreamParser() : StreamParser({}, Options{}) {}

    explicit StreamParser(EventCallback callback, Options options = {})
        : callback_(std::move(callback)), options_(options) {
        reset();
    }

    FeedResult feed(std::span<const std::uint8_t> chunk) {
        if (failed_) return FeedResult{false, false, &error_};
        if (finished_) {
            error_ = ParseError{ErrorCode::InvalidState, accepted_bytes_, "parser has already been finished"};
            failed_ = true;
            return FeedResult{false, false, &error_};
        }

        const std::uint64_t chunk_base = accepted_bytes_;
        accepted_bytes_ += static_cast<std::uint64_t>(chunk.size());
        detail::Reader reader(pending_, chunk, pending_base_, chunk_base);
        pump(reader, false);
        persist_unconsumed(reader, chunk_base);

        if (failed_) return FeedResult{false, false, &error_};
        return FeedResult{true, mode_ != Mode::Boundary, nullptr};
    }

    ParseResult finish() {
        if (failed_) return ParseResult{false, error_};
        if (finished_) return ParseResult{true, ParseError{}};
        finished_ = true;
        eof_ = true;
        if (options_.framing == Framing::RawTerms && accepted_bytes_ == 0) {
            stream_complete_ = true;
            return ParseResult{true, ParseError{}};
        }

        detail::Reader reader(pending_, {}, pending_base_, accepted_bytes_);
        pump(reader, true);

        if (failed_) return ParseResult{false, error_};
        if (stream_complete_ && stack_.empty() && dist_phase_ == DistPhase::Idle &&
            !leaf_active_) {
            return ParseResult{true, ParseError{}};
        }
        fail(ErrorCode::Truncated, accepted_bytes_, "unexpected end of ETF event stream");
        return ParseResult{false, error_};
    }

    void reset() {
        pending_.clear();
        pending_base_ = 0;
        accepted_bytes_ = 0;
        mode_ = options_.framing == Framing::VersionedStream ? Mode::Version : Mode::ExpectValue;
        stack_.clear();
        header_atoms_.clear();
        leaf_ = LeafState{};
        leaf_active_ = false;
        dist_ = DistState{};
        dist_phase_ = DistPhase::Idle;
        failed_ = false;
        finished_ = false;
        eof_ = false;
        stream_complete_ = false;
        root_start_offset_ = 0;
        root_term_offset_ = 0;
        error_ = ParseError{};
    }

    const ParseError& error() const noexcept { return error_; }
    std::uint64_t accepted_bytes() const noexcept { return accepted_bytes_; }
    const std::vector<AtomCacheEntry>& atom_cache() const noexcept { return header_atoms_; }

private:
    enum class Mode : std::uint8_t {
        Version,
        Boundary,
        ExpectValue,
        LeafHeader,
        LeafPayload,
        DistHeader
    };

    enum class Step : std::uint8_t { Progress, NeedData };

    enum class FrameKind : std::uint8_t { Tuple, List, Map };

    enum class ListStage : std::uint8_t { Elements, Tail };
    enum class MapStage : std::uint8_t { Key, Value };

    struct Frame {
        FrameKind kind = FrameKind::Tuple;
        std::uint64_t start_offset = 0;
        std::uint64_t header_end = 0;
        std::uint32_t total = 0;
        std::uint32_t done = 0;
        std::uint8_t tag = 0;
        ListStage list_stage = ListStage::Elements;
        MapStage map_stage = MapStage::Key;
    };

    struct LeafState {
        std::uint8_t tag = 0;
        std::uint64_t tag_offset = 0;
        std::uint64_t data_offset = 0;
        std::uint64_t remaining = 0;
        std::uint32_t count = 0;
        std::uint8_t sign = 0;
        std::uint8_t trailing_bits = 0;
        bool utf8 = false;
        std::string accumulated;
    };

    enum class DistPhase : std::uint8_t {
        Idle,
        ReadCount,
        ReadFlags,
        ReadReferences,
        ReadNewAtom,
        Done
    };

    struct DistState {
        std::uint64_t tag_offset = 0;
        std::uint64_t count_offset = 0;
        std::uint8_t count = 0;
        std::uint8_t flag_count = 0;
        std::vector<std::uint8_t> flags;
        std::uint8_t next_index = 0;
        std::uint8_t current_segment = 0;
        std::uint8_t current_internal = 0;
        bool current_is_new = false;
        std::uint8_t current_length_width = 1;
        std::uint16_t current_atom_length = 0;
        std::string atom_name;
        std::uint64_t atom_name_offset = 0;
    };

    EventCallback callback_;
    Options options_;

    std::vector<std::uint8_t> pending_;
    std::uint64_t pending_base_ = 0;
    std::uint64_t accepted_bytes_ = 0;

    Mode mode_ = Mode::Version;
    std::vector<Frame> stack_;
    std::vector<AtomCacheEntry> header_atoms_;
    LeafState leaf_;
    bool leaf_active_ = false;
    DistState dist_;
    DistPhase dist_phase_ = DistPhase::Idle;

    bool failed_ = false;
    bool finished_ = false;
    bool eof_ = false;
    bool stream_complete_ = false;
    ParseError error_;
    std::uint64_t root_start_offset_ = 0;
    std::uint64_t root_term_offset_ = 0;

    void emit(const Event& event) const {
        if (callback_) callback_(event);
    }

    void fail(ErrorCode code, std::uint64_t offset, std::string message) {
        if (failed_) return;
        failed_ = true;
        error_ = ParseError{code, offset, std::move(message)};
    }

    static std::uint32_t depth_for_current(const std::vector<Frame>& frames) {
        return static_cast<std::uint32_t>(frames.size());
    }

    void pump(detail::Reader& reader, bool eof) {
        (void)eof;
        while (!failed_ && !stream_complete_) {
            Step step = Step::Progress;
            switch (mode_) {
            case Mode::Version: step = step_version(reader); break;
            case Mode::Boundary:
                if (eof_) {
                    stream_complete_ = true;
                    break;
                }
                mode_ = options_.framing == Framing::VersionedStream ? Mode::Version : Mode::ExpectValue;
                continue;
            case Mode::ExpectValue: step = step_value_tag(reader); break;
            case Mode::LeafHeader: step = step_leaf_header(reader); break;
            case Mode::LeafPayload: step = step_leaf_payload(reader); break;
            case Mode::DistHeader: step = step_distribution(reader); break;
            }
            if (step == Step::NeedData) return;
        }
    }

    Step need_bytes(detail::Reader& reader, std::size_t count) {
        if (reader.has(count)) return Step::Progress;
        if (eof_) {
            fail(ErrorCode::Truncated, accepted_bytes_, "input ended before complete ETF field");
        }
        return Step::NeedData;
    }

    void persist_unconsumed(const detail::Reader& reader, std::uint64_t chunk_base) {
        const std::size_t position = reader.position();
        const std::size_t old_size = pending_.size();
        if (position < old_size) {
            std::vector<std::uint8_t> retained;
            retained.reserve((old_size - position) + reader.current_region().size());
            retained.insert(retained.end(),
                            pending_.begin() + static_cast<std::ptrdiff_t>(position), pending_.end());
            auto current = reader.current_region();
            retained.insert(retained.end(), current.begin(), current.end());
            pending_.swap(retained);
            pending_base_ += position;
            return;
        }

        const std::size_t in_current = position - old_size;
        auto current = reader.current_region();
        pending_.assign(current.begin() + static_cast<std::ptrdiff_t>(in_current), current.end());
        pending_base_ = chunk_base + in_current;
    }

    Step step_version(detail::Reader& reader) {
        if (!reader.has(1)) {
            if (eof_) {
                stream_complete_ = true;
                return Step::Progress;
            }
            return Step::NeedData;
        }
        const std::uint64_t offset = reader.offset();
        const std::uint8_t version = reader.take_u8();
        if (version != ETF_VERSION) {
            fail(ErrorCode::UnsupportedVersion, offset,
                 "expected ETF version byte 131 (0x83), got " + std::to_string(version));
            return Step::Progress;
        }
        root_start_offset_ = offset;
        Event document_start;
        document_start.kind = EventKind::DocumentStart;
        document_start.offset = offset;
        document_start.end_offset = offset + 1;
        emit(document_start);
        Event event;
        event.kind = EventKind::Version;
        event.offset = offset;
        event.end_offset = offset + 1;
        emit(event);
        mode_ = Mode::ExpectValue;
        return Step::Progress;
    }

    Step step_value_tag(detail::Reader& reader) {
        if (!reader.has(1)) {
            if (need_bytes(reader, 1) == Step::NeedData) return Step::NeedData;
        }
        const std::uint64_t tag_offset = reader.offset();
        const std::uint8_t tag = reader.take_u8();
        if (stack_.empty()) root_term_offset_ = tag_offset;

        leaf_ = LeafState{};
        leaf_.tag = tag;
        leaf_.tag_offset = tag_offset;
        leaf_active_ = true;
        mode_ = Mode::LeafHeader;
        return Step::Progress;
    }

    Step step_leaf_header(detail::Reader& reader) {
        const std::uint8_t tag = leaf_.tag;
        const std::uint64_t tag_offset = leaf_.tag_offset;

        switch (tag) {
        case TAG_SMALL_INTEGER: {
            if (need_bytes(reader, 1) == Step::NeedData) return Step::NeedData;
            const std::uint8_t value = reader.take_u8();
            Event event;
            event.kind = EventKind::SmallInteger;
            event.offset = tag_offset;
            event.end_offset = reader.offset();
            event.depth = depth_for_current(stack_);
            event.integer = static_cast<std::int64_t>(value);
            emit(event);
            return complete_value(reader);
        }
        case TAG_INTEGER: {
            if (need_bytes(reader, 4) == Step::NeedData) return Step::NeedData;
            const std::int32_t value = static_cast<std::int32_t>(reader.take_be32());
            Event event;
            event.kind = EventKind::Integer;
            event.offset = tag_offset;
            event.end_offset = reader.offset();
            event.depth = depth_for_current(stack_);
            event.integer = value;
            emit(event);
            return complete_value(reader);
        }
        case TAG_NEW_FLOAT: {
            if (need_bytes(reader, 8) == Step::NeedData) return Step::NeedData;
            const std::uint64_t bits = reader.take_be64();
            double value = 0.0;
            std::memcpy(&value, &bits, sizeof(value));
            Event event;
            event.kind = EventKind::Float;
            event.offset = tag_offset;
            event.end_offset = reader.offset();
            event.depth = depth_for_current(stack_);
            event.real = value;
            emit(event);
            return complete_value(reader);
        }
        case TAG_FLOAT: {
            if (need_bytes(reader, 31) == Step::NeedData) return Step::NeedData;
            std::array<std::uint8_t, 31> raw{};
            for (std::uint8_t& byte : raw) byte = reader.take_u8();
            char buffer[32] = {};
            std::memcpy(buffer, raw.data(), raw.size());
            buffer[31] = '\0';
            char* end = nullptr;
            const double value = std::strtod(buffer, &end);
            if (end == buffer) {
                fail(ErrorCode::InvalidFloat, tag_offset, "FLOAT_EXT does not contain a numeric float string");
                return Step::Progress;
            }
            Event event;
            event.kind = EventKind::Float;
            event.offset = tag_offset;
            event.end_offset = reader.offset();
            event.depth = depth_for_current(stack_);
            event.real = value;
            event.data = std::span<const std::uint8_t>(raw.data(), raw.size());
            event.text = std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size());
            emit(event);
            return complete_value(reader);
        }
        case TAG_NIL: {
            Event event;
            event.kind = EventKind::Nil;
            event.offset = tag_offset;
            event.end_offset = reader.offset();
            event.depth = depth_for_current(stack_);
            emit(event);
            return complete_value(reader);
        }
        case TAG_ATOM:
        case TAG_SMALL_ATOM:
        case TAG_ATOM_UTF8:
        case TAG_SMALL_ATOM_UTF8:
            return start_atom(reader, tag, tag_offset);
        case TAG_STRING:
            return start_string(reader, tag_offset);
        case TAG_SMALL_TUPLE:
            return start_tuple(reader, tag, tag_offset, false);
        case TAG_LARGE_TUPLE:
            return start_tuple(reader, tag, tag_offset, true);
        case TAG_LIST:
            return start_list(reader, tag_offset);
        case TAG_MAP:
            return start_map(reader, tag_offset);
        case TAG_BINARY:
            return start_binary(reader, tag_offset);
        case TAG_BIT_BINARY:
            return start_bit_binary(reader, tag_offset);
        case TAG_SMALL_BIG:
            return start_big_integer(reader, tag, tag_offset, false);
        case TAG_LARGE_BIG:
            return start_big_integer(reader, tag, tag_offset, true);
        case TAG_ATOM_CACHE_REF:
            return handle_atom_cache_ref(reader, tag_offset);
        case TAG_DISTRIBUTION_HEADER:
            start_distribution(reader, tag_offset);
            return Step::Progress;
        case TAG_FRAGMENT_DISTRIBUTION_HEADER:
            fail(ErrorCode::UnsupportedFeature, tag_offset,
                 "fragmented distribution header (0x45) is not enabled in this stream parser");
            return Step::Progress;
        case TAG_COMPRESSED:
            fail(ErrorCode::UnsupportedFeature, tag_offset,
                 "compressed ETF terms require a decompression-enabled build");
            return Step::Progress;
        case TAG_REFERENCE:
        case TAG_PORT:
        case TAG_PID:
        case TAG_NEW_REFERENCE:
        case TAG_NEW_PID:
        case TAG_NEW_PORT:
        case TAG_EXPORT:
        case TAG_FUN:
            fail(ErrorCode::UnsupportedFeature, tag_offset,
                 "ETF tag " + std::to_string(tag) + " is not part of the required event subset");
            return Step::Progress;
        default:
            fail(ErrorCode::InvalidTag, tag_offset, "unknown ETF tag byte " + std::to_string(tag));
            return Step::Progress;
        }
    }

    Step start_atom(detail::Reader& reader, std::uint8_t tag, std::uint64_t tag_offset) {
        std::uint64_t length = 0;
        if (tag == TAG_ATOM || tag == TAG_ATOM_UTF8) {
            if (need_bytes(reader, 2) == Step::NeedData) return Step::NeedData;
            length = reader.take_be16();
            leaf_.utf8 = (tag == TAG_ATOM_UTF8);
        } else {
            if (need_bytes(reader, 1) == Step::NeedData) return Step::NeedData;
            length = reader.take_u8();
            leaf_.utf8 = (tag == TAG_SMALL_ATOM_UTF8);
        }

        leaf_.tag = tag;
        leaf_.tag_offset = tag_offset;
        leaf_.data_offset = reader.offset();
        leaf_.remaining = length;
        leaf_.accumulated.clear();
        leaf_.accumulated.reserve(static_cast<std::size_t>(length));
        mode_ = Mode::LeafPayload;
        return Step::Progress;
    }

    Step start_string(detail::Reader& reader, std::uint64_t tag_offset) {
        if (need_bytes(reader, 2) == Step::NeedData) return Step::NeedData;
        const std::uint16_t length = reader.take_be16();
        leaf_.tag = TAG_STRING;
        leaf_.tag_offset = tag_offset;
        leaf_.data_offset = reader.offset();
        leaf_.remaining = length;
        leaf_.accumulated.clear();
        leaf_.accumulated.reserve(length);
        mode_ = Mode::LeafPayload;
        return Step::Progress;
    }

    Step start_tuple(detail::Reader& reader, std::uint8_t tag, std::uint64_t tag_offset, bool wide) {
        std::uint32_t arity = 0;
        if (wide) {
            if (need_bytes(reader, 4) == Step::NeedData) return Step::NeedData;
            arity = reader.take_be32();
        } else {
            if (need_bytes(reader, 1) == Step::NeedData) return Step::NeedData;
            arity = reader.take_u8();
        }
        const std::uint64_t header_end = reader.offset();

        if (stack_.size() >= options_.max_depth) {
            fail(ErrorCode::DepthLimit, tag_offset, "ETF nesting depth exceeds configured limit");
            return Step::Progress;
        }

        Event event;
        event.kind = EventKind::TupleBegin;
        event.offset = tag_offset;
        event.end_offset = header_end;
        event.depth = depth_for_current(stack_);
        event.count = arity;
        emit(event);

        Frame frame;
        frame.kind = FrameKind::Tuple;
        frame.start_offset = tag_offset;
        frame.header_end = header_end;
        frame.total = arity;
        frame.tag = tag;
        stack_.push_back(frame);
        mode_ = Mode::ExpectValue;
        leaf_active_ = false;
        return Step::Progress;
    }

    Step start_list(detail::Reader& reader, std::uint64_t tag_offset) {
        if (need_bytes(reader, 4) == Step::NeedData) return Step::NeedData;
        const std::uint32_t length = reader.take_be32();
        const std::uint64_t header_end = reader.offset();

        if (stack_.size() >= options_.max_depth) {
            fail(ErrorCode::DepthLimit, tag_offset, "ETF nesting depth exceeds configured limit");
            return Step::Progress;
        }

        Event event;
        event.kind = EventKind::ListBegin;
        event.offset = tag_offset;
        event.end_offset = header_end;
        event.depth = depth_for_current(stack_);
        event.count = length;
        emit(event);

        Frame frame;
        frame.kind = FrameKind::List;
        frame.start_offset = tag_offset;
        frame.header_end = header_end;
        frame.total = length;
        frame.tag = TAG_LIST;
        frame.list_stage = (length == 0 ? ListStage::Tail : ListStage::Elements);
        stack_.push_back(frame);
        mode_ = Mode::ExpectValue;
        leaf_active_ = false;
        if (length == 0) {
            Event tail;
            tail.kind = EventKind::ListTail;
            tail.offset = header_end;
            tail.end_offset = header_end;
            tail.depth = depth_for_current(stack_) - 1U;
            tail.count = 0;
            emit(tail);
        }
        return Step::Progress;
    }

    Step start_map(detail::Reader& reader, std::uint64_t tag_offset) {
        if (need_bytes(reader, 4) == Step::NeedData) return Step::NeedData;
        const std::uint32_t size = reader.take_be32();
        const std::uint64_t header_end = reader.offset();

        if (stack_.size() >= options_.max_depth) {
            fail(ErrorCode::DepthLimit, tag_offset, "ETF nesting depth exceeds configured limit");
            return Step::Progress;
        }

        Event event;
        event.kind = EventKind::MapBegin;
        event.offset = tag_offset;
        event.end_offset = header_end;
        event.depth = depth_for_current(stack_);
        event.count = size;
        emit(event);

        Frame frame;
        frame.kind = FrameKind::Map;
        frame.start_offset = tag_offset;
        frame.header_end = header_end;
        frame.total = size;
        frame.tag = TAG_MAP;
        frame.map_stage = MapStage::Key;
        stack_.push_back(frame);
        mode_ = Mode::ExpectValue;
        leaf_active_ = false;
        return Step::Progress;
    }

    Step start_binary(detail::Reader& reader, std::uint64_t tag_offset) {
        if (need_bytes(reader, 4) == Step::NeedData) return Step::NeedData;
        const std::uint32_t length = reader.take_be32();
        const std::uint64_t header_end = reader.offset();
        leaf_.tag = TAG_BINARY;
        leaf_.tag_offset = tag_offset;
        leaf_.data_offset = header_end;
        leaf_.remaining = length;
        leaf_.count = length;
        mode_ = Mode::LeafPayload;

        Event event;
        event.kind = EventKind::BinaryBegin;
        event.offset = tag_offset;
        event.end_offset = header_end;
        event.depth = depth_for_current(stack_);
        event.count = length;
        emit(event);
        return Step::Progress;
    }

    Step start_bit_binary(detail::Reader& reader, std::uint64_t tag_offset) {
        if (need_bytes(reader, 5) == Step::NeedData) return Step::NeedData;
        const std::uint64_t length_offset = reader.offset();
        const std::uint32_t length = reader.take_be32();
        const std::uint64_t bits_offset = reader.offset();
        const std::uint8_t bits = reader.take_u8();
        const std::uint64_t header_end = reader.offset();

        if (bits < 1 || bits > 8) {
            fail(ErrorCode::InvalidBitWidth, bits_offset,
                 "BIT_BINARY_EXT trailing bit count must be in [1,8], got " + std::to_string(bits));
            return Step::Progress;
        }
        if (length == 0) {
            fail(ErrorCode::InvalidLength, length_offset,
                 "BIT_BINARY_EXT with a nonzero trailing bit count cannot have zero data bytes");
            return Step::Progress;
        }

        leaf_.tag = TAG_BIT_BINARY;
        leaf_.tag_offset = tag_offset;
        leaf_.data_offset = header_end;
        leaf_.remaining = length;
        leaf_.count = length;
        leaf_.trailing_bits = bits;
        mode_ = Mode::LeafPayload;

        Event event;
        event.kind = EventKind::BitBinaryBegin;
        event.offset = tag_offset;
        event.end_offset = header_end;
        event.depth = depth_for_current(stack_);
        event.count = length;
        event.trailing_bits = bits;
        emit(event);
        return Step::Progress;
    }

    Step start_big_integer(detail::Reader& reader, std::uint8_t tag, std::uint64_t tag_offset, bool wide) {
        std::uint32_t digit_count = 0;
        std::uint64_t sign_offset = 0;
        if (wide) {
            if (need_bytes(reader, 5) == Step::NeedData) return Step::NeedData;
            digit_count = reader.take_be32();
            sign_offset = reader.offset();
        } else {
            if (need_bytes(reader, 2) == Step::NeedData) return Step::NeedData;
            digit_count = reader.take_u8();
            sign_offset = reader.offset();
        }
        const std::uint8_t sign = reader.take_u8();
        if (sign > 1) {
            fail(ErrorCode::InvalidSign, sign_offset, "big integer sign byte must be 0 or 1");
            return Step::Progress;
        }
        const std::uint64_t data_offset = reader.offset();

        leaf_.tag = tag;
        leaf_.tag_offset = tag_offset;
        leaf_.data_offset = data_offset;
        leaf_.remaining = digit_count;
        leaf_.count = digit_count;
        leaf_.sign = sign;
        mode_ = Mode::LeafPayload;

        Event event;
        event.kind = EventKind::BigIntegerBegin;
        event.offset = tag_offset;
        event.end_offset = data_offset;
        event.depth = depth_for_current(stack_);
        event.count = digit_count;
        event.sign = sign;
        emit(event);
        return Step::Progress;
    }

    Step handle_atom_cache_ref(detail::Reader& reader, std::uint64_t tag_offset) {
        if (need_bytes(reader, 1) == Step::NeedData) return Step::NeedData;
        const std::uint64_t index_offset = reader.offset();
        const std::uint32_t index = reader.take_u8();
        if (index >= header_atoms_.size()) {
            fail(ErrorCode::UnknownAtomCacheReference, index_offset,
                 "ATOM_CACHE_REF index " + std::to_string(index) +
                     " is not defined by the current distribution header (0.." +
                     std::to_string(header_atoms_.empty() ? 0U : header_atoms_.size() - 1U) + ")");
            return Step::Progress;
        }
        const AtomCacheEntry& entry = header_atoms_[index];
        Event event;
        event.kind = EventKind::AtomCacheRef;
        event.offset = tag_offset;
        event.end_offset = reader.offset();
        event.depth = depth_for_current(stack_);
        event.index = index;
        event.cache_entry = &entry;
        event.data = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(entry.name.data()), entry.name.size());
        event.text = entry.name;
        emit(event);
        return complete_value(reader);
    }

    Step step_leaf_payload(detail::Reader& reader) {
        if (leaf_.remaining == 0) return finish_leaf_payload(reader);
        if (!reader.has(1)) {
            if (eof_) {
                fail(ErrorCode::Truncated, accepted_bytes_, "input ended inside variable-length value");
                return Step::Progress;
            }
            return Step::NeedData;
        }

        const std::uint8_t tag = leaf_.tag;
        if (tag == TAG_ATOM || tag == TAG_SMALL_ATOM || tag == TAG_ATOM_UTF8 ||
            tag == TAG_SMALL_ATOM_UTF8 || tag == TAG_STRING) {
            const std::size_t wanted = static_cast<std::size_t>(leaf_.remaining);
            auto chunk = reader.take_contiguous(wanted);
            leaf_.accumulated.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
            leaf_.remaining -= chunk.size();
            if (leaf_.remaining == 0) return finish_leaf_payload(reader);
            return Step::Progress;
        }

        const std::size_t wanted = static_cast<std::size_t>(
            std::max<std::size_t>(1, std::min<std::uint64_t>(options_.payload_chunk_bytes, leaf_.remaining)));
        auto chunk = reader.take_contiguous(wanted);
        if (chunk.empty()) return Step::NeedData;
        leaf_.remaining -= chunk.size();

        Event event;
        if (tag == TAG_BINARY) {
            event.kind = EventKind::BinaryData;
        } else if (tag == TAG_BIT_BINARY) {
            event.kind = EventKind::BitBinaryData;
            event.trailing_bits = leaf_.trailing_bits;
        } else if (tag == TAG_SMALL_BIG || tag == TAG_LARGE_BIG) {
            event.kind = EventKind::BigIntegerDigits;
            event.sign = leaf_.sign;
        } else {
            fail(ErrorCode::InvalidHeader, leaf_.tag_offset, "no payload handler for ETF tag");
            return Step::Progress;
        }
        event.offset = leaf_.data_offset + static_cast<std::uint64_t>(
            leaf_.count - leaf_.remaining - chunk.size());
        event.end_offset = event.offset + chunk.size();
        event.depth = depth_for_current(stack_);
        event.data = chunk;
        emit(event);

        if (leaf_.remaining == 0) return finish_leaf_payload(reader);
        return Step::Progress;
    }

    Step finish_leaf_payload(detail::Reader& reader) {
        const std::uint8_t tag = leaf_.tag;
        const std::uint64_t tag_offset = leaf_.tag_offset;
        const std::uint64_t end_offset = reader.offset();

        if (tag == TAG_ATOM || tag == TAG_SMALL_ATOM || tag == TAG_ATOM_UTF8 ||
            tag == TAG_SMALL_ATOM_UTF8) {
            const std::span<const std::uint8_t> bytes(
                reinterpret_cast<const std::uint8_t*>(leaf_.accumulated.data()),
                leaf_.accumulated.size());
            if (options_.validate_utf8_atoms && leaf_.utf8) {
                std::size_t bad = 0;
                if (!detail::validate_utf8(bytes, &bad)) {
                    fail(ErrorCode::InvalidAtomEncoding, leaf_.data_offset + bad,
                         "invalid UTF-8 in atom name");
                    return Step::Progress;
                }
            }
            Event event;
            event.kind = EventKind::Atom;
            event.offset = tag_offset;
            event.end_offset = end_offset;
            event.depth = depth_for_current(stack_);
            event.utf8 = leaf_.utf8;
            event.data = bytes;
            event.text = leaf_.accumulated;
            emit(event);
            leaf_active_ = false;
            return complete_value(reader);
        }

        if (tag == TAG_STRING) {
            Event event;
            event.kind = EventKind::String;
            event.offset = tag_offset;
            event.end_offset = end_offset;
            event.depth = depth_for_current(stack_);
            event.data = std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(leaf_.accumulated.data()),
                leaf_.accumulated.size());
            event.text = leaf_.accumulated;
            emit(event);
            leaf_active_ = false;
            return complete_value(reader);
        }

        if (tag == TAG_BINARY) {
            Event end;
            end.kind = EventKind::BinaryEnd;
            end.offset = tag_offset;
            end.end_offset = end_offset;
            end.depth = depth_for_current(stack_);
            end.count = leaf_.count;
            emit(end);
            leaf_active_ = false;
            return complete_value(reader);
        }

        if (tag == TAG_BIT_BINARY) {
            Event end;
            end.kind = EventKind::BitBinaryEnd;
            end.offset = tag_offset;
            end.end_offset = end_offset;
            end.depth = depth_for_current(stack_);
            end.count = leaf_.count;
            end.trailing_bits = leaf_.trailing_bits;
            emit(end);
            leaf_active_ = false;
            return complete_value(reader);
        }

        if (tag == TAG_SMALL_BIG || tag == TAG_LARGE_BIG) {
            Event end;
            end.kind = EventKind::BigIntegerEnd;
            end.offset = tag_offset;
            end.end_offset = end_offset;
            end.depth = depth_for_current(stack_);
            end.count = leaf_.count;
            end.sign = leaf_.sign;
            emit(end);
            leaf_active_ = false;
            return complete_value(reader);
        }

        fail(ErrorCode::InvalidHeader, tag_offset, "payload leaf cannot be completed");
        return Step::Progress;
    }

    Step complete_value(detail::Reader& reader) {
        leaf_active_ = false;
        for (;;) {
            if (stack_.empty()) {
                Event end;
                end.kind = EventKind::DocumentEnd;
                end.offset = root_start_offset_;
                end.end_offset = reader.offset();
                emit(end);
                mode_ = Mode::Boundary;
                dist_phase_ = DistPhase::Idle;
                dist_ = DistState{};
                leaf_ = LeafState{};
                return Step::Progress;
            }

            Frame& frame = stack_.back();
            if (frame.kind == FrameKind::Tuple) {
                ++frame.done;
                if (frame.done < frame.total) {
                    mode_ = Mode::ExpectValue;
                    return Step::Progress;
                }
                Event event;
                event.kind = EventKind::TupleEnd;
                event.offset = frame.start_offset;
                event.end_offset = reader.offset();
                event.depth = static_cast<std::uint32_t>(stack_.size() - 1);
                event.count = frame.total;
                emit(event);
                stack_.pop_back();
                continue;
            }

            if (frame.kind == FrameKind::List) {
                if (frame.list_stage == ListStage::Elements) {
                    ++frame.done;
                    if (frame.done < frame.total) {
                        mode_ = Mode::ExpectValue;
                        return Step::Progress;
                    }
                    frame.list_stage = ListStage::Tail;
                    Event tail;
                    tail.kind = EventKind::ListTail;
                    tail.offset = reader.offset();
                    tail.end_offset = reader.offset();
                    tail.depth = static_cast<std::uint32_t>(stack_.size() - 1);
                    tail.count = frame.total;
                    emit(tail);
                    mode_ = Mode::ExpectValue;
                    return Step::Progress;
                }

                Event event;
                event.kind = EventKind::ListEnd;
                event.offset = frame.start_offset;
                event.end_offset = reader.offset();
                event.depth = static_cast<std::uint32_t>(stack_.size() - 1);
                event.count = frame.total;
                emit(event);
                stack_.pop_back();
                continue;
            }

            Frame& map = frame;
            if (map.map_stage == MapStage::Key) {
                map.map_stage = MapStage::Value;
                mode_ = Mode::ExpectValue;
                return Step::Progress;
            }

            ++map.done;
            if (map.done < map.total) {
                map.map_stage = MapStage::Key;
                mode_ = Mode::ExpectValue;
                return Step::Progress;
            }
            Event event;
            event.kind = EventKind::MapEnd;
            event.offset = map.start_offset;
            event.end_offset = reader.offset();
            event.depth = static_cast<std::uint32_t>(stack_.size() - 1);
            event.count = map.total;
            emit(event);
            stack_.pop_back();
        }
    }

    void start_distribution(detail::Reader& reader, std::uint64_t tag_offset) {
        dist_ = DistState{};
        dist_.tag_offset = tag_offset;
        dist_phase_ = DistPhase::ReadCount;
        mode_ = Mode::DistHeader;
        (void)reader;
    }

    Step step_distribution(detail::Reader& reader) {
        switch (dist_phase_) {
        case DistPhase::ReadCount: {
            if (need_bytes(reader, 1) == Step::NeedData) return Step::NeedData;
            dist_.count_offset = reader.offset();
            dist_.count = reader.take_u8();
            header_atoms_.clear();
            header_atoms_.reserve(dist_.count);

            Event start;
            start.kind = EventKind::DistributionHeaderStart;
            start.offset = dist_.tag_offset;
            start.end_offset = reader.offset();
            start.count = dist_.count;
            emit(start);

            if (dist_.count == 0) {
                Event end;
                end.kind = EventKind::DistributionHeaderEnd;
                end.offset = dist_.tag_offset;
                end.end_offset = reader.offset();
                end.count = 0;
                emit(end);
                dist_phase_ = DistPhase::Done;
                mode_ = Mode::ExpectValue;
                return Step::Progress;
            }
            dist_.flag_count = static_cast<std::uint8_t>((static_cast<unsigned>(dist_.count) + 1U) / 2U);
            dist_.flags.assign(dist_.flag_count, 0);
            dist_phase_ = DistPhase::ReadFlags;
            return Step::Progress;
        }
        case DistPhase::ReadFlags: {
            if (need_bytes(reader, dist_.flag_count) == Step::NeedData) return Step::NeedData;
            for (std::uint8_t i = 0; i < dist_.flag_count; ++i) {
                dist_.flags[i] = reader.take_u8();
            }
            dist_.next_index = 0;
            dist_phase_ = DistPhase::ReadReferences;
            return Step::Progress;
        }
        case DistPhase::ReadReferences:
            return read_distribution_reference(reader);
        case DistPhase::ReadNewAtom:
            return read_distribution_atom(reader);
        case DistPhase::Done:
            mode_ = Mode::ExpectValue;
            return Step::Progress;
        case DistPhase::Idle:
            fail(ErrorCode::InvalidState, dist_.tag_offset, "distribution parser is idle");
            return Step::Progress;
        }
        return Step::Progress;
    }

    Step read_distribution_reference(detail::Reader& reader) {
        const std::uint8_t index = dist_.next_index;
        const std::uint8_t flag_byte = dist_.flags[index / 2U];
        const std::uint8_t nibble = (index % 2U == 0)
            ? static_cast<std::uint8_t>(flag_byte & 0x0FU)
            : static_cast<std::uint8_t>((flag_byte >> 4) & 0x0FU);
        dist_.current_segment = static_cast<std::uint8_t>(nibble & 0x07U);
        dist_.current_is_new = (nibble & 0x08U) != 0;

        const std::size_t fixed_prefix_size = dist_.current_is_new ? 2U : 1U;
        if (need_bytes(reader, fixed_prefix_size) == Step::NeedData) return Step::NeedData;
        const std::uint64_t internal_offset = reader.offset();
        dist_.current_internal = reader.take_u8();

        AtomCacheEntry entry;
        entry.reference_index = index;
        entry.segment_index = dist_.current_segment;
        entry.internal_index = dist_.current_internal;
        entry.is_new_entry = dist_.current_is_new;
        entry.name_offset = internal_offset;
        header_atoms_.push_back(entry);

        if (!dist_.current_is_new) {
            emit_cache_update(header_atoms_.back(), internal_offset, reader.offset(), nibble);
            advance_distribution_reference(reader);
            return Step::Progress;
        }

        dist_.current_atom_length = reader.take_u8();
        dist_.atom_name.clear();
        dist_.atom_name.reserve(dist_.current_atom_length);
        dist_.atom_name_offset = reader.offset();
        dist_phase_ = DistPhase::ReadNewAtom;
        return read_distribution_atom(reader);
    }

    Step read_distribution_atom(detail::Reader& reader) {
        const std::size_t wanted = static_cast<std::size_t>(
            dist_.current_atom_length - static_cast<std::uint16_t>(dist_.atom_name.size()));
        if (wanted != 0) {
            if (!reader.has(1)) {
                if (eof_) {
                    fail(ErrorCode::Truncated, accepted_bytes_, "input ended inside distribution atom name");
                    return Step::Progress;
                }
                return Step::NeedData;
            }
            auto chunk = reader.take_contiguous(wanted);
            dist_.atom_name.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
        }

        if (dist_.atom_name.size() != dist_.current_atom_length) return Step::Progress;

        AtomCacheEntry& entry = header_atoms_.back();
        entry.name = std::move(dist_.atom_name);
        entry.name_offset = dist_.atom_name_offset;
        std::size_t bad = 0;
        if (options_.validate_utf8_atoms &&
            !detail::validate_utf8(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(entry.name.data()), entry.name.size()), &bad)) {
            fail(ErrorCode::InvalidAtomEncoding, entry.name_offset + bad,
                 "invalid UTF-8 in distribution atom cache name");
            return Step::Progress;
        }
        entry.utf8_valid = true;
        emit_cache_update(entry, entry.name_offset, reader.offset(),
                          static_cast<std::uint8_t>(
                              (dist_.flags[entry.reference_index / 2U] >>
                               (entry.reference_index % 2U == 0 ? 0 : 4)) & 0x0FU));
        advance_distribution_reference(reader);
        return Step::Progress;
    }

    void emit_cache_update(const AtomCacheEntry& entry, std::uint64_t offset,
                           std::uint64_t end_offset, std::uint8_t nibble) {
        Event event;
        event.kind = EventKind::AtomCacheUpdate;
        event.offset = offset;
        event.end_offset = end_offset;
        event.depth = 0;
        event.index = entry.reference_index;
        event.flags = nibble;
        event.count = entry.internal_index;
        event.cache_entry = &entry;
        event.data = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(entry.name.data()), entry.name.size());
        event.text = entry.name;
        emit(event);
    }

    void advance_distribution_reference(detail::Reader& reader) {
        ++dist_.next_index;
        dist_.atom_name.clear();
        if (dist_.next_index >= dist_.count) {
            Event end;
            end.kind = EventKind::DistributionHeaderEnd;
            end.offset = dist_.tag_offset;
            end.end_offset = reader.offset();
            end.count = dist_.count;
            emit(end);
            dist_phase_ = DistPhase::Done;
            mode_ = Mode::ExpectValue;
        } else {
            dist_phase_ = DistPhase::ReadReferences;
        }
    }
};

inline ParseResult parse_bytes(std::span<const std::uint8_t> data, EventCallback callback,
                               Options options = {}) {
    StreamParser parser(std::move(callback), std::move(options));
    FeedResult feed = parser.feed(data);
    if (!feed.ok) return ParseResult{false, parser.error()};
    return parser.finish();
}

} // namespace etf
