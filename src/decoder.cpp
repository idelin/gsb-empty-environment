#include "nitf/decoder.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nitf {

const char* to_string(SegmentKind kind) noexcept {
    switch (kind) {
    case SegmentKind::Image: return "image";
    case SegmentKind::Graphic: return "graphic";
    case SegmentKind::Text: return "text";
    case SegmentKind::DataExtension: return "data_extension";
    case SegmentKind::ReservedExtension: return "reserved_extension";
    }
    return "unknown";
}

const char* to_string(EventKind kind) noexcept {
    switch (kind) {
    case EventKind::StreamStart: return "stream_start";
    case EventKind::DocumentStart: return "document_start";
    case EventKind::FileHeader: return "file_header";
    case EventKind::DirectoryEntry: return "directory_entry";
    case EventKind::SegmentStart: return "segment_start";
    case EventKind::Tre: return "tre";
    case EventKind::Data: return "data";
    case EventKind::SegmentEnd: return "segment_end";
    case EventKind::DocumentEnd: return "document_end";
    case EventKind::Error: return "error";
    case EventKind::Recovery: return "recovery";
    case EventKind::StreamEnd: return "stream_end";
    }
    return "unknown";
}

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::InvalidMagic: return "invalid_magic";
    case ErrorCode::InvalidVersion: return "invalid_version";
    case ErrorCode::NonNumericField: return "non_numeric_field";
    case ErrorCode::LengthConflict: return "length_conflict";
    case ErrorCode::TreLengthOutOfRange: return "tre_length_out_of_range";
    case ErrorCode::TreFormat: return "tre_format";
    case ErrorCode::Truncated: return "truncated";
    case ErrorCode::InvalidSegmentMarker: return "invalid_segment_marker";
    case ErrorCode::TrailingData: return "trailing_data";
    case ErrorCode::UnsupportedStreamState: return "unsupported_stream_state";
    }
    return "unknown";
}

const char* to_string(FinishOutcome outcome) noexcept {
    switch (outcome) {
    case FinishOutcome::Empty: return "empty";
    case FinishOutcome::Complete: return "complete";
    case FinishOutcome::ZeroImage: return "zero_image";
    case FinishOutcome::Truncated: return "truncated";
    case FinishOutcome::Recovered: return "recovered";
    case FinishOutcome::Failed: return "failed";
    }
    return "unknown";
}

} // namespace nitf

namespace {

using nitf::DataInfo;
using nitf::DecodeStats;
using nitf::DirectoryEntryInfo;
using nitf::ErrorCode;
using nitf::Event;
using nitf::EventHandler;
using nitf::FinishOutcome;
using nitf::ParseError;
using nitf::SegmentInfo;
using nitf::SegmentKind;
using nitf::TreInfo;

using Byte = std::byte;
using ByteSpan = std::span<const Byte>;

constexpr std::array<Byte, 9> kMagic = {
    Byte{'N'}, Byte{'I'}, Byte{'T'}, Byte{'F'},
    Byte{'0'}, Byte{'2'}, Byte{'.'}, Byte{'1'}, Byte{'0'}};

constexpr std::size_t kFilePrefixSize = 370;

bool is_digit(Byte value) noexcept {
    const auto c = static_cast<unsigned char>(value);
    return c >= '0' && c <= '9';
}

std::optional<std::uint64_t> parse_decimal(const Byte* pointer, std::size_t width) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        if (!is_digit(pointer[i])) {
            return std::nullopt;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(
            static_cast<unsigned char>(pointer[i]) - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
            return std::nullopt;
        }
        value = value * 10U + digit;
    }
    return value;
}

std::string fixed_string(ByteSpan bytes) {
    std::size_t begin = 0;
    while (begin < bytes.size() &&
           (bytes[begin] == Byte{' '} || bytes[begin] == Byte{0})) {
        ++begin;
    }
    std::size_t end = bytes.size();
    while (end > begin &&
           (bytes[end - 1] == Byte{' '} || bytes[end - 1] == Byte{0})) {
        --end;
    }
    return std::string(reinterpret_cast<const char*>(bytes.data() + begin), end - begin);
}

ParseError numeric_error(ErrorCode code, std::uint64_t offset, std::size_t width,
                         const std::string& field, const std::string& detail) {
    ParseError error;
    error.code = code;
    error.offset = offset;
    error.field_end = offset + width;
    error.message = field + ": " + detail;
    return error;
}

