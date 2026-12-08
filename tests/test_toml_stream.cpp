#include "toml_stream.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace toml_stream;

struct CapturedEvent {
    EventKind kind;
    ValueKind value_kind;
    StringStyle string_style;
    SourceSpan span;
    SourceSpan key_span;
    SourceSpan value_span;
    std::vector<std::string> path;
    std::string value_text;

    friend bool operator==(const CapturedEvent&, const CapturedEvent&) = default;
};

struct ParseResult {
    bool ok;
    std::vector<CapturedEvent> events;
    Error error;
};

ParseResult parse_in_chunks(std::string_view input,
                            const std::vector<std::size_t>& chunk_sizes,
                            bool use_finish = true) {
    ParseResult result;
    Parser parser([&](const Event& event) {
        CapturedEvent captured;
        captured.kind = event.kind;
        captured.value_kind = event.value_kind;
        captured.string_style = event.string_style;
        captured.span = event.span;
        captured.key_span = event.key_span;
        captured.value_span = event.value_span;
        captured.value_text = std::string(event.value_text);
        for (const std::string_view part : event.path) {
            captured.path.emplace_back(part);
        }
        result.events.push_back(std::move(captured));
    });

    std::size_t offset = 0;
    std::size_t chunk = 0;
    while (offset < input.size()) {
        std::size_t count = chunk_sizes.empty()
                                ? input.size() - offset
                                : chunk_sizes[chunk++ % chunk_sizes.size()];
        count = std::min(count, input.size() - offset);
        if (!parser.feed(input.substr(offset, count))) {
            result.ok = false;
            result.error = parser.error();
            return result;
        }
        offset += count;
    }
    if (use_finish) {
        result.ok = parser.finish();
    } else {
        result.ok = !parser.failed();
    }
    result.error = parser.error();
    return result;
}

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAILED line %d: %s\n", line, expression);
        ++failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

const std::string_view complex_document = R"toml(
title = "TOML Example"
dotted.key = 1
"quoted.path".leaf = 2
plain.literal = 'x'

[owner]
name = "Tom Preston-Werner"
dob = 1979-05-27T07:32:00Z
local = 1979-05-27 07:32:00.999999
day = 1979-05-27
clock = 07:32:00
positive = +inf
negative = -inf
notnumber = nan
hex = 0xDEAD_BEEF
octal = 0o755
binary = 0b1101_0110
float = -6.626e-34
bool = true
folded = """
The quick brown \
  fox jumps over \
    the lazy dog."""
quotes = """one "" two
end"""""
literal_multi = '''
ROWS '' TWO
'''

[tables."a.b"]
inline = { x = 1, nested = { y = 2 }, list = [1, 2, 3] }
values = [1, 2.0, false, 1979-05-27T07:32:00Z, { z = 3 }]

[[servers]]
name = "alpha"

[[servers]]
name = "beta"

[servers.sub]
enabled = true
)toml";

ParseResult parse_chunked(std::string_view input, std::size_t chunk) {
    return parse_in_chunks(input, {chunk});
}

void test_incremental_equivalence() {
    const ParseResult whole = parse_in_chunks(complex_document, {});
    CHECK(whole.ok);
    if (!whole.ok) {
        std::fprintf(stderr, "whole parse error %d at %llu:%llu byte %llu: %s\n",
                     static_cast<int>(whole.error.code),
                     static_cast<unsigned long long>(whole.error.span.begin.line),
                     static_cast<unsigned long long>(
                         whole.error.span.begin.column),
                     static_cast<unsigned long long>(whole.error.span.begin.byte),
                     std::string(whole.error.message).c_str());
    }
    CHECK(whole.events.size() > 20);

    for (std::size_t chunk = 1; chunk <= 8; ++chunk) {
        const ParseResult split = parse_chunked(complex_document, chunk);
        CHECK(split.ok);
        CHECK(split.events == whole.events);
    }

    constexpr std::array<std::size_t, 8> primes{2, 3, 5, 7, 11, 13, 17, 19};
    std::vector<std::size_t> sequence(primes.begin(), primes.end());
    sequence.insert(sequence.end(), primes.rbegin(), primes.rend());
    const ParseResult prime_split = parse_in_chunks(complex_document, sequence);
    CHECK(prime_split.ok);
    CHECK(prime_split.events == whole.events);

    for (std::size_t boundary = 0; boundary <= complex_document.size();
         ++boundary) {
        std::string_view left = complex_document.substr(0, boundary);
        std::string_view right = complex_document.substr(boundary);
        ParseResult result;
        Parser parser([&](const Event& event) {
            CapturedEvent captured;
            captured.kind = event.kind;
            captured.value_kind = event.value_kind;
            captured.string_style = event.string_style;
            captured.span = event.span;
            captured.key_span = event.key_span;
            captured.value_span = event.value_span;
            captured.value_text = std::string(event.value_text);
            for (const std::string_view part : event.path) {
                captured.path.emplace_back(part);
            }
            result.events.push_back(std::move(captured));
        });
        result.ok = parser.feed(left) && parser.feed(right) && parser.finish();
        result.error = parser.error();
        CHECK(result.ok);
        CHECK(result.events == whole.events);
    }
}

