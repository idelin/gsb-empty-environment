#include "grib2/stream_parser.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <utility>

namespace grib2 {

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "None";
    case ErrorCode::InvalidMagic: return "InvalidMagic";
    case ErrorCode::UnsupportedEdition: return "UnsupportedEdition";
    case ErrorCode::InvalidDeclaredLength: return "InvalidDeclaredLength";
    case ErrorCode::LengthTerminatorMismatch: return "LengthTerminatorMismatch";
    case ErrorCode::InvalidSectionLength: return "InvalidSectionLength";
    case ErrorCode::InvalidSectionNumber: return "InvalidSectionNumber";
    case ErrorCode::InvalidSectionOrder: return "InvalidSectionOrder";
    case ErrorCode::InvalidBitmapIndicator: return "InvalidBitmapIndicator";
    case ErrorCode::MissingPreviousBitmap: return "MissingPreviousBitmap";
    case ErrorCode::BitmapLengthMismatch: return "BitmapLengthMismatch";
    case ErrorCode::InvalidGridDefinition: return "InvalidGridDefinition";
    case ErrorCode::InvalidProductDefinition: return "InvalidProductDefinition";
    case ErrorCode::InvalidDataRepresentation: return "InvalidDataRepresentation";
    case ErrorCode::UnsupportedDataTemplate: return "UnsupportedDataTemplate";
    case ErrorCode::InvalidBitWidth: return "InvalidBitWidth";
    case ErrorCode::InvalidValueCount: return "InvalidValueCount";
    case ErrorCode::TruncatedStream: return "TruncatedStream";
    case ErrorCode::TruncatedPayload: return "TruncatedPayload";
    case ErrorCode::AllocationFailure: return "AllocationFailure";
    }
    return "Unknown";
}

namespace {

constexpr std::size_t kInputBlockBytes = 64U * 1024U;
constexpr std::size_t kValueBatchSize = 4096U;
constexpr std::uint8_t kTerminatorByte = 0x37U;
constexpr std::uint64_t kMinMessageLength = 20U;

std::uint16_t read_be16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[0]) << 8) | bytes[1]);
}

std::uint32_t read_be32(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           static_cast<std::uint32_t>(bytes[3]);
}

std::uint64_t read_be64(const std::uint8_t* bytes) noexcept {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | bytes[i];
    }
    return value;
}

std::int16_t read_be_i16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::int16_t>(read_be16(bytes));
}

std::int32_t read_be_i32(const std::uint8_t* bytes) noexcept {
    return static_cast<std::int32_t>(read_be32(bytes));
}

float read_be_f32(const std::uint8_t* bytes) noexcept {
    const std::uint32_t bits = read_be32(bytes);
    float value = 0.0F;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool is_terminator(const std::uint8_t* bytes) noexcept {
    return bytes[0] == kTerminatorByte && bytes[1] == kTerminatorByte &&
           bytes[2] == kTerminatorByte && bytes[3] == kTerminatorByte;
}

std::uint32_t count_set_bits(const std::vector<std::uint8_t>& bitmap,
                             std::uint32_t point_count) noexcept {
    std::uint32_t result = 0;
    for (std::uint32_t point = 0; point < point_count; ++point) {
        const std::uint8_t byte = bitmap[point >> 3];
        const unsigned shift = 7U - (point & 7U);
        if ((byte & (static_cast<std::uint8_t>(1U << shift))) != 0) {
            ++result;
        }
    }
    return result;
}

struct BitAccumulator {
    std::uint64_t word = 0;
    unsigned valid_bits = 0;

    void push_byte(std::uint8_t byte) noexcept {
        word = (word << 8) | byte;
        valid_bits += 8U;
    }

    bool read_value(std::uint32_t width, std::uint64_t& value) noexcept {
        if (width == 0 || valid_bits < width) {
            return false;
        }
        const unsigned shift = valid_bits - width;
        const std::uint64_t mask = (width == 64U) ? ~std::uint64_t{0}
                                                    : ((std::uint64_t{1} << width) - 1U);
        value = (word >> shift) & mask;
        valid_bits -= static_cast<unsigned>(width);
        if (valid_bits == 0) {
            word = 0;
        } else {
            word &= (std::uint64_t{1} << valid_bits) - 1U;
        }
        return true;
    }
};

enum class ParserState {
    Indicator,
    SectionHeader,
    SectionPayload
};

enum class OrderPhase {
    ExpectSection1,
    AfterSection1,
    ExpectSection3,
    ExpectSection4,
    ExpectSection5,
    ExpectSection6,
    ExpectSection7,
    AfterSection7
};

}  // namespace

struct Grib2StreamParser::Impl {
    explicit Impl(EventObserver* observer) : observer_(observer) {}

    EventObserver* observer_;

    std::vector<std::uint8_t> rx_;
    std::size_t cursor_ = 0;
    std::uint64_t base_offset_ = 0;
    std::uint64_t bytes_ingested_ = 0;
    std::uint64_t messages_completed_ = 0;

    GribError error_;
    bool failed_ = false;

    ParserState state_ = ParserState::Indicator;
    OrderPhase order_phase_ = OrderPhase::ExpectSection1;

