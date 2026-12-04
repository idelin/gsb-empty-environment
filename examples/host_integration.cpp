// Host integration example: builds a canonical legal FAST exchange with the
// bundled reference crypto engine (a real gateway would inject its own
// ICryptoEngine backed by OpenSSL/HSM) and arbitrates it, then demonstrates
// downgrade interception of a stripped PA-FX-FAST request.
//
// Build: cmake --build build --target krb_fast_example && ./build/krb_fast_example
#include "krb_fast/krb_fast.hpp"

#include <cstdio>
#include <string>

using namespace krb_fast;

namespace {

Bytes keyBytes(std::uint8_t fill) {
    Bytes key(32);
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(fill + i);
    return key;
}

PrincipalName clientName() {
    PrincipalName name;
    name.name_type = 1;
    name.name_string = {bytesFromString("alice")};
    return name;
}

PrincipalName tgtName() {
    PrincipalName name;
    name.name_type = 2;
    name.name_string = {bytesFromString("krbtgt"), bytesFromString("EXAMPLE.COM")};
    return name;
}

KdcReqBody makeBody(std::uint32_t nonce) {
    KdcReqBody body;
    body.realm = bytesFromString("EXAMPLE.COM");
    body.sname = tgtName();
    body.srealm = bytesFromString("EXAMPLE.COM");
    body.till_time = bytesFromString("20271204000000Z");
    body.nonce = nonce;
    body.etypes = {kEtypeAes256CtsHmacSha196, kEtypeAes128CtsHmacSha196};
    body.raw_der = encodeKdcReqBody(body);
    return body;
}

}  // namespace

