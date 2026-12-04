#include "hevc_guard/hevc_guard.hpp"
#include "scenarios.hpp"
#include "stream_builder.hpp"
#include "test_framework.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using namespace hevc_guard;

namespace {

std::vector<std::uint8_t> spsOnly(const hgscenario::SpsConfig& cfg) {
    return hgbuild::frameNalu(33, hgscenario::buildSpsRbsp(cfg));
}

std::vector<std::uint8_t> spsAndPps(const hgscenario::PpsConfig& ppsCfg,
                                   hgscenario::SpsConfig spsCfg = {}) {
    const auto sps = hgbuild::frameNalu(33, hgscenario::buildSpsRbsp(spsCfg));
    const auto pps =
        hgbuild::frameNalu(34, hgscenario::buildPpsRbsp(ppsCfg));
    return hgbuild::concatenate({sps, pps});
}

}  // namespace

HG_TEST(semantic_invalid_sps_id) {
    hgscenario::SpsConfig cfg;
    cfg.spsId = 16;
    const AnalysisResult result = analyzeAnnexB(spsOnly(cfg));
    HG_CHECK(result.has(FindingCode::InvalidSpsId));
}

HG_TEST(semantic_invalid_max_sub_layers) {
    hgscenario::SpsConfig cfg;
    cfg.maxSubLayersMinus1 = 7;
    const AnalysisResult result = analyzeAnnexB(spsOnly(cfg));
    HG_CHECK(result.has(FindingCode::InvalidMaxSubLayersMinus1));
}

HG_TEST(semantic_invalid_chroma_format) {
    hgscenario::SpsConfig cfg;
    cfg.chromaFormatIdc = 4;
    const AnalysisResult result = analyzeAnnexB(spsOnly(cfg));
    HG_CHECK(result.has(FindingCode::InvalidChromaFormatIdc));
}

HG_TEST(semantic_zero_width_and_misaligned_dimensions) {
    hgscenario::SpsConfig zeroWidth;
    zeroWidth.width = 0;
    HG_CHECK(analyzeAnnexB(spsOnly(zeroWidth))
                 .has(FindingCode::InvalidPictureWidth));

    hgscenario::SpsConfig oddWidth;
    oddWidth.width = 100;  // not a multiple of MinCbSizeY=8
    oddWidth.height = 1080;
    const AnalysisResult widthResult = analyzeAnnexB(spsOnly(oddWidth));
    HG_CHECK(widthResult.has(FindingCode::InvalidPictureDimensions));

    hgscenario::SpsConfig oddHeight;
    oddHeight.width = 1920;
    oddHeight.height = 100;
    const AnalysisResult heightResult = analyzeAnnexB(spsOnly(oddHeight));
    HG_CHECK(heightResult.has(FindingCode::InvalidPictureDimensions));
}

HG_TEST(semantic_invalid_bit_depth) {
    hgscenario::SpsConfig cfg;
    cfg.bitDepthLumaMinus8 = 9;  // bit depth 17 > 16
    const AnalysisResult result = analyzeAnnexB(spsOnly(cfg));
    HG_CHECK(result.has(FindingCode::InvalidBitDepth));
}

HG_TEST(semantic_scaling_list_valid_stream_clean) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::scalingValidStream());
    HG_CHECK(!result.has(FindingCode::ScalingListMatrixIndexOutOfRange));
    HG_CHECK(!result.has(FindingCode::ScalingListCoefficientOutOfRange));
    if (!result.ok()) {
        for (const Finding& f : result.findings) {
            std::printf("  unexpected: %s: %s\n", f.codeName.c_str(),
                        f.message.c_str());
        }
    }
    HG_CHECK(result.ok());
}

HG_TEST(semantic_scaling_list_bad_matrix_index) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::scalingBadMatrixStream());
    HG_CHECK(result.has(FindingCode::ScalingListMatrixIndexOutOfRange));
}

HG_TEST(semantic_scaling_list_bad_coefficient) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::scalingBadCoefficientStream());
    HG_CHECK(result.has(FindingCode::ScalingListCoefficientOutOfRange));
}

HG_TEST(semantic_invalid_pps_id) {
    hgscenario::PpsConfig pps;
    pps.ppsId = 64;
    const AnalysisResult result = analyzeAnnexB(spsAndPps(pps));
    HG_CHECK(result.has(FindingCode::InvalidPpsId));
}

HG_TEST(semantic_invalid_init_qp) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::invalidInitQpStream());
    HG_CHECK(result.has(FindingCode::InvalidInitQp));
    const Finding* finding = result.first(FindingCode::InvalidInitQp);
    HG_CHECK(finding != nullptr);
    HG_CHECK(finding->message.find("[-26, 25]") != std::string::npos);
}

