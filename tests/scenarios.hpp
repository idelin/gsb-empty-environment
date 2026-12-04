#pragma once

// Constructors for the synthetic Annex-B streams used by the unit tests and
// the gen_samples tool. Every builder follows the HEVC syntax order that the
// library parser walks; attack knobs inject the exact malformed condition.

#include "stream_builder.hpp"

#include <cstdint>
#include <vector>

namespace hgscenario {

using hgbuild::BitWriter;

struct RpsConfig {
    bool interPrediction = false;
    std::uint32_t numNegativePics = 0;
    std::uint32_t numPositivePics = 0;
    std::vector<std::uint32_t> negativeDeltas;
    std::vector<std::uint8_t> negativeUsed;
    std::vector<std::uint32_t> positiveDeltas;
    std::vector<std::uint8_t> positiveUsed;
    // Inter-prediction knobs.
    std::uint32_t deltaIdxMinus1 = 0;
    bool deltaRpsSign = 0;
    std::uint32_t absDeltaRpsMinus1 = 0;
};

enum class ScalingMode { Valid, BadMatrixDelta, BadCoefficient };

struct SpsConfig {
    std::uint32_t maxSubLayersMinus1 = 0;
    bool temporalIdNesting = true;
    std::uint32_t profileIdc = 1;
    std::uint8_t levelIdc = 30;

    std::uint32_t spsId = 0;
    bool injectUeOverflowAtSpsId = false;

    std::uint32_t chromaFormatIdc = 1;
    std::uint32_t width = 1920;
    std::uint32_t height = 1080;
    bool conformanceWindow = false;

    std::uint32_t bitDepthLumaMinus8 = 0;
    std::uint32_t bitDepthChromaMinus8 = 0;
    std::uint32_t log2MaxPocLsbMinus4 = 0;

    bool subLayerOrderingInfoPresent = true;
    std::uint32_t maxDecPicBufferingMinus1 = 15;

    std::uint32_t log2MinCbMinus3 = 0;    // MinCbSizeY = 8
    std::uint32_t log2DiffMaxMinCb = 3;   // CtbSizeY = 64
    std::uint32_t log2MinTrafoMinus2 = 0;
    std::uint32_t log2DiffMaxMinTrafo = 2;
    std::uint32_t maxTrafoDepthInter = 0;
    std::uint32_t maxTrafoDepthIntra = 0;

    bool scalingEnabled = false;
    bool scalingDataPresent = false;
    ScalingMode scalingMode = ScalingMode::Valid;

    bool ampEnabled = false;
    bool saoEnabled = false;
    bool pcmEnabled = false;

    std::uint32_t numShortTermRefPicSets = 0;
    std::vector<RpsConfig> rps;
};

struct PpsConfig {
    std::uint32_t ppsId = 0;
    std::uint32_t spsId = 0;
    bool dependentSliceSegmentsEnabled = false;
    bool outputFlagPresent = false;
    std::uint32_t numExtraSliceHeaderBits = 0;
    bool signDataHidingEnabled = false;
    bool cabacInitPresent = false;
    std::uint32_t numRefIdxL0DefaultActiveMinus1 = 0;
    std::uint32_t numRefIdxL1DefaultActiveMinus1 = 0;
    std::int32_t initQpMinus26 = 0;
    bool constrainedIntraPred = false;
    bool transformSkipEnabled = false;
    bool cuQpDeltaEnabled = false;
    std::int32_t ppsCbQpOffset = 0;
    std::int32_t ppsCrQpOffset = 0;
    bool chromaQpOffsetsPresent = false;
    bool weightedPred = false;
    bool weightedBipred = false;
    bool transquantBypassEnabled = false;
    bool tilesEnabled = false;
    bool entropyCodingSyncEnabled = false;
    std::uint32_t numTileColumnsMinus1 = 0;
    std::uint32_t numTileRowsMinus1 = 0;
    bool uniformSpacing = true;
    std::vector<std::uint32_t> columnWidthMinus1;
    std::vector<std::uint32_t> rowHeightMinus1;
    bool loopFilterAcrossTilesEnabled = true;
    bool loopFilterAcrossSlicesEnabled = true;
    bool deblockingFilterControlPresent = false;
    bool ppsScalingListDataPresent = false;
    bool listsModificationPresent = false;
    std::uint32_t log2ParallelMergeLevelMinus2 = 0;
    bool sliceSegmentHeaderExtensionPresent = false;
    bool ppsExtensionPresent = false;
};

struct SliceConfig {
    std::uint8_t nalUnitType = 19;  // IDR_W_RADL
    bool firstSliceSegmentInPic = true;
    bool noOutputOfPriorPics = false;
    std::uint32_t ppsId = 0;

