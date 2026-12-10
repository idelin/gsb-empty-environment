#include "wasm_stream/wasm_stream_parser.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using wasm_stream::ErrorCode;
using wasm_stream::Event;
using wasm_stream::EventKind;
using wasm_stream::ParseError;
using wasm_stream::ParseTrace;
using wasm_stream::WasmStreamParser;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, std::string_view message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK FAILED: " << message << '\n';
    }
}

struct Trace {
    std::vector<Event> events;
    std::optional<ParseError> error;

    bool operator==(const Trace& other) const {
        return events == other.events && error == other.error;
    }
};

Trace run_fixed_chunks(const std::vector<std::uint8_t>& data, std::size_t chunk_size) {
    WasmStreamParser parser;
    Trace trace;
    if (chunk_size == 0) chunk_size = 1;

    for (std::size_t begin = 0; begin < data.size(); begin += chunk_size) {
        const std::size_t length = std::min(chunk_size, data.size() - begin);
        auto result = parser.feed(data.data() + begin, length);
        trace.events.insert(trace.events.end(),
                            std::make_move_iterator(result.events.begin()),
                            std::make_move_iterator(result.events.end()));
        if (result.error.has_value()) {
            trace.error = result.error;
            return trace;
        }
    }

    auto finished = parser.finish();
    trace.events.insert(trace.events.end(),
                        std::make_move_iterator(finished.events.begin()),
                        std::make_move_iterator(finished.events.end()));
    trace.error = finished.error;
    return trace;
}

Trace run_variable_chunks(const std::vector<std::uint8_t>& data,
                          const std::vector<std::size_t>& sizes) {
    WasmStreamParser parser;
    Trace trace;
    std::size_t begin = 0;
    for (std::size_t size : sizes) {
        size = std::min(size, data.size() - begin);
        if (size == 0) break;
        auto result = parser.feed(data.data() + begin, size);
        begin += size;
        trace.events.insert(trace.events.end(),
                            std::make_move_iterator(result.events.begin()),
                            std::make_move_iterator(result.events.end()));
        if (result.error.has_value()) {
            trace.error = result.error;
            return trace;
        }
    }
    if (begin < data.size()) {
        auto result = parser.feed(data.data() + begin, data.size() - begin);
        trace.events.insert(trace.events.end(),
                            std::make_move_iterator(result.events.begin()),
                            std::make_move_iterator(result.events.end()));
        if (result.error.has_value()) {
            trace.error = result.error;
            return trace;
        }
    }
    auto finished = parser.finish();
    trace.events.insert(trace.events.end(),
                        std::make_move_iterator(finished.events.begin()),
                        std::make_move_iterator(finished.events.end()));
    trace.error = finished.error;
    return trace;
}

const char* event_kind_name(EventKind kind) {
    switch (kind) {
        case EventKind::ModuleHeader: return "ModuleHeader";
        case EventKind::SectionHeader: return "SectionHeader";
        case EventKind::CustomName: return "CustomName";
        case EventKind::SectionCount: return "SectionCount";
        case EventKind::Entry: return "Entry";
        case EventKind::SectionEnd: return "SectionEnd";
        case EventKind::StreamEnd: return "StreamEnd";
    }
    return "Unknown";
}

void print_trace(const Trace& trace) {
    for (const Event& event : trace.events) {
        std::cerr << "  event " << event.sequence << ' ' << event_kind_name(event.kind)
                  << " section=" << static_cast<int>(event.section_id)
                  << " index=" << event.index << " [" << event.offset << ','
                  << event.end_offset << ')';
        if (event.kind == EventKind::SectionHeader || event.kind == EventKind::SectionEnd) {
            std::cerr << " size=" << event.section.declared_size
                      << " payload=[" << event.section.payload_offset << ','
                      << event.section.end_offset << ')';
        }
        if (!event.name.empty()) std::cerr << " name=" << event.name;
        std::cerr << '\n';
    }
    if (trace.error.has_value()) {
        std::cerr << "  error " << wasm_stream::error_code_name(trace.error->code)
                  << " offset=" << trace.error->offset << " end=" << trace.error->end_offset
                  << " message=" << trace.error->message << '\n';
    }
}

