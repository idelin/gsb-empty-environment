#include "aper/aper.hpp"

#include <algorithm>
#include <cstring>
#include <deque>
#include <limits>
#include <new>
#include <utility>

namespace aper {

const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::None: return "None";
        case ErrorCode::UnexpectedEndOfStream: return "UnexpectedEndOfStream";
        case ErrorCode::InvalidLengthDeterminant: return "InvalidLengthDeterminant";
        case ErrorCode::LengthOutOfRange: return "LengthOutOfRange";
        case ErrorCode::ValueOutOfRange: return "ValueOutOfRange";
        case ErrorCode::TruncatedPresenceBitmap: return "TruncatedPresenceBitmap";
        case ErrorCode::TruncatedExtensionBitmap: return "TruncatedExtensionBitmap";
        case ErrorCode::MaxNestingDepthExceeded: return "MaxNestingDepthExceeded";
        case ErrorCode::NonCanonicalPadding: return "NonCanonicalPadding";
        case ErrorCode::InvalidChoiceIndex: return "InvalidChoiceIndex";
        case ErrorCode::InvalidEnumerationIndex: return "InvalidEnumerationIndex";
        case ErrorCode::InvalidOpenType: return "InvalidOpenType";
        case ErrorCode::OpenTypeContentMismatch: return "OpenTypeContentMismatch";
        case ErrorCode::TrailingData: return "TrailingData";
        case ErrorCode::MessageTooLarge: return "MessageTooLarge";
        case ErrorCode::ResourceLimit: return "ResourceLimit";
        case ErrorCode::InvalidSchema: return "InvalidSchema";
        case ErrorCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

namespace types {

namespace {
TypePtr make(TypeKind kind) {
    auto t = std::make_shared<Type>();
    t->kind = kind;
    return t;
}

TypePtr make_string(TypeKind kind, std::optional<uint64_t> lower,
                    std::optional<uint64_t> upper, bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = kind;
    t->has_size_lower = lower.has_value();
    t->has_size_upper = upper.has_value();
    if (lower) t->size_lower = *lower;
    if (upper) t->size_upper = *upper;
    t->fixed_size = lower && upper && *lower == *upper;
    t->size_extensible = extensible;
    t->extensible = extensible;
    return t;
}
}  // namespace

TypePtr boolean() { return make(TypeKind::Boolean); }
TypePtr null() { return make(TypeKind::Null); }

TypePtr integer(int64_t lower, int64_t upper, bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::Integer;
    t->has_lower = true;
    t->has_upper = true;
    t->lower = lower;
    t->upper = upper;
    t->extensible = extensible;
    return t;
}

TypePtr semi_constrained_integer(int64_t lower, bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::Integer;
    t->has_lower = true;
    t->lower = lower;
    t->extensible = extensible;
    return t;
}

TypePtr unconstrained_integer(bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::Integer;
    t->extensible = extensible;
    return t;
}

TypePtr enumerated(std::vector<std::string> names,
                   bool extensible,
                   std::vector<std::string> extension_names) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::Enumerated;
    t->enum_names = std::move(names);
    t->extension_enum_names = std::move(extension_names);
    t->extensible = extensible || !t->extension_enum_names.empty();
    return t;
}

TypePtr bit_string(std::optional<uint64_t> lower,
                   std::optional<uint64_t> upper,
                   bool extensible) {
    return make_string(TypeKind::BitString, lower, upper, extensible);
}

TypePtr bit_string(uint64_t lower, uint64_t upper, bool extensible) {
    return bit_string(std::optional<uint64_t>(lower),
                      std::optional<uint64_t>(upper), extensible);
}

TypePtr fixed_bit_string(uint64_t size, bool extensible) {
    return bit_string(std::optional<uint64_t>(size),
                      std::optional<uint64_t>(size), extensible);
}

TypePtr octet_string(std::optional<uint64_t> lower,
                     std::optional<uint64_t> upper,
                     bool extensible) {
    return make_string(TypeKind::OctetString, lower, upper, extensible);
}

TypePtr octet_string(uint64_t lower, uint64_t upper, bool extensible) {
    return octet_string(std::optional<uint64_t>(lower),
                        std::optional<uint64_t>(upper), extensible);
}

TypePtr fixed_octet_string(uint64_t size, bool extensible) {
    return octet_string(std::optional<uint64_t>(size),
                        std::optional<uint64_t>(size), extensible);
}

TypePtr sequence(std::vector<Component> root_components,
                 std::vector<Component> extension_additions,
                 bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::Sequence;
    t->components = std::move(root_components);
    t->extension_additions = std::move(extension_additions);
    t->sequence_extensible =
        extensible || !t->extension_additions.empty();
    t->extensible = t->sequence_extensible;
    return t;
}

TypePtr choice(std::vector<Component> root_alternatives,
               std::vector<Component> extension_alternatives,
               bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::Choice;
    t->alternatives = std::move(root_alternatives);
    t->extension_alternatives = std::move(extension_alternatives);
    t->choice_extensible = extensible || !t->extension_alternatives.empty();
    t->extensible = t->choice_extensible;
    return t;
}

TypePtr sequence_of(TypePtr element, std::optional<uint64_t> lower,
                    std::optional<uint64_t> upper, bool extensible) {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::SequenceOf;
    t->element = std::move(element);
    t->has_size_lower = lower.has_value();
    t->has_size_upper = upper.has_value();
    if (lower) t->size_lower = *lower;
    if (upper) t->size_upper = *upper;
    t->fixed_size = lower && upper && *lower == *upper;
    t->size_extensible = extensible;
    t->extensible = extensible;
    return t;
}

TypePtr open_type() {
    auto t = std::make_shared<Type>();
    t->kind = TypeKind::OpenType;
    return t;
}

Component field(std::string name, TypePtr type, bool optional) {
    Component c;
    c.name = std::move(name);
    c.type = std::move(type);
    c.optional = optional;
    return c;
}

Component extension_field(std::string name, TypePtr type, bool optional) {
    Component c = field(std::move(name), std::move(type), optional);
    c.extension = true;
    return c;
}

Component alternative(std::string name, TypePtr type) {
    return field(std::move(name), std::move(type), false);
}

}  // namespace types

namespace {

uint64_t ceil_log2(uint64_t range) {
    // Number of bits needed to represent values 0 .. range-1.
    if (range <= 1) return 0;
    uint64_t value = range - 1;
    uint64_t bits = 0;
    while (value) {
        ++bits;
        value >>= 1;
    }
    return bits;
}

bool add_overflow(uint64_t a, uint64_t b, uint64_t* out) {
    if (a > std::numeric_limits<uint64_t>::max() - b) return true;
    *out = a + b;
    return false;
}

struct BitReader {
    std::vector<uint8_t> buffer;
    size_t head = 0;
    uint8_t bit = 0;
    uint64_t pos = 0;

    size_t available_bits() const {
        if (head >= buffer.size()) return 0;
        return (buffer.size() - head) * 8u - bit;
    }

    size_t available_bytes() const {
        if (bit != 0) return 0;
        return buffer.size() - head;
    }

    void compact() {
        if (head == 0) return;
        buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(head));
        head = 0;
    }

    void append(const uint8_t* data, size_t size) {
        if (size == 0) return;
        if (head > 0) compact();
        buffer.insert(buffer.end(), data, data + size);
    }

    bool read_bits(uint32_t count, uint64_t* out) {
        if (count > 64) return false;
        if (available_bits() < count) return false;
        uint64_t value = 0;
        uint32_t left = count;
        while (left > 0) {
            const uint32_t avail_in_byte = 8u - bit;
            const uint32_t take = std::min(left, avail_in_byte);
            const uint32_t shift = avail_in_byte - take;
            const uint32_t mask = (1u << take) - 1u;
            value = (value << take) |
                    ((buffer[head] >> shift) & static_cast<uint8_t>(mask));
            bit = static_cast<uint8_t>(bit + take);
            if (bit == 8) {
                bit = 0;
                ++head;
            }
            pos += take;
            left -= take;
        }
        *out = value;
        return true;
    }

    bool read_bit(bool* out) {
        uint64_t value = 0;
        if (!read_bits(1, &value)) return false;
        *out = value != 0;
        return true;
    }

    // Returns false with *complete=false if more bytes are required.
    // *complete is true when the alignment was performed.
    bool align(bool strict, uint64_t* bad_bit, bool* complete) {
        *complete = false;
        const uint32_t pad = (8u - bit) & 7u;
        if (pad == 0) {
            *complete = true;
            return true;
        }
        if (available_bits() < pad) return true;
        for (uint32_t i = 0; i < pad; ++i) {
            bool one = false;
            if (!read_bit(&one)) {
                *complete = true;
                *bad_bit = pos;
                return false;
            }
            if (strict && one) {
                *bad_bit = pos - 1;
                *complete = true;
                return false;
            }
        }
        *complete = true;
        return true;
    }

    bool read_bytes(size_t count, std::vector<uint8_t>* out) {
        if (bit != 0) return false;
        if (available_bytes() < count) return false;
        out->insert(out->end(), buffer.begin() + static_cast<std::ptrdiff_t>(head),
                    buffer.begin() + static_cast<std::ptrdiff_t>(head + count));
        head += count;
        pos += static_cast<uint64_t>(count) * 8u;
        return true;
    }

    size_t read_bytes_partial(size_t count, std::vector<uint8_t>* out) {
        if (bit != 0) return 0;
        const size_t take = std::min(count, available_bytes());
        if (take == 0) return 0;
        out->insert(out->end(), buffer.begin() + static_cast<std::ptrdiff_t>(head),
                    buffer.begin() + static_cast<std::ptrdiff_t>(head + take));
        head += take;
        pos += static_cast<uint64_t>(take) * 8u;
        return take;
    }
};

enum class FrameKind {
    Sequence,
    Choice,
    SequenceOf,
    Boolean,
    Null,
    Integer,
    Enumerated,
    BitString,
    OctetString,
    OpenType
};

enum class ChildRole {
    RootField,
    RootAlternative,
    ExtensionAlternative,
    Element,
    ExtensionAddition
};

