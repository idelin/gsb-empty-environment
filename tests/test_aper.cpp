#include "aper/encoder.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__,         \
                         __LINE__, #condition);                                \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

aper::Value make_integer(int64_t v) {
    aper::Value value;
    value.kind = aper::TypeKind::Integer;
    value.integer = v;
    value.unsigned_integer = static_cast<uint64_t>(v);
    return value;
}

aper::Value make_boolean(bool v) {
    aper::Value value;
    value.kind = aper::TypeKind::Boolean;
    value.boolean_value = v;
    return value;
}

aper::Value make_octets(std::vector<uint8_t> data) {
    aper::Value value;
    value.kind = aper::TypeKind::OctetString;
    auto octets = std::make_shared<aper::OctetStringValue>();
    octets->data = std::move(data);
    value.octet_string = octets;
    return value;
}

aper::Value make_enum(uint64_t index, std::string name) {
    aper::Value value;
    value.kind = aper::TypeKind::Enumerated;
    value.enum_index = index;
    value.enum_name = std::move(name);
    return value;
}

aper::Value make_sequence(std::vector<aper::Field> fields) {
    aper::Value value;
    value.kind = aper::TypeKind::Sequence;
    value.fields = std::move(fields);
    return value;
}

aper::Value make_sequence_of(std::vector<aper::Value> elements) {
    aper::Value value;
    value.kind = aper::TypeKind::SequenceOf;
    value.elements = std::move(elements);
    return value;
}

aper::Field field(uint32_t index, std::string name, aper::Value value,
                  bool extension = false) {
    aper::Field f;
    f.index = index;
    f.name = std::move(name);
    f.present = true;
    f.extension = extension;
    f.value = std::move(value);
    return f;
}

bool equal_value(const aper::Value& a, const aper::Value& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case aper::TypeKind::Boolean:
            return a.boolean_value == b.boolean_value;
        case aper::TypeKind::Null:
            return true;
        case aper::TypeKind::Integer:
            return a.integer == b.integer;
        case aper::TypeKind::Enumerated:
            return a.enum_index == b.enum_index;
        case aper::TypeKind::BitString:
            if (!a.bit_string || !b.bit_string) return false;
            return a.bit_string->bit_length == b.bit_string->bit_length &&
                   a.bit_string->data == b.bit_string->data;
        case aper::TypeKind::OctetString:
            if (!a.octet_string || !b.octet_string) return false;
            return a.octet_string->data == b.octet_string->data;
        case aper::TypeKind::OpenType:
            if (!a.open_type || !b.open_type) return false;
            return a.open_type->data == b.open_type->data;
        case aper::TypeKind::Sequence: {
            if (a.fields.size() != b.fields.size()) return false;
            for (size_t i = 0; i < a.fields.size(); ++i) {
                if (a.fields[i].present != b.fields[i].present) return false;
                if (a.fields[i].present &&
                    !equal_value(a.fields[i].value, b.fields[i].value))
                    return false;
            }
            return true;
        }
        case aper::TypeKind::SequenceOf:
            if (a.elements.size() != b.elements.size()) return false;
            for (size_t i = 0; i < a.elements.size(); ++i)
                if (!equal_value(a.elements[i], b.elements[i])) return false;
            return true;
        case aper::TypeKind::Choice:
            if (a.selected_index != b.selected_index) return false;
            if (!a.selected && !b.selected) return true;
            if (!a.selected || !b.selected) return false;
            return equal_value(*a.selected, *b.selected);
    }
    return false;
}

struct EventSnapshot {
    aper::EventKind kind = aper::EventKind::MessageBegin;
    std::string path;
    std::string name;
    uint32_t index = 0;
    bool extension = false;
    uint64_t start = 0;
    uint64_t end = 0;
    uint64_t value_start = 0;
    uint64_t value_end = 0;
    bool has_bitmap = false;
    uint64_t bitmap_length = 0;
    std::vector<uint8_t> bitmap;
    bool compare_value = false;
    aper::Value value;
};

EventSnapshot snapshot(const aper::Event& event) {
    EventSnapshot s;
    s.kind = event.kind;
    s.path = event.path;
    s.name = event.name;
    s.index = event.index;
    s.extension = event.extension;
    s.start = event.encoded_bits.start;
    s.end = event.encoded_bits.end;
    s.value_start = event.value_bits.start;
    s.value_end = event.value_bits.end;
    s.has_bitmap = static_cast<bool>(event.bitmap);
    if (event.bitmap) {
        s.bitmap_length = event.bitmap->bit_length;
        s.bitmap = event.bitmap->data;
    }
    s.compare_value =
        event.kind == aper::EventKind::MessageEnd ||
        event.kind == aper::EventKind::FieldValue ||
        event.kind == aper::EventKind::UnknownExtension ||
        event.kind == aper::EventKind::ExtensionEnd;
    s.value = event.value;
    return s;
}

