#include "auditor_impl.h"
#include "detail.h"

#include <algorithm>
#include <optional>

namespace cmaf_audit {

using detail::Box;
using detail::ByteReader;
using detail::checkedAdd64;
using detail::failAt;
using detail::signedAdd;

namespace {

constexpr uint32_t kTfhd = ('t' << 24) | ('f' << 16) | ('h' << 8) | 'd';
constexpr uint32_t kTrun = ('t' << 24) | ('r' << 16) | ('u' << 8) | 'n';

constexpr uint32_t kTfhdBaseDataOffset = 0x000001;
constexpr uint32_t kTfhdDefaultSampleSize = 0x000020;
constexpr uint32_t kTfhdDefaultBaseIsMoof = 0x020000;
constexpr uint32_t kTrunDataOffset = 0x000001;
constexpr uint32_t kTrunFirstSampleFlags = 0x000004;
constexpr uint32_t kTrunSampleDuration = 0x000100;
constexpr uint32_t kTrunSampleSize = 0x000200;
constexpr uint32_t kTrunSampleFlags = 0x000400;
constexpr uint32_t kTrunSampleCto = 0x000800;

bool insideAnyMdat(uint64_t begin, uint64_t end,
                   const std::vector<const Box*>& mdats) {
    for (const Box* mdat : mdats) {
        if (begin >= mdat->content_begin && end <= mdat->content_end) {
            return true;
        }
    }
    return false;
}

}  // namespace

TrafAudit Auditor::Impl::processTraf(
    const Box& traf,
    const Box& moof,
    const std::vector<const Box*>& mdats) {
    std::vector<const Box*> tfhd_boxes = traf.findAll(kTfhd);
    if (tfhd_boxes.empty()) {
        failAt(AuditErrorCode::kMissingTfhd, "traf must contain a tfhd box",
               traf.begin);
    }
    if (tfhd_boxes.size() > 1) {
        failAt(AuditErrorCode::kDuplicateTfhd, "traf contains more than one tfhd",
               tfhd_boxes[1]->begin);
    }
    const Box& tfhd = *tfhd_boxes.front();
    FullHeader tfhd_full = readFull(tfhd);
    ByteReader tfhd_reader = reader(tfhd, tfhd.payload_begin() + 4);

    uint32_t track_id = tfhd_reader.u32();
    if (track_id == 0) {
        failAt(AuditErrorCode::kMissingTrackId, "tfhd track_ID must be non-zero",
               tfhd.begin);
    }

    uint64_t base_data_offset = 0;
    bool has_base = false;
    if ((tfhd_full.flags & kTfhdBaseDataOffset) != 0) {
        base_data_offset = tfhd_reader.u64();
        has_base = true;
    }
    if ((tfhd_full.flags & 0x000002) != 0) {
        tfhd_reader.u32();
    }
    uint32_t default_sample_duration = 0;
    uint32_t default_sample_size = 0;
    uint32_t default_sample_flags = 0;
    (void)default_sample_duration;
    (void)default_sample_flags;
    if ((tfhd_full.flags & 0x000008) != 0) {
        default_sample_duration = tfhd_reader.u32();
    }
    if ((tfhd_full.flags & kTfhdDefaultSampleSize) != 0) {
        default_sample_size = tfhd_reader.u32();
    }
    if ((tfhd_full.flags & 0x000040) != 0) {
        default_sample_flags = tfhd_reader.u32();
    }

    if ((tfhd_full.flags & kTfhdDefaultBaseIsMoof) != 0) {
        base_data_offset = moof.begin;
        has_base = true;
    }

    TrafAudit traf_audit;
    traf_audit.track_id = track_id;

    std::vector<Impl::GeometrySample> geometry;
    std::vector<const Box*> truns = traf.findAll(kTrun);

    for (uint32_t trun_index = 0; trun_index < truns.size(); ++trun_index) {
        const Box& trun = *truns[trun_index];
        FullHeader trun_full = readFull(trun);
        ByteReader r = reader(trun, trun.payload_begin() + 4);
        uint32_t sample_count = r.u32();

        uint64_t cursor = base_data_offset;
        if ((trun_full.flags & kTrunDataOffset) != 0) {
            int32_t data_offset = static_cast<int32_t>(r.u32());
            if (!has_base) {
                failAt(AuditErrorCode::kMalformedFragment,
                       "trun data_offset requires a resolvable base data offset",
                       trun.begin);
            }
            cursor = signedAdd(base_data_offset, data_offset,
                               AuditErrorCode::kSampleOffsetOverflow,
                               "trun data_offset");
        }
        if ((trun_full.flags & kTrunFirstSampleFlags) != 0) {
            r.u32();
        }

        for (uint32_t i = 0; i < sample_count; ++i) {
            if ((trun_full.flags & kTrunSampleDuration) != 0) {
                r.u32();
            }
            uint64_t sample_size = 0;
            if ((trun_full.flags & kTrunSampleSize) != 0) {
                sample_size = r.u32();
            } else if ((tfhd_full.flags & kTfhdDefaultSampleSize) != 0) {
                sample_size = default_sample_size;
            } else {
                failAt(AuditErrorCode::kMissingSampleSize,
                       "sample size absent from trun and tfhd has no default",
                       trun.begin);
            }
            if ((trun_full.flags & kTrunSampleFlags) != 0) {
                r.u32();
            }
            if ((trun_full.flags & kTrunSampleCto) != 0) {
                r.u32();
            }

            uint64_t sample_end = checkedAdd64(
                cursor, sample_size, AuditErrorCode::kSampleOffsetOverflow,
                "sample physical end");
            if (mdats.empty()) {
                failAt(AuditErrorCode::kMissingMdat,
                       "moof carries samples but no mdat box follows", moof.begin);
            }
            if (!insideAnyMdat(cursor, sample_end, mdats)) {
                failAt(AuditErrorCode::kSampleRangeOutsideMdat,
                       "sample range not fully contained in mdat payload", cursor);
            }

            Impl::GeometrySample sample;
            sample.offset = cursor;
            sample.size = sample_size;
            sample.trun_index = trun_index;
            sample.index_in_trun = i;
            geometry.push_back(sample);
            cursor = sample_end;
        }
    }

    std::vector<Impl::GeometrySample> sorted = geometry;
    std::sort(sorted.begin(), sorted.end(),
              [](const GeometrySample& a, const GeometrySample& b) {
                  if (a.offset != b.offset) {
                      return a.offset < b.offset;
                  }
                  return a.size < b.size;
              });
    for (std::size_t i = 1; i < sorted.size(); ++i) {
        uint64_t prev_end = checkedAdd64(
            sorted[i - 1].offset, sorted[i - 1].size,
            AuditErrorCode::kSampleOffsetOverflow, "overlap check sample end");
        if (prev_end > sorted[i].offset) {
            failAt(AuditErrorCode::kSampleOverlap,
                   "illegal overlap between sample physical ranges",
                   sorted[i].offset);
        }
    }

    for (const Impl::GeometrySample& sample : geometry) {
        SampleAudit audit_sample;
        audit_sample.file_offset = sample.offset;
        audit_sample.size = static_cast<uint32_t>(sample.size);
        audit_sample.trun_index = sample.trun_index;
        audit_sample.index_in_trun = sample.index_in_trun;
        traf_audit.samples.push_back(std::move(audit_sample));
    }

    auditCenc(traf, traf_audit, geometry, mdats);
    return traf_audit;
}

}  // namespace cmaf_audit