struct OpenSegment {
    uint64_t logical_start_byte = 0;
    uint64_t stream_start_bit = 0;
    uint64_t bytes = 0;
};

struct Frame {
    FrameKind kind = FrameKind::Null;
    const Type* type = nullptr;
    std::string name;
    std::string path;
    uint32_t depth = 0;
    uint64_t start_bit = 0;
    Value result;

    uint32_t stage = 0;
    uint32_t index = 0;
    uint32_t pending_index = 0;
    ChildRole role = ChildRole::RootField;
    bool flag = false;

    // Presence / extension bitmaps.
    std::shared_ptr<BitStringValue> bitmap;
    uint64_t bitmap_bits = 0;
    uint64_t bitmap_read = 0;
    uint64_t bitmap_start_bit = 0;
    uint64_t extension_count = 0;
    uint64_t extension_item = 0;
    std::vector<uint8_t> presence;
    std::vector<uint8_t> extension_presence;

    // A resumable constrained whole-number decoder.
    uint64_t number_start_bit = 0;
    uint64_t number_lower = 0;
    uint64_t number_range = 1;
    uint32_t number_bits = 0;
    uint64_t number_raw = 0;
    uint8_t number_stage = 0;
    uint8_t ns_stage = 0;
    bool number_ready = false;
    bool integer_signed = false;

    // General length determinant cursor.
    bool length_started = false;
    bool length_final = false;
    uint8_t length_phase = 0;
    uint8_t length_first = 0;
    uint64_t length_chunk = 0;
    uint64_t length_total = 0;
    uint64_t length_start_bit = 0;

    // Payload cursor.  A fragmented length is represented by consecutive
    // [length determinant][chunk] pairs.
    uint64_t units_remaining = 0;
    uint64_t total_units = 0;
    uint64_t content_start_bit = 0;
    bool content_aligned = false;
    bool fixed_content = false;

    std::shared_ptr<BitStringValue> bits;
    std::shared_ptr<OctetStringValue> octets;
    std::vector<uint8_t> raw;
    std::vector<OpenSegment> segments;
    std::vector<uint8_t> integer_bytes;

    // Open type metadata.
    bool known_extension = false;
    const Component* extension_component = nullptr;
    uint32_t extension_index = 0;
    bool suppress_value_event = false;
    bool outer_pad_pending = false;
};
}  // namespace

struct Decoder::Impl {
    enum class StepResult { Progress, NeedMore, Done, Failed };
    enum class ReadResult { Progress, NeedMore, Failed };

    TypePtr root;
    DecoderOptions options;
    EventSink sink;

    BitReader reader;
    std::deque<Frame> stack;
    DecodeError error;
    bool failed_flag = false;
    bool finished = false;
    bool single_done = false;
    bool message_active = false;
    uint64_t messages_completed = 0;
    uint64_t message_bytes = 0;
    std::shared_ptr<Value> last_message;

    Impl(TypePtr r, DecoderOptions o, EventSink s)
        : root(std::move(r)), options(std::move(o)), sink(std::move(s)) {}

    bool has_sink() const { return static_cast<bool>(sink); }

    void emit(const Event& event) {
        if (sink) sink(event);
    }

    void set_error(ErrorCode code, uint64_t bit, std::string path,
                   std::string message) {
        if (failed_flag) return;
        failed_flag = true;
        error.code = code;
        error.bit_offset = bit;
        error.byte_offset = bit >> 3;
        error.bit_in_byte = static_cast<uint32_t>(bit & 7u);
        error.path = std::move(path);
        error.message = std::move(message);
    }

    bool push_frame(FrameKind kind, const Type* type, const std::string& name,
                    const std::string& path, ChildRole role,
                    uint32_t depth) {
        if (depth > options.max_depth) {
            set_error(ErrorCode::MaxNestingDepthExceeded, reader.pos, path,
                      "maximum PER nesting depth exceeded");
            return false;
        }
        Frame frame;
        frame.kind = kind;
        frame.type = type;
        frame.name = name;
        frame.path = path;
        frame.depth = depth;
        frame.start_bit = reader.pos;
        frame.role = role;
        frame.result.type_name = type ? type->name : std::string();
        if (kind == FrameKind::Sequence || kind == FrameKind::Choice ||
            kind == FrameKind::SequenceOf) {
            if (options.emit_container_events) {
                Event event;
                event.kind = EventKind::ContainerBegin;
                event.path = path;
                event.name = name;
                event.depth = depth;
                event.encoded_bits.start = reader.pos;
                event.encoded_bits.end = reader.pos;
                event.value_bits = event.encoded_bits;
                emit(event);
            }
        }
        stack.push_back(std::move(frame));
        return true;
    }

    static std::string child_path(const std::string& parent,
                                  const std::string& child) {
        if (parent.empty()) return child;
        if (child.empty()) return parent;
        return parent + "." + child;
    }

    static std::string element_path(const std::string& parent, uint64_t index) {
        return parent + "[" + std::to_string(index) + "]";
    }

    // ---------------------------------------------------------------------
    // Bitmap helpers
    // ---------------------------------------------------------------------

    bool begin_bitmap(Frame* frame, uint64_t bits, bool extension) {
        if (bits > (extension ? options.max_extension_bitmap_bits
                              : (1ull << 20))) {
            set_error(ErrorCode::ResourceLimit, frame->start_bit, frame->path,
                      "presence bitmap is too large");
            return false;
        }
        frame->bitmap = std::make_shared<BitStringValue>();
        frame->bitmap->data.assign(
            static_cast<size_t>((bits + 7u) / 8u), 0);
        frame->bitmap_bits = bits;
        frame->bitmap_read = 0;
        frame->bitmap_start_bit = reader.pos;
        return true;
    }

    ReadResult read_bitmap_bit(Frame* frame, std::vector<uint8_t>* target,
                               bool extension) {
        if (frame->bitmap_read >= frame->bitmap_bits)
            return ReadResult::Progress;
        bool bit_value = false;
        if (!reader.read_bit(&bit_value)) return ReadResult::NeedMore;
        const uint64_t at = frame->bitmap_read;
        const size_t byte = static_cast<size_t>(at >> 3);
        const uint8_t mask = static_cast<uint8_t>(1u << (7 - (at & 7u)));
        if (bit_value) frame->bitmap->data[byte] |= mask;
        frame->bitmap->bit_length = at + 1;
        target->push_back(bit_value ? 1 : 0);
        ++frame->bitmap_read;
        if (frame->bitmap_read == frame->bitmap_bits) {
            Event event;
            event.kind = extension ? EventKind::ExtensionBitmap
                                   : EventKind::PresenceBitmap;
            event.path = frame->path;
            event.name = frame->name;
            event.depth = frame->depth;
            event.extension = extension;
            event.encoded_bits.start = frame->bitmap_start_bit;
            event.encoded_bits.end = reader.pos;
            event.value_bits = event.encoded_bits;
            event.bitmap = frame->bitmap;
            emit(event);
        }
        return ReadResult::Progress;
    }

    // ---------------------------------------------------------------------
    // Length determinants
    // ---------------------------------------------------------------------

    struct LengthResult {
        uint64_t units = 0;
        bool final = false;
    };

    // Unconstrained aligned length determinant.  Each call returns one
    // chunk.  0xC1..0xC4 means a 16K/32K/48K/64K data fragment follows and
    // another determinant is required afterwards.  A final short determinant
    // (possibly zero) terminates the sequence.
    ReadResult read_length_chunk(Frame* frame, LengthResult* result) {
        for (;;) {
            if (!frame->length_started) {
                frame->length_started = true;
                frame->length_phase = 0;
            }
            if (frame->length_phase == 0) {
                uint64_t pad_bad = 0;
                bool align_complete = false;
                if (!reader.align(options.strict_padding, &pad_bad, &align_complete)) {
                    if (align_complete) {
                        set_error(ErrorCode::NonCanonicalPadding, pad_bad,
                                  frame->path, "non-zero alignment padding");
                        return ReadResult::Failed;
                    }
                    return ReadResult::NeedMore;
                }
                if (!align_complete) return ReadResult::NeedMore;
                frame->length_start_bit = reader.pos;
                uint64_t value = 0;
                if (!reader.read_bits(8, &value)) return ReadResult::NeedMore;
                frame->length_first = static_cast<uint8_t>(value);
                frame->length_phase = 1;
            }
            const uint8_t first = frame->length_first;
            if (first < 0x80) {
                result->units = first;
                result->final = true;
                frame->length_final = true;
                frame->length_started = false;
                return ReadResult::Progress;
            }
            if (first < 0xC0) {
                if (frame->length_phase < 2) {
                    uint64_t low = 0;
                    if (!reader.read_bits(8, &low)) return ReadResult::NeedMore;
                    frame->length_first = static_cast<uint8_t>((uint64_t(first) << 8) | low);
                    frame->length_phase = 2;
                }
                const uint64_t value =
                    ((static_cast<uint64_t>(first & 0x3Fu) << 8) |
                     (static_cast<uint64_t>(frame->length_first) & 0xFFu));
                result->units = value;
                result->final = true;
                frame->length_final = true;
                frame->length_started = false;
                return ReadResult::Progress;
            }
            if (first >= 0xC1 && first <= 0xC4) {
                result->units = static_cast<uint64_t>(first & 0x07u) * 16384u;
                result->final = false;
                frame->length_started = false;
                return ReadResult::Progress;
            }
            set_error(ErrorCode::InvalidLengthDeterminant,
                      frame->length_start_bit, frame->path,
                      "invalid aligned PER length determinant");
            return ReadResult::Failed;
        }
    }

