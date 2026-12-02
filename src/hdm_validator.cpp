#include "cxl/hdm/hdm_validator.h"

namespace cxl {
namespace hdm {

namespace {

void report(ValidationReport& report, HdmCode code, int index,
            const char* detail) {
    report.add(code, static_cast<std::size_t>(-1), index, detail);
}

}  // namespace

ValidationReport validateDecoder(const DecoderConfig& dec,
                                 bool is_endpoint) {
    ValidationReport r;
    const bool size_zero = dec.hpa_size == 0;
    if (size_zero) {
        report(r, HdmCode::SizeIsZero, dec.index,
               "HDM decoder size must be non-zero");
    }

    if ((dec.hpa_base % HPA_ALIGNMENT_256MB) != 0) {
        report(r, HdmCode::BaseNot256MbAligned, dec.index,
               "HPA base is not 256MB aligned");
    }
    if (!size_zero && (dec.hpa_size % HPA_ALIGNMENT_256MB) != 0) {
        report(r, HdmCode::SizeNot256MbAligned, dec.index,
               "HPA size is not a non-zero multiple of 256MB");
    }
    if (!size_zero && !rangeNoWrap(dec.hpa_base, dec.hpa_size)) {
        report(r, HdmCode::AddressRangeWraps64Bit, dec.index,
               "base + size wraps the 64-bit HPA space");
    }

    if (dec.control.reserved_bits_set) {
        report(r, HdmCode::ReservedControlBitsSet, dec.index,
               "RsvdP/Rsvd bits of the control register are set");
    }

    if (!isValidInterleaveWaysCode(dec.control.interleave_ways)) {
        report(r, HdmCode::InvalidInterleaveWays, dec.index,
               "interleave ways encoding is reserved/illegal");
    }
    const std::uint64_t granularity =
        interleaveGranularityBytes(dec.control.interleave_granularity);
    if (granularity == 0) {
        report(r, HdmCode::InvalidInterleaveGranularity, dec.index,
               "interleave granularity encoding is outside 0..15");
    }

    if (is_endpoint && dec.control.interleave_ways != 0) {
        report(r, HdmCode::EndpointMustBeOneWay, dec.index,
               "Type-3 endpoint decoders must be one-way (IW code 0)");
    }

    // Target type 2 exists only in CXL 3.x; the parser rejects revisions
    // outside 2..3, so only 0/1/2 can reach this point.
    if (dec.control.target_type > 2) {
        report(r, HdmCode::InvalidTargetType, dec.index,
               "target type encoding is reserved");
    }

    // Uncommitted decoders are not part of the active decode map.
    if (!dec.control.committed) {
        if (dec.control.committing) {
            report(r, HdmCode::CommitStateConflict, dec.index,
                   "Committing asserted while Committed is clear");
        }
        return r;
    }

    if (dec.control.committing) {
        report(r, HdmCode::CommitStateConflict, dec.index,
               "Committing remains asserted after Committed is set");
    }

    if (isValidInterleaveWaysCode(dec.control.interleave_ways)) {
        const unsigned ways =
            interleaveWaysCount(dec.control.interleave_ways);
        const unsigned targets = dec.targetCount();
        if (targets != ways) {
            report(r, HdmCode::TargetCountMismatch, dec.index,
                   "popcount(target list) must equal the interleave ways");
        }

        if (granularity != 0 && !size_zero) {
            const std::uint64_t stride =
                granularity * static_cast<std::uint64_t>(ways);
            if (stride > dec.hpa_size) {
                report(r, HdmCode::GranularityLargerThanRange, dec.index,
                       "granularity * ways must not exceed the decoder size");
            }
        }
    }

    return r;
}

ValidationReport validateDecoderSet(const HdmCapability& cap,
                                    bool is_endpoint,
                                    std::uint64_t dpa_capacity) {
    ValidationReport r;
    if (cap.decoders.empty()) {
        r.add(HdmCode::EmptyDecoderSet, "HDM capability has no decoder block");
        return r;
    }

    for (const DecoderConfig& dec : cap.decoders) {
        ValidationReport one = validateDecoder(dec, is_endpoint);
        for (const HdmError& e : one.errors()) {
            r.add(e.code, static_cast<std::size_t>(-1), dec.index, e.detail);
        }
    }

    // Same-level committed HPA ranges must never overlap.
    for (std::size_t i = 0; i < cap.decoders.size(); ++i) {
        const DecoderConfig& a = cap.decoders[i];
        if (!a.control.committed) {
            continue;
        }
        if (is_endpoint) {
            // Endpoint decoders partition DPA rather than the HPA space;
            // their commit order is validated by the DPA logic below.
            continue;
        }
        for (std::size_t j = i + 1; j < cap.decoders.size(); ++j) {
            const DecoderConfig& b = cap.decoders[j];
            if (!b.control.committed) {
                continue;
            }
            if (rangeOverlaps(a.hpa_base, a.hpa_size,
                              b.hpa_base, b.hpa_size)) {
                r.add(HdmCode::HpaRangeOverlap, static_cast<std::size_t>(-1),
                      b.index,
                      "committed decoder overlaps an earlier committed one");
            }
        }
    }

    if (is_endpoint) {
        // Decoder Commit Order: committed decoders must be a prefix of the
        // index space with no skipped index. Because endpoint decoders are
        // one-way and committed in order, their DPA allocations form a
        // contiguous, non-overlapping run starting at DPA 0 whose cumulative
        // length must stay within the device DPA capacity.
        std::uint64_t allocated_dpa = 0;
        bool prefix_closed = false;
        for (std::size_t i = 0; i < cap.decoders.size(); ++i) {
            const DecoderConfig& dec = cap.decoders[i];
            if (!dec.control.committed) {
                prefix_closed = true;
                continue;
            }
            if (prefix_closed) {
                r.add(HdmCode::DpaGapInCommitOrder,
                      static_cast<std::size_t>(-1), dec.index,
                      "decoder committed after an uncommitted index "
                      "(skipped/duplicate decoder commit)");
                continue;
            }

            if (!rangeNoWrap(allocated_dpa, dec.hpa_size)) {
                r.add(HdmCode::AddressRangeWraps64Bit,
                      static_cast<std::size_t>(-1), dec.index,
                      "cumulative DPA allocation wraps the 64-bit space");
                continue;
            }
            if (dpa_capacity != 0 &&
                (allocated_dpa > dpa_capacity ||
                 dec.hpa_size > (dpa_capacity - allocated_dpa))) {
                r.add(HdmCode::DpaExceedsDeviceCapacity,
                      static_cast<std::size_t>(-1), dec.index,
                      "DPA range falls outside the device DPA capacity");
            }
            allocated_dpa += dec.hpa_size;
        }
    }
    return r;
}

}  // namespace hdm
}  // namespace cxl
