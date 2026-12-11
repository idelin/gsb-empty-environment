#include "mxf_klv/mxf_klv.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <utility>

namespace mxf_klv {

EventListener::~EventListener() = default;

namespace {

constexpr Key kUniversalPrefix = {
    0x06, 0x0E, 0x2B, 0x34, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

constexpr std::array<Byte, 13> kPartitionBase = {
    0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01,
    0x0D, 0x01, 0x02, 0x01, 0x01};

constexpr Key kFillItemSmpteKey = {
    0x06, 0x0E, 0x2B, 0x34, 0x01, 0x01, 0x01, 0x02,
    0x03, 0x01, 0x02, 0x10, 0x01, 0x00, 0x00, 0x00};

constexpr Key kFillItemInteropKey = {
    0x06, 0x0E, 0x2B, 0x34, 0x01, 0x01, 0x01, 0x01,
    0x03, 0x01, 0x02, 0x10, 0x01, 0x00, 0x00, 0x00};

constexpr std::array<Byte, 12> kEssenceElementPrefix = {
    0x06, 0x0E, 0x2B, 0x34, 0x01, 0x02, 0x01, 0x01,
    0x0D, 0x01, 0x03, 0x01};

constexpr Key kSystemMetadataPackKey = {
    0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01,
    0x0D, 0x01, 0x03, 0x01, 0x04, 0x01, 0x01, 0x00};

constexpr Key kEncryptedTripletKey = {
    0x06, 0x0E, 0x2B, 0x34, 0x02, 0x04, 0x01, 0x07,
    0x0D, 0x01, 0x03, 0x01, 0x02, 0x7E, 0x01, 0x00};

PartitionStatus status_from_byte(Byte value) noexcept {
    switch (static_cast<PartitionStatus>(value)) {
    case PartitionStatus::OpenIncomplete:
    case PartitionStatus::ClosedIncomplete:
    case PartitionStatus::OpenComplete:
    case PartitionStatus::ClosedComplete:
    case PartitionStatus::GenericStream:
        return static_cast<PartitionStatus>(value);
    case PartitionStatus::Unknown:
        return PartitionStatus::Unknown;
    }
    return PartitionStatus::Unknown;
}

KeyClassification classify_key_impl(const Key& key) {
    KeyClassification result;

    if (key[0] != kUniversalPrefix[0] || key[1] != kUniversalPrefix[1] ||
        key[2] != kUniversalPrefix[2] || key[3] != kUniversalPrefix[3]) {
        return result;
    }

    if (std::equal(key.begin(), key.begin() + 13, kPartitionBase.begin())) {
        switch (key[13]) {
        case 0x01:
            result.item = ItemClass::PrimerPack;
            return result;

        case 0x02:
            result.item = ItemClass::PartitionPack;
            result.partition = PartitionKind::Header;
            result.partition_status = status_from_byte(key[14]);
            return result;

        case 0x03:
            result.item = ItemClass::PartitionPack;
            if (key[14] == static_cast<Byte>(PartitionStatus::GenericStream)) {
                result.partition = PartitionKind::GenericStreamBody;
                result.partition_status = PartitionStatus::GenericStream;
            } else {
                result.partition = PartitionKind::Body;
                result.partition_status = status_from_byte(key[14]);
            }
            return result;

        case 0x04:
            result.item = ItemClass::PartitionPack;
            result.partition = PartitionKind::Footer;
            result.partition_status = status_from_byte(key[14]);
            return result;

        case 0x11:
            result.item = ItemClass::RandomIndexPack;
            return result;

        default:
            break;
        }
    }

    if (key == kFillItemSmpteKey || key == kFillItemInteropKey) {
        result.item = ItemClass::FillItem;
        return result;
    }

    if (key == kSystemMetadataPackKey) {
        result.item = ItemClass::SystemMetadataPack;
        return result;
    }

    if (key == kEncryptedTripletKey) {
        result.item = ItemClass::EncryptedTriplet;
        return result;
    }

    if (std::equal(key.begin(), key.begin() + 12, kEssenceElementPrefix.begin())) {
        result.item = ItemClass::EssenceElement;
        return result;
    }

    // Common MXF local-set UL shape: SMPTE header, registered MXF metadata
    // designator, version 01 01, ST 377 dictionary node 0D 01.
    if (key[4] == 0x02 && key[6] == 0x01 && key[7] == 0x01 &&
        key[8] == 0x0D && key[9] == 0x01) {
        result.item = ItemClass::LocalSet;
    }

    return result;
}

// Sliding 16-byte window used for chunk-safe partition resynchronization.
struct PartitionWindow {
    Key window{};
    std::size_t count = 0;
    std::uint64_t start = 0;

    void reset() noexcept {
        *this = PartitionWindow{};
    }

    bool feed(Byte byte, std::uint64_t offset, Key& candidate) {
        if (count < kKeySize) {
            window[count++] = byte;
            if (count == kKeySize) {
                start = offset - (kKeySize - 1);
            }
        } else {
            std::memmove(window.data(), window.data() + 1, kKeySize - 1);
            window[kKeySize - 1] = byte;
            start = offset - (kKeySize - 1);
        }

        if (count == kKeySize && is_partition_pack_key(window)) {
            candidate = window;
            return true;
        }
        return false;
    }
};

std::string hex_byte(Byte value) {
    static constexpr char digits[] = "0123456789abcdef";
    return {digits[value >> 4], digits[value & 0x0F]};
}

std::string format_hex_offset(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llx",
                  static_cast<unsigned long long>(value));
    return buffer;
}

} // namespace

Key make_key(std::initializer_list<Byte> bytes) {
    Key key{};
    std::size_t index = 0;
    for (Byte value : bytes) {
        if (index < key.size()) {
            key[index++] = value;
        }
    }
    return key;
}

Key partition_pack_key(PartitionKind kind, PartitionStatus status) {
    Key key = {
        0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01,
        0x0D, 0x01, 0x02, 0x01, 0x01, 0x02, 0x01, 0x00};

    switch (kind) {
    case PartitionKind::Header:
        key[13] = 0x02;
        break;
    case PartitionKind::Body:
    case PartitionKind::GenericStreamBody:
        key[13] = 0x03;
        break;
    case PartitionKind::Footer:
        key[13] = 0x04;
        break;
    case PartitionKind::Unknown:
        break;
    }

    if (status == PartitionStatus::GenericStream) {
        key[14] = static_cast<Byte>(PartitionStatus::GenericStream);
    } else {
        key[14] = static_cast<Byte>(status);
    }
    return key;
}

KeyClassification classify_key(const Key& key) {
    return classify_key_impl(key);
}

bool is_partition_pack_key(const Key& key) {
    return classify_key_impl(key).partition != PartitionKind::Unknown;
}

const char* item_class_name(ItemClass item) noexcept {
    switch (item) {
    case ItemClass::Unknown: return "unknown";
    case ItemClass::PartitionPack: return "partition-pack";
    case ItemClass::PrimerPack: return "primer-pack";
    case ItemClass::LocalSet: return "local-set";
    case ItemClass::FillItem: return "fill-item";
    case ItemClass::RandomIndexPack: return "random-index-pack";
    case ItemClass::EssenceElement: return "essence-element";
    case ItemClass::SystemMetadataPack: return "system-metadata-pack";
    case ItemClass::EncryptedTriplet: return "encrypted-triplet";
    }
    return "unknown";
}

const char* partition_kind_name(PartitionKind kind) noexcept {
    switch (kind) {
    case PartitionKind::Unknown: return "unknown";
    case PartitionKind::Header: return "header";
    case PartitionKind::Body: return "body";
    case PartitionKind::Footer: return "footer";
    case PartitionKind::GenericStreamBody: return "generic-stream-body";
    }
    return "unknown";
}

const char* partition_status_name(PartitionStatus status) noexcept {
    switch (status) {
    case PartitionStatus::Unknown: return "unknown";
    case PartitionStatus::OpenIncomplete: return "open-incomplete";
    case PartitionStatus::ClosedIncomplete: return "closed-incomplete";
    case PartitionStatus::OpenComplete: return "open-complete";
    case PartitionStatus::ClosedComplete: return "closed-complete";
    case PartitionStatus::GenericStream: return "generic-stream";
    }
    return "unknown";
}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "none";
    case ErrorCode::IllegalKeyPrefix: return "illegal-key-prefix";
    case ErrorCode::LengthByteOutOfRange: return "length-byte-out-of-range";
    case ErrorCode::TruncatedKey: return "truncated-key";
    case ErrorCode::TruncatedLength: return "truncated-length";
    case ErrorCode::TruncatedValue: return "truncated-value";
    case ErrorCode::LocalSetLengthMismatch: return "local-set-length-mismatch";
    case ErrorCode::UnclosedIndefiniteBlock: return "unclosed-indefinite-block";
    case ErrorCode::TruncatedStream: return "truncated-stream";
    }
    return "unknown";
}

