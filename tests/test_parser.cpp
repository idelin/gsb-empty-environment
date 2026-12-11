#include "test_support.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, std::string_view expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

struct CollectingSink final : step21::EventSink {
    std::vector<step21::Entity> entities;
    std::vector<step21::LinkEntry> anchors;
    std::vector<step21::LinkEntry> references;
    std::vector<step21::SectionInfo> section_begin;
    std::vector<step21::SectionInfo> section_end;
    std::vector<step21::DocumentInfo> documents_begin;
    std::vector<step21::DocumentInfo> documents_end;
    std::vector<step21::Diagnostic> diagnostics;

    void on_document_begin(const step21::DocumentInfo& info) override {
        documents_begin.push_back(info);
    }
    void on_section_begin(const step21::SectionInfo& info) override {
        section_begin.push_back(info);
    }
    void on_entity(step21::Entity&& entity) override {
        entities.push_back(std::move(entity));
    }
    void on_anchor(const step21::LinkEntry& entry) override {
        anchors.push_back(entry);
    }
    void on_reference(const step21::LinkEntry& entry) override {
        references.push_back(entry);
    }
    void on_section_end(const step21::SectionInfo& info) override {
        section_end.push_back(info);
    }
    void on_document_end(const step21::DocumentInfo& info) override {
        documents_end.push_back(info);
    }
    void on_diagnostic(const step21::Diagnostic& diagnostic) override {
        diagnostics.push_back(diagnostic);
    }
};

std::string run(std::string_view input, step21::Options options = {}) {
    CollectingSink sink;
    const auto stats = step21::parse(input, sink, options);
    CHECK(stats.bytes_received == input.size());
    return test_support::trace(input, options);
}

void check_location(const step21::Diagnostic& diagnostic, std::string_view input,
                    std::size_t offset, std::uint32_t line, std::uint32_t column) {
    CHECK(diagnostic.location.byte == offset);
    CHECK(diagnostic.location.line == line);
    CHECK(diagnostic.location.column == column);

    std::size_t actual_line = 1;
    std::size_t actual_column = 1;
    bool previous_cr = false;
    for (std::size_t i = 0; i < offset && i < input.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        if (c == '\n') {
            if (!previous_cr) {
                ++actual_line;
            }
            actual_column = 1;
            previous_cr = false;
        } else if (c == '\r') {
            ++actual_line;
            actual_column = 1;
            previous_cr = true;
        } else {
            ++actual_column;
            previous_cr = false;
        }
    }
    CHECK(actual_line == line);
    CHECK(actual_column == column);
}

void test_semantic_values() {
    const std::string input = R"STEP(ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [x]'),'2;1');
ENDSEC;
DATA;
#1=TEST('O''Brien',$,*,.TRUE.,#2,(1,-2.5,3E+4),(A(1),B('x')));
#2=(COMP_A(1)COMP_B((2,3)));
#3=ENCODE('O''Brien \S\A\X2\00E9\X0\\X4\0001F600\X0\',"03FF");
ENDSEC;
ANCHOR;
<anchor-one>=#1;
ENDSEC;
REFERENCE;
<https://example.test/model>=<https://example.test/other>;
<value-one>=@77;
ENDSEC;
END-ISO-10303-21;
)STEP";

    CollectingSink sink;
    const auto stats = step21::parse(input, sink);
    CHECK(stats.documents == 1);
    CHECK(stats.sections == 4);
    CHECK(stats.entities == 4);
    CHECK(stats.anchors == 1);
    CHECK(stats.references == 2);
    CHECK(stats.diagnostics == 0);
    CHECK(sink.documents_begin.size() == 1);
    CHECK(sink.documents_end.size() == 1);
    CHECK(sink.section_begin.size() == 4);
    CHECK(sink.section_end.size() == 4);
    CHECK(sink.entities.size() == 4);

    const auto& entity = sink.entities[1];
    CHECK(entity.has_id);
    CHECK(entity.id == 1);
    CHECK(entity.name == "TEST");
    CHECK(entity.parameters.size() == 7);
    CHECK(entity.parameters[0].kind == step21::ValueKind::String);
    CHECK(entity.parameters[0].text == "O'Brien");
    CHECK(entity.parameters[1].kind == step21::ValueKind::Null);
    CHECK(entity.parameters[2].kind == step21::ValueKind::Derived);
    CHECK(entity.parameters[3].kind == step21::ValueKind::Enumeration);
    CHECK(entity.parameters[3].text == "TRUE");
    CHECK(entity.parameters[4].kind == step21::ValueKind::Reference);
    CHECK(entity.parameters[4].reference == 2);
    CHECK(entity.parameters[5].kind == step21::ValueKind::List);
    CHECK(entity.parameters[5].values.size() == 3);
    CHECK(entity.parameters[5].values[0].as_integer() == 1);
    CHECK(entity.parameters[5].values[1].as_real().has_value());
    CHECK(*entity.parameters[5].values[1].as_real() == -2.5);
    CHECK(entity.parameters[6].kind == step21::ValueKind::List);
    CHECK(entity.parameters[6].values.size() == 2);
    CHECK(entity.parameters[6].values[0].kind == step21::ValueKind::Typed);
    CHECK(entity.parameters[6].values[0].text == "A");
    CHECK(entity.parameters[6].values[1].text == "B");

    const auto& complex = sink.entities[2];
    CHECK(complex.is_complex);
    CHECK(complex.name.empty());
    CHECK(complex.parts.size() == 2);
    CHECK(complex.parts[0].name == "COMP_A");
    CHECK(complex.parts[1].name == "COMP_B");
    CHECK(complex.parts[1].parameters.size() == 1);
    CHECK(complex.parts[1].parameters[0].is_list());
    CHECK(complex.parts[1].parameters[0].values.size() == 2);

    const auto& encoded = sink.entities[3];
    CHECK(encoded.parameters.size() == 2);
    CHECK(encoded.parameters[0].kind == step21::ValueKind::String);
    CHECK(encoded.parameters[0].text == "O'Brien \xC3\x81\xC3\xA9\xF0\x9F\x98\x80");
    CHECK(encoded.parameters[1].kind == step21::ValueKind::Binary);
    CHECK(encoded.parameters[1].binary.unused_bits == 0);
    CHECK(encoded.parameters[1].binary.bytes == std::vector<std::uint8_t>({0x3F, 0xF0}));
    CHECK(encoded.parameters[1].binary.bit_length() == 12);

    CHECK(sink.anchors.size() == 1);
    CHECK(sink.anchors[0].name == "anchor-one");
    CHECK(sink.anchors[0].target_kind == step21::LinkTargetKind::Entity);
    CHECK(sink.references[0].target_kind == step21::LinkTargetKind::Resource);
    CHECK(sink.references[0].resource == "https://example.test/other");
    CHECK(sink.references[1].target_kind == step21::LinkTargetKind::Value);
    CHECK(sink.references[1].target_id == 77);
}