    bool writeDependentSliceFlag = false;
    bool dependentSliceSegmentFlag = false;
    bool hasSliceSegmentAddress = false;
    std::uint32_t sliceSegmentAddress = 0;

    std::uint32_t numExtraSliceHeaderBits = 0;
    std::uint32_t sliceType = 2;  // I
    bool picOutputFlag = false;
    std::uint32_t chromaFormatIdc = 1;
    std::uint32_t colourPlaneId = 0;

    std::uint32_t pocLsbBits = 4;
    std::uint32_t slicePicOrderCntLsb = 0;
    bool shortTermRefPicSetSpsFlag = true;
    bool writeShortTermRefPicSetIdx = true;
    std::uint32_t shortTermRefPicSetIdx = 0;
};

inline void writeProfileTierLevel(BitWriter& writer, std::uint32_t profileIdc,
                                  std::uint8_t levelIdc,
                                  std::uint32_t maxSubLayersMinus1) {
    writer.writeBits(2, 0);  // general_profile_space
    writer.writeBits(1, 0);  // general_tier_flag
    writer.writeBits(3, profileIdc);
    for (unsigned j = 0; j < 32; ++j) {
        writer.writeBit(j == profileIdc ? 1 : 0);
    }
    writer.writeBit(1);  // progressive_source
    writer.writeBit(0);  // interlaced_source
    writer.writeBit(1);  // non_packed_constraint
    writer.writeBit(1);  // frame_only_constraint
    writer.writeBits(44, 0);
    writer.writeBits(8, levelIdc);
    for (std::uint32_t i = 0; i <= maxSubLayersMinus1; ++i) {
        writer.writeBit(0);  // sub_layer_profile_present_flag
        writer.writeBit(0);  // sub_layer_level_present_flag
    }
    if (maxSubLayersMinus1 > 0) {
        for (std::uint32_t i = maxSubLayersMinus1 + 1; i < 8; ++i) {
            writer.writeBits(2, 0);
        }
    }
}

inline void writeScalingListData(BitWriter& writer, ScalingMode mode) {
    bool injected = false;
    for (std::uint32_t sizeId = 0; sizeId < 4; ++sizeId) {
        const std::uint32_t matrixCount = (sizeId == 3) ? 3u : 6u;
        for (std::uint32_t matrixId = 0; matrixId < matrixCount; ++matrixId) {
            const bool attackHere =
                !injected && mode != ScalingMode::Valid && sizeId == 0 &&
                matrixId == 0;
            if (attackHere && mode == ScalingMode::BadMatrixDelta) {
                writer.writeBit(0);  // pred_mode_flag = 0 (back-reference)
                writer.writeUe(3);   // delta > matrixId(0) -> OOB index
                injected = true;
                continue;
            }
            writer.writeBit(1);  // pred_mode_flag = 1 (explicit coefficients)
            if (sizeId >= 2) {
                writer.writeSe(0);  // dc_coef_minus8
            }
            const std::uint32_t coefCount = (sizeId == 0) ? 16u : 64u;
            for (std::uint32_t i = 0; i < coefCount; ++i) {
                if (attackHere && mode == ScalingMode::BadCoefficient &&
                    i == 0) {
                    writer.writeSe(128);  // outside [-128,127]
                } else {
                    writer.writeSe(0);
                }
            }
            if (attackHere) {
                injected = true;
            }
        }
    }
}

inline void writeStRefPicSet(BitWriter& writer, const RpsConfig& rps,
                             std::uint32_t stRpsIdx,
                             std::uint32_t numSpsRps,
                             bool sliceInline) {
    if (stRpsIdx != 0) {
        writer.writeBit(rps.interPrediction ? 1 : 0);
    }
    if (rps.interPrediction) {
        if (sliceInline && stRpsIdx == numSpsRps) {
            writer.writeUe(rps.deltaIdxMinus1);
        }
        writer.writeBit(rps.deltaRpsSign ? 1 : 0);
        writer.writeUe(rps.absDeltaRpsMinus1);
        // Synthetic flag loops are not exercised by the required attacks;
        // write a single used_by_curr_pic=1 terminator-ish flag when no
        // explicit per-poc flags are configured.
        writer.writeBit(1);
        return;
    }
    writer.writeUe(rps.numNegativePics);
    writer.writeUe(rps.numPositivePics);
    for (std::uint32_t i = 0; i < rps.numNegativePics; ++i) {
        const std::uint32_t delta =
            i < rps.negativeDeltas.size() ? rps.negativeDeltas[i] : 0;
        const std::uint8_t used =
            i < rps.negativeUsed.size() ? rps.negativeUsed[i] : 1;
        writer.writeUe(delta);
        writer.writeBit(used);
    }
    for (std::uint32_t i = 0; i < rps.numPositivePics; ++i) {
        const std::uint32_t delta =
            i < rps.positiveDeltas.size() ? rps.positiveDeltas[i] : 0;
        const std::uint8_t used =
            i < rps.positiveUsed.size() ? rps.positiveUsed[i] : 1;
        writer.writeUe(delta);
        writer.writeBit(used);
    }
}

inline std::vector<std::uint8_t> buildSpsRbsp(const SpsConfig& cfg) {
    BitWriter writer;
    writer.writeBits(3, cfg.maxSubLayersMinus1);
    writer.writeBit(cfg.temporalIdNesting ? 1 : 0);
    writeProfileTierLevel(writer, cfg.profileIdc, cfg.levelIdc,
                          cfg.maxSubLayersMinus1);

    if (cfg.injectUeOverflowAtSpsId) {
        // 32 leading zero bits then the terminating 1: the reader must trip
        // ExpGolombOverflow on the 32nd zero.
        writer.writeBits(32, 0);
        writer.writeBit(1);
    } else {
        writer.writeUe(cfg.spsId);
    }

    writer.writeUe(cfg.chromaFormatIdc);
    if (cfg.chromaFormatIdc == 3) {
        writer.writeBit(0);  // separate_colour_plane_flag
    }
    writer.writeUe(cfg.width);
    writer.writeUe(cfg.height);
    writer.writeBit(cfg.conformanceWindow ? 1 : 0);
    if (cfg.conformanceWindow) {
        writer.writeUe(0);
        writer.writeUe(0);
        writer.writeUe(0);
        writer.writeUe(0);
    }
    writer.writeUe(cfg.bitDepthLumaMinus8);
    writer.writeUe(cfg.bitDepthChromaMinus8);
    writer.writeUe(cfg.log2MaxPocLsbMinus4);
    writer.writeBit(cfg.subLayerOrderingInfoPresent ? 1 : 0);
    const std::uint32_t orderingStart =
        cfg.subLayerOrderingInfoPresent ? 0u : cfg.maxSubLayersMinus1;
    for (std::uint32_t i = orderingStart; i <= cfg.maxSubLayersMinus1; ++i) {
        writer.writeUe(cfg.maxDecPicBufferingMinus1);
        writer.writeUe(0);  // max_num_reorder_pics
        writer.writeUe(0);  // max_latency_increase_plus1
    }
    writer.writeUe(cfg.log2MinCbMinus3);
    writer.writeUe(cfg.log2DiffMaxMinCb);
    writer.writeUe(cfg.log2MinTrafoMinus2);
    writer.writeUe(cfg.log2DiffMaxMinTrafo);
    writer.writeUe(cfg.maxTrafoDepthInter);
    writer.writeUe(cfg.maxTrafoDepthIntra);

    writer.writeBit(cfg.scalingEnabled ? 1 : 0);
    if (cfg.scalingEnabled) {
        writer.writeBit(cfg.scalingDataPresent ? 1 : 0);
        if (cfg.scalingDataPresent) {
            writeScalingListData(writer, cfg.scalingMode);
        }
    }

    writer.writeBit(cfg.ampEnabled ? 1 : 0);
    writer.writeBit(cfg.saoEnabled ? 1 : 0);
    writer.writeBit(cfg.pcmEnabled ? 1 : 0);
    if (cfg.pcmEnabled) {
        writer.writeBits(4, 0);
        writer.writeBits(4, 0);
        writer.writeUe(0);
        writer.writeUe(0);
        writer.writeBit(0);
    }

    writer.writeUe(cfg.numShortTermRefPicSets);
    for (std::uint32_t i = 0; i < cfg.rps.size(); ++i) {
        writeStRefPicSet(writer, cfg.rps[i], i, cfg.numShortTermRefPicSets,
                         /*sliceInline=*/false);
    }
    writer.writeRbspTrailing();
    return writer.takeBytes();
}

inline std::vector<std::uint8_t> buildPpsRbsp(const PpsConfig& cfg) {
    BitWriter writer;
    writer.writeUe(cfg.ppsId);
    writer.writeUe(cfg.spsId);
    writer.writeBit(cfg.dependentSliceSegmentsEnabled ? 1 : 0);
    writer.writeBit(cfg.outputFlagPresent ? 1 : 0);
    writer.writeBits(3, cfg.numExtraSliceHeaderBits);
    writer.writeBit(cfg.signDataHidingEnabled ? 1 : 0);
    writer.writeBit(cfg.cabacInitPresent ? 1 : 0);
    writer.writeUe(cfg.numRefIdxL0DefaultActiveMinus1);
    writer.writeUe(cfg.numRefIdxL1DefaultActiveMinus1);
    writer.writeSe(cfg.initQpMinus26);
    writer.writeBit(cfg.constrainedIntraPred ? 1 : 0);
    writer.writeBit(cfg.transformSkipEnabled ? 1 : 0);
    writer.writeBit(cfg.cuQpDeltaEnabled ? 1 : 0);
    if (cfg.cuQpDeltaEnabled) {
        writer.writeUe(0);
    }
    writer.writeSe(cfg.ppsCbQpOffset);
    writer.writeSe(cfg.ppsCrQpOffset);
    writer.writeBit(cfg.chromaQpOffsetsPresent ? 1 : 0);
    writer.writeBit(cfg.weightedPred ? 1 : 0);
    writer.writeBit(cfg.weightedBipred ? 1 : 0);
    writer.writeBit(cfg.transquantBypassEnabled ? 1 : 0);
    writer.writeBit(cfg.tilesEnabled ? 1 : 0);
    writer.writeBit(cfg.entropyCodingSyncEnabled ? 1 : 0);
    if (cfg.tilesEnabled) {
        writer.writeUe(cfg.numTileColumnsMinus1);
        writer.writeUe(cfg.numTileRowsMinus1);
        writer.writeBit(cfg.uniformSpacing ? 1 : 0);
        if (!cfg.uniformSpacing) {
            for (std::uint32_t width : cfg.columnWidthMinus1) {
                writer.writeUe(width);
            }
            for (std::uint32_t height : cfg.rowHeightMinus1) {
                writer.writeUe(height);
            }
        }
        writer.writeBit(cfg.loopFilterAcrossTilesEnabled ? 1 : 0);
    }
    writer.writeBit(cfg.loopFilterAcrossSlicesEnabled ? 1 : 0);
    writer.writeBit(cfg.deblockingFilterControlPresent ? 1 : 0);
    if (cfg.deblockingFilterControlPresent) {
        writer.writeBit(0);  // override enabled
        writer.writeBit(1);  // disabled
    }
    writer.writeBit(cfg.ppsScalingListDataPresent ? 1 : 0);
    if (cfg.ppsScalingListDataPresent) {
        writeScalingListData(writer, ScalingMode::Valid);
    }
    writer.writeBit(cfg.listsModificationPresent ? 1 : 0);
    writer.writeUe(cfg.log2ParallelMergeLevelMinus2);
    writer.writeBit(cfg.sliceSegmentHeaderExtensionPresent ? 1 : 0);
    writer.writeBit(cfg.ppsExtensionPresent ? 1 : 0);
    writer.writeRbspTrailing();
    return writer.takeBytes();
}

inline std::vector<std::uint8_t> buildSliceRbsp(const SliceConfig& cfg) {
    BitWriter writer;
    writer.writeBit(cfg.firstSliceSegmentInPic ? 1 : 0);
    if (cfg.nalUnitType >= 16 && cfg.nalUnitType <= 23) {
        writer.writeBit(cfg.noOutputOfPriorPics ? 1 : 0);
    }
    writer.writeUe(cfg.ppsId);

    if (!cfg.firstSliceSegmentInPic) {
        if (cfg.writeDependentSliceFlag) {
            writer.writeBit(cfg.dependentSliceSegmentFlag ? 1 : 0);
        }
        if (!cfg.dependentSliceSegmentFlag && cfg.hasSliceSegmentAddress) {
            writer.writeUe(cfg.sliceSegmentAddress);
        }
    }

    if (!cfg.dependentSliceSegmentFlag) {
        writer.writeBits(cfg.numExtraSliceHeaderBits, 0);
        writer.writeUe(cfg.sliceType);
        if (cfg.picOutputFlag) {
            writer.writeBit(0);
        }
        if (cfg.chromaFormatIdc == 3) {
            writer.writeBits(2, cfg.colourPlaneId);
        }
        if (cfg.nalUnitType != 19 && cfg.nalUnitType != 20) {
            writer.writeBits(cfg.pocLsbBits, cfg.slicePicOrderCntLsb);
            writer.writeBit(cfg.shortTermRefPicSetSpsFlag ? 1 : 0);
            if (!cfg.shortTermRefPicSetSpsFlag) {
                RpsConfig inlineRps;
                inlineRps.numNegativePics = 0;
                inlineRps.numPositivePics = 0;
                writeStRefPicSet(writer, inlineRps,
                                 /*stRpsIdx=*/0, /*numSpsRps=*/0,
                                 /*sliceInline=*/true);
            } else if (cfg.writeShortTermRefPicSetIdx) {
                writer.writeUe(cfg.shortTermRefPicSetIdx);
            }
        }
    }
    writer.writeRbspTrailing();
    return writer.takeBytes();
}

// ---- Complete named streams ---------------------------------------------

inline std::vector<std::uint8_t> legalStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    const auto pps = hgbuild::frameNalu(34, buildPpsRbsp(PpsConfig{}));
    const auto idr =
        hgbuild::frameNalu(19, buildSliceRbsp(SliceConfig{}));
    return hgbuild::concatenate({sps, pps, idr});
}