    bool check_total(Frame* frame, uint64_t add_units, uint64_t unit_bits) {
        uint64_t next = 0;
        if (add_overflow(frame->total_units, add_units, &next)) {
            set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                      frame->path, "length overflow");
            return false;
        }
        const uint64_t bits_per_unit = unit_bits ? unit_bits : 8;
        if (bits_per_unit == 1) {
            if ((next + 7u) / 8u > options.max_value_bytes) {
                set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                          frame->path, "value exceeds configured byte limit");
                return false;
            }
        } else {
            const uint64_t bytes = next * bits_per_unit / 8u;
            if (bytes > options.max_value_bytes) {
                set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                          frame->path, "value exceeds configured byte limit");
                return false;
            }
        }
        frame->total_units = next;
        return true;
    }

    bool add_message_bytes(Frame* frame, uint64_t bytes) {
        uint64_t next = 0;
        if (add_overflow(message_bytes, bytes, &next) ||
            next > options.max_message_bytes) {
            set_error(ErrorCode::MessageTooLarge, frame->length_start_bit,
                      frame->path, "message exceeds configured byte limit");
            return false;
        }
        message_bytes = next;
        return true;
    }

    // ---------------------------------------------------------------------
    // Constrained whole numbers
    // ---------------------------------------------------------------------

    // Prepares stages 0=align, 1=read, 2=done for a constrained number.
    void prepare_number(Frame* frame, uint64_t lower, uint64_t range, uint64_t now) {
        frame->number_lower = lower;
        frame->number_range = range;
        frame->number_start_bit = now;
        frame->number_bits = static_cast<uint32_t>(ceil_log2(range));
        frame->number_stage = 0;
    }

    ReadResult read_constrained_number(Frame* frame, uint64_t* value) {
        const uint64_t range = frame->number_range;
        if (range <= 1) {
            *value = frame->number_lower;
            return ReadResult::Progress;
        }
        if (range <= 255) {
            // Range <= 255: unaligned minimum-width bit-field.
            uint64_t raw = 0;
            if (!reader.read_bits(frame->number_bits, &raw))
                return ReadResult::NeedMore;
            if (raw >= range) {
                set_error(ErrorCode::ValueOutOfRange, frame->number_start_bit,
                          frame->path, "constrained value outside range");
                return ReadResult::Failed;
            }
            *value = frame->number_lower + raw;
            return ReadResult::Progress;
        }
        if (frame->number_stage == 0) {
            uint64_t bad = 0;
            bool complete = false;
            if (!reader.align(options.strict_padding, &bad, &complete)) {
                if (complete) {
                    set_error(ErrorCode::NonCanonicalPadding, bad, frame->path,
                              "non-zero alignment padding");
                    return ReadResult::Failed;
                }
                return ReadResult::NeedMore;
            }
            if (!complete) return ReadResult::NeedMore;
            frame->number_start_bit = reader.pos;
            frame->number_stage = 1;
        }
        const uint32_t width = range <= 256 ? 8u : 16u;
        uint64_t raw = 0;
        if (!reader.read_bits(width, &raw)) return ReadResult::NeedMore;
        if (raw >= range) {
            set_error(ErrorCode::ValueOutOfRange, frame->number_start_bit,
                      frame->path, "constrained value outside range");
            return ReadResult::Failed;
        }
        *value = frame->number_lower + raw;
        return ReadResult::Progress;
    }

    // ---------------------------------------------------------------------
    // Normally small non-negative whole numbers
    // ---------------------------------------------------------------------

    // Returns Progress when *value is set, NeedMore when waiting for input.
    // Stages: 0 = first bit, 1 = six-bit value, 2 = general length value.
    ReadResult read_normally_small(Frame* frame, uint64_t lower,
                                   uint64_t* value) {
        if (frame->ns_stage == 0) {
            bool first = false;
            if (!reader.read_bit(&first)) return ReadResult::NeedMore;
            if (!first) {
                frame->ns_stage = 1;
            } else {
                frame->ns_stage = 2;
                frame->length_started = false;
            }
        }
        if (frame->ns_stage == 1) {
            uint64_t small = 0;
            if (!reader.read_bits(6, &small)) return ReadResult::NeedMore;
            if (lower > std::numeric_limits<uint64_t>::max() - small) {
                set_error(ErrorCode::ValueOutOfRange, frame->start_bit,
                          frame->path, "normally-small value overflow");
                return ReadResult::Failed;
            }
            *value = lower + small;
            return ReadResult::Progress;
        }
        if (frame->ns_stage == 2) {
            LengthResult len{};
            ReadResult r = read_length_chunk(frame, &len);
            if (r != ReadResult::Progress) return r;
            if (!len.final) {
                set_error(ErrorCode::InvalidLengthDeterminant,
                          frame->length_start_bit, frame->path,
                          "fragmented normally-small value is not supported");
                return ReadResult::Failed;
            }
            if (lower > std::numeric_limits<uint64_t>::max() - len.units) {
                set_error(ErrorCode::ValueOutOfRange, frame->start_bit,
                          frame->path, "normally-small value overflow");
                return ReadResult::Failed;
            }
            *value = lower + len.units;
            return ReadResult::Progress;
        }
        *value = lower;
        return ReadResult::Progress;
    }

    // ---------------------------------------------------------------------
    // Frame creation / completion
    // ---------------------------------------------------------------------

    bool create_frame_for_type(const Type* type, const std::string& name,
                               const std::string& path, ChildRole role,
                               uint32_t depth, const Component* component,
                               uint32_t extension_index) {
        if (!type) {
            set_error(ErrorCode::InvalidSchema, reader.pos, path,
                      "component has no type");
            return false;
        }
        FrameKind kind = FrameKind::Null;
        switch (type->kind) {
            case TypeKind::Boolean: kind = FrameKind::Boolean; break;
            case TypeKind::Null: kind = FrameKind::Null; break;
            case TypeKind::Integer: kind = FrameKind::Integer; break;
            case TypeKind::Enumerated: kind = FrameKind::Enumerated; break;
            case TypeKind::BitString: kind = FrameKind::BitString; break;
            case TypeKind::OctetString: kind = FrameKind::OctetString; break;
            case TypeKind::Sequence: kind = FrameKind::Sequence; break;
            case TypeKind::Choice: kind = FrameKind::Choice; break;
            case TypeKind::SequenceOf: kind = FrameKind::SequenceOf; break;
            case TypeKind::OpenType: kind = FrameKind::OpenType; break;
        }
        if (!push_frame(kind, type, name, path, role, depth)) return false;
        Frame* f = &stack.back();
        f->known_extension = component && component->extension;
        f->extension_component = component;
        f->extension_index = extension_index;
        return true;
    }

    void complete_frame() {
        Frame frame = std::move(stack.back());
        stack.pop_back();
        frame.result.encoded_bits.start = frame.start_bit;
        frame.result.encoded_bits.end = reader.pos;
        if (frame.kind == FrameKind::Sequence ||
            frame.kind == FrameKind::Choice ||
            frame.kind == FrameKind::SequenceOf) {
            if (options.emit_container_events) {
                Event event;
                event.kind = EventKind::ContainerEnd;
                event.path = frame.path;
                event.name = frame.name;
                event.depth = frame.depth;
                event.encoded_bits = frame.result.encoded_bits;
                event.value_bits = frame.result.value_bits;
                emit(event);
            }
        } else if (options.emit_value_events && !frame.suppress_value_event) {
            Event event;
            event.kind = EventKind::FieldValue;
            event.path = frame.path;
            event.name = frame.name;
            event.depth = frame.depth;
            event.extension = frame.known_extension;
            event.index = frame.extension_index;
            event.encoded_bits = frame.result.encoded_bits;
            event.value_bits = frame.result.value_bits;
            event.value = frame.result;
            emit(event);
        }

        if (stack.empty()) {
            finish_root_message(std::move(frame));
            return;
        }
        deliver_to_parent(std::move(frame));
    }

    void deliver_to_parent(Frame child) {
        Frame* parent = &stack.back();
        switch (parent->kind) {
            case FrameKind::Sequence:
                if (child.role == ChildRole::ExtensionAddition) {
                    append_extension_value(parent, std::move(child));
                } else {
                    append_root_field(parent, std::move(child));
                }
                break;
            case FrameKind::Choice:
                parent->result.kind = TypeKind::Choice;
                parent->result.selected_index =
                    static_cast<uint32_t>(child.pending_index);
                parent->result.selected_name = child.name;
                parent->result.selected =
                    std::make_shared<Value>(std::move(child.result));
                parent->result.value_bits.start = child.start_bit;
                parent->result.value_bits.end = reader.pos;
                parent->stage = 99;  // complete
                break;
            case FrameKind::SequenceOf:
                parent->result.elements.push_back(std::move(child.result));
                if (parent->units_remaining > 0) --parent->units_remaining;
                parent->stage = 4;
                break;
            default:
                break;
        }
    }

    void append_root_field(Frame* parent, Frame child) {
        const uint32_t idx = parent->pending_index;
        if (idx >= parent->result.fields.size()) {
            parent->result.fields.resize(idx + 1);
        }
        Field& out = parent->result.fields[idx];
        out.name = child.name;
        out.index = idx;
        out.present = true;
        out.extension = false;
        out.value = std::move(child.result);
        parent->index = idx + 1;
        parent->stage = 3;
    }

    void append_extension_value(Frame* parent, Frame child) {
        const uint32_t idx = child.extension_index;
        const size_t field_idx =
            parent->type->components.size() + static_cast<size_t>(idx);
        if (field_idx >= parent->result.fields.size()) {
            parent->result.fields.resize(field_idx + 1);
        }
        Field& out = parent->result.fields[field_idx];
        out.name = child.name;
        out.index = static_cast<uint32_t>(field_idx);
        out.present = true;
        out.extension = true;
        out.value = std::move(child.result);
        parent->extension_item = static_cast<uint64_t>(idx) + 1;
        parent->stage = 6;
    }

    void finish_root_message(Frame root_frame) {
        root_frame.result.encoded_bits.start = root_frame.start_bit;
        root_frame.result.encoded_bits.end = reader.pos;
        auto completed = std::make_shared<Value>(std::move(root_frame.result));
        last_message = completed;
        ++messages_completed;
        message_active = false;
        message_bytes = 0;

        Event event;
        event.kind = EventKind::MessageEnd;
        event.path = root_frame.path;
        event.name = root_frame.name;
        event.encoded_bits = completed->encoded_bits;
        event.value_bits = completed->value_bits;
        event.value = *completed;
        emit(event);

        if (options.single_message) {
            single_done = true;
            if (reader.available_bits() != 0) {
                set_error(ErrorCode::TrailingData, reader.pos, root_frame.path,
                          "bytes remain after the single message");
            }
        }
    }

    // ---------------------------------------------------------------------
    // Start a message / root
    // ---------------------------------------------------------------------

    bool start_message_if_needed() {
        if (message_active) return true;
        if (single_done) return false;
        if (stack.empty()) {
            message_active = true;
            message_bytes = 0;
            Event begin;
            begin.kind = EventKind::MessageBegin;
            begin.path = root ? root->name : std::string();
            begin.name = begin.path;
            begin.encoded_bits.start = reader.pos;
            begin.encoded_bits.end = reader.pos;
            begin.value_bits = begin.encoded_bits;
            emit(begin);
            return create_frame_for_type(root.get(), begin.name, begin.path,
                                         ChildRole::RootField, 1, nullptr, 0);
        }
        return true;
    }

    // ---------------------------------------------------------------------
    // Message / stream driving
    // ---------------------------------------------------------------------

    Status process() {
        if (failed_flag) return Status::Error;
        if (single_done) return Status::Finished;
        if (stack.empty() && reader.available_bits() == 0) {
            return message_active ? Status::NeedMoreData : Status::Ok;
        }
        if (!start_message_if_needed()) {
            return failed_flag ? Status::Error : Status::Finished;
        }

        while (!stack.empty()) {
            if (failed_flag) return Status::Error;
            Frame* frame = &stack.back();
            if (frame->outer_pad_pending) {
                uint64_t bad = 0;
                bool complete = false;
                if (!reader.align(options.strict_padding, &bad, &complete)) {
                    if (complete) {
                        set_error(ErrorCode::NonCanonicalPadding, bad, frame->path,
                                  "non-zero outer PER padding");
                        return Status::Error;
                    }
                    reader.compact();
                    return Status::NeedMoreData;
                }
                if (!complete) {
                    reader.compact();
                    return Status::NeedMoreData;
                }
                complete_frame();
                if (failed_flag) return Status::Error;
                if (single_done) return Status::Finished;
                if (stack.empty()) {
                    if (reader.available_bits() == 0) break;
                    message_active = false;
                    if (!start_message_if_needed()) break;
                }
                continue;
            }
            StepResult step{};
            switch (frame->kind) {
                case FrameKind::Boolean: step = step_boolean(frame, reader); break;
                case FrameKind::Null: step = step_null(frame); break;
                case FrameKind::Integer: step = step_integer(frame, reader); break;
                case FrameKind::Enumerated: step = step_enumerated(frame, reader); break;
                case FrameKind::BitString: step = step_string(frame, reader, true); break;
                case FrameKind::OctetString: step = step_string(frame, reader, false); break;
                case FrameKind::Sequence: step = step_sequence(frame, reader); break;
                case FrameKind::Choice: step = step_choice(frame, reader); break;
                case FrameKind::SequenceOf: step = step_sequence_of(frame, reader); break;
                case FrameKind::OpenType: step = step_open_type(frame, reader); break;
            }
            if (step == StepResult::NeedMore) {
                reader.compact();
                return Status::NeedMoreData;
            }
            if (step == StepResult::Failed) {
                reader.compact();
                return Status::Error;
            }
            if (step == StepResult::Done) {
                if (stack.size() == 1) {
                    frame->outer_pad_pending = true;
                    continue;
                }
                complete_frame();
                if (failed_flag) return Status::Error;
                if (single_done) return Status::Finished;
                if (stack.empty()) {
                    // Only start another root when data is already waiting.
                    if (reader.available_bits() == 0) break;
                    message_active = false;
                    if (!start_message_if_needed()) break;
                }
            }
        }
        reader.compact();
        if (failed_flag) return Status::Error;
        if (single_done) return Status::Finished;
        return message_active ? Status::NeedMoreData : Status::Ok;
    }

    // ---------------------------------------------------------------------
    // Step implementations (declared below, defined further down)
    // ---------------------------------------------------------------------

    StepResult step_boolean(Frame* frame, BitReader& r);
    StepResult step_null(Frame* frame);
    StepResult step_integer(Frame* frame, BitReader& r);
    StepResult step_enumerated(Frame* frame, BitReader& r);
    StepResult step_string(Frame* frame, BitReader& r, bool is_bit_string);
    StepResult step_sequence(Frame* frame, BitReader& r);
    StepResult step_choice(Frame* frame, BitReader& r);
    StepResult step_sequence_of(Frame* frame, BitReader& r);
    StepResult step_open_type(Frame* frame, BitReader& r);

    StepResult align_stage(ErrorCode* code, uint64_t* bad_bit, bool* complete);
    StepResult read_payload_chunk(Frame* frame, uint64_t total_limit_bytes);
    StepResult start_length_for_string(Frame* frame, bool is_bit_string);
    StepResult finish_payload(Frame* frame, bool is_bit_string);
    StepResult start_extension_bitmap(Frame* frame);
    StepResult decode_known_open_type(Frame* frame);
    StepResult skip_or_decode_extension(Frame* frame);
};

