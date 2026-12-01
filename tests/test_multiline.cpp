#include "minitest.hpp"
#include "test_util.hpp"

#include <string>
#include <vector>

using namespace tailer;
using namespace testutil;

namespace {

std::vector<ParsedEvent> feedChunked(LineParser& parser, const std::string& data,
                                     std::size_t chunkSize, std::uint64_t nowMs) {
    std::vector<ParsedEvent> all;
    std::size_t offset = 0;
    while (offset < data.size()) {
        std::size_t n = std::min(chunkSize, data.size() - offset);
        auto events = parser.feed(data.data() + offset, n, offset, nowMs);
        for (auto& e : events) all.push_back(std::move(e));
        offset += n;
    }
    auto tail = parser.flush(nowMs);
    for (auto& e : tail) all.push_back(std::move(e));
    return all;
}

const char* kStackTraceLog =
    "2026-12-02 10:00:00 ERROR com.example.Service - request failed\n"
    "    at com.example.Foo.bar(Foo.java:42)\n"
    "    at com.example.Baz.qux(Baz.java:7)\n"
    "Caused by: java.io.IOException: disk full\n"
    "    at java.io.FileOutputStream.write(FileOutputStream.java:100)\n"
    "2026-12-02 10:00:01 INFO com.example.Service - recovered\n";

}  // namespace

TEST(MultilineStackMergesAcrossTinyChunks) {
    for (std::size_t chunk : {1U, 2U, 3U, 7U, 64U}) {
        ParserConfig cfg = stackParserConfig();
        LineParser parser(cfg);
        std::vector<ParsedEvent> events =
            feedChunked(parser, kStackTraceLog, chunk, 0);
        CHECK_EQ(events.size(), 2U);

        std::string expectedFirst =
            "2026-12-02 10:00:00 ERROR com.example.Service - request failed\n"
            "    at com.example.Foo.bar(Foo.java:42)\n"
            "    at com.example.Baz.qux(Baz.java:7)\n"
            "Caused by: java.io.IOException: disk full\n"
            "    at java.io.FileOutputStream.write(FileOutputStream.java:100)";
        CHECK_STR_EQ(events[0].text, expectedFirst);
        CHECK_EQ(events[0].lineCount, 5U);
        CHECK_EQ(events[0].startOffset, 0U);

        std::size_t secondStart = std::string(kStackTraceLog).find(
            "2026-12-02 10:00:01 INFO");
        CHECK_EQ(events[0].endOffset, secondStart);

        CHECK_STR_EQ(events[1].text,
                     "2026-12-02 10:00:01 INFO com.example.Service - recovered");
        CHECK_EQ(events[1].lineCount, 1U);
        CHECK_EQ(events[1].startOffset, secondStart);
        CHECK_EQ(events[1].endOffset, std::string(kStackTraceLog).size());
    }
}

TEST(MultilineContinuationAcrossFeeds) {
    ParserConfig cfg = stackParserConfig();
    cfg.flushTimeoutMs = 100000;  // never timeout in this test
    LineParser parser(cfg);

    const std::string part1 =
        "2026-12-02 10:00:00 ERROR boom\n"
        "    at First.frame(First.java:1)\n";
    auto e1 = parser.feed(part1.data(), part1.size(), 0, 0);
    CHECK(e1.empty());
    CHECK(parser.hasPending());

    const std::string part2 =
        "    at Second.frame(Second.java:2)\n"
        "Caused by: root cause\n"
        "    at Third.frame(Third.java:3)\n"
        "2026-12-02 10:00:01 INFO next\n";
    std::vector<ParsedEvent> events;
    auto e2 = parser.feed(part2.data(), part2.size(), part1.size(), 10);
    for (auto& e : e2) events.push_back(std::move(e));
    // The arrival of the next timestamp line closes the stack event.
    CHECK_EQ(events.size(), 1U);
    CHECK_STR_EQ(events[0].text,
                 "2026-12-02 10:00:00 ERROR boom\n"
                 "    at First.frame(First.java:1)\n"
                 "    at Second.frame(Second.java:2)\n"
                 "Caused by: root cause\n"
                 "    at Third.frame(Third.java:3)");
    CHECK_EQ(events[0].lineCount, 5U);
    CHECK_EQ(events[0].endOffset, part1.size() + part2.find("2026-12-02 10:00:01"));

    auto tail = parser.flush(10);
    CHECK_EQ(tail.size(), 1U);
    CHECK_STR_EQ(tail[0].text, "2026-12-02 10:00:01 INFO next");
    CHECK_EQ(tail[0].endOffset, part1.size() + part2.size());
}