inline std::vector<std::uint8_t> ueOverflowStream() {
    SpsConfig cfg;
    cfg.injectUeOverflowAtSpsId = true;
    return hgbuild::frameNalu(33, buildSpsRbsp(cfg));
}

inline std::vector<std::uint8_t> illegalEmulationPreventionStream() {
    // 00 00 03 FF: the byte following the EP marker is outside 0x00..0x03.
    return hgbuild::frameRawNalu(33, {0x00, 0x00, 0x03, 0xFF});
}

inline std::vector<std::uint8_t> bareStartCodeInRbspStream() {
    // 00 00 03 01 is a syntactically well-formed EP sequence whose unescaped
    // RBSP contains a bare 00 00 01 start code.
    return hgbuild::frameRawNalu(33, {0x00, 0x00, 0x03, 0x01, 0x10});
}

inline std::vector<std::uint8_t> tooManyShortTermRefPicSetsStream() {
    SpsConfig cfg;
    cfg.numShortTermRefPicSets = 65;
    return hgbuild::frameNalu(33, buildSpsRbsp(cfg));
}

inline std::vector<std::uint8_t> rpsCountExceedsDpbStream() {
    SpsConfig cfg;
    cfg.maxDecPicBufferingMinus1 = 15;  // DPB cap = 16
    cfg.numShortTermRefPicSets = 1;
    RpsConfig rps;
    rps.numNegativePics = 20;  // 20 > 16
    rps.numPositivePics = 0;
    for (std::uint32_t i = 0; i < 20; ++i) {
        rps.negativeDeltas.push_back(0);
        rps.negativeUsed.push_back(1);
    }
    cfg.rps.push_back(rps);
    return hgbuild::frameNalu(33, buildSpsRbsp(cfg));
}