    std::uint32_t message_index_ = 0;
    std::uint64_t message_start_ = 0;
    std::uint64_t declared_length_ = 0;
    std::uint64_t declared_end_ = 0;

    std::uint32_t dataset_count_ = 0;
    std::uint32_t current_group_ = kNoGroup;
    bool header_reuses_grid_ = false;

    SectionInfo section_;
    std::uint64_t section_start_ = 0;
    std::uint64_t section_end_ = 0;
    std::size_t header_index_ = 0;

    IdentificationInfo identification_;
    GridDefinitionInfo grid_;
    ProductDefinitionInfo product_;
    DataRepresentationInfo representation_;
    BitmapInfo bitmap_;

    bool has_identification_ = false;
    bool has_grid_ = false;
    bool has_product_ = false;
    bool has_representation_ = false;
    std::uint64_t representation_section_offset_ = 0;

    std::vector<std::uint8_t> embedded_bitmap_;
    std::uint32_t embedded_grid_points_ = 0;
    std::uint32_t embedded_valid_points_ = 0;
    bool bitmap_active_ = false;
    const std::vector<std::uint8_t>* active_bitmap_ = nullptr;
    std::uint32_t bitmap_cursor_bit_ = 0;

    bool bitmap_indicator_seen_ = false;
    std::uint64_t bitmap_expected_bytes_ = 0;

    BitAccumulator bit_reader_;
    std::uint32_t bit_width_ = 0;
    std::uint32_t expected_values_ = 0;
    std::uint32_t decoded_values_ = 0;
    std::uint32_t sequential_index_ = 0;
    double reference_value_ = 0.0;
    double value_scale_ = 1.0;
    bool identity_packing_ = false;

    GridValueBatch batch_;

    GribError report_error(ErrorCode code, std::uint64_t offset, std::string message,
                           std::uint64_t related_offset = kInvalidOffset) {
        failed_ = true;
        error_ = GribError{code, offset, related_offset, std::move(message)};
        return error_;
    }

    bool fail(ErrorCode code, std::uint64_t offset, std::string message,
              std::uint64_t related_offset = kInvalidOffset) {
        report_error(code, offset, std::move(message), related_offset);
        return false;
    }

    GribError feed(std::span<const std::uint8_t> data) {
        if (failed_) {
            return error_;
        }
        if (data.empty()) {
            return {};
        }

        bytes_ingested_ += static_cast<std::uint64_t>(data.size());
        try {
            for (std::size_t offset = 0; offset < data.size();) {
                const std::size_t block_size =
                    std::min(kInputBlockBytes, data.size() - offset);
                rx_.insert(rx_.end(), data.data() + offset,
                           data.data() + offset + block_size);
                offset += block_size;

                pump();
                compact_consumed();
                if (failed_) {
                    return error_;
                }
            }
        } catch (const std::bad_alloc&) {
            fail(ErrorCode::AllocationFailure, bytes_ingested_,
                 "out of memory while buffering GRIB2 stream state");
            return error_;
        } catch (const std::exception& exception) {
            fail(ErrorCode::TruncatedStream, bytes_ingested_,
                 std::string("unexpected parser failure: ") + exception.what());
            return error_;
        }
        return {};
    }

    GribError finish() {
        if (failed_) {
            return error_;
        }
        try {
            pump();
            if (failed_) {
                return error_;
            }
            if (state_ != ParserState::Indicator || !rx_.empty()) {
                const ErrorCode truncation_code =
                    (state_ == ParserState::SectionPayload) ? ErrorCode::TruncatedPayload
                                                            : ErrorCode::TruncatedStream;
                fail(truncation_code, bytes_ingested_,
                     "unexpected end of stream before a complete GRIB2 section or terminator");
                return error_;
            }
        } catch (const std::bad_alloc&) {
            fail(ErrorCode::AllocationFailure, bytes_ingested_,
                 "out of memory while finishing GRIB2 stream");
            return error_;
        } catch (const std::exception& exception) {
            fail(ErrorCode::TruncatedStream, bytes_ingested_,
                 std::string("unexpected parser failure: ") + exception.what());
            return error_;
        }
        return {};
    }

    void compact_consumed() {
        std::size_t preserve_index = cursor_;
        if (state_ == ParserState::SectionPayload &&
            (section_.number == 1 || section_.number == 3 || section_.number == 4 ||
             section_.number == 5)) {
            preserve_index = header_index_;
        }
        if (preserve_index > rx_.size()) {
            preserve_index = rx_.size();
        }
        if (preserve_index == 0) {
            return;
        }
        rx_.erase(rx_.begin(),
                  rx_.begin() + static_cast<std::ptrdiff_t>(preserve_index));
        base_offset_ += static_cast<std::uint64_t>(preserve_index);
        cursor_ = (cursor_ >= preserve_index) ? cursor_ - preserve_index : 0;
        header_index_ = (header_index_ >= preserve_index) ? header_index_ - preserve_index : 0;
    }

    std::uint64_t current_offset() const noexcept {
        return base_offset_ + static_cast<std::uint64_t>(cursor_);
    }

    void pump() {
        while (!failed_) {
            bool made_progress = false;
            if (state_ == ParserState::Indicator) {
                made_progress = parse_indicator();
            } else if (state_ == ParserState::SectionHeader) {
                made_progress = parse_section_header();
            } else {
                made_progress = parse_section_payload();
            }
            if (!made_progress) {
                break;
            }
        }
    }