std::string key_to_hex(const Key& key) {
    std::string result;
    result.reserve(key.size() * 2);
    for (Byte value : key) {
        result += hex_byte(value);
    }
    return result;
}

struct Parser::Impl {
    EventListener& listener;
    Config config;

    std::vector<Byte> block_buffer;
    std::size_t block_size = kDefaultPayloadBlockSize;
    std::size_t block_used = 0;
    std::uint64_t block_start = 0;
    std::uint64_t chunk_index = 0;

    std::uint64_t total_fed = 0;
    bool finished = false;

    enum class State { Key, Length, Value, Recovery, Failed, Done };
    State state = State::Key;

    std::uint64_t item_count = 0;
    std::uint64_t error_count = 0;
    ErrorInfo last_error;

    Key key{};
    std::size_t key_have = 0;
    std::uint64_t key_start = 0;
    KeyClassification classification;

    std::array<Byte, 9> length_raw{};
    std::size_t length_have = 0;
    std::uint64_t length_start = 0;
    LengthForm length_form = LengthForm::Short;
    std::uint8_t length_field_size = 0;
    std::uint64_t declared_length = 0;
    std::uint64_t value_start = 0;
    std::uint64_t value_remaining = 0;
    bool indefinite = false;

    bool local_active = false;
    enum class LocalState { Tag, Length, Value };
    LocalState local_state = LocalState::Tag;
    std::array<Byte, 2> tag_raw{};
    std::size_t tag_have = 0;
    std::uint64_t tag_start = 0;
    std::uint16_t local_tag = 0;