inline std::vector<std::uint8_t> tileOverflowStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    PpsConfig pps;
    pps.tilesEnabled = true;
    pps.numTileColumnsMinus1 = 1;  // 2 columns
    pps.numTileRowsMinus1 = 0;     // 1 row
    pps.uniformSpacing = false;
    pps.columnWidthMinus1.push_back(100);  // width = 101 CTBs > 30
    pps.rowHeightMinus1.push_back(0);
    const auto ppsNalu = hgbuild::frameNalu(34, buildPpsRbsp(pps));
    return hgbuild::concatenate({sps, ppsNalu});
}

inline std::vector<std::uint8_t> tileCountOverflowStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    PpsConfig pps;
    pps.tilesEnabled = true;
    pps.numTileColumnsMinus1 = 100;  // 101 columns > 30 CTBs
    pps.numTileRowsMinus1 = 0;
    pps.uniformSpacing = true;
    const auto ppsNalu = hgbuild::frameNalu(34, buildPpsRbsp(pps));
    return hgbuild::concatenate({sps, ppsNalu});
}

inline std::vector<std::uint8_t> danglingSpsReferenceStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    PpsConfig pps;
    pps.ppsId = 0;
    pps.spsId = 9;  // no SPS with id 9
    const auto ppsNalu = hgbuild::frameNalu(34, buildPpsRbsp(pps));
    return hgbuild::concatenate({sps, ppsNalu});
}