    bool parse_indicator() {
        const std::uint64_t position = current_offset();
        const std::size_t available = rx_.size() - cursor_;
        if (available == 0) {
            return false;
        }

        static constexpr std::uint8_t magic[4] = {'G', 'R', 'I', 'B'};
        const std::size_t magic_checked = std::min<std::size_t>(4, available);
        for (std::size_t i = 0; i < magic_checked; ++i) {
            if (rx_[cursor_ + i] != magic[i]) {
                fail(ErrorCode::InvalidMagic, position + i,
                     "invalid GRIB2 magic; expected 'GRIB'");
                return false;
            }
        }

        if (available < 16) {
            if (available >= 8 && rx_[cursor_ + 7] != 2) {
                fail(ErrorCode::UnsupportedEdition, position + 7,
                     "only GRIB edition 2 is supported");
            }
            return false;
        }

        const std::uint8_t* header = rx_.data() + cursor_;
        if (header[7] != 2) {
            fail(ErrorCode::UnsupportedEdition, position + 7,
                 "only GRIB edition 2 is supported");
            return false;
        }

        const std::uint64_t declared_length = read_be64(header + 8);
        if (declared_length < kMinMessageLength) {
            fail(ErrorCode::InvalidDeclaredLength, position + 8,
                 "declared GRIB2 total length is smaller than section 0 plus section 8");
            return false;
        }
        if (declared_length > std::numeric_limits<std::uint64_t>::max() - position) {
            fail(ErrorCode::InvalidDeclaredLength, position + 8,
                 "declared GRIB2 total length overflows the stream offset");
            return false;
        }

        message_start_ = position;
        declared_length_ = declared_length;
        declared_end_ = position + declared_length;
        order_phase_ = OrderPhase::ExpectSection1;
        dataset_count_ = 0;
        current_group_ = kNoGroup;
        header_reuses_grid_ = false;
        reset_message_metadata();

        if (observer_ != nullptr) {
            observer_->on_message_begin(MessageBeginInfo{
                message_index_, message_start_, declared_length_, header[6], header[7]});
        }

        cursor_ += 16;
        state_ = ParserState::SectionHeader;
        return true;
    }

    void reset_message_metadata() {
        identification_ = IdentificationInfo{};
        grid_ = GridDefinitionInfo{};
        product_ = ProductDefinitionInfo{};
        representation_ = DataRepresentationInfo{};
        bitmap_ = BitmapInfo{};
        section_ = SectionInfo{};
        has_identification_ = false;
        has_grid_ = false;
        has_product_ = false;
        has_representation_ = false;
        representation_section_offset_ = 0;
        embedded_bitmap_.clear();
        embedded_grid_points_ = 0;
        embedded_valid_points_ = 0;
        bitmap_active_ = false;
        active_bitmap_ = nullptr;
        bitmap_indicator_seen_ = false;
        bitmap_expected_bytes_ = 0;
        bit_reader_ = BitAccumulator{};
        bit_width_ = 0;
        expected_values_ = 0;
        decoded_values_ = 0;
        sequential_index_ = 0;
        reference_value_ = 0.0;
        value_scale_ = 1.0;
        identity_packing_ = false;
        batch_.grid_indices.clear();
        batch_.values.clear();
        batch_.first_grid_index = 0;
        batch_.contiguous_indices = true;
    }

    bool parse_expected_terminator(std::uint64_t position, std::size_t available) {
        const std::size_t checked = std::min<std::size_t>(4, available);
        for (std::size_t i = 0; i < checked; ++i) {
            if (rx_[cursor_ + i] != kTerminatorByte) {
                fail(ErrorCode::LengthTerminatorMismatch, position + i,
                     "expected '7777' end marker at the offset implied by total length");
                return false;
            }
        }
        if (available < 4) {
            return false;
        }

        if (order_phase_ != OrderPhase::AfterSection7) {
            fail(ErrorCode::InvalidSectionOrder, position,
                 "'7777' reached before the required Section 7");
            return false;
        }

        cursor_ += 4;
        const std::uint64_t end_offset = position + 4;
        if (end_offset != declared_end_) {
            fail(ErrorCode::LengthTerminatorMismatch, message_start_ + 8,
                 "declared total length does not match the '7777' terminator",
                 end_offset);
            return false;
        }

        if (observer_ != nullptr) {
            observer_->on_message_end(MessageEndInfo{
                message_index_, message_start_, end_offset, declared_length_});
        }

        ++messages_completed_;
        message_index_ = static_cast<std::uint32_t>(messages_completed_);
        state_ = ParserState::Indicator;
        return true;
    }

