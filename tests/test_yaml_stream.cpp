#include "yaml_stream.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

using yamlstream::ErrorCode;
using yamlstream::Event;
using yamlstream::EventType;
using yamlstream::Parser;
using yamlstream::ParseError;
using yamlstream::Span;

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "CHECK FAILED: %s\n", message.c_str());
    }
}

std::string escape_text(const std::string& value) {
    std::string out;
    for (unsigned char c : value) {
        switch (c) {
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\0': out += "\\0"; break;
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\x%02X", c);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

const char* type_name(EventType type) {
    switch (type) {
        case EventType::DocumentStart: return "DOC_START";
        case EventType::DocumentEnd: return "DOC_END";
        case EventType::MappingStart: return "MAP_START";
        case EventType::MappingEnd: return "MAP_END";
        case EventType::SequenceStart: return "SEQ_START";
        case EventType::SequenceEnd: return "SEQ_END";
        case EventType::Scalar: return "SCALAR";
        case EventType::Alias: return "ALIAS";
    }
    return "?";
}

const char* style_name(yamlstream::ScalarStyle style) {
    switch (style) {
        case yamlstream::ScalarStyle::Plain: return "plain";
        case yamlstream::ScalarStyle::SingleQuoted: return "sq";
        case yamlstream::ScalarStyle::DoubleQuoted: return "dq";
        case yamlstream::ScalarStyle::Literal: return "lit";
        case yamlstream::ScalarStyle::Folded: return "fold";
    }
    return "?";
}

struct Run {
    bool ok = false;
    ParseError error;
    struct StoredEvent {
        EventType type = EventType::Scalar;
        Span span;
        yamlstream::ScalarStyle style = yamlstream::ScalarStyle::Plain;
        std::string value;
        std::string anchor;
        std::string tag;
        std::string directives;
    };
    std::vector<StoredEvent> events;
    std::string canonical;
};

std::string canonical_run(const Run& run) {
    std::string out;
    out += run.ok ? "OK\n" : "ERROR\n";
    if (!run.ok) {
        out += yamlstream::error_code_name(run.error.code);
        out += ' ';
        out += std::to_string(run.error.at.offset);
        out += ':';
        out += std::to_string(run.error.at.line);
        out += ':';
        out += std::to_string(run.error.at.column);
        out += " related=";
        out += std::to_string(run.error.related.offset);
        out += '\n';
    }
    for (const Run::StoredEvent& event : run.events) {
        out += type_name(event.type);
        out += ' ';
        out += std::to_string(event.span.begin.offset);
        out += ':';
        out += std::to_string(event.span.begin.line);
        out += ':';
        out += std::to_string(event.span.begin.column);
        out += "->";
        out += std::to_string(event.span.end.offset);
        out += ':';
        out += std::to_string(event.span.end.line);
        out += ':';
        out += std::to_string(event.span.end.column);
        out += ' ';
        out += style_name(event.style);
        if (!event.anchor.empty()) {
            out += " anchor=";
            out += escape_text(event.anchor);
        }
        if (!event.tag.empty()) {
            out += " tag=";
            out += escape_text(event.tag);
        }
        if (!event.directives.empty()) {
            out += " directives=";
            out += escape_text(event.directives);
        }
        if (event.type == EventType::Scalar || event.type == EventType::Alias) {
            out += " value=";
            out += escape_text(event.value);
        }
        out += '\n';
    }
    return out;
}

Run execute(const std::string& input,
             const std::function<std::size_t(std::size_t)>& next_length) {
    Run run;
    Parser parser([&](const Event& event) {
        Run::StoredEvent stored;
        stored.type = event.type;
        stored.span = event.span;
        stored.style = event.style;
        stored.value = event.value;
        stored.anchor = event.anchor;
        stored.tag = event.tag;
        stored.directives = event.directives;
        run.events.push_back(std::move(stored));
    });
    std::size_t position = 0;
    while (position < input.size()) {
        std::size_t length = next_length(position);
        if (length == 0) length = 1;
        length = std::min(length, input.size() - position);
        std::string_view chunk(input.data() + position, length);
        if (!parser.feed(chunk)) {
            run.error = parser.error();
            run.canonical = canonical_run(run);
            return run;
        }
        position += length;
    }
    if (!parser.finish()) {
        run.error = parser.error();
        run.canonical = canonical_run(run);
        return run;
    }
    run.ok = true;
    run.canonical = canonical_run(run);
    return run;
}

Run run_whole(const std::string& input) {
    return execute(input, [](std::size_t) { return static_cast<std::size_t>(-1); });
}

std::uint64_t split_state = 0x123456789ABCDEFULL;

std::size_t random_upper(std::size_t upper) {
    split_state ^= split_state << 13;
    split_state ^= split_state >> 7;
    split_state ^= split_state << 17;
    return static_cast<std::size_t>(split_state % upper);
}

const std::vector<int>& primes() {
    static const std::vector<int> values = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29,
                                          31, 37, 41, 43, 47, 53, 59, 61, 67, 71,
                                          73, 79, 83, 89, 97, 101, 127, 199, 251};
    return values;
}

std::vector<Run> chunk_runs(const std::string& input) {
    std::vector<Run> runs;
    for (std::size_t size = 1; size <= 97; ++size) {
        runs.push_back(execute(input, [size](std::size_t) { return size; }));
    }
    for (int prime : primes()) {
        runs.push_back(execute(input, [prime](std::size_t) { return static_cast<std::size_t>(prime); }));
    }
    for (int seed = 1; seed <= 96; ++seed) {
        split_state = 0x9E3779B97F4A7C15ULL ^ static_cast<std::uint64_t>(seed) * 0xBF58476D1CE4E5B9ULL;
        runs.push_back(execute(input, [](std::size_t) {
            return 1 + random_upper(64);
        }));
    }
    for (int seed = 1; seed <= 64; ++seed) {
        split_state = 0xD1B54A32D192ED03ULL ^ static_cast<std::uint64_t>(seed) * 0x94D049BB133111EBULL;
        runs.push_back(execute(input, [](std::size_t) {
            const std::vector<int>& values = primes();
            return static_cast<std::size_t>(values[random_upper(values.size())]);
        }));
    }
    return runs;
}

std::size_t find_offset(const std::string& input, const std::string& needle) {
    std::size_t position = input.find(needle);
    return position == std::string::npos ? static_cast<std::size_t>(-1) : position;
}

bool has_scalar(const std::vector<Run::StoredEvent>& events, const std::string& value,
                yamlstream::ScalarStyle style = yamlstream::ScalarStyle::Plain) {
    for (const Run::StoredEvent& event : events) {
        if (event.type == EventType::Scalar && event.value == value && event.style == style)
            return true;
    }
    return false;
}

void test_equivalence(const std::string& name, const std::string& input, bool valid,
                      ErrorCode expected_error = ErrorCode::None,
                      const std::string& error_needle = {}) {
    std::fprintf(stderr, "START %s bytes=%zu\n", name.c_str(), input.size());
    std::fflush(stderr);
    Run baseline = run_whole(input);
    check(baseline.ok == valid, name + ": whole parse status");
    if (!valid) {
        check(!baseline.ok && baseline.error.code == expected_error,
              name + ": expected error code " + yamlstream::error_code_name(expected_error) +
                      " got " + yamlstream::error_code_name(baseline.error.code));
        if (!error_needle.empty()) {
            std::size_t expected_offset = find_offset(input, error_needle);
            check(expected_offset != static_cast<std::size_t>(-1), name + ": test needle exists");
            check(baseline.error.at.offset == expected_offset,
                  name + ": error offset " + std::to_string(baseline.error.at.offset) +
                          " != " + std::to_string(expected_offset) +
                          " (" + baseline.error.message + ")");
        }
    }

    std::vector<Run> runs = chunk_runs(input);
    std::fprintf(stderr, "  %zu chunk runs\n", runs.size());
    std::fflush(stderr);
    for (std::size_t index = 0; index < runs.size(); ++index) {
        const Run& run = runs[index];
        check(run.ok == baseline.ok, name + ": chunk run " + std::to_string(index) + " status");
        check(run.canonical == baseline.canonical,
              name + ": canonical event/error stream mismatch in chunk run " +
                      std::to_string(index) + "\n--- baseline ---\n" + baseline.canonical +
                      "\n--- chunk ---\n" + run.canonical);
    }
    std::printf("PASS equivalence: %s (%zu chunk strategies)\n", name.c_str(), runs.size());
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const std::string basic = R"(---
name: demo
count: 3
enabled: true
tags:
  - alpha
  - beta
nested:
  level:
    value: x
...
)";
    test_equivalence("basic-block-map-seq", basic, true);

    const std::string multi_doc = R"(%YAML 1.2
---
a: 1
...
---
b:
  - x
  - y
...
)";
    test_equivalence("multi-document-directive", multi_doc, true);

    const std::string seq_maps = R"(- name: a
  values:
    - 1
    - 2
- name: b
  values: [3, 4]
-
  empty-item-map: true
)";
    test_equivalence("sequence-of-maps", seq_maps, true);

    const std::string flow_multiline = R"(outer:
  map: {a: 1, b: {c: [2, 3]}}
  multi: [
    1,
    2,
    {x: y}
  ]
  tail: value
)";
    test_equivalence("flow-nesting-multiline", flow_multiline, true);

    const std::string quotes = R"(single: 'line one
  line two''quoted'
