#include "test_helpers.hpp"

using namespace openexr_guard;
using namespace exrgen;
using namespace ogtest;

TEST_CASE(attribute_name_without_nul_is_detected) {
    Writer out;
    out.magicVersion(2);
    const char name[] = "channels"; // intentionally no terminator
    out.raw(name, sizeof(name) - 1);
    out.u8(0x01);
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::AttributeNameNotTerminated));
    OG_CHECK(!report.accepted());
}

TEST_CASE(attribute_type_without_nul_is_detected) {
    Writer out;
    out.magicVersion(2);
    out.cstr("compression");
    const char type[] = "compression";
    out.raw(type, sizeof(type) - 1); // no NUL, file ends here
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::AttributeTypeNotTerminated));
    OG_CHECK(!report.accepted());
}

TEST_CASE(attribute_declared_length_out_of_bounds_is_detected) {
    Writer out;
    out.magicVersion(2);
    out.cstr("compression");
    out.cstr("compression");
    out.i32(1000); // declares far more than the file contains
    out.u8(0);
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::AttributeLengthOutOfBounds));
    OG_CHECK(!report.accepted());
}

TEST_CASE(attribute_negative_length_is_detected) {
    Writer out;
    out.magicVersion(2);
    out.cstr("dataWindow");
    out.cstr("box2i");
    out.i32(-1);
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::AttributeLengthNegative));
    OG_CHECK(!report.accepted());
}

TEST_CASE(duplicate_attributes_are_rejected) {
    Writer header;
    writeCommonAttributes(header, CommonHeaderOptions{});
    header.attribute("compression", "compression", byteValue(1)); // duplicate
    header.endHeader();

    Writer out;
    out.magicVersion(2);
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::DuplicateAttribute));
    OG_CHECK(countCode(report, Code::DuplicateAttribute) >= 1);
    OG_CHECK(!report.accepted());
}

TEST_CASE(long_attribute_name_requires_long_names_flag) {
    const std::string longName =
        "a_very_long_custom_attribute_name_for_testing_0123456789";
    OG_REQUIRE(longName.size() > 31);

    ScanlineSampleOptions options;
    options.extraAttributes.push_back(
        {longName, "string", stringValue("x")});

    BuiltFile withoutFlag = buildScanlineSample(options);
    Report flagged = scanBytes(withoutFlag.bytes);
    const Finding* warning =
        findCode(flagged, Code::LongAttributeNameWithoutFlag);
    OG_REQUIRE(warning != nullptr);
    OG_CHECK_EQ(warning->severity, Severity::Warning);
    OG_CHECK_EQ(flagged.errorCount(), 0u); // warning only, file otherwise valid

    options.versionFlags = kFlagLongNames;
    BuiltFile withFlag = buildScanlineSample(options);
    Report clean = scanBytes(withFlag.bytes);
    OG_CHECK_EQ(countCode(clean, Code::LongAttributeNameWithoutFlag), 0);
    expectClean(clean);
}

TEST_CASE(invalid_channel_pixel_type_is_rejected) {
    ScanlineSampleOptions options;
    options.channels = {{"R", 7}, {"G", 1}}; // pixel type 7 undefined
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::InvalidChannelList));
    OG_CHECK(!report.accepted());
}

TEST_CASE(non_positive_channel_sampling_is_rejected) {
    ScanlineSampleOptions options;
    options.channels = {{"R", 1, 0, 1}};
    BuiltFile sample = buildScanlineSample(options);
    Report report = scanBytes(sample.bytes);
    OG_CHECK(report.hasCode(Code::InvalidChannelList));
    OG_CHECK(!report.accepted());
}

TEST_CASE(attribute_count_limit_is_enforced) {
    BuiltFile sample = buildScanlineSample(ScanlineSampleOptions{});
    Config config;
    config.maxAttributeCount = 2;
    Report report = scanBytes(sample.bytes, config);
    OG_CHECK(report.hasCode(Code::TooManyAttributes));
    OG_CHECK(!report.accepted());
}

TEST_CASE(missing_required_window_attributes_are_reported) {
    Writer out;
    out.magicVersion(2);
    Writer header;
    header.attribute("channels", "chlist",
                     channelListValue({{"R", 1}}));
    header.attribute("compression", "compression", byteValue(0));
    // no dataWindow / displayWindow
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::MissingRequiredAttribute));
    OG_CHECK(!report.accepted());
}

TEST_CASE(malformed_box2i_value_size_is_reported) {
    Writer out;
    out.magicVersion(2);
    Writer header;
    header.attribute("channels", "chlist",
                    channelListValue({{"R", 1}}));
    header.attribute("compression", "compression", byteValue(0));
    header.attribute("displayWindow", "box2i", box2i(0, 0, 3, 2));
    header.attribute("dataWindow", "box2i", intValue(0)); // only 4 bytes
    header.endHeader();
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    Report report = scanBytes(out.take());
    OG_CHECK(report.hasCode(Code::AttributeValueSizeMismatch));
    OG_CHECK(!report.accepted());
}