void test_comments_and_case() {
    const std::string input = R"STEP(/*before*/iso-10303-21;
HEADER;/*a
multi-line ; ' comment*/FILE_NAME('x');ENDSEC;
DATA;/*between statements*/#1=A(/*inside*/'v',/*x*/1);ENDSEC;
END-ISO-10303-21;/*after*/
)STEP";
    CollectingSink sink;
    const auto stats = step21::parse(input, sink);
    CHECK(stats.diagnostics == 0);
    CHECK(stats.entities == 2);
    CHECK(sink.entities[1].parameters.size() == 2);
}

void test_more_values_and_limits() {
    {
        const std::string input = R"STEP(ISO-10303-21;
HEADER;
ENDSEC;
DATA('section-name',1);
#1=E('\X2\D83DDE00\X0\','\X4\0001F642\X0\',"31F");
ENDSEC;
END-ISO-10303-21;
)STEP";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics == 0);
        CHECK(sink.section_begin[1].parameters.size() == 2);
        CHECK(sink.section_begin[1].parameters[0].text == "section-name");
        CHECK(sink.entities.size() == 1);
        CHECK(sink.entities[0].parameters[0].text == "\xF0\x9F\x98\x80");
        CHECK(sink.entities[0].parameters[1].text == "\xF0\x9F\x99\x82");
        CHECK(sink.entities[0].parameters[2].binary.unused_bits == 3);
        CHECK(sink.entities[0].parameters[2].binary.bytes == std::vector<std::uint8_t>({0x1F}));
        CHECK(sink.entities[0].parameters[2].binary.bit_length() == 5);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n"
                                  "#1=A(1,2,3,4);\nENDSEC;\nEND-ISO-10303-21;\n";
        step21::Options options;
        options.max_values_per_statement = 3;
        CollectingSink sink;
        const auto stats = step21::parse(input, sink, options);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::ValueLimitExceeded);
        CHECK(sink.entities.empty());
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n"
                                  "#1=A(\"41\");\n#2=B(\"0F\");\nENDSEC;\nEND-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::InvalidBinary);
        CHECK(sink.entities.size() == 1);
        CHECK(sink.entities[0].id == 2);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n"
                                  "#1=A('bad\\Q');\n#2=B();\nENDSEC;\nEND-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::InvalidEscape);
        CHECK(sink.entities.size() == 1);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n"
                                  "#1=A('x',1,(2,3));\nENDSEC;\nEND-ISO-10303-21;\n";
        step21::Options options;
        options.materialize_values = false;
        CollectingSink sink;
        const auto stats = step21::parse(input, sink, options);
        CHECK(stats.diagnostics == 0);
        CHECK(sink.entities.size() == 1);
        CHECK(sink.entities[0].name == "A");
        CHECK(sink.entities[0].parameters.empty());
    }
}

