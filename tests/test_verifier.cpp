#include "test_framework.hpp"
#include "support/fixture.hpp"

using namespace krb_fast;
using namespace kftest;

namespace {

Bytes encodeOuterAsReq(const KdcReqBody& body, const Bytes& fast_pa_value) {
    KdcRequest request;
    request.pvno = 5;
    request.msg_type = 10;
    request.padata = {PaData{kPaDataFxFast, fast_pa_value, {}}};
    request.req_body = body;  // body.raw_der is the canonical binding bytes
    return encodeKdcRequest(request);
}

FastRequestMaterial materialWithOuter(const FastFixture& fx, const Bytes& outer_der) {
    FastRequestMaterial material;
    material.outer_kdc_req_der = outer_der;
    material.armor_ticket_key = fx.keys.ticket_key;
    return material;
}

}  // namespace

KF_TEST(verifier_legal_request_reply_full_arbitration) {
    FastFixture fx;
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), fx.replyMaterial(), fx.options());
    if (!report.ok) std::printf("%s\n", report.summary().c_str());
    CHECK(report.ok);
    CHECK_EQ(report.failures.size(), 0u);

    CHECK(report.outer_request.has_value());
    CHECK(report.fast_request.has_value());
    CHECK(report.fast_req.has_value());
    CHECK(report.fast_reply.has_value());
    CHECK(report.fast_response.has_value());

    // Library-derived channel armor key must equal the CF2 key schedule.
    CHECK(report.armor_key.has_value());
    CHECK(report.armor_key->material == fx.keys.armor_key.material);
    CHECK_EQ(report.armor_key->etype, 18);

    // Strengthen-key CF2 yields the reply key.
    CHECK(report.reply_key.has_value());
    CHECK(report.reply_key->material == fx.keys.reply_key.material);

    CHECK(report.outer_nonce.has_value());
    CHECK_EQ(*report.outer_nonce, fx.nonce);
    CHECK_EQ(report.fast_response->nonce, fx.nonce);
    CHECK_EQ(report.inner_etypes.size(), 2u);
    CHECK_EQ(report.inner_etypes[0], 18);
    CHECK(report.finished_epoch_seconds.has_value());
}

KF_TEST(verifier_legal_direct_sequence_wire_form) {
    FastFixture fx;
    FastRequestMaterial material = fx.requestMaterial();
    material.outer_kdc_req_der = fx.outer_request_direct_der;
    VerificationReport report =
        verifyFastExchange(fx.crypto, material, fx.replyMaterial(), fx.options());
    if (!report.ok) std::printf("%s\n", report.summary().c_str());
    CHECK(report.ok);
    CHECK(report.fast_request.has_value());
    CHECK(!report.fast_request->choice_wrapped);
}

KF_TEST(verifier_granular_request_then_reply_stages) {
    FastFixture fx;
    VerifyOptions options = fx.options();

    VerificationReport request_report =
        verifyFastRequest(fx.crypto, fx.requestMaterial(), options);
    if (!request_report.ok) std::printf("%s\n", request_report.summary().c_str());
    CHECK(request_report.ok);
    CHECK(request_report.armor_key.has_value());
    CHECK(request_report.hasFailure(VerifyError::ReqChecksumMismatch) == false);

    VerificationReport reply_report = verifyFastReply(
        fx.crypto, fx.replyMaterial(), *request_report.armor_key,
        request_report.outer_nonce, options);
    if (!reply_report.ok) std::printf("%s\n", reply_report.summary().c_str());
    CHECK(reply_report.ok);
    CHECK(reply_report.reply_key.has_value());
    CHECK(reply_report.reply_key->material == fx.keys.reply_key.material);
}

KF_TEST(verifier_host_supplies_prederived_armor_key) {
    FastFixture fx;
    FastRequestMaterial material;
    material.outer_kdc_req_der = fx.outer_request_der;
    material.prederived_armor_key = fx.keys.armor_key;
    // Deliberately no ticket key: the host resolved the channel key itself.
    VerificationReport report =
        verifyFastExchange(fx.crypto, material, fx.replyMaterial(), fx.options());
    if (!report.ok) std::printf("%s\n", report.summary().c_str());
    CHECK(report.ok);
    CHECK(report.armor_key->material == fx.keys.armor_key.material);
}

