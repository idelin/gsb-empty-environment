#include "h2guard/h2guard.hpp"
#include "h2guard/huffman_table.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace h2guard;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

using Bytes = std::vector<std::uint8_t>;

Bytes& operator+=(Bytes& output, const Bytes& addition) {
    output.insert(output.end(), addition.begin(), addition.end());
    return output;
}

Bytes make_bytes(std::initializer_list<unsigned> values) {
    Bytes result;
    result.reserve(values.size());
    for (unsigned value : values) {
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

Bytes concat_bytes(std::initializer_list<Bytes> parts) {
    Bytes result;
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

void append_u24(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_u32(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

Bytes u32_bytes(std::uint32_t value) {
    Bytes result;
    append_u32(result, value);
    return result;
}

Bytes frame_bytes(std::uint8_t type,
                  std::uint8_t flags,
                  std::uint32_t stream_id,
                  const Bytes& payload) {
    Bytes result;
    result.reserve(9U + payload.size());
    append_u24(result, static_cast<std::uint32_t>(payload.size()));
    result.push_back(type);
    result.push_back(flags);
    result.push_back(static_cast<std::uint8_t>((stream_id >> 24) & 0x7FU));
    result.push_back(static_cast<std::uint8_t>((stream_id >> 16) & 0xFFU));
    result.push_back(static_cast<std::uint8_t>((stream_id >> 8) & 0xFFU));
    result.push_back(static_cast<std::uint8_t>(stream_id & 0xFFU));
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}

Bytes setting_payload(std::uint16_t id, std::uint32_t value) {
    Bytes result;
    result.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFU));
    result.push_back(static_cast<std::uint8_t>(id & 0xFFU));
    append_u32(result, value);
    return result;
}

Bytes client_preface_bytes() {
    const std::string preface = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    return Bytes(preface.begin(), preface.end());
}

Bytes hpack_integer(std::uint8_t marker, int prefix_bits, std::uint64_t value) {
    const std::uint64_t prefix_max = (1ULL << static_cast<unsigned>(prefix_bits)) - 1ULL;
    Bytes result;
    if (value < prefix_max) {
        result.push_back(static_cast<std::uint8_t>(
            marker | static_cast<std::uint8_t>(value)));
        return result;
    }
    result.push_back(static_cast<std::uint8_t>(marker | static_cast<std::uint8_t>(prefix_max)));
    std::uint64_t remaining = value - prefix_max;
    while (true) {
        const std::uint8_t chunk = static_cast<std::uint8_t>(remaining & 0x7FU);
        remaining >>= 7;
        if (remaining == 0) {
            result.push_back(chunk);
            return result;
        }
        result.push_back(static_cast<std::uint8_t>(chunk | 0x80U));
    }
}

Bytes huffman_encode(const std::string& text) {
    Bytes result;
    std::uint64_t accumulator = 0;
    int valid_bits = 0;
    for (char raw_character : text) {
        const std::uint8_t symbol = static_cast<std::uint8_t>(raw_character);
        const std::uint32_t code = detail::kHuffmanCodes[symbol];
        const int code_length = static_cast<int>(detail::kHuffmanCodeLengths[symbol]);
        accumulator = (accumulator << code_length) | static_cast<std::uint64_t>(code);
        valid_bits += code_length;
        while (valid_bits >= 8) {
            valid_bits -= 8;
            const std::uint8_t byte = static_cast<std::uint8_t>(
                (accumulator >> valid_bits) & 0xFFU);
            result.push_back(byte);
            if (valid_bits == 0) {
                accumulator = 0;
            } else {
                accumulator &= (1ULL << static_cast<unsigned>(valid_bits)) - 1ULL;
            }
        }
    }
    if (valid_bits > 0) {
        const int padding_bits = 8 - valid_bits;
        accumulator = (accumulator << padding_bits) |
                       ((1ULL << static_cast<unsigned>(padding_bits)) - 1ULL);
        result.push_back(static_cast<std::uint8_t>(accumulator & 0xFFU));
    }
    return result;
}

Bytes hpack_string(const std::string& value, bool huffman) {
    const Bytes payload = huffman ? huffman_encode(value)
                                  : Bytes(value.begin(), value.end());
    const std::uint8_t string_marker = huffman ? 0x80U : 0x00U;
    Bytes result = hpack_integer(string_marker, 7,
                                 static_cast<std::uint64_t>(payload.size()));
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}

Bytes indexed_header(std::uint32_t index) {
    return hpack_integer(0x80U, 7, index);
}

Bytes literal_raw_name(const std::string& name, const std::string& value) {
    Bytes result = hpack_integer(0x00U, 4, 0);
    Bytes name_bytes = hpack_string(name, false);
    Bytes value_bytes = hpack_string(value, false);
    result.insert(result.end(), name_bytes.begin(), name_bytes.end());
    result.insert(result.end(), value_bytes.begin(), value_bytes.end());
    return result;
}

Bytes valid_raw_request_block() {
    Bytes block;
    Bytes method = indexed_header(2);
    Bytes scheme = indexed_header(7);
    Bytes path = indexed_header(4);
    Bytes authority = hpack_integer(0x00U, 4, 1);
    Bytes authority_value = hpack_string("example.com", false);
    block.insert(block.end(), method.begin(), method.end());
    block.insert(block.end(), scheme.begin(), scheme.end());
    block.insert(block.end(), path.begin(), path.end());
    block.insert(block.end(), authority.begin(), authority.end());
    block.insert(block.end(), authority_value.begin(), authority_value.end());
    return block;
}

Bytes valid_huffman_request_block() {
    Bytes block;
    Bytes method = indexed_header(2);
    Bytes scheme = indexed_header(7);
    Bytes path = indexed_header(4);
    Bytes authority_name = hpack_integer(0x40U, 6, 1);
    Bytes authority_value = hpack_string("www.example.com", true);
    block.insert(block.end(), method.begin(), method.end());
    block.insert(block.end(), scheme.begin(), scheme.end());
    block.insert(block.end(), path.begin(), path.end());
    block.insert(block.end(), authority_name.begin(), authority_name.end());
    block.insert(block.end(), authority_value.begin(), authority_value.end());
    return block;
}

Result feed_bytes(ConnectionGuard& guard, const Bytes& data, std::uint64_t now_ms) {
    return guard.feed(data.data(), data.size(), now_ms);
}

const Event* find_event(const ConnectionGuard& guard,
                        EventType type,
                        std::uint32_t stream_id = 0) {
    for (const Event& event : guard.events()) {
        if (event.type == type && (stream_id == 0 || event.stream_id == stream_id)) {
            return &event;
        }
    }
    return nullptr;
}

const HeaderField* find_header(const std::vector<HeaderField>& headers,
                               const std::string& name) {
    for (const HeaderField& header : headers) {
        if (header.name == name) return &header;
    }
    return nullptr;
}

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        ++g_check_count;                                                                       \
        if (!(condition)) {                                                                   \
            ++g_failure_count;                                                                 \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << ' '                \
                      << #condition << '\n';                                                   \
        }                                                                                      \
    } while (0)

#define CHECK_RESULT(expression)                                                               \
    do {                                                                                       \
        Result check_result = (expression);                                                    \
        ++g_check_count;                                                                       \
        if (!check_result.ok()) {                                                              \
            ++g_failure_count;                                                                 \
            std::cerr << "CHECK_RESULT failed: " << __FILE__ << ':' << __LINE__ << ' '        \
                      << error_code_name(check_result.error().code) << ' '                     \
                      << check_result.error().message << '\n';                                 \
        }                                                                                      \
    } while (0)

#define CHECK_ERROR(expression, expected_code)                                                 \
    do {                                                                                       \
        Result check_result = (expression);                                                    \
        ++g_check_count;                                                                       \
        if (check_result.ok() || check_result.error().code != (expected_code)) {               \
            ++g_failure_count;                                                                 \
            std::cerr << "CHECK_ERROR expected " << error_code_name(expected_code)             \
                      << " at " << __FILE__ << ':' << __LINE__ << " got "                      \
                      << error_code_name(check_result.error().code) << ' '                     \
                      << check_result.error().message << '\n';                                 \
        }                                                                                      \
    } while (0)

void test_huffman_table_vectors_and_all_symbols() {
    const Bytes expected_authority_huffman = make_bytes({
        0xF1U, 0xE3U, 0xC2U, 0xE5U, 0xF2U, 0x3AU,
        0x6BU, 0xA0U, 0xABU, 0x90U, 0xF4U, 0xFFU
    });
    CHECK(huffman_encode("www.example.com") == expected_authority_huffman);

    HuffmanDecoder decoder;
    for (int symbol = 0; symbol < 256; ++symbol) {
        const std::string text(1, static_cast<char>(symbol));
        const Bytes encoded = huffman_encode(text);
        std::string decoded;
        Result result = decoder.decode(encoded.data(), encoded.size(), decoded);
        CHECK(result.ok());
        CHECK(decoded.size() == 1U);
        if (decoded.size() == 1U) {
            CHECK(static_cast<int>(static_cast<std::uint8_t>(decoded[0])) == symbol);
        }
    }
}

void test_valid_huffman_request_and_chunked_feed() {
    const Bytes preface = client_preface_bytes();
    const Bytes settings = frame_bytes(4, 0, 0, setting_payload(0x01U, 4096U));
    const Bytes headers = frame_bytes(
        0x01U, 0x05U, 1U, valid_huffman_request_block());
    const Bytes connection = concat_bytes({preface, settings, headers});
    CHECK(preface.size() == 24U);

    ConnectionGuard guard;
    CHECK_RESULT(feed_bytes(guard, connection, 1000U));
    const Event* header_event = find_event(guard, EventType::Headers, 1U);
    CHECK(header_event != nullptr);
    if (header_event != nullptr) {
        const HeaderField* method = find_header(header_event->headers, ":method");
        const HeaderField* scheme = find_header(header_event->headers, ":scheme");
        const HeaderField* path = find_header(header_event->headers, ":path");
        const HeaderField* authority = find_header(header_event->headers, ":authority");
        CHECK(method != nullptr && method->value == "GET");
        CHECK(scheme != nullptr && scheme->value == "https");
        CHECK(path != nullptr && path->value == "/");
        CHECK(authority != nullptr && authority->value == "www.example.com");
    }
    CHECK(guard.stream_state(1U) == StreamPhase::HalfClosed);

    ConnectionGuard chunked;
    for (std::size_t index = 0; index < connection.size(); ++index) {
        Result result = chunked.feed(connection.data() + index, 1U, 1000U);
        CHECK(result.ok());
    }
    CHECK(find_event(chunked, EventType::Headers, 1U) != nullptr);
}

void test_preface_mismatch() {
    Bytes bad_preface = client_preface_bytes();
    bad_preface[0] = static_cast<std::uint8_t>('X');
    const Bytes connection = concat_bytes({
        bad_preface,
        frame_bytes(0x04U, 0, 0, setting_payload(0x01U, 4096U))
    });
    ConnectionGuard guard;
    CHECK_ERROR(feed_bytes(guard, connection, 1U), ErrorCode::PrefaceMismatch);
    CHECK(guard.failed());
}

void test_stream_id_rules() {
    const Bytes even_stream_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 2U, valid_raw_request_block())
    });
    ConnectionGuard even_guard;
    CHECK_ERROR(feed_bytes(even_guard, even_stream_connection, 1U),
                ErrorCode::InvalidStreamId);

    Bytes monotonic_connection = client_preface_bytes();
    monotonic_connection += frame_bytes(0x01U, 0x05U, 1U, valid_raw_request_block());
    monotonic_connection += frame_bytes(0x01U, 0x05U, 5U, valid_raw_request_block());
    monotonic_connection += frame_bytes(0x01U, 0x05U, 3U, valid_raw_request_block());
    ConnectionGuard monotonic_guard;
    CHECK_ERROR(feed_bytes(monotonic_guard, monotonic_connection, 10U),
                ErrorCode::StreamIdNotMonotonic);
    CHECK(monotonic_guard.stream_state(1U) == StreamPhase::HalfClosed);
    CHECK(monotonic_guard.stream_state(5U) == StreamPhase::HalfClosed);
}