// ===========================================================================
// Primitive encodings
// ===========================================================================

Decoder::Impl::StepResult Decoder::Impl::step_boolean(Frame* frame, BitReader& r) {
    bool bit_value = false;
    const uint64_t at = r.pos;
    if (!r.read_bit(&bit_value)) return StepResult::NeedMore;
    frame->result.kind = TypeKind::Boolean;
    frame->result.boolean_value = bit_value;
    frame->result.value_bits.start = at;
    frame->result.value_bits.end = r.pos;
    return StepResult::Done;
}

Decoder::Impl::StepResult Decoder::Impl::step_null(Frame* frame) {
    frame->result.kind = TypeKind::Null;
    frame->result.value_bits.start = frame->start_bit;
    frame->result.value_bits.end = frame->start_bit;
    return StepResult::Done;
}

Decoder::Impl::StepResult Decoder::Impl::step_integer(Frame* frame, BitReader& r) {
    const Type* type = frame->type;
    if (!type) return StepResult::Failed;

    if (frame->stage == 0) {
        frame->flag = false;
        if (type->extensible) {
            bool extension = false;
            if (!r.read_bit(&extension)) return StepResult::NeedMore;
            frame->flag = extension;
        }
        frame->stage = frame->flag ? 10 : 2;
    }

    if (frame->stage == 2 && type->has_upper && type->has_lower) {
        const unsigned __int128 span =
            static_cast<unsigned __int128>(
                static_cast<__int128>(type->upper) -
                static_cast<__int128>(type->lower)) +
            1;
        if (span <= 65536) {
            const uint64_t range = static_cast<uint64_t>(span);
            const uint64_t lower = static_cast<uint64_t>(type->lower);
            if (!frame->number_ready) {
                prepare_number(frame, lower, range, r.pos);
                frame->number_ready = true;
            }
            uint64_t raw_value = 0;
            ReadResult rr = read_constrained_number(frame, &raw_value);
            if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
            if (rr == ReadResult::Failed) return StepResult::Failed;
            const int64_t signed_value = static_cast<int64_t>(raw_value);
            frame->result.kind = TypeKind::Integer;
            frame->result.integer = signed_value;
            frame->result.unsigned_integer = raw_value;
            frame->result.integer_fits_int64 = true;
            frame->result.value_bits.start = frame->number_start_bit;
            frame->result.value_bits.end = r.pos;
            return StepResult::Done;
        }
        // A finite but enormous constraint is encoded like a constrained
        // non-negative integer with a general length determinant.
        frame->integer_signed = false;
        frame->stage = 20;
    } else if (frame->stage == 2) {
        if (type->has_lower && !type->has_upper) {
            frame->integer_signed = true;   // offset from lower bound
        } else {
            frame->integer_signed = true;   // unconstrained INTEGER
        }
        frame->stage = 20;
    } else if (frame->stage == 10) {
        frame->integer_signed = true;
        frame->stage = 20;
    }

    // Stage 20: general length determinant followed by two's-complement (or
    // non-negative constrained offset) octets.
    if (frame->stage == 20) {
        const uint64_t encoded_start = r.pos;
        if (!frame->length_started && frame->units_remaining == 0 &&
            frame->integer_bytes.empty()) {
            frame->length_start_bit = r.pos;
        }
        if (frame->units_remaining == 0) {
            LengthResult len{};
            ReadResult rr = read_length_chunk(frame, &len);
            if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
            if (rr == ReadResult::Failed) return StepResult::Failed;
            if (len.units > 8) {
                set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                          frame->path, "integer value is too large for int64");
                return StepResult::Failed;
            }
            frame->units_remaining = len.units;
            frame->length_final = len.final;
        }
        while (frame->units_remaining > 0) {
            uint64_t byte = 0;
            if (!r.read_bits(8, &byte)) return StepResult::NeedMore;
            frame->integer_bytes.push_back(static_cast<uint8_t>(byte));
            if (frame->integer_bytes.size() > 8) {
                set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                          frame->path, "integer value is too large");
                return StepResult::Failed;
            }
            --frame->units_remaining;
        }
        if (!frame->length_final) {
            frame->units_remaining = 0;
            return StepResult::Progress;
        }

        int64_t signed_value = 0;
        uint64_t unsigned_value = 0;
        const size_t n = frame->integer_bytes.size();
        if (frame->integer_signed) {
            if (n == 0) {
                signed_value = 0;
            } else if (n > 8) {
                set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                          frame->path, "integer value is too large");
                return StepResult::Failed;
            } else {
                uint64_t raw = 0;
                for (size_t i = 0; i < n; ++i)
                    raw = (raw << 8) | frame->integer_bytes[i];
                if (frame->integer_bytes[0] & 0x80) {
                    const uint64_t sign_extend =
                        (~uint64_t(0)) << (n * 8u - 1u);
                    raw |= sign_extend;
                }
                signed_value = static_cast<int64_t>(raw);
            }
        } else {
            if (n > 8) {
                set_error(ErrorCode::LengthOutOfRange, frame->length_start_bit,
                          frame->path, "integer value is too large");
                return StepResult::Failed;
            }
            for (size_t i = 0; i < n; ++i)
                unsigned_value = (unsigned_value << 8) | frame->integer_bytes[i];
        }

        frame->result.kind = TypeKind::Integer;
        if (type->has_lower && type->has_upper) {
            // Huge finite constraint: unsigned offset from lower.
            unsigned_value = frame->integer_bytes.empty() ? 0 : unsigned_value;
            const __int128 total = static_cast<__int128>(type->lower) +
                                   static_cast<__int128>(unsigned_value);
            if (total < type->lower || total > type->upper) {
                set_error(ErrorCode::ValueOutOfRange, encoded_start,
                          frame->path, "integer outside constrained range");
                return StepResult::Failed;
            }
            frame->result.integer = static_cast<int64_t>(total);
            frame->result.unsigned_integer = unsigned_value;
            frame->result.integer_fits_int64 =
                total <= std::numeric_limits<int64_t>::max();
        } else if (type->has_lower) {
            if (signed_value < 0) {
                set_error(ErrorCode::ValueOutOfRange, encoded_start,
                          frame->path, "semi-constrained offset is negative");
                return StepResult::Failed;
            }
            const __int128 total = static_cast<__int128>(type->lower) +
                                   static_cast<__int128>(signed_value);
            frame->result.integer = static_cast<int64_t>(total);
            frame->result.unsigned_integer = static_cast<uint64_t>(signed_value);
            frame->result.integer_fits_int64 =
                total >= std::numeric_limits<int64_t>::min() &&
                total <= std::numeric_limits<int64_t>::max();
        } else {
            frame->result.integer = signed_value;
            frame->result.unsigned_integer = static_cast<uint64_t>(signed_value);
            frame->result.integer_fits_int64 = true;
            if (!frame->flag && frame->stage != 20) {
                // unreachable
            }
        }
        frame->result.value_bits.start = encoded_start;
        frame->result.value_bits.end = r.pos;
        return StepResult::Done;
    }
    return StepResult::Progress;
}