int main() {
    SoftwareCrypto crypto;
    const std::uint32_t nonce = 0x01020304u;
    const std::string finished_time = "20261204080000Z";

    Key ticket_key{18, keyBytes(0x10)};
    Key armor_subkey{18, keyBytes(0x20)};
    Key base_reply_key{18, keyBytes(0x30)};
    Key strengthen_key{18, keyBytes(0x40)};

    Key armor_key, reply_key;
    if (!crypto.cf2(armor_subkey, kPepperSubkeyArmor, ticket_key, kPepperTicketArmor,
                    18, armor_key).ok) {
        std::printf("armor CF2 failed\n");
        return 2;
    }
    if (!crypto.cf2(strengthen_key, kPepperStrengthenKey, base_reply_key, kPepperReplyKey,
                    18, reply_key).ok) {
        std::printf("reply CF2 failed\n");
        return 2;
    }

    KdcReqBody outer_body = makeBody(nonce);
    Bytes req_mac;
    if (!crypto.checksum(kCksumHmacSha196Aes256, armor_key, KeyUsage::FastReqChecksum,
                         ByteSpan(outer_body.raw_der), req_mac).ok) {
        std::printf("req checksum failed\n");
        return 2;
    }

    FastArmor armor;
    armor.armor_type = kFastArmorApRequest;
    armor.armor_value = keyBytes(0x6E);
    armor.armor_key = EncryptionKey{18, armor_subkey.material, {}};

    KrbFastReq fast_req;
    fast_req.padata = {PaData{kPaDataEncTimestamp, bytesFromString("PA-ENC-TIMESTAMP"), {}}};
    fast_req.req_body = outer_body;
    Bytes fast_req_der = encodeKrbFastReq(fast_req);
    Bytes req_cipher;
    if (!crypto.aesEncrypt(armor_key, KeyUsage::FastEncReq, ByteSpan(fast_req_der),
                           req_cipher).ok) {
        std::printf("enc-fast-req failed\n");
        return 2;
    }

    PafxFastRequest request_envelope;
    request_envelope.armor = armor;
    request_envelope.req_checksum = Checksum{kCksumHmacSha196Aes256, req_mac, {}};
    request_envelope.enc_fast_req = EncryptedData{18, std::nullopt, req_cipher, {}};
    Bytes fast_request_pa = encodePafxFastRequest(request_envelope, true);

    KdcRequest outer_req;
    outer_req.pvno = 5;
    outer_req.msg_type = 10;
    outer_req.padata = {PaData{kPaDataFxFast, fast_request_pa, {}}};
    outer_req.req_body = outer_body;
    Bytes outer_request_der = encodeKdcRequest(outer_req);

    Bytes ticket_cipher(24, 0xBB);
    EncryptedData ticket_enc{18, std::nullopt, ticket_cipher, {}};
    Bytes ticket_der = encodeTicket(5, ByteSpan(bytesFromString("EXAMPLE.COM")),
                                    tgtName(), ticket_enc);

    Bytes ticket_mac;
    if (!crypto.checksum(kCksumHmacSha196Aes256, armor_key, KeyUsage::FastFinished,
                         ByteSpan(ticket_der), ticket_mac).ok) {
        std::printf("ticket checksum failed\n");
        return 2;
    }

    KrbFastFinished finished;
    finished.timestamp = bytesFromString(finished_time);
    finished.crealm = bytesFromString("EXAMPLE.COM");
    finished.cname = clientName();
    finished.ticket_checksum = Checksum{kCksumHmacSha196Aes256, ticket_mac, {}};

    KrbFastResponse response;
    response.strengthen_key = EncryptionKey{18, strengthen_key.material, {}};
    response.finished = finished;
    response.nonce = nonce;
    Bytes response_der = encodeKrbFastResponse(response);
    Bytes rep_cipher;
    if (!crypto.aesEncrypt(armor_key, KeyUsage::FastEncRep, ByteSpan(response_der),
                           rep_cipher).ok) {
        std::printf("enc-fast-rep failed\n");
        return 2;
    }
    Bytes fast_reply_der =
        encodePafxFastReplyEncRep(EncryptedData{18, std::nullopt, rep_cipher, {}});

    VerifyOptions options;
    options.now_epoch_seconds = *parseKerberosTime(ByteSpan(bytesFromString(finished_time)));

    FastRequestMaterial req_material;
    req_material.outer_kdc_req_der = outer_request_der;
    req_material.armor_ticket_key = ticket_key;
    FastReplyMaterial rep_material;
    rep_material.fast_reply_der = fast_reply_der;
    rep_material.ticket_der = ticket_der;
    rep_material.base_reply_key = base_reply_key;
    rep_material.has_base_reply_key = true;

    VerificationReport report =
        verifyFastExchange(crypto, req_material, rep_material, options);
    std::printf("legal exchange: %s\n", report.summary().c_str());
    std::printf("armor-key match: %d, reply-key match: %d, nonce: %u\n",
                report.armor_key.has_value() &&
                    report.armor_key->material == armor_key.material,
                report.reply_key.has_value() &&
                    report.reply_key->material == reply_key.material,
                report.fast_response ? report.fast_response->nonce : 0u);
    if (!report.ok) return 1;

    // Downgrade scenario: same body but padata carries only PA-ENC-TIMESTAMP.
    KdcRequest stripped;
    stripped.pvno = 5;
    stripped.msg_type = 10;
    stripped.padata = {PaData{kPaDataEncTimestamp, bytesFromString("timestamp"), {}}};
    stripped.req_body = makeBody(nonce + 1);
    FastRequestMaterial stripped_material;
    stripped_material.outer_kdc_req_der = encodeKdcRequest(stripped);
    stripped_material.armor_ticket_key = ticket_key;
    VerificationReport downgrade = verifyFastRequest(crypto, stripped_material, options);
    std::printf("stripped request verdict: ok=%d stripped=%d\n", downgrade.ok,
                downgrade.hasFailure(VerifyError::FastStripped));
    if (downgrade.ok || !downgrade.hasFailure(VerifyError::FastStripped)) return 1;

    std::printf("example completed successfully\n");
    return 0;
}