void test_continuation_interleaving() {
    const Bytes first_fragment = indexed_header(2);
    Bytes data_interleave = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x00U, 1U, first_fragment),
        frame_bytes(0x00U, 0x00U, 1U, Bytes{})
    });
    ConnectionGuard data_guard;
    CHECK_ERROR(feed_bytes(data_guard, data_interleave, 1U),
                ErrorCode::FrameSequenceInterleaving);

    Bytes wrong_stream = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x00U, 1U, first_fragment),
        frame_bytes(0x09U, 0x04U, 3U, indexed_header(2))
    });
    ConnectionGuard wrong_stream_guard;
    CHECK_ERROR(feed_bytes(wrong_stream_guard, wrong_stream, 1U),
                ErrorCode::FrameSequenceInterleaving);

    const Bytes orphan_continuation = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x09U, 0x04U, 1U, indexed_header(2))
    });
    ConnectionGuard orphan_guard;
    CHECK_ERROR(feed_bytes(orphan_guard, orphan_continuation, 1U),
                ErrorCode::UnexpectedContinuation);
}

void test_continuation_flood_and_byte_limit() {
    Limits count_limits;
    count_limits.max_consecutive_continuations = 4;
    count_limits.max_header_block_bytes = 1024U;

    Bytes flood = client_preface_bytes();
    const Bytes head_fragment = indexed_header(2);
    flood += frame_bytes(0x01U, 0x00U, 1U, head_fragment);
    for (int index = 0; index < 10; ++index) {
        const std::uint8_t flags = index == 9 ? 0x04U : 0x00U;
        const Bytes continuation = frame_bytes(
            0x09U, flags, 1U, make_bytes({0x00U}));
        flood.insert(flood.end(), continuation.begin(), continuation.end());
    }
    ConnectionGuard flood_guard(count_limits);
    CHECK_ERROR(feed_bytes(flood_guard, flood, 1U),
                ErrorCode::ContinuationCountExceeded);

    Limits size_limits;
    size_limits.max_consecutive_continuations = 100;
    size_limits.max_header_block_bytes = 8U;
    Bytes oversized = client_preface_bytes();
    oversized += frame_bytes(0x01U, 0x00U, 1U, make_bytes({0x82U}));
    oversized += frame_bytes(0x09U, 0x00U, 1U, make_bytes({0x10U, 0x20U}));
    oversized += frame_bytes(0x09U, 0x04U, 1U,
                              make_bytes({0x00U, 0x00U, 0x00U, 0x00U,
                                          0x00U, 0x00U, 0x00U, 0x00U,
                                          0x00U, 0x00U}));
    ConnectionGuard size_guard(size_limits);
    CHECK_ERROR(feed_bytes(size_guard, oversized, 1U),
                ErrorCode::HeaderBlockSizeExceeded);
}

