#include "mtfin/parser.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            ++failures;                                                        \
            std::cerr << __FILE__ << ':' << __LINE__                           \
                      << ": CHECK failed: " #condition "\n";                   \
        }                                                                      \
    } while (false)

std::string fingerprint(const mtfin::ParseResult& result) {
    std::ostringstream output;
    output << "status=" << static_cast<int>(result.status) << '\n';
    for (const mtfin::Issue& issue : result.issues) {
        output << "issue=" << static_cast<int>(issue.code) << '@' << issue.offset
               << '/' << static_cast<int>(issue.block) << '\n';
    }
    for (const mtfin::OwnedMessage& message : result.messages) {
        output << "message=" << message.begin_offset << '-' << message.end_offset
               << '/' << static_cast<int>(message.status) << '/'
               << message.flags.block1 << message.flags.block2
               << message.flags.block3 << message.flags.block4
               << message.flags.block5 << '\n';
        output << "1:" << message.block1 << '\n';
        output << "2:" << message.block2 << '\n';
        output << "3:" << message.block3 << '\n';
        output << "5:" << message.block5 << '\n';
        output << "chk:" << message.checksum << '\n';
        for (const mtfin::OwnedField& field : message.fields) {
            output << "f=" << field.offset << '/' << field.tag << '/'
                   << field.qualifier << '/' << field.sequence_depth << '[';
            for (const std::string& subfield : field.subfields) {
                output << subfield << '|';
            }
            output << "]" << field.value << '\n';
        }
    }
    return output.str();
}

const std::string kComplete =
    "{1:F01BANKBEBBAXXX0000000000}\n"
    "{2:I103BANKDEFFXXXXN}\n"
    "{3:{108:MYREF}{121:BLOCK3}}\n"
    "{4:\n"
    ":20:REFERENCE\n"
    ":23B:CRED\n"
    ":32A:251231USD1000,00\n"
    ":50K:/12345678\n"
    "JOHN DOE\n"
    ":16R:GENL\n"
    ":23G:NEWM\n"
    ":16R:SUBS\n"
    ":95P::SELL//US123456789\n"
    ":16S:SUBS\n"
    ":16S:GENL\n"
    ":70E:LINE ONE\n"
    "LINE TWO\n"
    "-}\n"
    "{5:{CHK:1234567890AB}}\n";

void test_empty_and_optional_blocks() {
    mtfin::ParseResult empty = mtfin::parse("");
    CHECK(empty.status == mtfin::StreamStatus::empty);
    CHECK(empty.messages.empty());
    CHECK(empty.issues.empty());

    mtfin::ParseResult whitespace = mtfin::parse(" \r\n\t\n");
    CHECK(whitespace.status == mtfin::StreamStatus::empty);
    CHECK(whitespace.messages.empty());
    CHECK(whitespace.issues.empty());

    const std::string only_required =
        "{1:F01BANKBEBBAXXX0000000000}"
        "{2:I103BANKDEFFXXXXN}"
        "{4:\n:20:REF\n-}";
    mtfin::ParseResult result = mtfin::parse(only_required);
    CHECK(result.status == mtfin::StreamStatus::complete);
    CHECK(result.issues.empty());
    CHECK(result.messages.size() == 1);
    if (result.messages.size() == 1) {
        const mtfin::OwnedMessage& message = result.messages.front();
        CHECK(message.flags.block1);
        CHECK(message.flags.block2);
        CHECK(!message.flags.block3);
        CHECK(message.flags.block4);
        CHECK(!message.flags.block5);
        CHECK(message.status == mtfin::MessageStatus::complete);
        CHECK(message.checksum.empty());
    }
}