    std::array<Byte, 9> local_length_raw{};
    std::size_t local_length_have = 0;
    std::uint64_t local_length_start = 0;
    LengthForm local_length_form = LengthForm::Short;
    std::uint8_t local_length_size = 0;
    std::uint64_t local_value_length = 0;
    std::uint64_t local_value_remaining = 0;
    std::uint64_t local_value_start = 0;

    PartitionWindow recovery_window;
    PartitionWindow indefinite_window;
    std::array<Byte, 15> indefinite_hold{};
    std::size_t indefinite_hold_len = 0;
    std::uint64_t indefinite_hold_base = 0;
    std::uint64_t indefinite_content_end = 0;
    bool indefinite_prev_zero = false;

    Impl(EventListener& event_listener, Config parser_config)
        : listener(event_listener), config(std::move(parser_config)) {
        block_size = std::clamp(config.payload_block_size, std::size_t{1},
                                kMaxPayloadBlockSize);
        block_buffer.resize(block_size);
        emit_stream_start();
    }

    void reset_all() {
        block_used = 0;
        block_start = 0;
        chunk_index = 0;
        total_fed = 0;
        finished = false;
        state = State::Key;
        item_count = 0;
        error_count = 0;
        last_error = ErrorInfo{};
        key = Key{};
        key_have = 0;
        key_start = 0;
        classification = KeyClassification{};
        length_raw.fill(0);
        length_have = 0;
        length_start = 0;
        length_form = LengthForm::Short;
        length_field_size = 0;
        declared_length = 0;
        value_start = 0;
        value_remaining = 0;
        indefinite = false;
        local_active = false;
        local_state = LocalState::Tag;
        tag_raw.fill(0);
        tag_have = 0;
        tag_start = 0;
        local_tag = 0;
        local_length_raw.fill(0);
        local_length_have = 0;
        local_length_start = 0;
        local_length_form = LengthForm::Short;
        local_length_size = 0;
        local_value_length = 0;
        local_value_remaining = 0;
        local_value_start = 0;
        recovery_window.reset();
        indefinite_window.reset();
        indefinite_hold.fill(0);
        indefinite_hold_len = 0;
        indefinite_hold_base = 0;
        indefinite_content_end = 0;
        indefinite_prev_zero = false;
        emit_stream_start();
    }

    Event base_event(Event::Type type, std::uint64_t offset) const {
        Event event;
        event.type = type;
        event.offset = offset;
        event.key = key;
        event.item = classification.item;
        event.partition = classification.partition;
        event.partition_status = classification.partition_status;
        event.length_form = length_form;
        event.length_field_size = length_field_size;
        return event;
    }

    void emit(const Event& event) {
        listener.on_event(event);
    }

    void emit_stream_start() {
        Event event{};
        event.type = Event::Type::StreamStart;
        emit(event);
    }

    void report_error(ErrorCode code, std::uint64_t offset,
                       std::uint64_t detail_offset, std::string message) {
        ErrorInfo info{code, offset, detail_offset, std::move(message)};
        last_error = info;
        ++error_count;
        Event event = base_event(Event::Type::Error, offset);
        event.error = info;
        emit(event);
    }

    void begin_recovery() {
        if (config.recover_at_partition) {
            state = State::Recovery;
            recovery_window.reset();
        } else {
            state = State::Failed;
        }
    }

    void adopt_recovered_key(const Key& candidate, std::uint64_t start) {
        key = candidate;
        key_have = kKeySize;
        key_start = start;
        classification = classify_key(key);

        length_raw.fill(0);
        length_have = 0;
        length_start = 0;
        length_form = LengthForm::Short;
        length_field_size = 0;
        declared_length = 0;
        value_start = 0;
        value_remaining = 0;
        indefinite = false;
        local_active = false;
        reset_local_framing();

        state = State::Length;
        Event event = base_event(Event::Type::Recovery, start);
        emit(event);
    }