    bool parse_section_header() {
        const std::uint64_t position = current_offset();
        const std::size_t available = rx_.size() - cursor_;
        const std::uint64_t expected_terminator = declared_end_ - 4;

        if (position == expected_terminator) {
            return parse_expected_terminator(position, available);
        }
        if (position > expected_terminator) {
            fail(ErrorCode::LengthTerminatorMismatch, expected_terminator,
                 "declared total length ends before the next GRIB2 section boundary",
                 position);
            return false;
        }

        if (available >= 4 && is_terminator(rx_.data() + cursor_)) {
            if (order_phase_ != OrderPhase::AfterSection7) {
                fail(ErrorCode::InvalidSectionOrder, position,
                     "'7777' reached before the required Section 7");
                return false;
            }
            fail(ErrorCode::LengthTerminatorMismatch, position,
                 "'7777' terminator appears before the offset implied by total length",
                 message_start_ + 8);
            return false;
        }

        if (available < 5) {
            return false;
        }

        const std::uint8_t* header = rx_.data() + cursor_;
        const std::uint32_t length32 = read_be32(header);
        const std::uint8_t number = header[4];
        const std::uint64_t section_start = position;

        if (length32 < 5) {
            fail(ErrorCode::InvalidSectionLength, section_start,
                 "section length must include the four length bytes and section number");
            return false;
        }
        if (number == 6 && length32 < 6) {
            fail(ErrorCode::InvalidSectionLength, section_start + 4,
                 "Section 6 must contain the bitmap indicator octet");
            return false;
        }

        const std::uint64_t section_length = length32;
        const std::uint64_t section_end = section_start + section_length;
        if (section_end < section_start) {
            fail(ErrorCode::InvalidSectionLength, section_start,
                 "section length overflows the stream offset");
            return false;
        }

        if (number < 1 || number > 7) {
            fail(ErrorCode::InvalidSectionNumber, section_start + 4,
                 "GRIB2 section number must be in the range 1..7");
            return false;
        }

        header_reuses_grid_ = false;
        if (!accept_section_order(number, section_start + 4)) {
            return false;
        }

        header_index_ = cursor_;
        section_start_ = section_start;
        section_end_ = section_end;
        section_ = SectionInfo{
            number,
            (number == 1 || number == 2) ? kNoGroup : current_group_,
            section_start,
            section_length,
            section_start + 5,
            section_length - 5};

        if (observer_ != nullptr) {
            observer_->on_section_header(section_);
            if (header_reuses_grid_ && has_grid_) {
                observer_->on_grid_reused(grid_, section_);
            }
        }

        cursor_ += 5;
        state_ = ParserState::SectionPayload;
        bitmap_indicator_seen_ = false;
        bitmap_expected_bytes_ = 0;

        if (number == 7 && !initialize_data_section()) {
            return false;
        }
        return true;
    }

    bool start_new_dataset() {
        current_group_ = dataset_count_;
        ++dataset_count_;
        return true;
    }

    bool accept_section_order(std::uint8_t number, std::uint64_t error_offset) {
        auto order_error = [&](const char* detail) {
            fail(ErrorCode::InvalidSectionOrder, error_offset, detail);
            return false;
        };

        switch (order_phase_) {
        case OrderPhase::ExpectSection1:
            if (number != 1) {
                return order_error("first section after Section 0 must be Section 1");
            }
            order_phase_ = OrderPhase::AfterSection1;
            return true;

        case OrderPhase::AfterSection1:
            if (number == 2) {
                order_phase_ = OrderPhase::ExpectSection3;
                return true;
            }
            if (number == 3) {
                start_new_dataset();
                order_phase_ = OrderPhase::ExpectSection4;
                return true;
            }
            return order_error("after Section 1 only Section 2 or Section 3 is legal");

        case OrderPhase::ExpectSection3:
            if (number != 3) {
                return order_error("a repeated Section 2 sequence must be followed by Section 3");
            }
            start_new_dataset();
            order_phase_ = OrderPhase::ExpectSection4;
            return true;

        case OrderPhase::ExpectSection4:
            if (number != 4) {
                return order_error("Section 3 must be followed by Section 4");
            }
            order_phase_ = OrderPhase::ExpectSection5;
            return true;

        case OrderPhase::ExpectSection5:
            if (number != 5) {
                return order_error("Section 4 must be followed by Section 5");
            }
            order_phase_ = OrderPhase::ExpectSection6;
            return true;

        case OrderPhase::ExpectSection6:
            if (number != 6) {
                return order_error("Section 5 must be followed by Section 6");
            }
            order_phase_ = OrderPhase::ExpectSection7;
            return true;

        case OrderPhase::ExpectSection7:
            if (number != 7) {
                return order_error("Section 6 must be followed by Section 7");
            }
            order_phase_ = OrderPhase::AfterSection7;
            return true;

        case OrderPhase::AfterSection7:
            if (number == 2) {
                order_phase_ = OrderPhase::ExpectSection3;
                return true;
            }
            if (number == 3) {
                start_new_dataset();
                order_phase_ = OrderPhase::ExpectSection4;
                return true;
            }
            if (number == 4) {
                start_new_dataset();
                header_reuses_grid_ = true;
                order_phase_ = OrderPhase::ExpectSection5;
                return true;
            }
            return order_error(
                "after Section 7 only Section 8 ('7777') or a repeated Section 2, 3, or 4 sequence is legal");
        }
        return false;
    }