void test_complete_message() {
    mtfin::ParseResult result = mtfin::parse(kComplete);
    CHECK(result.status == mtfin::StreamStatus::complete);
    CHECK(result.issues.empty());
    CHECK(result.messages.size() == 1);
    if (result.messages.size() != 1) {
        return;
    }

    const mtfin::OwnedMessage& message = result.messages.front();
    CHECK(message.block1 == "F01BANKBEBBAXXX0000000000");
    CHECK(message.block2 == "I103BANKDEFFXXXXN");
    CHECK(message.block3 == "{108:MYREF}{121:BLOCK3}");
    CHECK(message.block5 == "{CHK:1234567890AB}");
    CHECK(message.checksum == "1234567890AB");
    CHECK(message.flags.required_blocks_present());
    CHECK(message.flags.block3);
    CHECK(message.flags.block5);
    CHECK(message.status == mtfin::MessageStatus::complete);
    CHECK(message.fields.size() == 11);
    if (message.fields.size() < 9) {
        return;
    }

    CHECK(message.fields[0].tag == "20");
    CHECK(message.fields[0].value == "REFERENCE");
    CHECK(message.fields[0].offset ==
          kComplete.find(":20:REFERENCE"));
    CHECK(message.fields[3].tag == "50K");
    CHECK(message.fields[3].value == "/12345678\nJOHN DOE");
    CHECK(message.fields[4].tag == "16R");
    CHECK(message.fields[4].value == "GENL");
    CHECK(message.fields[4].sequence_depth == 1);
    CHECK(message.fields[6].tag == "16R");
    CHECK(message.fields[6].value == "SUBS");
    CHECK(message.fields[6].sequence_depth == 2);
    CHECK(message.fields[7].tag == "95P");
    CHECK(message.fields[7].qualifier == "SELL");
    CHECK(message.fields[7].value == "US123456789");
    CHECK(message.fields[7].subfields.size() == 1);
    CHECK(message.fields[8].tag == "16S");
    CHECK(message.fields[8].sequence_depth == 1);
    CHECK(message.fields[9].tag == "16S");
    CHECK(message.fields[9].sequence_depth == 0);
    CHECK(message.fields[10].value == "LINE ONE\nLINE TWO");
}

void test_subfields_and_crlf() {
    const std::string input =
        "{1:F01X}\r\n"
        "{2:I103X}\r\n"
        "{4:\r\n"
        ":22F::SETR//TRAD//EXTRA\r\n"
        ":20:REF//SUB\r\n"
        "-}\r\n";
    mtfin::ParseResult result = mtfin::parse(input);
    CHECK(result.status == mtfin::StreamStatus::complete);
    CHECK(result.messages.size() == 1);
    if (result.messages.size() != 1) {
        return;
    }
    const auto& fields = result.messages.front().fields;
    CHECK(fields.size() == 2);
    if (fields.size() != 2) {
        return;
    }
    CHECK(fields[0].tag == "22F");
    CHECK(fields[0].qualifier == "SETR");
    CHECK(fields[0].value == "TRAD//EXTRA");
    CHECK(fields[0].subfields.size() == 2);
    CHECK(fields[0].subfields[0] == "TRAD");
    CHECK(fields[0].subfields[1] == "EXTRA");
    CHECK(fields[1].qualifier.empty());
    CHECK(fields[1].subfields.size() == 2);
    CHECK(fields[1].subfields[0] == "REF");
    CHECK(fields[1].subfields[1] == "SUB");
}

void feed_in_chunks(std::string_view input,
                    const std::vector<std::size_t>& chunk_sizes) {
    mtfin::CollectingHandler whole_collector;
    mtfin::Parser whole(whole_collector);
    whole.feed(input);
    whole.finish();

    mtfin::CollectingHandler split_collector;
    mtfin::Parser split(split_collector);
    std::size_t position = 0;
    std::size_t chunk_index = 0;
    while (position < input.size()) {
        std::size_t size = chunk_sizes[chunk_index % chunk_sizes.size()];
        chunk_index++;
        const std::size_t end = std::min(input.size(), position + size);
        split.feed(input.substr(position, end - position));
        position = end;
    }
    split.finish();

    CHECK(fingerprint(whole_collector.result()) ==
          fingerprint(split_collector.result()));
}