bool equal_snapshot(const EventSnapshot& a, const EventSnapshot& b) {
    if (a.kind != b.kind || a.path != b.path || a.name != b.name ||
        a.index != b.index || a.extension != b.extension ||
        a.start != b.start || a.end != b.end ||
        a.value_start != b.value_start || a.value_end != b.value_end ||
        a.has_bitmap != b.has_bitmap || a.bitmap_length != b.bitmap_length ||
        a.bitmap != b.bitmap)
        return false;
    if (a.compare_value && !equal_value(a.value, b.value)) return false;
    return true;
}

struct DecodeOutput {
    aper::Status status;
    aper::Decoder* decoder = nullptr;
    aper::DecodeError error;
    std::vector<EventSnapshot> events;
    std::shared_ptr<aper::Value> value;
};

DecodeOutput decode_with_splits(const aper::TypePtr& schema,
                                const std::vector<uint8_t>& data,
                                const std::vector<size_t>& splits,
                                aper::DecoderOptions options = {}) {
    DecodeOutput out;
    auto events = std::make_shared<std::vector<EventSnapshot>>();
    aper::Decoder decoder(
        schema,
        [events](const aper::Event& event) {
            events->push_back(snapshot(event));
        },
        options);
    size_t at = 0;
    for (size_t split : splits) {
        if (split > data.size()) split = data.size();
        if (split < at) continue;
        decoder.feed(data.data() + at, split - at);
        at = split;
    }
    if (at < data.size()) decoder.feed(data.data() + at, data.size() - at);
    out.status = decoder.finish();
    out.error = decoder.error();
    if (decoder.last_message())
        out.value = std::make_shared<aper::Value>(*decoder.last_message());
    out.events = std::move(*events);
    out.decoder = nullptr;
    return out;
}

aper::TypePtr make_main_schema() {
    using namespace aper;
    return types::sequence(
        {
            types::field("seqno", types::integer(0, 4095)),
            types::field("flag", types::boolean()),
            types::field("opt_a", types::integer(0, 1000), true),
            types::field("opt_b", types::fixed_octet_string(2), true),
            types::field("short_bits", types::fixed_bit_string(6)),
            types::field("var_bits", types::bit_string(0, 17)),
            types::field("payload", types::octet_string(0, 65536)),
            types::field("mode", types::enumerated({"idle", "run", "alarm"})),
            types::field("list",
                         types::sequence_of(types::integer(0, 255), 0, 3)),
        },
        {
            types::extension_field("ext_int", types::integer(0, 65535)),
            types::extension_field("ext_bytes",
                                   types::octet_string(0, 8), true),
        },
        true);
}

aper::Value make_main_value(size_t payload_size) {
    using namespace aper;
    std::vector<uint8_t> payload(payload_size);
    for (size_t i = 0; i < payload.size(); ++i)
        payload[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);

    auto bits = std::make_shared<BitStringValue>();
    bits->bit_length = 9;
    bits->data = {0xB4, 0x00};

    auto short_bits = std::make_shared<BitStringValue>();
    short_bits->bit_length = 6;
    short_bits->data = {0xA4};  // 101001 + two zero pad bits

    Value vb;
    vb.kind = TypeKind::BitString;
    vb.bit_string = bits;

    Value sb;
    sb.kind = TypeKind::BitString;
    sb.bit_string = short_bits;

    Value list = make_sequence_of(
        {make_integer(1), make_integer(2), make_integer(200)});
    Value mode = make_enum(1, "run");

    std::vector<Field> fields;
    fields.push_back(field(0, "seqno", make_integer(1234)));
    fields.push_back(field(1, "flag", make_boolean(true)));
    fields.push_back(field(2, "opt_a", make_integer(777)));
    fields.push_back(field(3, "opt_b", make_octets({0x12, 0x34})));
    fields.push_back(field(4, "short_bits", sb));
    fields.push_back(field(5, "var_bits", vb));
    fields.push_back(field(6, "payload", make_octets(payload)));
    fields.push_back(field(7, "mode", mode));
    fields.push_back(field(8, "list", list));
    fields.push_back(field(9, "ext_int", make_integer(4242), true));
    fields.push_back(field(10, "ext_bytes", make_octets({1, 2, 3, 4}), true));
    return make_sequence(std::move(fields));
}