KF_TEST(verifier_request_only_one_shot_is_accepted) {
    FastFixture fx;
    FastReplyMaterial empty_reply;  // no reply bytes -> request stage only
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), empty_reply, fx.options());
    CHECK(report.ok);
    CHECK(report.fast_req.has_value());
}

KF_TEST(attack_outer_cname_tamper_breaks_req_checksum_binding) {
    FastFixture fx;
    KdcReqBody tampered_body = fx.outer_body;
    tampered_body.cname = clientPrincipal();
    tampered_body.cname->name_string = {bytesFromString("attacker")};
    tampered_body.raw_der = encodeKdcReqBody(tampered_body);
    Bytes outer = encodeOuterAsReq(tampered_body, fx.fast_request_choice_der);

    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::ReqChecksumMismatch));
    // The split consistency check also notices cname divergence.
    CHECK(report.hasFailure(VerifyError::BodySplitMismatch));
}

KF_TEST(attack_outer_sname_tamper_breaks_req_checksum_binding) {
    FastFixture fx;
    KdcReqBody tampered_body = fx.outer_body;
    tampered_body.sname.name_string = {bytesFromString("krbtgt"), bytesFromString("EVIL.REALM")};
    tampered_body.raw_der = encodeKdcReqBody(tampered_body);
    Bytes outer = encodeOuterAsReq(tampered_body, fx.fast_request_choice_der);

    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::ReqChecksumMismatch));
}

KF_TEST(attack_outer_etype_tamper_breaks_req_checksum_binding) {
    FastFixture fx;
    KdcReqBody tampered_body = fx.outer_body;
    tampered_body.etypes = {kEtypeRc4Hmac};  // claim RC4 on the outer plaintext body
    tampered_body.raw_der = encodeKdcReqBody(tampered_body);
    Bytes outer = encodeOuterAsReq(tampered_body, fx.fast_request_choice_der);

    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::ReqChecksumMismatch));
    CHECK(report.hasFailure(VerifyError::BodySplitMismatch));
}

KF_TEST(attack_split_view_inner_rc4_etype_is_blocked) {
    FastFixture fx;
    KrbFastReq evil = fx.fast_req;
    evil.req_body.etypes = {kEtypeRc4Hmac};  // tunneled body downgraded to RC4
    evil.req_body.raw_der.clear();          // force re-encoding from fields
    Bytes evil_pa = fx.rebuildRequestPaValue(
        evil, fx.request_envelope.req_checksum.checksum);
    Bytes outer = encodeOuterAsReq(fx.outer_body, evil_pa);

    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), fx.options());
    CHECK(!report.ok);
    // Outer binding is still valid (outer body untouched), so the failure is
    // the inner downgrade / split detection.
    CHECK(!report.hasFailure(VerifyError::ReqChecksumMismatch));
    CHECK(report.hasFailure(VerifyError::WeakEtypeInInnerBody));
    CHECK(report.hasFailure(VerifyError::BodySplitMismatch));
}

KF_TEST(attack_split_view_inner_des_etype_is_blocked) {
    FastFixture fx;
    KrbFastReq evil = fx.fast_req;
    evil.req_body.etypes = {kEtypeDesCbcMd5, kEtypeDesCbcCrc};
    evil.req_body.raw_der.clear();
    Bytes evil_pa = fx.rebuildRequestPaValue(
        evil, fx.request_envelope.req_checksum.checksum);
    Bytes outer = encodeOuterAsReq(fx.outer_body, evil_pa);

    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::WeakEtypeInInnerBody));
}