    bool initialize_data_section() {
        bit_reader_ = BitAccumulator{};
        decoded_values_ = 0;
        sequential_index_ = 0;
        batch_.grid_indices.clear();
        batch_.values.clear();
        batch_.first_grid_index = 0;
        batch_.contiguous_indices = true;

        if (!has_representation_) {
            return fail(ErrorCode::InvalidDataRepresentation, section_start_,
                        "Section 7 has no preceding Section 5");
        }
        if (!representation_.simple_packing_5_0) {
            return fail(ErrorCode::UnsupportedDataTemplate,
                        representation_section_offset_ + 9,
                        "this streaming decoder supports Data Representation Template 5.0");
        }

        bit_width_ = representation_.bits_per_value;
        if (bit_width_ > 64) {
            return fail(ErrorCode::InvalidBitWidth,
                        representation_section_offset_ + 19,
                        "simple packing bit width must not exceed 64");
        }
        reference_value_ = static_cast<double>(representation_.reference_value);
        const double binary_scale =
            std::ldexp(1.0, static_cast<int>(representation_.binary_scale_factor));
        const double decimal_scale =
            std::pow(10.0, -static_cast<double>(representation_.decimal_scale_factor));
        value_scale_ = binary_scale * decimal_scale;
        identity_packing_ = representation_.reference_value == 0.0F &&
                             representation_.binary_scale_factor == 0 &&
                             representation_.decimal_scale_factor == 0;
        expected_values_ = representation_.number_of_values;
        return true;
    }

    bool parse_section_payload() {
        const std::size_t payload_end_index =
            static_cast<std::size_t>(section_end_ - base_offset_);

        switch (section_.number) {
        case 1:
            return parse_identification_payload(payload_end_index);
        case 2:
            return parse_skip_payload(payload_end_index);
        case 3:
            return parse_grid_payload(payload_end_index);
        case 4:
            return parse_product_payload(payload_end_index);
        case 5:
            return parse_representation_payload(payload_end_index);
        case 6:
            return parse_bitmap_payload(payload_end_index);
        case 7:
            return parse_data_payload(payload_end_index);
        default:
            return fail(ErrorCode::InvalidSectionNumber, section_start_ + 4,
                        "unsupported section number");
        }
    }

    bool wait_for_full_section(std::size_t payload_end_index) {
        return rx_.size() >= payload_end_index;
    }

    void finish_section() {
        cursor_ = static_cast<std::size_t>(section_end_ - base_offset_);
        state_ = ParserState::SectionHeader;
    }

    bool parse_identification_payload(std::size_t payload_end_index) {
        if (!wait_for_full_section(payload_end_index)) {
            return false;
        }
        const std::uint8_t* section = rx_.data() + header_index_;
        if (section_.length < 21) {
            return fail(ErrorCode::InvalidSectionLength, section_start_ + 4,
                        "Section 1 fixed identification data requires at least 21 octets");
        }

        identification_ = IdentificationInfo{};
        identification_.center = read_be16(section + 5);
        identification_.subcenter = read_be16(section + 7);
        identification_.master_table_version = section[9];
        identification_.local_table_version = section[10];
        identification_.significance_of_reference_time = section[11];
        identification_.year = read_be16(section + 12);
        identification_.month = section[14];
        identification_.day = section[15];
        identification_.hour = section[16];
        identification_.minute = section[17];
        identification_.second = section[18];
        identification_.production_status = section[19];
        identification_.data_type = section[20];
        identification_.raw_template.assign(section + 5, section + section_.length);
        has_identification_ = true;

        if (observer_ != nullptr) {
            observer_->on_identification(identification_, section_);
        }
        finish_section();
        return true;
    }

    bool parse_skip_payload(std::size_t payload_end_index) {
        cursor_ = std::min(rx_.size(), payload_end_index);
        if (cursor_ < payload_end_index) {
            return false;
        }
        finish_section();
        return true;
    }

    bool parse_grid_payload(std::size_t payload_end_index) {
        if (!wait_for_full_section(payload_end_index)) {
            return false;
        }
        const std::uint8_t* section = rx_.data() + header_index_;
        if (section_.length < 14) {
            return fail(ErrorCode::InvalidSectionLength, section_start_ + 4,
                        "Section 3 must contain the grid template number");
        }

        GridDefinitionInfo info{};
        info.source = section[5];
        info.number_of_points = read_be32(section + 6);
        info.optional_list_octets = section[10];
        info.optional_list_interpretation = section[11];
        info.template_number = read_be16(section + 12);
        info.template_bytes.assign(section + 14, section + section_.length);

        if (info.template_number == 0) {
            if (section_.length < 72) {
                return fail(ErrorCode::InvalidGridDefinition, section_end_,
                            "Grid Definition Template 3.0 is truncated");
            }
            const std::uint8_t* template_bytes = section + 14;
            info.template_3_0 = true;
            info.earth_shape = template_bytes[0];
            info.radius_scale_factor = template_bytes[1];
            info.radius_scaled_value = read_be32(template_bytes + 2);
            info.major_axis_scale_factor = template_bytes[6];
            info.major_axis_scaled_value = read_be32(template_bytes + 7);
            info.minor_axis_scale_factor = template_bytes[11];
            info.minor_axis_scaled_value = read_be32(template_bytes + 12);
            info.ni = read_be32(template_bytes + 16);
            info.nj = read_be32(template_bytes + 20);
            info.basic_angle = read_be32(template_bytes + 24);
            info.subdivisions = read_be32(template_bytes + 28);
            info.latitude_first = read_be_i32(template_bytes + 32);
            info.longitude_first = read_be_i32(template_bytes + 36);
            info.resolution_flags = template_bytes[40];
            info.latitude_last = read_be_i32(template_bytes + 41);
            info.longitude_last = read_be_i32(template_bytes + 45);
            info.grid_increment_i = read_be_i32(template_bytes + 49);
            info.grid_increment_j = read_be_i32(template_bytes + 53);
            info.scanning_mode = template_bytes[57];

            const std::uint64_t grid_product =
                static_cast<std::uint64_t>(info.ni) * static_cast<std::uint64_t>(info.nj);
            if (grid_product != info.number_of_points) {
                return fail(ErrorCode::InvalidGridDefinition, section_start_ + 6,
                            "Section 3 number of data points does not equal Ni * Nj");
            }
        }

        grid_ = std::move(info);
        has_grid_ = true;
        if (observer_ != nullptr) {
            observer_->on_grid_definition(grid_, section_);
        }
        finish_section();
        return true;
    }

