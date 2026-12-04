#include "test_framework.hpp"

using namespace krb_fast;

namespace {

PrincipalName makeClientName() {
    PrincipalName name;
    name.name_type = 1;  // NT_PRINCIPAL
    name.name_string = {bytesFromString("alice")};
    return name;
}

PrincipalName makeTgtName() {
    PrincipalName name;
    name.name_type = 2;  // NT_SRV_INST
    name.name_string = {bytesFromString("krbtgt"), bytesFromString("EXAMPLE.COM")};
    return name;
}

}  // namespace

KF_TEST(asn1_principal_name_roundtrip) {
    PrincipalName original = makeTgtName();
    Bytes der = encodePrincipalName(original.name_type, original.name_string);
    PrincipalName parsed = parsePrincipalName(ByteSpan(der));
    CHECK_EQ(parsed.name_type, 2);
    CHECK_EQ(parsed.name_string.size(), 2u);
    CHECK(stringFromBytes(parsed.name_string[0]) == "krbtgt");
    CHECK(stringFromBytes(parsed.name_string[1]) == "EXAMPLE.COM");
    CHECK(parsed.equalsIdentity(original));
    CHECK(parsed.display() == "krbtgt/EXAMPLE.COM");
    CHECK(toHex(parsed.raw_der) == toHex(der));
}

KF_TEST(asn1_checksum_and_key_roundtrip) {
    Checksum checksum;
    checksum.cksumtype = 16;
    checksum.checksum = Bytes(12, 0x7E);
    Bytes der = encodeChecksum(16, ByteSpan(checksum.checksum));
    Checksum parsed = parseChecksum(ByteSpan(der));
    CHECK_EQ(parsed.cksumtype, 16);
    CHECK_EQ(parsed.checksum.size(), 12u);
    CHECK(parsed.checksum == checksum.checksum);

    EncryptionKey key;
    key.etype = 18;
    key.key = Bytes(32, 0x11);
    Bytes key_der = encodeEncryptionKey(18, ByteSpan(key.key));
    EncryptionKey parsed_key = parseEncryptionKey(ByteSpan(key_der));
    CHECK_EQ(parsed_key.etype, 18);
    CHECK_EQ(parsed_key.key.size(), 32u);
    CHECK(parsed_key.key == key.key);
}

KF_TEST(asn1_encrypted_data_kvno_optional) {
    Bytes cipher(40, 0x5A);
    Bytes no_kvno = encodeEncryptedData(18, ByteSpan(cipher));
    EncryptedData parsed = parseEncryptedData(ByteSpan(no_kvno));
    CHECK_EQ(parsed.etype, 18);
    CHECK(!parsed.kvno.has_value());
    CHECK(parsed.cipher == cipher);

    Bytes with_kvno = encodeEncryptedData(17, ByteSpan(cipher), 1);
    EncryptedData parsed2 = parseEncryptedData(ByteSpan(with_kvno));
    CHECK_EQ(parsed2.etype, 17);
    CHECK(parsed2.kvno.has_value());
    CHECK_EQ(*parsed2.kvno, 1);
}

KF_TEST(asn1_pa_data_roundtrip) {
    Bytes inner = Bytes{0x30, 0x03, 0x02, 0x01, 0x05};  // arbitrary pa-value blob
    Bytes der = encodePaData(136, ByteSpan(inner));
    PaData parsed = parsePaData(ByteSpan(der));
    CHECK_EQ(parsed.pa_type, 136);
    CHECK(parsed.pa_value == inner);
}

