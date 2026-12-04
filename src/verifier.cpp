#include "krb_fast/verifier.hpp"

#include <algorithm>
#include <ctime>
#include <set>
#include <sstream>

namespace krb_fast {

std::string Failure::message() const {
    std::ostringstream out;
    out << verifyErrorName(code);
    if (!stage.empty()) out << " [" << stage << "]";
    if (!detail.empty()) out << ": " << detail;
    return out.str();
}

const char* verifyErrorName(VerifyError code) {
    switch (code) {
        case VerifyError::Ok: return "OK";
        case VerifyError::DerMalformed: return "DER_MALFORMED";
        case VerifyError::UnsupportedMessage: return "UNSUPPORTED_MESSAGE";
        case VerifyError::FastStripped: return "FAST_STRIPPED_DOWNGRADE";
        case VerifyError::FastEnvelopeMissing: return "FAST_ENVELOPE_MISSING";
        case VerifyError::UnsupportedChecksumType: return "UNSUPPORTED_CHECKSUM_TYPE";
        case VerifyError::ArmorKeyUnavailable: return "ARMOR_KEY_UNAVAILABLE";
        case VerifyError::ArmorDerivationFailed: return "ARMOR_DERIVATION_FAILED";
        case VerifyError::ReqChecksumMismatch: return "REQ_CHECKSUM_MISMATCH";
        case VerifyError::EncFastReqDecryptFailed: return "ENC_FAST_REQ_DECRYPT_FAILED";
        case VerifyError::WeakEtypeInInnerBody: return "WEAK_ETYPE_IN_INNER_BODY";
        case VerifyError::BodySplitMismatch: return "INNER_OUTER_BODY_SPLIT";
        case VerifyError::FastReplyEnvelopeMissing: return "FAST_REPLY_ENVELOPE_MISSING";
        case VerifyError::FastReplyDecryptFailed: return "ENC_FAST_REP_DECRYPT_FAILED";
        case VerifyError::NonceMismatch: return "NONCE_MISMATCH";
        case VerifyError::FinishedMissing: return "FINISHED_MISSING";
        case VerifyError::FinishedTimeUnparseable: return "FINISHED_TIME_UNPARSEABLE";
        case VerifyError::FinishedTimestampSkew: return "FINISHED_TIMESTAMP_SKEW";
        case VerifyError::FinishedIdentityMismatch: return "FINISHED_IDENTITY_MISMATCH";
        case VerifyError::TicketChecksumMismatch: return "TICKET_CHECKSUM_MISMATCH";
        case VerifyError::ReplyKeyMaterialMissing: return "REPLY_KEY_MATERIAL_MISSING";
        case VerifyError::ReplyKeyDerivationFailed: return "REPLY_KEY_DERIVATION_FAILED";
        case VerifyError::CryptoCallbackFailed: return "CRYPTO_CALLBACK_FAILED";
        case VerifyError::InvalidArgument: return "INVALID_ARGUMENT";
    }
    return "UNKNOWN";
}

bool VerificationReport::hasFailure(VerifyError code) const {
    for (const Failure& failure : failures) {
        if (failure.code == code) return true;
    }
    return false;
}

bool VerificationReport::hasStageFailure(const std::string& stage) const {
    for (const Failure& failure : failures) {
        if (failure.stage == stage) return true;
    }
    return false;
}

std::string VerificationReport::summary() const {
    if (ok) return "FAST exchange verified";
    std::ostringstream out;
    out << "FAST verification rejected (" << failures.size() << " failure(s)):";
    for (const Failure& failure : failures) out << "\n  - " << failure.message();
    return out.str();
}

bool containsFastPadata(ByteSpan outer_kdc_req_message) {
    try {
        KdcRequest request = parseKdcRequest(outer_kdc_req_message);
        return findPaData(request.padata, kPaDataFxFast) != nullptr;
    } catch (const DerError&) {
        return false;
    }
}

namespace {

void addFailure(VerificationReport& report, VerifyError code,
                const std::string& stage, const std::string& detail) {
    report.failures.push_back(Failure{code, stage, detail});
}

std::int64_t currentEpochSeconds(const VerifyOptions& options) {
    if (options.now_epoch_seconds != 0) return options.now_epoch_seconds;
    return static_cast<std::int64_t>(std::time(nullptr));
}

bool containsEtype(const std::vector<std::int32_t>& etypes, std::int32_t wanted) {
    return std::find(etypes.begin(), etypes.end(), wanted) != etypes.end();
}

std::vector<std::int32_t> sortedUnique(std::vector<std::int32_t> values) {
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    return values;
}

void checkBodyConsistency(const KdcReqBody& outer, const KdcReqBody& inner,
                          VerificationReport& report) {
    std::vector<std::string> differences;
    if (outer.nonce.has_value() && inner.nonce.has_value() &&
        *outer.nonce != *inner.nonce) {
        differences.push_back("nonce");
    }
    if (outer.cname.has_value() && inner.cname.has_value() &&
        !outer.cname->equalsIdentity(*inner.cname)) {
        differences.push_back("cname");
    }
    if (!outer.realm.empty() && !inner.realm.empty() && outer.realm != inner.realm) {
        differences.push_back("realm");
    }
    if (!outer.srealm.empty() && !inner.srealm.empty() && outer.srealm != inner.srealm) {
        differences.push_back("srealm");
    }
    if (!outer.sname.name_string.empty() && !inner.sname.name_string.empty() &&
        !outer.sname.equalsIdentity(inner.sname)) {
        differences.push_back("sname");
    }
    if (sortedUnique(outer.etypes) != sortedUnique(inner.etypes)) {
        differences.push_back("etype-set");
    }
    if (!differences.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < differences.size(); ++i) {
            if (i) joined += ", ";
            joined += differences[i];
        }
        addFailure(report, VerifyError::BodySplitMismatch, "req-body-consistency",
                   "outer plaintext KDC-REQ-BODY and tunneled KrbFastReq.req-body "
                   "diverge in: " + joined + " (split-view tampering)");
    }
}

void runRequestStage(ICryptoEngine& crypto, const FastRequestMaterial& material,
                      const VerifyOptions& options, VerificationReport& report) {
    if (material.outer_kdc_req_der.empty()) {
        addFailure(report, VerifyError::InvalidArgument, "outer-kdc-req",
                   "outer KDC-REQ DER is empty");
        return;
    }

    KdcRequest outer;
    try {
        outer = parseKdcRequest(material.outer_kdc_req_der);
    } catch (const DerError& error) {
        addFailure(report, VerifyError::DerMalformed, "outer-kdc-req", error.what());
        return;
    } catch (const std::exception& error) {
        addFailure(report, VerifyError::DerMalformed, "outer-kdc-req", error.what());
        return;
    }
    report.outer_request = outer;
    report.outer_nonce = outer.req_body.nonce;

    const PaData* fast_pa = findPaData(outer.padata, kPaDataFxFast);
    if (fast_pa == nullptr) {
        if (options.enforce_fast) {
            addFailure(report, VerifyError::FastStripped, "outer-padata",
                       "PA-FX-FAST (pa-type 136) is absent: the request is a "
                       "bare pre-authentication packet and FAST policy forbids "
                       "the stripped/downgraded fallback");
        } else {
            addFailure(report, VerifyError::FastEnvelopeMissing, "outer-padata",
                       "no PA-FX-FAST (136) padata; cannot arbitrate a FAST envelope");
        }
        return;
    }

    PafxFastRequest fast_request;
    try {
        fast_request = parsePafxFastRequest(fast_pa->pa_value);
    } catch (const DerError& error) {
        addFailure(report, VerifyError::DerMalformed, "PA-FX-FAST-REQUEST", error.what());
        return;
    } catch (const std::exception& error) {
        addFailure(report, VerifyError::DerMalformed, "PA-FX-FAST-REQUEST", error.what());
        return;
    }
    report.fast_request = fast_request;

    // ---- Armor key derivation (RFC 6113 Section 5.1 / 5.4.1) --------------
    std::optional<Key> armor_key;
    if (material.prederived_armor_key.has_value()) {
        armor_key = *material.prederived_armor_key;
    } else {
        const Key& ticket_key = material.armor_ticket_key;
        bool have_ticket_key = !ticket_key.material.empty();
        std::optional<Key> explicit_subkey;
        if (fast_request.armor.has_value() && fast_request.armor->armor_key.has_value()) {
            explicit_subkey = fast_request.armor->armor_key->toKey();
        }
        if (explicit_subkey.has_value() && have_ticket_key) {
            Key derived;
            std::int32_t out_etype = ticket_key.etype != 0 ? ticket_key.etype
                                                           : explicit_subkey->etype;
            CryptoStatus status = crypto.cf2(*explicit_subkey, kPepperSubkeyArmor,
                                             ticket_key, kPepperTicketArmor,
                                             out_etype, derived);
            if (!status.ok) {
                addFailure(report, VerifyError::ArmorDerivationFailed, "armor-key",
                           status.error);
            } else {
                armor_key = derived;
            }
        } else if (have_ticket_key) {
            // Host already resolved the channel armor key (e.g. implicit TGS
            // armor from the PA-TGS-REQ authenticator subkey).
            armor_key = ticket_key;
        } else {
            addFailure(report, VerifyError::ArmorKeyUnavailable, "armor-key",
                       "host supplied neither the Armor Key nor a derived armor key");
        }
    }
    if (armor_key.has_value() && armor_key->material.empty()) {
        addFailure(report, VerifyError::ArmorKeyUnavailable, "armor-key",
                   "derived armor key has no key material");
        armor_key.reset();
    }
    report.armor_key = armor_key;
    if (!armor_key.has_value()) return;

    // ---- req-checksum: strong binding to the EXACT outer body DER ---------
    const Bytes& outer_body_der = outer.req_body.raw_der;
    std::int32_t cksum_type = fast_request.req_checksum.cksumtype;
    if (options.enforce_aes_checksum_types &&
        cksum_type != kCksumHmacSha196Aes128 && cksum_type != kCksumHmacSha196Aes256) {
        addFailure(report, VerifyError::UnsupportedChecksumType, "req-checksum",
                   "checksum type " + std::to_string(cksum_type) +
                       " is not HMAC-SHA1-96-AES128/256 (15/16)");
    }
    {
        Bytes computed_mac;
        CryptoStatus status = crypto.checksum(cksum_type, *armor_key,
                                              KeyUsage::FastReqChecksum,
                                              ByteSpan(outer_body_der), computed_mac);
        if (!status.ok) {
            addFailure(report, VerifyError::CryptoCallbackFailed, "req-checksum",
                        status.error);
        } else if (!constantTimeEqual(ByteSpan(computed_mac),
                                      ByteSpan(fast_request.req_checksum.checksum))) {
            addFailure(report, VerifyError::ReqChecksumMismatch, "req-checksum",
                       "req-checksum (key usage 50) does not match the HMAC over "
                       "the complete outer KDC-REQ-BODY DER bytes; outer cname/"
                       "sname/etype may have been tampered");
        }
    }

    // ---- enc-fast-req decryption -> KrbFastReq ----------------------------
    Bytes fast_req_der;
    CryptoStatus decrypt_status =
        crypto.aesDecrypt(*armor_key, KeyUsage::FastEncReq,
                          ByteSpan(fast_request.enc_fast_req.cipher), fast_req_der);
    if (!decrypt_status.ok) {
        addFailure(report, VerifyError::EncFastReqDecryptFailed, "enc-fast-req",
                   decrypt_status.error);
        return;
    }

    KrbFastReq fast_req;
    try {
        fast_req = parseKrbFastReq(fast_req_der);
    } catch (const DerError& error) {
        addFailure(report, VerifyError::DerMalformed, "KrbFastReq", error.what());
        return;
    } catch (const std::exception& error) {
        addFailure(report, VerifyError::DerMalformed, "KrbFastReq", error.what());
        return;
    }
    report.fast_req = fast_req;
    report.inner_etypes = fast_req.req_body.etypes;

    // ---- Encryption downgrade policy on the tunneled etype list ------------
    for (std::int32_t etype : fast_req.req_body.etypes) {
        if (containsEtype(options.forbidden_etypes, etype)) {
            addFailure(report, VerifyError::WeakEtypeInInnerBody,
                       "KrbFastReq.req-body.etype",
                       "inner etype list contains forbidden weak encryption type " +
                           std::to_string(etype) + " (DES/RC4 downgrade)");
        }
    }

    // ---- Inner/outer split-view consistency -------------------------------
    if (options.check_body_consistency) {
        checkBodyConsistency(outer.req_body, fast_req.req_body, report);
    }
}

void runReplyStage(ICryptoEngine& crypto, const FastReplyMaterial& material,
                   const VerifyOptions& options,
                   std::optional<std::uint32_t> expected_nonce,
                   VerificationReport& report) {
    if (material.fast_reply_der.empty()) {
        addFailure(report, VerifyError::InvalidArgument, "PA-FX-FAST-REPLY",
                   "FAST reply DER is empty");
        return;
    }

    PafxFastReply fast_reply;
    try {
        fast_reply = parsePafxFastReply(material.fast_reply_der);
    } catch (const DerError& error) {
        addFailure(report, VerifyError::DerMalformed, "PA-FX-FAST-REPLY", error.what());
        return;
    } catch (const std::exception& error) {
        addFailure(report, VerifyError::DerMalformed, "PA-FX-FAST-REPLY", error.what());
        return;
    }
    report.fast_reply = fast_reply;

    if (!fast_reply.enc_fast_rep.has_value()) {
        addFailure(report, VerifyError::FastReplyEnvelopeMissing, "PA-FX-FAST-REPLY",
                   "reply choice is armor-data [0], not enc-fast-rep [1]; no "
                   "encrypted KrbFastResponse to arbitrate");
        return;
    }
    if (!report.armor_key.has_value() || report.armor_key->material.empty()) {
        addFailure(report, VerifyError::ArmorKeyUnavailable, "enc-fast-rep",
                   "armor key unavailable for reply decryption");
        return;
    }

    Bytes response_der;
    CryptoStatus status = crypto.aesDecrypt(
        *report.armor_key, KeyUsage::FastEncRep,
        ByteSpan(fast_reply.enc_fast_rep->cipher), response_der);
    if (!status.ok) {
        addFailure(report, VerifyError::FastReplyDecryptFailed, "enc-fast-rep",
                   status.error);
        return;
    }

    KrbFastResponse response;
    try {
        response = parseKrbFastResponse(response_der);
    } catch (const DerError& error) {
        addFailure(report, VerifyError::DerMalformed, "KrbFastResponse", error.what());
        return;
    } catch (const std::exception& error) {
        addFailure(report, VerifyError::DerMalformed, "KrbFastResponse", error.what());
        return;
    }
    report.fast_response = response;

    // ---- Nonce binding to the outer request body ---------------------------
    if (options.require_nonce_match) {
        if (!expected_nonce.has_value()) {
            addFailure(report, VerifyError::NonceMismatch, "nonce",
                       "outer KDC-REQ-BODY carries no nonce to match KrbFastResponse.nonce");
        } else if (response.nonce != *expected_nonce) {
            addFailure(report, VerifyError::NonceMismatch, "nonce",
                       "KrbFastResponse.nonce (" + std::to_string(response.nonce) +
                           ") != outer KDC-REQ-BODY.nonce (" +
                           std::to_string(*expected_nonce) + ")");
        }
    }

    // ---- KrbFastFinished: time window, identity, ticket checksum ----------
    if (response.finished.has_value()) {
        const KrbFastFinished& finished = *response.finished;

        std::optional<std::int64_t> finished_epoch = parseKerberosTime(finished.timestamp);
        if (!finished_epoch.has_value()) {
            addFailure(report, VerifyError::FinishedTimeUnparseable, "finished.timestamp",
                       "timestamp is not a strict YYYYMMDDHHMMSSZ KerberosTime");
        } else {
            report.finished_epoch_seconds = finished_epoch;
            std::int64_t now = currentEpochSeconds(options);
            std::int64_t delta = *finished_epoch - now;
            if (delta < 0) delta = -delta;
            if (delta > options.finished_skew_seconds) {
                addFailure(report, VerifyError::FinishedTimestampSkew,
                           "finished.timestamp",
                           "finished time skew " + std::to_string(delta) +
                               "s exceeds window " +
                               std::to_string(options.finished_skew_seconds) + "s");
            }
        }

        if (report.outer_request.has_value()) {
            const KdcReqBody& outer_body = report.outer_request->req_body;
            if (!finished.crealm.empty() && !outer_body.realm.empty() &&
                finished.crealm != outer_body.realm) {
                addFailure(report, VerifyError::FinishedIdentityMismatch,
                           "finished.crealm", "finished crealm does not match request realm");
            }
            if (outer_body.cname.has_value() && !finished.cname.name_string.empty() &&
                !finished.cname.equalsIdentity(*outer_body.cname)) {
                addFailure(report, VerifyError::FinishedIdentityMismatch,
                           "finished.cname", "finished cname does not match request cname");
            }
        }

        if (material.ticket_der.empty()) {
            addFailure(report, VerifyError::TicketChecksumMismatch,
                       "finished.ticket-checksum",
                       "no Ticket DER supplied to verify the ticket-checksum");
        } else {
            Bytes ticket_mac;
            CryptoStatus check_status = crypto.checksum(
                finished.ticket_checksum.cksumtype, *report.armor_key,
                KeyUsage::FastFinished, ByteSpan(material.ticket_der), ticket_mac);
            if (!check_status.ok) {
                addFailure(report, VerifyError::CryptoCallbackFailed,
                           "finished.ticket-checksum", check_status.error);
            } else if (!constantTimeEqual(ByteSpan(ticket_mac),
                                          ByteSpan(finished.ticket_checksum.checksum))) {
                addFailure(report, VerifyError::TicketChecksumMismatch,
                           "finished.ticket-checksum",
                           "key usage 53 checksum over the supplied Ticket DER does "
                           "not match KrbFastFinished.ticket-checksum (forged "
                           "finished or mismatched ticket)");
            }
        }
    } else if (options.require_finished) {
        addFailure(report, VerifyError::FinishedMissing, "KrbFastResponse.finished",
                   "ticket-bearing FAST reply must contain KrbFastFinished");
    }

    // ---- Strengthened reply key via KRB-FX-CF2 -----------------------------
    if (response.strengthen_key.has_value()) {
        const Key& strengthen = response.strengthen_key->toKey();
        Key base_reply;
        if (material.has_base_reply_key && !material.base_reply_key.material.empty()) {
            base_reply = material.base_reply_key;
        } else {
            addFailure(report, VerifyError::ReplyKeyMaterialMissing, "strengthen-key",
                       "KrbFastResponse carries strengthen-key but host did not supply "
                       "the pre-strengthen reply key (existing_key)");
        }
        if (!base_reply.material.empty()) {
            Key derived_reply;
            std::int32_t out_etype = base_reply.etype != 0 ? base_reply.etype
                                                            : strengthen.etype;
            CryptoStatus key_status = crypto.cf2(
                strengthen, kPepperStrengthenKey, base_reply, kPepperReplyKey,
                out_etype, derived_reply);
            if (!key_status.ok) {
                addFailure(report, VerifyError::ReplyKeyDerivationFailed,
                           "reply-key", key_status.error);
            } else {
                report.reply_key = derived_reply;
            }
        }
    } else if (material.has_base_reply_key && !material.base_reply_key.material.empty()) {
        report.reply_key = material.base_reply_key;
    }
}

}  // namespace