double: "a\nb\t\u0041\x42"
folded_double: "hello
  world"
continuation: "a\
  b"
empty_double: ""
)";
    test_equivalence("quoted-cross-line-escapes", quotes, true);
    {
        Run run = run_whole(quotes);
        check(run.ok, "quotes parse: " + run.error.message);
        check(has_scalar(run.events, "line one line two'quoted",
                         yamlstream::ScalarStyle::SingleQuoted),
              "single quote folding and doubled quote");
        check(has_scalar(run.events, "a\nb\tAB", yamlstream::ScalarStyle::DoubleQuoted),
              "double escapes and unicode");
        check(has_scalar(run.events, "hello world", yamlstream::ScalarStyle::DoubleQuoted),
              "double physical line folding");
        check(has_scalar(run.events, "ab", yamlstream::ScalarStyle::DoubleQuoted),
              "escaped line continuation");
    }

    const std::string block_scalars = R"(literal: |
  line1
  line2

strip: |-
  a
  b


next: ok
keep: |+
  keep1
  keep2


after: x
clip: |
  c
  d


end: y
explicit: |2
  explicit
deep: |
  base
    deeper
  normal
folded: >
  one
  two

  para
)";
    test_equivalence("block-scalars-chomp-indent-fold", block_scalars, true);
    {
        Run run = run_whole(block_scalars);
        check(run.ok, "block scalars parse: " + run.error.message);
        check(has_scalar(run.events, "line1\nline2\n", yamlstream::ScalarStyle::Literal),
              "literal clip");
        check(has_scalar(run.events, "a\nb", yamlstream::ScalarStyle::Literal), "strip chomp");
        check(has_scalar(run.events, "keep1\nkeep2\n\n\n", yamlstream::ScalarStyle::Literal),
              "keep chomp trailing blank lines");
        check(has_scalar(run.events, "c\nd\n", yamlstream::ScalarStyle::Literal),
              "clip removes extra trailing blanks");
        check(has_scalar(run.events, "explicit\n", yamlstream::ScalarStyle::Literal),
              "explicit indentation");
        check(has_scalar(run.events, "base\n  deeper\nnormal\n",
                         yamlstream::ScalarStyle::Literal), "deeper indented lines preserved");
        check(has_scalar(run.events, "one two\npara\n", yamlstream::ScalarStyle::Folded),
              "folded blank-line and ordinary folding");
    }

    const std::string anchors = R"(defaults: &defaults
  a: 1
  b: 2