Decoder::Impl::StepResult Decoder::Impl::step_enumerated(Frame* frame, BitReader& r) {
    const Type* type = frame->type;
    if (!type) return StepResult::Failed;
    if (frame->stage == 0) {
        frame->flag = false;
        if (type->extensible) {
            bool extension = false;
            if (!r.read_bit(&extension)) return StepResult::NeedMore;
            frame->flag = extension;
        }
        frame->stage = frame->flag ? 10 : 2;
    }
    if (frame->stage == 2) {
        const uint64_t count = type->enum_names.size();
        if (count == 0) {
            set_error(ErrorCode::InvalidSchema, frame->start_bit, frame->path,
                      "ENUMERATED has no root values");
            return StepResult::Failed;
        }
        if (!frame->number_ready) {
            prepare_number(frame, 0, count, r.pos);
            frame->number_ready = true;
        }
        uint64_t idx = 0;
        ReadResult rr = read_constrained_number(frame, &idx);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        if (idx >= count) {
            set_error(ErrorCode::InvalidEnumerationIndex,
                      frame->number_start_bit, frame->path,
                      "ENUMERATED root index outside range");
            return StepResult::Failed;
        }
        frame->result.kind = TypeKind::Enumerated;
        frame->result.enum_index = idx;
        frame->result.enum_name = type->enum_names[static_cast<size_t>(idx)];
        frame->result.value_bits.start = frame->number_start_bit;
        frame->result.value_bits.end = r.pos;
        return StepResult::Done;
    }
    if (frame->stage == 10) {
        uint64_t idx = 0;
        ReadResult rr = read_normally_small(frame, 0, &idx);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        frame->result.kind = TypeKind::Enumerated;
        frame->result.enum_index = type->enum_names.size() + idx;
        if (idx < type->extension_enum_names.size())
            frame->result.enum_name =
                type->extension_enum_names[static_cast<size_t>(idx)];
        frame->result.value_bits.start = frame->start_bit + (type->extensible ? 1 : 0);
        frame->result.value_bits.end = r.pos;
        return StepResult::Done;
    }
    return StepResult::Progress;
}

Decoder::Impl::StepResult Decoder::Impl::step_string(Frame* frame, BitReader& r,
                                                    bool is_bit_string) {
    const Type* type = frame->type;
    if (!type) return StepResult::Failed;

    if (frame->stage == 0) {
        frame->result.kind = is_bit_string ? TypeKind::BitString
                                          : TypeKind::OctetString;
        if (is_bit_string)
            frame->bits = std::make_shared<BitStringValue>();
        else
            frame->octets = std::make_shared<OctetStringValue>();
        frame->flag = false;
        if (type->size_extensible) {
            bool extension = false;
            if (!r.read_bit(&extension)) return StepResult::NeedMore;
            frame->flag = extension;
        }
        frame->length_start_bit = frame->start_bit;
        frame->fixed_content =
            !frame->flag && type->fixed_size;
        if (frame->fixed_content) {
            frame->total_units = type->size_lower;
            frame->length_final = true;
            frame->units_remaining = type->size_lower;
            frame->stage = 4;
            if (!check_total(frame, 0, is_bit_string ? 1 : 8))
                return StepResult::Failed;
        } else if (!frame->flag && type->has_size_upper &&
                   type->size_upper < 65536) {
            const uint64_t lb = type->has_size_lower ? type->size_lower : 0;
            const uint64_t ub = type->size_upper;
            if (ub < lb) {
                set_error(ErrorCode::InvalidSchema, frame->start_bit,
                          frame->path, "invalid SIZE constraint");
                return StepResult::Failed;
            }
            prepare_number(frame, lb, ub - lb + 1, r.pos);
            frame->number_ready = true;
            frame->stage = 1;
        } else {
            frame->length_start_bit = r.pos;
            frame->stage = 3;
        }
    }

    if (frame->stage == 1) {
        uint64_t total = 0;
        ReadResult rr = read_constrained_number(frame, &total);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        frame->length_final = true;
        frame->total_units = 0;
        frame->units_remaining = total;
        if (!check_total(frame, total, is_bit_string ? 1 : 8))
            return StepResult::Failed;
        frame->stage = 4;
    }

    if (frame->stage == 3) {
        LengthResult len{};
        ReadResult rr = read_length_chunk(frame, &len);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        frame->length_final = len.final;
        frame->units_remaining = len.units;
        if (!check_total(frame, len.units, is_bit_string ? 1 : 8))
            return StepResult::Failed;
        frame->stage = 4;
    }

    if (frame->stage == 4) {
        // Decide whether the payload is octet aligned.
        if (is_bit_string) {
            const bool fixed_short =
                frame->fixed_content && frame->total_units < 16;
            frame->content_aligned = !fixed_short;
        } else {
            frame->content_aligned =
                !(frame->fixed_content && frame->total_units <= 2);
        }
        if (frame->content_aligned) {
            uint64_t bad = 0;
            bool complete = false;
            if (!r.align(options.strict_padding, &bad, &complete)) {
                if (complete) {
                    set_error(ErrorCode::NonCanonicalPadding, bad, frame->path,
                              "non-zero alignment padding");
                    return StepResult::Failed;
                }
                return StepResult::NeedMore;
            }
            if (!complete) return StepResult::NeedMore;
        }
        frame->content_start_bit = r.pos;
        frame->stage = 5;
    }

    if (frame->stage == 5) {
        if (is_bit_string) {
            auto& data = frame->bits->data;
            if (!frame->content_aligned) {
                // Fixed short BIT STRING: at most 15 bits.
                const uint64_t count = frame->units_remaining;
                uint64_t raw = 0;
                if (!r.read_bits(static_cast<uint32_t>(count), &raw))
                    return StepResult::NeedMore;
                data.assign(static_cast<size_t>((count + 7u) / 8u), 0);
                for (uint64_t i = 0; i < count; ++i) {
                    const uint64_t bit = (raw >> (count - 1 - i)) & 1u;
                    if (bit)
                        data[static_cast<size_t>(i >> 3)] |=
                            static_cast<uint8_t>(1u << (7 - (i & 7u)));
                }
                frame->bits->bit_length = count;
                frame->units_remaining = 0;
            } else {
                // Consume whole aligned bytes first for throughput.
                if (frame->units_remaining >= 8 && r.bit == 0) {
                    const uint64_t whole_bytes = frame->units_remaining / 8;
                    const uint64_t before = data.size();
                    const size_t taken =
                        r.read_bytes_partial(static_cast<size_t>(whole_bytes),
                                             &data);
                    if (taken == 0) return StepResult::NeedMore;
                    frame->units_remaining -= static_cast<uint64_t>(taken) * 8;
                    frame->bits->bit_length += static_cast<uint64_t>(taken) * 8;
                    if (!add_message_bytes(frame, taken)) return StepResult::Failed;
                    (void)before;
                }
                if (frame->units_remaining > 0 && frame->units_remaining < 8) {
                    uint64_t raw = 0;
                    if (!r.read_bits(
                            static_cast<uint32_t>(frame->units_remaining), &raw))
                        return StepResult::NeedMore;
                    const uint64_t old = frame->bits->bit_length;
                    const size_t need =
                        static_cast<size_t>((old + frame->units_remaining + 7u) / 8u);
                    if (data.size() < need) data.resize(need, 0);
                    for (uint64_t i = 0; i < frame->units_remaining; ++i) {
                        const uint64_t bit =
                            (raw >> (frame->units_remaining - 1 - i)) & 1u;
                        const uint64_t at = old + i;
                        if (bit)
                            data[static_cast<size_t>(at >> 3)] |=
                                static_cast<uint8_t>(1u << (7 - (at & 7u)));
                    }
                    frame->bits->bit_length += frame->units_remaining;
                    frame->units_remaining = 0;
                }
            }
        } else {
            auto& data = frame->octets->data;
            if (!frame->content_aligned) {
                // Fixed OCTET STRING of one or two octets, unaligned.
                const uint64_t count = frame->units_remaining;
                const uint64_t raw_bits = count * 8;
                uint64_t packed[2] = {0, 0};
                if (raw_bits > 16) {
                    set_error(ErrorCode::InternalError, r.pos, frame->path,
                              "unaligned octet string too long");
                    return StepResult::Failed;
                }
                uint64_t raw = 0;
                if (!r.read_bits(static_cast<uint32_t>(raw_bits), &raw))
                    return StepResult::NeedMore;
                for (uint64_t i = 0; i < count; ++i) {
                    data.push_back(
                        static_cast<uint8_t>((raw >> (8 * (count - 1 - i)) & 0xFFu)));
                }
                (void)packed;
                frame->units_remaining = 0;
                if (!add_message_bytes(frame, count)) return StepResult::Failed;
            } else {
                while (frame->units_remaining > 0) {
                    const size_t taken = r.read_bytes_partial(
                        static_cast<size_t>(frame->units_remaining), &data);
                    if (taken == 0) return StepResult::NeedMore;
                    frame->units_remaining -= taken;
                    if (!add_message_bytes(frame, taken)) return StepResult::Failed;
                }
            }
        }

        if (frame->units_remaining > 0) return StepResult::NeedMore;
        if (!frame->length_final) {
            // Another fragment length determinant follows the fragment data.
            frame->stage = 3;
            return StepResult::Progress;
        }
        frame->stage = 6;
    }

    if (frame->stage == 6) {
        if (is_bit_string && frame->content_aligned) {
            uint64_t bad = 0;
            bool complete = false;
            if (!r.align(options.strict_padding, &bad, &complete)) {
                if (complete) {
                    set_error(ErrorCode::NonCanonicalPadding, bad, frame->path,
                              "non-zero BIT STRING padding");
                    return StepResult::Failed;
                }
                return StepResult::NeedMore;
            }
            if (!complete) return StepResult::NeedMore;
        }
        if (is_bit_string) {
            frame->bits->bit_length = frame->total_units;
            frame->result.bit_string = frame->bits;
            frame->result.value_bits.start = frame->content_start_bit;
            frame->result.value_bits.end =
                frame->content_start_bit + frame->total_units;
        } else {
            frame->result.octet_string = frame->octets;
            frame->result.value_bits.start = frame->content_start_bit;
            frame->result.value_bits.end = r.pos;
        }
        return StepResult::Done;
    }
    return StepResult::Progress;
}