KF_TEST(asn1_kdc_req_body_binds_raw_der_and_fields) {
    KdcReqBody body;
    body.kdc_options = 0x40000000u;  // renewable? any flag bits
    body.cname = makeClientName();
    body.realm = bytesFromString("EXAMPLE.COM");
    body.sname = makeTgtName();
    body.srealm = bytesFromString("EXAMPLE.COM");
    body.till_time = bytesFromString("20271204000000Z");
    body.nonce = 0x12345678u;
    body.etypes = {18, 17, 16};
    body.raw_der = encodeKdcReqBody(body);

    KdcReqBody parsed = parseKdcReqBody(ByteSpan(body.raw_der));
    CHECK(toHex(parsed.raw_der) == toHex(body.raw_der));  // exact binding bytes
    CHECK_EQ(parsed.kdc_options, 0x40000000u);
    CHECK(parsed.nonce.has_value());
    CHECK_EQ(*parsed.nonce, 0x12345678u);
    CHECK_EQ(parsed.etypes.size(), 3u);
    CHECK_EQ(parsed.etypes[0], 18);
    CHECK_EQ(parsed.etypes[1], 17);
    CHECK_EQ(parsed.etypes[2], 16);
    CHECK(stringFromBytes(parsed.realm) == "EXAMPLE.COM");
    CHECK(parsed.cname.has_value());
    CHECK(parsed.cname->equalsIdentity(makeClientName()));
    CHECK(parsed.sname.equalsIdentity(makeTgtName()));
    auto epoch = parseKerberosTime(ByteSpan(parsed.till_time));
    CHECK(epoch.has_value());
}

KF_TEST(asn1_full_kdc_request_wrapper_and_padata_extraction) {
    KdcReqBody body;
    body.realm = bytesFromString("EXAMPLE.COM");
    body.sname = makeTgtName();
    body.srealm = bytesFromString("EXAMPLE.COM");
    body.till_time = bytesFromString("20271204000000Z");
    body.nonce = 777;
    body.etypes = {18};
    body.raw_der = encodeKdcReqBody(body);

    Bytes fake_fast_value = bytesFromString("FAST-VALUE-BLOB");
    KdcRequest request;
    request.pvno = 5;
    request.msg_type = 10;
    request.padata = {PaData{136, fake_fast_value, {}}};
    request.req_body = body;
    Bytes message = encodeKdcRequest(request);
    CHECK(message[0] == 0x6A);  // AS-REQ APPLICATION 10

    KdcRequest parsed = parseKdcRequest(ByteSpan(message));
    CHECK_EQ(parsed.pvno, 5);
    CHECK_EQ(parsed.msg_type, 10);
    CHECK_EQ(parsed.application_tag, 10u);
    CHECK_EQ(parsed.padata.size(), 1u);
    CHECK_EQ(parsed.padata[0].pa_type, 136);
    CHECK(parsed.padata[0].pa_value == fake_fast_value);
    CHECK(toHex(parsed.req_body.raw_der) == toHex(body.raw_der));
    const PaData* fast = findPaData(parsed.padata, 136);
    CHECK(fast != nullptr);
    CHECK(containsFastPadata(ByteSpan(message)));
}

KF_TEST(asn1_pafxFast_request_both_wire_forms) {
    Checksum checksum{16, Bytes(12, 0x11), {}};
    EncryptedData enc{18, std::nullopt, Bytes(64, 0x22), {}};
    FastArmor armor;
    armor.armor_type = 1;
    armor.armor_value = Bytes(100, 0x33);
    armor.armor_key = EncryptionKey{18, Bytes(32, 0x44), {}};

    PafxFastRequest request;
    request.armor = armor;
    request.req_checksum = checksum;
    request.enc_fast_req = enc;

    // Real RFC wire form: CHOICE armored-data [0] wrapping the SEQUENCE.
    Bytes choice_form = encodePafxFastRequest(request, true);
    CHECK(choice_form[0] == 0xA0);
    PafxFastRequest parsed_choice = parsePafxFastRequest(ByteSpan(choice_form));
    CHECK(parsed_choice.choice_wrapped);
    CHECK(parsed_choice.armor.has_value());
    CHECK_EQ(parsed_choice.armor->armor_type, 1);
    CHECK_EQ(parsed_choice.armor->armor_value.size(), 100u);
    CHECK(parsed_choice.armor->armor_key.has_value());
    CHECK_EQ(parsed_choice.armor->armor_key->etype, 18);
    CHECK_EQ(parsed_choice.req_checksum.cksumtype, 16);
    CHECK_EQ(parsed_choice.req_checksum.checksum.size(), 12u);
    CHECK_EQ(parsed_choice.enc_fast_req.etype, 18);
    CHECK_EQ(parsed_choice.enc_fast_req.cipher.size(), 64u);

    // Direct SEQUENCE form (the task's canonical three-field shape).
    Bytes direct_form = encodePafxFastRequest(request, false);
    CHECK(direct_form[0] == 0x30);
    PafxFastRequest parsed_direct = parsePafxFastRequest(ByteSpan(direct_form));
    CHECK(!parsed_direct.choice_wrapped);
    CHECK(parsed_direct.armor.has_value());
    CHECK_EQ(parsed_direct.req_checksum.cksumtype, 16);
}