void test_chunk_invariance() {
    feed_in_chunks(kComplete, {1});
    feed_in_chunks(kComplete, {2});
    feed_in_chunks(kComplete, {3, 1, 7, 2});

    for (std::size_t split_point = 0; split_point <= kComplete.size();
         ++split_point) {
        mtfin::CollectingHandler whole_collector;
        mtfin::Parser whole(whole_collector);
        whole.feed(kComplete);
        whole.finish();

        mtfin::CollectingHandler split_collector;
        mtfin::Parser split_parser(split_collector);
        split_parser.feed(std::string_view(kComplete).substr(0, split_point));
        split_parser.feed(std::string_view(kComplete).substr(split_point));
        split_parser.finish();
        CHECK(fingerprint(whole_collector.result()) ==
              fingerprint(split_collector.result()));
    }

    const std::string damaged =
        "{1:F01X}{9:BAD}{1:F01Y}{2:I103Y}"
        "{4:\n:16R:GENL\n:20:BAD//TAG\n-}\n"
        "{1:F01Z}{2:I103Z}{4:\n:20:GOOD\n-}\n";
    feed_in_chunks(damaged, {1});
    feed_in_chunks(damaged, {5, 2, 11, 3});

    const std::string inline_recovery =
        "{1:F01X}{2:I103X}{4:\n"
        ":16R:GENL\n:16S:SUBS\n-}{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    feed_in_chunks(inline_recovery, {1});
    feed_in_chunks(inline_recovery, {7, 1, 3, 9});
}

void test_recovery_and_offsets() {
    const std::string input =
        "{1:F01BANKBEBBAXXX0000000000}\n"
        "{9:ILLEGAL}\n"
        "{1:F01RECOVEREDXXX0000000000}\n"
        "{2:I103BANKDEFFXXXXN}\n"
        "{4:\n:20:GOOD\n-}\n";
    mtfin::ParseResult result = mtfin::parse(input);
    CHECK(result.status == mtfin::StreamStatus::recovered);
    CHECK(result.messages.size() == 2);
    CHECK(!result.issues.empty());
    if (!result.issues.empty()) {
        CHECK(result.issues.front().code ==
              mtfin::ErrorCode::illegal_block_number);
        CHECK(result.issues.front().offset == input.find('9'));
    }
    if (result.messages.size() == 2) {
        CHECK(result.messages[0].status == mtfin::MessageStatus::aborted);
        CHECK(result.messages[1].status == mtfin::MessageStatus::complete);
        CHECK(result.messages[1].block1 == "F01RECOVEREDXXX0000000000");
    }

    const std::string bad_tag =
        "{1:F01X}{2:I103X}{4:\n:20:A\n:1X:B\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult tag_result = mtfin::parse(bad_tag);
    CHECK(tag_result.status == mtfin::StreamStatus::recovered);
    CHECK(!tag_result.issues.empty());
    if (!tag_result.issues.empty()) {
        CHECK(tag_result.issues.front().code == mtfin::ErrorCode::illegal_tag);
        CHECK(tag_result.issues.front().offset == bad_tag.find(":1X:"));
    }
    CHECK(tag_result.messages.size() == 2);
    if (tag_result.messages.size() == 2) {
        CHECK(tag_result.messages[0].fields.size() == 1);
        CHECK(tag_result.messages[1].status == mtfin::MessageStatus::complete);
    }
}