Decoder::Impl::StepResult Decoder::Impl::step_sequence(Frame* frame,
                                                      BitReader& r) {
    const Type* type = frame->type;
    if (!type) return StepResult::Failed;

    if (frame->stage == 0) {
        frame->result.kind = TypeKind::Sequence;
        const size_t root_count = type->components.size();
        const size_t known_ext = type->extension_additions.size();
        frame->result.fields.resize(root_count + known_ext);
        for (size_t i = 0; i < root_count; ++i) {
            Field& out = frame->result.fields[i];
            out.name = type->components[i].name;
            out.index = static_cast<uint32_t>(i);
            out.present = false;
            out.extension = false;
        }
        for (size_t i = 0; i < known_ext; ++i) {
            Field& out = frame->result.fields[root_count + i];
            out.name = type->extension_additions[i].name;
            out.index = static_cast<uint32_t>(root_count + i);
            out.present = false;
            out.extension = true;
        }
        frame->flag = false;
        frame->stage = type->sequence_extensible ? 1 : 2;
    }

    if (frame->stage == 1) {
        bool extension = false;
        if (!r.read_bit(&extension)) return StepResult::NeedMore;
        frame->flag = extension;
        frame->stage = 2;
    }

    if (frame->stage == 2) {
        uint64_t optional_count = 0;
        for (const auto& c : type->components)
            if (c.optional) ++optional_count;
        if (optional_count == 0) {
            frame->stage = 3;
            frame->index = 0;
        } else {
            if (frame->bitmap_bits == 0) {
                if (!begin_bitmap(frame, optional_count, false))
                    return StepResult::Failed;
            }
            while (frame->bitmap_read < frame->bitmap_bits) {
                ReadResult rr =
                    read_bitmap_bit(frame, &frame->presence, false);
                if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
                if (rr == ReadResult::Failed) return StepResult::Failed;
            }
            frame->stage = 3;
            frame->index = 0;
        }
    }

    if (frame->stage == 3) {
        while (frame->index < type->components.size()) {
            const uint32_t idx = frame->index;
            const Component& component = type->components[idx];
            bool present = true;
            if (component.optional) {
                uint32_t ordinal = 0;
                for (uint32_t j = 0; j < idx; ++j)
                    if (type->components[j].optional) ++ordinal;
                present = ordinal < frame->presence.size() &&
                          frame->presence[ordinal] != 0;
            }
            if (!present) {
                Field& out = frame->result.fields[idx];
                out.present = false;
                frame->pending_index = idx;
                ++frame->index;
                continue;
            }
            frame->pending_index = idx;
            frame->stage = 30;
            if (!create_frame_for_type(
                    component.type.get(), component.name,
                    child_path(frame->path, component.name),
                    ChildRole::RootField, frame->depth + 1, &component, 0)) {
                return StepResult::Failed;
            }
            return StepResult::Progress;
        }
        frame->stage = 4;
    }

    if (frame->stage == 4) {
        if (!frame->flag) {
            frame->stage = 7;
        } else {
            uint64_t count = 0;
            ReadResult rr = read_normally_small(frame, 1, &count);
            if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
            if (rr == ReadResult::Failed) return StepResult::Failed;
            if (count == 0) {
                set_error(ErrorCode::LengthOutOfRange, frame->start_bit,
                          frame->path,
                          "extension addition count has lower bound 1");
                return StepResult::Failed;
            }
            if (count > options.max_extension_bitmap_bits) {
                set_error(ErrorCode::ResourceLimit, frame->start_bit,
                          frame->path,
                          "extension addition bitmap is too large");
                return StepResult::Failed;
            }
            frame->extension_count = count;
            if (!begin_bitmap(frame, count, true)) return StepResult::Failed;
            frame->stage = 5;
        }
    }

    if (frame->stage == 5) {
        while (frame->bitmap_read < frame->bitmap_bits) {
            ReadResult rr =
                read_bitmap_bit(frame, &frame->extension_presence, true);
            if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
            if (rr == ReadResult::Failed) return StepResult::Failed;
        }
        frame->stage = 6;
        frame->extension_item = 0;
    }

    if (frame->stage == 6) {
        while (frame->extension_item < frame->extension_count) {
            const uint64_t idx = frame->extension_item;
            if (idx < frame->extension_presence.size() &&
                frame->extension_presence[static_cast<size_t>(idx)] == 0) {
                ++frame->extension_item;
                continue;
            }
            const bool known = idx < type->extension_additions.size();
            const Component* component =
                known ? &type->extension_additions[static_cast<size_t>(idx)]
                      : nullptr;
            const std::string name =
                known ? component->name
                      : ("extension[" + std::to_string(idx) + "]");
            const std::string path =
                known ? child_path(frame->path, component->name)
                      : frame->path + ".extension[" + std::to_string(idx) + "]";
            frame->stage = 60;
            Event begin;
            begin.kind = EventKind::ExtensionBegin;
            begin.path = path;
            begin.name = name;
            begin.index = static_cast<uint32_t>(idx);
            begin.depth = frame->depth + 1;
            begin.extension = true;
            begin.known = known;
            begin.encoded_bits.start = r.pos;
            begin.encoded_bits.end = r.pos;
            begin.value_bits = begin.encoded_bits;
            emit(begin);
            if (!push_frame(FrameKind::OpenType,
                            known ? component->type.get() : nullptr, name, path,
                            ChildRole::ExtensionAddition, frame->depth + 1)) {
                return StepResult::Failed;
            }
            Frame* open = &stack.back();
            open->known_extension = known && open->type &&
                                    open->type->kind != TypeKind::OpenType;
            open->extension_component = component;
            open->extension_index = static_cast<uint32_t>(idx);
            return StepResult::Progress;
        }
        frame->stage = 7;
    }

    if (frame->stage == 7) {
        frame->result.kind = TypeKind::Sequence;
        frame->result.value_bits.start = frame->start_bit;
        frame->result.value_bits.end = r.pos;
        return StepResult::Done;
    }
    return StepResult::Progress;
}

Decoder::Impl::StepResult Decoder::Impl::step_choice(Frame* frame,
                                                    BitReader& r) {
    const Type* type = frame->type;
    if (!type) return StepResult::Failed;
    if (frame->stage == 0) {
        frame->result.kind = TypeKind::Choice;
        frame->flag = false;
        if (type->choice_extensible) {
            frame->stage = 1;
        } else {
            frame->stage = 2;
        }
    }
    if (frame->stage == 1) {
        bool extension = false;
        if (!r.read_bit(&extension)) return StepResult::NeedMore;
        frame->flag = extension;
        frame->stage = extension ? 10 : 2;
    }
    if (frame->stage == 2) {
        const uint64_t count = type->alternatives.size();
        if (count == 0) {
            set_error(ErrorCode::InvalidSchema, frame->start_bit, frame->path,
                      "CHOICE has no root alternatives");
            return StepResult::Failed;
        }
        if (!frame->number_ready) {
            prepare_number(frame, 0, count, r.pos);
            frame->number_ready = true;
        }
        uint64_t idx = 0;
        ReadResult rr = read_constrained_number(frame, &idx);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        if (idx >= count) {
            set_error(ErrorCode::InvalidChoiceIndex,
                      frame->number_start_bit, frame->path,
                      "CHOICE index outside range");
            return StepResult::Failed;
        }
        const Component& alt = type->alternatives[static_cast<size_t>(idx)];
        frame->result.selected_index =
            static_cast<uint32_t>(type->alternatives.size() + idx);
        frame->result.selected_name = alt.name;
        frame->stage = 3;
        if (!create_frame_for_type(
                alt.type.get(), alt.name, child_path(frame->path, alt.name),
                ChildRole::RootAlternative, frame->depth + 1, &alt, 0)) {
            return StepResult::Failed;
        }
        stack.back().pending_index = static_cast<uint32_t>(idx);
        return StepResult::Progress;
    }
    if (frame->stage == 10) {
        uint64_t idx = 0;
        ReadResult rr = read_normally_small(frame, 0, &idx);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        const bool known = idx < type->extension_alternatives.size();
        const Component* alt =
            known ? &type->extension_alternatives[static_cast<size_t>(idx)]
                  : nullptr;
        const std::string name =
            known ? alt->name : ("alternative[" + std::to_string(idx) + "]");
        const std::string path =
            known ? child_path(frame->path, alt->name)
                  : frame->path + ".alternative[" + std::to_string(idx) + "]";
        frame->result.selected_index = static_cast<uint32_t>(idx);
        frame->result.selected_name = name;
        frame->stage = 11;
        Event begin;
        begin.kind = EventKind::ExtensionBegin;
        begin.path = path;
        begin.name = name;
        begin.index = static_cast<uint32_t>(idx);
        begin.depth = frame->depth + 1;
        begin.extension = true;
        begin.known = known;
        begin.encoded_bits.start = r.pos;
        begin.encoded_bits.end = r.pos;
        begin.value_bits = begin.encoded_bits;
        emit(begin);
        if (!push_frame(FrameKind::OpenType, known ? alt->type.get() : nullptr,
                        name, path, ChildRole::ExtensionAlternative,
                        frame->depth + 1)) {
            return StepResult::Failed;
        }
        Frame* open = &stack.back();
        open->pending_index =
            static_cast<uint32_t>(type->alternatives.size() + idx);
        open->known_extension =
            known && open->type && open->type->kind != TypeKind::OpenType;
        open->extension_component = alt;
        open->extension_index = static_cast<uint32_t>(idx);
        return StepResult::Progress;
    }
    if (frame->stage == 99) {
        frame->result.kind = TypeKind::Choice;
        return StepResult::Done;
    }
    return StepResult::Progress;
}