void test_valid_continuation_assembly() {
    const Bytes block = valid_huffman_request_block();
    const std::size_t first_cut = 3U;
    const std::size_t second_cut = 7U;
    Bytes first(block.begin(), block.begin() + first_cut);
    Bytes second(block.begin() + first_cut, block.begin() + second_cut);
    Bytes third(block.begin() + second_cut, block.end());

    Bytes connection = client_preface_bytes();
    connection += frame_bytes(0x01U, 0x00U, 1U, first);
    connection += frame_bytes(0x09U, 0x00U, 1U, second);
    connection += frame_bytes(0x09U, 0x04U, 1U, third);

    ConnectionGuard guard;
    CHECK_RESULT(feed_bytes(guard, connection, 42U));
    const Event* event = find_event(guard, EventType::Headers, 1U);
    CHECK(event != nullptr);
    if (event != nullptr) {
        const HeaderField* authority = find_header(event->headers, ":authority");
        CHECK(authority != nullptr && authority->value == "www.example.com");
    }
}

void test_invalid_huffman_padding_and_eos() {
    const Bytes bad_padding_block = make_bytes({0x04U, 0x81U, 0x1EU});
    Bytes bad_padding_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, bad_padding_block)
    });
    ConnectionGuard padding_guard;
    CHECK_ERROR(feed_bytes(padding_guard, bad_padding_connection, 1U),
                ErrorCode::HuffmanInvalidPadding);

    const Bytes overlong_padding_block = make_bytes({0x04U, 0x81U, 0xFFU});
    Bytes overlong_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, overlong_padding_block)
    });
    ConnectionGuard overlong_guard;
    CHECK_ERROR(feed_bytes(overlong_guard, overlong_connection, 1U),
                ErrorCode::HuffmanInvalidPadding);

    const Bytes eos_block = make_bytes({
        0x04U, 0x84U, 0xFFU, 0xFFU, 0xFFU, 0xFFU
    });
    Bytes eos_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, eos_block)
    });
    ConnectionGuard eos_guard;
    CHECK_ERROR(feed_bytes(eos_guard, eos_connection, 1U),
                ErrorCode::HuffmanEosSymbol);
}