void test_brace_and_sequence_errors() {
    const std::string brace =
        "{1:F01X}{2:I103X}{4:\n:20:A\n}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult brace_result = mtfin::parse(brace);
    CHECK(brace_result.status == mtfin::StreamStatus::recovered);
    CHECK(!brace_result.issues.empty());
    if (!brace_result.issues.empty()) {
        CHECK(brace_result.issues.front().code ==
              mtfin::ErrorCode::brace_mismatch);
        CHECK(brace_result.issues.front().offset == brace.find("}\n"));
    }

    const std::string unclosed =
        "{1:F01X}{2:I103X}{4:\n:16R:GENL\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult unclosed_result = mtfin::parse(unclosed);
    CHECK(unclosed_result.status == mtfin::StreamStatus::recovered);
    CHECK(!unclosed_result.issues.empty());
    if (!unclosed_result.issues.empty()) {
        CHECK(unclosed_result.issues.front().code ==
              mtfin::ErrorCode::unclosed_sequence);
        CHECK(unclosed_result.issues.front().offset == unclosed.find("-}"));
    }

    const std::string mismatch =
        "{1:F01X}{2:I103X}{4:\n"
        ":16R:GENL\n:16S:SUBS\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult mismatch_result = mtfin::parse(mismatch);
    CHECK(mismatch_result.status == mtfin::StreamStatus::recovered);
    CHECK(!mismatch_result.issues.empty());
    if (!mismatch_result.issues.empty()) {
        CHECK(mismatch_result.issues.front().code ==
              mtfin::ErrorCode::sequence_mismatch);
        CHECK(mismatch_result.issues.front().offset ==
              mismatch.find(":16S:SUBS"));
    }

    const std::string orphan =
        "{1:F01X}{2:I103X}{4:\nORPHAN\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult orphan_result = mtfin::parse(orphan);
    CHECK(orphan_result.status == mtfin::StreamStatus::recovered);
    CHECK(!orphan_result.issues.empty());
    if (!orphan_result.issues.empty()) {
        CHECK(orphan_result.issues.front().code ==
              mtfin::ErrorCode::continuation_without_field);
        CHECK(orphan_result.issues.front().offset == orphan.find("ORPHAN"));
    }

    const std::string field_brace =
        "{1:F01X}{2:I103X}{4:\n:20:A{B\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult field_brace_result = mtfin::parse(field_brace);
    CHECK(field_brace_result.status == mtfin::StreamStatus::recovered);
    CHECK(!field_brace_result.issues.empty());
    if (!field_brace_result.issues.empty()) {
        CHECK(field_brace_result.issues.front().code ==
              mtfin::ErrorCode::brace_mismatch);
        CHECK(field_brace_result.issues.front().offset ==
              field_brace.find("A{") + 1);
    }

    const std::string inline_recovery =
        "{1:F01X}{2:I103X}{4:\n"
        ":16R:GENL\n:16S:SUBS\n-}{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult inline_result = mtfin::parse(inline_recovery);
    CHECK(inline_result.status == mtfin::StreamStatus::recovered);
    CHECK(inline_result.messages.size() == 2);
    if (inline_result.messages.size() == 2) {
        CHECK(inline_result.messages[0].status ==
              mtfin::MessageStatus::aborted);
        CHECK(inline_result.messages[1].status ==
              mtfin::MessageStatus::complete);
        CHECK(inline_result.messages[1].block1 == "F01Y");
    }
}

void test_trailer_validation() {
    const std::string missing =
        "{1:F01X}{2:I103X}{4:\n:20:A\n-}{5:{XYZ:ABC}}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult missing_result = mtfin::parse(missing);
    CHECK(missing_result.status == mtfin::StreamStatus::recovered);
    CHECK(!missing_result.issues.empty());
    if (!missing_result.issues.empty()) {
        CHECK(missing_result.issues.front().code ==
              mtfin::ErrorCode::missing_checksum);
        CHECK(missing_result.issues.front().offset == missing.find("{5:"));
    }

    const std::string invalid =
        "{1:F01X}{2:I103X}{4:\n:20:A\n-}{5:{CHK:XYZ}}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult invalid_result = mtfin::parse(invalid);
    CHECK(invalid_result.status == mtfin::StreamStatus::recovered);
    CHECK(!invalid_result.issues.empty());
    if (!invalid_result.issues.empty()) {
        CHECK(invalid_result.issues.front().code ==
              mtfin::ErrorCode::invalid_checksum);
        CHECK(invalid_result.issues.front().offset ==
              invalid.find("XYZ"));
    }

    const std::string lower =
        "{1:F01X}{2:I103X}{4:\n:20:A\n-}{5:{CHK:abcdef123456}}\n";
    mtfin::ParseResult lower_result = mtfin::parse(lower);
    CHECK(lower_result.status == mtfin::StreamStatus::complete);
    CHECK(lower_result.messages.size() == 1);
    if (lower_result.messages.size() == 1) {
        CHECK(lower_result.messages.front().checksum == "abcdef123456");
    }
}

