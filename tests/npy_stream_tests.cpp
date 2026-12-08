#include "npy_stream/npy_stream.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using npy_stream::Decoder;
using npy_stream::Error;
using npy_stream::FrameView;
using npy_stream::SliceView;

[[noreturn]] void fail_test(const char* expression, const char* file, int line) {
    std::fprintf(stderr, "check failed: %s at %s:%d\n", expression, file, line);
    std::exit(1);
}

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fail_test(#condition, __FILE__, __LINE__); \
        } \
    } while (false)

struct FrameRecord {
    std::uint64_t frame_index = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t rows = 0;
    std::uint64_t row_bytes = 0;
    std::uint64_t itemsize = 0;
    std::uint32_t ndim = 0;
    std::uint8_t version = 0;
    npy_stream::ByteOrder byte_order = npy_stream::ByteOrder::native;
    char dtype_kind = '\0';
    std::vector<std::uint64_t> shape;
};

struct SliceRecord {
    std::size_t size = 0;
    std::uint64_t row_begin = 0;
    std::uint64_t row_count = 0;
    std::uint64_t byte_offset = 0;
    bool final_slice = false;
    std::vector<std::uint8_t> bytes;

    bool operator==(const SliceRecord& other) const {
        return size == other.size && row_begin == other.row_begin &&
               row_count == other.row_count &&
               byte_offset == other.byte_offset &&
               final_slice == other.final_slice && bytes == other.bytes;
    }
};

struct Result {
    Error error = Error::none;
    std::vector<FrameRecord> frames;
    std::vector<SliceRecord> slices;
    std::vector<std::uint8_t> payload;
    std::uint64_t completed = 0;
    bool finish_ok = true;
};

bool frame_equal(const FrameRecord& a, const FrameRecord& b) {
    return a.frame_index == b.frame_index && a.payload_bytes == b.payload_bytes &&
           a.rows == b.rows && a.row_bytes == b.row_bytes &&
           a.itemsize == b.itemsize && a.ndim == b.ndim &&
           a.version == b.version && a.byte_order == b.byte_order &&
           a.dtype_kind == b.dtype_kind && a.shape == b.shape;
}

bool result_equal(const Result& a, const Result& b) {
    if (a.error != b.error || a.completed != b.completed ||
        a.finish_ok != b.finish_ok || a.frames.size() != b.frames.size() ||
        a.slices.size() != b.slices.size() || a.payload != b.payload) {
        return false;
    }
    for (std::size_t i = 0; i < a.frames.size(); ++i) {
        if (!frame_equal(a.frames[i], b.frames[i])) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.slices.size(); ++i) {
        if (!(a.slices[i] == b.slices[i])) {
            return false;
        }
    }
    return true;
}

bool on_frame_begin(void* context, const FrameView& frame) noexcept {
    auto* result = static_cast<Result*>(context);
    FrameRecord record;
    record.frame_index = frame.frame_index;
    record.payload_bytes = frame.payload_bytes;
    record.rows = frame.rows;
    record.row_bytes = frame.row_bytes;
    record.itemsize = frame.itemsize;
    record.ndim = frame.ndim;
    record.version = frame.version;
    record.byte_order = frame.byte_order;
    record.dtype_kind = frame.dtype_kind;
    const auto shape = frame.shape();
    record.shape.assign(shape.begin(), shape.end());
    result->frames.push_back(std::move(record));
    return true;
}

bool on_slice(void* context, const FrameView&, const SliceView& slice) noexcept {
    auto* result = static_cast<Result*>(context);
    SliceRecord record;
    record.size = slice.size;
    record.row_begin = slice.row_begin;
    record.row_count = slice.row_count;
    record.byte_offset = slice.byte_offset;
    record.final_slice = slice.final_slice;
    record.bytes.assign(slice.data, slice.data + slice.size);
    result->slices.push_back(std::move(record));
    result->payload.insert(result->payload.end(), slice.data,
                           slice.data + slice.size);
    return true;
}

bool on_frame_end(void* context, const FrameView&) noexcept {
    auto* result = static_cast<Result*>(context);
    ++result->completed;
    return true;
}