KF_TEST(attack_split_view_inner_cname_divergence_detected) {
    FastFixture fx;
    KrbFastReq split = fx.fast_req;
    split.req_body.cname = clientPrincipal();
    split.req_body.cname->name_string = {bytesFromString("bob")};
    split.req_body.raw_der.clear();
    Bytes split_pa = fx.rebuildRequestPaValue(
        split, fx.request_envelope.req_checksum.checksum);
    Bytes outer = encodeOuterAsReq(fx.outer_body, split_pa);

    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::BodySplitMismatch));
    CHECK(!report.hasFailure(VerifyError::WeakEtypeInInnerBody));
}

KF_TEST(attack_forged_finished_ticket_checksum_rejected) {
    FastFixture fx;
    KrbFastResponse forged = fx.response;
    forged.finished->ticket_checksum.checksum.assign(12, 0x00);  // forged MAC
    Bytes forged_reply = fx.rebuildReply(forged);

    FastReplyMaterial reply = fx.replyMaterial();
    reply.fast_reply_der = forged_reply;
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), reply, fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::TicketChecksumMismatch));
}

KF_TEST(attack_finished_timestamp_outside_skew_window) {
    FastFixture fx;
    KrbFastResponse late = fx.response;
    late.finished->timestamp = bytesFromString("20261204090000Z");  // +1 hour
    Bytes late_reply = fx.rebuildReply(late);

    VerifyOptions options = fx.options();
    options.finished_skew_seconds = 300;
    FastReplyMaterial reply = fx.replyMaterial();
    reply.fast_reply_der = late_reply;
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), reply, options);
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::FinishedTimestampSkew));
}

KF_TEST(attack_finished_checksum_bound_to_supplied_ticket) {
    FastFixture fx;
    FastReplyMaterial reply = fx.replyMaterial();
    reply.ticket_der = Bytes(128, 0xCD);  // a different ticket than the one checksummed
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), reply, fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::TicketChecksumMismatch));
}

KF_TEST(attack_tampered_reply_ciphertext_fails_integrity) {
    FastFixture fx;
    Bytes tampered = fx.fast_reply_der;
    tampered.back() ^= 0xFF;  // flip last MAC/cipher byte
    FastReplyMaterial reply = fx.replyMaterial();
    reply.fast_reply_der = tampered;
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), reply, fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::FastReplyDecryptFailed));
}

KF_TEST(attack_reply_nonce_mismatch_rejected) {
    FastFixture fx;
    KrbFastResponse wrong_nonce = fx.response;
    wrong_nonce.nonce = fx.nonce + 1;
    Bytes reply_der = fx.rebuildReply(wrong_nonce);

    FastReplyMaterial reply = fx.replyMaterial();
    reply.fast_reply_der = reply_der;
    VerificationReport report =
        verifyFastExchange(fx.crypto, fx.requestMaterial(), reply, fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::NonceMismatch));
}

KF_TEST(downgrade_stripped_fast_padata_blocked_under_policy) {
    FastFixture fx;

    KdcReqBody body;
    body.realm = bytesFromString("EXAMPLE.COM");
    body.sname = tgtPrincipal();
    body.srealm = bytesFromString("EXAMPLE.COM");
    body.till_time = bytesFromString("20271204000000Z");
    body.nonce = 1;
    body.etypes = {kEtypeRc4Hmac};
    body.raw_der = encodeKdcReqBody(body);

    // Bare pre-auth request: only PA-ENC-TIMESTAMP, no PA-FX-FAST.
    KdcRequest stripped;
    stripped.pvno = 5;
    stripped.msg_type = 10;
    stripped.padata = {PaData{kPaDataEncTimestamp,
                              bytesFromString("plain-enc-timestamp"), {}}};
    stripped.req_body = body;
    Bytes der = encodeKdcRequest(stripped);
    CHECK(!containsFastPadata(ByteSpan(der)));

    FastRequestMaterial material;
    material.outer_kdc_req_der = der;
    material.armor_ticket_key = fx.keys.ticket_key;

    VerificationReport enforced = verifyFastRequest(fx.crypto, material, fx.options());
    CHECK(!enforced.ok);
    CHECK(enforced.hasFailure(VerifyError::FastStripped));

    VerifyOptions permissive = fx.options();
    permissive.enforce_fast = false;
    VerificationReport permissive_report = verifyFastRequest(fx.crypto, material, permissive);
    CHECK(!permissive_report.ok);
    CHECK(permissive_report.hasFailure(VerifyError::FastEnvelopeMissing));
    CHECK(!permissive_report.hasFailure(VerifyError::FastStripped));
}