    void reset_block(std::uint64_t start) {
        block_used = 0;
        block_start = start;
        chunk_index = 0;
    }

    Event make_payload_event(Event::Type type, std::uint64_t offset,
                             std::size_t length,
                             std::span<const Byte> data) {
        Event event = base_event(type, offset);
        event.end_offset = offset + length;
        event.length = length;
        event.chunk_index = chunk_index++;
        event.data = data;
        if (type == Event::Type::LocalValueChunk) {
            event.value_offset = local_value_start;
            event.local_tag = local_tag;
            event.tag_offset = tag_start;
        } else {
            event.value_offset = value_start;
        }
        return event;
    }

    void pump_block(const Byte* data, std::size_t length,
                    std::uint64_t offset, Event::Type type) {
        std::size_t input_pos = 0;
        while (input_pos < length) {
            if (block_used == 0) {
                if (length - input_pos >= block_size) {
                    Event event = make_payload_event(
                        type, offset + input_pos, block_size,
                        std::span<const Byte>(data + input_pos, block_size));
                    emit(event);
                    input_pos += block_size;
                } else {
                    const std::size_t take = length - input_pos;
                    std::memcpy(block_buffer.data(), data + input_pos, take);
                    block_used = take;
                    block_start = offset + input_pos;
                    input_pos = length;
                }
            } else {
                const std::size_t room = block_size - block_used;
                const std::size_t take = std::min(room, length - input_pos);
                std::memcpy(block_buffer.data() + block_used,
                            data + input_pos, take);
                block_used += take;
                input_pos += take;
                if (block_used == block_size) {
                    Event event = make_payload_event(
                        type, block_start, block_size,
                        std::span<const Byte>(block_buffer.data(), block_size));
                    emit(event);
                    block_used = 0;
                }
            }
        }
    }

    void flush_block(Event::Type type) {
        if (block_used == 0) {
            return;
        }
        Event event = make_payload_event(
            type, block_start, block_used,
            std::span<const Byte>(block_buffer.data(), block_used));
        emit(event);
        block_used = 0;
    }

    void reset_local_framing() {
        local_state = LocalState::Tag;
        tag_raw.fill(0);
        tag_have = 0;
        tag_start = 0;
        local_tag = 0;
        local_length_raw.fill(0);
        local_length_have = 0;
        local_length_start = 0;
        local_length_form = LengthForm::Short;
        local_length_size = 0;
        local_value_length = 0;
        local_value_remaining = 0;
        local_value_start = 0;
    }

    bool should_parse_local_set() const {
        if (!config.parse_local_sets) {
            return false;
        }
        if (config.parse_all_local_sets) {
            return true;
        }
        if (classification.item == ItemClass::PartitionPack ||
            classification.item == ItemClass::PrimerPack ||
            classification.item == ItemClass::LocalSet) {
            return true;
        }
        for (const Key& configured : config.local_set_keys) {
            if (configured == key) {
                return true;
            }
        }
        return false;
    }

    void emit_item_start() {
        ++item_count;
        Event event = base_event(Event::Type::ItemStart, key_start);
        event.end_offset = value_start;
        event.length = declared_length;
        event.value_offset = value_start;
        event.length_form = length_form;
        event.length_field_size = length_field_size;
        emit(event);
    }

    void complete_item() {
        flush_block(Event::Type::PayloadChunk);

        const std::uint64_t item_end = indefinite
            ? indefinite_content_end
            : value_start + declared_length;
        Event event = base_event(Event::Type::ItemEnd, item_end);
        event.end_offset = item_end;
        event.length = indefinite ? item_end - value_start : declared_length;
        event.value_offset = value_start;
        emit(event);

        state = State::Key;
        key = Key{};
        key_have = 0;
        key_start = 0;
        classification = KeyClassification{};
        length_raw.fill(0);
        length_have = 0;
        length_start = 0;
        length_form = LengthForm::Short;
        length_field_size = 0;
        declared_length = 0;
        value_start = 0;
        value_remaining = 0;
        indefinite = false;
        local_active = false;
        reset_local_framing();
        indefinite_window.reset();
        indefinite_hold_len = 0;
        indefinite_content_end = 0;
        indefinite_prev_zero = false;
        block_used = 0;
    }

