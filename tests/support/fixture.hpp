#pragma once

#include "test_framework.hpp"

#include <stdexcept>

namespace kftest {

using namespace krb_fast;

inline Bytes patternedKey(std::uint8_t fill, std::size_t length) {
    Bytes key(length);
    for (std::size_t i = 0; i < length; ++i) {
        key[i] = static_cast<std::uint8_t>(fill + static_cast<std::uint8_t>(i));
    }
    return key;
}

inline PrincipalName clientPrincipal() {
    PrincipalName name;
    name.name_type = 1;
    name.name_string = {bytesFromString("alice")};
    return name;
}

inline PrincipalName tgtPrincipal() {
    PrincipalName name;
    name.name_type = 2;
    name.name_string = {bytesFromString("krbtgt"), bytesFromString("EXAMPLE.COM")};
    return name;
}

struct FixtureKeys {
    Key ticket_key{18, patternedKey(0x10, 32)};     // Armor Key (TGT session key)
    Key armor_subkey{18, patternedKey(0x20, 32)};    // explicit per-conversation subkey
    Key armor_key;                                    // CF2(subkey, ticket)
    Key base_reply_key{18, patternedKey(0x30, 32)};  // pre-strengthen reply key
    Key strengthen_key{18, patternedKey(0x40, 32)};  // KDC-chosen strengthen key
    Key reply_key;                                    // CF2(strengthen, base)
};

// Builds a canonical, internally-consistent legal FAST AS-REQ / AS-REP pair
// using SoftwareCrypto on both the "client/KDC fixture" side and the library
// under test (which performs the arbitration with the same injected engine).
struct FastFixture {
    SoftwareCrypto crypto;
    FixtureKeys keys;
    std::uint32_t nonce = 0x12345678u;
    std::string finished_timestamp = "20261204080000Z";
    std::int64_t now_epoch = 0;

    Bytes outer_request_der;          // full AS-REQ, CHOICE [0] wire form
    Bytes outer_request_direct_der;   // full AS-REQ, direct SEQUENCE pa-value
    Bytes fast_request_choice_der;   // PA-FX-FAST-REQUEST pa-value (choice form)
    Bytes fast_request_direct_der;    // PA-FX-FAST-REQUEST pa-value (sequence form)
    Bytes fast_reply_der;             // PA-FX-FAST-REPLY pa-value (enc-fast-rep)
    Bytes ticket_der;

    KdcReqBody outer_body;
    PafxFastRequest request_envelope;
    KrbFastReq fast_req;
    KrbFastResponse response;

    FastFixture() { build(); }

    VerifyOptions options() const {
        VerifyOptions opts;
        opts.now_epoch_seconds = now_epoch;
        opts.finished_skew_seconds = 300;
        return opts;
    }

    FastRequestMaterial requestMaterial() const {
        FastRequestMaterial material;
        material.outer_kdc_req_der = outer_request_der;
        material.armor_ticket_key = keys.ticket_key;
        return material;
    }

    FastReplyMaterial replyMaterial() const {
        FastReplyMaterial material;
        material.fast_reply_der = fast_reply_der;
        material.ticket_der = ticket_der;
        material.base_reply_key = keys.base_reply_key;
        material.has_base_reply_key = true;
        return material;
    }

    // Rebuild the reply pa-value from a (possibly mutated) response object.
    Bytes rebuildReply(const KrbFastResponse& mutated) {
        Bytes response_der = encodeKrbFastResponse(mutated);
        Bytes cipher;
        CryptoStatus status = crypto.aesEncrypt(keys.armor_key, KeyUsage::FastEncRep,
                                               ByteSpan(response_der), cipher);
        if (!status.ok) throw std::runtime_error(status.error);
        EncryptedData enc{18, std::nullopt, cipher, {}};
        return encodePafxFastReplyEncRep(enc);
    }

    // Rebuild the request pa-value from a (possibly mutated) KrbFastReq and
    // optional new req-checksum MAC; re-seals enc-fast-req with the armor key.
    Bytes rebuildRequestPaValue(const KrbFastReq& mutated_fast_req,
                                 const Bytes& req_checksum_mac) {
        Bytes fast_req_der = encodeKrbFastReq(mutated_fast_req);
        Bytes cipher;
        CryptoStatus status = crypto.aesEncrypt(keys.armor_key, KeyUsage::FastEncReq,
                                               ByteSpan(fast_req_der), cipher);
        if (!status.ok) throw std::runtime_error(status.error);
        PafxFastRequest envelope;
        envelope.armor = request_envelope.armor;
        envelope.req_checksum = Checksum{16, req_checksum_mac, {}};
        envelope.enc_fast_req = EncryptedData{18, std::nullopt, cipher, {}};
        return encodePafxFastRequest(envelope, true);
    }

