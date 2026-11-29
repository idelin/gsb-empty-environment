#include "cmaf_audit/cmaf_audit.h"
#include "test_framework.h"
#include "mp4_builder.h"
#include "test_helpers.h"

using namespace cmaf_test;

namespace {

TrafSpec makePlainTraf(uint32_t track_id,
                       std::vector<std::vector<uint32_t>> trun_sizes) {
    TrafSpec traf;
    traf.tfhd.track_id = track_id;
    traf.tfhd.default_base_is_moof = true;
    traf.senc.present = false;
    traf.saiz.present = false;
    traf.saio.present = false;
    traf.tenc.present = false;
    traf.include_schm = false;
    for (const auto& sizes : trun_sizes) {
        TrunSpec trun;
        trun.flags = 0x000301;
        trun.data_offset = 0;
        for (uint32_t size : sizes) {
            TrunSampleSpec sample;
            sample.size = size;
            trun.samples.push_back(sample);
        }
        traf.truns.push_back(trun);
    }
    return traf;
}

FragmentSpec plainFragment(uint32_t sequence, TrafSpec traf) {
    FragmentSpec spec;
    spec.sequence = sequence;
    spec.trafs.push_back(std::move(traf));
    return spec;
}

}  // namespace

CMAF_TEST(multipleTrunsProduceContiguousSampleRanges) {
    TrafSpec traf = makePlainTraf(7, {{10u, 20u}, {30u}});
    BuiltFragment built = buildFragment(plainFragment(1, traf));
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(result.ok());
    const auto& samples = result.fragments[0].trafs[0].samples;
    CHECK_EQ(samples.size(), 3u);
    CHECK_EQ(samples[0].file_offset, built.layout.mdat_payload_begin);
    CHECK_EQ(samples[0].size, 10u);
    CHECK_EQ(samples[1].file_offset,
             built.layout.mdat_payload_begin + 10u);
    CHECK_EQ(samples[2].file_offset,
             built.layout.mdat_payload_begin + 30u);
    CHECK_EQ(samples[2].trun_index, 1u);
}

CMAF_TEST(defaultSampleSizeUsedWhenTrunOmitsPerSampleSize) {
    TrafSpec traf;
    traf.tfhd.track_id = 3;
    traf.tfhd.default_base_is_moof = true;
    traf.tfhd.default_sample_size = 12;
    traf.senc.present = false;
    traf.saiz.present = false;
    traf.saio.present = false;
    traf.tenc.present = false;
    traf.include_schm = false;
    TrunSpec trun;
    trun.flags = 0x000101;
    trun.data_offset = 0;
    trun.samples.resize(3);
    traf.truns.push_back(trun);

    BuiltFragment built = buildFragment(plainFragment(1, std::move(traf)));
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(result.ok());
    CHECK_EQ(result.fragments[0].trafs[0].samples.size(), 3u);
    CHECK_EQ(result.fragments[0].trafs[0].samples[1].size, 12u);
}

CMAF_TEST(negativeDataOffsetPointingIntoMoofRejected) {
    TrafSpec traf = makePlainTraf(1, {{16u}});
    traf.tfhd.default_base_is_moof = false;
    FragmentSpec fs = plainFragment(1, traf);
    BuiltFragment probe = buildFragment(fs);
    traf.tfhd.base_data_offset = probe.layout.mdat_payload_begin;
    fs.trafs = {traf};
    BuiltFragment built = buildFragment(fs);
    std::size_t field =
        static_cast<std::size_t>(built.layout.data_offset_field_abs);
    int32_t evil = -static_cast<int32_t>(
        static_cast<int64_t>(built.layout.mdat_payload_begin) -
        static_cast<int64_t>(built.layout.moof_end - 4));
    patchU32At(built.bytes, field, static_cast<uint32_t>(evil));

    auto result = cmaf_audit::auditBuffer(built.bytes.data(),
                                          built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSampleRangeOutsideMdat);
}

CMAF_TEST(sampleRangePastMdatEndRejected) {
    BuiltFragment built =
        buildFragment(plainFragment(1, makePlainTraf(1, {{16u}})));
    std::size_t field =
        static_cast<std::size_t>(built.layout.data_offset_field_abs);
    int32_t shifted = static_cast<int32_t>(
        built.layout.mdat_payload_begin - built.layout.moof_end + 4);
    patchU32At(built.bytes, field, static_cast<uint32_t>(shifted));

    auto result = cmaf_audit::auditBuffer(built.bytes.data(),
                                          built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSampleRangeOutsideMdat);
}

CMAF_TEST(negativeDataOffsetUnderflowRejected) {
    BuiltFragment built =
        buildFragment(plainFragment(1, makePlainTraf(1, {{16u}})));
    std::size_t field =
        static_cast<std::size_t>(built.layout.data_offset_field_abs);
    patchU32At(built.bytes, field, 0x80000000u);
    auto result =
        cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSampleOffsetOverflow);
}

CMAF_TEST(overlappingSamplesAcrossTrunsRejected) {
    TrafSpec traf = makePlainTraf(1, {{16u}});
    TrunSpec second;
    second.flags = 0x000301;
    second.data_offset = 0;
    second.samples.push_back({100, 16, 0, 0});
    traf.truns.push_back(second);
    BuiltFragment built = buildFragment(plainFragment(1, std::move(traf)));
    CHECK(built.layout.data_offset_fields.size() == 2u);
    std::size_t second_field =
        static_cast<std::size_t>(built.layout.data_offset_fields[1]);
    int32_t back_to_mdat = static_cast<int32_t>(
        built.layout.mdat_payload_begin - built.layout.moof_begin);
    patchU32At(built.bytes, second_field,
               static_cast<uint32_t>(back_to_mdat));

    auto result = cmaf_audit::auditBuffer(built.bytes.data(),
                                          built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSampleOverlap);
}

CMAF_TEST(sequenceRegressionRejectsReplay) {
    Bytes first = buildFragment(plainFragment(5, makePlainTraf(1, {{8u}}))).bytes;
    Bytes second = buildFragment(plainFragment(4, makePlainTraf(1, {{8u}}))).bytes;
    Bytes stream = first + second;
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSequenceRegression);
}

CMAF_TEST(sequenceEqualAlsoRejectedAsReplay) {
    Bytes first = buildFragment(plainFragment(9, makePlainTraf(1, {{8u}}))).bytes;
    Bytes second = buildFragment(plainFragment(9, makePlainTraf(1, {{8u}}))).bytes;
    Bytes stream = first + second;
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSequenceRegression);
}

CMAF_TEST(missingMfhdRejected) {
    Bytes traf_children = makeTfhd(TfhdSpec{});
    Bytes traf = box(tag('t', 'r', 'a', 'f'), traf_children);
    Bytes moof = box(tag('m', 'o', 'o', 'f'), traf);
    Bytes mdat = box(tag('m', 'd', 'a', 't'), Bytes(8, 0xCD));
    Bytes stream = moof + mdat;
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kMissingMfhd);
}

CMAF_TEST(missingMdatRejected) {
    BuiltFragment built =
        buildFragment(plainFragment(1, makePlainTraf(1, {{8u}})));
    built.bytes.resize(static_cast<std::size_t>(built.layout.moof_end));
    auto result =
        cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kMissingMdat);
}
