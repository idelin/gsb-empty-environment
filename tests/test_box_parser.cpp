#include "cmaf_audit/cmaf_audit.h"
#include "test_framework.h"
#include "mp4_builder.h"
#include "test_helpers.h"

using namespace cmaf_test;

namespace {

Bytes minimalValidFragment() {
    auto traf = makeEncryptedTraf(1, {{16u, iv8(1)}, {32u, iv8(2)}});
    FragmentSpec spec;
    spec.sequence = 1;
    spec.trafs.push_back(traf);
    return buildFragment(spec).bytes;
}

}  // namespace

CMAF_TEST(validFragmentParsesWithoutErrors) {
    Bytes data = minimalValidFragment();
    auto result = cmaf_audit::auditBuffer(data.data(), data.size());
    CHECK(result.ok());
    CHECK_EQ(result.fragments.size(), 1u);
    CHECK_EQ(result.fragments[0].trafs.size(), 1u);
    CHECK_EQ(result.fragments[0].trafs[0].samples.size(), 2u);
}

CMAF_TEST(boxSizeSmallerThanEightRejected) {
    Bytes data = minimalValidFragment();
    patchU32At(data, 0, 3);
    auto result = cmaf_audit::auditBuffer(data.data(), data.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kBoxSizeTooSmall);
}

CMAF_TEST(truncatedBoxHeaderRejected) {
    Bytes data = minimalValidFragment();
    data.resize(5);
    auto result = cmaf_audit::auditBuffer(data.data(), data.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kBoxTruncated);
}

CMAF_TEST(boxDeclaringLargerSizeThanBufferRejected) {
    Bytes data = minimalValidFragment();
    patchU32At(data, 0, static_cast<uint32_t>(data.size() + 100));
    auto result = cmaf_audit::auditBuffer(data.data(), data.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kBoxTruncated);
}

CMAF_TEST(sixtyFourBitBoxSizeAcceptedAndRejectedWhenSmall) {
    Bytes payload(40, 0x11);
    Bytes mdat;
    putU32(mdat, 1);
    putU32(mdat, tag('m', 'd', 'a', 't'));
    putU64(mdat, 8 + 8 + payload.size());
    mdat.insert(mdat.end(), payload.begin(), payload.end());

    auto ok_result = cmaf_audit::auditBuffer(mdat.data(), mdat.size());
    CHECK(ok_result.ok());

    Bytes bad = mdat;
    bad.resize(bad.size() + 16, 0);
    for (std::size_t i = 0; i < 8; ++i) {
        bad[8 + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((12ull >> (56 - 8 * i)) & 0xFFu);
    }
    auto bad_result = cmaf_audit::auditBuffer(bad.data(), bad.size());
    CHECK(!bad_result.ok());
    CHECK_EQ(bad_result.errors[0].code,
             cmaf_audit::AuditErrorCode::kInvalidLargeSize);
}

CMAF_TEST(childBoxExceedingParentRejected) {
    Bytes moof_inner;
    moof_inner += makeMfhd(1);
    Bytes moof = box(tag('m', 'o', 'o', 'f'), moof_inner);
    patchU32At(moof, 8, static_cast<uint32_t>(moof.size()));
    Bytes mdat = box(tag('m', 'd', 'a', 't'), Bytes(8, 0xCC));
    Bytes data = moof + mdat;

    auto result = cmaf_audit::auditBuffer(data.data(), data.size());
    CHECK(!result.ok());
    CHECK_EQ(result.errors[0].code,
             cmaf_audit::AuditErrorCode::kBoxTruncated);
}

CMAF_TEST(zeroSizeBoxExtendsToBufferEnd) {
    Bytes mdat;
    putU32(mdat, 0);
    putU32(mdat, tag('m', 'd', 'a', 't'));
    mdat.insert(mdat.end(), 12, 0x77);
    auto result = cmaf_audit::auditBuffer(mdat.data(), mdat.size());
    CHECK(result.ok());
}