void test_empty_and_sections() {
    {
        CollectingSink sink;
        const auto stats = step21::parse("", sink);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics.size() == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::EmptyStream);
        CHECK((sink.diagnostics[0].location == step21::Location{0, 1, 1}));
    }
    {
        CollectingSink sink;
        const auto stats = step21::parse(" \r\n\t/* only a comment */\r\n", sink);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::EmptyStream);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\nENDSEC;\n"
                                  "END-ISO-10303-21;\n";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics == 0);
        CHECK(stats.sections == 2);
        CHECK(stats.entities == 0);
        CHECK(sink.section_end[1].kind == step21::SectionKind::Data);
        CHECK(sink.section_end[1].entity_count == 0);
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A();\nEND-ISO-10303-21;\n";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::MissingEndSection);
        CHECK(sink.documents_end.size() == 1);
        CHECK(sink.entities.size() == 1);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A();\n";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::MissingEndSection);
        CHECK(sink.diagnostics[0].location.byte == input.size());
    }
}

void test_errors_and_recovery() {
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#x=A();\n#2=B();\nENDSEC;\nEND-ISO-10303-21;\n";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::InvalidReference);
        check_location(sink.diagnostics[0], input, input.find("#x"), 5, 1);
        CHECK(sink.entities.size() == 1);
        CHECK(sink.entities[0].id == 2);
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#0=A();\n#2=B();\nENDSEC;\nEND-ISO-10303-21;\n";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::InvalidReference);
        CHECK(sink.entities.size() == 1);
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A(1,);\n#2=B();\nENDSEC;\n"
            "END-ISO-10303-21;\n";
        CollectingSink sink;
        const auto stats = step21::parse(input, sink);
        CHECK(stats.diagnostics >= 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::InvalidStatement);
        CHECK(sink.entities.size() == 1);
        CHECK(sink.entities[0].id == 2);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A('oops\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::UnterminatedString);
        check_location(sink.diagnostics[0], input, input.find('\''), 5, 6);
    }
    {
        const std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n/* oops";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::UnterminatedComment);
        check_location(sink.diagnostics[0], input, input.find("/*"), 5, 1);
    }
    {
        step21::Options options;
        options.max_nesting_depth = 3;
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A((((1))));\nENDSEC;\n"
            "END-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink, options);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::NestingTooDeep);
        const auto fourth = input.find("((((") + 3;
        check_location(sink.diagnostics[0], input, fourth, 5, static_cast<std::uint32_t>(fourth - input.rfind('\n', fourth)));
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A() garbage\nENDSEC;\n"
            "END-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(sink.entities.size() == 1);
        CHECK(!sink.section_end.empty());
        CHECK(sink.section_end[1].kind == step21::SectionKind::Data);
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A(1) ?\nENDSEC;\n"
            "END-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(sink.diagnostics.size() == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::UnexpectedCharacter);
        CHECK(sink.section_end.size() == 2);
        CHECK(sink.section_end[1].kind == step21::SectionKind::Data);
        CHECK(sink.documents_end.size() == 1);
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#x=A(1) garbage\nENDSEC;\n"
            "END-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::InvalidReference);
        CHECK(sink.section_end.size() == 2);
        CHECK(sink.documents_end.size() == 1);
    }
    {
        const std::string input =
            "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A();\nENDSEC;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(sink.diagnostics.size() == 1);
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::MissingEndFile);
    }
    {
        const std::string input =
            "ISO-10303-21;\nDATA;\n#1=A();\nENDSEC;\nEND-ISO-10303-21;\n";
        CollectingSink sink;
        step21::parse(input, sink);
        CHECK(!sink.diagnostics.empty());
        CHECK(sink.diagnostics[0].code == step21::ErrorCode::MissingHeader);
        CHECK(sink.entities.size() == 1);
    }
}

void test_concatenated_files() {
    const std::string file = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=A();\nENDSEC;\n"
                             "END-ISO-10303-21;\n";
    const std::string input = file + " \n/*gap*/" + file;
    CollectingSink sink;
    const auto stats = step21::parse(input, sink);
    CHECK(stats.documents == 2);
    CHECK(stats.entities == 2);
    CHECK(stats.diagnostics == 0);

    step21::Options no_concat;
    no_concat.allow_concatenated_files = false;
    CollectingSink sink2;
    const auto stats2 = step21::parse(input, sink2, no_concat);
    CHECK(stats2.documents == 1);
    CHECK(!sink2.diagnostics.empty());
}

void test_bom_and_crlf() {
    std::string input = "\xEF\xBB\xBFISO-10303-21;\r\nHEADER;\r\nENDSEC;\r\nDATA;\r\n"
                        "#1=A('x');\r\nENDSEC;\r\nEND-ISO-10303-21;\r\n";
    CollectingSink sink;
    const auto stats = step21::parse(input, sink);
    CHECK(stats.diagnostics == 0);
    CHECK(sink.entities.size() == 1);
    CHECK(sink.entities[0].location.byte == input.find("#1"));
    CHECK(sink.entities[0].location.line == 5);
}

} // namespace

int main() {
    test_semantic_values();
    test_comments_and_case();
    test_more_values_and_limits();
    test_empty_and_sections();
    test_errors_and_recovery();
    test_concatenated_files();
    test_bom_and_crlf();

    if (failures != 0) {
        std::cerr << failures << " checks failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all parser checks passed\n";
    return EXIT_SUCCESS;
}