std::optional<ParseError> parse_tre_list(ByteSpan body, std::uint64_t base_offset,
                                        const std::string& location, SegmentKind kind,
                                        std::uint32_t segment_index,
                                        EventHandler& handler, DecodeStats& stats) {
    std::size_t position = 0;
    while (position < body.size()) {
        if (body.size() - position < 11U) {
            ParseError error;
            error.code = ErrorCode::TreFormat;
            error.offset = base_offset + position;
            error.field_end = base_offset + body.size();
            error.expected = 11;
            error.actual = body.size() - position;
            error.message = location + ": truncated TRE tag/length header";
            return error;
        }

        const std::uint64_t tag_offset = base_offset + position;
        const std::uint64_t length_offset = tag_offset + 6U;
        for (std::size_t i = 0; i < 5U; ++i) {
            if (!is_digit(body[position + 6U + i])) {
                return numeric_error(ErrorCode::NonNumericField, length_offset + i, 1,
                                     location + " CEL", "TRE length field is not decimal ASCII");
            }
        }

        const std::uint64_t declared_length =
            *parse_decimal(body.data() + position + 6U, 5U);
        const std::size_t payload_position = position + 11U;
        if (declared_length > body.size() - payload_position) {
            ParseError error;
            error.code = ErrorCode::TreLengthOutOfRange;
            error.offset = length_offset;
            error.field_end = length_offset + 5U;
            error.expected = body.size() - payload_position;
            error.actual = declared_length;
            error.message = location + ": TRE CEL exceeds enclosing record payload";
            return error;
        }

        TreInfo tre;
        tre.location = location;
        tre.segment_kind = kind;
        tre.segment_index = segment_index;
        tre.tag.assign(reinterpret_cast<const char*>(body.data() + position), 6);
        tre.tag_offset = tag_offset;
        tre.length_offset = length_offset;
        tre.payload_offset = base_offset + payload_position;
        tre.length = static_cast<std::uint32_t>(declared_length);
        tre.payload = body.subspan(payload_position, static_cast<std::size_t>(declared_length));

        Event event;
        event.kind = nitf::EventKind::Tre;
        event.offset = tag_offset;
        event.tre = std::move(tre);
        handler(event);
        ++stats.tre_count;

        position = payload_position + static_cast<std::size_t>(declared_length);
    }
    return std::nullopt;
}

class BlockFramer {
public:
    void reset(std::size_t block_size) {
        block_size_ = std::max<std::size_t>(1, std::min<std::size_t>(block_size, 1U << 20));
        tail_.clear();
        tail_offset_ = 0;
        seen_ = 0;
    }

    template <class Emit>
    void push(ByteSpan input, bool ends_segment, Emit&& emit) {
        std::size_t position = 0;

        if (!tail_.empty()) {
            const std::size_t need = block_size_ - tail_.size();
            const std::size_t take = std::min(need, input.size() - position);
            tail_.insert(tail_.end(), input.data() + position,
                         input.data() + position + take);
            position += take;

            if (tail_.size() == block_size_) {
                const bool last = ends_segment && position == input.size();
                emit(ByteSpan(tail_), tail_offset_, last);
                tail_.clear();
            }
        }

        while (position + block_size_ <= input.size()) {
            const std::uint64_t offset = seen_ + position;
            const bool last = ends_segment && position + block_size_ == input.size();
            emit(input.subspan(position, block_size_), offset, last);
            position += block_size_;
        }

        if (position < input.size()) {
            if (tail_.empty()) {
                tail_offset_ = seen_ + position;
            }
            tail_.insert(tail_.end(), input.data() + position, input.data() + input.size());
        }

        seen_ += input.size();

        if (ends_segment && !tail_.empty()) {
            emit(ByteSpan(tail_), tail_offset_, true);
            tail_.clear();
        }
    }

private:
    std::size_t block_size_ = 64U * 1024U;
    std::vector<Byte> tail_;
    std::uint64_t tail_offset_ = 0;
    std::uint64_t seen_ = 0;
};

class OverflowTreFramer {
public:
    OverflowTreFramer(EventHandler& handler, DecodeStats& stats, SegmentInfo segment)
        : handler_(handler), stats_(stats), segment_(std::move(segment)) {}

    void set_event_sink(EventHandler* sink) noexcept { event_sink_ = sink; }

    void reset(SegmentInfo segment) {
        segment_ = std::move(segment);
        phase_ = Phase::Header;
        header_.clear();
        payload_.clear();
        bytes_seen_ = 0;
        tag_offset_ = 0;
        length_offset_ = 0;
        payload_offset_ = 0;
        declared_length_ = 0;
    }

    std::optional<ParseError> feed(ByteSpan input, std::uint64_t data_base,
                                  std::uint64_t data_total) {
        std::size_t position = 0;
        while (position < input.size()) {
            if (phase_ == Phase::Header) {
                if (header_.empty()) {
                    tag_offset_ = data_base + bytes_seen_;
                }
                const std::size_t take =
                    std::min<std::size_t>(11U - header_.size(), input.size() - position);
                header_.insert(header_.end(), input.data() + position,
                               input.data() + position + take);
                position += take;
                bytes_seen_ += take;

                if (header_.size() != 11U) {
                    continue;
                }

                length_offset_ = tag_offset_ + 6U;
                payload_offset_ = length_offset_ + 5U;
                for (std::size_t i = 0; i < 5U; ++i) {
                    if (!is_digit(header_[6U + i])) {
                        return numeric_error(ErrorCode::NonNumericField,
                                            length_offset_ + i, 1,
                                            "des.tre_overflow CEL",
                                            "TRE length field is not decimal ASCII");
                    }
                }

                const std::uint64_t length = *parse_decimal(header_.data() + 6U, 5U);
                declared_length_ = static_cast<std::uint32_t>(length);
                if (length > data_total - bytes_seen_) {
                    ParseError error;
                    error.code = ErrorCode::TreLengthOutOfRange;
                    error.offset = length_offset_;
                    error.field_end = length_offset_ + 5U;
                    error.expected = data_total - bytes_seen_;
                    error.actual = length;
                    error.message = "DES TRE_OVERFLOW CEL exceeds remaining DES data";
                    return error;
                }

                if (declared_length_ == 0) {
                    emit_tre();
                } else {
                    phase_ = Phase::Payload;
                    payload_.clear();
                    payload_.reserve(declared_length_);
                }
            } else {
                const std::size_t need = declared_length_ - payload_.size();
                const std::size_t take = std::min(need, input.size() - position);
                payload_.insert(payload_.end(), input.data() + position,
                                input.data() + position + take);
                position += take;
                bytes_seen_ += take;

                if (payload_.size() == declared_length_) {
                    emit_tre();
                }
            }
        }
        return std::nullopt;
    }