Decoder::Impl::StepResult Decoder::Impl::step_sequence_of(Frame* frame,
                                                         BitReader& r) {
    const Type* type = frame->type;
    if (!type || !type->element) {
        set_error(ErrorCode::InvalidSchema, frame->start_bit, frame->path,
                  "SEQUENCE OF has no element type");
        return StepResult::Failed;
    }
    constexpr uint64_t kMaxElements = 1ull << 24;

    if (frame->stage == 0) {
        frame->result.kind = TypeKind::SequenceOf;
        frame->flag = false;
        if (type->size_extensible) {
            frame->stage = 1;
        } else {
            frame->stage = 2;
        }
    }
    if (frame->stage == 1) {
        bool extension = false;
        if (!r.read_bit(&extension)) return StepResult::NeedMore;
        frame->flag = extension;
        frame->stage = 2;
    }

    if (frame->stage == 2) {
        if (!frame->flag && type->fixed_size) {
            frame->total_units = type->size_lower;
            frame->units_remaining = type->size_lower;
            frame->length_final = true;
            if (frame->total_units > kMaxElements) {
                set_error(ErrorCode::ResourceLimit, frame->start_bit,
                          frame->path, "too many SEQUENCE OF elements");
                return StepResult::Failed;
            }
            frame->stage = 4;
            frame->index = 0;
        } else if (!frame->flag && type->has_size_upper &&
                   type->size_upper < 65536) {
            const uint64_t lb = type->has_size_lower ? type->size_lower : 0;
            const uint64_t ub = type->size_upper;
            if (ub < lb) {
                set_error(ErrorCode::InvalidSchema, frame->start_bit,
                          frame->path, "invalid COUNT constraint");
                return StepResult::Failed;
            }
            prepare_number(frame, lb, ub - lb + 1, r.pos);
            frame->number_ready = true;
            frame->stage = 3;
        } else {
            frame->length_start_bit = r.pos;
            frame->stage = 5;
        }
    }

    if (frame->stage == 3) {
        uint64_t count = 0;
        ReadResult rr = read_constrained_number(frame, &count);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        if (count > kMaxElements) {
            set_error(ErrorCode::ResourceLimit, frame->number_start_bit,
                      frame->path, "too many SEQUENCE OF elements");
            return StepResult::Failed;
        }
        frame->total_units = count;
        frame->units_remaining = count;
        frame->length_final = true;
        frame->stage = 4;
        frame->index = 0;
    }

    if (frame->stage == 5) {
        LengthResult len{};
        ReadResult rr = read_length_chunk(frame, &len);
        if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
        if (rr == ReadResult::Failed) return StepResult::Failed;
        uint64_t next_total = 0;
        if (add_overflow(frame->total_units, len.units, &next_total) ||
            next_total > kMaxElements) {
            set_error(ErrorCode::ResourceLimit, frame->length_start_bit,
                      frame->path, "too many SEQUENCE OF elements");
            return StepResult::Failed;
        }
        frame->total_units = next_total;
        frame->units_remaining = len.units;
        frame->length_final = len.final;
        frame->stage = 4;
    }

    if (frame->stage == 4) {
        if (frame->units_remaining > 0) {
            const uint64_t element_index = frame->result.elements.size();
            const std::string path = element_path(frame->path, element_index);
            frame->stage = 40;
            if (!create_frame_for_type(
                    type->element.get(), type->element->name, path,
                    ChildRole::Element, frame->depth + 1, nullptr, 0)) {
                return StepResult::Failed;
            }
            return StepResult::Progress;
        }
        if (!frame->length_final) {
            frame->stage = 5;
            return StepResult::Progress;
        }
        frame->result.value_bits.start = frame->start_bit;
        frame->result.value_bits.end = r.pos;
        return StepResult::Done;
    }
    return StepResult::Progress;
}

namespace {

uint64_t map_open_bit(const Frame& frame, uint64_t local_bit) {
    if (frame.segments.empty()) return frame.content_start_bit + local_bit;
    const uint64_t byte = local_bit >> 3;
    const uint64_t offset = local_bit & 7u;
    for (const OpenSegment& seg : frame.segments) {
        if (byte < seg.logical_start_byte + seg.bytes) {
            return seg.stream_start_bit +
                   (byte - seg.logical_start_byte) * 8u + offset;
        }
    }
    const OpenSegment& last = frame.segments.back();
    return last.stream_start_bit + last.bytes * 8u;
}

void remap_value(const Frame& frame, Value* value) {
    if (!value) return;
    value->encoded_bits.start = map_open_bit(frame, value->encoded_bits.start);
    value->encoded_bits.end = map_open_bit(frame, value->encoded_bits.end);
    value->value_bits.start = map_open_bit(frame, value->value_bits.start);
    value->value_bits.end = map_open_bit(frame, value->value_bits.end);
    for (Field& field : value->fields) remap_value(frame, &field.value);
    for (Value& element : value->elements) remap_value(frame, &element);
    if (value->selected) {
        auto copy = std::make_shared<Value>(*value->selected);
        remap_value(frame, copy.get());
        value->selected = copy;
    }
}

void remap_event(const Frame& frame, Event* event) {
    event->encoded_bits.start = map_open_bit(frame, event->encoded_bits.start);
    event->encoded_bits.end = map_open_bit(frame, event->encoded_bits.end);
    event->value_bits.start = map_open_bit(frame, event->value_bits.start);
    event->value_bits.end = map_open_bit(frame, event->value_bits.end);
    remap_value(frame, &event->value);
}

}  // namespace

Decoder::Impl::StepResult Decoder::Impl::step_open_type(Frame* frame,
                                                      BitReader& r) {
    const Type* type = frame->type;
    if (frame->stage == 0) {
        frame->result.kind = TypeKind::OpenType;
        frame->raw.clear();
        frame->segments.clear();
        frame->total_units = 0;
        frame->units_remaining = 0;
        frame->length_started = false;
        frame->length_final = false;
        frame->length_start_bit = r.pos;
        frame->stage = 1;
    }
    if (frame->stage == 1) {
        for (;;) {
            if (frame->units_remaining == 0) {
                if (frame->length_final) break;
                LengthResult len{};
                ReadResult rr = read_length_chunk(frame, &len);
                if (rr == ReadResult::NeedMore) return StepResult::NeedMore;
                if (rr == ReadResult::Failed) return StepResult::Failed;
                if (!check_total(frame, len.units, 8))
                    return StepResult::Failed;
                frame->units_remaining = len.units;
                frame->length_final = len.final;
                if (len.units > 0) {
                    OpenSegment seg;
                    seg.logical_start_byte = frame->raw.size();
                    seg.stream_start_bit = r.pos;
                    seg.bytes = len.units;
                    frame->segments.push_back(seg);
                }
            }
            if (frame->units_remaining > 0) {
                const size_t taken = r.read_bytes_partial(
                    static_cast<size_t>(frame->units_remaining), &frame->raw);
                if (taken == 0) return StepResult::NeedMore;
                frame->units_remaining -= taken;
                if (!add_message_bytes(frame, taken)) return StepResult::Failed;
                if (frame->units_remaining > 0) return StepResult::NeedMore;
            }
            if (!frame->length_final) continue;
            break;
        }
    }

    if (frame->stage == 1) {
        auto raw_value = std::make_shared<OctetStringValue>();
        raw_value->data = std::move(frame->raw);
        frame->result.open_type = raw_value;
        frame->result.value_bits.start = frame->segments.empty()
                                             ? r.pos
                                             : frame->segments.front().stream_start_bit;
        frame->result.value_bits.end = frame->segments.empty()
                                          ? r.pos
                                          : (frame->segments.back().stream_start_bit +
                                             frame->segments.back().bytes * 8u);
        frame->content_start_bit = frame->result.value_bits.start;
        frame->stage = 2;
    }

    if (frame->stage == 2) {
        if (frame->known_extension) {
            StepResult rr = decode_known_open_type(frame);
            if (rr == StepResult::Failed) return rr;
            if (rr == StepResult::NeedMore) return rr;
            frame->suppress_value_event = true;
            return StepResult::Done;
        }
        const bool extension =
            frame->role == ChildRole::ExtensionAddition ||
            frame->role == ChildRole::ExtensionAlternative;
        if (extension) {
            Event unknown;
            unknown.kind = EventKind::UnknownExtension;
            unknown.path = frame->path;
            unknown.name = frame->name;
            unknown.index = frame->extension_index;
            unknown.depth = frame->depth;
            unknown.extension = true;
            unknown.known = false;
            unknown.encoded_bits.start = frame->start_bit;
            unknown.encoded_bits.end = r.pos;
            unknown.value_bits = frame->result.value_bits;
            unknown.value = frame->result;
            emit(unknown);

            Event end;
            end.kind = EventKind::ExtensionEnd;
            end.path = frame->path;
            end.name = frame->name;
            end.index = frame->extension_index;
            end.depth = frame->depth;
            end.extension = true;
            end.known = false;
            end.encoded_bits = unknown.encoded_bits;
            end.value_bits = unknown.value_bits;
            end.value = frame->result;
            emit(end);
            frame->suppress_value_event = true;
        }
        (void)type;
        return StepResult::Done;
    }
    return StepResult::Progress;
}

