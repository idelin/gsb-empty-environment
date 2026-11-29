#include "cmaf_audit/cmaf_audit.h"

#include "auditor_impl.h"
#include "detail.h"

#include <cstring>

namespace cmaf_audit {

using detail::AuditException;
using detail::Box;
using detail::ByteReader;
using detail::failAt;
using detail::fourcc;
using detail::parseTopLevel;

namespace {

constexpr uint32_t kMoov = ('m' << 24) | ('o' << 16) | ('o' << 8) | 'v';
constexpr uint32_t kMoof = ('m' << 24) | ('o' << 16) | ('o' << 8) | 'f';
constexpr uint32_t kMdat = ('m' << 24) | ('d' << 16) | ('a' << 8) | 't';
constexpr uint32_t kMfhd = ('m' << 24) | ('f' << 16) | ('h' << 8) | 'd';
constexpr uint32_t kTraf = ('t' << 24) | ('r' << 16) | ('a' << 8) | 'f';
constexpr uint32_t kTenc = ('t' << 24) | ('e' << 16) | ('n' << 8) | 'c';

const Box* findDeep(const Box& root, uint32_t type) {
    for (const Box& child : root.children) {
        if (child.type == type) {
            return &child;
        }
        const Box* nested = findDeep(child, type);
        if (nested != nullptr) {
            return nested;
        }
    }
    return nullptr;
}

}  // namespace

ByteReader Auditor::Impl::reader(const Box& box, uint64_t begin) {
    const uint8_t* p = data + (begin - data_base);
    const uint8_t* e = data + (box.content_end - data_base);
    return ByteReader(p, e, begin);
}

FullHeader Auditor::Impl::readFull(const Box& box) {
    ByteReader r = reader(box, box.payload_begin());
    FullHeader header;
    header.version = r.u8();
    header.flags = r.u24();
    return header;
}

Auditor::Impl::TencInfo Auditor::Impl::parseTenc(const Box& box) {
    ByteReader r = reader(box, box.payload_begin());
    uint8_t version = r.u8();
    r.skip(3);
    TencInfo info;
    r.u8();
    info.per_sample_iv_size = r.u8();
    const uint8_t* kid = r.bytes(16);
    std::memcpy(info.kid.data(), kid, 16);
    (void)version;
    if (info.per_sample_iv_size != 8 && info.per_sample_iv_size != 16) {
        failAt(AuditErrorCode::kUnsupportedIvSize,
               "tenc per_sample_iv_size must be 8 or 16 for per-sample senc",
               box.begin);
    }
    return info;
}

void Auditor::Impl::cacheMoovTenc(const Box& moov) {
    const Box* tenc = findDeep(moov, kTenc);
    if (tenc != nullptr) {
        global_tenc = parseTenc(*tenc);
    }
}

void Auditor::Impl::processMoof(const Box& moof,
                                const std::vector<const Box*>& following_mdats) {
    std::vector<const Box*> mfhd_boxes = moof.findAll(kMfhd);
    if (mfhd_boxes.empty()) {
        failAt(AuditErrorCode::kMissingMfhd, "moof must contain exactly one mfhd",
               moof.begin);
    }
    if (mfhd_boxes.size() > 1) {
        failAt(AuditErrorCode::kDuplicateMfhd, "moof contains more than one mfhd",
               mfhd_boxes[1]->begin);
    }

    const Box& mfhd = *mfhd_boxes.front();
    FullHeader mfhd_full = readFull(mfhd);
    ByteReader mfhd_reader = reader(mfhd, mfhd.payload_begin() + 4);
    uint32_t sequence = mfhd_reader.u32();
    (void)mfhd_full;

    if (last_sequence.has_value() && sequence <= *last_sequence) {
        failAt(AuditErrorCode::kSequenceRegression,
               "media sequence number regressed or repeated (replay detected)",
               mfhd.begin);
    }
    last_sequence = sequence;

    std::vector<const Box*> traf_boxes = moof.findAll(kTraf);
    if (traf_boxes.empty()) {
        failAt(AuditErrorCode::kMalformedFragment, "moof contains no traf box",
               moof.begin);
    }

    FragmentAudit fragment;
    fragment.sequence_number = sequence;
    fragment.moof_offset = moof.begin;
    if (!following_mdats.empty()) {
        fragment.mdat_payload_begin = following_mdats.front()->content_begin;
        fragment.mdat_payload_end = following_mdats.back()->content_end;
    }

    for (const Box* traf : traf_boxes) {
        fragment.trafs.push_back(processTraf(*traf, moof, following_mdats));
    }
    result.fragments.push_back(std::move(fragment));
}

Auditor::Auditor() : impl_(std::make_unique<Impl>()) {}
Auditor::~Auditor() = default;

const AuditResult& Auditor::feed(const uint8_t* in_data, std::size_t size) {
    if (impl_->fatal) {
        return impl_->result;
    }
    impl_->data = in_data;
    impl_->data_base = impl_->stream_offset;

    try {
        std::vector<Box> top = parseTopLevel(in_data, size, impl_->stream_offset);
        for (std::size_t i = 0; i < top.size(); ++i) {
            const Box& box = top[i];
            if (box.type == kMoov) {
                impl_->cacheMoovTenc(box);
                continue;
            }
            if (box.type != kMoof) {
                continue;
            }
            std::vector<const Box*> mdats;
            for (std::size_t j = i + 1; j < top.size() && top[j].type != kMoof; ++j) {
                if (top[j].type == kMdat) {
                    mdats.push_back(&top[j]);
                }
            }
            impl_->processMoof(box, mdats);
        }
        impl_->stream_offset += size;
    } catch (const AuditException& ex) {
        impl_->fatal = true;
        AuditError error;
        error.code = ex.code;
        error.message = ex.what();
        error.offset = ex.offset;
        error.has_offset = ex.has_offset;
        impl_->result.errors.push_back(std::move(error));
    }
    return impl_->result;
}

const AuditResult& Auditor::result() const noexcept { return impl_->result; }

void Auditor::reset() noexcept {
    impl_->result = AuditResult{};
    impl_->fatal = false;
    impl_->stream_offset = 0;
    impl_->data = nullptr;
    impl_->data_base = 0;
    impl_->last_sequence.reset();
    impl_->global_tenc.reset();
    impl_->iv_history.clear();
}

AuditResult auditBuffer(const uint8_t* data, std::size_t size) {
    Auditor auditor;
    auditor.feed(data, size);
    return auditor.result();
}

const char* auditErrorCodeName(AuditErrorCode code) noexcept {
    switch (code) {
        case AuditErrorCode::kNone: return "None";
        case AuditErrorCode::kBoxSizeTooSmall: return "BoxSizeTooSmall";
        case AuditErrorCode::kInvalidLargeSize: return "InvalidLargeSize";
        case AuditErrorCode::kBoxTruncated: return "BoxTruncated";
        case AuditErrorCode::kBoxExceedsParent: return "BoxExceedsParent";
        case AuditErrorCode::kMalformedFragment: return "MalformedFragment";
        case AuditErrorCode::kMissingMfhd: return "MissingMfhd";
        case AuditErrorCode::kDuplicateMfhd: return "DuplicateMfhd";
        case AuditErrorCode::kSequenceRegression: return "SequenceRegression";
        case AuditErrorCode::kMissingTfhd: return "MissingTfhd";
        case AuditErrorCode::kDuplicateTfhd: return "DuplicateTfhd";
        case AuditErrorCode::kMissingTrackId: return "MissingTrackId";
        case AuditErrorCode::kMissingSampleSize: return "MissingSampleSize";
        case AuditErrorCode::kMissingMdat: return "MissingMdat";
        case AuditErrorCode::kSampleOffsetOverflow: return "SampleOffsetOverflow";
        case AuditErrorCode::kSampleRangeOutsideMdat: return "SampleRangeOutsideMdat";
        case AuditErrorCode::kSampleOverlap: return "SampleOverlap";
        case AuditErrorCode::kDuplicateSenc: return "DuplicateSenc";
        case AuditErrorCode::kMissingSaiz: return "MissingSaiz";
        case AuditErrorCode::kMissingSaio: return "MissingSaio";
        case AuditErrorCode::kUnsupportedIvSize: return "UnsupportedIvSize";
        case AuditErrorCode::kSencCountMismatch: return "SencCountMismatch";
        case AuditErrorCode::kSencPayloadSizeMismatch: return "SencPayloadSizeMismatch";
        case AuditErrorCode::kSaizMismatch: return "SaizMismatch";
        case AuditErrorCode::kSaioMismatch: return "SaioMismatch";
        case AuditErrorCode::kSubsampleSizeMismatch: return "SubsampleSizeMismatch";
        case AuditErrorCode::kCtrCounterOverflow: return "CtrCounterOverflow";
        case AuditErrorCode::kIvReuse: return "IvReuse";
        case AuditErrorCode::kCtrCounterOverlap: return "CtrCounterOverlap";
    }
    return "Unknown";
}

}  // namespace cmaf_audit
