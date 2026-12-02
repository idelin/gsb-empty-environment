#include "cxl/hdm/hdm_parser.h"

namespace cxl {
namespace hdm {

DecoderControlFields decodeControl(std::uint32_t raw) {
    DecoderControlFields f;
    f.interleave_granularity = static_cast<std::uint8_t>(
        getBits(raw, CTRL_IG_LSB, CTRL_IG_WIDTH));
    f.interleave_ways = static_cast<std::uint8_t>(
        getBits(raw, CTRL_IW_LSB, CTRL_IW_WIDTH));
    f.target_type = static_cast<std::uint8_t>(
        getBits(raw, CTRL_TARGET_TYPE_LSB, CTRL_TARGET_TYPE_WIDTH));
    f.commit = (raw & (1u << CTRL_COMMIT_LSB)) != 0;
    f.committing = (raw & (1u << CTRL_COMMITTING_LSB)) != 0;
    f.committed = (raw & (1u << CTRL_COMMITTED_LSB)) != 0;
    f.lock_on_commit = (raw & (1u << CTRL_LOCK_ON_COMMIT_LSB)) != 0;
    f.commit_timeout = static_cast<std::uint16_t>(
        getBits(raw, CTRL_COMMIT_TIMEOUT_LSB, CTRL_COMMIT_TIMEOUT_WIDTH));
    f.error = static_cast<std::uint8_t>(
        getBits(raw, CTRL_ERROR_LSB, CTRL_ERROR_WIDTH));
    f.reserved_bits_set = (raw & CTRL_RESERVED_MASK) != 0;
    return f;
}

std::uint32_t encodeControl(const DecoderControlFields& f) {
    std::uint32_t raw = 0;
    raw = setBits(raw, CTRL_IG_LSB, CTRL_IG_WIDTH,
                  static_cast<std::uint32_t>(f.interleave_granularity));
    raw = setBits(raw, CTRL_IW_LSB, CTRL_IW_WIDTH,
                  static_cast<std::uint32_t>(f.interleave_ways));
    raw = setBits(raw, CTRL_TARGET_TYPE_LSB, CTRL_TARGET_TYPE_WIDTH,
                  static_cast<std::uint32_t>(f.target_type));
    if (f.commit) raw |= (1u << CTRL_COMMIT_LSB);
    if (f.committing) raw |= (1u << CTRL_COMMITTING_LSB);
    if (f.committed) raw |= (1u << CTRL_COMMITTED_LSB);
    if (f.lock_on_commit) raw |= (1u << CTRL_LOCK_ON_COMMIT_LSB);
    raw = setBits(raw, CTRL_COMMIT_TIMEOUT_LSB, CTRL_COMMIT_TIMEOUT_WIDTH,
                  static_cast<std::uint32_t>(f.commit_timeout));
    raw = setBits(raw, CTRL_ERROR_LSB, CTRL_ERROR_WIDTH,
                  static_cast<std::uint32_t>(f.error));
    return raw;
}

std::size_t requiredImageSize(unsigned decoder_count) {
    return OFF_DECODER_BLOCKS +
           static_cast<std::size_t>(decoder_count) * DECODER_BLOCK_SIZE;
}

std::uint64_t interleaveGranularityBytes(std::uint8_t ig_code) {
    if (ig_code > 15) {
        return 0;
    }
    return MIN_INTERLEAVE_GRANULARITY << ig_code;
}

unsigned interleaveWaysCount(std::uint8_t iw_code) {
    switch (iw_code) {
        case 0: return 1;
        case 1: return 2;
        case 2: return 4;
        case 3: return 8;
        case 4: return 16;
        case 5: return 3;
        case 6: return 6;
        case 7: return 12;
        default: return 0;
    }
}

bool isValidInterleaveWaysCode(std::uint8_t iw_code) {
    return interleaveWaysCount(iw_code) != 0;
}

HdmResult<HdmCapability> parseHdmImage(const Byte* image,
                                       std::size_t image_size) {
    if (image == nullptr || image_size < OFF_DECODER_BLOCKS) {
        return HdmError(HdmCode::TruncatedImage,
                        "image smaller than HDM capability header");
    }

    const std::size_t payload = image_size - OFF_DECODER_BLOCKS;
    if (payload % DECODER_BLOCK_SIZE != 0) {
        return HdmError(HdmCode::TruncatedImage,
                        "image size is not a whole number of decoder blocks");
    }
    const unsigned decoder_count =
        static_cast<unsigned>(payload / DECODER_BLOCK_SIZE);

    HdmCapability cap;
    cap.vendor_id = loadLe16(image + OFF_CAP_HEADER_0);
    const std::uint32_t header1 = loadLe32(image + OFF_CAP_HEADER_1);
    cap.dvsec_id = static_cast<std::uint16_t>(
        getBits(header1, CAP_HDR1_DVSEC_ID_LSB, CAP_HDR1_DVSEC_ID_WIDTH));
    cap.revision = static_cast<std::uint8_t>(
        getBits(header1, CAP_HDR1_REV_LSB, CAP_HDR1_REV_WIDTH));
    cap.cap_length = static_cast<std::uint16_t>(
        getBits(header1, CAP_HDR1_LENGTH_LSB, CAP_HDR1_LENGTH_WIDTH));

    if (cap.dvsec_id != HDM_DECODER_DVSEC_ID) {
        return HdmError(HdmCode::UnsupportedCapability,
                        "DVSEC ID is not the HDM Decoder Capability (0x0005)");
    }
    if (cap.revision < 2 || cap.revision > HDR_MAX_SUPPORTED_REV) {
        return HdmError(HdmCode::UnsupportedRevision,
                        "only HDM decoder revision 2 (CXL 2.0) and 3 "
                        "(CXL 3.0) are supported");
    }

    const std::uint32_t global_ctrl =
        loadLe32(image + OFF_HDM_GLOBAL_CTRL);
    cap.decoder_enable =
        (global_ctrl & (1u << GLOBAL_CTRL_HDM_DECODER_ENABLE_LSB)) != 0;

    cap.decoders.reserve(decoder_count);
    for (unsigned i = 0; i < decoder_count; ++i) {
        const Byte* block =
            image + OFF_DECODER_BLOCKS + i * DECODER_BLOCK_SIZE;
        DecoderConfig dec;
        dec.index = static_cast<int>(i);
        dec.hpa_base = loadLe64(block + OFF_DEC_BASE_LO);
        dec.hpa_size = loadLe64(block + OFF_DEC_SIZE_LO);
        dec.raw_control = loadLe32(block + OFF_DEC_CTRL);
        dec.control = decodeControl(dec.raw_control);
        dec.target_list_low = loadLe64(block + OFF_DEC_TARGET_LIST_LO);
        dec.target_list_high = loadLe64(block + OFF_DEC_TARGET_LIST_HI);
        cap.decoders.push_back(dec);
    }
    return cap;
}

std::vector<Byte> buildHdmImage(const HdmCapability& cap) {
    const unsigned count =
        static_cast<unsigned>(cap.decoders.size());
    std::vector<Byte> image(requiredImageSize(count), 0);

    storeLe16(image.data() + OFF_CAP_HEADER_0, cap.vendor_id);
    std::uint32_t header1 = 0;
    header1 = setBits(header1, CAP_HDR1_DVSEC_ID_LSB,
                      CAP_HDR1_DVSEC_ID_WIDTH,
                      static_cast<std::uint32_t>(cap.dvsec_id));
    header1 = setBits(header1, CAP_HDR1_REV_LSB, CAP_HDR1_REV_WIDTH,
                      static_cast<std::uint32_t>(cap.revision));
    const std::uint16_t length =
        cap.cap_length != 0
            ? cap.cap_length
            : static_cast<std::uint16_t>(requiredImageSize(count));
    header1 = setBits(header1, CAP_HDR1_LENGTH_LSB, CAP_HDR1_LENGTH_WIDTH,
                      static_cast<std::uint32_t>(length));
    storeLe32(image.data() + OFF_CAP_HEADER_1, header1);

    if (cap.decoder_enable) {
        storeLe32(image.data() + OFF_HDM_GLOBAL_CTRL,
                  1u << GLOBAL_CTRL_HDM_DECODER_ENABLE_LSB);
    }

    for (const DecoderConfig& dec : cap.decoders) {
        const unsigned i = static_cast<unsigned>(dec.index);
        Byte* block = image.data() + OFF_DECODER_BLOCKS +
                      i * DECODER_BLOCK_SIZE;
        storeLe64(block + OFF_DEC_BASE_LO, dec.hpa_base);
        storeLe64(block + OFF_DEC_SIZE_LO, dec.hpa_size);
        storeLe32(block + OFF_DEC_CTRL,
                  dec.raw_control != 0 ? dec.raw_control
                                       : encodeControl(dec.control));
        storeLe64(block + OFF_DEC_TARGET_LIST_LO, dec.target_list_low);
        storeLe64(block + OFF_DEC_TARGET_LIST_HI, dec.target_list_high);
    }
    return image;
}

}  // namespace hdm
}  // namespace cxl
