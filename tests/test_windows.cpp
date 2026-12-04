#include "test_helpers.hpp"

#include <limits>

using namespace openexr_guard;
using namespace exrgen;
using namespace ogtest;

TEST_CASE(reversed_data_window_is_rejected) {
    ScanlineSampleOptions options;
    options.xMin = 5;
    options.xMax = 1; // reversed
    options.emitTableAndChunks = false;
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::WindowReversed));
    OG_CHECK(countCode(report, Code::WindowReversed) >= 1);
    OG_CHECK(!report.accepted());
}

TEST_CASE(full_int32_range_area_overflow_is_detected) {
    ScanlineSampleOptions options;
    options.xMin = std::numeric_limits<std::int32_t>::min();
    options.xMax = std::numeric_limits<std::int32_t>::max();
    options.yMin = std::numeric_limits<std::int32_t>::min();
    options.yMax = std::numeric_limits<std::int32_t>::max();
    options.emitTableAndChunks = false;
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::PixelAreaOverflow));
    OG_CHECK(!report.accepted());
    OG_REQUIRE(report.parts.size() == 1u);
    OG_CHECK(report.parts[0].pixelAreaOverflow);
}

TEST_CASE(large_but_finite_area_hits_policy_limit) {
    ScanlineSampleOptions options;
    options.xMin = 0;
    options.yMin = 0;
    options.xMax = 99999;
    options.yMax = 99999; // 10^10 pixels
    options.emitTableAndChunks = false;
    BuiltFile sample = buildScanlineSample(options);
    Config config;
    config.maxPixelCount = 1'000'000;
    Report report = scanBytes(sample.bytes, config);
    OG_CHECK(report.hasCode(Code::PixelAreaLimitExceeded));
    OG_CHECK(!report.accepted());
}

TEST_CASE(display_window_reversed_is_detected) {
    Writer out;
    out.magicVersion(2);
    Writer header;
    header.attribute("channels", "chlist", channelListValue({{"R", 1}}));
    header.attribute("compression", "compression", byteValue(0));
    header.attribute("dataWindow", "box2i", box2i(0, 0, 3, 2));
    header.attribute("displayWindow", "box2i", box2i(10, 10, 0, 0));
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::WindowReversed));
    OG_CHECK(!report.accepted());
}

TEST_CASE(data_window_outside_display_warns) {
    Writer out;
    out.magicVersion(2);
    Writer header;
    header.attribute("channels", "chlist", channelListValue({{"R", 1}}));
    header.attribute("compression", "compression", byteValue(0));
    header.attribute("dataWindow", "box2i", box2i(0, 0, 9, 9));
    header.attribute("displayWindow", "box2i", box2i(2, 2, 7, 7));
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    Report report = scanBytes(out.take());
    const Finding* finding =
        findCode(report, Code::DataWindowOutsideDisplay);
    OG_REQUIRE(finding != nullptr);
    OG_CHECK_EQ(finding->severity, Severity::Warning);
}

TEST_CASE(window_span_arithmetic_is_overflow_safe) {
    // xMin=INT_MIN, xMax=-1 -> span 2^31; no area multiplication here.
    ScanlineSampleOptions options;
    options.xMin = std::numeric_limits<std::int32_t>::min();
    options.xMax = -1;
    options.yMin = 0;
    options.yMax = 0;
    options.emitTableAndChunks = false;
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_REQUIRE(report.parts.size() == 1u);
    OG_CHECK_EQ(report.parts[0].width, 2147483648ull);
    OG_CHECK(!report.hasCode(Code::PixelAreaOverflow));
}