void test_truncation_and_incomplete() {
    const std::string truncated = "{1:F01BANKBEBBAXXX0000000000}\n{2:I103X";
    mtfin::ParseResult truncated_result = mtfin::parse(truncated);
    CHECK(truncated_result.status == mtfin::StreamStatus::truncated);
    CHECK(!truncated_result.issues.empty());
    if (!truncated_result.issues.empty()) {
        CHECK(truncated_result.issues.front().code ==
              mtfin::ErrorCode::truncated_message);
        CHECK(truncated_result.issues.front().offset == truncated.size());
    }
    CHECK(truncated_result.messages.size() == 1);
    if (truncated_result.messages.size() == 1) {
        CHECK(truncated_result.messages.front().status ==
              mtfin::MessageStatus::aborted);
    }

    const std::string missing_required =
        "{1:F01BANKBEBBAXXX0000000000}\n{2:I103X}\n";
    mtfin::ParseResult incomplete_result = mtfin::parse(missing_required);
    CHECK(incomplete_result.status == mtfin::StreamStatus::incomplete);
    CHECK(!incomplete_result.issues.empty());
    if (!incomplete_result.issues.empty()) {
        CHECK(incomplete_result.issues.front().code ==
              mtfin::ErrorCode::missing_required_block);
        CHECK(incomplete_result.issues.front().offset ==
              missing_required.size());
    }
    CHECK(incomplete_result.messages.size() == 1);
    if (incomplete_result.messages.size() == 1) {
        CHECK(incomplete_result.messages.front().status ==
              mtfin::MessageStatus::missing_required_blocks);
    }

    const std::string incomplete_block4 =
        "{1:F01X}{2:I103X}{4:\n:20:PARTIAL\n";
    mtfin::ParseResult incomplete_block4_result =
        mtfin::parse(incomplete_block4);
    CHECK(incomplete_block4_result.status == mtfin::StreamStatus::truncated);
    CHECK(incomplete_block4_result.messages.size() == 1);
    if (incomplete_block4_result.messages.size() == 1) {
        CHECK(incomplete_block4_result.messages.front().fields.empty());
    }
}

void test_block_order_and_tag_rules() {
    const std::string bad_order =
        "{1:F01X}{4:\n:20:A\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult order_result = mtfin::parse(bad_order);
    CHECK(order_result.status == mtfin::StreamStatus::recovered);
    CHECK(!order_result.issues.empty());
    if (!order_result.issues.empty()) {
        CHECK(order_result.issues.front().code ==
              mtfin::ErrorCode::illegal_block_order);
        CHECK(order_result.issues.front().offset == bad_order.find("{4:"));
    }

    const std::string bad_qualifier =
        "{1:F01X}{2:I103X}{4:\n:95P::TOOLONG//X\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult qualifier_result = mtfin::parse(bad_qualifier);
    CHECK(qualifier_result.status == mtfin::StreamStatus::recovered);
    CHECK(!qualifier_result.issues.empty());
    if (!qualifier_result.issues.empty()) {
        CHECK(qualifier_result.issues.front().code ==
              mtfin::ErrorCode::illegal_tag);
        CHECK(qualifier_result.issues.front().offset ==
              bad_qualifier.find(":95P:"));
    }

    const std::string depth =
        "{1:F01X}{2:I103X}{4:\n:16R:A\n:16R:B\n-}\n";
    mtfin::Options options;
    options.max_sequence_depth = 1;
    mtfin::ParseResult depth_result = mtfin::parse(depth, options);
    CHECK(!depth_result.issues.empty());
    if (!depth_result.issues.empty()) {
        CHECK(depth_result.issues.front().code ==
              mtfin::ErrorCode::sequence_depth_exceeded);
        CHECK(depth_result.issues.front().offset == depth.find(":16R:B"));
    }
}

