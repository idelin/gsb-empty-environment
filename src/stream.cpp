#include "bufr_stream/bufr.hpp"

#include "parser_internal.hpp"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace bufr {

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "none";
    case ErrorCode::EmptyStream: return "empty_stream";
    case ErrorCode::TruncatedStream: return "truncated_stream";
    case ErrorCode::BadMagic: return "bad_magic";
    case ErrorCode::UnsupportedEdition: return "unsupported_edition";
    case ErrorCode::InvalidSectionLength: return "invalid_section_length";
    case ErrorCode::LengthMismatch: return "length_mismatch";
    case ErrorCode::UndefinedDescriptor: return "undefined_descriptor";
    case ErrorCode::InvalidDescriptor: return "invalid_descriptor";
    case ErrorCode::UnsupportedOperator: return "unsupported_operator";
    case ErrorCode::InvalidOperator: return "invalid_operator";
    case ErrorCode::InvalidReplicationCount: return "invalid_replication_count";
    case ErrorCode::TruncatedData: return "truncated_data";
    case ErrorCode::BadTailMarker: return "bad_tail_marker";
    case ErrorCode::CompressedReplicationMismatch: return "compressed_replication_mismatch";
    case ErrorCode::TemplateLimitExceeded: return "template_limit_exceeded";
    case ErrorCode::MessageTooLarge: return "message_too_large";
    case ErrorCode::InternalError: return "internal_error";
    }
    return "unknown";
}

EventSink::~EventSink() = default;
void EventSink::message_start(const MessageInfo&) {}
void EventSink::field(const Field&) {}
void EventSink::message_end(const MessageInfo&) {}
void EventSink::error(const DecodeError&, std::uint64_t) {}

void CollectingSink::message_start(const MessageInfo& info) {
    current_message_ = Message{};
    current_message_.info = info;
    current_message_.zero_subsets = info.subset_count == 0;
    message_active_ = true;
}

void CollectingSink::field(const Field& field) {
    if (!message_active_) return;
    Field stored = field;
    stored.name = string_pool.emplace_back(field.name);
    stored.unit = string_pool.emplace_back(field.unit);
    if (current_message_.subsets.size() <= field.subset) {
        current_message_.subsets.resize(static_cast<std::size_t>(field.subset) + 1);
    }
    Subset& subset = current_message_.subsets[field.subset];
    subset.index = field.subset;
    subset.fields.push_back(std::move(stored));
}

void CollectingSink::message_end(const MessageInfo& info) {
    if (!message_active_) return;
    current_message_.info = info;
    messages.push_back(std::move(current_message_));
    current_message_ = Message{};
    message_active_ = false;
}

void CollectingSink::error(const DecodeError& error, std::uint64_t) {
    errors.push_back(error);
    current_message_ = Message{};
    message_active_ = false;
}

namespace {

std::uint32_t read_u24(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 16) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[2]);
}

std::size_t find_magic(const std::uint8_t* data, std::size_t size, std::size_t from = 0) {
    if (from >= size) return std::string::npos;
    for (std::size_t i = from; i + 4 <= size; ++i) {
        if (data[i] == 'B' && data[i + 1] == 'U' && data[i + 2] == 'F' && data[i + 3] == 'R') {
            return i;
        }
    }
    return std::string::npos;
}

std::string format_double(double value) {
    std::ostringstream out;
    out << std::setprecision(17) << value;
    return out.str();
}

} // namespace

std::string canonical_message(const Message& message) {
    std::ostringstream out;
    out << "message marker=" << message.info.marker_offset
        << " edition=" << message.info.edition
        << " total=" << message.info.total_length
        << " subsets=" << message.info.subset_count
        << " compressed=" << (message.info.compressed ? 1 : 0)
        << " zero=" << (message.zero_subsets ? 1 : 0) << '\n';
    for (const SectionInfo& section : message.info.sections) {
        out << "section " << static_cast<unsigned>(section.number)
            << " offset=" << section.offset << " length=" << section.length << '\n';
    }
    for (const DescriptorInfo& descriptor : message.info.root_descriptors) {
        out << "descriptor code=" << descriptor.code
            << " offset=" << descriptor.offset
            << " fxy=" << static_cast<unsigned>(descriptor.f) << ','
            << static_cast<unsigned>(descriptor.x) << ','
            << static_cast<unsigned>(descriptor.y) << '\n';
    }
    for (const Subset& subset : message.subsets) {
        out << "subset " << subset.index << '\n';
        for (const Field& field : subset.fields) {
            out << "field occurrence=" << field.occurrence
                << " descriptor=" << field.descriptor
                << " subset=" << field.subset
                << " width=" << field.width_bits
                << " scale=" << field.scale
                << " reference=" << field.reference
                << " raw=" << field.raw
                << " missing=" << (field.missing ? 1 : 0)
                << " compressed=" << (field.compressed ? 1 : 0)
                << " bit_offset=" << field.bit_offset
                << " value=" << (field.missing ? "missing" : format_double(field.value))
                << " name=" << field.name
                << " unit=" << field.unit << '\n';
        }
    }
    return out.str();
}