KF_TEST(downgrade_cookie_only_still_blocked) {
    FastFixture fx;
    KdcReqBody body;
    body.realm = bytesFromString("EXAMPLE.COM");
    body.sname = tgtPrincipal();
    body.srealm = bytesFromString("EXAMPLE.COM");
    body.till_time = bytesFromString("20271204000000Z");
    body.nonce = 2;
    body.etypes = {18};
    body.raw_der = encodeKdcReqBody(body);

    KdcRequest cookie_only;
    cookie_only.pvno = 5;
    cookie_only.msg_type = 10;
    cookie_only.padata = {PaData{kPaDataFxCookie, bytesFromString("cookie-blob"), {}}};
    cookie_only.req_body = body;
    Bytes der = encodeKdcRequest(cookie_only);

    FastRequestMaterial material;
    material.outer_kdc_req_der = der;
    VerificationReport report = verifyFastRequest(fx.crypto, material, fx.options());
    CHECK(!report.ok);
    CHECK(report.hasFailure(VerifyError::FastStripped));
}

KF_TEST(malformed_and_garbage_inputs_are_reported_not_thrown) {
    FastFixture fx;

    FastRequestMaterial empty_request;
    VerificationReport r0 = verifyFastExchange(fx.crypto, empty_request,
                                               fx.replyMaterial(), fx.options());
    CHECK(!r0.ok);

    Bytes junk(96);
    for (std::size_t i = 0; i < junk.size(); ++i) junk[i] = static_cast<std::uint8_t>((i * 31 + 7) & 0xFF);
    FastRequestMaterial junk_request;
    junk_request.outer_kdc_req_der = junk;
    junk_request.armor_ticket_key = fx.keys.ticket_key;
    VerificationReport r1 = verifyFastExchange(fx.crypto, junk_request,
                                               fx.replyMaterial(), fx.options());
    CHECK(!r1.ok);

    Bytes truncated = fx.outer_request_der;
    truncated.resize(truncated.size() / 2);
    FastRequestMaterial truncated_request;
    truncated_request.outer_kdc_req_der = truncated;
    truncated_request.armor_ticket_key = fx.keys.ticket_key;
    VerificationReport r2 = verifyFastExchange(fx.crypto, truncated_request,
                                               fx.replyMaterial(), fx.options());
    CHECK(!r2.ok);

    Bytes garbage_reply(48, 0x7F);
    FastReplyMaterial garbage_reply_material = fx.replyMaterial();
    garbage_reply_material.fast_reply_der = garbage_reply;
    VerificationReport r3 = verifyFastExchange(fx.crypto, fx.requestMaterial(),
                                               garbage_reply_material, fx.options());
    CHECK(!r3.ok);
}

KF_TEST(policy_can_tune_forbidden_etypes) {
    FastFixture fx;
    KrbFastReq evil = fx.fast_req;
    evil.req_body.etypes = {kEtypeRc4Hmac};
    evil.req_body.raw_der.clear();
    Bytes evil_pa = fx.rebuildRequestPaValue(
        evil, fx.request_envelope.req_checksum.checksum);
    Bytes outer = encodeOuterAsReq(fx.outer_body, evil_pa);

    VerifyOptions lenient = fx.options();
    lenient.forbidden_etypes.clear();  // gateway policy explicitly allows RC4
    lenient.check_body_consistency = false;
    VerificationReport report = verifyFastExchange(
        fx.crypto, materialWithOuter(fx, outer), fx.replyMaterial(), lenient);
    CHECK(report.ok);  // policy decision is host-configurable
}