void test_paths_and_spans() {
    const ParseResult result = parse_in_chunks(complex_document, {});
    CHECK(result.ok);

    const auto find_event = [&](EventKind kind,
                                std::initializer_list<const char*> path) {
        for (const CapturedEvent& event : result.events) {
            if (event.kind != kind || event.path.size() != path.size()) {
                continue;
            }
            bool match = true;
            std::size_t i = 0;
            for (const char* part : path) {
                if (event.path[i++] != part) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return &event;
            }
        }
        return static_cast<const CapturedEvent*>(nullptr);
    };

    const CapturedEvent* table = find_event(EventKind::table,
                                            {"tables", "a.b"});
    CHECK(table != nullptr);
    if (table != nullptr) {
        CHECK(table->span.begin.byte == complex_document.find("[tables."));
        CHECK(table->span.begin.line > 1);
    }

    const CapturedEvent* dotted = find_event(EventKind::key_value,
                                             {"dotted", "key"});
    CHECK(dotted != nullptr);
    if (dotted != nullptr) {
        CHECK(dotted->value_kind == ValueKind::integer);
        CHECK(dotted->value_span.begin.byte ==
              complex_document.find("1\n"));
    }

    const CapturedEvent* quoted = find_event(EventKind::key_value,
                                             {"quoted.path", "leaf"});
    CHECK(quoted != nullptr);

    const CapturedEvent* date = find_event(EventKind::key_value,
                                           {"owner", "dob"});
    CHECK(date != nullptr);
    if (date != nullptr) {
        CHECK(date->value_kind == ValueKind::offset_datetime);
    }

    const CapturedEvent* local = find_event(EventKind::key_value,
                                            {"owner", "local"});
    CHECK(local != nullptr);
    if (local != nullptr) {
        CHECK(local->value_kind == ValueKind::local_datetime);
    }

    const CapturedEvent* positive = find_event(EventKind::key_value,
                                               {"owner", "positive"});
    CHECK(positive != nullptr);
    if (positive != nullptr) {
        CHECK(positive->value_kind == ValueKind::float_number);
        CHECK(positive->value_text == "+inf");
    }

    const CapturedEvent* negative = find_event(EventKind::key_value,
                                               {"owner", "negative"});
    CHECK(negative != nullptr);
    if (negative != nullptr) {
        CHECK(negative->value_kind == ValueKind::float_number);
    }

    const CapturedEvent* quotes = find_event(EventKind::key_value,
                                             {"owner", "quotes"});
    CHECK(quotes != nullptr);
    if (quotes != nullptr) {
        CHECK(quotes->string_style == StringStyle::multiline_basic);
        CHECK(quotes->value_span.end.byte ==
              complex_document.find("end\"\"\"\"\"") + 8);
    }

    const CapturedEvent* nested_inline = find_event(
        EventKind::key_value, {"tables", "a.b", "inline", "nested", "y"});
    CHECK(nested_inline != nullptr);
    if (nested_inline != nullptr) {
        CHECK(nested_inline->value_kind == ValueKind::integer);
    }

    const CapturedEvent* array_table =
        find_event(EventKind::array_table, {"servers"});
    CHECK(array_table != nullptr);
    if (array_table != nullptr) {
        CHECK(array_table->span.end.byte ==
              complex_document.find("[[servers]]") + 11);
    }
}

struct ErrorExpectation {
    std::string_view source;
    ErrorCode code;
    std::string_view needle;
};