Result decode(const std::vector<std::uint8_t>& bytes,
              std::uint64_t rows_per_slice, bool byte_at_a_time) {
    Result result;
    npy_stream::Callbacks callbacks;
    callbacks.context = &result;
    callbacks.on_frame_begin = on_frame_begin;
    callbacks.on_slice = on_slice;
    callbacks.on_frame_end = on_frame_end;

    Decoder decoder(callbacks, rows_per_slice);
    if (byte_at_a_time) {
        for (std::uint8_t byte : bytes) {
            decoder.feed(&byte, 1);
        }
    } else {
        decoder.feed(bytes);
    }
    result.finish_ok = decoder.finish();
    result.error = decoder.error();
    return result;
}

Result decode_chunks(const std::vector<std::uint8_t>& bytes,
                     std::uint64_t rows_per_slice, std::size_t chunk_size) {
    Result result;
    npy_stream::Callbacks callbacks;
    callbacks.context = &result;
    callbacks.on_frame_begin = on_frame_begin;
    callbacks.on_slice = on_slice;
    callbacks.on_frame_end = on_frame_end;

    Decoder decoder(callbacks, rows_per_slice);
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk_size) {
        const std::size_t size =
            bytes.size() - offset < chunk_size ? bytes.size() - offset
                                               : chunk_size;
        decoder.feed(bytes.data() + offset, size);
    }
    result.finish_ok = decoder.finish();
    result.error = decoder.error();
    return result;
}

struct FrameSpec {
    int version = 2;
    std::string dtype = "<f8";
    bool fortran_order = false;
    std::vector<std::uint64_t> shape;
    std::vector<std::uint8_t> payload;
    char quote = '\'';
    bool trailing_dict_comma = true;
    bool padded = true;
    std::string shape_literal;
    std::int64_t header_length_delta = 0;
};

std::string quoted(const std::string& text, char quote) {
    return std::string(1, quote) + text + std::string(1, quote);
}

std::string shape_literal_for(const std::vector<std::uint64_t>& shape,
                              char quote) {
    (void)quote;
    if (shape.empty()) {
        return "()";
    }
    std::string text = "(";
    for (std::size_t i = 0; i < shape.size(); ++i) {
        if (i != 0) {
            text += ", ";
        }
        text += std::to_string(shape[i]);
    }
    if (shape.size() == 1) {
        text += ",";
    }
    text += ")";
    return text;
}

std::vector<std::uint8_t> make_frame(const FrameSpec& spec) {
    const char q = spec.quote;
    std::string dict = "{";
    dict += quoted("descr", q);
    dict += ": ";
    dict += quoted(spec.dtype, q);
    dict += ", ";
    dict += quoted("fortran_order", q);
    dict += ": ";
    dict += spec.fortran_order ? "True" : "False";
    dict += ", ";
    dict += quoted("shape", q);
    dict += ": ";
    dict += spec.shape_literal.empty()
                ? shape_literal_for(spec.shape, q)
                : spec.shape_literal;
    if (spec.trailing_dict_comma) {
        dict += ",";
    }
    dict += " }";

    std::size_t header_size = dict.size() + 1;
    if (spec.padded) {
        const std::size_t target = ((header_size + 15) / 16) * 16;
        header_size = target;
    }
    std::string header = dict;
    header.append(header_size - dict.size() - 1, ' ');
    header.push_back('\n');

    std::vector<std::uint8_t> bytes;
    bytes.reserve(6 + 1 + 4 + header.size() + spec.payload.size());
    bytes.push_back(0x93);
    bytes.push_back('N');
    bytes.push_back('U');
    bytes.push_back('M');
    bytes.push_back('P');
    bytes.push_back('Y');
    bytes.push_back(static_cast<std::uint8_t>(spec.version));

    std::uint64_t declared_length =
        static_cast<std::uint64_t>(header.size());
    if (spec.header_length_delta >= 0) {
        declared_length +=
            static_cast<std::uint64_t>(spec.header_length_delta);
    } else {
        const std::uint64_t decrease =
            static_cast<std::uint64_t>(-spec.header_length_delta);
        CHECK(decrease < declared_length);
        declared_length -= decrease;
    }

    const std::uint8_t length_bytes =
        spec.version == 1 ? 2 : 4;
    for (std::uint8_t i = 0; i < length_bytes; ++i) {
        bytes.push_back(
            static_cast<std::uint8_t>((declared_length >> (8 * i)) & 0xffu));
    }
    bytes.insert(bytes.end(), header.begin(), header.end());
    bytes.insert(bytes.end(), spec.payload.begin(), spec.payload.end());
    return bytes;
}

