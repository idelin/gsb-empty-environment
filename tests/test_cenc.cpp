#include "cmaf_audit/cmaf_audit.h"
#include "test_framework.h"
#include "mp4_builder.h"
#include "test_helpers.h"

using namespace cmaf_test;

namespace {

BuiltFragment encrypted(uint32_t sequence,
                        const std::vector<std::pair<uint32_t, std::vector<uint8_t>>>& samples,
                        uint8_t iv_size = 8,
                        bool subsamples = false,
                        uint32_t track_id = 1) {
    return buildFragment(
        makeEncryptedFragment(sequence, track_id, samples, iv_size, subsamples));
}

}  // namespace

CMAF_TEST(validCencMultiFragmentPassesFullAudit) {
    Bytes stream = concatRelocated({
        encrypted(1, {{16u, iv8(0x1000)}, {32u, iv8(0x1001)}}),
        encrypted(2, {{48u, iv8(0x2000)}, {16u, iv8(0x2001)}}),
        encrypted(3, {{64u, iv8(0x3000)}})});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(result.ok());
    CHECK_EQ(result.fragments.size(), 3u);
    CHECK(result.fragments[0].trafs[0].encrypted);
    CHECK_EQ(result.fragments[0].trafs[0].samples[0].iv, iv8(0x1000));
}

CMAF_TEST(validSubsampleAuditWithStrictEquality) {
    BuiltFragment built = encrypted(
        1, {{24u, iv8(0x50)}, {40u, iv8(0x51)}}, 8, true);
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(result.ok());
    const auto& sample = result.fragments[0].trafs[0].samples[0];
    CHECK(sample.has_subsamples);
    CHECK_EQ(sample.subsamples.size(), 1u);
    CHECK_EQ(static_cast<uint32_t>(sample.subsamples[0].clear_bytes) +
                 sample.subsamples[0].protected_bytes,
             sample.size);
}

CMAF_TEST(subsampleTotalExceedingSampleSizeRejected) {
    BuiltFragment built = encrypted(
        1, {{24u, iv8(0x60)}, {40u, iv8(0x61)}}, 8, true);
    std::size_t records =
        static_cast<std::size_t>(built.layout.senc_records_begin);
    uint16_t sub_count =
        static_cast<uint16_t>(
            (built.bytes[records + 8] << 8) | built.bytes[records + 9]);
    CHECK_EQ(sub_count, 1u);
    std::size_t protected_field = records + 8 + 2 + 2;
    patchU32At(built.bytes, protected_field, 1000u);

    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSubsampleSizeMismatch);
}

CMAF_TEST(sencCountMismatchRejected) {
    BuiltFragment built = encrypted(1, {{16u, iv8(1)}, {16u, iv8(2)}});
    patchU32At(built.bytes,
               static_cast<std::size_t>(
                   built.layout.senc_sample_count_field_abs),
               1u);
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSencCountMismatch);
}

CMAF_TEST(saizEntrySizeMismatchRejected) {
    BuiltFragment built = encrypted(1, {{16u, iv8(1)}, {16u, iv8(2)}});
    std::size_t entry =
        static_cast<std::size_t>(built.layout.saiz_first_entry_abs);
    built.bytes[entry] = static_cast<uint8_t>(built.bytes[entry] + 1u);
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSaizMismatch);
}

CMAF_TEST(saioPointingAwayFromSencRejected) {
    BuiltFragment built = encrypted(1, {{16u, iv8(1)}});
    std::size_t field =
        static_cast<std::size_t>(built.layout.saio_offset_field_abs);
    patchU32At(built.bytes, field, static_cast<uint32_t>(field) + 12u);
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kSaioMismatch);
}

CMAF_TEST(crossFragmentIvReuseRejected) {
    Bytes stream = concatRelocated({
        encrypted(1, {{16u, iv8(0xABCDEF)}}),
        encrypted(2, {{16u, iv8(0xABCDEF)}})});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kIvReuse);
}

CMAF_TEST(sameIvUnderDifferentKidIsAllowed) {
    Bytes stream = concatRelocated({
        encrypted(1, {{16u, iv8(0x777)}}, 8, false, 1),
        encrypted(2, {{16u, iv8(0x777)}}, 8, false, 2)});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(result.ok());
}

CMAF_TEST(sixteenByteIvCounterOverlapRejected) {
    BuiltFragment first = encrypted(
        1, {{32u, iv16(0xAA, 0x10)}}, 16);
    BuiltFragment second = encrypted(
        2, {{32u, iv16(0xAA, 0x11)}}, 16);
    Bytes stream = concatRelocated({std::move(first), std::move(second)});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kCtrCounterOverlap);
}

CMAF_TEST(sixteenByteIvAdjacentCounterSpansAreAllowed) {
    BuiltFragment first = encrypted(
        1, {{16u, iv16(0xBB, 0x00)}}, 16);
    BuiltFragment second = encrypted(
        2, {{16u, iv16(0xBB, 0x01)}}, 16);
    Bytes stream = concatRelocated({std::move(first), std::move(second)});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(result.ok());
}

CMAF_TEST(eightByteIvDifferentValuesAreDistinctKeystreams) {
    Bytes stream = concatRelocated({
        encrypted(1, {{16u, iv8(0x01)}}),
        encrypted(2, {{16u, iv8(0x02)}})});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(result.ok());
}

CMAF_TEST(versionOneSaioIsAccepted) {
    TrafSpec traf = makeEncryptedTraf(1, {{16u, iv8(0x90)}});
    traf.saio.version = 1;
    FragmentSpec spec;
    spec.sequence = 1;
    spec.trafs.push_back(std::move(traf));
    BuiltFragment built = buildFragment(spec);
    auto result = cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(result.ok());
}

CMAF_TEST(cbcsSchemeSkipsCtrKeystreamReuseTracking) {
    FragmentSpec first_spec =
        makeEncryptedFragment(1, 1, {{16u, iv8(0x4242)}});
    first_spec.trafs[0].scheme = "cbcs";
    FragmentSpec second_spec =
        makeEncryptedFragment(2, 1, {{16u, iv8(0x4242)}});
    second_spec.trafs[0].scheme = "cbcs";
    Bytes stream = concatRelocated({
        buildFragment(first_spec), buildFragment(second_spec)});
    auto result = cmaf_audit::auditBuffer(stream.data(), stream.size());
    CHECK(result.ok());
    CHECK_EQ(result.fragments[0].trafs[0].scheme, std::string("cbcs"));
}

CMAF_TEST(missingSaizRejected) {
    FragmentSpec spec =
        makeEncryptedFragment(1, 1, {{16u, iv8(1)}});
    spec.trafs[0].saiz.present = false;
    BuiltFragment built = buildFragment(spec);
    auto result =
        cmaf_audit::auditBuffer(built.bytes.data(), built.bytes.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kMissingSaiz);
}