void check_split_equivalence(const std::vector<std::uint8_t>& data, std::string_view label) {
    const Trace whole = run_fixed_chunks(data, data.empty() ? 1 : data.size());
    for (std::size_t chunk = 1; chunk <= data.size(); ++chunk) {
        const Trace split = run_fixed_chunks(data, chunk);
        if (!(split == whole)) {
            std::cerr << "Split mismatch for " << label << " chunk=" << chunk
                      << " bytes=" << data.size() << '\n';
            std::cerr << "--- whole ---\n";
            print_trace(whole);
            std::cerr << "--- split ---\n";
            print_trace(split);
            check(false, "all fixed chunk sizes produce identical trace and error offset");
            return;
        }
    }

    std::mt19937 rng(static_cast<std::uint32_t>(data.size() * 2654435761u + label.size()));
    for (int trial = 0; trial < 24; ++trial) {
        std::vector<std::size_t> sizes;
        std::size_t remaining = data.size();
        while (remaining > 0) {
            std::size_t size = 1 + rng() % std::max<std::size_t>(1, std::min<std::size_t>(37, remaining));
            size = std::min(size, remaining);
            sizes.push_back(size);
            remaining -= size;
        }
        const Trace variable = run_variable_chunks(data, sizes);
        if (!(variable == whole)) {
            std::cerr << "Variable split mismatch for " << label << " trial=" << trial << '\n';
            print_trace(whole);
            print_trace(variable);
            check(false, "variable chunk boundaries produce identical trace and error offset");
            return;
        }
    }
    check(true, std::string("split equivalence: ") + std::string(label));
}

struct Builder {
    std::vector<std::uint8_t> bytes;

    explicit Builder(bool include_header = false) {
        if (!include_header) return;
        const std::vector<std::uint8_t> header = {
            0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
        append(header);
    }

    void append(const std::vector<std::uint8_t>& value) {
        bytes.insert(bytes.end(), value.begin(), value.end());
    }

    void u8(std::uint8_t value) { bytes.push_back(value); }

    void uleb(std::uint32_t value) {
        while (true) {
            std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7F);
            value >>= 7;
            if (value != 0) byte |= 0x80;
            u8(byte);
            if (value == 0) break;
        }
    }

    void sleb(std::int32_t value) {
        while (true) {
            std::uint8_t byte = static_cast<std::uint8_t>(
                static_cast<std::uint32_t>(value) & 0x7F);
            value >>= 7;
            if ((value == 0 && (byte & 0x40) == 0) ||
                (value == -1 && (byte & 0x40) != 0)) {
                u8(byte);
                break;
            }
            u8(static_cast<std::uint8_t>(byte | 0x80));
        }
    }

    void name(std::string_view value) {
        uleb(static_cast<std::uint32_t>(value.size()));
        for (char character : value) {
            u8(static_cast<std::uint8_t>(character));
        }
    }

    void section(std::uint8_t id, const std::vector<std::uint8_t>& payload) {
        u8(id);
        uleb(static_cast<std::uint32_t>(payload.size()));
        append(payload);
    }

    [[nodiscard]] std::vector<std::uint8_t> build() const { return bytes; }
};

