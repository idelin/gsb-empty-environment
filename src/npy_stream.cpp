#include "npy_stream/npy_stream.hpp"

#include <cstdint>
#include <cstring>

namespace npy_stream {
namespace {

constexpr std::array<std::uint8_t, 6> kMagic = {0x93, 'N', 'U', 'M', 'P', 'Y'};

constexpr bool is_space(std::uint8_t byte) noexcept {
    return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\v' ||
           byte == '\f';
}

constexpr bool is_digit(std::uint8_t byte) noexcept {
    return byte >= '0' && byte <= '9';
}

constexpr bool is_word_char(std::uint8_t byte) noexcept {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
           is_digit(byte) || byte == '_';
}

bool checked_multiply(std::uint64_t left, std::uint64_t right,
                      std::uint64_t& result) noexcept {
    if (left != 0 && right > UINT64_MAX / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool decode_escape(std::uint8_t escaped, char& decoded) noexcept {
    switch (escaped) {
        case '\\':
        case '\'':
        case '"':
        case '/':
            decoded = static_cast<char>(escaped);
            return true;
        case 'n':
            decoded = '\n';
            return true;
        case 'r':
            decoded = '\r';
            return true;
        case 't':
            decoded = '\t';
            return true;
        case 'b':
            decoded = '\b';
            return true;
        case 'f':
            decoded = '\f';
            return true;
        case 'v':
            decoded = '\v';
            return true;
        case 'a':
            decoded = '\a';
            return true;
        case '0':
            decoded = '\0';
            return true;
        default:
            return false;
    }
}

bool equals_ignore_case(const char* text, std::uint8_t length,
                        const char* word) noexcept {
    const std::size_t word_length = std::strlen(word);
    if (static_cast<std::size_t>(length) != word_length) {
        return false;
    }
    for (std::size_t i = 0; i < word_length; ++i) {
        char a = text[i];
        char b = word[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool parse_decimal_digits(const char* text, std::size_t length, std::size_t& pos,
                          std::uint64_t& value) noexcept {
    bool any = false;
    value = 0;
    while (pos < length && is_digit(static_cast<std::uint8_t>(text[pos]))) {
        any = true;
        const std::uint64_t digit =
            static_cast<std::uint64_t>(text[pos] - '0');
        if (value > (UINT64_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
        ++pos;
    }
    return any;
}

Error parse_descriptor(const char* text, std::size_t length, ByteOrder& order,
                       char& kind, std::uint64_t& itemsize) noexcept {
    if (length == 0) {
        return Error::unsupported_dtype;
    }

    std::size_t pos = 0;
    order = ByteOrder::native;
    switch (text[pos]) {
        case '<':
            order = ByteOrder::little;
            ++pos;
            break;
        case '>':
            order = ByteOrder::big;
            ++pos;
            break;
        case '=':
            order = ByteOrder::native;
            ++pos;
            break;
        case '|':
            order = ByteOrder::not_applicable;
            ++pos;
            break;
        default:
            break;
    }

    if (pos >= length) {
        return Error::unsupported_dtype;
    }
    kind = text[pos++];

    std::uint64_t number = 0;
    bool has_number = false;
    if (pos < length && is_digit(static_cast<std::uint8_t>(text[pos]))) {
        has_number = parse_decimal_digits(text, length, pos, number);
        if (!has_number) {
            return Error::unsupported_dtype;
        }
    }

    switch (kind) {
        case 'b':
            if (!has_number || number != 1) {
                return Error::unsupported_dtype;
            }
            itemsize = 1;
            break;
        case 'i':
        case 'u':
            if (!has_number ||
                (number != 1 && number != 2 && number != 4 && number != 8)) {
                return Error::unsupported_dtype;
            }
            itemsize = number;
            break;
        case 'f':
            if (!has_number ||
                (number != 2 && number != 4 && number != 8 && number != 16)) {
                return Error::unsupported_dtype;
            }
            itemsize = number;
            break;
        case 'c':
            if (!has_number ||
                (number != 8 && number != 16 && number != 32)) {
                return Error::unsupported_dtype;
            }
            itemsize = number;
            break;
        case 'S':
        case 'V':
            if (!has_number) {
                return Error::unsupported_dtype;
            }
            itemsize = number;
            break;
        case 'U': {
            if (!has_number) {
                return Error::unsupported_dtype;
            }
            std::uint64_t bytes = 0;
            if (!checked_multiply(number, 4, bytes)) {
                return Error::unsupported_dtype;
            }
            itemsize = bytes;
            break;
        }
        case 'M':
        case 'm':
            if (!has_number) {
                return Error::unsupported_dtype;
            }
            if (pos != length) {
                if (text[pos] != '[' || length - pos < 2 ||
                    text[length - 1] != ']') {
                    return Error::unsupported_dtype;
                }
                for (std::size_t i = pos + 1; i + 1 < length; ++i) {
                    if (!is_word_char(static_cast<std::uint8_t>(text[i])) &&
                        text[i] != '-' && text[i] != '+') {
                        return Error::unsupported_dtype;
                    }
                }
                pos = length;
            }
            itemsize = number;
            break;
        default:
            return Error::unsupported_dtype;
    }

    if (pos != length) {
        return Error::unsupported_dtype;
    }
    return Error::none;
}

}  // namespace

const char* error_message(Error error) noexcept {
    switch (error) {
        case Error::none:
            return "no error";
        case Error::bad_magic:
            return "bad NPY magic";
        case Error::unsupported_version:
            return "unsupported NPY version";
        case Error::bad_header_length:
            return "bad header length";
        case Error::header_syntax:
            return "invalid dictionary literal syntax";
        case Error::key_too_long:
            return "dictionary key is too long";
        case Error::dtype_too_long:
            return "dtype descriptor is too long";
        case Error::duplicate_key:
            return "duplicate dictionary key";
        case Error::unknown_key:
            return "unknown dictionary key";
        case Error::missing_field:
            return "missing required dictionary field";
        case Error::unsupported_dtype:
            return "unsupported dtype descriptor";
        case Error::fortran_order_unsupported:
            return "fortran_order=true is unsupported";
        case Error::shape_overflow:
            return "shape dimension/product overflow";
        case Error::payload_size_overflow:
            return "payload byte count overflow";
        case Error::header_length_mismatch:
            return "header length does not match its newline terminator";
        case Error::too_many_dimensions:
            return "too many shape dimensions";
        case Error::slice_size_unsupported:
            return "row slice does not fit the 32 KiB scratch area";
        case Error::sink_aborted:
            return "callback aborted the stream";
        case Error::invalid_argument:
            return "invalid argument";
        case Error::incomplete_stream:
            return "stream ended in the middle of a frame";
    }
    return "unknown error";
}

Decoder::Decoder(std::uint64_t rows_per_slice) noexcept
    : rows_per_slice_(rows_per_slice == 0 ? 1 : rows_per_slice) {}

Decoder::Decoder(Callbacks callbacks, std::uint64_t rows_per_slice) noexcept
    : callbacks_(callbacks),
      rows_per_slice_(rows_per_slice == 0 ? 1 : rows_per_slice) {}

void Decoder::set_callbacks(Callbacks callbacks) noexcept {
    callbacks_ = callbacks;
}

Callbacks Decoder::callbacks() const noexcept {
    return callbacks_;
}

bool Decoder::set_rows_per_slice(std::uint64_t rows_per_slice) noexcept {
    if (error_ != Error::none || !at_frame_boundary()) {
        return false;
    }
    rows_per_slice_ = rows_per_slice == 0 ? 1 : rows_per_slice;
    return true;
}

std::uint64_t Decoder::rows_per_slice() const noexcept {
    return rows_per_slice_;
}

bool Decoder::set_slice_storage(std::uint8_t* storage,
                                std::size_t capacity) noexcept {
    if (!at_frame_boundary()) {
        return false;
    }
    if (storage == nullptr || capacity == 0) {
        external_slice_storage_ = nullptr;
        slice_storage_capacity_ = kSliceScratchBytes;
        return true;
    }
    external_slice_storage_ = storage;
    slice_storage_capacity_ = capacity;
    return true;
}

std::size_t Decoder::slice_storage_capacity() const noexcept {
    return slice_storage_capacity_;
}

bool Decoder::feed(std::span<const std::uint8_t> input) noexcept {
    return feed(input.data(), input.size());
}

bool Decoder::feed(std::span<const std::byte> input) noexcept {
    return feed(reinterpret_cast<const std::uint8_t*>(input.data()),
                input.size());
}

bool Decoder::feed(const std::uint8_t* data, std::size_t size) noexcept {
    if (error_ != Error::none) {
        return false;
    }
    if (data == nullptr && size != 0) {
        return fail(Error::invalid_argument);
    }

    while (size != 0 && error_ == Error::none) {
        if (phase_ == Phase::payload) {
            process_payload(data, size);
            continue;
        }

        const std::uint8_t byte = data[0];
        ++data;
        --size;
        ++bytes_consumed_;

        switch (phase_) {
            case Phase::magic:
                consume_magic(byte);
                break;
            case Phase::version:
                consume_version(byte);
                break;
            case Phase::header_length:
                consume_header_length(byte);
                break;
            case Phase::header:
                consume_header_byte(byte);
                break;
            case Phase::payload:
                break;
        }
    }
    return error_ == Error::none;
}

bool Decoder::finish() noexcept {
    if (error_ != Error::none) {
        return false;
    }
    if (at_frame_boundary()) {
        return true;
    }
    return fail(Error::incomplete_stream);
}

Error Decoder::error() const noexcept {
    return error_;
}

bool Decoder::ok() const noexcept {
    return error_ == Error::none;
}

bool Decoder::at_frame_boundary() const noexcept {
    return error_ == Error::none && !frame_active_ && phase_ == Phase::magic &&
           magic_index_ == 0;
}

std::uint64_t Decoder::frames_completed() const noexcept {
    return frames_completed_;
}

std::uint64_t Decoder::bytes_consumed() const noexcept {
    return bytes_consumed_;
}

std::uint64_t Decoder::scratch_bytes_used() const noexcept {
    return scratch_bytes_used_;
}

const FrameView* Decoder::current_frame() const noexcept {
    return frame_active_ ? &frame_ : nullptr;
}

void Decoder::reset() noexcept {
    reset_stream();
}

bool Decoder::fail(Error error) noexcept {
    error_ = error;
    return false;
}

void Decoder::reset_stream() noexcept {
    error_ = Error::none;
    bytes_consumed_ = 0;
    frames_completed_ = 0;
    scratch_bytes_used_ = 0;
    reset_frame_parser();
}

void Decoder::reset_frame_parser() noexcept {
    phase_ = Phase::magic;
    header_state_ = HeaderState::begin;
    magic_index_ = 0;
    version_ = 0;
    length_bytes_needed_ = 0;
    length_bytes_read_ = 0;
    length_buffer_.fill(0);
    header_length_ = 0;
    header_remaining_ = 0;

    key_.fill(0);
    key_length_ = 0;
    dtype_.fill(0);
    dtype_length_ = 0;
    fortran_word_.fill(0);
    fortran_word_length_ = 0;
    quote_ = 0;

    shape_.fill(0);
    ndim_ = 0;
    shape_dim_ = 0;
    shape_had_comma_ = false;

    key_seen_ = false;
    descr_seen_ = false;
    fortran_seen_ = false;
    shape_seen_ = false;
    has_descr_ = false;
    has_fortran_ = false;
    has_shape_ = false;
    fortran_order_ = false;

    frame_ = FrameView{};
    frame_active_ = false;
    payload_remaining_ = 0;
    payload_emitted_ = 0;
    rows_remaining_ = 0;
    rows_emitted_ = 0;
    pending_rows_ = 0;
    pending_target_ = 0;
    pending_fill_ = 0;
}

void Decoder::consume_magic(std::uint8_t byte) noexcept {
    if (byte != kMagic[magic_index_]) {
        fail(Error::bad_magic);
        return;
    }
    ++magic_index_;
    if (magic_index_ == kMagic.size()) {
        phase_ = Phase::version;
    }
}

void Decoder::consume_version(std::uint8_t byte) noexcept {
    if (byte != 1 && byte != 2 && byte != 3) {
        fail(Error::unsupported_version);
        return;
    }
    version_ = byte;
    length_bytes_needed_ = byte == 1 ? 2 : 4;
    length_bytes_read_ = 0;
    phase_ = Phase::header_length;
}

void Decoder::consume_header_length(std::uint8_t byte) noexcept {
    length_buffer_[length_bytes_read_++] = byte;
    if (length_bytes_read_ != length_bytes_needed_) {
        return;
    }

    header_length_ = 0;
    for (std::uint8_t i = 0; i < length_bytes_needed_; ++i) {
        header_length_ |=
            static_cast<std::uint64_t>(length_buffer_[i]) << (i * 8);
    }
    if (header_length_ == 0) {
        fail(Error::bad_header_length);
        return;
    }

    header_remaining_ = header_length_;
    header_state_ = HeaderState::begin;
    phase_ = Phase::header;
}

void Decoder::consume_header_byte(std::uint8_t byte) noexcept {
    --header_remaining_;
    if (byte == '\n') {
        if (header_remaining_ != 0) {
            fail(Error::header_length_mismatch);
            return;
        }
        if (header_state_ != HeaderState::after_dict) {
            fail(Error::header_syntax);
            return;
        }
        finalize_header();
        return;
    }

    if (header_remaining_ == 0) {
        fail(Error::header_length_mismatch);
        return;
    }
    parse_header_byte(byte);
}

void Decoder::parse_header_byte(std::uint8_t byte) noexcept {
    for (;;) {
        switch (header_state_) {
            case HeaderState::begin:
                if (is_space(byte)) {
                    return;
                }
                if (byte == '{') {
                    header_state_ = HeaderState::entry_or_end;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::entry_or_end:
                if (is_space(byte)) {
                    return;
                }
                if (byte == '}') {
                    header_state_ = HeaderState::after_dict;
                    return;
                }
                if (byte == '\'' || byte == '"') {
                    begin_key(byte);
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::key_body:
                if (byte == quote_) {
                    finish_key();
                    header_state_ = HeaderState::after_key;
                    return;
                }
                if (byte == '\\') {
                    header_state_ = HeaderState::key_escape;
                    return;
                }
                append_key(byte);
                return;

            case HeaderState::key_escape: {
                char decoded = '\0';
                if (!decode_escape(byte, decoded)) {
                    fail(Error::header_syntax);
                    return;
                }
                append_key(static_cast<std::uint8_t>(decoded));
                header_state_ = HeaderState::key_body;
                return;
            }

            case HeaderState::after_key:
                if (is_space(byte)) {
                    return;
                }
                if (byte == ':') {
                    begin_value();
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::descr_start:
                if (is_space(byte)) {
                    return;
                }
                if (byte == '\'' || byte == '"') {
                    quote_ = byte;
                    dtype_length_ = 0;
                    header_state_ = HeaderState::descr_body;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::descr_body:
                if (byte == quote_) {
                    if (dtype_length_ >= dtype_.size()) {
                        fail(Error::dtype_too_long);
                        return;
                    }
                    dtype_[dtype_length_] = '\0';
                    has_descr_ = true;
                    header_state_ = HeaderState::after_value;
                    return;
                }
                if (byte == '\\') {
                    header_state_ = HeaderState::descr_escape;
                    return;
                }
                append_dtype(byte);
                return;

            case HeaderState::descr_escape: {
                char decoded = '\0';
                if (!decode_escape(byte, decoded)) {
                    fail(Error::header_syntax);
                    return;
                }
                append_dtype(static_cast<std::uint8_t>(decoded));
                header_state_ = HeaderState::descr_body;
                return;
            }

            case HeaderState::fortran_start:
                if (is_space(byte)) {
                    return;
                }
                if (is_word_char(byte)) {
                    fortran_word_length_ = 0;
                    fortran_word_[fortran_word_length_++] =
                        static_cast<char>(byte);
                    header_state_ = HeaderState::fortran_word;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::fortran_word:
                if (is_word_char(byte)) {
                    if (fortran_word_length_ >= fortran_word_.size()) {
                        fail(Error::header_syntax);
                        return;
                    }
                    fortran_word_[fortran_word_length_++] =
                        static_cast<char>(byte);
                    return;
                }
                finish_fortran_word();
                if (error_ != Error::none) {
                    return;
                }
                header_state_ = HeaderState::after_value;
                continue;

            case HeaderState::shape_start:
                if (is_space(byte)) {
                    return;
                }
                if (byte == '(') {
                    ndim_ = 0;
                    shape_had_comma_ = false;
                    header_state_ = HeaderState::shape_after_open;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::shape_after_open:
                if (is_space(byte)) {
                    return;
                }
                if (byte == ')') {
                    has_shape_ = true;
                    header_state_ = HeaderState::after_value;
                    return;
                }
                if (is_digit(byte)) {
                    shape_dim_ = static_cast<std::uint64_t>(byte - '0');
                    header_state_ = HeaderState::shape_digits;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::shape_digits:
                if (is_digit(byte)) {
                    const std::uint64_t digit =
                        static_cast<std::uint64_t>(byte - '0');
                    if (shape_dim_ > (UINT64_MAX - digit) / 10) {
                        fail(Error::shape_overflow);
                        return;
                    }
                    shape_dim_ = shape_dim_ * 10 + digit;
                    return;
                }
                finish_shape_dimension();
                if (error_ != Error::none) {
                    return;
                }
                header_state_ = HeaderState::shape_after_digit;
                continue;

            case HeaderState::shape_after_digit:
                if (is_space(byte)) {
                    return;
                }
                if (byte == ',') {
                    shape_had_comma_ = true;
                    header_state_ = HeaderState::shape_after_comma;
                    return;
                }
                if (byte == ')') {
                    if (ndim_ == 1 && !shape_had_comma_) {
                        fail(Error::header_syntax);
                        return;
                    }
                    has_shape_ = true;
                    header_state_ = HeaderState::after_value;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::shape_after_comma:
                if (is_space(byte)) {
                    return;
                }
                if (is_digit(byte)) {
                    shape_dim_ = static_cast<std::uint64_t>(byte - '0');
                    header_state_ = HeaderState::shape_digits;
                    return;
                }
                if (byte == ')') {
                    has_shape_ = true;
                    header_state_ = HeaderState::after_value;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::after_value:
                if (is_space(byte)) {
                    return;
                }
                if (byte == ',') {
                    header_state_ = HeaderState::after_entry;
                    return;
                }
                if (byte == '}') {
                    header_state_ = HeaderState::after_dict;
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::after_entry:
                if (is_space(byte)) {
                    return;
                }
                if (byte == '}') {
                    header_state_ = HeaderState::after_dict;
                    return;
                }
                if (byte == '\'' || byte == '"') {
                    begin_key(byte);
                    return;
                }
                fail(Error::header_syntax);
                return;

            case HeaderState::after_dict:
                if (is_space(byte)) {
                    return;
                }
                fail(Error::header_syntax);
                return;
        }
    }
}

void Decoder::begin_key(std::uint8_t quote) noexcept {
    quote_ = quote;
    key_length_ = 0;
    key_seen_ = true;
    header_state_ = HeaderState::key_body;
}

void Decoder::append_key(std::uint8_t byte) noexcept {
    if (key_length_ >= key_.size()) {
        fail(Error::key_too_long);
        return;
    }
    key_[key_length_++] = static_cast<char>(byte);
}

void Decoder::append_dtype(std::uint8_t byte) noexcept {
    if (dtype_length_ >= dtype_.size()) {
        fail(Error::dtype_too_long);
        return;
    }
    dtype_[dtype_length_++] = static_cast<char>(byte);
}

void Decoder::finish_key() noexcept {
    if (!key_seen_) {
        fail(Error::header_syntax);
    }
}

void Decoder::begin_value() noexcept {
    if (!key_seen_) {
        fail(Error::header_syntax);
        return;
    }

    const bool is_descr =
        key_length_ == 5 && std::memcmp(key_.data(), "descr", 5) == 0;
    const bool is_fortran =
        key_length_ == 13 &&
        std::memcmp(key_.data(), "fortran_order", 13) == 0;
    const bool is_shape =
        key_length_ == 5 && std::memcmp(key_.data(), "shape", 5) == 0;

    if (is_descr) {
        if (descr_seen_) {
            fail(Error::duplicate_key);
            return;
        }
        descr_seen_ = true;
        header_state_ = HeaderState::descr_start;
    } else if (is_fortran) {
        if (fortran_seen_) {
            fail(Error::duplicate_key);
            return;
        }
        fortran_seen_ = true;
        header_state_ = HeaderState::fortran_start;
    } else if (is_shape) {
        if (shape_seen_) {
            fail(Error::duplicate_key);
            return;
        }
        shape_seen_ = true;
        header_state_ = HeaderState::shape_start;
    } else {
        fail(Error::unknown_key);
    }
}

void Decoder::finish_fortran_word() noexcept {
    if (equals_ignore_case(fortran_word_.data(), fortran_word_length_, "true") ||
        (fortran_word_length_ == 1 && fortran_word_[0] == '1')) {
        fortran_order_ = true;
    } else if (equals_ignore_case(fortran_word_.data(),
                                  fortran_word_length_, "false") ||
               (fortran_word_length_ == 1 && fortran_word_[0] == '0')) {
        fortran_order_ = false;
    } else {
        fail(Error::header_syntax);
        return;
    }
    has_fortran_ = true;
}

void Decoder::finish_shape_dimension() noexcept {
    if (ndim_ >= shape_.size()) {
        fail(Error::too_many_dimensions);
        return;
    }
    shape_[ndim_++] = shape_dim_;
}

void Decoder::finalize_header() noexcept {
    if (!has_descr_) {
        fail(Error::missing_field);
        return;
    }
    if (!has_fortran_) {
        fail(Error::missing_field);
        return;
    }
    if (!has_shape_) {
        fail(Error::missing_field);
        return;
    }
    if (fortran_order_) {
        fail(Error::fortran_order_unsupported);
        return;
    }
    compute_layout();
    if (error_ != Error::none) {
        return;
    }
    begin_payload();
}

void Decoder::compute_layout() noexcept {
    ByteOrder order = ByteOrder::native;
    char kind = '\0';
    std::uint64_t itemsize = 0;
    const Error dtype_error =
        parse_descriptor(dtype_.data(), dtype_length_, order, kind, itemsize);
    if (dtype_error != Error::none) {
        fail(dtype_error);
        return;
    }

    bool has_zero = false;
    for (std::uint32_t i = 0; i < ndim_; ++i) {
        if (shape_[i] == 0) {
            has_zero = true;
            break;
        }
    }

    std::uint64_t elements = 1;
    if (has_zero) {
        elements = 0;
    } else {
        for (std::uint32_t i = 0; i < ndim_; ++i) {
            std::uint64_t product = 0;
            if (!checked_multiply(elements, shape_[i], product)) {
                fail(Error::shape_overflow);
                return;
            }
            elements = product;
        }
    }
    if (ndim_ == 0) {
        elements = 1;
    }

    std::uint64_t payload_bytes = 0;
    if (!checked_multiply(elements, itemsize, payload_bytes)) {
        fail(Error::payload_size_overflow);
        return;
    }

    std::uint64_t rows = 1;
    std::uint64_t row_bytes = itemsize;
    if (ndim_ != 0) {
        rows = shape_[0];
        row_bytes = itemsize;
        for (std::uint32_t i = 1; i < ndim_; ++i) {
            std::uint64_t product = 0;
            if (!checked_multiply(row_bytes, shape_[i], product)) {
                fail(Error::payload_size_overflow);
                return;
            }
            row_bytes = product;
        }
    }

    const std::uint64_t slice_rows =
        rows < rows_per_slice_ ? rows : rows_per_slice_;
    std::uint64_t slice_bytes = 0;
    if (!checked_multiply(slice_rows, row_bytes, slice_bytes)) {
        fail(Error::payload_size_overflow);
        return;
    }
    if (slice_bytes > slice_storage_capacity_) {
        fail(Error::slice_size_unsupported);
        return;
    }

    frame_.header_bytes = header_length_;
    frame_.payload_bytes = payload_bytes;
    frame_.element_count = elements;
    frame_.rows = rows;
    frame_.row_bytes = row_bytes;
    frame_.rows_per_slice = rows_per_slice_;
    frame_.itemsize = itemsize;
    frame_.ndim = ndim_;
    frame_.version = version_;
    frame_.frame_index = frames_completed_;
    frame_.byte_order = order;
    frame_.dtype_kind = kind;
    frame_.fortran_order = false;
    frame_.shape_data = shape_.data();
    frame_.dtype_text = dtype_.data();
    frame_.dtype_length = static_cast<std::uint16_t>(dtype_length_);
}

void Decoder::begin_payload() noexcept {
    frame_active_ = true;
    payload_remaining_ = frame_.payload_bytes;
    payload_emitted_ = 0;
    rows_remaining_ = frame_.rows;
    rows_emitted_ = 0;
    pending_rows_ = 0;
    pending_target_ = 0;
    pending_fill_ = 0;

    if (callbacks_.on_frame_begin != nullptr &&
        !callbacks_.on_frame_begin(callbacks_.context, frame_)) {
        fail(Error::sink_aborted);
        return;
    }

    if (payload_remaining_ == 0) {
        finish_frame();
        return;
    }
    phase_ = Phase::payload;
}

void Decoder::process_payload(const std::uint8_t*& data,
                              std::size_t& size) noexcept {
    while (size != 0 && payload_remaining_ != 0 && error_ == Error::none) {
        const std::uint64_t slice_rows =
            rows_remaining_ < rows_per_slice_ ? rows_remaining_
                                              : rows_per_slice_;
        const std::uint64_t target =
            slice_rows * frame_.row_bytes;  // checked during header validation

        if (pending_fill_ == 0 && target != 0 && size >= target) {
            emit_slice(data, static_cast<std::size_t>(target), slice_rows);
            data += target;
            size -= static_cast<std::size_t>(target);
            bytes_consumed_ += target;
            payload_remaining_ -= target;
            payload_emitted_ += target;
            rows_remaining_ -= slice_rows;
            rows_emitted_ += slice_rows;
            if (error_ != Error::none) {
                return;
            }
            continue;
        }

        if (pending_fill_ == 0) {
            pending_target_ = target;
            pending_rows_ = slice_rows;
        }

        const std::uint64_t room = pending_target_ - pending_fill_;
        const std::size_t take = static_cast<std::size_t>(
            size < room ? size : room);
        std::memcpy(slice_storage() + pending_fill_, data, take);
        pending_fill_ += take;
        if (pending_fill_ > scratch_bytes_used_) {
            scratch_bytes_used_ = pending_fill_;
        }
        data += take;
        size -= take;
        bytes_consumed_ += take;
        payload_remaining_ -= take;

        if (pending_fill_ == pending_target_) {
            emit_slice(slice_storage(), static_cast<std::size_t>(pending_target_),
                       pending_rows_);
            if (error_ != Error::none) {
                return;
            }
            payload_emitted_ += pending_target_;
            rows_remaining_ -= pending_rows_;
            rows_emitted_ += pending_rows_;
            pending_fill_ = 0;
            pending_target_ = 0;
            pending_rows_ = 0;
        }
    }

    if (payload_remaining_ == 0 && error_ == Error::none) {
        finish_frame();
    }
}

void Decoder::emit_slice(const std::uint8_t* data, std::size_t size,
                         std::uint64_t row_count) noexcept {
    if (callbacks_.on_slice == nullptr) {
        return;
    }
    SliceView view{};
    view.data = data;
    view.size = size;
    view.row_begin = rows_emitted_;
    view.row_count = row_count;
    view.byte_offset = payload_emitted_;
    view.final_slice = payload_emitted_ + size == frame_.payload_bytes;
    if (!callbacks_.on_slice(callbacks_.context, frame_, view)) {
        fail(Error::sink_aborted);
    }
}

void Decoder::finish_frame() noexcept {
    if (callbacks_.on_frame_end != nullptr &&
        !callbacks_.on_frame_end(callbacks_.context, frame_)) {
        fail(Error::sink_aborted);
        return;
    }
    ++frames_completed_;
    reset_frame_parser();
}

}  // namespace npy_stream
