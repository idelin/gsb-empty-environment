#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "handshake_fixture.hpp"

#include "hdcp23/srm.hpp"

using namespace hdcp23;
using namespace hdcp23_test;

HDCP_TEST(srm_accepts_signed_multigeneration_lists_and_merges_revocations) {
    FakeDcpAdapter adapter;
    SrmStore store([&](const ByteVector& body, const ByteVector& signature) {
        return adapter.verify_srm(body, signature);
    });

    const ReceiverId first = receiver_id_from_u64(0x1000000001ULL);
    const ReceiverId second = receiver_id_from_u64(0x2000000002ULL);
    const ReceiverId third = receiver_id_from_u64(0x3000000003ULL);

    SrmMessage first_srm = adapter.make_srm(
        1, {SrmVrl{1, {first, second}}, SrmVrl{2, {revoked_receiver_id()}}});
    CHECK_STATUS(store.ingest(first_srm.encode()));
    CHECK_EQ(store.current_version(), 1U);
    CHECK(store.is_revoked(first));
    CHECK(store.is_revoked(second));
    CHECK(store.is_revoked(revoked_receiver_id()));
    CHECK_EQ(store.revoked_count(), 3U);

    // A newer generation may carry a different VRL set; prior revocations are
    // retained because revocation is irreversible.
    SrmMessage second_srm = adapter.make_srm(2, {SrmVrl{3, {third}}});
    CHECK_STATUS(store.ingest(second_srm));
    CHECK_EQ(store.current_version(), 2U);
    CHECK(store.is_revoked(first));
    CHECK(store.is_revoked(second));
    CHECK(store.is_revoked(revoked_receiver_id()));
    CHECK(store.is_revoked(third));
    CHECK_EQ(store.revoked_count(), 4U);

    CHECK_EQ(store.latest().version, 2U);
    CHECK_EQ(store.latest().vrls.size(), 1U);
}

HDCP_TEST(srm_rejects_bad_signature_without_updating_store) {
    FakeDcpAdapter adapter;
    SrmStore store([&](const ByteVector& body, const ByteVector& signature) {
        return adapter.verify_srm(body, signature);
    });

    SrmMessage srm = adapter.make_srm(1, {SrmVrl{1, {revoked_receiver_id()}}});
    ByteVector raw = srm.encode();
    raw.back() ^= 0xff;

    const Status status = store.ingest(raw);
    CHECK_EQ(status.code, ErrorCode::SrmVerificationFailed);
    CHECK_EQ(store.current_version(), 0U);
    CHECK_EQ(store.revoked_count(), 0U);
    CHECK(!store.is_revoked(revoked_receiver_id()));
}

HDCP_TEST(srm_rejects_equal_and_lower_versions_as_rollback) {
    FakeDcpAdapter adapter;
    SrmStore store([&](const ByteVector& body, const ByteVector& signature) {
        return adapter.verify_srm(body, signature);
    });

    const ReceiverId id = revoked_receiver_id();
    CHECK_STATUS(store.ingest(adapter.make_srm(10, {SrmVrl{1, {id}}})));

    const Status same_version = store.ingest(adapter.make_srm(10, {SrmVrl{2, {good_receiver_id()}}}));
    CHECK_EQ(same_version.code, ErrorCode::SrmVersionRollback);
    CHECK(store.is_revoked(id));
    CHECK(!store.is_revoked(good_receiver_id()));

    const Status older_version = store.ingest(adapter.make_srm(9, {SrmVrl{1, {good_receiver_id()}}}));
    CHECK_EQ(older_version.code, ErrorCode::SrmVersionRollback);
    CHECK_EQ(store.current_version(), 10U);
    CHECK_EQ(store.revoked_count(), 1U);
}

HDCP_TEST(srm_rejects_wrong_id_and_malformed_bytes) {
    FakeDcpAdapter adapter;
    SrmStore store([&](const ByteVector& body, const ByteVector& signature) {
        return adapter.verify_srm(body, signature);
    });

    SrmMessage srm = adapter.make_srm(1, {SrmVrl{1, {revoked_receiver_id()}}});
    ByteVector raw = srm.encode();
    raw[0] = 0x90;
    CHECK_EQ(store.ingest(raw).code, ErrorCode::MalformedMessage);

    CHECK_EQ(store.ingest(ByteVector{0x91, 0x00}).code, ErrorCode::MalformedMessage);
    CHECK_EQ(store.ingest(ByteVector{}).code, ErrorCode::MalformedMessage);
    CHECK_EQ(store.current_version(), 0U);
}

HDCP_TEST(srm_store_requires_verifier_callback) {
    SrmStore store(nullptr);
    SrmMessage srm;
    srm.version = 1;
    const Status status = store.ingest(srm);
    CHECK_EQ(status.code, ErrorCode::SrmVerificationFailed);
}