KF_TEST(asn1_krb_fast_req_and_response_roundtrip) {
    KdcReqBody inner_body;
    inner_body.realm = bytesFromString("EXAMPLE.COM");
    inner_body.sname = makeTgtName();
    inner_body.srealm = bytesFromString("EXAMPLE.COM");
    inner_body.till_time = bytesFromString("20271204000000Z");
    inner_body.nonce = 4242;
    inner_body.etypes = {18};
    inner_body.raw_der = encodeKdcReqBody(inner_body);

    KrbFastReq fast_req;
    fast_req.fast_options = 0;
    fast_req.padata = {PaData{2, bytesFromString("timestamp-padata"), {}}};
    fast_req.req_body = inner_body;
    Bytes req_der = encodeKrbFastReq(fast_req);
    KrbFastReq parsed_req = parseKrbFastReq(ByteSpan(req_der));
    CHECK_EQ(parsed_req.fast_options, 0u);
    CHECK_EQ(parsed_req.padata.size(), 1u);
    CHECK_EQ(parsed_req.padata[0].pa_type, 2);
    CHECK_EQ(*parsed_req.req_body.nonce, 4242u);
    CHECK(toHex(parsed_req.req_body.raw_der) == toHex(inner_body.raw_der));

    KrbFastFinished finished;
    finished.timestamp = bytesFromString("20261204074000Z");
    finished.usec = 123456;
    finished.crealm = bytesFromString("EXAMPLE.COM");
    finished.cname = makeClientName();
    finished.ticket_checksum = Checksum{16, Bytes(12, 0x99), {}};

    KrbFastResponse response;
    response.padata = {};
    response.strengthen_key = EncryptionKey{18, Bytes(32, 0x55), {}};
    response.finished = finished;
    response.nonce = 4242;
    Bytes resp_der = encodeKrbFastResponse(response);
    KrbFastResponse parsed_resp = parseKrbFastResponse(ByteSpan(resp_der));
    CHECK_EQ(parsed_resp.nonce, 4242u);
    CHECK(parsed_resp.strengthen_key.has_value());
    CHECK_EQ(parsed_resp.strengthen_key->key.size(), 32u);
    CHECK(parsed_resp.finished.has_value());
    CHECK(stringFromBytes(parsed_resp.finished->timestamp) == "20261204074000Z");
    CHECK_EQ(parsed_resp.finished->usec, 123456);
    CHECK(parsed_resp.finished->cname.equalsIdentity(makeClientName()));
    CHECK_EQ(parsed_resp.finished->ticket_checksum.cksumtype, 16);
    CHECK_EQ(parsed_resp.finished->ticket_checksum.checksum[0], 0x99);

    PafxFastReply reply;
    reply.enc_fast_rep = EncryptedData{18, std::nullopt, resp_der, {}};
    Bytes reply_der = encodePafxFastReplyEncRep(*reply.enc_fast_rep);
    PafxFastReply parsed_reply = parsePafxFastReply(ByteSpan(reply_der));
    CHECK(parsed_reply.enc_fast_rep.has_value());
    CHECK(!parsed_reply.armor_data.has_value());
    CHECK(parsed_reply.enc_fast_rep->cipher == resp_der);
}

KF_TEST(asn1_kerberos_time_parsing) {
    auto epoch = parseKerberosTime(ByteSpan(bytesFromString("20261204074000Z")));
    CHECK(epoch.has_value());
    CHECK_EQ(*epoch, 1796370000);
    CHECK(!parseKerberosTime(ByteSpan(bytesFromString("2026-12-04T07:40:00Z"))).has_value());
    CHECK(!parseKerberosTime(ByteSpan(bytesFromString("20261304074000Z"))).has_value());  // month 13
    CHECK(!parseKerberosTime(ByteSpan(bytesFromString("not-a-time-at-all!!"))).has_value());
}