void test_dynamic_table_index_size_and_fifo() {
    const Bytes out_of_range = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, indexed_header(62U))
    });
    ConnectionGuard index_guard;
    CHECK_ERROR(feed_bytes(index_guard, out_of_range, 1U),
                ErrorCode::HpackInvalidIndex);

    Limits table_limits;
    table_limits.max_header_table_size = 1U << 20;
    const Bytes too_large_update = hpack_integer(0x20U, 5, 2048U);
    Bytes update_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x04U, 0, 0, setting_payload(0x01U, 1024U)),
        frame_bytes(0x01U, 0x05U, 1U, too_large_update)
    });
    ConnectionGuard size_guard(table_limits);
    CHECK_ERROR(feed_bytes(size_guard, update_connection, 1U),
                ErrorCode::DynamicTableSizeExceeded);

    Bytes middle_update_block = indexed_header(2U);
    middle_update_block.push_back(0x20U);
    middle_update_block.push_back(0x00U);
    Bytes middle_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, middle_update_block)
    });
    ConnectionGuard position_guard;
    CHECK_ERROR(feed_bytes(position_guard, middle_connection, 1U),
                ErrorCode::DynamicTableUpdatePosition);

    Limits fifo_limits;
    fifo_limits.initial_header_table_size = 128U;
    HpackDecoder decoder(fifo_limits);
    std::vector<HeaderField> decoded;

    const Bytes add_a = concat_bytes({
        hpack_integer(0x40U, 6, 0),
        hpack_string("a", false),
        hpack_string("1", false)
    });
    const Bytes add_b = concat_bytes({
        hpack_integer(0x40U, 6, 0),
        hpack_string("b", false),
        hpack_string("2", false)
    });
    const Bytes add_c = concat_bytes({
        hpack_integer(0x40U, 6, 0),
        hpack_string("c", false),
        hpack_string("3", false)
    });
    const Bytes add_d = concat_bytes({
        hpack_integer(0x40U, 6, 0),
        hpack_string("d", false),
        hpack_string("4", false)
    });
    CHECK_RESULT(decoder.decode_block(add_a.data(), add_a.size(), decoded));
    CHECK_RESULT(decoder.decode_block(add_b.data(), add_b.size(), decoded));
    CHECK_RESULT(decoder.decode_block(add_c.data(), add_c.size(), decoded));
    CHECK(decoder.dynamic_entry_count() == 3U);
    CHECK(decoder.dynamic_table_size() == 102U);

    CHECK_RESULT(decoder.decode_block(indexed_header(62U).data(),
                                      indexed_header(62U).size(), decoded));
    CHECK(decoded.size() == 1U && decoded[0].name == "c");
    CHECK_RESULT(decoder.decode_block(indexed_header(63U).data(),
                                      indexed_header(63U).size(), decoded));
    CHECK(decoded.size() == 1U && decoded[0].name == "b");
    CHECK_RESULT(decoder.decode_block(indexed_header(64U).data(),
                                      indexed_header(64U).size(), decoded));
    CHECK(decoded.size() == 1U && decoded[0].name == "a");

    CHECK_RESULT(decoder.decode_block(add_d.data(), add_d.size(), decoded));
    CHECK(decoder.dynamic_entry_count() == 3U);
    CHECK(decoder.dynamic_table_size() == 102U);
    CHECK_RESULT(decoder.decode_block(indexed_header(62U).data(),
                                      indexed_header(62U).size(), decoded));
    CHECK(decoded.size() == 1U && decoded[0].name == "d");
    CHECK_RESULT(decoder.decode_block(indexed_header(63U).data(),
                                      indexed_header(63U).size(), decoded));
    CHECK(decoded.size() == 1U && decoded[0].name == "c");
    CHECK_RESULT(decoder.decode_block(indexed_header(64U).data(),
                                      indexed_header(64U).size(), decoded));
    CHECK(decoded.size() == 1U && decoded[0].name == "b");
    Result evicted_result = decoder.decode_block(indexed_header(65U).data(),
                                                 indexed_header(65U).size(), decoded);
    CHECK_ERROR(evicted_result, ErrorCode::HpackInvalidIndex);
}