std::vector<std::uint8_t> make_valid_module() {
    Builder module{true};

    Builder custom_a;
    custom_a.name("custom-a");
    custom_a.append({0xDE, 0xAD, 0xBE, 0xEF});
    module.section(0, custom_a.bytes);

    Builder type;
    type.uleb(3);
    type.u8(0x60);
    type.uleb(2);
    type.u8(0x7F);
    type.u8(0x7E);
    type.uleb(2);
    type.u8(0x7F);
    type.u8(0x7E);

    type.u8(0x60);
    type.uleb(0);
    type.uleb(2);
    type.u8(0x7D);
    type.u8(0x7C);

    type.u8(0x60);
    type.uleb(0);
    type.uleb(0);
    module.section(1, type.bytes);

    Builder custom_b;
    custom_b.name("multi-value-boundary");
    module.section(0, custom_b.bytes);

    Builder imports;
    imports.uleb(4);
    imports.name("env");
    imports.name("mul_i32_i64");
    imports.u8(0);
    imports.uleb(0);

    imports.name("env");
    imports.name("table");
    imports.u8(1);
    imports.u8(0x70);
    imports.u8(1);
    imports.uleb(1);
    imports.uleb(2);

    imports.name("env");
    imports.name("memory");
    imports.u8(2);
    imports.u8(1);
    imports.uleb(1);
    imports.uleb(4);

    imports.name("env");
    imports.name("global");
    imports.u8(3);
    imports.u8(0x7F);
    imports.u8(1);
    module.section(2, imports.bytes);

    Builder functions;
    functions.uleb(2);
    functions.uleb(1);
    functions.uleb(2);
    module.section(3, functions.bytes);

    Builder tables;
    tables.uleb(1);
    tables.u8(0x70);
    tables.u8(0);
    tables.uleb(1);
    module.section(4, tables.bytes);

    Builder memories;
    memories.uleb(1);
    memories.u8(0);
    memories.uleb(1);
    module.section(5, memories.bytes);

    Builder globals;
    globals.uleb(1);
    globals.u8(0x7F);
    globals.u8(1);
    globals.u8(0x41);
    globals.sleb(42);
    globals.u8(0x0B);
    module.section(6, globals.bytes);

    Builder exports;
    exports.uleb(3);
    exports.name("run_mv");
    exports.u8(0);
    exports.uleb(2);
    exports.name("memory");
    exports.u8(2);
    exports.uleb(0);
    exports.name("global");
    exports.u8(3);
    exports.uleb(0);
    module.section(7, exports.bytes);

    Builder start;
    start.uleb(2);
    module.section(8, start.bytes);

    Builder elements;
    elements.uleb(1);
    elements.u8(0x41);
    elements.sleb(0);
    elements.u8(0x0B);
    elements.uleb(2);
    elements.uleb(0);
    elements.uleb(1);
    module.section(9, elements.bytes);

    Builder code;
    code.uleb(2);

    Builder body0;
    body0.uleb(1);
    body0.uleb(1);
    body0.u8(0x7F);
    body0.u8(0x41);
    body0.sleb(1);
    body0.u8(0x0B);
    code.uleb(static_cast<std::uint32_t>(body0.bytes.size()));
    code.append(body0.bytes);

    Builder body1;
    body1.uleb(0);
    body1.u8(0x0B);
    code.uleb(static_cast<std::uint32_t>(body1.bytes.size()));
    code.append(body1.bytes);
    module.section(10, code.bytes);

    Builder data;
    data.uleb(1);
    data.u8(0x41);
    data.sleb(7);
    data.u8(0x0B);
    data.uleb(5);
    data.append({'h', 'e', 'l', 'l', 'o'});
    module.section(11, data.bytes);

    return module.build();
}

std::size_t count_events(const Trace& trace, EventKind kind) {
    return static_cast<std::size_t>(
        std::count_if(trace.events.begin(), trace.events.end(),
                      [kind](const Event& event) { return event.kind == kind; }));
}

