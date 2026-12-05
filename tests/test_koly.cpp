#include "test_framework.hpp"
#include "samples.hpp"

#include "udif_guard/udif_guard.hpp"

using namespace udif_guard;
using namespace dmgtest;

TEST_CASE(koly_parses_canonical_512_byte_trailer) {
    Bytes image = build_valid_basic();
    const KolyTrailer koly = read_koly_trailer(image.data(), image.size());

    CHECK(koly.present);
    CHECK_EQ(koly.magic, kKolyMagic);
    CHECK_EQ(koly.version, 4u);
    CHECK_EQ(koly.header_size, 512u);
    CHECK_EQ(koly.trailer_offset, image.size() - 512);
    CHECK_EQ(koly.data_fork_offset, 0ULL);
    CHECK_EQ(koly.data_fork_length, 2432ULL);
    CHECK_EQ(koly.xml_offset, 2432ULL);
    CHECK(koly.xml_length > 100);
    CHECK_EQ(koly.sector_count, 44ULL);
    CHECK_EQ(koly.reserved1, 44ULL);
}

TEST_CASE(koly_rejects_images_shorter_than_trailer) {
    Bytes tiny(128, 0xAB);
    const KolyTrailer koly = read_koly_trailer(tiny.data(), tiny.size());
    CHECK(!koly.present);

    AuditReport report = audit_image(tiny);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::ImageTooSmall));
}

TEST_CASE(koly_bad_magic_is_fatal) {
    Bytes image = build_sample("mal_koly_bad_magic");
    AuditReport report = audit_image(image);
    CHECK(!report.safe);
    const Finding* finding = report.find(FindingCode::KolyBadMagic);
    CHECK(finding != nullptr);
    CHECK_EQ(finding->severity, Severity::Error);
}

TEST_CASE(koly_bad_version_is_rejected) {
    Bytes image = build_sample("mal_koly_bad_version");
    AuditReport report = audit_image(image);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::KolyBadVersion));
}

TEST_CASE(koly_bad_header_size_is_flagged) {
    Bytes image = build_sample("mal_koly_bad_header_size");
    AuditReport report = audit_image(image);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::KolyBadHeaderSize));
}

TEST_CASE(koly_data_fork_uint64_overflow_is_detected) {
    Bytes image = build_sample("mal_koly_overflow");
    AuditReport report = audit_image(image);
    CHECK(!report.safe);
    const Finding* finding = report.find(FindingCode::RangeAddOverflow);
    CHECK(finding != nullptr);
    CHECK(finding->message.find("DataFork") != std::string::npos);
}

TEST_CASE(koly_xml_range_crossing_trailer_start_is_detected) {
    Bytes image = build_sample("mal_koly_beyond_trailer");
    AuditReport report = audit_image(image);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::RangeBeyondTrailer));
    const Finding* finding = report.find(FindingCode::RangeBeyondTrailer);
    CHECK(finding->message.find("XmlMetadata") != std::string::npos);
}

TEST_CASE(koly_data_fork_xml_overlap_is_detected) {
    Bytes image = build_sample("mal_forks_overlap");
    AuditReport report = audit_image(image);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::ForksOverlap));
}

TEST_CASE(koly_ranges_abutting_trailer_and_each_other_pass) {
    Bytes image = build_valid_basic();
    AuditOptions options = options_profile("tight");
    AuditReport report = audit_image(image, options);
    CHECK(report.safe);
    CHECK(!report.has(FindingCode::RangeAddOverflow));
    CHECK(!report.has(FindingCode::RangeBeyondTrailer));
    CHECK(!report.has(FindingCode::ForksOverlap));
    // DataFork ends exactly where XML begins; XML ends exactly at trailer.
    const KolyTrailer& koly = report.koly;
    CHECK_EQ(koly.data_fork_offset + koly.data_fork_length, koly.xml_offset);
    CHECK_EQ(koly.xml_offset + koly.xml_length, koly.trailer_offset);
}

TEST_CASE(koly_null_buffer_with_nonzero_size_is_reported) {
    AuditReport report = audit_image(nullptr, 16);
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::NullImageBuffer));
}