void test_hpack_expansion_ratio_bomb() {
    Limits bomb_limits;
    bomb_limits.initial_header_table_size = 4096U;
    bomb_limits.max_header_table_size = 4096U;
    bomb_limits.max_header_value_bytes = 4096U;
    bomb_limits.max_decoded_header_bytes = 4096U;
    bomb_limits.max_header_expansion_ratio = 16U;

    HpackDecoder decoder(bomb_limits);
    const std::string large_value(1000, 'A');
    const Bytes add_large = concat_bytes({
        hpack_integer(0x40U, 6, 0),
        hpack_string("x", false),
        hpack_string(large_value, false)
    });
    std::vector<HeaderField> decoded;
    CHECK_RESULT(decoder.decode_block(add_large.data(), add_large.size(), decoded));

    const Bytes reference = indexed_header(62U);
    Result bomb_result = decoder.decode_block(reference.data(), reference.size(), decoded);
    CHECK_ERROR(bomb_result, ErrorCode::HeaderExpansionRatio);
}

void test_header_policy_validation() {
    const Limits limits;
    const std::vector<HeaderField> valid_request = {
        {":method", "GET"},
        {":scheme", "https"},
        {":authority", "example.com"},
        {":path", "/"},
        {"accept", "*/*"},
        {"te", "trailers"}
    };
    CHECK(validate_header_block(valid_request, true, limits).ok());

    const std::vector<HeaderField> connect_request = {
        {":method", "CONNECT"},
        {":authority", "example.com:443"}
    };
    CHECK(validate_header_block(connect_request, true, limits).ok());

    const std::vector<HeaderField> pseudo_after_regular = {
        {"x-regular", "yes"}, {":path", "/"}
    };
    CHECK_ERROR(validate_header_block(pseudo_after_regular, true, limits),
                ErrorCode::PseudoHeaderAfterRegular);

    const std::vector<HeaderField> duplicate_pseudo = {
        {":method", "GET"}, {":method", "POST"}
    };
    CHECK_ERROR(validate_header_block(duplicate_pseudo, true, limits),
                ErrorCode::DuplicatePseudoHeader);

    const std::vector<HeaderField> uppercase_name = {{"X-Test", "yes"}};
    CHECK_ERROR(validate_header_block(uppercase_name, true, limits),
                ErrorCode::HeaderNameUppercase);

    const std::vector<std::string> forbidden = {
        "connection", "transfer-encoding", "keep-alive", "upgrade", "proxy-connection"
    };
    for (const std::string& name : forbidden) {
        std::vector<HeaderField> headers = valid_request;
        headers.push_back({name, "close"});
        CHECK_ERROR(validate_header_block(headers, true, limits),
                    ErrorCode::ForbiddenHopByHop);
    }

    std::vector<HeaderField> bad_te = valid_request;
    bad_te.push_back({"te", "gzip"});
    CHECK_ERROR(validate_header_block(bad_te, true, limits), ErrorCode::InvalidTeHeader);

    std::vector<HeaderField> crlf_value = valid_request;
    crlf_value.push_back({"x-evil", "a\r\nX-Injected: 1"});
    CHECK_ERROR(validate_header_block(crlf_value, true, limits),
                ErrorCode::HeaderValueInjection);

    std::vector<HeaderField> nul_value = valid_request;
    nul_value.push_back({"x-evil", std::string("a\0b", 3)});
    CHECK_ERROR(validate_header_block(nul_value, true, limits),
                ErrorCode::HeaderValueInjection);

    const std::vector<HeaderField> missing_pseudo = {{":method", "GET"}};
    CHECK_ERROR(validate_header_block(missing_pseudo, true, limits),
                ErrorCode::MissingPseudoHeader);

    const std::vector<HeaderField> trailer_pseudo = {{":path", "/"}};
    CHECK_ERROR(validate_header_block(trailer_pseudo, false, limits),
                ErrorCode::PseudoHeaderInTrailer);
}

