#include "hevc_guard/hevc_guard.hpp"
#include "nalu.hpp"
#include "scenarios.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <vector>

using namespace hevc_guard;

HG_TEST(nalu_scanner_detects_three_and_four_byte_start_codes) {
    const std::vector<std::uint8_t> stream = {
        0x00, 0x00, 0x01, 0x42, 0x01, 0xAA,  // 3-byte start, NALU type 33
        0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xBB,  // 4-byte start, IDR
    };
    const auto codes = hevc_guard::detail::scanStartCodes(
        stream.data(), stream.size());
    HG_CHECK_EQ(codes.size(), 2u);
    HG_CHECK_EQ(codes[0].offset, 0u);
    HG_CHECK_EQ(codes[0].length, 3u);
    HG_CHECK_EQ(codes[1].offset, 6u);
    HG_CHECK_EQ(codes[1].length, 4u);
}

HG_TEST(nalu_header_fields_decode_big_endian) {
    const std::vector<std::uint8_t> stream = {
        0x00, 0x00, 0x00, 0x01,
        0x42, 0x01,  // SPS: forbidden=0 type=33 layer=0 tid+1=1
        0x00,
    };
    const AnalysisResult result = analyzeAnnexB(stream);
    HG_CHECK_EQ(result.nalus.size(), 1u);
    const NaluRecord& nalu = result.nalus[0];
    HG_CHECK(nalu.headerPresent);
    HG_CHECK_EQ(nalu.forbiddenZeroBit, 0);
    HG_CHECK_EQ(nalu.nalUnitType, 33);
    HG_CHECK_EQ(nalu.nuhLayerId, 0);
    HG_CHECK_EQ(nalu.nuhTemporalIdPlus1, 1);
}

HG_TEST(nalu_header_layer_and_temporal_fields) {
    // byte0 = 0x43: type 33 (0x21<<1 = 0x42) plus layer_id MSB = 1.
    // byte1 = 0b00001_110? layer low5 = 1 -> 0x08; tid+1 = 6 -> 0x06;
    // byte1 = (1 << 3) | 6 = 0x0E. layer_id = (1<<5)|1 = 33.
    const std::vector<std::uint8_t> stream = {
        0x00, 0x00, 0x01, 0x43, 0x0E, 0x10};
    const AnalysisResult result = analyzeAnnexB(stream);
    HG_CHECK_EQ(result.nalus.size(), 1u);
    HG_CHECK_EQ(result.nalus[0].nuhLayerId, 33);
    HG_CHECK_EQ(result.nalus[0].nuhTemporalIdPlus1, 6);
    HG_CHECK(result.has(FindingCode::NonBaseLayerId));
    HG_CHECK(!result.has(FindingCode::InvalidTemporalId));
}

HG_TEST(nalu_forbidden_zero_bit_is_flagged) {
    const AnalysisResult result = analyzeAnnexB(hgscenario::forbiddenZeroBitStream());
    HG_CHECK(result.has(FindingCode::ForbiddenZeroBit));
    const Finding* finding = result.first(FindingCode::ForbiddenZeroBit);
    HG_CHECK(finding != nullptr);
    HG_CHECK_EQ(finding->naluType, 33);
}

HG_TEST(nalu_temporal_id_plus1_zero_is_flagged) {
    const AnalysisResult result = analyzeAnnexB(hgscenario::invalidTemporalIdStream());
    HG_CHECK(result.has(FindingCode::InvalidTemporalId));
}

HG_TEST(nalu_illegal_emulation_prevention_byte_is_detected) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::illegalEmulationPreventionStream());
    HG_CHECK(result.has(FindingCode::IllegalEmulationPrevention));
    HG_CHECK(!result.has(FindingCode::BareStartCodeInRbsp));
}

HG_TEST(nalu_bare_start_code_after_unescape_is_detected) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::bareStartCodeInRbspStream());
    HG_CHECK(result.has(FindingCode::BareStartCodeInRbsp));
    // 00 00 03 01 passes the follow-byte audit (0x01 in 0..3).
    HG_CHECK(!result.has(FindingCode::IllegalEmulationPrevention));
}

HG_TEST(nalu_empty_and_missing_start_code) {
    const AnalysisResult empty = analyzeAnnexB(nullptr, 0);
    HG_CHECK(empty.has(FindingCode::EmptyInput));

    const std::vector<std::uint8_t> garbage = {0xAA, 0xBB, 0xCC, 0xDD};
    const AnalysisResult noCode = analyzeAnnexB(garbage);
    HG_CHECK(noCode.has(FindingCode::NoStartCode));
}

HG_TEST(nalu_truncated_header_is_flagged) {
    const std::vector<std::uint8_t> stream = {0x00, 0x00, 0x00, 0x01, 0x42};
    const AnalysisResult result = analyzeAnnexB(stream);
    HG_CHECK(result.has(FindingCode::NaluHeaderTruncated));
}

HG_TEST(nalu_reserved_type_is_warned) {
    // nal_unit_type = 45 (reserved NVCL range 41..47): byte0 = 45<<1 = 0x5A.
    const std::vector<std::uint8_t> stream = {
        0x00, 0x00, 0x01, 0x5A, 0x01, 0x00};
    const AnalysisResult result = analyzeAnnexB(stream);
    HG_CHECK(result.has(FindingCode::ReservedNalUnitType));
    const Finding* finding = result.first(FindingCode::ReservedNalUnitType);
    HG_CHECK(finding != nullptr);
    HG_CHECK_EQ(finding->severity, Severity::Warning);
}

HG_TEST(nalu_legal_stream_has_three_records) {
    const AnalysisResult result = analyzeAnnexB(hgscenario::legalStream());
    HG_CHECK_EQ(result.nalus.size(), 3u);
    HG_CHECK_EQ(result.nalus[0].nalUnitType, 33);
    HG_CHECK_EQ(result.nalus[1].nalUnitType, 34);
    HG_CHECK_EQ(result.nalus[2].nalUnitType, 19);
    HG_CHECK(result.hasIdr);
}