    std::optional<ParseError> finish() const {
        if (phase_ == Phase::Header && !header_.empty()) {
            ParseError error;
            error.code = ErrorCode::TreFormat;
            error.offset = tag_offset_;
            error.field_end = tag_offset_ + 11U;
            error.expected = 11;
            error.actual = header_.size();
            error.message = "truncated TRE_OVERFLOW header";
            return error;
        }
        if (phase_ == Phase::Payload) {
            ParseError error;
            error.code = ErrorCode::TreFormat;
            error.offset = payload_offset_ + payload_.size();
            error.field_end = payload_offset_ + declared_length_;
            error.expected = declared_length_;
            error.actual = payload_.size();
            error.message = "truncated TRE_OVERFLOW payload";
            return error;
        }
        return std::nullopt;
    }

private:
    enum class Phase { Header, Payload };

    void emit_tre() {
        TreInfo tre;
        tre.location = "des.tre_overflow";
        tre.segment_kind = SegmentKind::DataExtension;
        tre.segment_index = segment_.index;
        tre.tag.assign(reinterpret_cast<const char*>(header_.data()), 6);
        tre.tag_offset = tag_offset_;
        tre.length_offset = length_offset_;
        tre.payload_offset = payload_offset_;
        tre.length = declared_length_;
        tre.payload = ByteSpan(payload_);

        Event event;
        event.kind = nitf::EventKind::Tre;
        event.offset = tag_offset_;
        event.tre = std::move(tre);
        if (event_sink_ != nullptr) {
            (*event_sink_)(event);
        } else {
            handler_(event);
        }
        ++stats_.tre_count;

        phase_ = Phase::Header;
        header_.clear();
        payload_.clear();
    }

    EventHandler& handler_;
    DecodeStats& stats_;
    EventHandler* event_sink_ = nullptr;
    SegmentInfo segment_;
    Phase phase_ = Phase::Header;
    std::vector<Byte> header_;
    std::vector<Byte> payload_;
    std::uint64_t bytes_seen_ = 0;
    std::uint64_t tag_offset_ = 0;
    std::uint64_t length_offset_ = 0;
    std::uint64_t payload_offset_ = 0;
    std::uint32_t declared_length_ = 0;
};

struct ContainerMatch {
    std::size_t field_start;
    std::size_t payload_offset;
    std::size_t payload_length;
};

struct QueuedEvent {
    Event event;
    std::vector<Byte> owned_bytes;
};

std::optional<ContainerMatch> find_terminal_container(ByteSpan header, std::size_t boundary,
                                                       std::size_t width) {
    if (boundary < width + 3U || header.size() < boundary) {
        return std::nullopt;
    }

    for (std::size_t field_start = boundary - width; field_start + width <= boundary;
         field_start -= 1U) {
        const auto declared = parse_decimal(header.data() + field_start, width);
        if (!declared || *declared < 3U) {
            if (field_start == 0) {
                break;
            }
            continue;
        }

        const std::uint64_t container_size = width + *declared;
        if (field_start + container_size != boundary) {
            if (field_start == 0) {
                break;
            }
            continue;
        }

        bool overflow_digits = true;
        for (std::size_t i = 0; i < 3U; ++i) {
            if (!is_digit(header[field_start + width + i])) {
                overflow_digits = false;
                break;
            }
        }
        if (!overflow_digits) {
            if (field_start == 0) {
                break;
            }
            continue;
        }

        return ContainerMatch{field_start, field_start + width + 3U,
                              static_cast<std::size_t>(*declared - 3U)};
    }
    return std::nullopt;
}

} // namespace

namespace nitf {

struct Decoder::Impl {
public:
    Impl(EventHandler handler, Options options)
        : handler_(std::move(handler)),
          options_(std::move(options)),
          block_size_(std::max<std::size_t>(
              1, std::min<std::size_t>(options_.data_block_size, 1U << 20))),
          overflow_framer_(handler_, stats_, SegmentInfo{}) {}

    void feed(ByteSpan chunk) {
        if (finished_) {
            return;
        }
        if (!chunk.empty() && !stream_started_) {
            stream_started_ = true;
            Event event;
            event.kind = EventKind::StreamStart;
            handler_(event);
        }

        chunk_ = chunk;
        cursor_ = 0;
        chunk_base_ = stats_.bytes_fed;
        stats_.bytes_fed += chunk.size();
        process();
    }

    DecodeStats finish() {
        if (finished_) {
            return stats_;
        }
        finished_ = true;
        handle_eof();

        Event end;
        end.kind = EventKind::StreamEnd;
        end.offset = stats_.bytes_fed;
        handler_(end);
        return stats_;
    }

    const DecodeStats& stats() const noexcept { return stats_; }

private:
    enum class State { Magic, Prefix, FileHeader, SegmentHeader, Data, Resync, Done };

    EventHandler handler_;
    Options options_;
    DecodeStats stats_;
    std::size_t block_size_;
    OverflowTreFramer overflow_framer_;

    bool stream_started_ = false;
    bool finished_ = false;
    ByteSpan chunk_;
    std::size_t cursor_ = 0;
    std::uint64_t chunk_base_ = 0;

    State state_ = State::Magic;
    std::vector<Byte> assembly_;
    std::uint64_t assembly_base_ = 0;
    std::size_t needed_ = 0;