inline std::vector<std::uint8_t> danglingPpsReferenceStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    const auto pps = hgbuild::frameNalu(34, buildPpsRbsp(PpsConfig{}));
    SliceConfig slice;
    slice.nalUnitType = 1;  // TRAIL_R (non-IDR)
    slice.firstSliceSegmentInPic = true;
    slice.ppsId = 42;       // no PPS with id 42
    const auto sliceNalu = hgbuild::frameNalu(1, buildSliceRbsp(slice));
    return hgbuild::concatenate({sps, pps, sliceNalu});
}

inline std::vector<std::uint8_t> sliceAddressOverflowStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    const auto pps = hgbuild::frameNalu(34, buildPpsRbsp(PpsConfig{}));
    SliceConfig slice;
    slice.nalUnitType = 1;
    slice.firstSliceSegmentInPic = false;
    slice.ppsId = 0;
    slice.hasSliceSegmentAddress = true;
    slice.sliceSegmentAddress = 99999;  // picture has 30*17 = 510 CTUs
    const auto sliceNalu = hgbuild::frameNalu(1, buildSliceRbsp(slice));
    return hgbuild::concatenate({sps, pps, sliceNalu});
}

inline std::vector<std::uint8_t> invalidRefRpsIdxStream() {
    SpsConfig spsCfg;
    spsCfg.numShortTermRefPicSets = 1;
    RpsConfig rps;
    rps.numNegativePics = 1;
    rps.negativeDeltas.push_back(0);
    rps.negativeUsed.push_back(1);
    spsCfg.rps.push_back(rps);
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(spsCfg));
    const auto pps = hgbuild::frameNalu(34, buildPpsRbsp(PpsConfig{}));
    SliceConfig slice;
    slice.nalUnitType = 1;
    slice.firstSliceSegmentInPic = true;
    slice.ppsId = 0;
    slice.shortTermRefPicSetSpsFlag = true;
    slice.shortTermRefPicSetIdx = 5;  // only RPS index 0 exists
    const auto sliceNalu = hgbuild::frameNalu(1, buildSliceRbsp(slice));
    return hgbuild::concatenate({sps, pps, sliceNalu});
}