    void complete_length_header() {
        value_start = length_start + length_field_size;
        if (length_form == LengthForm::Indefinite) {
            indefinite = true;
            value_remaining = 0;
            indefinite_window.reset();
            indefinite_hold_len = 0;
            indefinite_content_end = 0;
            indefinite_prev_zero = false;
        } else {
            indefinite = false;
            value_remaining = declared_length;
        }

        local_active = should_parse_local_set();
        reset_local_framing();
        reset_block(value_start);
        emit_item_start();

        if (!indefinite && declared_length == 0) {
            complete_item();
        } else {
            state = State::Value;
        }
    }

    std::size_t process_key(const Byte* data, std::size_t size,
                            std::size_t pos, std::uint64_t base) {
        while (pos < size && key_have < kKeySize) {
            const Byte value = data[pos];
            const std::uint64_t absolute = base + pos;
            key[key_have] = value;
            if (key_have == 0) {
                key_start = absolute;
            }

            if (key_have < 4 && value != kUniversalPrefix[key_have]) {
                const std::size_t consumed = key_have + 1;
                ++key_have;
                ++pos;
                std::string message =
                    "illegal KLV key prefix at offset " +
                    std::to_string(key_start) + " (" +
                    format_hex_offset(key_start) +
                    "): expected 06 0e 2b 34";
                report_error(ErrorCode::IllegalKeyPrefix, key_start,
                             key_start + 4, std::move(message));
                begin_recovery();
                if (state == State::Recovery) {
                    recovery_window.reset();
                    for (std::size_t i = 0; i < key_have; ++i) {
                        Key candidate{};
                        if (recovery_window.feed(key[i], key_start + i,
                                                  candidate)) {
                            adopt_recovered_key(candidate,
                                               recovery_window.start);
                            break;
                        }
                    }
                }
                (void)consumed;
                return pos;
            }

            ++key_have;
            ++pos;
        }

        if (key_have == kKeySize) {
            classification = classify_key(key);
            length_raw.fill(0);
            length_have = 0;
            length_start = 0;
            state = State::Length;
        }
        return pos;
    }

    std::size_t process_length(const Byte* data, std::size_t size,
                               std::size_t pos, std::uint64_t base) {
        while (pos < size && length_have < 9) {
            const Byte value = data[pos];
            const std::uint64_t absolute = base + pos;
            if (length_have == 0) {
                length_start = absolute;
            }
            length_raw[length_have] = value;
            ++length_have;
            ++pos;

            if (length_have == 1) {
                if (value < 0x80) {
                    length_form = LengthForm::Short;
                    length_field_size = 1;
                    declared_length = value;
                    complete_length_header();
                    return pos;
                }

                if (value == 0x80) {
                    length_form = LengthForm::Indefinite;
                    length_field_size = 1;
                    declared_length = std::numeric_limits<std::uint64_t>::max();
                    complete_length_header();
                    return pos;
                }

                const unsigned continuation_bytes = value & 0x7F;
                if (continuation_bytes > kMaxBerLengthBytes ||
                    continuation_bytes > config.max_long_length_bytes) {
                    std::string message =
                        "BER length byte at offset " +
                        std::to_string(length_start) + " declares " +
                        std::to_string(continuation_bytes) +
                        " continuation bytes; limit is " +
                        std::to_string(kMaxBerLengthBytes);
                    report_error(ErrorCode::LengthByteOutOfRange, length_start,
                                 absolute, std::move(message));
                    begin_recovery();
                    if (state == State::Recovery) {
                        recovery_window.reset();
                        Key candidate{};
                        if (recovery_window.feed(length_raw[0], length_start,
                                                  candidate)) {
                            adopt_recovered_key(candidate,
                                               recovery_window.start);
                        }
                    }
                    return pos;
                }
            }

            const unsigned expected_total =
                static_cast<unsigned>(length_raw[0] & 0x7F) + 1U;
            if (length_have == expected_total) {
                std::uint64_t decoded = 0;
                for (std::size_t i = 1; i < length_have; ++i) {
                    decoded = (decoded << 8) | length_raw[i];
                }
                length_form = LengthForm::Long;
                length_field_size = static_cast<std::uint8_t>(length_have);
                declared_length = decoded;
                complete_length_header();
                return pos;
            }
        }
        return pos;
    }