    std::uint64_t document_base_ = 0;
    std::uint64_t file_length_ = 0;
    std::uint64_t header_length_ = 0;

    std::vector<DirectoryEntryInfo> plan_;
    std::size_t plan_position_ = 0;
    DirectoryEntryInfo current_;
    SegmentInfo current_segment_;
    std::uint64_t data_consumed_ = 0;
    BlockFramer block_framer_;
    std::vector<QueuedEvent> data_event_queue_;

    std::size_t magic_match_ = 0;
    std::uint64_t magic_candidate_ = 0;
    bool recovery_mode_ = false;
    ParseError last_error_;
    std::uint32_t documents_completed_ = 0;
    std::uint64_t document_end_ = 0;
    bool truncated_ = false;

    void emit(const Event& event) { handler_(event); }

    bool fill_assembly(std::size_t required) {
        needed_ = required;
        while (assembly_.size() < required && cursor_ < chunk_.size()) {
            const std::size_t take =
                std::min(required - assembly_.size(), chunk_.size() - cursor_);
            assembly_.insert(assembly_.end(), chunk_.data() + cursor_,
                             chunk_.data() + cursor_ + take);
            cursor_ += take;
        }
        return assembly_.size() >= required;
    }

    void process() {
        while (cursor_ < chunk_.size() && state_ != State::Done) {
            step();
        }
    }

    void fatal(const ParseError& error) {
        ++stats_.error_count;
        Event event;
        event.kind = EventKind::Error;
        event.offset = error.offset;
        event.error = error;
        handler_(event);

        if (!options_.resync_after_error) {
            state_ = State::Done;
            return;
        }

        recovery_mode_ = true;
        last_error_ = error;
        state_ = State::Resync;
        magic_match_ = 0;
        magic_candidate_ = 0;
        assembly_.clear();
    }

    bool read_number(ByteSpan header, std::size_t offset, std::size_t width,
                     std::uint64_t& value, ErrorCode bounds_code,
                     const std::string& field) {
        if (offset + width > header.size()) {
            ParseError error;
            error.code = bounds_code;
            error.offset = document_base_ + offset;
            error.field_end = document_base_ + header.size();
            error.expected = offset + width;
            error.actual = header.size();
            error.message = field + " extends beyond declared header";
            fatal(error);
            return false;
        }

        const auto parsed = parse_decimal(header.data() + offset, width);
        if (!parsed) {
            ParseError error = numeric_error(ErrorCode::NonNumericField,
                                             document_base_ + offset, width, field,
                                             "fixed ASCII numeric field contains non-digits");
            fatal(error);
            return false;
        }
        value = *parsed;
        return true;
    }

    void step() {
        switch (state_) {
        case State::Magic: step_magic(); break;
        case State::Prefix: step_prefix(); break;
        case State::FileHeader: step_file_header(); break;
        case State::SegmentHeader: step_segment_header(); break;
        case State::Data: step_data(); break;
        case State::Resync: step_resync(); break;
        case State::Done: break;
        }
    }

    void start_document(std::uint64_t offset) {
        document_base_ = offset;
        plan_.clear();
        plan_position_ = 0;
        recovery_mode_ = false;
        magic_match_ = 0;
        magic_candidate_ = 0;

        Event event;
        event.kind = EventKind::DocumentStart;
        event.offset = offset;
        emit(event);

        state_ = State::Prefix;
        needed_ = kFilePrefixSize;
    }

    void step_magic() {
        if (!fill_assembly(9U)) {
            return;
        }

        const bool magic_ok = std::equal(kMagic.begin(), kMagic.end(), assembly_.begin());
        if (!magic_ok) {
            ParseError error;
            if (assembly_.size() >= 4U &&
                std::equal(kMagic.begin(), kMagic.begin() + 4, assembly_.begin())) {
                error.code = ErrorCode::InvalidVersion;
                error.offset = assembly_base_ + 4U;
                error.field_end = assembly_base_ + 9U;
                error.message = "FVER must be exactly NITF 2.1 ASCII '02.10'";
            } else {
                error.code = ErrorCode::InvalidMagic;
                error.offset = assembly_base_;
                error.field_end = assembly_base_ + std::min<std::size_t>(4, assembly_.size());
                error.message = "FHDR must be 'NITF'";
            }
            fatal(error);
            return;
        }

        assembly_base_ = 0;
        start_document(0);
        assembly_.resize(9U);
    }

    void step_prefix() {
        if (!fill_assembly(kFilePrefixSize)) {
            return;
        }

        ByteSpan prefix(assembly_.data(), kFilePrefixSize);
        std::uint64_t file_length = 0;
        std::uint64_t header_length = 0;
        std::uint64_t num_images = 0;
        if (!read_number(prefix, 349U, 12U, file_length, ErrorCode::LengthConflict, "FL") ||
            !read_number(prefix, 361U, 6U, header_length, ErrorCode::LengthConflict, "HL") ||
            !read_number(prefix, 367U, 3U, num_images, ErrorCode::NonNumericField, "NUMI")) {
            return;
        }

        if (header_length < kFilePrefixSize ||
            header_length > options_.max_header_bytes) {
            ParseError error;
            error.code = ErrorCode::LengthConflict;
            error.offset = document_base_ + 361U;
            error.field_end = document_base_ + 367U;
            error.expected = options_.max_header_bytes;
            error.actual = header_length;
            error.message = "HL is outside the supported bounded header range";
            fatal(error);
            return;
        }

        file_length_ = file_length;
        header_length_ = header_length;
        state_ = State::FileHeader;
        needed_ = static_cast<std::size_t>(header_length);
    }

