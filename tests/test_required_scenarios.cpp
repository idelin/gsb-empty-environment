#include "hevc_guard/hevc_guard.hpp"
#include "scenarios.hpp"
#include "test_framework.hpp"

using namespace hevc_guard;

// 1) Legal SPS + PPS + IDR stream must analyze cleanly.
HG_TEST(required_legal_sps_pps_idr) {
    const AnalysisResult result = analyzeAnnexB(hgscenario::legalStream());
    if (!result.ok()) {
        for (const Finding& f : result.findings) {
            std::printf("  unexpected finding: %s: %s\n", f.codeName.c_str(),
                        f.message.c_str());
        }
    }
    HG_CHECK(result.ok());
    HG_CHECK_EQ(result.findings.size(), 0u);
    HG_CHECK_EQ(result.spsCount, 1u);
    HG_CHECK_EQ(result.ppsCount, 1u);
    HG_CHECK_EQ(result.sliceCount, 1u);
    HG_CHECK(result.hasIdr);
}

// 2) Over-long leading zero run triggers ExpGolombOverflow (no shift UB).
HG_TEST(required_ue_shift_overflow) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::ueOverflowStream());
    HG_CHECK(result.has(FindingCode::ExpGolombOverflow));
    const Finding* finding = result.first(FindingCode::ExpGolombOverflow);
    HG_CHECK(finding != nullptr);
    HG_CHECK_EQ(finding->naluType, 33);
    HG_CHECK(finding->message.find("31") != std::string::npos);
}

// 3) Illegal emulation prevention byte (00 00 03 FF).
HG_TEST(required_illegal_emulation_prevention) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::illegalEmulationPreventionStream());
    HG_CHECK(result.has(FindingCode::IllegalEmulationPrevention));
    const Finding* finding =
        result.first(FindingCode::IllegalEmulationPrevention);
    HG_CHECK(finding != nullptr);
    HG_CHECK(finding->message.find("0xFF") != std::string::npos);
}

// 4) st_ref_pic_set count above the hard limit 64.
HG_TEST(required_st_ref_pic_set_count_overflow) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::tooManyShortTermRefPicSetsStream());
    HG_CHECK(result.has(FindingCode::TooManyShortTermRefPicSets));
}

// 4b) Negative/positive reference count exceeds the SPS DPB buffer cap.
HG_TEST(required_st_ref_pic_set_dpb_overflow) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::rpsCountExceedsDpbStream());
    HG_CHECK(result.has(FindingCode::RefPicSetCountExceedsDpb));
}

// 5) Malformed tile column widths push the tile grid past the CTB size.
HG_TEST(required_tile_overflow) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::tileOverflowStream());
    HG_CHECK(result.has(FindingCode::TileGridOverflow));
    const Finding* finding = result.first(FindingCode::TileGridOverflow);
    HG_CHECK(finding != nullptr);
    HG_CHECK_EQ(finding->naluType, 34);
}

// 6a) PPS references an SPS id that was never activated.
HG_TEST(required_dangling_sps_reference) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::danglingSpsReferenceStream());
    HG_CHECK(result.has(FindingCode::DanglingSpsReference));
    const Finding* finding = result.first(FindingCode::DanglingSpsReference);
    HG_CHECK(finding != nullptr);
    HG_CHECK(finding->message.find("pps_seq_parameter_set_id=9") !=
             std::string::npos);
}

// 6b) Slice header references a PPS id that does not exist.
HG_TEST(required_dangling_pps_reference) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::danglingPpsReferenceStream());
    HG_CHECK(result.has(FindingCode::DanglingPpsReference));
    const Finding* finding = result.first(FindingCode::DanglingPpsReference);
    HG_CHECK(finding != nullptr);
    HG_CHECK_EQ(finding->naluType, 1);
}