    bool parse_product_payload(std::size_t payload_end_index) {
        if (!wait_for_full_section(payload_end_index)) {
            return false;
        }
        const std::uint8_t* section = rx_.data() + header_index_;
        if (section_.length < 9) {
            return fail(ErrorCode::InvalidSectionLength, section_start_ + 4,
                        "Section 4 must contain the product template number");
        }

        ProductDefinitionInfo info{};
        info.coordinate_value_count = read_be16(section + 5);
        info.template_number = read_be16(section + 7);
        info.template_bytes.assign(section + 9, section + section_.length);

        if (info.template_number == 0) {
            if (section_.length < 34) {
                return fail(ErrorCode::InvalidProductDefinition, section_end_,
                            "Product Definition Template 4.0 is truncated");
            }
            const std::uint8_t* template_bytes = section + 9;
            info.template_4_0 = true;
            info.parameter_category = template_bytes[0];
            info.parameter_number = template_bytes[1];
            info.generating_process_type = template_bytes[2];
            info.background_process_identifier = template_bytes[3];
            info.forecast_process_identifier = template_bytes[4];
            info.observation_cutoff_hours = read_be16(template_bytes + 5);
            info.observation_cutoff_minutes = template_bytes[7];
            info.time_range_unit = template_bytes[8];
            info.forecast_time = read_be32(template_bytes + 9);
            info.first_surface_type = template_bytes[13];
            info.first_surface_scale = static_cast<std::int8_t>(template_bytes[14]);
            info.first_surface_value = read_be_i32(template_bytes + 15);
            info.second_surface_type = template_bytes[19];
            info.second_surface_scale = static_cast<std::int8_t>(template_bytes[20]);
            info.second_surface_value = read_be_i32(template_bytes + 21);
        }

        product_ = std::move(info);
        has_product_ = true;
        if (observer_ != nullptr) {
            observer_->on_product_definition(product_, section_);
        }
        finish_section();
        return true;
    }

    bool parse_representation_payload(std::size_t payload_end_index) {
        if (!wait_for_full_section(payload_end_index)) {
            return false;
        }
        const std::uint8_t* section = rx_.data() + header_index_;
        if (section_.length < 11) {
            return fail(ErrorCode::InvalidSectionLength, section_start_ + 4,
                        "Section 5 must contain the data representation template number");
        }

        DataRepresentationInfo info{};
        info.number_of_values = read_be32(section + 5);
        info.template_number = read_be16(section + 9);
        info.template_bytes.assign(section + 11, section + section_.length);
        representation_section_offset_ = section_start_;

        if (info.template_number == 0) {
            if (section_.length < 21) {
                return fail(ErrorCode::InvalidDataRepresentation, section_end_,
                            "Data Representation Template 5.0 is truncated");
            }
            const std::uint8_t* template_bytes = section + 11;
            info.simple_packing_5_0 = true;
            info.reference_value = read_be_f32(template_bytes);
            info.binary_scale_factor = read_be_i16(template_bytes + 4);
            info.decimal_scale_factor = read_be_i16(template_bytes + 6);
            info.bits_per_value = template_bytes[8];
            info.original_field_type = template_bytes[9];

            if (info.bits_per_value > 64) {
                return fail(ErrorCode::InvalidBitWidth, section_start_ + 19,
                            "simple packing bit width must not exceed 64");
            }
        }

        representation_ = std::move(info);
        has_representation_ = true;
        if (observer_ != nullptr) {
            observer_->on_data_representation(representation_, section_);
        }

        if (representation_.template_number != 0) {
            return fail(ErrorCode::UnsupportedDataTemplate, section_start_ + 9,
                        "this streaming decoder supports Data Representation Template 5.0");
        }
        finish_section();
        return true;
    }

    bool validate_bitmap_counts() {
        if (has_representation_) {
            if (bitmap_active_ && bitmap_.valid_point_count != representation_.number_of_values) {
                return fail(ErrorCode::InvalidValueCount, section_start_ + 5,
                            "Section 5 value count does not match set bits in Section 6 bitmap");
            }
            if (!bitmap_active_ && has_grid_ &&
                representation_.number_of_values != grid_.number_of_points) {
                return fail(ErrorCode::InvalidValueCount, representation_section_offset_ + 6,
                            "without a bitmap, Section 5 value count must equal Section 3 grid points");
            }
        }
        return true;
    }