    bool parse_file_container(ByteSpan header, std::size_t& position,
                              const std::string& location) {
        if (position + 5U > header.size()) {
            ParseError error;
            error.code = ErrorCode::LengthConflict;
            error.offset = document_base_ + position;
            error.field_end = document_base_ + header.size();
            error.message = location + " length field is truncated";
            fatal(error);
            return false;
        }

        std::uint64_t container_length = 0;
        if (!read_number(header, position, 5U, container_length,
                        ErrorCode::LengthConflict, location + "L")) {
            return false;
        }

        if (container_length == 0) {
            position += 5U;
            return true;
        }
        if (container_length < 3U || position + 5U + container_length > header.size()) {
            ParseError error;
            error.code = ErrorCode::LengthConflict;
            error.offset = document_base_ + position;
            error.field_end = document_base_ + position + 5U;
            error.expected = header.size() - position - 5U;
            error.actual = container_length;
            error.message = location + " length must be zero or at least 3";
            fatal(error);
            return false;
        }

        std::uint64_t overflow = 0;
        if (!read_number(header, position + 5U, 3U, overflow,
                        ErrorCode::NonNumericField, location + "OFL")) {
            return false;
        }

        const std::size_t body_offset = position + 8U;
        const std::size_t body_length = static_cast<std::size_t>(container_length - 3U);
        auto error = parse_tre_list(header.subspan(body_offset, body_length),
                                    document_base_ + body_offset, location,
                                    SegmentKind::Image, 0, handler_, stats_);
        if (error) {
            fatal(*error);
            return false;
        }

        position += 5U + static_cast<std::size_t>(container_length);
        return true;
    }

    bool parse_file_header() {
        ByteSpan header(assembly_.data(), assembly_.size());
        std::uint64_t numi = 0;
        if (!read_number(header, 367U, 3U, numi, ErrorCode::NonNumericField, "NUMI")) {
            return false;
        }

        std::array<std::uint32_t, 5> counts{};
        counts[0] = static_cast<std::uint32_t>(numi);
        std::uint32_t numx = 0;
        std::size_t position = kFilePrefixSize;
        std::uint64_t layout_offset = 0;

        auto read_count = [&](std::size_t offset, std::uint32_t& count,
                              const char* name) -> bool {
            std::uint64_t value = 0;
            if (!read_number(header, offset, 3U, value, ErrorCode::LengthConflict, name)) {
                return false;
            }
            count = static_cast<std::uint32_t>(value);
            return true;
        };

        auto read_entries = [&](SegmentKind kind, std::uint32_t count,
                                std::size_t subheader_width,
                                std::size_t data_width) -> bool {
            for (std::uint32_t index = 1; index <= count; ++index) {
                std::uint64_t subheader_length = 0;
                std::uint64_t data_length = 0;
                const std::string prefix = std::string(to_string(kind)) + " directory entry";
                if (!read_number(header, position, subheader_width, subheader_length,
                                 ErrorCode::LengthConflict, prefix + " subheader length")) {
                    return false;
                }
                if (!read_number(header, position + subheader_width, data_width, data_length,
                                 ErrorCode::LengthConflict, prefix + " data length")) {
                    return false;
                }

                DirectoryEntryInfo entry;
                entry.kind = kind;
                entry.index = index;
                entry.header_offset = document_base_ + header_length_ + layout_offset;
                entry.header_length = subheader_length;
                entry.data_offset = entry.header_offset + subheader_length;
                entry.data_length = data_length;
                layout_offset += subheader_length + data_length;
                plan_.push_back(entry);
                position += subheader_width + data_width;
            }
            return true;
        };

        if (!read_entries(SegmentKind::Image, counts[0], 6U, 10U)) {
            return false;
        }
        if (!read_count(position, counts[1], "NUMS")) {
            return false;
        }
        position += 3U;
        if (!read_entries(SegmentKind::Graphic, counts[1], 4U, 6U)) {
            return false;
        }

        if (!read_count(position, numx, "NUMX")) {
            return false;
        }
        position += 3U;

        if (!read_count(position, counts[2], "NUMT")) {
            return false;
        }
        position += 3U;
        if (!read_entries(SegmentKind::Text, counts[2], 4U, 5U)) {
            return false;
        }

        if (!read_count(position, counts[3], "NUMDES")) {
            return false;
        }
        position += 3U;
        if (!read_entries(SegmentKind::DataExtension, counts[3], 4U, 9U)) {
            return false;
        }

        if (!read_count(position, counts[4], "NUMRES")) {
            return false;
        }
        position += 3U;
        if (!read_entries(SegmentKind::ReservedExtension, counts[4], 4U, 7U)) {
            return false;
        }

        FileHeaderInfo file_header;
        file_header.profile = fixed_string(header.subspan(0, 4));
        file_header.version = fixed_string(header.subspan(4, 5));
        file_header.standard_type = fixed_string(header.subspan(15, 4));
        file_header.station_id = fixed_string(header.subspan(19, 10));
        file_header.file_time = fixed_string(header.subspan(29, 14));
        file_header.title = fixed_string(header.subspan(43, 80));
        file_header.originator_name = fixed_string(header.subspan(307, 24));
        file_header.originator_phone = fixed_string(header.subspan(331, 18));
        file_header.file_length = file_length_;
        file_header.header_length = header_length_;
        file_header.counts = counts;
        file_header.reserved_count_x = numx;

        Event header_event;
        header_event.kind = EventKind::FileHeader;
        header_event.offset = document_base_;
        header_event.file_header = std::move(file_header);
        emit(header_event);

        for (const DirectoryEntryInfo& entry : plan_) {
            Event directory_event;
            directory_event.kind = EventKind::DirectoryEntry;
            directory_event.offset = entry.header_offset;
            directory_event.directory = entry;
            emit(directory_event);
        }

        const std::size_t tail_position = position;
        if (!parse_file_container(header, position, "file.udhd") ||
            !parse_file_container(header, position, "file.xhd")) {
            return false;
        }

        if (position != header.size()) {
            ParseError error;
            error.code = ErrorCode::LengthConflict;
            error.offset = document_base_ + position;
            error.field_end = document_base_ + header.size();
            error.expected = header.size();
            error.actual = position;
            error.message = "file header trailing bytes do not match HL/TRE containers";
            fatal(error);
            return false;
        }

        std::uint64_t segment_total = 0;
        for (const DirectoryEntryInfo& entry : plan_) {
            segment_total += entry.header_length + entry.data_length;
        }
        const std::uint64_t expected_file_length = header_length_ + segment_total;
        if (file_length_ != expected_file_length) {
            ParseError error;
            error.code = ErrorCode::LengthConflict;
            error.offset = document_base_ + 349U;
            error.field_end = document_base_ + 361U;
            error.expected = expected_file_length;
            error.actual = file_length_;
            error.message = "FL conflicts with HL plus all subheader/data lengths";
            fatal(error);
            return false;
        }

        document_end_ = document_base_ + file_length_;
        (void)tail_position;
        return true;
    }