void validate_valid_trace(const Trace& trace) {
    check(!trace.error.has_value(), "valid MVP + Multi-Value module parses");
    if (trace.error.has_value()) {
        print_trace(trace);
        return;
    }

    check(count_events(trace, EventKind::ModuleHeader) == 1, "one module header event");
    check(count_events(trace, EventKind::SectionHeader) == 13, "13 section header events");
    check(count_events(trace, EventKind::SectionEnd) == 13, "13 section end events");
    check(count_events(trace, EventKind::CustomName) == 2, "two custom name events");
    check(count_events(trace, EventKind::SectionCount) == 10, "ten vector section count events");
    check(count_events(trace, EventKind::Entry) == 20, "twenty declared entry headers");
    check(count_events(trace, EventKind::StreamEnd) == 1, "one stream end event");
    check(trace.events.back().kind == EventKind::StreamEnd, "stream end is last event");

    std::vector<wasm_stream::SectionInfo> sections;
    for (const Event& event : trace.events) {
        if (event.kind == EventKind::SectionHeader) {
            check(event.section.end_offset ==
                      event.section.payload_offset + event.section.declared_size,
                  "section boundary is payload offset plus declared size");
            sections.push_back(event.section);
        }
        if (event.kind == EventKind::SectionEnd) {
            check(event.offset == event.section.end_offset, "section end offset matches boundary");
        }
        if (event.kind == EventKind::Entry) {
            const auto it = std::find_if(sections.begin(), sections.end(),
                                         [&](const wasm_stream::SectionInfo& section) {
                                             return section.id == event.section_id;
                                         });
            check(it != sections.end(), "entry belongs to a declared section");
            if (it != sections.end()) {
                check(event.entry.start_offset >= it->payload_offset,
                      "entry starts inside section payload");
                check(event.entry.end_offset <= it->end_offset,
                      "entry boundary stays inside section budget");
            }
        }
    }

    for (std::size_t i = 1; i < sections.size(); ++i) {
        check(sections[i].id == 0 || sections[i - 1].id == 0 ||
                  sections[i].id >= sections[i - 1].id,
              "known section ids are non-decreasing");
        check(sections[i].id_offset == sections[i - 1].end_offset ||
                  sections[i - 1].id == 0,
              "section headers are contiguous");
    }

    const Event* multi_value_type = nullptr;
    for (const Event& event : trace.events) {
        if (event.kind == EventKind::Entry && event.section_id == 1 && event.index == 0) {
            multi_value_type = &event;
        }
    }
    check(multi_value_type != nullptr, "first type entry exists");
    if (multi_value_type != nullptr) {
        check(multi_value_type->entry.type.parameters.size() == 2,
              "multi-value type has two parameters");
        check(multi_value_type->entry.type.results.size() == 2,
              "multi-value type has two results");
    }
}

struct MalformedCase {
    std::string name;
    std::vector<std::uint8_t> data;
    ErrorCode expected;
};

