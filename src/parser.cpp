#include "gguf_stream/parser.hpp"

#include <algorithm>
#include <cstring>
#include <new>

namespace gguf_stream {

namespace {

struct Geometry {
    uint32_t block_elements;
    uint32_t block_bytes;
};

bool geometry_size(uint32_t type, uint64_t elements, uint64_t& bytes) noexcept {
    Geometry geometry{0, 0};
    switch (type) {
        case 0:  geometry = {1, 4};  break;  // F32
        case 1:  geometry = {1, 2};  break;  // F16
        case 2:  geometry = {32, 18}; break; // Q4_0
        case 3:  geometry = {32, 20}; break; // Q4_1
        case 4:  geometry = {32, 18}; break; // deprecated Q4_2-compatible layout
        case 5:  geometry = {32, 20}; break; // deprecated Q4_3-compatible layout
        case 6:  geometry = {32, 22}; break; // Q5_0
        case 7:  geometry = {32, 24}; break; // Q5_1
        case 8:  geometry = {32, 34}; break; // Q8_0
        case 9:  geometry = {32, 36}; break; // Q8_1
        case 10: geometry = {256, 84}; break; // Q2_K
        case 11: geometry = {256, 110}; break; // Q3_K
        case 12: geometry = {256, 144}; break; // Q4_K
        case 13: geometry = {256, 176}; break; // Q5_K
        case 14: geometry = {256, 210}; break; // Q6_K
        case 15: geometry = {256, 292}; break; // Q8_K
        case 16: geometry = {256, 66}; break;  // IQ2_XXS
        case 17: geometry = {256, 74}; break;  // IQ2_XS
        case 18: geometry = {256, 98}; break;  // IQ3_XXS
        case 19: geometry = {256, 50}; break;  // IQ1_S
        case 20: geometry = {32, 18}; break;   // IQ4_NL
        case 21: geometry = {256, 110}; break; // IQ3_S
        case 22: geometry = {256, 82}; break;  // IQ2_S
        case 23: geometry = {256, 136}; break; // IQ4_XS
        case 24: geometry = {1, 1}; break;  // I8
        case 25: geometry = {1, 2}; break; // I16
        case 26: geometry = {1, 4}; break; // I32
        case 27: geometry = {1, 8}; break; // I64
        case 28: geometry = {1, 8}; break; // F64
        case 30: geometry = {1, 2}; break; // BF16
        case 31: geometry = {32, 18}; break; // Q4_0_4_4
        case 32: geometry = {32, 18}; break; // Q4_0_4_8
        case 33: geometry = {32, 18}; break; // Q4_0_8_8
        case 39: geometry = {32, 17}; break; // MXFP4
        default: return false;
    }

    if (geometry.block_elements == 0 || geometry.block_bytes == 0) {
        return false;
    }
    if (elements % geometry.block_elements != 0) {
        return false;
    }
    const uint64_t blocks = elements / geometry.block_elements;
    if (__builtin_mul_overflow(blocks, static_cast<uint64_t>(geometry.block_bytes), &bytes)) {
        return false;
    }
    return true;
}

}  // namespace

bool default_tensor_size(uint32_t ggml_type,
                         std::span<const uint64_t> dims,
                         uint64_t& payload_bytes) noexcept {
    uint64_t elements = 1;
    for (uint64_t dimension : dims) {
        if (dimension == 0 || __builtin_mul_overflow(elements, dimension, &elements)) {
            return false;
        }
    }
    return geometry_size(ggml_type, elements, payload_bytes);
}

Parser::Parser(Config config, EventHandler& handler, TensorLayoutSource* layout)
    : config_(config), handler_(handler), layout_(layout), alignment_(config.alignment) {
    if (config_.tensor_size_resolver == nullptr) {
        config_.tensor_size_resolver = &default_tensor_size;
    }
    validate_config();
    begin_field(Field::Magic, 4);
}

void Parser::reset() {
    this->~Parser();
    ::new (static_cast<void*>(this)) Parser(config_, handler_, layout_);
}

Status Parser::feed(std::span<const std::byte> chunk) {
    if (error_.code != ErrorCode::None) {
        return Status::Failed;
    }
    if (phase_ == Phase::Complete) {
        fail(ErrorCode::TrailingData, "bytes were fed after GGUF stream completion", stream_offset_);
        return Status::Failed;
    }

    auto cursor = chunk;
    while (!cursor.empty() && error_.code == ErrorCode::None) {
        step(cursor);
    }

    if (error_.code != ErrorCode::None) {
        return Status::Failed;
    }
    return phase_ == Phase::Complete ? Status::Complete : Status::NeedsData;
}

Status Parser::finish() {
    if (error_.code != ErrorCode::None) {
        return Status::Failed;
    }
    if (phase_ == Phase::Complete) {
        return Status::Complete;
    }
    if (opaque_payload_ && phase_ == Phase::ReadPayload) {
        complete_stream();
        return error_.code == ErrorCode::None ? Status::Complete : Status::Failed;
    }
    fail(ErrorCode::Truncated, "end of input reached before GGUF state completed", stream_offset_);
    return Status::Failed;
}

void Parser::validate_config() {
    if (config_.alignment == 0 || (config_.alignment & (config_.alignment - 1)) != 0 ||
        config_.alignment > config_.max_alignment || config_.alignment > UINT32_MAX) {
        fail(ErrorCode::InvalidConfiguration,
             "alignment must be a non-zero power of two within max_alignment", 0);
        return;
    }
    if (config_.max_array_depth == 0 || config_.max_array_depth > kHardMaxArrayDepth) {
        fail(ErrorCode::InvalidConfiguration, "max_array_depth must be in [1, 16]", 0);
        return;
    }
    if (config_.max_tensor_dims == 0 || config_.max_tensor_dims > kHardMaxTensorDims) {
        fail(ErrorCode::InvalidConfiguration, "max_tensor_dims must be in [1, 4]", 0);
    }
}

void Parser::fail(ErrorCode code, const char* message, uint64_t offset) noexcept {
    if (error_.code != ErrorCode::None) {
        return;
    }
    error_ = ParseError{code, offset, message};
}

bool Parser::add_offset(uint64_t bytes) noexcept {
    if (bytes > UINT64_MAX - stream_offset_) {
        fail(ErrorCode::StreamOverflow, "stream byte offset overflowed uint64", stream_offset_);
        return false;
    }
    stream_offset_ += bytes;
    return true;
}

void Parser::begin_field(Field field, uint8_t width) noexcept {
    field_ = field;
    fixed_.begin(width);
    phase_ = Phase::ReadFixed;
    field_start_offset_ = stream_offset_;
}

uint64_t Parser::fnv1a64_byte(uint64_t hash, uint8_t byte) noexcept {
    hash ^= static_cast<uint64_t>(byte);
    return hash * 1099511628211ULL;
}

uint64_t Parser::align_up(uint64_t value, uint32_t alignment, bool& overflow) noexcept {
    const uint64_t mask = static_cast<uint64_t>(alignment) - 1;
    if (value > UINT64_MAX - mask) {
        overflow = true;
        return 0;
    }
    overflow = false;
    return (value + mask) & ~mask;
}

uint8_t Parser::scalar_width(ValueType type) noexcept {
    switch (type) {
        case ValueType::UInt8:
        case ValueType::Int8:
        case ValueType::Bool:
            return 1;
        case ValueType::UInt16:
        case ValueType::Int16:
            return 2;
        case ValueType::UInt32:
        case ValueType::Int32:
        case ValueType::Float32:
            return 4;
        case ValueType::UInt64:
        case ValueType::Int64:
        case ValueType::Float64:
            return 8;
        case ValueType::String:
        case ValueType::Array:
        default:
            return 0;
    }
}

bool Parser::valid_value_type(uint32_t type) noexcept {
    return type <= 12;
}

std::span<const uint64_t> Parser::current_path() const noexcept {
    return std::span<const uint64_t>{path_.data(), static_cast<size_t>(array_depth_)};
}

void Parser::step(std::span<const std::byte>& cursor) {
    switch (phase_) {
        case Phase::ReadFixed: {
            const size_t before = cursor.size();
            uint64_t value = 0;
            const bool complete = fixed_.take(cursor, value);
            const size_t consumed = before - cursor.size();
            if (!add_offset(static_cast<uint64_t>(consumed))) {
                return;
            }
            if (!complete) {
                return;
            }
            handle_fixed(value);
            break;
        }
        case Phase::ReadString:
            read_string(cursor);
            break;
        case Phase::ReadPadding:
            read_padding(cursor);
            break;
        case Phase::ReadPayload:
            read_payload(cursor);
            break;
        case Phase::Complete:
            fail(ErrorCode::TrailingData, "bytes were fed after GGUF stream completion", stream_offset_);
            break;
    }
}

void Parser::handle_fixed(uint64_t value) {
    switch (field_) {
        case Field::Magic:                 handle_magic(value); break;
        case Field::Version:               handle_version(value); break;
        case Field::TensorCount:           handle_tensor_count(value); break;
        case Field::MetadataCount:         handle_metadata_count(value); break;
        case Field::KeyLength:             handle_key_length(value); break;
        case Field::MetadataValueType:     handle_metadata_value_type(value); break;
        case Field::MetadataStringLength:   start_string(StringSlot::MetadataString, metadata_done_, value); break;
        case Field::MetadataScalar:        handle_metadata_scalar(value); break;
        case Field::ArrayType:             handle_array_type(value); break;
        case Field::ArrayLength:           handle_array_length(value); break;
        case Field::ArrayStringLength:     start_string(StringSlot::ArrayString, metadata_done_, value); break;
        case Field::ArrayScalar:           handle_array_scalar(value); break;
        case Field::TensorNameLength:      handle_tensor_name_length(value); break;
        case Field::TensorNDims:           handle_tensor_ndims(value); break;
        case Field::TensorDim:             handle_tensor_dim(value); break;
        case Field::TensorType:            handle_tensor_type(value); break;
        case Field::TensorOffset:          handle_tensor_offset(value); break;
    }
}

void Parser::handle_magic(uint64_t value) {
    if (value != kGgufMagic) {
        fail(ErrorCode::BadMagic, "expected GGUF magic bytes", field_start_offset_);
        return;
    }
    begin_field(Field::Version, 4);
}

void Parser::handle_version(uint64_t value) {
    version_ = static_cast<uint32_t>(value);
    if (version_ < 2 || version_ > 3) {
        fail(ErrorCode::UnsupportedVersion,
             "only little-endian GGUF versions 2 and 3 are supported",
             field_start_offset_);
        return;
    }
    begin_field(Field::TensorCount, 8);
}

void Parser::handle_tensor_count(uint64_t value) {
    tensor_total_ = value;
    if (tensor_total_ > config_.max_tensor_count) {
        fail(ErrorCode::CountTooLarge, "tensor count exceeds configured safety limit", field_start_offset_);
        return;
    }
    begin_field(Field::MetadataCount, 8);
}

void Parser::handle_metadata_count(uint64_t value) {
    metadata_total_ = value;
    if (metadata_total_ > config_.max_metadata_count) {
        fail(ErrorCode::CountTooLarge, "metadata count exceeds configured safety limit", field_start_offset_);
        return;
    }
    handler_.on_header(HeaderInfo{version_, tensor_total_, metadata_total_, stream_offset_});
    metadata_done_ = 0;
    tensor_done_ = 0;
    if (metadata_total_ == 0) {
        begin_tensor_table();
    } else {
        begin_next_metadata_key();
    }
}

void Parser::handle_key_length(uint64_t value) {
    start_string(StringSlot::MetadataKey, metadata_done_, value);
}

void Parser::start_string(StringSlot slot, uint64_t owner, uint64_t length) {
    string_slot_ = slot;
    string_owner_ = owner;
    string_declared_ = length;
    string_remaining_ = length;
    string_chunk_index_ = 0;
    string_block_len_ = 0;
    utf8_.reset();
    key_matcher_.reset();
    phase_ = Phase::ReadString;
    handler_.on_string_begin(StringBeginInfo{slot, owner, length, current_path()});
}

void Parser::read_string(std::span<const std::byte>& cursor) {
    if (string_remaining_ == 0) {
        finish_string();
        return;
    }

    while (!cursor.empty() && string_remaining_ > 0 && error_.code == ErrorCode::None) {
        const uint8_t byte_value = static_cast<uint8_t>(cursor.front());
        const char character = static_cast<char>(byte_value);
        if (!utf8_.feed(std::span<const char>{&character, 1})) {
            fail(ErrorCode::InvalidUtf8, "invalid UTF-8 byte or sequence", stream_offset_);
            return;
        }
        if (string_slot_ == StringSlot::MetadataKey) {
            key_matcher_.feed(std::span<const char>{&character, 1});
        }
        if (!add_offset(1)) {
            return;
        }
        cursor = cursor.subspan(1);
        --string_remaining_;

        string_block_[static_cast<size_t>(string_block_len_++)] = character;
        if (string_block_len_ == kStringBlockBytes) {
            emit_string_block(kStringBlockBytes, string_remaining_ == 0);
            string_block_len_ = 0;
        }
    }

    if (error_.code != ErrorCode::None) {
        return;
    }
    if (string_remaining_ == 0) {
        finish_string();
    }
}

void Parser::emit_string_block(size_t length, bool last) {
    StringDataInfo info;
    info.slot = string_slot_;
    info.owner_index = string_owner_;
    info.chunk_index = string_chunk_index_++;
    info.last = last;
    info.data = std::span<const char>{string_block_.data(), length};
    handler_.on_string_data(info);
}

void Parser::finish_string() {
    if (!utf8_.finished()) {
        fail(ErrorCode::InvalidUtf8, "string ended inside a UTF-8 sequence", stream_offset_);
        return;
    }
    if (string_block_len_ != 0) {
        emit_string_block(static_cast<size_t>(string_block_len_), true);
    }
    handler_.on_string_end(StringEndInfo{string_slot_, string_owner_, string_declared_});

    switch (string_slot_) {
        case StringSlot::MetadataKey:
            pending_alignment_key_ = key_matcher_.matches();
            begin_field(Field::MetadataValueType, 4);
            break;
        case StringSlot::MetadataString:
            finish_metadata_value();
            break;
        case StringSlot::ArrayString:
            finish_array_element();
            break;
        case StringSlot::TensorName:
            begin_field(Field::TensorNDims, 4);
            break;
    }
}

void Parser::handle_metadata_value_type(uint64_t value) {
    const uint32_t type = static_cast<uint32_t>(value);
    if (!valid_value_type(type)) {
        fail(ErrorCode::InvalidValueType, "unknown GGUF metadata value type", field_start_offset_);
        return;
    }
    const ValueType value_type = static_cast<ValueType>(type);
    current_scalar_type_ = value_type;
    handler_.on_value_type(ValueTypeInfo{metadata_done_, value_type});

    if (pending_alignment_key_ &&
        value_type != ValueType::UInt32 && value_type != ValueType::UInt64) {
        fail(ErrorCode::InvalidAlignment,
             "general.alignment must be an unsigned 32- or 64-bit integer",
             field_start_offset_);
        return;
    }

    switch (value_type) {
        case ValueType::String:
            begin_field(Field::MetadataStringLength, 8);
            break;
        case ValueType::Array:
            array_header_context_ = ArrayHeaderContext::MetadataValue;
            begin_field(Field::ArrayType, 4);
            break;
        default:
            begin_field(Field::MetadataScalar, scalar_width(value_type));
            break;
    }
}

void Parser::handle_metadata_scalar(uint64_t value) {
    if (current_scalar_type_ == ValueType::Bool && value > 1) {
        fail(ErrorCode::InvalidValueType, "GGUF boolean must be 0 or 1", field_start_offset_);
        return;
    }

    if (pending_alignment_key_) {
        pending_alignment_key_ = false;
        if (current_scalar_type_ != ValueType::UInt32 &&
            current_scalar_type_ != ValueType::UInt64) {
            fail(ErrorCode::InvalidAlignment,
                 "general.alignment must be an unsigned 32- or 64-bit integer",
                 field_start_offset_);
            return;
        }
        if (value == 0 || (value & (value - 1)) != 0 ||
            value > config_.max_alignment || value > UINT32_MAX) {
            fail(ErrorCode::InvalidAlignment,
                 "alignment must be a non-zero power of two within the configured limit",
                 field_start_offset_);
            return;
        }
        if (config_.honor_metadata_alignment) {
            alignment_ = static_cast<uint32_t>(value);
            handler_.on_alignment_changed(AlignmentInfo{alignment_, metadata_done_});
        }
    }

    handler_.on_scalar(ScalarInfo{metadata_done_, UINT64_MAX, {}, current_scalar_type_, value});
    finish_metadata_value();
}

void Parser::begin_next_metadata_key() {
    begin_field(Field::KeyLength, 8);
}

void Parser::finish_metadata_value() {
    ++metadata_done_;
    if (metadata_done_ >= metadata_total_) {
        begin_tensor_table();
    } else {
        begin_next_metadata_key();
    }
}

void Parser::handle_array_type(uint64_t value) {
    const uint32_t type = static_cast<uint32_t>(value);
    if (!valid_value_type(type)) {
        fail(ErrorCode::InvalidValueType, "unknown GGUF array element type", field_start_offset_);
        return;
    }
    pending_array_type_ = static_cast<ValueType>(type);
    begin_field(Field::ArrayLength, 8);
}

void Parser::handle_array_length(uint64_t value) {
    if (value > config_.max_array_length) {
        fail(ErrorCode::ArrayLengthTooLarge, "array length exceeds configured safety limit",
             field_start_offset_);
        return;
    }

    const uint32_t new_depth = static_cast<uint32_t>(array_depth_) + 1;
    if (new_depth > config_.max_array_depth || new_depth > kHardMaxArrayDepth) {
        fail(ErrorCode::DepthExceeded, "array nesting depth exceeds hard limit of 16",
             field_start_offset_);
        return;
    }

    handler_.on_array_begin(ArrayBeginInfo{
        metadata_done_, new_depth, pending_array_type_, value});

    ArrayFrame& frame = array_stack_[array_depth_++];
    frame.element_type = pending_array_type_;
    frame.depth = new_depth;
    frame.length = value;
    frame.remaining = value;
    frame.current_index = 0;

    start_next_array_element();
}

void Parser::start_next_array_element() {
    if (array_depth_ == 0) {
        return;
    }
    ArrayFrame& frame = array_stack_[static_cast<size_t>(array_depth_) - 1];
    if (frame.remaining == 0) {
        close_array();
        return;
    }

    frame.current_index = frame.length - frame.remaining;
    path_[static_cast<size_t>(array_depth_) - 1] = frame.current_index;
    current_scalar_type_ = frame.element_type;

    switch (frame.element_type) {
        case ValueType::String:
            begin_field(Field::ArrayStringLength, 8);
            break;
        case ValueType::Array:
            array_header_context_ = ArrayHeaderContext::ArrayElement;
            begin_field(Field::ArrayType, 4);
            break;
        default:
            begin_field(Field::ArrayScalar, scalar_width(frame.element_type));
            break;
    }
}

void Parser::handle_array_scalar(uint64_t value) {
    if (array_depth_ == 0) {
        fail(ErrorCode::InvalidValueType, "array scalar outside array", stream_offset_);
        return;
    }
    const ArrayFrame& frame = array_stack_[static_cast<size_t>(array_depth_) - 1];
    if (frame.element_type == ValueType::Bool && value > 1) {
        fail(ErrorCode::InvalidValueType, "GGUF boolean must be 0 or 1", field_start_offset_);
        return;
    }

    const uint64_t element_index = frame.length - frame.remaining;
    handler_.on_scalar(ScalarInfo{
        metadata_done_, element_index, current_path(), frame.element_type, value});
    finish_array_element();
}

void Parser::finish_array_element() {
    if (array_depth_ == 0) {
        finish_metadata_value();
        return;
    }
    ArrayFrame& frame = array_stack_[static_cast<size_t>(array_depth_) - 1];
    if (frame.remaining == 0) {
        close_array();
        return;
    }
    --frame.remaining;
    if (frame.remaining == 0) {
        close_array();
    } else {
        start_next_array_element();
    }
}

void Parser::close_array() {
    if (array_depth_ == 0) {
        return;
    }
    const ArrayFrame& frame = array_stack_[static_cast<size_t>(array_depth_) - 1];
    handler_.on_array_end(ArrayEndInfo{metadata_done_, frame.depth, frame.length});
    --array_depth_;

    if (array_depth_ == 0) {
        finish_metadata_value();
    } else {
        finish_array_element();
    }
}

void Parser::begin_tensor_table() {
    tensor_done_ = 0;
    if (tensor_total_ == 0) {
        enter_header_padding();
    } else {
        begin_next_tensor_name();
    }
}

void Parser::begin_next_tensor_name() {
    begin_field(Field::TensorNameLength, 8);
}

void Parser::handle_tensor_name_length(uint64_t value) {
    start_string(StringSlot::TensorName, tensor_done_, value);
}

void Parser::handle_tensor_ndims(uint64_t value) {
    tensor_ndims_ = static_cast<uint32_t>(value);
    if (tensor_ndims_ == 0 || tensor_ndims_ > config_.max_tensor_dims ||
        tensor_ndims_ > kHardMaxTensorDims) {
        fail(ErrorCode::InvalidTensorDimensions, "tensor ndims must be in [1, 4]",
             field_start_offset_);
        return;
    }
    tensor_dims_read_ = 0;
    begin_field(Field::TensorDim, 8);
}

void Parser::handle_tensor_dim(uint64_t value) {
    if (value == 0) {
        fail(ErrorCode::InvalidTensorDimensions, "tensor dimensions must be non-zero",
             field_start_offset_);
        return;
    }
    tensor_dims_[tensor_dims_read_++] = value;
    if (tensor_dims_read_ < tensor_ndims_) {
        begin_field(Field::TensorDim, 8);
    } else {
        begin_field(Field::TensorType, 4);
    }
}

void Parser::handle_tensor_type(uint64_t value) {
    tensor_type_ = static_cast<uint32_t>(value);

    uint64_t elements = 1;
    for (uint32_t i = 0; i < tensor_ndims_; ++i) {
        if (__builtin_mul_overflow(elements, tensor_dims_[i], &elements)) {
            fail(ErrorCode::TensorSizeOverflow, "tensor element count overflowed uint64",
                 field_start_offset_);
            return;
        }
    }

    TensorSizeResolver resolver = config_.tensor_size_resolver;
    if (resolver == nullptr) {
        resolver = &default_tensor_size;
    }
    tensor_size_known_ = resolver(
        tensor_type_, std::span<const uint64_t>{tensor_dims_.data(), tensor_ndims_},
        tensor_bytes_);
    if (!tensor_size_known_) {
        tensor_bytes_ = 0;
    }
    begin_field(Field::TensorOffset, 8);
}

void Parser::handle_tensor_offset(uint64_t value) {
    tensor_offset_ = value;
    if (tensor_offset_ % static_cast<uint64_t>(alignment_) != 0) {
        fail(ErrorCode::TensorOffsetAlignment,
             "tensor offset is not aligned to the active alignment", field_start_offset_);
        return;
    }

    if (tensor_done_ == 0) {
        if (config_.strict_offsets && tensor_offset_ != 0) {
            fail(ErrorCode::TensorOffsetDiscontinuity,
                 "first tensor offset must be zero in strict layout mode",
                 field_start_offset_);
            return;
        }
    } else if (have_previous_tensor_ && previous_tensor_size_known_) {
        uint64_t previous_end = 0;
        if (__builtin_add_overflow(previous_tensor_offset_, previous_tensor_bytes_,
                                   &previous_end)) {
            fail(ErrorCode::TensorSizeOverflow, "tensor offset range overflowed uint64",
                 field_start_offset_);
            return;
        }
        if (tensor_offset_ < previous_end) {
            fail(ErrorCode::TensorOffsetDiscontinuity,
                 "tensor offsets overlap or are not monotonic", field_start_offset_);
            return;
        }
        if (config_.strict_offsets) {
            bool overflow = false;
            const uint64_t expected = align_up(previous_end, alignment_, overflow);
            if (overflow || tensor_offset_ != expected) {
                fail(ErrorCode::TensorOffsetDiscontinuity,
                     "tensor offset does not follow aligned contiguous layout",
                     field_start_offset_);
                return;
            }
        }
    }

    handler_.on_tensor_info(TensorInfo{
        tensor_done_,
        string_declared_,
        tensor_ndims_,
        std::span<const uint64_t>{tensor_dims_.data(), tensor_ndims_},
        tensor_type_,
        tensor_offset_,
        tensor_bytes_,
        tensor_size_known_,
    });

    previous_tensor_offset_ = tensor_offset_;
    previous_tensor_bytes_ = tensor_bytes_;
    previous_tensor_size_known_ = tensor_size_known_;
    have_previous_tensor_ = true;
    ++tensor_done_;

    if (tensor_done_ < tensor_total_) {
        begin_next_tensor_name();
    } else {
        enter_header_padding();
    }
}

void Parser::enter_header_padding() {
    bool overflow = false;
    const uint64_t aligned_end = align_up(stream_offset_, alignment_, overflow);
    if (overflow) {
        fail(ErrorCode::StreamOverflow, "alignment calculation overflowed", stream_offset_);
        return;
    }
    const uint64_t length = aligned_end - stream_offset_;
    start_padding(PaddingLocation::Header, tensor_total_ == 0 ? UINT64_MAX : 0, 0, length);
}

void Parser::start_padding(PaddingLocation location, uint64_t tensor_index,
                           uint64_t data_relative_offset, uint64_t length) {
    padding_location_ = location;
    padding_tensor_index_ = tensor_index;
    padding_start_offset_ = stream_offset_;
    padding_data_cursor_ = data_relative_offset;
    padding_length_total_ = length;
    padding_remaining_ = length;
    padding_hash_ = 0xcbf29ce484222325ULL;
    padding_all_zero_ = true;
    phase_ = Phase::ReadPadding;

    if (length == 0) {
        complete_padding();
    }
}

void Parser::read_padding(std::span<const std::byte>& cursor) {
    const uint64_t wanted64 = std::min<uint64_t>(static_cast<uint64_t>(cursor.size()),
                                                 padding_remaining_);
    const size_t wanted = static_cast<size_t>(wanted64);
    for (size_t i = 0; i < wanted; ++i) {
        const uint8_t byte = static_cast<uint8_t>(cursor[i]);
        padding_hash_ = fnv1a64_byte(padding_hash_, byte);
        if (byte != 0) {
            padding_all_zero_ = false;
            if (config_.require_zero_padding) {
                fail(ErrorCode::PaddingByteMismatch, "alignment padding contains non-zero byte",
                     stream_offset_ + static_cast<uint64_t>(i));
                return;
            }
        }
    }
    if (!add_offset(wanted)) {
        return;
    }
    cursor = cursor.subspan(wanted);
    padding_remaining_ -= wanted;
    total_padding_bytes_ += wanted;

    if (padding_remaining_ == 0) {
        complete_padding();
    }
}

void Parser::complete_padding() {
    handler_.on_padding(PaddingInfo{
        padding_location_,
        padding_tensor_index_,
        padding_start_offset_,
        padding_data_cursor_,
        padding_length_total_,
        padding_hash_,
        alignment_,
        padding_all_zero_,
    });

    if (padding_location_ == PaddingLocation::Header) {
        if (tensor_total_ == 0) {
            complete_stream();
        } else {
            enter_tensor_payload(0);
        }
    } else {
        enter_tensor_payload(padding_tensor_index_);
    }
}

void Parser::enter_tensor_payload(uint64_t index) {
    current_tensor_index_ = index;
    payload_block_len_ = 0;
    payload_block_index_ = 0;
    payload_hash_ = 0xcbf29ce484222325ULL;
    current_payload_total_ = 0;
    opaque_payload_ = false;

    if (layout_ == nullptr) {
        opaque_payload_ = true;
        current_tensor_index_ = UINT64_MAX;
        payload_remaining_ = UINT64_MAX;
        handler_.on_tensor_payload_start(
            PayloadStartInfo{UINT64_MAX, 0, UINT64_MAX, tensor_type_});
        phase_ = Phase::ReadPayload;
        return;
    }

    const TensorLayoutEntry* entry = layout_->tensor_layout(index);
    if (entry == nullptr) {
        fail(ErrorCode::MissingTensorLayout, "tensor layout source has no requested tensor",
             stream_offset_);
        return;
    }
    if (!entry->size_known) {
        fail(ErrorCode::UnknownTensorType,
             "tensor byte size is unavailable for sequential payload framing", stream_offset_);
        return;
    }

    current_payload_total_ = entry->payload_bytes;
    payload_remaining_ = entry->payload_bytes;
    handler_.on_tensor_payload_start(PayloadStartInfo{
        index, entry->offset, entry->payload_bytes, entry->ggml_type});
    phase_ = Phase::ReadPayload;

    if (payload_remaining_ == 0) {
        complete_tensor_payload();
    }
}

void Parser::read_payload(std::span<const std::byte>& cursor) {
    const uint64_t available = static_cast<uint64_t>(cursor.size());
    const uint64_t wanted64 = opaque_payload_ ? available
                                              : std::min(available, payload_remaining_);
    const size_t wanted = static_cast<size_t>(wanted64);
    const std::byte* source = cursor.data();

    size_t position = 0;
    while (position < wanted && error_.code == ErrorCode::None) {
        const size_t space = static_cast<size_t>(kPayloadBlockBytes) - payload_block_len_;
        const size_t chunk = std::min(wanted - position, space);
        std::memcpy(payload_block_.data() + payload_block_len_, source + position, chunk);
        for (size_t i = 0; i < chunk; ++i) {
            payload_hash_ = fnv1a64_byte(
                payload_hash_, static_cast<uint8_t>(source[position + i]));
        }
        payload_block_len_ = static_cast<uint32_t>(payload_block_len_ + chunk);
        position += chunk;

        if (payload_block_len_ == kPayloadBlockBytes) {
            emit_payload_block(kPayloadBlockBytes);
            payload_block_len_ = 0;
        }
    }
    if (error_.code != ErrorCode::None) {
        return;
    }
    if (!add_offset(wanted)) {
        return;
    }
    cursor = cursor.subspan(wanted);
    total_payload_bytes_ += wanted;

    if (!opaque_payload_) {
        payload_remaining_ -= wanted64;
        if (payload_remaining_ == 0) {
            complete_tensor_payload();
        }
    }
}

void Parser::emit_payload_block(size_t length) {
    handler_.on_tensor_data(PayloadDataInfo{
        current_tensor_index_,
        payload_block_index_++,
        payload_hash_,
        std::span<const std::byte>{payload_block_.data(), length},
    });
}

void Parser::complete_tensor_payload() {
    if (payload_block_len_ != 0) {
        emit_payload_block(static_cast<size_t>(payload_block_len_));
    }
    handler_.on_tensor_payload_end(PayloadEndInfo{
        current_tensor_index_, current_payload_total_, payload_hash_});

    const uint64_t next_index = current_tensor_index_ + 1;
    if (next_index >= tensor_total_ || layout_ == nullptr) {
        complete_stream();
        return;
    }

    const TensorLayoutEntry* current = layout_->tensor_layout(current_tensor_index_);
    const TensorLayoutEntry* next = layout_->tensor_layout(next_index);
    if (current == nullptr || next == nullptr) {
        fail(ErrorCode::MissingTensorLayout, "tensor layout source has incomplete table",
             stream_offset_);
        return;
    }

    uint64_t current_end = 0;
    if (__builtin_add_overflow(current->offset, current->payload_bytes, &current_end)) {
        fail(ErrorCode::TensorSizeOverflow, "tensor layout end overflowed uint64", stream_offset_);
        return;
    }
    if (next->offset < current_end) {
        fail(ErrorCode::TensorOffsetDiscontinuity, "next tensor offset overlaps previous payload",
             stream_offset_);
        return;
    }

    start_padding(PaddingLocation::BetweenTensors, next_index, current_end,
                  next->offset - current_end);
}

void Parser::complete_stream() {
    if (phase_ == Phase::Complete) {
        return;
    }
    handler_.on_complete(ValidationReport{
        stream_offset_,
        metadata_total_,
        tensor_total_,
        alignment_,
        total_padding_bytes_,
        total_payload_bytes_,
        config_.strict_offsets,
        config_.require_zero_padding,
    });
    phase_ = Phase::Complete;
}

}  // namespace gguf_stream