copy: *defaults
item: &item
  - x
  - y
alias-item: *item
scalar-anchor: &s hello
scalar-alias: *s
flow-anchor: &flow {k: v}
flow-alias: *flow
)";
    test_equivalence("anchors-aliases", anchors, true);
    {
        Run run = run_whole(anchors);
        check(run.ok, "anchors parse: " + run.error.message);
        std::size_t aliases = 0;
        for (const Run::StoredEvent& event : run.events)
            if (event.type == EventType::Alias) ++aliases;
        check(aliases == 4, "four aliases emitted");
    }

    const std::string crlf = "---\r\nkey: value\r\nitems:\r\n  - a\r\n  - b\r\n...\r\n";
    test_equivalence("crlf-line-breaks", crlf, true);

    const std::string bom = "\xEF\xBB\xBF---\nkey: value\n";
    test_equivalence("utf8-bom", bom, true);
    {
        Run run = run_whole(bom);
        check(run.ok, "BOM parse: " + run.error.message);
        check(!run.events.empty() && run.events.front().type == EventType::DocumentStart &&
                  run.events.front().span.begin.offset == 3,
              "BOM is skipped and document marker keeps global byte offset 3");
    }

    const std::string comments = R"(# leading comment
root: value # trailing comment
# standalone
flow: [a, # comment
  b]
quoted: "x # not comment"
)";
    test_equivalence("comments-flow-comments", comments, true);

    test_equivalence("tab-indent", "root:\n\t- x\n", false, ErrorCode::TabIndentation, "\t");
    test_equivalence("unclosed-flow", "a: [1, 2\n", false, ErrorCode::UnclosedFlow, "[");
    test_equivalence("invalid-escape", R"(a: "bad\q")", false,
                     ErrorCode::InvalidEscape, "\\q");
    test_equivalence("undefined-alias", "a: *missing\n", false,
                     ErrorCode::UndefinedAlias, "*missing");
    test_equivalence("circular-alias", "a: &x\n  b: *x\n", false,
                     ErrorCode::CircularAlias, "*x");
    test_equivalence("unclosed-quote", R"(a: "abc)", false,
                     ErrorCode::UnclosedQuoted, "\"");
    test_equivalence("flow-mismatch", "a: [1}\n", false,
                     ErrorCode::UnexpectedToken, "}");
    test_equivalence("bad-directive", "%BAD x\n---\n", false,
                      ErrorCode::InvalidDirective, "%");

    if (failures == 0) {
        std::printf("\nALL TESTS PASSED: %d checks\n", checks);
        return 0;
    }
    std::fprintf(stderr, "\n%d/%d checks failed\n", failures, checks);
    return 1;
}