    bool complete_embedded_bitmap() {
        if (has_grid_ && bitmap_expected_bytes_ !=
                             (static_cast<std::uint64_t>(grid_.number_of_points) + 7U) / 8U) {
            return fail(ErrorCode::BitmapLengthMismatch, section_start_,
                        "embedded bitmap length does not match the Section 3 grid point count");
        }

        const std::uint32_t point_count =
            has_grid_ ? grid_.number_of_points
                      : static_cast<std::uint32_t>(bitmap_expected_bytes_ * 8U);
        if (embedded_bitmap_.size() != bitmap_expected_bytes_) {
            return fail(ErrorCode::TruncatedPayload, section_end_,
                         "embedded bitmap payload is truncated");
        }

        embedded_grid_points_ = point_count;
        embedded_valid_points_ = count_set_bits(embedded_bitmap_, point_count);
        bitmap_.kind = BitmapKind::Embedded;
        bitmap_.indicator = 0;
        bitmap_.section_offset = section_start_;
        bitmap_.section_length = section_.length;
        bitmap_.grid_point_count = point_count;
        bitmap_.bitmap_byte_length = static_cast<std::uint32_t>(embedded_bitmap_.size());
        bitmap_.valid_point_count = embedded_valid_points_;
        bitmap_.bitmap_active = true;
        bitmap_active_ = true;
        active_bitmap_ = &embedded_bitmap_;
        bitmap_cursor_bit_ = 0;

        if (!validate_bitmap_counts()) {
            return false;
        }
        if (observer_ != nullptr) {
            observer_->on_bitmap(bitmap_, section_);
        }
        finish_section();
        return true;
    }

    bool parse_bitmap_payload(std::size_t payload_end_index) {
        if (!bitmap_indicator_seen_) {
            if (rx_.size() <= cursor_) {
                return false;
            }
            const std::uint8_t indicator = rx_[cursor_++];
            bitmap_ = BitmapInfo{};
            bitmap_.indicator = indicator;
            bitmap_.section_offset = section_start_;
            bitmap_.section_length = section_.length;
            bitmap_.grid_point_count = has_grid_ ? grid_.number_of_points : 0;
            bitmap_indicator_seen_ = true;
            bitmap_cursor_bit_ = 0;

            if (indicator == 0) {
                bitmap_.kind = BitmapKind::Embedded;
                bitmap_expected_bytes_ = section_.length - 6U;
                bitmap_.bitmap_byte_length =
                    static_cast<std::uint32_t>(bitmap_expected_bytes_);
                embedded_bitmap_.clear();
                bitmap_active_ = false;
                active_bitmap_ = nullptr;
                if (bitmap_expected_bytes_ == 0) {
                    return complete_embedded_bitmap();
                }
            } else if (indicator == 254) {
                if (section_.length != 6) {
                    return fail(ErrorCode::BitmapLengthMismatch, section_start_,
                                "bitmap indicator 254 requires a six-octet Section 6");
                }
                if (embedded_bitmap_.empty()) {
                    return fail(ErrorCode::MissingPreviousBitmap, section_start_ + 5,
                                "bitmap indicator 254 references a previous embedded bitmap that is absent");
                }
                bitmap_.kind = BitmapKind::ReusedPrevious;
                bitmap_.bitmap_byte_length =
                    static_cast<std::uint32_t>(embedded_bitmap_.size());
                bitmap_.valid_point_count = embedded_valid_points_;
                bitmap_.bitmap_active = true;
                bitmap_active_ = true;
                active_bitmap_ = &embedded_bitmap_;
                bitmap_cursor_bit_ = 0;
                if (!validate_bitmap_counts()) {
                    return false;
                }
                if (observer_ != nullptr) {
                    observer_->on_bitmap(bitmap_, section_);
                }
                finish_section();
                return true;
            } else if (indicator == 255) {
                if (section_.length != 6) {
                    return fail(ErrorCode::BitmapLengthMismatch, section_start_,
                                "bitmap indicator 255 requires a six-octet Section 6");
                }
                bitmap_.kind = BitmapKind::Absent;
                bitmap_.valid_point_count = 0;
                bitmap_.bitmap_active = false;
                bitmap_active_ = false;
                active_bitmap_ = nullptr;
                if (!validate_bitmap_counts()) {
                    return false;
                }
                if (observer_ != nullptr) {
                    observer_->on_bitmap(bitmap_, section_);
                }
                finish_section();
                return true;
            } else {
                return fail(ErrorCode::InvalidBitmapIndicator, section_start_ + 5,
                            "bitmap indicator must be 0, 254, or 255 in this decoder");
            }
        }

        if (bitmap_.indicator != 0) {
            cursor_ = payload_end_index;
            finish_section();
            return true;
        }

        const std::size_t available_end = std::min(rx_.size(), payload_end_index);
        if (available_end > cursor_) {
            embedded_bitmap_.insert(
                embedded_bitmap_.end(),
                rx_.begin() + static_cast<std::ptrdiff_t>(cursor_),
                rx_.begin() + static_cast<std::ptrdiff_t>(available_end));
            cursor_ = available_end;
        }
        if (embedded_bitmap_.size() < bitmap_expected_bytes_) {
            return false;
        }
        return complete_embedded_bitmap();
    }