    void step_file_header() {
        if (!fill_assembly(needed_)) {
            return;
        }
        if (!parse_file_header()) {
            return;
        }

        assembly_.clear();
        plan_position_ = 0;
        if (plan_.empty()) {
            complete_document();
            enter_next_stream_scan();
        } else {
            setup_segment(0);
        }
    }

    void setup_segment(std::size_t index) {
        plan_position_ = index;
        current_ = plan_[index];
        current_segment_ = SegmentInfo{};
        data_consumed_ = 0;
        block_framer_.reset(block_size_);
        assembly_.clear();
        assembly_base_ = current_.header_offset;
        needed_ = static_cast<std::size_t>(current_.header_length);
        state_ = State::SegmentHeader;
    }

    const char* expected_marker(SegmentKind kind) const {
        switch (kind) {
        case SegmentKind::Image: return "IM";
        case SegmentKind::Graphic: return "SY";
        case SegmentKind::Text: return "TE";
        case SegmentKind::DataExtension: return "DE";
        case SegmentKind::ReservedExtension: return "RE";
        }
        return "";
    }

    std::optional<ParseError> extract_segment_tres(ByteSpan header) {
        std::vector<ContainerMatch> matches;
        std::size_t boundary = header.size();
        std::vector<std::string> labels;

        if (current_.kind == SegmentKind::Image) {
            labels = {"image.udid", "image.ixshd"};
        } else if (current_.kind == SegmentKind::Graphic) {
            labels = {"graphic.sxshd"};
        } else if (current_.kind == SegmentKind::Text) {
            labels = {"text.txshd"};
        } else {
            return std::nullopt;
        }

        const std::size_t maximum = labels.size();
        for (std::size_t round = 0; round < maximum; ++round) {
            auto match = find_terminal_container(header, boundary, 5U);
            if (!match) {
                break;
            }
            matches.push_back(*match);
            boundary = match->field_start;
        }
        std::reverse(matches.begin(), matches.end());

        for (std::size_t i = 0; i < matches.size(); ++i) {
            const std::size_t label_index = labels.size() - matches.size() + i;
            const ContainerMatch& match = matches[i];
            auto error = parse_tre_list(
                header.subspan(match.payload_offset, match.payload_length),
                current_.header_offset + match.payload_offset, labels[label_index],
                current_.kind, current_.index, handler_, stats_);
            if (error) {
                return error;
            }
        }
        return std::nullopt;
    }

    void step_segment_header() {
        if (!fill_assembly(needed_)) {
            return;
        }

        ByteSpan header(assembly_.data(), assembly_.size());
        const std::string marker = fixed_string(header.subspan(0, std::min<std::size_t>(2, header.size())));
        if (header.size() < 2U || marker != expected_marker(current_.kind)) {
            ParseError error;
            error.code = ErrorCode::InvalidSegmentMarker;
            error.offset = current_.header_offset;
            error.field_end = current_.header_offset + 2U;
            error.expected = 2;
            error.actual = header.size();
            error.message = std::string("expected ") + expected_marker(current_.kind) +
                            " segment subheader marker";
            fatal(error);
            return;
        }

        current_segment_.kind = current_.kind;
        current_segment_.index = current_.index;
        current_segment_.header_offset = current_.header_offset;
        current_segment_.header_length = current_.header_length;
        current_segment_.data_offset = current_.data_offset;
        current_segment_.data_length = current_.data_length;
        current_segment_.marker = marker;

        if (current_.kind == SegmentKind::Image && header.size() >= 12U) {
            current_segment_.identifier = fixed_string(header.subspan(2, 10));
        } else if (current_.kind == SegmentKind::Graphic && header.size() >= 12U) {
            current_segment_.identifier = fixed_string(header.subspan(2, 10));
        } else if (current_.kind == SegmentKind::Text && header.size() >= 9U) {
            current_segment_.identifier = fixed_string(header.subspan(2, 7));
        } else if ((current_.kind == SegmentKind::DataExtension ||
                    current_.kind == SegmentKind::ReservedExtension) &&
                   header.size() >= 29U) {
            current_segment_.identifier = fixed_string(header.subspan(2, 25));
            current_segment_.des_id = current_segment_.identifier;
        }

        Event start_event;
        start_event.kind = EventKind::SegmentStart;
        start_event.offset = current_.header_offset;
        start_event.segment = current_segment_;
        emit(start_event);

        auto tre_error = extract_segment_tres(header);
        if (tre_error) {
            fatal(*tre_error);
            return;
        }

        const bool overflow = options_.parse_overflow_tres &&
                              current_.kind == SegmentKind::DataExtension &&
                              current_segment_.des_id == "TRE_OVERFLOW";
        if (overflow) {
            overflow_framer_.reset(current_segment_);
        }

        assembly_.clear();
        data_consumed_ = 0;
        block_framer_.reset(block_size_);
        state_ = State::Data;
    }