    void finish_local_header() {
        local_value_start = local_length_start + local_length_size;
        const std::uint64_t outer_end = value_start + declared_length;

        if (local_value_length > value_remaining) {
            std::string message =
                "local tag 0x" + [this] {
                    char buffer[5];
                    std::snprintf(buffer, sizeof(buffer), "%04x", local_tag);
                    return std::string(buffer);
                }() +
                " length " + std::to_string(local_value_length) +
                " exceeds remaining local-set bytes " +
                std::to_string(value_remaining) + " at offset " +
                std::to_string(local_length_start);
            report_error(ErrorCode::LocalSetLengthMismatch, local_length_start,
                         outer_end, std::move(message));
            begin_recovery();
            return;
        }

        local_value_remaining = local_value_length;
        reset_block(local_value_start);

        Event start = base_event(Event::Type::LocalTagStart, tag_start);
        start.end_offset = local_value_start;
        start.length = local_value_length;
        start.value_offset = local_value_start;
        start.local_tag = local_tag;
        start.tag_offset = tag_start;
        start.length_form = local_length_form;
        start.length_field_size = local_length_size;
        emit(start);

        if (local_value_length == 0) {
            Event end = base_event(Event::Type::LocalTagEnd, local_value_start);
            end.end_offset = local_value_start;
            end.length = 0;
            end.value_offset = local_value_start;
            end.local_tag = local_tag;
            end.tag_offset = tag_start;
            emit(end);
            reset_local_framing();
        } else {
            local_state = LocalState::Value;
        }
    }

    std::size_t process_value(const Byte* data, std::size_t size,
                             std::size_t pos, std::uint64_t base) {
        if (indefinite) {
            return process_indefinite(data, size, pos, base);
        }

        const std::size_t segment = size - pos;
        std::size_t available =
            static_cast<std::size_t>(std::min<std::uint64_t>(
                segment, value_remaining));

        if (!local_active) {
            pump_block(data + pos, available, base + pos,
                        Event::Type::PayloadChunk);
            pos += available;
            value_remaining -= available;
            if (value_remaining == 0) {
                complete_item();
            }
            return pos;
        }

        while (available > 0 && state == State::Value) {
            if (local_state == LocalState::Tag) {
                const std::size_t need = kLocalTagSize - tag_have;
                const std::size_t take = std::min(need, available);
                if (tag_have == 0) {
                    tag_start = base + pos;
                }
                std::memcpy(tag_raw.data() + tag_have, data + pos, take);
                tag_have += take;
                pos += take;
                available -= take;
                value_remaining -= take;

                if (tag_have < kLocalTagSize) {
                    return pos;
                }
                local_tag = static_cast<std::uint16_t>(
                    (static_cast<std::uint16_t>(tag_raw[0]) << 8) |
                    tag_raw[1]);
                local_state = LocalState::Length;
            } else if (local_state == LocalState::Length) {
                while (available > 0 && local_length_have < 9) {
                    const Byte value = data[pos];
                    const std::uint64_t absolute = base + pos;
                    if (local_length_have == 0) {
                        local_length_start = absolute;
                    }
                    local_length_raw[local_length_have] = value;
                    ++local_length_have;
                    ++pos;
                    --available;
                    --value_remaining;

                    if (local_length_have == 1) {
                        if (value < 0x80) {
                            local_length_form = LengthForm::Short;
                            local_length_size = 1;
                            local_value_length = value;
                            finish_local_header();
                            break;
                        }
                        if (value == 0x80) {
                            report_error(
                                ErrorCode::LocalSetLengthMismatch,
                                local_length_start, absolute,
                                "indefinite length in a local tag-value pair "
                                "is not a definite MXF local-set encoding");
                            begin_recovery();
                            return pos;
                        }

                        const unsigned continuation = value & 0x7F;
                        if (continuation > kMaxBerLengthBytes ||
                            continuation > config.max_long_length_bytes) {
                            report_error(
                                ErrorCode::LengthByteOutOfRange,
                                local_length_start, absolute,
                                "local BER length continuation count is out "
                                "of range");
                            begin_recovery();
                            return pos;
                        }
                    }

                    const unsigned expected_total =
                        static_cast<unsigned>(local_length_raw[0] & 0x7F) + 1U;
                    if (local_length_have == expected_total) {
                        std::uint64_t decoded = 0;
                        for (std::size_t i = 1; i < local_length_have; ++i) {
                            decoded = (decoded << 8) | local_length_raw[i];
                        }
                        local_length_form = LengthForm::Long;
                        local_length_size =
                            static_cast<std::uint8_t>(local_length_have);
                        local_value_length = decoded;
                        finish_local_header();
                        break;
                    }
                }

                if (state != State::Value) {
                    return pos;
                }
                if (local_state == LocalState::Length) {
                    return pos;
                }
            } else {
                const std::size_t take = static_cast<std::size_t>(
                    std::min<std::uint64_t>(available,
                                             local_value_remaining));
                pump_block(data + pos, take, base + pos,
                           Event::Type::LocalValueChunk);
                pos += take;
                available -= take;
                value_remaining -= take;
                local_value_remaining -= take;

                if (local_value_remaining == 0) {
                    flush_block(Event::Type::LocalValueChunk);

                    Event end = base_event(Event::Type::LocalTagEnd,
                                           local_value_start +
                                               local_value_length);
                    end.end_offset = local_value_start + local_value_length;
                    end.length = local_value_length;
                    end.value_offset = local_value_start;
                    end.local_tag = local_tag;
                    end.tag_offset = tag_start;
                    emit(end);
                    reset_local_framing();
                }
            }
        }

        if (value_remaining == 0 && state == State::Value) {
            const std::uint64_t outer_end = value_start + declared_length;
            if (local_state == LocalState::Tag && tag_have != 0) {
                report_error(ErrorCode::LocalSetLengthMismatch, tag_start,
                             outer_end,
                             "local set ends inside a two-byte local tag");
                begin_recovery();
            } else if (local_state == LocalState::Length &&
                       local_length_have != 0) {
                report_error(ErrorCode::LocalSetLengthMismatch,
                             local_length_start, outer_end,
                             "local set ends inside a BER length field");
                begin_recovery();
            } else if (local_state == LocalState::Value &&
                       local_value_remaining != 0) {
                report_error(ErrorCode::LocalSetLengthMismatch,
                             local_value_start, outer_end,
                             "local tag value extends beyond local set");
                begin_recovery();
            } else {
                complete_item();
            }
        }
        return pos;
    }