std::vector<size_t> split_points(size_t size, size_t extra) {
    std::vector<size_t> points;
    for (size_t p : {size_t(1), size_t(2), size_t(3), size_t(5), size_t(7),
                     size_t(9), size_t(13), size_t(17), size_t(31), size_t(63),
                     size_t(127), size_t(255), size_t(16383), size_t(16384),
                     size_t(16385), size_t(32767), size_t(32768), size_t(32769),
                     size_t(49151), size_t(49152), size_t(65535), size_t(65536)})
        if (p < size) points.push_back(p);
    std::mt19937 rng(0x5EEDu + static_cast<unsigned>(extra));
    std::uniform_int_distribution<size_t> dist(1, size > 1 ? size - 1 : 1);
    for (size_t i = 0; i < 80; ++i) points.push_back(dist(rng));
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());
    return points;
}

void test_length_boundaries_and_split_invariance() {
    const auto schema = make_main_schema();
    aper::Encoder encoder(schema);
    for (size_t n : {size_t(0), size_t(1), size_t(127), size_t(128),
                     size_t(16383), size_t(16384), size_t(32768),
                     size_t(48000), size_t(65536)}) {
        const auto bytes = encoder.encode(make_main_value(n));
        DecodeOutput whole =
            decode_with_splits(schema, bytes, {bytes.size()});
        CHECK(whole.status == aper::Status::Ok);
        CHECK(whole.value != nullptr);
        if (!whole.value) continue;

        std::vector<size_t> points = split_points(bytes.size(), n);
        for (size_t p : points) {
            DecodeOutput split =
                decode_with_splits(schema, bytes, {p, size_t(-1)});
            CHECK(split.status == aper::Status::Ok);
            CHECK(split.value != nullptr);
            if (!split.value) continue;
            CHECK(equal_value(*whole.value, *split.value));
            CHECK(split.events.size() == whole.events.size());
            if (split.events.size() == whole.events.size()) {
                for (size_t i = 0; i < whole.events.size(); ++i) {
                    CHECK(equal_snapshot(whole.events[i], split.events[i]));
                }
            }
        }

        // Byte-at-a-time input for a representative message.
        if (n == 0 || n == 1) {
            std::vector<size_t> every_byte;
            for (size_t i = 1; i <= bytes.size(); ++i) every_byte.push_back(i);
            DecodeOutput split =
                decode_with_splits(schema, bytes, every_byte);
            CHECK(split.status == aper::Status::Ok);
            CHECK(split.value && equal_value(*whole.value, *split.value));
        }
    }
}

struct ManualWriter {
    std::vector<uint8_t> data;
    uint64_t pos = 0;

    void write_bits(uint32_t count, uint64_t value) {
        for (uint32_t i = 0; i < count; ++i) {
            if ((pos & 7u) == 0) data.push_back(0);
            bool bit = ((value >> (count - 1 - i)) & 1u) != 0;
            if (bit) data.back() |= static_cast<uint8_t>(1u << (7 - (pos & 7u)));
            ++pos;
        }
    }
    void align() {
        uint32_t pad = static_cast<uint32_t>((8u - (pos & 7u)) & 7u);
        if (pad) write_bits(pad, 0);
    }
    void byte(uint8_t b) {
        align();
        data.push_back(b);
        pos += 8;
    }
};