void test_parser_header_smuggling() {
    Bytes pseudo_after_block = literal_raw_name("x-regular", "yes");
    Bytes path_literal = hpack_integer(0x00U, 4, 4);
    Bytes path_value = hpack_string("/", false);
    pseudo_after_block.insert(pseudo_after_block.end(), path_literal.begin(), path_literal.end());
    pseudo_after_block.insert(pseudo_after_block.end(), path_value.begin(), path_value.end());
    Bytes pseudo_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, pseudo_after_block)
    });
    ConnectionGuard pseudo_guard;
    CHECK_ERROR(feed_bytes(pseudo_guard, pseudo_connection, 1U),
                ErrorCode::PseudoHeaderAfterRegular);

    Bytes crlf_block = indexed_header(2U);
    Bytes scheme = indexed_header(7U);
    Bytes path = indexed_header(4U);
    Bytes authority_name = hpack_integer(0x00U, 4, 1);
    Bytes authority_value = hpack_string("example.com", false);
    Bytes evil = literal_raw_name("x-evil", "a\r\nX-Injected: 1");
    crlf_block.insert(crlf_block.end(), scheme.begin(), scheme.end());
    crlf_block.insert(crlf_block.end(), path.begin(), path.end());
    crlf_block.insert(crlf_block.end(), authority_name.begin(), authority_name.end());
    crlf_block.insert(crlf_block.end(), authority_value.begin(), authority_value.end());
    crlf_block.insert(crlf_block.end(), evil.begin(), evil.end());
    Bytes crlf_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, crlf_block)
    });
    ConnectionGuard crlf_guard;
    CHECK_ERROR(feed_bytes(crlf_guard, crlf_connection, 1U),
                ErrorCode::HeaderValueInjection);

    const Bytes uppercase_block = literal_raw_name("X-Evil", "yes");
    Bytes uppercase_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x01U, 0x05U, 1U, uppercase_block)
    });
    ConnectionGuard uppercase_guard;
    CHECK_ERROR(feed_bytes(uppercase_guard, uppercase_connection, 1U),
                ErrorCode::HeaderNameUppercase);
}