    void step_data() {
        const std::size_t available = chunk_.size() - cursor_;
        const std::uint64_t remaining = current_.data_length - data_consumed_;
        const std::size_t take =
            static_cast<std::size_t>(std::min<std::uint64_t>(available, remaining));
        ByteSpan slice = chunk_.subspan(cursor_, take);
        const bool ends_segment = data_consumed_ + take == current_.data_length;

        const bool overflow_active =
            current_.kind == SegmentKind::DataExtension &&
            current_segment_.des_id == "TRE_OVERFLOW" && options_.parse_overflow_tres;

        if (!overflow_active) {
            block_framer_.push(slice, ends_segment,
                               [&](ByteSpan block, std::uint64_t segment_offset, bool last) {
                                   DataInfo data;
                                   data.kind = current_.kind;
                                   data.segment_index = current_.index;
                                   data.segment_offset = segment_offset;
                                   data.global_offset =
                                       current_.data_offset + segment_offset;
                                   data.bytes = block;
                                   data.last = last;

                                   Event event;
                                   event.kind = EventKind::Data;
                                   event.offset = data.global_offset;
                                   event.data = data;
                                   handler_(event);
                               });
            cursor_ += take;
            data_consumed_ += take;
            stats_.data_bytes += take;
            if (data_consumed_ == current_.data_length) {
                finish_segment();
            }
            return;
        }

        data_event_queue_.clear();
        EventHandler queue_sink = [&](const Event& event) {
            QueuedEvent queued;
            queued.event = event;
            queued.owned_bytes.assign(event.tre.payload.begin(), event.tre.payload.end());
            queued.event.tre.payload = ByteSpan(queued.owned_bytes);
            data_event_queue_.push_back(std::move(queued));
        };

        std::optional<ParseError> overflow_error;
        overflow_framer_.set_event_sink(&queue_sink);
        overflow_error = overflow_framer_.feed(slice, current_.data_offset,
                                                current_.data_length);

        block_framer_.push(slice, ends_segment,
                           [&](ByteSpan block, std::uint64_t segment_offset, bool last) {
                               DataInfo data;
                               data.kind = current_.kind;
                               data.segment_index = current_.index;
                               data.segment_offset = segment_offset;
                               data.global_offset = current_.data_offset + segment_offset;
                               data.bytes = block;
                               data.last = last;

                               Event event;
                               event.kind = EventKind::Data;
                               event.offset = data.global_offset;
                               event.data = data;

                               QueuedEvent queued;
                               queued.event = std::move(event);
                               queued.owned_bytes.assign(block.begin(), block.end());
                               queued.event.data.bytes = ByteSpan(queued.owned_bytes);
                               data_event_queue_.push_back(std::move(queued));
                           });
        overflow_framer_.set_event_sink(nullptr);

        auto completion_offset = [](const Event& event) -> std::uint64_t {
            if (event.kind == EventKind::Tre) {
                return event.tre.payload_offset + event.tre.length;
            }
            if (event.kind == EventKind::Data) {
                return event.data.global_offset +
                       static_cast<std::uint64_t>(event.data.bytes.size());
            }
            return event.offset;
        };

        std::sort(data_event_queue_.begin(), data_event_queue_.end(),
                  [&](const QueuedEvent& left, const QueuedEvent& right) {
                      const std::uint64_t left_end = completion_offset(left.event);
                      const std::uint64_t right_end = completion_offset(right.event);
                      if (left_end != right_end) {
                          return left_end < right_end;
                      }
                      const int left_order = left.event.kind == EventKind::Tre ? 0 : 1;
                      const int right_order = right.event.kind == EventKind::Tre ? 0 : 1;
                      return left_order < right_order;
                  });

        for (const QueuedEvent& queued : data_event_queue_) {
            handler_(queued.event);
        }
        data_event_queue_.clear();

        if (overflow_error) {
            fatal(*overflow_error);
            return;
        }

        cursor_ += take;
        data_consumed_ += take;
        stats_.data_bytes += take;

        if (data_consumed_ == current_.data_length) {
            finish_segment();
        }
    }

    void finish_segment() {
        if (current_.kind == SegmentKind::DataExtension &&
            current_segment_.des_id == "TRE_OVERFLOW" && options_.parse_overflow_tres) {
            auto error = overflow_framer_.finish();
            if (error) {
                fatal(*error);
                return;
            }
        }

        Event end_event;
        end_event.kind = EventKind::SegmentEnd;
        end_event.offset = current_.data_offset + current_.data_length;
        end_event.segment = current_segment_;
        emit(end_event);

        stats_.segments[static_cast<std::size_t>(current_.kind)]++;
        ++plan_position_;

        if (plan_position_ < plan_.size()) {
            setup_segment(plan_position_);
        } else {
            complete_document();
            enter_next_stream_scan();
        }
    }