void test_unknown_extension_skip_and_next_message() {
    using namespace aper;
    const auto schema = types::sequence(
        {}, {types::extension_field("known", types::integer(0, 255))}, true);

    ManualWriter w;
    // Message 1: extension bit, count 3 (normally small lower bound 1),
    // bitmap 101, known open type, unknown open type.
    w.write_bits(1, 1);
    w.write_bits(1, 0);
    w.write_bits(6, 2);  // count = 3
    w.write_bits(3, 0b101);
    // Known extension: open type length 1, INTEGER(0..255) = 42.
    w.byte(1);
    w.byte(42);
    // Unknown extension: open type length 3.
    w.byte(3);
    w.byte(0xAA);
    w.byte(0xBB);
    w.byte(0xCC);
    w.align();
    // Message 2: no extension additions.
    w.write_bits(1, 0);
    w.align();

    std::vector<EventSnapshot> events;
    std::vector<Value> messages;
    Decoder decoder(schema,
                    [&](const Event& event) {
                        events.push_back(snapshot(event));
                        if (event.kind == EventKind::MessageEnd)
                            messages.push_back(event.value);
                    });
    for (uint8_t b : w.data) decoder.feed_byte(b);
    CHECK(decoder.finish() == Status::Ok);
    CHECK(decoder.messages_completed() == 2);
    CHECK(messages.size() == 2);
    bool saw_unknown = false;
    // The snapshots retain the unknown payload.
    for (const EventSnapshot& s : events) {
        if (s.kind == EventKind::UnknownExtension) {
            saw_unknown = true;
            CHECK(s.value.open_type != nullptr);
            if (s.value.open_type) {
                CHECK(s.value.open_type->data.size() == 3);
                CHECK(s.value.open_type->data[0] == 0xAA);
                CHECK(s.value.open_type->data[1] == 0xBB);
                CHECK(s.value.open_type->data[2] == 0xCC);
            }
        }
    }
    CHECK(saw_unknown);
    if (messages.size() == 1) {
        CHECK(messages[0].fields.size() >= 1);
        CHECK(messages[0].fields[0].present);
        CHECK(messages[0].fields[0].value.integer == 42);
    }
}

DecodeOutput decode_raw(const aper::TypePtr& schema,
                        const std::vector<uint8_t>& data,
                        aper::DecoderOptions options = {}) {
    return decode_with_splits(schema, data, {data.size()}, options);
}

aper::TypePtr nested_schema(uint32_t depth) {
    using namespace aper;
    auto leaf = types::integer(0, 15);
    for (uint32_t i = 0; i < depth; ++i) {
        leaf = types::sequence({types::field("child", leaf)}, {}, false);
    }
    return leaf;
}

aper::Value nested_value(uint32_t depth) {
    using namespace aper;
    Value value = make_integer(7);
    for (uint32_t i = 0; i < depth; ++i)
        value = make_sequence({field(0, "child", std::move(value))});
    return value;
}

void test_error_categories_and_offsets() {
    using namespace aper;
    {
        auto schema = types::octet_string(std::nullopt, std::nullopt);
        std::vector<uint8_t> bytes = {0xC0};
        DecodeOutput out = decode_raw(schema, bytes);
        CHECK(out.status == Status::Error);
        // Re-decode to inspect the error object.
        Decoder decoder(schema);
        decoder.feed(bytes.data(), bytes.size());
        decoder.finish();
        CHECK(decoder.error().code == ErrorCode::InvalidLengthDeterminant);
        CHECK(decoder.error().bit_offset == 0);
        CHECK(decoder.error().byte_offset == 0);
    }
    {
        auto schema = types::integer(0, 2);
        std::vector<uint8_t> bytes = {0xC0};  // 11 + six zero pad bits
        Decoder decoder(schema);
        decoder.feed(bytes.data(), bytes.size());
        CHECK(decoder.finish() == Status::Error);
        CHECK(decoder.error().code == ErrorCode::ValueOutOfRange);
        CHECK(decoder.error().bit_offset == 0);
    }
    {
        auto schema = types::sequence(
            {}, {types::extension_field("x", types::integer(0, 255))}, true);
        ManualWriter w;
        w.write_bits(1, 1);
        w.write_bits(1, 0);
        w.write_bits(6, 15);  // count 16
        w.write_bits(8, 0xFF);
        Decoder decoder(schema);
        decoder.feed(w.data.data(), w.data.size());
        CHECK(decoder.finish() == Status::Error);
        CHECK(decoder.error().code == ErrorCode::TruncatedExtensionBitmap);
        CHECK(decoder.error().bit_offset == w.data.size() * 8);
    }
    {
        auto schema = nested_schema(5);
        auto bytes = Encoder(schema).encode(nested_value(5));
        DecoderOptions options;
        options.max_depth = 3;
        DecodeOutput out = decode_raw(schema, bytes, options);
        CHECK(out.status == Status::Error);
        Decoder decoder(schema, options);
        decoder.feed(bytes.data(), bytes.size());
        decoder.finish();
        CHECK(decoder.error().code == ErrorCode::MaxNestingDepthExceeded);
    }
    {
        auto schema = types::fixed_bit_string(6);
        std::vector<uint8_t> bytes = {0xAB};  // 101010 + non-zero pad 11
        Decoder decoder(schema);
        decoder.feed(bytes.data(), bytes.size());
        CHECK(decoder.finish() == Status::Error);
        CHECK(decoder.error().code == ErrorCode::NonCanonicalPadding);
        CHECK(decoder.error().bit_offset == 6);
        CHECK(decoder.error().bit_in_byte == 6);
    }
}

