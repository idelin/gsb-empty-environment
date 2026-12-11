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

const std::string kInput = R"STEP(/* pre */ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('a \X2\00E9\X0\ b'),'2;1');
ENDSEC;
DATA;
#1=A('O''Brien',"03FF",(1,2.5E-3),(T('x')));
#2=(B(1)C((2,3)));
ENDSEC;
ANCHOR;
<a>=#1;
ENDSEC;
REFERENCE;
<https://example.test/x>=#2;
<v>=@7;
ENDSEC;
END-ISO-10303-21;
)STEP";

void test_two_way_splits() {
    const std::string whole = test_support::trace(kInput);
    CHECK(whole.find("X:") == std::string::npos);
    for (std::size_t split = 0; split <= kInput.size(); ++split) {
        const std::string split_trace = test_support::trace(kInput, {}, {split});
        CHECK(split_trace == whole);
        if (split_trace != whole) {
            std::cerr << "two-way split differed at " << split << '\n';
            std::cerr << "--- whole ---\n" << whole << "--- split ---\n" << split_trace;
            return;
        }
    }
}

void test_one_byte_feeds() {
    const std::string whole = test_support::trace(kInput);
    std::vector<std::size_t> cuts;
    cuts.reserve(kInput.size());
    for (std::size_t i = 1; i <= kInput.size(); ++i) {
        cuts.push_back(i);
    }
    const std::string one_byte = test_support::trace(kInput, {}, cuts);
    CHECK(one_byte == whole);
    if (one_byte != whole) {
        std::cerr << "one-byte feed differed\n";
        std::cerr << "--- whole ---\n" << whole << "--- one byte ---\n" << one_byte;
    }
}

void test_crlf_every_boundary() {
    const std::string input =
        "ISO-10303-21;\r\nHEADER;\r\nFILE_NAME('x');\r\nENDSEC;\r\nDATA;\r\n"
        "#1=A('x');\r\nENDSEC;\r\nEND-ISO-10303-21;\r\n";
    const std::string whole = test_support::trace(input);
    for (std::size_t split = 0; split <= input.size(); ++split) {
        CHECK(test_support::trace(input, {}, {split}) == whole);
    }
}

void test_random_inputs_are_stable() {
    std::uint32_t state = 0xC0FFEEu;
    for (int iteration = 0; iteration < 300; ++iteration) {
        std::string input;
        const std::size_t length = 1 + (state % 300u);
        input.reserve(length);
        for (std::size_t i = 0; i < length; ++i) {
            state = state * 1664525u + 1013904223u;
            const char alphabet[] = "ISO-10303-21;HEADERDATAENDSEC#1=A(),$*.'\"\\/*<>\r\n";
            input.push_back(alphabet[(state >> 8u) % (sizeof(alphabet) - 1u)]);
        }
        const std::string whole = test_support::trace(input);
        std::vector<std::size_t> cuts;
        for (std::size_t i = 1; i < input.size(); i += 3) {
            cuts.push_back(i);
        }
        const std::string split = test_support::trace(input, {}, cuts);
        CHECK(split == whole);
        if (split != whole) {
            std::cerr << "random iteration " << iteration << " differed; input:\n" << input
                      << "\n--- whole ---\n" << whole << "--- split ---\n" << split;
            return;
        }
    }
}

void test_position_tracking() {
    const std::string input = "*I\n*03N'1\nA0S103(E$SDEEA*0E1#0,3OS1,\rDS3A$ODHT1S0I*I\"-*E0A\\NEA3)AO;"
                              "(A;S33-1*N;DE>DO331<A\r)1RATH1>D*A\rDO\"DE'#A-H)RRN;3A#1\"A1;3AS/*A/>0,E\"1D2\n"
                              "IS/3\"*A)E2H3RC\\.;A30\\331#313>3<S*S3*>A0\"E01\r*-$A=DE,\n";
    struct EmptySink final : step21::EventSink {};
    for (std::size_t prefix = 0; prefix <= input.size(); ++prefix) {
        EmptySink whole_sink;
        step21::Parser whole(whole_sink);
        whole.feed(std::string_view(input).substr(0, prefix));

        EmptySink split_sink;
        step21::Parser split(split_sink);
        std::size_t offset = 0;
        while (offset < prefix) {
            const std::size_t count = std::min<std::size_t>(3, prefix - offset);
            split.feed(std::string_view(input).substr(offset, count));
            offset += count;
        }
        CHECK(whole.position() == split.position());
        if (!(whole.position() == split.position())) {
            std::cerr << "position differed at prefix " << prefix << ": whole="
                      << whole.position().byte << ':' << whole.position().line << ':'
                      << whole.position().column << " split=" << split.position().byte << ':'
                      << split.position().line << ':' << split.position().column << '\n';
            return;
        }
    }
}

void test_bom_splits() {
    const std::string input =
        "\xEF\xBB\xBFISO-10303-21;\r\nHEADER;\r\nENDSEC;\r\nDATA;\r\n#1=A('x');\r\n"
        "ENDSEC;\r\nEND-ISO-10303-21;\r\n";
    const std::string whole = test_support::trace(input);
    CHECK(whole.find("X:") == std::string::npos);
    for (std::size_t split = 0; split <= input.size(); ++split) {
        CHECK(test_support::trace(input, {}, {split}) == whole);
    }
}

void test_long_statement_equivalence() {
    std::string input = "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\n#1=LONG('";
    input.append(4096, 'x');
    input += "',/* a comment */'a\\X2\\00E9\\X0\\b',\"0AFF\",(1,2.5E-3));\n";
    input += "#2=(A('x')B((1,2,3),'y'));\nENDSEC;\nEND-ISO-10303-21;\n";
    const std::string whole = test_support::trace(input);
    CHECK(whole.find("X:") == std::string::npos);
    std::vector<std::size_t> cuts;
    for (std::size_t i = 1; i < input.size(); i += 97) {
        cuts.push_back(i);
    }
    CHECK(test_support::trace(input, {}, cuts) == whole);
}

} // namespace

int main() {
    test_two_way_splits();
    test_one_byte_feeds();
    test_crlf_every_boundary();
    test_random_inputs_are_stable();
    test_position_tracking();
    test_bom_splits();
    test_long_statement_equivalence();

    if (failures != 0) {
        std::cerr << failures << " chunk checks failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "all chunking checks passed\n";
    return EXIT_SUCCESS;
}