void test_rapid_reset_detection() {
    Limits rate_limits;
    rate_limits.rst.window_ms = 1000U;
    rate_limits.rst.max_rst_in_window = 5U;
    rate_limits.rst.min_rst_for_ratio = 100U;
    rate_limits.rst.max_zero_response_ratio = 0.5;

    Bytes rate_attack = client_preface_bytes();
    for (std::uint32_t index = 0; index < 6U; ++index) {
        const std::uint32_t stream_id = index * 2U + 1U;
        rate_attack += frame_bytes(0x01U, 0x05U, stream_id, valid_raw_request_block());
        rate_attack += frame_bytes(0x03U, 0x00U, stream_id, u32_bytes(0U));
    }
    ConnectionGuard rate_guard(rate_limits);
    CHECK_ERROR(feed_bytes(rate_guard, rate_attack, 1000U),
                ErrorCode::RstRateExceeded);
    std::size_t rst_events = 0;
    for (const Event& event : rate_guard.events()) {
        if (event.type == EventType::RstStream) ++rst_events;
    }
    CHECK(rst_events == 5U);

    Limits ratio_limits;
    ratio_limits.rst.window_ms = 1000U;
    ratio_limits.rst.max_rst_in_window = 100U;
    ratio_limits.rst.min_rst_for_ratio = 3U;
    ratio_limits.rst.max_zero_response_ratio = 0.8;
    Bytes ratio_attack = client_preface_bytes();
    for (std::uint32_t index = 0; index < 4U; ++index) {
        const std::uint32_t stream_id = index * 2U + 1U;
        ratio_attack += frame_bytes(0x01U, 0x05U, stream_id, valid_raw_request_block());
        ratio_attack += frame_bytes(0x03U, 0x00U, stream_id, u32_bytes(0U));
    }
    ConnectionGuard ratio_guard(ratio_limits);
    CHECK_ERROR(feed_bytes(ratio_guard, ratio_attack, 2000U),
                ErrorCode::ZeroResponseResetRatio);

    Limits answered_limits;
    answered_limits.rst.max_rst_in_window = 10U;
    answered_limits.rst.min_rst_for_ratio = 3U;
    answered_limits.rst.max_zero_response_ratio = 0.5;
    ConnectionGuard answered_guard(answered_limits);
    Bytes requests = client_preface_bytes();
    for (std::uint32_t stream_id = 1U; stream_id <= 7U; stream_id += 2U) {
        requests += frame_bytes(0x01U, 0x05U, stream_id, valid_raw_request_block());
    }
    CHECK_RESULT(feed_bytes(answered_guard, requests, 0U));
    for (std::uint32_t stream_id = 1U; stream_id <= 7U; stream_id += 2U) {
        answered_guard.note_response_started(stream_id);
    }
    Bytes resets;
    for (std::uint32_t stream_id = 1U; stream_id <= 7U; stream_id += 2U) {
        resets += frame_bytes(0x03U, 0x00U, stream_id, u32_bytes(0U));
    }
    CHECK_RESULT(feed_bytes(answered_guard, resets, 10U));
    const RstMetrics metrics = answered_guard.rapid_reset_detector().metrics(10U);
    CHECK(metrics.rst_count == 4U);
    CHECK(metrics.zero_response_rst_count == 0U);
    CHECK(answered_guard.stream_state(1U) == StreamPhase::Closed);

    RstPolicy expiry_policy;
    expiry_policy.window_ms = 100U;
    expiry_policy.max_rst_in_window = 100U;
    expiry_policy.min_rst_for_ratio = 100U;
    RapidResetDetector detector(expiry_policy);
    CHECK(detector.observe_reset(0U, 1U, false).ok());
    CHECK(detector.observe_reset(10U, 2U, false).ok());
    CHECK(detector.observe_reset(200U, 3U, false).ok());
    CHECK(detector.metrics(200U).rst_count == 1U);
}