    Bytes buildOuterRequestWithPaValue(const Bytes& pa_value) const {
        KdcRequest request;
        request.pvno = 5;
        request.msg_type = 10;
        request.padata = {PaData{kPaDataFxFast, pa_value, {}}};
        request.req_body = outer_body;  // raw_der already canonical
        return encodeKdcRequest(request);
    }

private:
    void build() {
        // ---- Derive channel keys exactly per RFC 6113 §5.1 ----------------
        Key derived_armor;
        CryptoStatus status = crypto.cf2(keys.armor_subkey, kPepperSubkeyArmor,
                                         keys.ticket_key, kPepperTicketArmor,
                                         18, derived_armor);
        if (!status.ok) throw std::runtime_error("fixture armor CF2 failed: " + status.error);
        keys.armor_key = derived_armor;

        Key derived_reply;
        status = crypto.cf2(keys.strengthen_key, kPepperStrengthenKey,
                            keys.base_reply_key, kPepperReplyKey, 18, derived_reply);
        if (!status.ok) throw std::runtime_error("fixture reply CF2 failed: " + status.error);
        keys.reply_key = derived_reply;

        // ---- Outer (plaintext) KDC-REQ-BODY: the req-checksum binding target
        outer_body.kdc_options = 0;
        outer_body.cname = clientPrincipal();
        outer_body.realm = bytesFromString("EXAMPLE.COM");
        outer_body.sname = tgtPrincipal();
        outer_body.srealm = bytesFromString("EXAMPLE.COM");
        outer_body.till_time = bytesFromString("20271204000000Z");
        outer_body.nonce = nonce;
        outer_body.etypes = {kEtypeAes256CtsHmacSha196, kEtypeAes128CtsHmacSha196};
        outer_body.raw_der = encodeKdcReqBody(outer_body);

        // ---- Armor descriptor with explicit per-conversation subkey ------
        FastArmor armor;
        armor.armor_type = kFastArmorApRequest;
        armor.armor_value = patternedKey(0x6E, 64);  // opaque armor value (AP-REQ/Ticket)
        armor.armor_key = EncryptionKey{18, keys.armor_subkey.material, {}};

        // ---- req-checksum over the EXACT outer body DER, usage 50 ---------
        Bytes req_mac;
        status = crypto.checksum(kCksumHmacSha196Aes256, keys.armor_key,
                                 KeyUsage::FastReqChecksum,
                                 ByteSpan(outer_body.raw_der), req_mac);
        if (!status.ok) throw std::runtime_error("fixture req checksum failed: " + status.error);

        // ---- Tunneled KrbFastReq (same security fields as the outer body) -
        fast_req.fast_options = 0;
        fast_req.padata = {PaData{kPaDataEncTimestamp,
                                  bytesFromString("PA-ENC-TIMESTAMP-PLACEHOLDER"), {}}};
        fast_req.req_body = outer_body;  // copies raw_der -> byte-identical body
        Bytes fast_req_der = encodeKrbFastReq(fast_req);

        Bytes req_cipher;
        status = crypto.aesEncrypt(keys.armor_key, KeyUsage::FastEncReq,
                                   ByteSpan(fast_req_der), req_cipher);
        if (!status.ok) throw std::runtime_error("fixture enc-fast-req failed: " + status.error);

        request_envelope.armor = armor;
        request_envelope.req_checksum = Checksum{kCksumHmacSha196Aes256, req_mac, {}};
        request_envelope.enc_fast_req = EncryptedData{18, std::nullopt, req_cipher, {}};

        fast_request_choice_der = encodePafxFastRequest(request_envelope, true);
        fast_request_direct_der = encodePafxFastRequest(request_envelope, false);

        outer_request_der = buildOuterRequestWithPaValue(fast_request_choice_der);
        outer_request_direct_der = buildOuterRequestWithPaValue(fast_request_direct_der);

        // ---- Ticket whose checksum anchors KrbFastFinished -----------------
        EncryptedData ticket_enc{18, std::nullopt, patternedKey(0xBB, 24), {}};
        ticket_der = encodeTicket(5, ByteSpan(bytesFromString("EXAMPLE.COM")),
                                   tgtPrincipal(), ticket_enc);

        now_epoch = *parseKerberosTime(ByteSpan(bytesFromString(finished_timestamp)));

        Bytes ticket_mac;
        status = crypto.checksum(kCksumHmacSha196Aes256, keys.armor_key,
                                 KeyUsage::FastFinished, ByteSpan(ticket_der), ticket_mac);
        if (!status.ok) throw std::runtime_error("fixture ticket checksum failed: " + status.error);

        KrbFastFinished finished;
        finished.timestamp = bytesFromString(finished_timestamp);
        finished.usec = 0;
        finished.crealm = bytesFromString("EXAMPLE.COM");
        finished.cname = clientPrincipal();
        finished.ticket_checksum = Checksum{kCksumHmacSha196Aes256, ticket_mac, {}};

        response.padata = {};
        response.strengthen_key = EncryptionKey{18, keys.strengthen_key.material, {}};
        response.finished = finished;
        response.nonce = nonce;

        fast_reply_der = rebuildReply(response);
    }
};

}  // namespace kftest