std::vector<std::uint8_t> make_payload(std::size_t size, std::uint8_t salt = 0) {
    std::vector<std::uint8_t> payload(size);
    for (std::size_t i = 0; i < size; ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 37u + salt) & 0xffu);
    }
    return payload;
}

void check_equivalent(const std::vector<std::uint8_t>& bytes,
                      std::uint64_t rows_per_slice = 1) {
    Result whole = decode(bytes, rows_per_slice, false);
    Result split = decode(bytes, rows_per_slice, true);
    CHECK(result_equal(whole, split));
    for (std::size_t chunk : {std::size_t{2}, std::size_t{3}, std::size_t{5},
                              std::size_t{7}, std::size_t{13},
                              std::size_t{31}, std::size_t{257},
                              std::size_t{4097}}) {
        Result chunked = decode_chunks(bytes, rows_per_slice, chunk);
        CHECK(result_equal(whole, chunked));
    }
}

FrameSpec basic_spec(int version, std::vector<std::uint64_t> shape,
                     std::size_t payload_bytes, std::string dtype = "<f8") {
    FrameSpec spec;
    spec.version = version;
    spec.dtype = std::move(dtype);
    spec.shape = std::move(shape);
    spec.payload = make_payload(payload_bytes, static_cast<std::uint8_t>(version));
    return spec;
}

void test_v1_equivalence() {
    FrameSpec spec = basic_spec(1, {2, 3}, 48);
    spec.padded = false;
    const auto bytes = make_frame(spec);
    check_equivalent(bytes, 1);
    Result result = decode(bytes, 1, false);
    CHECK(result.error == Error::none);
    CHECK(result.completed == 1);
    CHECK(result.frames.size() == 1);
    CHECK(result.frames[0].version == 1);
    CHECK(result.frames[0].shape == std::vector<std::uint64_t>({2, 3}));
    CHECK(result.frames[0].rows == 2);
    CHECK(result.frames[0].row_bytes == 24);
    CHECK(result.slices.size() == 2);
    CHECK(result.slices[0].size == 24 && result.slices[0].row_begin == 0);
    CHECK(result.slices[1].size == 24 && result.slices[1].row_begin == 1);
    CHECK(result.slices[1].final_slice);
}

void test_v2_v3_concatenation() {
    FrameSpec first = basic_spec(2, {4}, 16, "<f4");
    first.quote = '"';
    FrameSpec second = basic_spec(3, {}, 4, ">i4");
    second.trailing_dict_comma = false;
    FrameSpec third = basic_spec(3, {2, 2}, 4, "|u1");
    third.shape_literal = "(2, 2, )";

    std::vector<std::uint8_t> bytes;
    for (const FrameSpec* spec : {&first, &second, &third}) {
        const auto frame = make_frame(*spec);
        bytes.insert(bytes.end(), frame.begin(), frame.end());
    }

    check_equivalent(bytes, 1);
    Result result = decode(bytes, 1, false);
    CHECK(result.error == Error::none);
    CHECK(result.completed == 3);
    CHECK(result.frames.size() == 3);
    CHECK(result.frames[0].version == 2);
    CHECK(result.frames[1].version == 3);
    CHECK(result.frames[1].ndim == 0);
    CHECK(result.frames[1].payload_bytes == 4);
    CHECK(result.frames[2].shape == std::vector<std::uint64_t>({2, 2}));
    CHECK(result.slices.size() == 4 + 1 + 2);
}

void test_padding_tuple_and_commas() {
    FrameSpec spec = basic_spec(2, {5}, 40);
    spec.quote = '"';
    spec.padded = true;
    spec.trailing_dict_comma = true;
    const auto bytes = make_frame(spec);
    check_equivalent(bytes, 2);
    Result result = decode(bytes, 2, false);
    CHECK(result.error == Error::none);
    CHECK(result.slices.size() == 3);
    CHECK(result.slices[0].size == 16 && result.slices[0].row_count == 2);
    CHECK(result.slices[1].size == 16 && result.slices[1].row_count == 2);
    CHECK(result.slices[2].size == 8 && result.slices[2].row_count == 1);
    CHECK(result.slices[2].final_slice);
}