void test_errors() {
    const std::array<ErrorExpectation, 7> cases{{
        {"[a]\nx = 1\n[a]\ny = 2\n", ErrorCode::table_redefinition, "[a]\ny"},
        {"a.b = 1\n[a]\nc = 2\n", ErrorCode::dotted_key_conflict, "[a]\nc"},
        {"a.b = 1\n[a.b.c]\nd = 2\n", ErrorCode::dotted_key_conflict, "[a.b.c]"},
        {"x = { a = 1\n b = 2 }\n", ErrorCode::newline_in_inline_table, "\n b"},
        {"x = \"\\uD800\"\n", ErrorCode::lone_surrogate, "\\uD800"},
        {"x = \"\\U00110000\"\n", ErrorCode::invalid_unicode_escape, "\\U00110000"},
        {"x = { a = 1, }\n", ErrorCode::invalid_inline_table, "}"},
    }};

    for (const ErrorExpectation& expectation : cases) {
        const std::size_t needle = expectation.source.find(expectation.needle);
        CHECK(needle != std::string_view::npos);
        std::size_t expected_byte = needle;
        switch (expectation.code) {
        case ErrorCode::table_redefinition:
        case ErrorCode::dotted_key_conflict:
            if (expectation.needle.front() == '[') {
                expected_byte = expectation.source.find(']', needle);
            }
            break;
        case ErrorCode::lone_surrogate:
        case ErrorCode::invalid_unicode_escape:
        case ErrorCode::invalid_inline_table:
        case ErrorCode::newline_in_inline_table:
            expected_byte = needle;
            break;
        default:
            break;
        }
        for (std::size_t chunk = 1; chunk <= 7; ++chunk) {
            const ParseResult result =
                parse_chunked(expectation.source, chunk);
            CHECK(!result.ok);
            CHECK(result.error.code == expectation.code);
            CHECK(result.error.span.begin.byte == expected_byte);
            if (expectation.code == ErrorCode::lone_surrogate) {
                CHECK(result.error.span.begin.byte ==
                      expectation.source.find("\\uD800"));
            }
        }
    }
}

void test_crlf_and_start_position() {
    const std::string_view source = "a = \"x\"\r\n[t]\r\nb = 1\r\n";
    const ParseResult result = parse_chunked(source, 1);
    CHECK(result.ok);
    CHECK(result.events.size() == 3);
    CHECK(result.events[0].span.begin.line == 1);
    CHECK(result.events[0].span.begin.column == 1);
    CHECK(result.events[1].kind == EventKind::table);
    CHECK(result.events[1].span.begin.line == 2);
    CHECK(result.events[1].span.begin.column == 1);
    CHECK(result.events[1].span.begin.byte == source.find("[t]"));
    CHECK(result.events[2].value_kind == ValueKind::integer);
    CHECK(result.events[2].span.begin.line == 3);
    CHECK(result.events[2].span.begin.column == 1);

    ParseResult offset_result;
    Parser parser(
        [&](const Event& event) {
            CapturedEvent captured;
            captured.kind = event.kind;
            captured.value_kind = event.value_kind;
            captured.string_style = event.string_style;
            captured.span = event.span;
            captured.key_span = event.key_span;
            captured.value_span = event.value_span;
            captured.value_text = std::string(event.value_text);
            for (const std::string_view part : event.path) {
                captured.path.emplace_back(part);
            }
            offset_result.events.push_back(std::move(captured));
        },
        Position{10, 5, 1000});
    offset_result.ok = parser.feed("x = 1\n") && parser.finish();
    CHECK(offset_result.ok);
    CHECK(offset_result.events.size() == 1);
    CHECK(offset_result.events[0].span.begin.line == 10);
    CHECK(offset_result.events[0].span.begin.column == 5);
    CHECK(offset_result.events[0].span.begin.byte == 1000);

    const ParseResult crlf_in_string =
        parse_chunked("x = \"a\r\nb\"\n", 2);
    CHECK(!crlf_in_string.ok);
    CHECK(crlf_in_string.error.code == ErrorCode::newline_in_string);
    CHECK(crlf_in_string.error.span.begin.byte ==
          std::string_view("x = \"a\r\nb\"\n").find('\r'));
}

void test_memory_budget() {
    CHECK(sizeof(Parser) <= memory_budget);
    std::string source;
    for (int i = 0; i < 4000; ++i) {
        source += "key_";
        source += std::to_string(i);
        source += " = 1\n";
    }
    Parser parser;
    bool ok = parser.feed(source);
    if (ok) {
        ok = parser.finish();
    }
    CHECK(!ok);
    CHECK(parser.error().code == ErrorCode::memory_limit);
    CHECK(parser.storage_used() <= Parser::storage_capacity());
    CHECK(parser.storage_used() <= memory_budget);

    std::string inline_array = "x = [";
    for (int i = 0; i < 2000; ++i) {
        if (i != 0) {
            inline_array += ',';
        }
        inline_array += "{ a = 1 }";
    }
    inline_array += "]\n";
    Parser reusable;
    CHECK(reusable.feed(inline_array));
    CHECK(reusable.finish());
    CHECK(reusable.storage_used() <= Parser::storage_capacity());
}