HG_TEST(semantic_tile_count_exceeds_ctb_grid) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::tileCountOverflowStream());
    HG_CHECK(result.has(FindingCode::TileGridOverflow));
}

HG_TEST(semantic_slice_address_out_of_range) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::sliceAddressOverflowStream());
    HG_CHECK(result.has(FindingCode::SliceAddressOutOfRange));
    const Finding* finding = result.first(FindingCode::SliceAddressOutOfRange);
    HG_CHECK(finding != nullptr);
    HG_CHECK(finding->message.find("510") != std::string::npos);
}

HG_TEST(semantic_invalid_ref_rps_idx) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::invalidRefRpsIdxStream());
    HG_CHECK(result.has(FindingCode::InvalidRefRpsIndex));
}

HG_TEST(api_json_and_text_output) {
    const AnalysisResult result =
        analyzeAnnexB(hgscenario::ueOverflowStream());
    const std::string json = result.toJson();
    HG_CHECK(json.find("\"code\":\"ExpGolombOverflow\"") !=
              std::string::npos);
    HG_CHECK(json.find("\"ok\":false") != std::string::npos);
    const std::string text = result.reportText();
    HG_CHECK(text.find("[ERROR] ExpGolombOverflow") != std::string::npos);
    HG_CHECK_EQ(std::string(findingCodeName(FindingCode::TileGridOverflow)),
                "TileGridOverflow");
    HG_CHECK_EQ(std::string(severityName(
                    defaultSeverity(FindingCode::ReservedNalUnitType))),
                std::string("WARN"));
}

HG_TEST(api_analyzer_vector_and_file) {
    Analyzer analyzer;
    const auto stream = hgscenario::legalStream();
    const AnalysisResult byVector = analyzer.analyze(stream);
    HG_CHECK(byVector.ok());

    const std::string path = "hg_guard_test_legal.h265";
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        HG_CHECK(file.is_open());
        file.write(reinterpret_cast<const char*>(stream.data()),
                   static_cast<std::streamsize>(stream.size()));
    }
    const AnalysisResult byFile = analyzer.analyzeFile(path);
    HG_CHECK(byFile.ok());
    HG_CHECK_EQ(byFile.nalus.size(), 3u);
    std::remove(path.c_str());

    const AnalysisResult missing = analyzer.analyzeFile("hg_guard_no_such_file");
    HG_CHECK(missing.has(FindingCode::InputReadError));
}

HG_TEST(robustness_truncated_and_garbage_inputs_do_not_crash) {
    const std::vector<std::vector<std::uint8_t>> streams = {
        hgscenario::legalStream(),
        hgscenario::ueOverflowStream(),
        hgscenario::illegalEmulationPreventionStream(),
        hgscenario::tooManyShortTermRefPicSetsStream(),
        hgscenario::rpsCountExceedsDpbStream(),
        hgscenario::tileOverflowStream(),
        hgscenario::danglingSpsReferenceStream(),
        hgscenario::danglingPpsReferenceStream(),
        hgscenario::sliceAddressOverflowStream(),
        hgscenario::invalidRefRpsIdxStream(),
        hgscenario::scalingValidStream(),
    };
    const std::size_t cutPoints[] = {0, 1, 2, 3, 4, 5, 6, 8, 12, 24, 48};
    for (const auto& stream : streams) {
        for (std::size_t cut : cutPoints) {
            const std::size_t length = std::min(cut, stream.size());
            const AnalysisResult result =
                analyzeAnnexB(stream.data(), length);
            HG_CHECK(result.findings.size() <= 256);  // sanity bound
        }
        for (std::size_t tail = 1; tail <= 4 && tail <= stream.size();
             ++tail) {
            const AnalysisResult result = analyzeAnnexB(
                stream.data(), stream.size() - tail);
            HG_CHECK(result.findings.size() <= 256);
        }
    }

    // Deterministic pseudo-random byte fuzz.
    std::uint32_t state = 0x12345678u;
    std::vector<std::uint8_t> fuzz(256);
    for (auto& byte : fuzz) {
        state = state * 1664525u + 1013904223u;
        byte = static_cast<std::uint8_t>(state >> 16);
    }
    for (int round = 0; round < 32; ++round) {
        const AnalysisResult result = analyzeAnnexB(fuzz);
        HG_CHECK(result.findings.size() <= 256);
        state = state * 1664525u + 1013904223u;
        for (auto& byte : fuzz) {
            state = state * 1664525u + 1013904223u;
            byte = static_cast<std::uint8_t>(state >> 16);
        }
    }
}