TEST(FlushTimeoutForTrailingAndPartialLines) {
    ParserConfig cfg = stackParserConfig(1u << 20, 1000);
    LineParser parser(cfg);

    const std::string header = "2026-12-02 10:00:00 INFO quiet event\n";
    auto fed = parser.feed(header.data(), header.size(), 0, 0);
    CHECK(fed.empty());
    CHECK(parser.tick(999).empty());
    auto timed = parser.tick(1000);
    CHECK_EQ(timed.size(), 1U);
    CHECK_STR_EQ(timed[0].text, "2026-12-02 10:00:00 INFO quiet event");
    CHECK_EQ(timed[0].endOffset, header.size());
    CHECK(!parser.hasPending());

    // Unterminated partial line is force-flushed after the timeout.
    LineParser partialParser(cfg);
    const std::string partial = "2026-12-02 10:00:00 PARTIAL no newline yet";
    partialParser.feed(partial.data(), partial.size(), 0, 50);
    CHECK(partialParser.tick(50 + 999).empty());
    auto flushed = partialParser.tick(50 + 1000);
    CHECK_EQ(flushed.size(), 1U);
    CHECK_STR_EQ(flushed[0].text, partial);
    CHECK_EQ(flushed[0].endOffset, partial.size());

    // Completed event plus an unterminated continuation fragment flush as one.
    LineParser mergedParser(cfg);
    const std::string pending =
        "2026-12-02 10:00:00 ERROR crash\n    at com.example.Deep";
    mergedParser.feed(pending.data(), pending.size(), 0, 0);
    auto merged = mergedParser.tick(1000);
    CHECK_EQ(merged.size(), 1U);
    CHECK_STR_EQ(merged[0].text,
                 "2026-12-02 10:00:00 ERROR crash\n    at com.example.Deep");
    CHECK_EQ(merged[0].lineCount, 2U);
}

TEST(MaxEventBytesForcesBoundariesAndCutsOversizedLine) {
    ParserConfig cfg = stackParserConfig(48, 100000);
    LineParser parser(cfg);

    std::string log;
    log += "2026-12-02 10:00:00 ERROR start\n";  // 35 bytes
    for (int i = 0; i < 8; ++i) {
        log += "    at frame-number-";
        log += std::to_string(i);
        log += "\n";  // ~20 bytes each
    }
    log += "2026-12-02 10:00:01 INFO end\n";

    auto events = feedChunked(parser, log, 5, 0);
    CHECK(events.size() >= 2U);
    for (const ParsedEvent& e : events) {
        CHECK(e.text.size() <= 48U);
    }
    // Every unique frame payload survives somewhere (no line content loss).
    std::string joined;
    for (const ParsedEvent& e : events) {
        joined += e.text;
        joined += '\n';
    }
    for (int i = 0; i < 8; ++i) {
        CHECK(joined.find("frame-number-" + std::to_string(i)) != std::string::npos);
    }
    // Offsets always cover the whole input exactly.
    CHECK_EQ(events.back().endOffset, log.size());

    // A single oversized physical line is hard-cut to the cap and flagged.
    LineParser bigParser(stackParserConfig(64, 100000));
    const std::string giant(200, 'Z');
    const std::string bigLine = "2026-12-02 10:00:00 " + giant + "\n";
    auto bigEvents = feedChunked(bigParser, bigLine, 32, 0);
    CHECK_EQ(bigEvents.size(), 1U);
    CHECK_EQ(bigEvents[0].text.size(), 64U);
    CHECK(bigEvents[0].truncated);
    CHECK_EQ(bigEvents[0].endOffset, bigLine.size());
}

TEST(DefaultFirstLineMatcher) {
    CHECK(defaultIsFirstLine("2026-12-02 10:00:00 something"));
    CHECK(defaultIsFirstLine("2026-12-02T10:00:00.123Z something"));
    CHECK(!defaultIsFirstLine("    at com.example.Foo.bar(Foo.java:1)"));
    CHECK(!defaultIsFirstLine("Caused by: x"));
    CHECK(!defaultIsFirstLine("not a timestamp line"));
    CHECK(!defaultIsFirstLine("2026-99-99 99:99:99 x"));
}