KF_TEST(asn1_strict_parser_rejects_trailing_garbage_in_fast_request) {
    Checksum checksum{16, Bytes(12, 0x01), {}};
    EncryptedData enc{18, std::nullopt, Bytes(32, 0x02), {}};
    PafxFastRequest request;
    request.req_checksum = checksum;
    request.enc_fast_req = enc;
    Bytes der = encodePafxFastRequest(request, false);
    der.insert(der.begin() + der.size() / 2, 0x00);  // corrupt length framing? insert raw byte
    // Inserting a byte mid-structure desynchronizes; parser must throw, not crash.
    bool threw = false;
    try {
        parsePafxFastRequest(ByteSpan(der));
    } catch (const DerError&) {
        threw = true;
    }
    CHECK(threw);
}

KF_TEST(asn1_ticket_encoder_uses_application_one) {
    EncryptedData enc_part{18, std::nullopt, Bytes(24, 0xAB), {}};
    Bytes ticket = encodeTicket(5, ByteSpan(bytesFromString("EXAMPLE.COM")),
                                makeTgtName(), enc_part);
    CHECK(ticket[0] == 0x61);  // Ticket ::= [APPLICATION 1]
    DerTlv top = parseStrictTop(ByteSpan(ticket));
    CHECK(top.tag.isApplication(1));
}

KF_TEST(asn1_kdc_rep_extracts_fast_reply_and_ticket) {
    EncryptedData reply_enc{18, std::nullopt, Bytes(40, 0x12), {}};
    Bytes reply_pa = encodePafxFastReplyEncRep(reply_enc);
    EncryptedData ticket_enc{18, std::nullopt, Bytes(24, 0xAB), {}};
    Bytes ticket = encodeTicket(5, ByteSpan(bytesFromString("EXAMPLE.COM")),
                                makeTgtName(), ticket_enc);

    std::vector<Bytes> rep_children;
    rep_children.push_back(encodeExplicitInteger(0, 5));
    rep_children.push_back(encodeExplicitInteger(1, 11));  // AS-REP
    rep_children.push_back(encodeExplicitContext(
        2, encodeSequence({encodePaData(kPaDataFxFast, ByteSpan(reply_pa))})));
    rep_children.push_back(encodeExplicitGeneralString(3, ByteSpan(bytesFromString("EXAMPLE.COM"))));
    rep_children.push_back(encodeExplicitContext(
        4, encodePrincipalName(1, {bytesFromString("alice")})));
    rep_children.push_back(encodeExplicitContext(5, ticket));
    rep_children.push_back(encodeExplicitContext(
        6, encodeEncryptedData(18, ByteSpan(Bytes(32, 0xCD)))));
    Bytes rep_seq = encodeSequence(rep_children);
    Bytes as_rep = encodeApplication(11, rep_seq);  // AS-REP [APPLICATION 11]

    PafxFastReply extracted_reply = extractFastReplyFromKdcRep(ByteSpan(as_rep));
    CHECK(extracted_reply.enc_fast_rep.has_value());
    CHECK_EQ(extracted_reply.enc_fast_rep->etype, 18);
    CHECK_EQ(extracted_reply.enc_fast_rep->cipher.size(), 40u);

    Bytes extracted_ticket = extractTicketDerFromKdcRep(ByteSpan(as_rep));
    CHECK(extracted_ticket == ticket);
    CHECK(extracted_ticket[0] == 0x61);

    // TGS-REP uses [APPLICATION 13] and must be accepted as well.
    Bytes tgs_rep = encodeApplication(13, rep_seq);
    CHECK(extractTicketDerFromKdcRep(ByteSpan(tgs_rep)) == ticket);
    PafxFastReply tgs_reply = extractFastReplyFromKdcRep(ByteSpan(tgs_rep));
    CHECK(tgs_reply.enc_fast_rep.has_value());
}