void test_choice_and_sequence_of() {
    using namespace aper;
    auto schema = types::choice(
        {
            types::alternative("number", types::integer(0, 100000)),
            types::alternative("blob", types::octet_string(0, 8)),
        },
        {types::alternative("text", types::octet_string(0, 8))}, true);

    Value number_choice;
    number_choice.kind = TypeKind::Choice;
    number_choice.selected_index = 0;
    number_choice.selected_name = "number";
    number_choice.selected = std::make_shared<Value>(make_integer(999));

    Value extension_choice;
    extension_choice.kind = TypeKind::Choice;
    extension_choice.selected_index = 2;
    extension_choice.selected_name = "text";
    extension_choice.selected = std::make_shared<Value>(make_octets({9, 8, 7}));

    for (const Value& value : {number_choice, extension_choice}) {
        auto bytes = Encoder(schema).encode(value);
        DecodeOutput whole = decode_raw(schema, bytes);
        CHECK(whole.status == Status::Ok);
        CHECK(whole.value && equal_value(value, *whole.value));
        for (size_t p = 1; p < bytes.size(); ++p) {
            DecodeOutput split =
                decode_with_splits(schema, bytes, {p});
            CHECK(split.status == Status::Ok);
            CHECK(split.value && equal_value(value, *split.value));
        }
    }
}

void test_integer_and_string_alignment_rules() {
    using namespace aper;
    struct Case {
        TypePtr schema;
        Value value;
    };

    std::vector<Case> cases;
    cases.push_back({types::integer(-5, 10), make_integer(-5)});
    cases.push_back({types::integer(-5, 10), make_integer(10)});
    cases.push_back({types::integer(0, 255), make_integer(255)});
    cases.push_back({types::integer(0, 256), make_integer(256)});
    cases.push_back({types::integer(0, 65536), make_integer(65535)});
    cases.push_back({types::semi_constrained_integer(0), make_integer(300)});
    cases.push_back({types::unconstrained_integer(), make_integer(-129)});
    cases.push_back({types::fixed_octet_string(1), make_octets({0x42})});
    cases.push_back({types::fixed_octet_string(2), make_octets({1, 2})});
    cases.push_back({types::fixed_octet_string(3), make_octets({1, 2, 3})});
    {
        auto sb = std::make_shared<BitStringValue>();
        sb->bit_length = 15;
        sb->data = {0xFF, 0xFE};
        Value v;
        v.kind = TypeKind::BitString;
        v.bit_string = sb;
        cases.push_back({types::fixed_bit_string(15), v});
    }
    {
        auto sb = std::make_shared<BitStringValue>();
        sb->bit_length = 16;
        sb->data = {0xAA, 0x55};
        Value v;
        v.kind = TypeKind::BitString;
        v.bit_string = sb;
        cases.push_back({types::fixed_bit_string(16), v});
    }

    for (const Case& c : cases) {
        const auto bytes = Encoder(c.schema).encode(c.value);
        DecodeOutput out = decode_raw(c.schema, bytes);
        CHECK(out.status == Status::Ok);
        CHECK(out.value && equal_value(c.value, *out.value));
    }
}

void test_random_input_is_safely_rejected() {
    const auto schema = make_main_schema();
    std::mt19937 rng(0xC0FFEEu);
    std::uniform_int_distribution<uint32_t> dist(0, 255);
    for (uint32_t iteration = 0; iteration < 400; ++iteration) {
        const size_t size = iteration * 13u % 1024u;
        std::vector<uint8_t> bytes(size);
        for (uint8_t& byte : bytes) byte = static_cast<uint8_t>(dist(rng));
        DecodeOutput out = decode_raw(schema, bytes);
        CHECK(out.status == aper::Status::Ok ||
              out.status == aper::Status::Error);
    }
}

}  // namespace

int main() {
    test_length_boundaries_and_split_invariance();
    test_unknown_extension_skip_and_next_message();
    test_error_categories_and_offsets();
    test_choice_and_sequence_of();
    test_integer_and_string_alignment_rules();
    test_random_input_is_safely_rejected();
    if (g_failures) {
        std::fprintf(stderr, "%d test checks failed\n", g_failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
