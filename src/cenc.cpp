#include "auditor_impl.h"
#include "detail.h"

#include <cstring>
#include <optional>

namespace cmaf_audit {

using detail::Box;
using detail::ByteReader;
using detail::checkedAdd64;
using detail::failAt;

namespace {

constexpr uint32_t kSenc = ('s' << 24) | ('e' << 16) | ('n' << 8) | 'c';
constexpr uint32_t kSaiz = ('s' << 24) | ('a' << 16) | ('i' << 8) | 'z';
constexpr uint32_t kSaio = ('s' << 24) | ('a' << 16) | ('i' << 8) | 'o';
constexpr uint32_t kTenc = ('t' << 24) | ('e' << 16) | ('n' << 8) | 'c';
constexpr uint32_t kSchm = ('s' << 24) | ('c' << 16) | ('h' << 8) | 'm';

constexpr uint32_t kSaizDefaultSize = 0x000001;
constexpr uint32_t kSencUseSubsamples = 0x000002;

struct SencSampleRecord {
    std::vector<uint8_t> iv;
    std::vector<SubsampleRange> subsamples;
    bool has_subsamples = false;
};

std::string fourccString(uint32_t value) {
    std::string out(4, '\0');
    out[0] = static_cast<char>((value >> 24) & 0xFF);
    out[1] = static_cast<char>((value >> 16) & 0xFF);
    out[2] = static_cast<char>((value >> 8) & 0xFF);
    out[3] = static_cast<char>(value & 0xFF);
    return out;
}

}  // namespace

void Auditor::Impl::auditCenc(
    const Box& traf,
    TrafAudit& out,
    const std::vector<GeometrySample>& geometry,
    const std::vector<const Box*>& mdats) {
    (void)mdats;
    std::vector<const Box*> senc_boxes = traf.findAll(kSenc);
    if (senc_boxes.empty()) {
        return;
    }
    if (senc_boxes.size() > 1) {
        failAt(AuditErrorCode::kDuplicateSenc, "traf contains more than one senc",
               senc_boxes[1]->begin);
    }
    const Box& senc = *senc_boxes.front();

    const Box* saiz = traf.find(kSaiz);
    if (saiz == nullptr) {
        failAt(AuditErrorCode::kMissingSaiz, "encrypted traf requires a saiz box",
               traf.begin);
    }
    const Box* saio = traf.find(kSaio);
    if (saio == nullptr) {
        failAt(AuditErrorCode::kMissingSaio, "encrypted traf requires a saio box",
               traf.begin);
    }

    TencInfo tenc;
    bool has_tenc = false;
    const Box* traf_tenc = traf.find(kTenc);
    if (traf_tenc == nullptr) {
        for (const Box& child : traf.children) {
            traf_tenc = child.find(kTenc);
            if (traf_tenc != nullptr) {
                break;
            }
        }
    }
    if (traf_tenc != nullptr) {
        tenc = parseTenc(*traf_tenc);
        has_tenc = true;
    } else if (global_tenc.has_value()) {
        tenc = *global_tenc;
        has_tenc = true;
    } else {
        tenc.per_sample_iv_size = 8;
        tenc.kid.fill(0);
    }
    out.encrypted = true;
    out.has_kid = has_tenc;
    out.kid = tenc.kid;

    const Box* schm = traf.find(kSchm);
    if (schm == nullptr) {
        for (const Box& child : traf.children) {
            schm = child.find(kSchm);
            if (schm != nullptr) {
                break;
            }
        }
    }
    if (schm != nullptr) {
        ByteReader schm_reader = reader(*schm, schm->payload_begin() + 4);
        schm_reader.u32();
        out.scheme = fourccString(schm_reader.u32());
    } else {
        out.scheme = "cenc";
    }

    FullHeader senc_full = readFull(senc);
    bool use_subsamples = (senc_full.flags & kSencUseSubsamples) != 0;
    ByteReader senc_reader = reader(senc, senc.payload_begin() + 4);
    uint32_t sample_count = senc_reader.u32();
    uint64_t records_begin = senc_reader.position();

    if (sample_count != geometry.size()) {
        failAt(AuditErrorCode::kSencCountMismatch,
               "senc sample_count must equal total trun samples in traf",
               senc.begin);
    }

    uint8_t iv_size = tenc.per_sample_iv_size;
    std::vector<SencSampleRecord> records;
    records.reserve(sample_count);
    for (uint32_t i = 0; i < sample_count; ++i) {
        SencSampleRecord record;
        const uint8_t* iv = senc_reader.bytes(iv_size);
        record.iv.assign(iv, iv + iv_size);
        if (use_subsamples) {
            record.has_subsamples = true;
            uint16_t subsample_count = senc_reader.u16();
            record.subsamples.reserve(subsample_count);
            for (uint16_t s = 0; s < subsample_count; ++s) {
                SubsampleRange range;
                range.clear_bytes = senc_reader.u16();
                range.protected_bytes = senc_reader.u32();
                record.subsamples.push_back(range);
            }
        }
        records.push_back(std::move(record));
    }
    uint64_t records_end = senc_reader.position();
    if (senc_reader.remaining() != 0) {
        failAt(AuditErrorCode::kSencPayloadSizeMismatch,
               "senc has trailing bytes beyond declared sample records", senc.begin);
    }
    uint64_t actual_senc_bytes = records_end - records_begin;

    FullHeader saiz_full = readFull(*saiz);
    ByteReader saiz_reader = reader(*saiz, saiz->payload_begin() + 4);
    uint8_t default_info_size = saiz_reader.u8();
    uint32_t saiz_count = saiz_reader.u32();
    if (saiz_count != sample_count) {
        failAt(AuditErrorCode::kSaizMismatch,
               "saiz sample_count must equal senc sample_count", saiz->begin);
    }
    uint64_t total_info_bytes = 0;
    for (uint32_t i = 0; i < saiz_count; ++i) {
        uint32_t entry_size = 0;
        if ((saiz_full.flags & kSaizDefaultSize) != 0) {
            entry_size = default_info_size;
        } else {
            entry_size = saiz_reader.u8();
        }
        total_info_bytes = checkedAdd64(
            total_info_bytes, entry_size, AuditErrorCode::kSaizMismatch,
            "saiz total auxiliary info length");
    }
    if (saiz_reader.remaining() != 0) {
        failAt(AuditErrorCode::kSaizMismatch,
               "saiz has trailing bytes beyond declared entries", saiz->begin);
    }
    if (total_info_bytes != actual_senc_bytes) {
        failAt(AuditErrorCode::kSaizMismatch,
               "sum of saiz entry sizes must equal actual senc record payload",
               saiz->begin);
    }

    FullHeader saio_full = readFull(*saio);
    ByteReader saio_reader = reader(*saio, saio->payload_begin() + 4);
    uint32_t offset_count = saio_reader.u32();
    if (offset_count != 1) {
        failAt(AuditErrorCode::kSaioMismatch,
               "single-track traf saio must contain exactly one offset", saio->begin);
    }
    uint64_t saio_offset = 0;
    if (saio_full.version == 0) {
        saio_offset = saio_reader.u32();
    } else {
        saio_offset = saio_reader.u64();
    }
    if (saio_reader.remaining() != 0) {
        failAt(AuditErrorCode::kSaioMismatch,
               "saio has trailing bytes beyond declared offsets", saio->begin);
    }
    if (saio_offset != records_begin ||
        checkedAdd64(saio_offset, total_info_bytes, AuditErrorCode::kSaioMismatch,
                     "saio auxiliary region end") != records_end) {
        failAt(AuditErrorCode::kSaioMismatch,
               "saio offset and saiz lengths do not bound the senc records exactly",
               saio->begin);
    }

    IvKey key;
    key.track_id = out.track_id;
    key.kid = out.kid;

    for (uint32_t i = 0; i < sample_count; ++i) {
        const GeometrySample& sample = geometry[i];
        const SencSampleRecord& record = records[i];
        SampleAudit& sample_audit = out.samples[i];
        sample_audit.iv = record.iv;
        sample_audit.has_subsamples = record.has_subsamples;
        sample_audit.subsamples = record.subsamples;

        uint64_t clear_total = 0;
        uint64_t protected_total = 0;
        if (record.has_subsamples) {
            for (const SubsampleRange& range : record.subsamples) {
                clear_total = checkedAdd64(
                    clear_total, range.clear_bytes,
                    AuditErrorCode::kSubsampleSizeMismatch,
                    "subsample clear length accumulation");
                protected_total = checkedAdd64(
                    protected_total, range.protected_bytes,
                    AuditErrorCode::kSubsampleSizeMismatch,
                    "subsample protected length accumulation");
            }
            uint64_t subsample_total = checkedAdd64(
                clear_total, protected_total,
                AuditErrorCode::kSubsampleSizeMismatch,
                "subsample total length");
            if (subsample_total != sample.size) {
                failAt(AuditErrorCode::kSubsampleSizeMismatch,
                       "sum of senc subsample clear+protected bytes must equal sample size",
                       sample.offset);
            }
        } else {
            protected_total = sample.size;
        }

        if (out.scheme == "cenc" && protected_total > 0) {
            trackIv(key, record.iv, protected_total, sample.offset);
        }
    }
}

void Auditor::Impl::trackIv(const IvKey& key,
                            const std::vector<uint8_t>& iv,
                            uint64_t protected_bytes,
                            uint64_t offending_offset) {
    uint64_t high64 = 0;
    uint64_t counter = 0;
    if (iv.size() == 8) {
        high64 = 0;
        for (uint8_t byte : iv) {
            high64 = (high64 << 8) | byte;
        }
        counter = 0;
    } else if (iv.size() == 16) {
        for (std::size_t i = 0; i < 8; ++i) {
            high64 = (high64 << 8) | iv[i];
        }
        for (std::size_t i = 8; i < 16; ++i) {
            counter = (counter << 8) | iv[i];
        }
    } else {
        failAt(AuditErrorCode::kUnsupportedIvSize,
               "per-sample IV must be 8 or 16 bytes", offending_offset);
    }

    uint64_t blocks = (protected_bytes + UINT64_C(15)) / UINT64_C(16);
    if (blocks > UINT64_MAX - counter) {
        failAt(AuditErrorCode::kCtrCounterOverflow,
               "CTR block counter span overflows the 64-bit counter",
               offending_offset);
    }
    uint64_t counter_end = counter + blocks;

    std::vector<IvRecord>& history = iv_history[key];
    for (const IvRecord& previous : history) {
        if (previous.iv == iv) {
            failAt(AuditErrorCode::kIvReuse,
                   "identical IV reused under the same (track_ID, KID)",
                   offending_offset);
        }
        if (previous.high64 == high64 &&
            counter < previous.counter_end &&
            previous.counter_begin < counter_end) {
            failAt(AuditErrorCode::kCtrCounterOverlap,
                   "CTR counter intervals overlap with identical high 64-bit prefix",
                   offending_offset);
        }
    }

    IvRecord entry;
    entry.iv = iv;
    entry.high64 = high64;
    entry.counter_begin = counter;
    entry.counter_end = counter_end;
    history.push_back(std::move(entry));
}

}  // namespace cmaf_audit