std::vector<std::uint8_t> header_bytes() {
    return {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
}

MalformedCase make_case(std::string name, std::vector<std::uint8_t> data, ErrorCode code) {
    return MalformedCase{std::move(name), std::move(data), code};
}

void test_malformed_cases(const std::vector<std::uint8_t>& valid_module) {
    std::vector<MalformedCase> cases;

    cases.push_back(make_case("empty", {}, ErrorCode::TruncatedHeader));
    cases.push_back(make_case("bad_magic", {0x58, 0x58, 0x58, 0x58, 0x01, 0x00, 0x00, 0x00},
                              ErrorCode::InvalidMagic));
    cases.push_back(make_case("bad_version", {0x00, 0x61, 0x73, 0x6d, 0x02, 0x00, 0x00, 0x00},
                              ErrorCode::UnsupportedVersion));
    cases.push_back(make_case("truncated_header", {0x00, 0x61, 0x73},
                              ErrorCode::TruncatedHeader));

    {
        Builder order{true};
        Builder code_zero;
        code_zero.uleb(0);
        order.section(10, code_zero.bytes);
        Builder type_zero;
        type_zero.uleb(0);
        order.section(1, type_zero.bytes);
        cases.push_back(make_case("section_order", order.build(), ErrorCode::SectionOrder));
    }
    {
        Builder duplicate{true};
        Builder type_zero;
        type_zero.uleb(0);
        duplicate.section(1, type_zero.bytes);
        duplicate.section(1, type_zero.bytes);
        cases.push_back(make_case("duplicate_type", duplicate.build(),
                                  ErrorCode::DuplicateSection));
    }
    {
        Builder custom_after_code{true};
        Builder code_zero;
        code_zero.uleb(0);
        custom_after_code.section(10, code_zero.bytes);
        Builder custom;
        custom.name("late-custom");
        custom_after_code.section(0, custom.bytes);
        const Trace trace = run_fixed_chunks(custom_after_code.build(), 1);
        check(!trace.error.has_value(), "custom section after known code is allowed");
        check_split_equivalence(custom_after_code.build(), "custom_after_code");
    }

    {
        auto data = header_bytes();
        data.push_back(1);
        data.push_back(0x80);
        data.push_back(0x00);
        cases.push_back(make_case("overlong_section_size", std::move(data),
                                  ErrorCode::Leb128NonCanonical));
    }
    {
        auto data = header_bytes();
        data.push_back(1);
        for (int i = 0; i < 5; ++i) data.push_back(0x80);
        cases.push_back(make_case("section_size_too_long", std::move(data),
                                  ErrorCode::Leb128TooLong));
    }
    {
        auto data = header_bytes();
        const std::vector<std::uint8_t> payload = {0x80, 0x00};
        data.push_back(1);
        data.push_back(static_cast<std::uint8_t>(payload.size()));
        data.insert(data.end(), payload.begin(), payload.end());
        cases.push_back(make_case("overlong_type_count", std::move(data),
                                  ErrorCode::Leb128NonCanonical));
    }
    {
        auto data = header_bytes();
        const std::vector<std::uint8_t> payload = {
            0x01, 0x7F, 0x00, 0x41, 0x80, 0x00, 0x0B};
        data.push_back(6);
        data.push_back(static_cast<std::uint8_t>(payload.size()));
        data.insert(data.end(), payload.begin(), payload.end());
        cases.push_back(make_case("overlong_signed_const", std::move(data),
                                  ErrorCode::Leb128NonCanonical));
    }
    {
        auto data = header_bytes();
        const std::vector<std::uint8_t> payload = {0x05, 0x41};
        data.push_back(0);
        data.push_back(static_cast<std::uint8_t>(payload.size()));
        data.insert(data.end(), payload.begin(), payload.end());
        cases.push_back(make_case("custom_name_budget", std::move(data),
                                  ErrorCode::SectionBudgetOverflow));
    }
    {
        auto data = header_bytes();
        const std::vector<std::uint8_t> payload = {0x01, 0x64};
        data.push_back(10);
        data.push_back(static_cast<std::uint8_t>(payload.size()));
        data.insert(data.end(), payload.begin(), payload.end());
        cases.push_back(make_case("code_body_budget", std::move(data),
                                  ErrorCode::SectionBudgetOverflow));
    }
    {
        auto data = header_bytes();
        const std::vector<std::uint8_t> payload = {0x01, 0x41, 0x00, 0x0B, 0x64};
        data.push_back(11);
        data.push_back(static_cast<std::uint8_t>(payload.size()));
        data.insert(data.end(), payload.begin(), payload.end());
        cases.push_back(make_case("data_length_budget", std::move(data),
                                  ErrorCode::SectionBudgetOverflow));
    }
    {
        auto data = header_bytes();
        data.push_back(1);
        data.push_back(5);
        data.push_back(0x01);
        cases.push_back(make_case("truncated_section_payload", std::move(data),
                                  ErrorCode::TruncatedSectionPayload));
    }
    {
        auto data = header_bytes();
        data.push_back(12);
        cases.push_back(make_case("unsupported_section_id", std::move(data),
                                  ErrorCode::UnsupportedSection));
    }
    {
        auto data = header_bytes();
        const std::vector<std::uint8_t> payload = {0x01, 0xFF};
        data.push_back(0);
        data.push_back(static_cast<std::uint8_t>(payload.size()));
        data.insert(data.end(), payload.begin(), payload.end());
        cases.push_back(make_case("invalid_utf8_name", std::move(data),
                                  ErrorCode::InvalidUtf8));
    }

    for (const MalformedCase& test_case : cases) {
        const Trace whole = run_fixed_chunks(test_case.data, test_case.data.empty() ? 1
                                                                                    : test_case.data.size());
        check(whole.error.has_value(), (test_case.name + " is rejected").c_str());
        if (whole.error.has_value()) {
            check(whole.error->code == test_case.expected,
                  (test_case.name + " reports expected error code; got " +
                   std::string(wasm_stream::error_code_name(whole.error->code)) +
                   " at " + std::to_string(whole.error->offset) + " expected " +
                   std::string(wasm_stream::error_code_name(test_case.expected)))
                      .c_str());
        }
        check_split_equivalence(test_case.data, test_case.name);
    }

    for (std::size_t prefix_length = 0; prefix_length <= valid_module.size(); ++prefix_length) {
        std::vector<std::uint8_t> prefix(valid_module.begin(),
                                          valid_module.begin() + prefix_length);
        const Trace bytewise = run_fixed_chunks(prefix, 1);
        const Trace one_chunk = run_fixed_chunks(prefix, prefix.empty() ? 1 : prefix.size());
        check(bytewise == one_chunk,
              ("prefix cut equivalence at length " + std::to_string(prefix_length)).c_str());
    }
}

void test_mutations_and_random_inputs(const std::vector<std::uint8_t>& valid_module) {
    const std::vector<std::uint8_t> replacements = {0x00, 0x01, 0x60, 0x70, 0x7F, 0x80, 0xFF};
    for (std::size_t position = 0; position < valid_module.size(); ++position) {
        for (std::uint8_t replacement : replacements) {
            if (replacement == valid_module[position]) continue;
            std::vector<std::uint8_t> mutated = valid_module;
            mutated[position] = replacement;
            const Trace bytewise = run_fixed_chunks(mutated, 1);
            const Trace whole = run_fixed_chunks(mutated, mutated.size());
            if (!(bytewise == whole)) {
                std::cerr << "Mutation mismatch at " << position << " replacement "
                          << static_cast<int>(replacement) << '\n';
                print_trace(whole);
                print_trace(bytewise);
                check(false, "single-byte mutation split equivalence");
                return;
            }
        }
    }
    check(true, "all single-byte mutations preserve trace and error offset");

    std::mt19937 rng(0x5EED1234u);
    const std::vector<std::uint8_t> alphabet = {
        0x00, 0x01, 0x02, 0x08, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
        0x41, 0x60, 0x61, 0x70, 0x7C, 0x7D, 0x7E, 0x7F, 0x80, 0xFF};
    for (int trial = 0; trial < 400; ++trial) {
        std::vector<std::uint8_t> data(rng() % 240);
        for (std::uint8_t& byte : data) {
            byte = (rng() % 3 == 0) ? static_cast<std::uint8_t>(rng() & 0xFF)
                                    : alphabet[rng() % alphabet.size()];
        }
        const Trace whole = run_fixed_chunks(data, data.empty() ? 1 : data.size());
        for (std::size_t chunk : {std::size_t{1}, std::size_t{2}, std::size_t{3},
                                  std::size_t{7}, std::size_t{16}, std::size_t{64}}) {
            const Trace split = run_fixed_chunks(data, chunk);
            if (!(split == whole)) {
                std::cerr << "Random mismatch trial=" << trial << " chunk=" << chunk
                          << " size=" << data.size() << '\n';
                print_trace(whole);
                print_trace(split);
                check(false, "random byte stream split equivalence");
                return;
            }
        }
    }
    check(true, "random byte streams preserve split equivalence");
}

void test_leb_boundaries_and_large_code() {
    const std::vector<std::vector<std::uint8_t>> signed_expressions = {
        {0x41, 0x7F, 0x0B},
        {0x41, 0x00, 0x0B},
        {0x41, 0xFF, 0xFF, 0xFF, 0xFF, 0x07, 0x0B},
        {0x41, 0x80, 0x80, 0x80, 0x80, 0x78, 0x0B},
    };

    for (std::size_t i = 0; i < signed_expressions.size(); ++i) {
        Builder module{true};
        Builder global_section;
        global_section.uleb(1);
        global_section.u8(0x7F);
        global_section.u8(0x00);
        global_section.append(signed_expressions[i]);
        module.section(6, global_section.bytes);

        const Trace bytewise = run_fixed_chunks(module.build(), 1);
        check(!bytewise.error.has_value(),
              ("canonical signed LEB boundary " + std::to_string(i) + " is accepted").c_str());
        check_split_equivalence(module.build(), "signed_leb_boundary_" + std::to_string(i));
    }

    {
        Builder module{true};
        Builder global_section;
        global_section.uleb(1);
        global_section.u8(0x7E);
        global_section.u8(0x00);
        global_section.append({0x42, 0x7F, 0x0B});
        module.section(6, global_section.bytes);
        const Trace trace = run_fixed_chunks(module.build(), 1);
        check(!trace.error.has_value(), "canonical i64 SLEB -1 is accepted");
        check_split_equivalence(module.build(), "sleb64_minus_one");
    }

    {
        std::vector<std::uint8_t> int64_min_leb(10, 0x80);
        int64_min_leb[9] = 0x7F;
        Builder module{true};
        Builder global_section;
        global_section.uleb(1);
        global_section.u8(0x7E);
        global_section.u8(0x00);
        global_section.u8(0x42);
        global_section.append(int64_min_leb);
        global_section.u8(0x0B);
        module.section(6, global_section.bytes);
        const Trace trace = run_fixed_chunks(module.build(), 1);
        check(!trace.error.has_value(), "canonical i64 SLEB INT64_MIN is accepted");
        if (trace.error) print_trace(trace);
        check_split_equivalence(module.build(), "sleb64_int64_min");
    }

    {
        Builder module{true};
        Builder global_section;
        global_section.uleb(1);
        global_section.u8(0x7F);
        global_section.u8(0x00);
        global_section.append({0x41, 0xFF, 0x7F, 0x0B});
        module.section(6, global_section.bytes);
        check_split_equivalence(module.build(), "noncanonical_signed_leb");
        const Trace trace = run_fixed_chunks(module.build(), module.build().size());
        check(trace.error.has_value() &&
                  trace.error->code == ErrorCode::Leb128NonCanonical,
              "non-minimal signed LEB is rejected");
    }

    {
        constexpr std::size_t instruction_bytes = 200000;
        std::vector<std::uint8_t> code_body;
        code_body.reserve(instruction_bytes + 2);
        code_body.push_back(0x00);
        code_body.insert(code_body.end(), instruction_bytes, 0x01);
        code_body.push_back(0x0B);

        Builder code_section;
        code_section.uleb(1);
        code_section.uleb(static_cast<std::uint32_t>(code_body.size()));
        code_section.append(code_body);

        Builder module{true};
        module.section(10, code_section.bytes);
        const std::vector<std::uint8_t> data = module.build();

        const Trace whole = run_fixed_chunks(data, data.size());
        check(!whole.error.has_value(), "large code body is stream-skipped without caching");
        check(count_events(whole, EventKind::Entry) == 1, "large code emits one body entry");
        check(whole.events.size() == 6, "large code event count is bounded by section metadata");

        for (std::size_t chunk : {std::size_t{1}, std::size_t{2}, std::size_t{3},
                                  std::size_t{64}, std::size_t{4096}}) {
            const Trace split = run_fixed_chunks(data, chunk);
            check(split == whole, "large code split trace and error offsets match");
        }
    }
}

}  // namespace

int main() {
    const std::vector<std::uint8_t> valid_module = make_valid_module();
    std::cout << "valid module bytes: " << valid_module.size() << '\n';
    if (const char* dump_path = std::getenv("WASM_DUMP_PATH")) {
        std::ofstream output(dump_path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(valid_module.data()),
                     static_cast<std::streamsize>(valid_module.size()));
    }

    const Trace valid_trace = run_fixed_chunks(valid_module, 1);
    validate_valid_trace(valid_trace);

    const ParseTrace direct = wasm_stream::parse_wasm_stream(valid_module.data(),
                                                            valid_module.size());
    check(!direct.error.has_value(), "convenience parse API accepts module");
    check(direct.events.size() == valid_trace.events.size(),
          "convenience API event count matches streaming driver");

    check_split_equivalence(valid_module, "valid_multi_value_module");
    test_malformed_cases(valid_module);
    test_mutations_and_random_inputs(valid_module);
    test_leb_boundaries_and_large_code();

    std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
    if (g_failures != 0) {
        return 1;
    }
    std::cout << "all wasm stream parser tests passed\n";
    return 0;
}