void test_multi_element_shape_trailing_comma() {
    FrameSpec spec = basic_spec(2, {2, 3}, 48);
    spec.shape_literal = "( 2 , 3 , )";
    const auto bytes = make_frame(spec);
    check_equivalent(bytes, 2);
    Result result = decode(bytes, 2, false);
    CHECK(result.error == Error::none);
    CHECK(result.frames[0].shape == std::vector<std::uint64_t>({2, 3}));
}

void test_exact_32k_slice() {
    FrameSpec spec = basic_spec(2, {3, 2048}, 3 * 2048 * 8);
    const auto bytes = make_frame(spec);
    check_equivalent(bytes, 2);
    Result result = decode(bytes, 2, false);
    CHECK(result.error == Error::none);
    CHECK(result.slices.size() == 2);
    CHECK(result.slices[0].size == 32768);
    CHECK(result.slices[0].row_count == 2);
    CHECK(result.slices[1].size == 16384);
    CHECK(result.slices[1].final_slice);
}

void test_zero_payload() {
    FrameSpec spec = basic_spec(2, {0, 3}, 0);
    const auto bytes = make_frame(spec);
    check_equivalent(bytes, 1);
    Result result = decode(bytes, 1, false);
    CHECK(result.error == Error::none);
    CHECK(result.completed == 1);
    CHECK(result.slices.empty());
    CHECK(result.frames[0].payload_bytes == 0);
    CHECK(result.frames[0].rows == 0);
}

void test_dtype_matrix() {
    struct Case {
        const char* dtype;
        std::size_t payload_bytes;
        npy_stream::ByteOrder order;
        char kind;
        std::uint64_t itemsize;
    };
    const Case cases[] = {
        {"<f4", 8, npy_stream::ByteOrder::little, 'f', 4},
        {">i4", 8, npy_stream::ByteOrder::big, 'i', 4},
        {"|u1", 2, npy_stream::ByteOrder::not_applicable, 'u', 1},
        {"=f8", 16, npy_stream::ByteOrder::native, 'f', 8},
        {"<U4", 32, npy_stream::ByteOrder::little, 'U', 16},
        {"|S5", 10, npy_stream::ByteOrder::not_applicable, 'S', 5},
        {"<M8[ns]", 16, npy_stream::ByteOrder::little, 'M', 8},
    };

    const std::vector<std::uint64_t> shape = {2};
    for (const Case& item : cases) {
        FrameSpec spec = basic_spec(2, shape, item.payload_bytes, item.dtype);
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::none);
        CHECK(result.frames.size() == 1);
        CHECK(result.frames[0].byte_order == item.order);
        CHECK(result.frames[0].dtype_kind == item.kind);
        CHECK(result.frames[0].itemsize == item.itemsize);
        CHECK(result.slices.size() == 2);
    }
}

void test_error_equivalence() {
    {
        FrameSpec spec = basic_spec(2, {2, 2}, 4);
        spec.fortran_order = true;
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::fortran_order_unsupported);
        CHECK(result.slices.empty());
    }
    {
        FrameSpec spec = basic_spec(2, {9223372036854775807ull, 3}, 48);
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::shape_overflow);
        CHECK(result.slices.empty());
    }
    {
        FrameSpec spec = basic_spec(2, {2}, 16);
        spec.dtype = "<f16";
        spec.shape = {UINT64_MAX, 2};
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::shape_overflow);
    }
    {
        FrameSpec spec = basic_spec(2, {3}, 8);
        spec.shape_literal = "(3)";
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::header_syntax);
        CHECK(result.slices.empty());
    }
    {
        FrameSpec spec = basic_spec(2, {1}, 8);
        spec.dtype = "<q8";
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::unsupported_dtype);
        CHECK(result.slices.empty());
    }
    {
        FrameSpec spec = basic_spec(2, {1}, 8);
        spec.version = 4;
        std::vector<std::uint8_t> bytes;
        bytes = {0x93, 'N', 'U', 'M', 'P', 'Y', 4, 0, 0, 0, 0};
        const auto frame = make_frame(spec);
        bytes.insert(bytes.end(), frame.begin() + 7, frame.end());
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::unsupported_version);
        CHECK(result.slices.empty());
    }
    {
        FrameSpec spec = basic_spec(2, {1, 2}, 16);
        spec.header_length_delta = 1;
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::header_length_mismatch);
        CHECK(result.slices.empty());
    }
    {
        FrameSpec spec = basic_spec(2, {1, 2}, 16);
        spec.header_length_delta = -1;
        const auto bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::header_length_mismatch);
        CHECK(result.slices.empty());
    }
    {
        std::vector<std::uint8_t> bytes = {0x00, 'N', 'U', 'M', 'P', 'Y'};
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::bad_magic);
    }
    {
        FrameSpec spec = basic_spec(2, {1}, 8);
        std::vector<std::uint8_t> bytes = make_frame(spec);
        check_equivalent(bytes, 1);
        Result result = decode(bytes, 1, false);
        CHECK(result.error == Error::none);
        CHECK(result.slices.size() == 1);
    }
}