std::string canonical_result(const DecodeResult& result) {
    std::ostringstream out;
    out << "report bytes=" << result.report.bytes_fed
        << " messages=" << result.report.messages
        << " zero=" << result.report.zero_subset_messages
        << " errors=" << result.report.error_count
        << " status=" << static_cast<int>(result.report.status) << '\n';
    for (const DecodeError& error : result.errors) {
        out << "error code=" << error_code_name(error.code)
            << " offset=" << error.offset
            << " expected=" << error.expected_offset
            << " message=" << error.message << '\n';
    }
    for (const Message& message : result.messages) {
        out << canonical_message(message);
    }
    return out.str();
}

struct StreamDecoder::Impl {
    Impl(TableRegistry& tables, EventSink& sink, DecodeOptions options)
        : tables_(tables), sink_(sink), options_(options) {}

    void feed(std::span<const std::byte> chunk) {
        if (finished_) return;
        report_.bytes_fed += chunk.size();
        if (!chunk.empty()) {
            const auto* bytes = reinterpret_cast<const std::uint8_t*>(chunk.data());
            buffer_.insert(buffer_.end(), bytes, bytes + chunk.size());
        }
        pump();
    }

    StreamReport finish() {
        if (finished_) return report_;
        pump();
        finished_ = true;
        bool final_truncated = false;

        const std::size_t available = buffer_.size() - start_;
        const std::uint8_t* data = buffer_.data() + start_;
        if (available > 0) {
            if (available >= 4 && std::memcmp(data, "BUFR", 4) == 0) {
                if (available < 8) {
                    add_final_error(DecodeError{ErrorCode::TruncatedStream, base_offset_ + available,
                                               base_offset_ + 8,
                                               "Truncated BUFR indicator section"});
                } else {
                    const std::uint32_t total = read_u24(data + 4);
                    if (available < total) {
                        final_truncated = true;
                        add_final_error(DecodeError{
                            ErrorCode::TruncatedStream, base_offset_ + available,
                            base_offset_ + total,
                            "Truncated BUFR message: expected " + std::to_string(total) +
                                " bytes, received " + std::to_string(available)});
                    }
                }
            } else {
                add_final_error(DecodeError{ErrorCode::BadMagic, base_offset_, 0,
                                           "Trailing stream bytes do not begin with BUFR"});
            }
        }

        if (final_truncated) report_.status = StreamReport::Status::Truncated;
        else if (!report_.errors.empty()) report_.status = StreamReport::Status::Failed;
        else if (report_.messages == 0) report_.status = StreamReport::Status::Empty;
        else if (report_.zero_subset_messages == report_.messages)
            report_.status = StreamReport::Status::ZeroSubsets;
        else report_.status = StreamReport::Status::Ok;
        return report_;
    }