    void emit_indefinite_prefix_before(std::uint64_t boundary,
                                       const Byte* segment,
                                       std::size_t detect_index,
                                       std::uint64_t segment_base) {
        if (indefinite_hold_len != 0 && boundary > indefinite_hold_base) {
            const std::uint64_t hold_end =
                indefinite_hold_base + indefinite_hold_len;
            const std::size_t length = static_cast<std::size_t>(
                std::min(boundary, hold_end) - indefinite_hold_base);
            if (length != 0) {
                pump_block(indefinite_hold.data(), length,
                           indefinite_hold_base, Event::Type::PayloadChunk);
            }
        }

        if (boundary > segment_base) {
            const std::uint64_t segment_limit =
                segment_base + detect_index + 1;
            const std::size_t length = static_cast<std::size_t>(
                std::min(boundary, segment_limit) - segment_base);
            if (length != 0) {
                pump_block(segment, length, segment_base,
                           Event::Type::PayloadChunk);
            }
        }
    }

    std::size_t process_indefinite(const Byte* data, std::size_t size,
                                   std::size_t pos, std::uint64_t base) {
        const Byte* segment = data + pos;
        const std::size_t segment_size = size - pos;
        const std::uint64_t segment_base = base + pos;
        std::size_t index = 0;

        while (index < segment_size) {
            const Byte value = segment[index];
            const std::uint64_t absolute = segment_base + index;
            Key candidate{};

            if (indefinite_window.feed(value, absolute, candidate)) {
                const std::uint64_t candidate_start =
                    indefinite_window.start;
                emit_indefinite_prefix_before(candidate_start, segment, index,
                                               segment_base);
                flush_block(Event::Type::PayloadChunk);

                std::string message =
                    "unclosed indefinite KLV block at length offset " +
                    std::to_string(length_start) +
                    "; next legal partition header at offset " +
                    std::to_string(candidate_start);
                report_error(ErrorCode::UnclosedIndefiniteBlock,
                             length_start, candidate_start,
                             std::move(message));
                adopt_recovered_key(candidate, candidate_start);
                indefinite_hold_len = 0;
                indefinite_prev_zero = false;
                return pos + index + 1;
            }

            if (value == 0x00 && indefinite_prev_zero) {
                const std::uint64_t eoc_start = absolute - 1;
                indefinite_content_end = eoc_start;
                emit_indefinite_prefix_before(eoc_start, segment, index,
                                              segment_base);
                complete_item();
                indefinite_hold_len = 0;
                indefinite_prev_zero = false;
                return pos + index + 1;
            }

            indefinite_prev_zero = (value == 0x00);
            ++index;
        }

        constexpr std::size_t kLookahead = kKeySize - 1;
        if (segment_size >= kLookahead) {
            if (indefinite_hold_len != 0) {
                pump_block(indefinite_hold.data(), indefinite_hold_len,
                            indefinite_hold_base, Event::Type::PayloadChunk);
                indefinite_hold_len = 0;
            }
            pump_block(segment, segment_size - kLookahead, segment_base,
                       Event::Type::PayloadChunk);
            std::memcpy(indefinite_hold.data(),
                        segment + segment_size - kLookahead, kLookahead);
            indefinite_hold_len = kLookahead;
            indefinite_hold_base = segment_base + segment_size - kLookahead;
        } else {
            const std::size_t keep_old =
                std::min(indefinite_hold_len, kLookahead - segment_size);
            const std::size_t release_old =
                indefinite_hold_len - keep_old;
            if (release_old != 0) {
                pump_block(indefinite_hold.data(), release_old,
                            indefinite_hold_base, Event::Type::PayloadChunk);
            }

            std::array<Byte, kLookahead> next_hold{};
            std::size_t next_len = 0;
            if (keep_old != 0) {
                std::memcpy(next_hold.data(),
                            indefinite_hold.data() + release_old, keep_old);
                next_len += keep_old;
            }
            std::memcpy(next_hold.data() + next_len, segment, segment_size);
            next_len += segment_size;
            indefinite_hold = next_hold;
            indefinite_hold_len = next_len;
            indefinite_hold_base = keep_old != 0
                ? indefinite_hold_base + release_old
                : segment_base;
        }
        return size;
    }