inline std::vector<std::uint8_t> scalingBadMatrixStream() {
    SpsConfig cfg;
    cfg.scalingEnabled = true;
    cfg.scalingDataPresent = true;
    cfg.scalingMode = ScalingMode::BadMatrixDelta;
    return hgbuild::frameNalu(33, buildSpsRbsp(cfg));
}

inline std::vector<std::uint8_t> scalingBadCoefficientStream() {
    SpsConfig cfg;
    cfg.scalingEnabled = true;
    cfg.scalingDataPresent = true;
    cfg.scalingMode = ScalingMode::BadCoefficient;
    return hgbuild::frameNalu(33, buildSpsRbsp(cfg));
}

inline std::vector<std::uint8_t> scalingValidStream() {
    SpsConfig cfg;
    cfg.scalingEnabled = true;
    cfg.scalingDataPresent = true;
    cfg.scalingMode = ScalingMode::Valid;
    return hgbuild::frameNalu(33, buildSpsRbsp(cfg));
}

inline std::vector<std::uint8_t> invalidInitQpStream() {
    const auto sps = hgbuild::frameNalu(33, buildSpsRbsp(SpsConfig{}));
    PpsConfig pps;
    pps.initQpMinus26 = 30;  // QP_Y = 56 > 51
    const auto ppsNalu = hgbuild::frameNalu(34, buildPpsRbsp(pps));
    return hgbuild::concatenate({sps, ppsNalu});
}

inline std::vector<std::uint8_t> forbiddenZeroBitStream() {
    // Craft a single SPS-like NALU header with forbidden_zero_bit=1.
    std::vector<std::uint8_t> raw = {0x00, 0x00, 0x00, 0x01,
                                     0xC2, 0x01, 0x01, 0x01};
    return raw;
}

inline std::vector<std::uint8_t> invalidTemporalIdStream() {
    // SPS type 33 header byte1 with nuh_temporal_id_plus1 = 0.
    std::vector<std::uint8_t> raw = {0x00, 0x00, 0x01,
                                     0x42, 0x00, 0x01};
    return raw;
}

}  // namespace hgscenario