void test_error_stops_events() {
    ParseResult result;
    Parser parser([&](const Event& event) {
        CapturedEvent captured;
        captured.kind = event.kind;
        captured.value_kind = event.value_kind;
        captured.string_style = event.string_style;
        captured.span = event.span;
        captured.key_span = event.key_span;
        captured.value_span = event.value_span;
        captured.value_text = std::string(event.value_text);
        for (const std::string_view part : event.path) {
            captured.path.emplace_back(part);
        }
        result.events.push_back(std::move(captured));
    });
    result.ok = parser.feed("[a]\nx = 1\n[a]\ny = 2\n");
    result.error = parser.error();
    CHECK(!result.ok);
    CHECK(result.events.size() == 2);
    CHECK(result.events[0].kind == EventKind::table);
    CHECK(result.events[1].kind == EventKind::key_value);
}

void test_table_definition_rules() {
    const ParseResult promote =
        parse_chunked("[a.b]\nx = 1\n[a]\ny = 2\n", 3);
    CHECK(promote.ok);
    CHECK(promote.events.size() == 4);
    CHECK(promote.events[0].kind == EventKind::table);
    CHECK(promote.events[2].kind == EventKind::table);
    CHECK(promote.events[2].path.size() == 1);
    CHECK(promote.events[2].path[0] == "a");

    const ParseResult array_parent =
        parse_chunked("[[a.b]]\nx = 1\n[a]\ny = 2\n", 2);
    CHECK(array_parent.ok);

    const ParseResult repeat_array =
        parse_chunked("[[a]]\nx = 1\n[[a]]\nx = 2\n", 1);
    CHECK(repeat_array.ok);
    CHECK(repeat_array.events.size() == 4);

    const ParseResult duplicate = parse_chunked(
        "[a]\nx = 1\n[a.b]\ny = 2\n[a]\nz = 3\n", 4);
    CHECK(!duplicate.ok);
    CHECK(duplicate.error.code == ErrorCode::table_redefinition);
}

void test_all_quote_run_boundaries() {
    const std::array<std::string_view, 6> sources{
        "x = \"\"\"abc\"\"\"\n",
        "x = \"\"\"abc\"\"\"\"\n",
        "x = \"\"\"abc\"\"\"\"\"\n",
        "x = '''abc'''\n",
        "x = '''abc''''\n",
        "x = '''abc'''''\n",
    };
    for (const std::string_view source : sources) {
        const ParseResult result = parse_chunked(source, 5);
        CHECK(result.ok);
        CHECK(result.events.size() == 1);
        CHECK(result.events[0].string_style == StringStyle::multiline_basic ||
              result.events[0].string_style == StringStyle::multiline_literal);
    }
}

void test_scalar_array_fast_path() {
    const std::string_view source =
        "x=[1,2,+inf,-inf,nan,1979-05-27T07:32:00Z,07:32:00,true,"
        "0x10,1.5,1_0]\n";
    const ParseResult result = parse_chunked(source, 3);
    CHECK(result.ok);
    CHECK(result.events.size() == 1);
    CHECK(result.events[0].value_kind == ValueKind::array);
    CHECK(result.events[0].value_span.begin.byte == source.find('['));
    CHECK(result.events[0].value_span.end.byte == source.find("]\n") + 1);

    for (const std::string_view invalid :
         {"x=[01]\n", "x=[1__0]\n", "x=[+]\n", "x=[1979-13-01]\n"}) {
        const ParseResult bad = parse_chunked(invalid, 2);
        CHECK(!bad.ok);
        CHECK(bad.error.code == ErrorCode::invalid_scalar);
    }
}

} // namespace

int main() {
    test_incremental_equivalence();
    test_paths_and_spans();
    test_errors();
    test_crlf_and_start_position();
    test_memory_budget();
    test_error_stops_events();
    test_table_definition_rules();
    test_all_quote_run_boundaries();
    test_scalar_array_fast_path();
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::puts("all tests passed");
    return 0;
}