void test_events_are_streamed() {
    std::vector<mtfin::EventKind> kinds;
    mtfin::CallbackHandler handler(
        [&](const mtfin::Event& event) { kinds.push_back(event.kind); });
    mtfin::Parser parser(handler);
    for (char byte : kComplete) {
        parser.feed(std::string_view(&byte, 1));
    }
    parser.finish();

    CHECK(!kinds.empty());
    if (!kinds.empty()) {
        CHECK(kinds.front() == mtfin::EventKind::message_begin);
        CHECK(kinds.back() == mtfin::EventKind::stream_end);
    }
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::block1) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::block2) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::block3) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::block4_begin) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::field) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(),
                    mtfin::EventKind::sequence_begin) != kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(),
                    mtfin::EventKind::sequence_end) != kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::block4_end) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::block5) !=
          kinds.end());
    CHECK(std::find(kinds.begin(), kinds.end(), mtfin::EventKind::message_end) !=
          kinds.end());
    CHECK(parser.bytes_consumed() == kComplete.size());
}

void test_resource_limits() {
    mtfin::Options options;
    options.max_field_size = 8;
    const std::string input =
        "{1:F01X}{2:I103X}{4:\n:20:0123456789\n-}\n"
        "{1:F01Y}{2:I103Y}{4:\n:20:Y\n-}\n";
    mtfin::ParseResult result = mtfin::parse(input, options);
    CHECK(result.status == mtfin::StreamStatus::recovered);
    CHECK(!result.issues.empty());
    if (!result.issues.empty()) {
        CHECK(result.issues.front().code == mtfin::ErrorCode::resource_limit);
    }

    mtfin::Options line_options;
    line_options.max_line_size = 8;
    const std::string long_line =
        "{1:F01X}{2:I103X}{4:\n:20:0123456789\n-}\n";
    mtfin::ParseResult line_result = mtfin::parse(long_line, line_options);
    CHECK(!line_result.issues.empty());
    if (!line_result.issues.empty()) {
        CHECK(line_result.issues.front().code ==
              mtfin::ErrorCode::resource_limit);
        CHECK(line_result.issues.front().offset ==
              long_line.find(":20:") + 8);
    }
}

void test_header_and_optional_blocks() {
    const std::string input =
        "{1:F01X}{2:I103X}{3:{108:ONE}{121:TWO}}"
        "{4:\n:20:X\n-}";
    mtfin::ParseResult result = mtfin::parse(input);
    CHECK(result.status == mtfin::StreamStatus::complete);
    CHECK(result.messages.size() == 1);
    if (result.messages.size() == 1) {
        const mtfin::OwnedMessage& message = result.messages.front();
        CHECK(message.block1 == "F01X");
        CHECK(message.block2 == "I103X");
        CHECK(message.block3 == "{108:ONE}{121:TWO}");
        CHECK(message.block5.empty());
        CHECK(!message.flags.block5);
    }

    const std::string bad_header =
        "{1:F{01}{2:I103X}{4:\n:20:X\n-}";
    mtfin::ParseResult bad_result = mtfin::parse(bad_header);
    CHECK(!bad_result.issues.empty());
    if (!bad_result.issues.empty()) {
        CHECK(bad_result.issues.front().code ==
              mtfin::ErrorCode::brace_mismatch);
        CHECK(bad_result.issues.front().offset == bad_header.find('{', 3));
    }
}

}  // namespace

int main() {
    test_empty_and_optional_blocks();
    test_complete_message();
    test_subfields_and_crlf();
    test_chunk_invariance();
    test_recovery_and_offsets();
    test_brace_and_sequence_errors();
    test_trailer_validation();
    test_truncation_and_incomplete();
    test_block_order_and_tag_rules();
    test_events_are_streamed();
    test_resource_limits();
    test_header_and_optional_blocks();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all mtfin tests passed\n";
    return 0;
}