    void pump() {
        while (true) {
            if (start_ == buffer_.size()) {
                buffer_.clear();
                start_ = 0;
                return;
            }
            const std::size_t available = buffer_.size() - start_;
            const std::uint8_t* data = buffer_.data() + start_;
            const std::size_t magic = find_magic(data, available);

            if (magic == std::string::npos) {
                discard_tail_but_last(3);
                return;
            }
            if (magic != 0) {
                start_ += magic;
                base_offset_ += magic;
                continue;
            }
            if (available < 8) return;

            const std::uint32_t total = read_u24(data + 4);
            const std::uint8_t edition = data[7];
            if (edition != 4) {
                handle_error(DecodeError{ErrorCode::UnsupportedEdition, base_offset_ + 7, 0,
                                         "Only BUFR edition 4 is supported"});
                continue;
            }
            if (total < 46U) {
                handle_error(DecodeError{ErrorCode::LengthMismatch, base_offset_ + 4, 0,
                                         "Declared BUFR total length is too small"});
                continue;
            }
            if (static_cast<std::uint64_t>(total) > options_.max_message_bytes) {
                handle_error(DecodeError{ErrorCode::MessageTooLarge, base_offset_ + 4, 0,
                                         "Declared message exceeds configured limit"});
                continue;
            }
            if (available < total) return;

            std::span<const std::uint8_t> message(data, total);
            detail::DecodeOutcome outcome =
                detail::decode_message(message, base_offset_, tables_, sink_, options_);
            if (outcome.error.code == ErrorCode::None) {
                ++report_.messages;
                if (outcome.zero_subsets) ++report_.zero_subset_messages;
                start_ += total;
                base_offset_ += total;
                maybe_compact();
                continue;
            }

            std::size_t search_from = 1;
            if (outcome.error.offset >= base_offset_) {
                search_from = static_cast<std::size_t>(outcome.error.offset - base_offset_);
            }
            search_from = std::min(search_from, available);
            handle_error(outcome.error, search_from);
        }
    }

    void handle_error(const DecodeError& error, std::size_t search_from = 1) {
        ++report_.error_count;
        report_.errors.push_back(error);

        const std::size_t available = buffer_.size() - start_;
        const std::uint8_t* data = buffer_.data() + start_;
        const std::size_t next_magic = find_magic(data, available, search_from);
        const std::uint64_t recovery =
            next_magic == std::string::npos ? std::numeric_limits<std::uint64_t>::max()
                                            : base_offset_ + next_magic;
        sink_.error(error, recovery);

        if (next_magic == std::string::npos) {
            discard_tail_but_last(3);
        } else {
            start_ += next_magic;
            base_offset_ += next_magic;
        }
    }

    void add_final_error(const DecodeError& error) {
        ++report_.error_count;
        report_.errors.push_back(error);
        sink_.error(error, std::numeric_limits<std::uint64_t>::max());
    }

    void discard_tail_but_last(std::size_t keep) {
        const std::size_t available = buffer_.size() - start_;
        keep = std::min(keep, available);
        const std::size_t discard = available - keep;
        start_ += discard;
        base_offset_ += discard;
        maybe_compact();
    }

    void maybe_compact() {
        if (start_ < (1U << 16) && start_ <= buffer_.size() / 2) return;
        compact_buffer();
    }

    void compact_buffer() {
        if (start_ == 0) {
            if (buffer_.capacity() > (1U << 20) && buffer_.size() < buffer_.capacity() / 4) {
                std::vector<std::uint8_t> shrunk(buffer_);
                buffer_.swap(shrunk);
            }
            return;
        }
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(start_));
        start_ = 0;
        if (buffer_.capacity() > (1U << 20) && buffer_.size() < buffer_.capacity() / 4) {
            std::vector<std::uint8_t> shrunk(buffer_);
            buffer_.swap(shrunk);
        }
    }

    TableRegistry& tables_;
    EventSink& sink_;
    DecodeOptions options_;
    std::vector<std::uint8_t> buffer_;
    std::size_t start_ = 0;
    std::uint64_t base_offset_ = 0;
    StreamReport report_;
    bool finished_ = false;
};

StreamDecoder::StreamDecoder(TableRegistry& tables, EventSink& sink, DecodeOptions options)
    : impl_(std::make_unique<Impl>(tables, sink, options)) {}

StreamDecoder::~StreamDecoder() = default;

void StreamDecoder::feed(std::span<const std::byte> chunk) {
    impl_->feed(chunk);
}

StreamReport StreamDecoder::finish() {
    return impl_->finish();
}

const StreamReport& StreamDecoder::report() const noexcept {
    return impl_->report_;
}

DecodeResult decode_all(std::span<const std::byte> data, TableRegistry& tables,
                       DecodeOptions options) {
    CollectingSink sink;
    StreamDecoder decoder(tables, sink, options);
    decoder.feed(data);
    StreamReport report = decoder.finish();
    DecodeResult result;
    result.report = std::move(report);
    result.messages = std::move(sink.messages);
    result.errors = std::move(sink.errors);
    result.string_pool = std::move(sink.string_pool);
    return result;
}

} // namespace bufr