    std::size_t process_recovery(const Byte* data, std::size_t size,
                                 std::size_t pos, std::uint64_t base) {
        while (pos < size) {
            const Byte value = data[pos];
            const std::uint64_t absolute = base + pos;
            Key candidate{};
            if (recovery_window.feed(value, absolute, candidate)) {
                adopt_recovered_key(candidate, recovery_window.start);
                return pos + 1;
            }
            ++pos;
        }
        return pos;
    }

    void feed_chunk(std::span<const Byte> input) {
        if (finished || state == State::Failed || state == State::Done) {
            return;
        }

        const Byte* data = input.data();
        const std::size_t size = input.size();
        const std::uint64_t base = total_fed;
        total_fed += size;

        std::size_t pos = 0;
        while (pos < size) {
            switch (state) {
            case State::Key:
                pos = process_key(data, size, pos, base);
                break;
            case State::Length:
                pos = process_length(data, size, pos, base);
                break;
            case State::Value:
                pos = process_value(data, size, pos, base);
                break;
            case State::Recovery:
                pos = process_recovery(data, size, pos, base);
                break;
            case State::Failed:
            case State::Done:
                return;
            }
        }
    }

    void finish_stream() {
        if (finished) {
            return;
        }
        finished = true;

        if (state == State::Key && key_have != 0) {
            report_error(ErrorCode::TruncatedKey, key_start, total_fed,
                         "truncated 16-byte KLV key at end of stream");
        } else if (state == State::Length) {
            const std::uint64_t offset =
                length_have != 0 ? length_start : key_start + kKeySize;
            report_error(ErrorCode::TruncatedLength, offset, total_fed,
                         "truncated BER length field at end of stream");
        } else if (state == State::Value) {
            if (indefinite) {
                if (indefinite_hold_len != 0) {
                    pump_block(indefinite_hold.data(), indefinite_hold_len,
                               indefinite_hold_base,
                               Event::Type::PayloadChunk);
                    indefinite_hold_len = 0;
                }
                flush_block(Event::Type::PayloadChunk);
                report_error(ErrorCode::UnclosedIndefiniteBlock, length_start,
                             total_fed,
                             "indefinite KLV block has no End-of-Contents "
                             "marker before end of stream");
            } else if (value_remaining != 0) {
                report_error(ErrorCode::TruncatedValue, value_start,
                             total_fed,
                             "truncated KLV value at end of stream");
            }
        }

        Event end{};
        end.type = Event::Type::StreamEnd;
        end.offset = total_fed;
        end.end_offset = total_fed;
        end.length = total_fed;
        emit(end);
        state = State::Done;
    }
};

Parser::Parser(EventListener& listener, Config config)
    : impl_(std::make_unique<Impl>(listener, std::move(config))) {}

Parser::~Parser() = default;

void Parser::feed(std::span<const Byte> data) {
    impl_->feed_chunk(data);
}

void Parser::finish() {
    impl_->finish_stream();
}

void Parser::reset() {
    impl_->reset_all();
}

std::uint64_t Parser::bytes_fed() const noexcept {
    return impl_->total_fed;
}

std::uint64_t Parser::item_count() const noexcept {
    return impl_->item_count;
}

std::uint64_t Parser::error_count() const noexcept {
    return impl_->error_count;
}

bool Parser::has_error() const noexcept {
    return impl_->error_count != 0;
}

const ErrorInfo& Parser::last_error() const noexcept {
    return impl_->last_error;
}

std::error_code decode_file(const std::filesystem::path& path,
                          EventListener& listener, const Config& config) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::error_code(errno, std::generic_category());
    }

    constexpr std::size_t kReadBufferSize = 64U * 1024U;
    std::vector<Byte> buffer(kReadBufferSize);
    Parser parser(listener, config);

    while (file) {
        file.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = file.gcount();
        if (count > 0) {
            parser.feed(std::span<const Byte>(
                buffer.data(), static_cast<std::size_t>(count)));
        }
        if (file.bad()) {
            return std::error_code(errno, std::generic_category());
        }
    }

    parser.finish();
    return {};
}

} // namespace mxf_klv
