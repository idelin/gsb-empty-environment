#include "cxl/hdm/hdm_router.h"

namespace cxl {
namespace hdm {

unsigned waysFromCode(std::uint8_t iw_code) {
    return interleaveWaysCount(iw_code);
}

unsigned interleaveTargetIndex(std::uint64_t offset,
                               std::uint64_t granularity,
                               std::uint8_t iw_code) {
    if (granularity == 0) {
        return 0;
    }
    const unsigned ways = interleaveWaysCount(iw_code);
    const std::uint64_t index = offset / granularity;

    // CXL 2.0/3.0 non-power-of-two interleave uses a plain modulo map.
    switch (iw_code) {
        case 5:  // 3-way
            return static_cast<unsigned>(index % 3);
        case 6:  // 6-way
            return static_cast<unsigned>(index % 6);
        case 7:  // 12-way
            return static_cast<unsigned>(index % 12);
        default:
            break;
    }

    // Power-of-two interleave uses the spec XOR-map defined on the bits of
    // the granularity index. x and y are the low and high bytes of the
    // granularity index (each y-step therefore spans 256 blocks, matching
    // the CXL 2.0/3.0 HDM decoder example sequences).
    const std::uint64_t x = index & 0xFFu;
    const std::uint64_t y = (index >> 8) & 0xFFu;
    switch (ways) {
        case 1:
            return 0;
        case 2:
            return static_cast<unsigned>((x ^ y) & 0x1u);
        case 4:
            return static_cast<unsigned>(
                (((x ^ y) & 0x1u)) |
                ((((x >> 2) ^ (y >> 2)) & 0x1u) << 1));
        case 8:
            return static_cast<unsigned>(
                ((x ^ y) & 0x1u) |
                ((((x >> 2) ^ (y >> 2)) & 0x1u) << 1) |
                ((((x >> 4) ^ (y >> 4)) & 0x1u) << 2));
        case 16:
            return static_cast<unsigned>(
                ((x ^ y) & 0x1u) |
                ((((x >> 2) ^ (y >> 2)) & 0x1u) << 1) |
                ((((x >> 4) ^ (y >> 4)) & 0x1u) << 2) |
                ((((x >> 6) ^ (y >> 6)) & 0x1u) << 3));
        default:
            return 0;
    }
}

HdmResult<RoutingResult> routeHpa(const DecoderConfig& dec,
                                  std::uint64_t hpa) {
    if (!dec.control.committed) {
        return HdmError(HdmCode::HpaNotMapped,
                        "decoder is not committed");
    }
    if (dec.hpa_size == 0 ||
        !rangeContains(dec.hpa_base, dec.hpa_size, hpa, 1)) {
        return HdmError(HdmCode::HpaNotMapped,
                        "HPA is outside the decoder range");
    }

    const std::uint64_t offset = hpa - dec.hpa_base;
    const std::uint64_t granularity =
        interleaveGranularityBytes(dec.control.interleave_granularity);
    const unsigned ways =
        interleaveWaysCount(dec.control.interleave_ways);
    if (granularity == 0 || ways == 0) {
        return HdmError(HdmCode::InvalidInterleaveGranularity,
                        "decoder carries an illegal IG/IW encoding");
    }

    const unsigned target =
        interleaveTargetIndex(offset, granularity,
                              dec.control.interleave_ways);
    if ((dec.target_list_low & (std::uint64_t(1) << target)) == 0) {
        return HdmError(HdmCode::UnknownTargetPort,
                        "computed target port is not enabled in Target List");
    }

    RoutingResult result;
    result.decoder_index = dec.index;
    result.target_port = target;
    // DPA = (HPA offset) / ways for interleaved decoders; one-way decoders
    // keep the identity mapping.
    result.dpa_offset = ways > 1 ? offset / ways : offset;
    return result;
}

HdmResult<RoutingResult> routeHpa(const HdmCapability& cap,
                                  std::uint64_t hpa) {
    const DecoderConfig* owner = nullptr;
    for (const DecoderConfig& dec : cap.decoders) {
        if (!dec.control.committed || dec.hpa_size == 0) {
            continue;
        }
        if (rangeContains(dec.hpa_base, dec.hpa_size, hpa, 1)) {
            if (owner != nullptr) {
                return HdmError(HdmCode::HpaRangeOverlap,
                                "multiple committed decoders claim this HPA");
            }
            owner = &dec;
        }
    }
    if (owner == nullptr) {
        return HdmError(HdmCode::HpaNotMapped,
                        "no committed decoder contains the HPA");
    }
    return routeHpa(*owner, hpa);
}

}  // namespace hdm
}  // namespace cxl