void test_window_update_and_control_frames() {
    ConnectionGuard guard;
    Bytes connection = client_preface_bytes();
    connection += frame_bytes(0x01U, 0x04U, 1U, valid_raw_request_block());
    connection += frame_bytes(0x08U, 0x00U, 0U, u32_bytes(1000U));
    connection += frame_bytes(0x08U, 0x00U, 1U, u32_bytes(65535U));
    connection += frame_bytes(0x06U, 0x00U, 0U,
                              make_bytes({0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U}));
    connection += frame_bytes(0x04U, 0x01U, 0U, Bytes{});
    CHECK_RESULT(feed_bytes(guard, connection, 1U));
    CHECK(find_event(guard, EventType::WindowUpdate, 0U) != nullptr);
    CHECK(find_event(guard, EventType::WindowUpdate, 1U) != nullptr);
    CHECK(find_event(guard, EventType::Ping) != nullptr);
    CHECK(find_event(guard, EventType::SettingsAck) != nullptr);

    ConnectionGuard zero_window;
    Bytes zero_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x08U, 0x00U, 0U, u32_bytes(0U))
    });
    CHECK_ERROR(feed_bytes(zero_window, zero_connection, 1U),
                ErrorCode::WindowUpdateIncrement);

    ConnectionGuard overflow_window;
    Bytes overflow_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x08U, 0x00U, 0U, u32_bytes(0x80000000U))
    });
    CHECK_ERROR(feed_bytes(overflow_window, overflow_connection, 1U),
                ErrorCode::WindowUpdateIncrement);

    ConnectionGuard idle_reset;
    Bytes idle_reset_connection = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x03U, 0x00U, 9U, u32_bytes(0U))
    });
    CHECK_ERROR(feed_bytes(idle_reset, idle_reset_connection, 1U),
                ErrorCode::StreamStateViolation);

    ConnectionGuard bad_settings_length;
    Bytes bad_settings = concat_bytes({
        client_preface_bytes(),
        frame_bytes(0x04U, 0x00U, 0U, make_bytes({1U, 2U, 3U, 4U, 5U}))
    });
    CHECK_ERROR(feed_bytes(bad_settings_length, bad_settings, 1U),
                ErrorCode::InvalidFramePayload);
}

} // namespace

int main() {
    test_huffman_table_vectors_and_all_symbols();
    test_valid_huffman_request_and_chunked_feed();
    test_preface_mismatch();
    test_stream_id_rules();
    test_continuation_interleaving();
    test_continuation_flood_and_byte_limit();
    test_valid_continuation_assembly();
    test_invalid_huffman_padding_and_eos();
    test_dynamic_table_index_size_and_fifo();
    test_hpack_expansion_ratio_bomb();
    test_header_policy_validation();
    test_parser_header_smuggling();
    test_rapid_reset_detection();
    test_window_update_and_control_frames();

    std::cout << "h2guard unit checks=" << g_check_count
              << " failures=" << g_failure_count << '\n';
    return g_failure_count == 0 ? 0 : 1;
}