VerificationReport verifyFastRequest(ICryptoEngine& crypto,
                                    const FastRequestMaterial& request,
                                    const VerifyOptions& options) {
    VerificationReport report;
    runRequestStage(crypto, request, options, report);
    report.ok = report.failures.empty();
    return report;
}

VerificationReport verifyFastReply(ICryptoEngine& crypto,
                                   const FastReplyMaterial& reply,
                                   const Key& armor_key,
                                   std::optional<std::uint32_t> expected_nonce,
                                   const VerifyOptions& options) {
    VerificationReport report;
    report.armor_key = armor_key;
    runReplyStage(crypto, reply, options, expected_nonce, report);
    report.ok = report.failures.empty();
    return report;
}

VerificationReport verifyFastExchange(ICryptoEngine& crypto,
                                      const FastRequestMaterial& request,
                                      const FastReplyMaterial& reply,
                                      const VerifyOptions& options) {
    VerificationReport report;
    runRequestStage(crypto, request, options, report);

    if (!reply.fast_reply_der.empty()) {
        if (report.armor_key.has_value()) {
            runReplyStage(crypto, reply, options, report.outer_nonce, report);
        } else {
            addFailure(report, VerifyError::ArmorKeyUnavailable, "enc-fast-rep",
                       "armor key unavailable from the request stage; cannot verify reply");
        }
    }

    report.ok = report.failures.empty();
    return report;
}

}  // namespace krb_fast