void test_concatenated_then_error() {
    FrameSpec valid = basic_spec(2, {2}, 16);
    FrameSpec invalid = basic_spec(3, {2}, 16);
    invalid.fortran_order = true;
    std::vector<std::uint8_t> bytes = make_frame(valid);
    const auto bad = make_frame(invalid);
    bytes.insert(bytes.end(), bad.begin(), bad.end());

    check_equivalent(bytes, 1);
    Result result = decode(bytes, 1, false);
    CHECK(result.error == Error::fortran_order_unsupported);
    CHECK(result.completed == 1);
    CHECK(result.frames.size() == 1);
    CHECK(result.slices.size() == 2);
}

void test_sink_abort() {
    FrameSpec spec = basic_spec(2, {4}, 32);
    const auto bytes = make_frame(spec);
    struct AbortContext {
        int calls = 0;
    } context;
    npy_stream::Callbacks callbacks;
    callbacks.context = &context;
    callbacks.on_slice = [](void* raw, const FrameView&,
                            const SliceView&) noexcept -> bool {
        auto* abort_context = static_cast<AbortContext*>(raw);
        ++abort_context->calls;
        return false;
    };
    Decoder decoder(callbacks, 1);
    CHECK(!decoder.feed(bytes));
    CHECK(decoder.error() == Error::sink_aborted);
    CHECK(context.calls == 1);
}

void test_slice_limit_before_payload() {
    FrameSpec spec = basic_spec(2, {4, 4097}, 4 * 4097 * 8);
    const auto bytes = make_frame(spec);
    check_equivalent(bytes, 1);
    Result result = decode(bytes, 1, false);
    CHECK(result.error == Error::slice_size_unsupported);
    CHECK(result.frames.empty());
    CHECK(result.slices.empty());

    Result host_staged;
    npy_stream::Callbacks callbacks;
    callbacks.context = &host_staged;
    callbacks.on_frame_begin = on_frame_begin;
    callbacks.on_slice = on_slice;
    callbacks.on_frame_end = on_frame_end;
    Decoder decoder(callbacks, 1);
    std::vector<std::uint8_t> storage(4097 * 8);
    CHECK(decoder.set_slice_storage(storage.data(), storage.size()));
    for (std::uint8_t byte : bytes) {
        decoder.feed(&byte, 1);
    }
    CHECK(decoder.finish());
    host_staged.error = decoder.error();
    CHECK(host_staged.error == Error::none);
    CHECK(host_staged.completed == 1);
    CHECK(host_staged.slices.size() == 4);
    CHECK(host_staged.slices[0].size == storage.size());
    CHECK(host_staged.payload.size() == spec.payload.size());
}

void test_truncated_finish() {
    FrameSpec spec = basic_spec(2, {2, 2}, 32);
    auto bytes = make_frame(spec);
    bytes.resize(bytes.size() - 2);
    Result result = decode(bytes, 1, false);
    CHECK(result.error == Error::incomplete_stream);
    CHECK(!result.finish_ok);
    CHECK(result.slices.size() == 1);
}

}  // namespace

int main() {
    test_v1_equivalence();
    test_v2_v3_concatenation();
    test_padding_tuple_and_commas();
    test_multi_element_shape_trailing_comma();
    test_exact_32k_slice();
    test_zero_payload();
    test_dtype_matrix();
    test_error_equivalence();
    test_concatenated_then_error();
    test_sink_abort();
    test_slice_limit_before_payload();
    test_truncated_finish();
    std::puts("npy_stream_tests: all checks passed");
    return 0;
}