    std::uint32_t next_bitmap_index() {
        while (bitmap_cursor_bit_ < bitmap_.grid_point_count) {
            const std::uint32_t bit_position = bitmap_cursor_bit_++;
            const std::uint8_t byte = (*active_bitmap_)[bit_position >> 3];
            const unsigned shift = 7U - (bit_position & 7U);
            if ((byte & static_cast<std::uint8_t>(1U << shift)) != 0) {
                return bit_position;
            }
        }
        return kNoGroup;
    }

    void emit_value_batch() {
        if (observer_ == nullptr || batch_.values.empty()) {
            batch_.grid_indices.clear();
            batch_.values.clear();
            batch_.first_grid_index = 0;
            batch_.contiguous_indices = true;
            return;
        }
        observer_->on_grid_values(batch_);
        batch_.grid_indices.clear();
        batch_.values.clear();
        batch_.first_grid_index = 0;
        batch_.contiguous_indices = true;
    }

    bool add_decoded_value(std::uint64_t packed_value) {
        std::uint32_t grid_index = 0;
        if (bitmap_active_) {
            if (batch_.values.empty()) {
                batch_.contiguous_indices = false;
                batch_.first_grid_index = 0;
            }
            grid_index = next_bitmap_index();
            if (grid_index == kNoGroup) {
                fail(ErrorCode::InvalidValueCount, section_start_ + 5,
                     "Section 7 contains more values than set bits in the bitmap");
                return false;
            }
        } else {
            if (batch_.values.empty()) {
                batch_.contiguous_indices = true;
                batch_.first_grid_index = sequential_index_;
            }
            grid_index = sequential_index_++;
        }

        float decoded_value;
        if (identity_packing_) {
            decoded_value = static_cast<float>(packed_value);
        } else {
            const double decoded =
                reference_value_ + static_cast<double>(packed_value) * value_scale_;
            decoded_value = static_cast<float>(decoded);
        }
        if (!batch_.contiguous_indices) {
            batch_.grid_indices.push_back(grid_index);
        }
        batch_.values.push_back(decoded_value);
        ++decoded_values_;
        if (batch_.values.size() >= kValueBatchSize) {
            emit_value_batch();
        }
        return !failed_;
    }

    bool parse_data_payload(std::size_t payload_end_index) {
        if (bit_width_ == 0) {
            while (decoded_values_ < expected_values_) {
                if (!add_decoded_value(0)) {
                    return false;
                }
            }
            emit_value_batch();
            cursor_ = std::min(rx_.size(), payload_end_index);
            if (cursor_ < payload_end_index) {
                return false;
            }
            finish_section();
            return true;
        }

        const std::size_t end = std::min(rx_.size(), payload_end_index);
        for (std::size_t i = cursor_; i < end; ++i) {
            bit_reader_.push_byte(rx_[i]);
            while (decoded_values_ < expected_values_) {
                std::uint64_t packed_value = 0;
                if (!bit_reader_.read_value(bit_width_, packed_value)) {
                    break;
                }
                if (!add_decoded_value(packed_value)) {
                    return false;
                }
            }
        }
        cursor_ = end;

        if (cursor_ < payload_end_index) {
            return false;
        }
        if (decoded_values_ != expected_values_) {
            return fail(ErrorCode::TruncatedPayload, section_end_,
                        "Section 7 bit stream ended before the declared number of values");
        }
        emit_value_batch();
        finish_section();
        return true;
    }
};

Grib2StreamParser::Grib2StreamParser(EventObserver* observer)
    : impl_(std::make_unique<Impl>(observer)) {}

Grib2StreamParser::~Grib2StreamParser() = default;

void Grib2StreamParser::set_observer(EventObserver* observer) noexcept {
    impl_->observer_ = observer;
}

GribError Grib2StreamParser::feed(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr && size != 0) {
        impl_->fail(ErrorCode::TruncatedStream, 0, "null input buffer with nonzero size");
        return impl_->error_;
    }
    return impl_->feed(std::span<const std::uint8_t>(data, size));
}

GribError Grib2StreamParser::feed(std::span<const std::uint8_t> data) {
    return impl_->feed(data);
}

GribError Grib2StreamParser::finish() {
    return impl_->finish();
}

bool Grib2StreamParser::failed() const noexcept {
    return impl_->failed_;
}

const GribError& Grib2StreamParser::error() const noexcept {
    return impl_->error_;
}

std::uint64_t Grib2StreamParser::bytes_ingested() const noexcept {
    return impl_->bytes_ingested_;
}

std::uint64_t Grib2StreamParser::messages_completed() const noexcept {
    return impl_->messages_completed_;
}

GribError parse_entire_buffer(std::span<const std::uint8_t> data,
                             EventObserver& observer) {
    Grib2StreamParser parser(&observer);
    GribError error = parser.feed(data);
    if (error) {
        return error;
    }
    return parser.finish();
}

}  // namespace grib2