    void complete_document() {
        Event event;
        event.kind = EventKind::DocumentEnd;
        event.offset = document_end_;
        emit(event);
        ++documents_completed_;
        stats_.documents = documents_completed_;
    }

    void enter_next_stream_scan() {
        recovery_mode_ = false;
        magic_match_ = 0;
        magic_candidate_ = 0;
        state_ = State::Resync;
    }

    void accept_resync_magic(std::uint64_t offset) {
        if (recovery_mode_) {
            ++stats_.recovery_count;
            Event recovery;
            recovery.kind = EventKind::Recovery;
            recovery.offset = offset;
            recovery.recovery.offset = offset;
            recovery.recovery.previous_code = last_error_.code;
            recovery.recovery.message = last_error_.message;
            emit(recovery);
        }

        document_base_ = offset;
        assembly_base_ = offset;
        assembly_.assign(kMagic.begin(), kMagic.end());
        plan_.clear();
        plan_position_ = 0;
        recovery_mode_ = false;
        magic_match_ = 0;
        magic_candidate_ = 0;

        Event document;
        document.kind = EventKind::DocumentStart;
        document.offset = offset;
        emit(document);

        state_ = State::Prefix;
        needed_ = kFilePrefixSize;
    }

    void step_resync() {
        if (cursor_ >= chunk_.size()) {
            return;
        }

        for (std::size_t index = cursor_; index < chunk_.size(); ++index) {
            const std::uint64_t global_offset = chunk_base_ + index;
            const Byte value = chunk_[index];

            if (magic_match_ < kMagic.size() && value == kMagic[magic_match_]) {
                if (magic_match_ == 0) {
                    magic_candidate_ = global_offset;
                }
                ++magic_match_;
                if (magic_match_ == kMagic.size()) {
                    cursor_ = index + 1U;
                    accept_resync_magic(magic_candidate_);
                    return;
                }
            } else {
                magic_match_ = (value == kMagic[0]) ? 1U : 0U;
                magic_candidate_ = (magic_match_ == 1U) ? global_offset : 0U;
            }
        }
        cursor_ = chunk_.size();
    }

    void handle_eof() {
        if (stats_.bytes_fed == 0) {
            stats_.outcome = FinishOutcome::Empty;
            return;
        }

        if (state_ == State::Resync && !recovery_mode_ &&
            stats_.documents > 0 && document_end_ == stats_.bytes_fed) {
            finalize_outcome();
            return;
        }

        if (state_ == State::Resync && !recovery_mode_ &&
            stats_.bytes_fed > document_end_) {
            ParseError error;
            error.code = ErrorCode::TrailingData;
            error.offset = document_end_;
            error.field_end = stats_.bytes_fed;
            error.expected = document_end_;
            error.actual = stats_.bytes_fed;
            error.message = "trailing bytes after completed NITF document";
            fatal(error);
            finalize_outcome();
            return;
        }

        std::uint64_t expected_offset = stats_.bytes_fed;
        bool truncated = false;
        if (state_ == State::Magic && assembly_.size() < 9U) {
            expected_offset = assembly_base_ + assembly_.size();
            truncated = true;
        } else if (state_ == State::Prefix || state_ == State::FileHeader) {
            expected_offset = assembly_base_ + assembly_.size();
            truncated = assembly_.size() < needed_;
        } else if (state_ == State::SegmentHeader) {
            expected_offset = current_.header_offset + assembly_.size();
            truncated = assembly_.size() < current_.header_length;
        } else if (state_ == State::Data) {
            expected_offset = current_.data_offset + data_consumed_;
            truncated = data_consumed_ < current_.data_length;
        }

        if (truncated) {
            truncated_ = true;
            ParseError error;
            error.code = ErrorCode::Truncated;
            error.offset = expected_offset;
            error.field_end = stats_.bytes_fed;
            error.message = "stream ended before declared NITF structure was complete";
            ++stats_.error_count;
            Event event;
            event.kind = EventKind::Error;
            event.offset = expected_offset;
            event.error = error;
            handler_(event);
        }

        finalize_outcome();
    }

    void finalize_outcome() {
        if (truncated_) {
            stats_.outcome = FinishOutcome::Truncated;
        } else if (stats_.error_count > 0 && stats_.recovery_count > 0 &&
                   documents_completed_ > 0) {
            stats_.outcome = FinishOutcome::Recovered;
        } else if (stats_.error_count > 0) {
            stats_.outcome = FinishOutcome::Failed;
        } else if (documents_completed_ == 0) {
            stats_.outcome = FinishOutcome::Failed;
        } else if (stats_.segments[static_cast<std::size_t>(SegmentKind::Image)] == 0) {
            stats_.outcome = FinishOutcome::ZeroImage;
        } else {
            stats_.outcome = FinishOutcome::Complete;
        }
    }
};

Decoder::Decoder(EventHandler handler, Options options)
    : impl_(std::make_unique<Impl>(std::move(handler), std::move(options))) {}

Decoder::~Decoder() = default;

void Decoder::feed(std::span<const std::byte> chunk) {
    impl_->feed(chunk);
}

DecodeStats Decoder::finish() {
    return impl_->finish();
}

const DecodeStats& Decoder::stats() const noexcept {
    return impl_->stats();
}

} // namespace nitf