Decoder::Impl::StepResult Decoder::Impl::decode_known_open_type(Frame* frame) {
    if (!frame->type) {
        set_error(ErrorCode::InvalidOpenType, frame->start_bit, frame->path,
                  "known extension has no type");
        return StepResult::Failed;
    }
    if (frame->type->kind == TypeKind::Null) {
        const bool empty =
            !frame->result.open_type || frame->result.open_type->data.empty();
        if (!empty) {
            set_error(ErrorCode::TrailingData, frame->start_bit, frame->path,
                      "open type for NULL contains data");
            return StepResult::Failed;
        }
        frame->result.kind = TypeKind::Null;
        Event end;
        end.kind = EventKind::ExtensionEnd;
        end.path = frame->path;
        end.name = frame->name;
        end.index = frame->extension_index;
        end.depth = frame->depth;
        end.extension = true;
        end.known = true;
        end.encoded_bits.start = frame->start_bit;
        end.encoded_bits.end = reader.pos;
        end.value_bits.start = frame->content_start_bit;
        end.value_bits.end = frame->content_start_bit;
        emit(end);
        return StepResult::Done;
    }
    const std::vector<uint8_t>* raw_ptr =
        frame->result.open_type ? &frame->result.open_type->data : nullptr;
    if (!raw_ptr || raw_ptr->empty()) {
        set_error(ErrorCode::InvalidOpenType, frame->start_bit, frame->path,
                  "open type content is empty");
        return StepResult::Failed;
    }
    const std::vector<uint8_t>& raw = *raw_ptr;

    const uint32_t remaining_depth =
        options.max_depth > frame->depth ? options.max_depth - frame->depth : 0;
    if (remaining_depth == 0) {
        set_error(ErrorCode::MaxNestingDepthExceeded, frame->start_bit,
                  frame->path, "maximum PER nesting depth exceeded");
        return StepResult::Failed;
    }

    DecoderOptions child_options = options;
    child_options.single_message = true;
    child_options.max_depth = remaining_depth;

    EventSink child_sink;
    if (sink) {
        child_sink = [this, frame](const Event& child_event) {
            if (child_event.kind == EventKind::MessageBegin ||
                child_event.kind == EventKind::MessageEnd) {
                return;
            }
            Event mapped = child_event;
            if (mapped.path.empty()) {
                mapped.path = frame->path;
            } else {
                mapped.path = frame->path + "." + mapped.path;
            }
            remap_event(*frame, &mapped);
            emit(mapped);
        };
    }

    TypePtr nested_root(frame->type, [](const Type*) {});
    Decoder nested(std::move(nested_root), child_sink, child_options);
    nested.feed(raw.data(), raw.size());
    Status st = nested.finish();
    if (st == Status::Error || nested.failed()) {
        const DecodeError& inner = nested.error();
        const uint64_t mapped = map_open_bit(*frame, inner.bit_offset);
        std::string path = frame->path;
        if (!inner.path.empty()) path = child_path(path, inner.path);
        set_error(inner.code, mapped, path, inner.message);
        return StepResult::Failed;
    }
    const Value* decoded = nested.last_message();
    if (!decoded) {
        set_error(ErrorCode::InvalidOpenType, frame->start_bit, frame->path,
                  "open type did not contain one complete value");
        return StepResult::Failed;
    }

    frame->result = *decoded;
    remap_value(*frame, &frame->result);

    Event end;
    end.kind = EventKind::ExtensionEnd;
    end.path = frame->path;
    end.name = frame->name;
    end.index = frame->extension_index;
    end.depth = frame->depth;
    end.extension = true;
    end.known = true;
    end.encoded_bits.start = frame->start_bit;
    end.encoded_bits.end = reader.pos;
    end.value_bits = frame->result.value_bits;
    end.value = frame->result;
    emit(end);
    return StepResult::Done;
}

// ===========================================================================
// Public Decoder
// ===========================================================================

Decoder::Decoder(TypePtr root, DecoderOptions options)
    : impl_(std::make_unique<Impl>(std::move(root), std::move(options),
                                   EventSink())) {}

Decoder::Decoder(TypePtr root, EventSink sink, DecoderOptions options)
    : impl_(std::make_unique<Impl>(std::move(root), std::move(options),
                                   std::move(sink))) {}

Decoder::~Decoder() = default;
Decoder::Decoder(Decoder&&) noexcept = default;
Decoder& Decoder::operator=(Decoder&&) noexcept = default;

void Decoder::set_sink(EventSink sink) { impl_->sink = std::move(sink); }

FeedResult Decoder::feed(const void* data, size_t size) {
    FeedResult result;
    result.completed_messages = impl_->messages_completed;
    if (impl_->failed_flag) {
        result.status = Status::Error;
        return result;
    }
    if (impl_->single_done) {
        result.status = Status::Finished;
        return result;
    }
    if (size != 0 && data == nullptr) {
        impl_->set_error(ErrorCode::InvalidSchema, impl_->reader.pos,
                         impl_->root ? impl_->root->name : std::string(),
                         "null input pointer with non-zero size");
        result.status = Status::Error;
        return result;
    }

    const size_t quantum =
        std::max<size_t>(1, impl_->options.feed_quantum);
    size_t offset = 0;
    while (offset < size) {
        const size_t take = std::min(quantum, size - offset);
        impl_->reader.append(static_cast<const uint8_t*>(data) + offset, take);
        offset += take;
        Status st = impl_->process();
        if (st == Status::Error) {
            result.status = Status::Error;
            result.accepted_bytes = offset;
            result.completed_messages = impl_->messages_completed;
            return result;
        }
        if (st == Status::Finished) {
            result.status = Status::Finished;
            result.accepted_bytes = offset;
            result.completed_messages = impl_->messages_completed;
            return result;
        }
    }
    if (impl_->message_active && impl_->reader.available_bits() == 0 &&
        !impl_->stack.empty()) {
        result.status = Status::NeedMoreData;
    } else {
        result.status = Status::Ok;
    }
    result.accepted_bytes = size;
    result.completed_messages = impl_->messages_completed;
    return result;
}

FeedResult Decoder::feed(const std::vector<uint8_t>& data) {
    return feed(data.data(), data.size());
}

FeedResult Decoder::feed(const std::string& data) {
    return feed(data.data(), data.size());
}

Status Decoder::feed_byte(uint8_t byte) {
    FeedResult result = feed(&byte, 1);
    return result.status;
}

Status Decoder::finish() {
    if (impl_->failed_flag) return Status::Error;
    if (impl_->single_done) return Status::Finished;
    Status st = impl_->process();
    if (st == Status::Error) return Status::Error;
    if (st == Status::Finished) return Status::Finished;
    if (impl_->stack.empty() && impl_->reader.available_bits() == 0 &&
        !impl_->message_active) {
        impl_->finished = true;
        return Status::Ok;
    }

    ErrorCode code = ErrorCode::UnexpectedEndOfStream;
    const Frame* top = impl_->stack.empty() ? nullptr : &impl_->stack.back();
    std::string path = top ? top->path : (impl_->root ? impl_->root->name
                                                     : std::string());
    if (top) {
        if (top->kind == FrameKind::Sequence && top->stage == 5)
            code = ErrorCode::TruncatedExtensionBitmap;
        else if (top->kind == FrameKind::Sequence && top->stage == 2)
            code = ErrorCode::TruncatedPresenceBitmap;
    }
    impl_->set_error(code, impl_->reader.pos, path,
                     "input ended before a complete PER value was decoded");
    return Status::Error;
}

bool Decoder::failed() const { return impl_->failed_flag; }
const DecodeError& Decoder::error() const { return impl_->error; }
uint64_t Decoder::bits_consumed() const { return impl_->reader.pos; }
uint64_t Decoder::messages_completed() const {
    return impl_->messages_completed;
}
const Value* Decoder::last_message() const {
    return impl_->last_message ? impl_->last_message.get() : nullptr;
}

void Decoder::reset() {
    TypePtr root = impl_->root;
    DecoderOptions options = impl_->options;
    EventSink sink = impl_->sink;
    impl_ = std::make_unique<Impl>(std::move(root), std::move(options),
                                   std::move(sink));
}

std::optional<Value> decode_one(const TypePtr& root, const void* data,
                                size_t size, DecodeError* error,
                                DecoderOptions options) {
    options.single_message = true;
    Decoder decoder(root, options);
    decoder.feed(data, size);
    Status st = decoder.finish();
    if (st == Status::Error || decoder.failed()) {
        if (error) *error = decoder.error();
        return std::nullopt;
    }
    const Value* value = decoder.last_message();
    if (!value) {
        if (error) {
            error->code = ErrorCode::UnexpectedEndOfStream;
            error->bit_offset = 0;
            error->byte_offset = 0;
            error->bit_in_byte = 0;
            error->message = "input did not contain a complete message";
        }
        return std::nullopt;
    }
    return *value;
}

std::vector<Value> decode_all(const TypePtr& root, const void* data,
                              size_t size, DecodeError* error,
                              DecoderOptions options) {
    std::vector<Value> values;
    Decoder decoder(root,
                    [&values](const Event& event) {
                        if (event.kind == EventKind::MessageEnd)
                            values.push_back(event.value);
                    },
                    options);
    decoder.feed(data, size);
    Status st = decoder.finish();
    if (st == Status::Error || decoder.failed()) {
        if (error) *error = decoder.error();
        values.clear();
    }
    return values;
}

}  // namespace aper
