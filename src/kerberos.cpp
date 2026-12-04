#include "krb_fast/kerberos.hpp"

#include <array>
#include <cctype>
#include <ctime>

namespace krb_fast {

namespace {

[[noreturn]] void throwDer(DerErrorCode code, const std::string& msg) {
    throw DerError(code, msg);
}

DerTlv expectSequenceTop(ByteSpan bytes, const char* what) {
    DerTlv top = parseStrictTop(bytes);
    if (top.tag.tag_class != TagClass::Universal || top.tag.number != 16 ||
        !top.tag.constructed) {
        throwDer(DerErrorCode::UnexpectedTag, std::string("expected SEQUENCE for ") + what);
    }
    return top;
}

Bytes explicitUniversalBytes(const DerTlv& field, std::uint32_t universal_number) {
    DerTlv inner = readExplicitInner(field.content);
    if (inner.tag.tag_class != TagClass::Universal || inner.tag.number != universal_number) {
        throwDer(DerErrorCode::UnexpectedTag, "expected explicit wrapper around universal TLV");
    }
    if (inner.tag.constructed) {
        throwDer(DerErrorCode::ConstructedPrimitive, "inner universal value must be primitive");
    }
    return toBytes(inner.content);
}

std::vector<Bytes> parseGeneralStringList(ByteSpan explicit_field_content) {
    DerTlv list = readExplicitInner(explicit_field_content);
    if (!list.tag.isUniversal(16) || !list.tag.constructed) {
        throwDer(DerErrorCode::UnexpectedTag, "expected SEQUENCE OF GeneralString");
    }
    std::vector<Bytes> result;
    DerReader reader(list.content);
    while (!reader.eof()) {
        DerTlv item = reader.readPrimitiveUniversal(27);  // GeneralString
        result.push_back(toBytes(item.content));
    }
    return result;
}

std::vector<PaData> parsePaDataList(ByteSpan explicit_field_content) {
    DerTlv list = readExplicitInner(explicit_field_content);
    if (!list.tag.isUniversal(16) || !list.tag.constructed) {
        throwDer(DerErrorCode::UnexpectedTag, "expected SEQUENCE OF PA-DATA");
    }
    std::vector<PaData> result;
    DerReader reader(list.content);
    while (!reader.eof()) {
        DerTlv item = reader.readTlv();
        result.push_back(parsePaData(item.full));
    }
    return result;
}

std::vector<std::int32_t> parseInt32List(ByteSpan explicit_field_content) {
    DerTlv list = readExplicitInner(explicit_field_content);
    if (!list.tag.isUniversal(16) || !list.tag.constructed) {
        throwDer(DerErrorCode::UnexpectedTag, "expected SEQUENCE OF Int32");
    }
    std::vector<std::int32_t> result;
    DerReader reader(list.content);
    while (!reader.eof()) {
        DerTlv item = reader.readTlv();
        result.push_back(static_cast<std::int32_t>(readIntegerTlv(item)));
    }
    return result;
}

Bytes encodeGeneralizedTime(ByteSpan time_bytes) {
    return encodeTlv(0x18, time_bytes);  // GeneralizedTime
}

}  // namespace

std::string PrincipalName::display() const {
    std::string out;
    for (std::size_t i = 0; i < name_string.size(); ++i) {
        if (i) out += '/';
        out += stringFromBytes(name_string[i]);
    }
    return out;
}

bool PrincipalName::equalsIdentity(const PrincipalName& other) const {
    if (name_type != other.name_type || name_string.size() != other.name_string.size()) {
        return false;
    }
    for (std::size_t i = 0; i < name_string.size(); ++i) {
        if (name_string[i] != other.name_string[i]) return false;
    }
    return true;
}

PrincipalName parsePrincipalName(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "PrincipalName");
    PrincipalName out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.isContext(0) && field.tag.constructed) {
            out.name_type = static_cast<std::int32_t>(readExplicitInteger(field));
        } else if (field.tag.isContext(1) && field.tag.constructed) {
            out.name_string = parseGeneralStringList(field.content);
        }
    }
    if (out.name_string.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "PrincipalName missing name-string");
    }
    return out;
}

Checksum parseChecksum(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "Checksum");
    Checksum out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.isContext(0) && field.tag.constructed) {
            out.cksumtype = static_cast<std::int32_t>(readExplicitInteger(field));
        } else if (field.tag.isContext(1) && field.tag.constructed) {
            out.checksum = readExplicitOctetString(field);
        }
    }
    if (out.checksum.empty()) throwDer(DerErrorCode::UnexpectedTag, "Checksum missing checksum value");
    return out;
}

EncryptionKey parseEncryptionKey(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "EncryptionKey");
    EncryptionKey out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.isContext(0) && field.tag.constructed) {
            out.etype = static_cast<std::int32_t>(readExplicitInteger(field));
        } else if (field.tag.isContext(1) && field.tag.constructed) {
            out.key = readExplicitOctetString(field);
        }
    }
    if (out.key.empty()) throwDer(DerErrorCode::UnexpectedTag, "EncryptionKey missing keyvalue");
    return out;
}

EncryptedData parseEncryptedData(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "EncryptedData");
    EncryptedData out;
    out.raw_der = toBytes(tlv_bytes);
    bool saw_etype = false;
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.isContext(0) && field.tag.constructed) {
            out.etype = static_cast<std::int32_t>(readExplicitInteger(field));
            saw_etype = true;
        } else if (field.tag.isContext(1) && field.tag.constructed) {
            out.kvno = static_cast<std::int32_t>(readExplicitInteger(field));
        } else if (field.tag.isContext(2) && field.tag.constructed) {
            out.cipher = readExplicitOctetString(field);
        }
    }
    if (!saw_etype) throwDer(DerErrorCode::UnexpectedTag, "EncryptedData missing etype");
    if (out.cipher.empty()) throwDer(DerErrorCode::UnexpectedTag, "EncryptedData missing cipher");
    return out;
}

PaData parsePaData(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "PA-DATA");
    PaData out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.isContext(0) && field.tag.constructed) {
            out.pa_type = static_cast<std::int32_t>(readExplicitInteger(field));
        } else if (field.tag.isContext(1) && field.tag.constructed) {
            out.pa_value = readExplicitOctetString(field);
        }
    }
    return out;
}

KdcReqBody parseKdcReqBody(ByteSpan body_tlv_bytes) {
    DerTlv top = expectSequenceTop(body_tlv_bytes, "KDC-REQ-BODY");
    KdcReqBody out;
    out.raw_der = toBytes(body_tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0: {  // kdc-options BIT STRING
                DerTlv bit_tlv = readExplicitInner(field.content);
                Bytes bits = readBitStringTlv(bit_tlv);  // strips unused-bits prefix
                if (bits.size() >= 4) {
                    out.kdc_options = (static_cast<std::uint32_t>(bits[0]) << 24) |
                                      (static_cast<std::uint32_t>(bits[1]) << 16) |
                                      (static_cast<std::uint32_t>(bits[2]) << 8) |
                                      static_cast<std::uint32_t>(bits[3]);
                }
                break;
            }
            case 1:  // cname
                out.cname = parsePrincipalName(field.content);
                break;
            case 2:  // realm
                out.realm = readExplicitGeneralString(field);
                break;
            case 3:  // sname
                out.sname = parsePrincipalName(field.content);
                break;
            case 4:  // srealm
                out.srealm = readExplicitGeneralString(field);
                break;
            case 5:  // from
                out.from_time = explicitUniversalBytes(field, 24);
                break;
            case 6:  // till
                out.till_time = explicitUniversalBytes(field, 24);
                break;
            case 7:  // rtime
                out.rtime = explicitUniversalBytes(field, 24);
                break;
            case 8:  // nonce
                out.nonce = readExplicitUInt32(field);
                break;
            case 9:  // key
                // EncryptionKey OPTIONAL inside the body; not used by FAST.
                break;
            case 10:  // etype
                out.etypes = parseInt32List(field.content);
                break;
            default:
                // Unknown/extension fields (addresses, enc-authorization-data,
                // additional-tickets, ...) are preserved by the surrounding
                // integrity coverage but not interpreted.
                break;
        }
    }
    if (out.sname.name_string.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "KDC-REQ-BODY missing sname");
    }
    if (out.till_time.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "KDC-REQ-BODY missing till");
    }
    if (out.etypes.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "KDC-REQ-BODY missing etype list");
    }
    return out;
}

namespace {

KdcRequest parseKdcRequestSequence(ByteSpan seq_bytes, std::uint32_t app_tag,
                                   Bytes raw_message) {
    DerTlv top = expectSequenceTop(seq_bytes, "KDC-REQ");
    KdcRequest out;
    out.raw_message = std::move(raw_message);
    out.application_tag = app_tag;
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0:
                out.pvno = static_cast<std::int32_t>(readExplicitInteger(field));
                break;
            case 1:
                out.msg_type = static_cast<std::int32_t>(readExplicitInteger(field));
                break;
            case 2:
                out.padata = parsePaDataList(field.content);
                break;
            case 3:
                out.req_body = parseKdcReqBody(field.content);
                break;
            default:
                break;
        }
    }
    if (out.pvno != 5) {
        throwDer(DerErrorCode::UnexpectedTag, "unexpected Kerberos pvno");
    }
    if (out.msg_type != 10 && out.msg_type != 12) {
        throwDer(DerErrorCode::UnexpectedTag, "KDC-REQ msg-type must be 10 (AS) or 12 (TGS)");
    }
    return out;
}

}  // namespace

KdcRequest parseKdcRequest(ByteSpan message_bytes) {
    DerTlv top = parseStrictTop(message_bytes);
    if (top.tag.tag_class == TagClass::Application &&
        (top.tag.number == 10 || top.tag.number == 12) && top.tag.constructed) {
        return parseKdcRequestSequence(top.content, top.tag.number, toBytes(message_bytes));
    }
    if (top.tag.isUniversal(16) && top.tag.constructed) {
        return parseKdcRequestSequence(message_bytes, 0, toBytes(message_bytes));
    }
    throwDer(DerErrorCode::UnexpectedTag, "expected AS-REQ/TGS-REQ APPLICATION wrapper or KDC-REQ SEQUENCE");
}

FastArmor parseFastArmor(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "PA-FX-FAST-ARMOR");
    FastArmor out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0:
                out.armor_type = static_cast<std::int32_t>(readExplicitInteger(field));
                break;
            case 1:
                out.armor_value = readExplicitOctetString(field);
                break;
            case 2:
                out.armor_key = parseEncryptionKey(field.content);
                break;
            default:
                break;
        }
    }
    if (out.armor_value.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "PA-FX-FAST-ARMOR missing armor-value");
    }
    return out;
}

namespace {

PafxFastRequest parseArmoredReqSequence(ByteSpan seq_bytes, bool choice_wrapped) {
    DerTlv top = expectSequenceTop(seq_bytes, "KrbFastArmoredReq");
    PafxFastRequest out;
    out.raw_der = toBytes(seq_bytes);
    out.choice_wrapped = choice_wrapped;
    bool saw_checksum = false;
    bool saw_enc = false;
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0:
                out.armor = parseFastArmor(field.content);
                break;
            case 1:
                out.req_checksum = parseChecksum(field.content);
                saw_checksum = true;
                break;
            case 2:
                out.enc_fast_req = parseEncryptedData(field.content);
                saw_enc = true;
                break;
            default:
                break;
        }
    }
    if (!saw_checksum) throwDer(DerErrorCode::UnexpectedTag, "PA-FX-FAST-REQUEST missing req-checksum");
    if (!saw_enc) throwDer(DerErrorCode::UnexpectedTag, "PA-FX-FAST-REQUEST missing enc-fast-req");
    return out;
}

}  // namespace

PafxFastRequest parsePafxFastRequest(ByteSpan pa_value_bytes) {
    DerTlv top = parseStrictTop(pa_value_bytes);
    if (top.tag.isUniversal(16) && top.tag.constructed) {
        // Direct SEQUENCE form: the three fields live in the outer sequence.
        return parseArmoredReqSequence(pa_value_bytes, false);
    }
    if (top.tag.isContext(0) && top.tag.constructed) {
        // RFC wire CHOICE: armored-data [0] KrbFastArmoredReq.
        DerTlv inner = parseStrictTop(top.content);
        if (!inner.tag.isUniversal(16) || !inner.tag.constructed) {
            throwDer(DerErrorCode::UnexpectedTag, "armored-data [0] must wrap a KrbFastArmoredReq SEQUENCE");
        }
        return parseArmoredReqSequence(top.content, true);
    }
    throwDer(DerErrorCode::UnexpectedTag, "PA-FX-FAST-REQUEST must be a SEQUENCE or armored-data [0] CHOICE");
}

KrbFastReq parseKrbFastReq(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "KrbFastReq");
    KrbFastReq out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0:
                out.fast_options = readExplicitUInt32(field);
                break;
            case 1:
                out.padata = parsePaDataList(field.content);
                break;
            case 2:
                out.req_body = parseKdcReqBody(field.content);
                break;
            default:
                break;
        }
    }
    if (out.req_body.etypes.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "KrbFastReq missing req-body");
    }
    return out;
}

KrbFastFinished parseKrbFastFinished(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "KrbFastFinished");
    KrbFastFinished out;
    out.raw_der = toBytes(tlv_bytes);
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0:
                out.timestamp = explicitUniversalBytes(field, 24);
                break;
            case 1:
                out.usec = static_cast<std::int32_t>(readExplicitInteger(field));
                break;
            case 2:
                out.crealm = readExplicitGeneralString(field);
                break;
            case 3:
                out.cname = parsePrincipalName(field.content);
                break;
            case 4:
                out.ticket_checksum = parseChecksum(field.content);
                break;
            default:
                break;
        }
    }
    if (out.timestamp.empty()) throwDer(DerErrorCode::UnexpectedTag, "KrbFastFinished missing timestamp");
    if (out.crealm.empty()) throwDer(DerErrorCode::UnexpectedTag, "KrbFastFinished missing crealm");
    if (out.ticket_checksum.checksum.empty()) {
        throwDer(DerErrorCode::UnexpectedTag, "KrbFastFinished missing ticket-checksum");
    }
    return out;
}

KrbFastResponse parseKrbFastResponse(ByteSpan tlv_bytes) {
    DerTlv top = expectSequenceTop(tlv_bytes, "KrbFastResponse");
    KrbFastResponse out;
    out.raw_der = toBytes(tlv_bytes);
    bool saw_nonce = false;
    DerReader reader(top.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.tag_class != TagClass::ContextSpecific) continue;
        switch (field.tag.number) {
            case 0:
                out.padata = parsePaDataList(field.content);
                break;
            case 1:
                out.strengthen_key = parseEncryptionKey(field.content);
                break;
            case 2:
                out.finished = parseKrbFastFinished(field.content);
                break;
            case 3:
                out.nonce = readExplicitUInt32(field);
                saw_nonce = true;
                break;
            default:
                break;
        }
    }
    if (!saw_nonce) throwDer(DerErrorCode::UnexpectedTag, "KrbFastResponse missing nonce");
    return out;
}

PafxFastReply parsePafxFastReply(ByteSpan pa_value_bytes) {
    DerTlv top = parseStrictTop(pa_value_bytes);
    PafxFastReply out;
    out.raw_der = toBytes(pa_value_bytes);
    if (top.tag.isContext(0) && top.tag.constructed) {
        out.armor_data = parseFastArmor(top.content);
        return out;
    }
    if (top.tag.isContext(1) && top.tag.constructed) {
        out.enc_fast_rep = parseEncryptedData(top.content);
        return out;
    }
    throwDer(DerErrorCode::UnexpectedTag, "PA-FX-FAST-REPLY must be armor-data [0] or enc-fast-rep [1]");
}

const PaData* findPaData(const std::vector<PaData>& padata, std::int32_t pa_type) {
    for (const PaData& item : padata) {
        if (item.pa_type == pa_type) return &item;
    }
    return nullptr;
}

PafxFastRequest extractFastRequestFromKdcReq(ByteSpan kdc_req_message) {
    KdcRequest request = parseKdcRequest(kdc_req_message);
    const PaData* fast = findPaData(request.padata, kPaDataFxFast);
    if (fast == nullptr) throwDer(DerErrorCode::UnexpectedTag, "no PA-FX-FAST (136) padata in KDC-REQ");
    return parsePafxFastRequest(fast->pa_value);
}

PafxFastReply extractFastReplyFromKdcRep(ByteSpan kdc_rep_message) {
    // KDC-REP is [APPLICATION 11]; TGS-REP is [APPLICATION 13]. Accept either.
    DerTlv top = parseStrictTop(kdc_rep_message);
    DerTlv seq;
    if (top.tag.tag_class == TagClass::Application && top.tag.constructed &&
        (top.tag.number == 11 || top.tag.number == 13)) {
        seq = parseStrictTop(top.content);
    } else if (top.tag.isUniversal(16) && top.tag.constructed) {
        seq = top;
    } else {
        throwDer(DerErrorCode::UnexpectedTag, "expected KDC-REP/TGS-REP message");
    }
    DerReader reader(seq.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        if (field.tag.isContext(2) && field.tag.constructed) {
            std::vector<PaData> padata = parsePaDataList(field.content);
            const PaData* fast = findPaData(padata, kPaDataFxFast);
            if (fast != nullptr) return parsePafxFastReply(fast->pa_value);
        }
    }
    throwDer(DerErrorCode::UnexpectedTag, "no PA-FX-FAST (136) padata in KDC-REP");
}

Bytes extractTicketDerFromKdcRep(ByteSpan kdc_rep_message) {
    DerTlv top = parseStrictTop(kdc_rep_message);
    DerTlv seq;
    if (top.tag.tag_class == TagClass::Application && top.tag.constructed &&
        (top.tag.number == 11 || top.tag.number == 13)) {
        seq = parseStrictTop(top.content);
    } else if (top.tag.isUniversal(16) && top.tag.constructed) {
        seq = top;
    } else {
        throwDer(DerErrorCode::UnexpectedTag, "expected KDC-REP/TGS-REP message");
    }
    DerReader reader(seq.content);
    while (!reader.eof()) {
        DerTlv field = reader.readTlv();
        // KDC-REP ticket field is [5] Ticket (explicit wrapper around the
        // APPLICATION 1 Ticket TLV).
        if (field.tag.isContext(5) && field.tag.constructed) {
            return toBytes(field.content);
        }
    }
    throwDer(DerErrorCode::UnexpectedTag, "KDC-REP has no ticket [5] field");
}

std::optional<std::int64_t> parseKerberosTime(ByteSpan generalized_time) {
    const std::string s = stringFromBytes(generalized_time);
    if (s.size() != 15 || s[14] != 'Z') return std::nullopt;
    for (std::size_t i = 0; i < 14; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return std::nullopt;
    }
    int year = std::stoi(s.substr(0, 4));
    int month = std::stoi(s.substr(4, 2));
    int day = std::stoi(s.substr(6, 2));
    int hour = std::stoi(s.substr(8, 2));
    int minute = std::stoi(s.substr(10, 2));
    int second = std::stoi(s.substr(12, 2));
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 ||
        minute > 59 || second > 60) {
        return std::nullopt;
    }
    // Days since 1970-01-01 (Howard Hinnant civil-date algorithm).
    int y = year - (month <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    std::int64_t days = static_cast<std::int64_t>(era) * 146097 + doe - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

// ---- Encoders --------------------------------------------------------------

Bytes encodePrincipalName(std::int32_t name_type, const std::vector<Bytes>& name_strings) {
    std::vector<Bytes> general_strings;
    general_strings.reserve(name_strings.size());
    for (const Bytes& part : name_strings) general_strings.push_back(encodeGeneralString(ByteSpan(part)));
    return encodeSequence({
        encodeExplicitInteger(0, name_type),
        encodeExplicitContext(1, encodeSequence(general_strings)),
    });
}

Bytes encodeChecksum(std::int32_t cksumtype, ByteSpan checksum) {
    return encodeSequence({
        encodeExplicitInteger(0, cksumtype),
        encodeExplicitOctetString(1, checksum),
    });
}

Bytes encodeEncryptionKey(std::int32_t etype, ByteSpan key) {
    return encodeSequence({
        encodeExplicitInteger(0, etype),
        encodeExplicitOctetString(1, key),
    });
}

Bytes encodeEncryptedData(std::int32_t etype, ByteSpan cipher,
                         std::optional<std::int32_t> kvno) {
    std::vector<Bytes> children;
    children.push_back(encodeExplicitInteger(0, etype));
    if (kvno.has_value()) children.push_back(encodeExplicitInteger(1, *kvno));
    children.push_back(encodeExplicitOctetString(2, cipher));
    return encodeSequence(children);
}

Bytes encodePaData(std::int32_t pa_type, ByteSpan pa_value) {
    return encodeSequence({
        encodeExplicitInteger(0, pa_type),
        encodeExplicitOctetString(1, pa_value),
    });
}

Bytes encodeKdcReqBody(const KdcReqBody& body) {
    std::vector<Bytes> children;
    Bytes options(4);
    storeBe32(options.data(), body.kdc_options);
    children.push_back(encodeExplicitContext(0, encodeBitString(ByteSpan(options))));
    if (body.cname.has_value()) {
        children.push_back(encodeExplicitContext(
            1, encodePrincipalName(body.cname->name_type, body.cname->name_string)));
    }
    children.push_back(encodeExplicitGeneralString(2, ByteSpan(body.realm)));
    children.push_back(encodeExplicitContext(
        3, encodePrincipalName(body.sname.name_type, body.sname.name_string)));
    children.push_back(encodeExplicitGeneralString(4, ByteSpan(body.srealm)));
    if (body.from_time.has_value()) {
        children.push_back(encodeExplicitContext(5, encodeGeneralizedTime(ByteSpan(*body.from_time))));
    }
    children.push_back(encodeExplicitContext(6, encodeGeneralizedTime(ByteSpan(body.till_time))));
    if (body.rtime.has_value()) {
        children.push_back(encodeExplicitContext(7, encodeGeneralizedTime(ByteSpan(*body.rtime))));
    }
    if (body.nonce.has_value()) {
        children.push_back(encodeExplicitUInt32(8, *body.nonce));
    }
    if (!body.etypes.empty()) {
        std::vector<Bytes> etype_tlvs;
        for (std::int32_t et : body.etypes) etype_tlvs.push_back(encodeInteger(et));
        children.push_back(encodeExplicitContext(10, encodeSequence(etype_tlvs)));
    }
    return encodeSequence(children);
}

Bytes encodeKdcRequest(const KdcRequest& request) {
    std::vector<Bytes> pa_tlvs;
    for (const PaData& pa : request.padata) {
        pa_tlvs.push_back(encodePaData(pa.pa_type, ByteSpan(pa.pa_value)));
    }
    std::vector<Bytes> children;
    children.push_back(encodeExplicitInteger(0, request.pvno));
    children.push_back(encodeExplicitInteger(1, request.msg_type));
    if (!request.padata.empty()) {
        children.push_back(encodeExplicitContext(2, encodeSequence(pa_tlvs)));
    }
    const Bytes& body_der = request.req_body.raw_der.empty()
                               ? encodeKdcReqBody(request.req_body)
                               : request.req_body.raw_der;
    children.push_back(encodeExplicitContext(3, body_der));
    Bytes seq = encodeSequence(children);
    std::uint32_t app_tag = request.msg_type == 12 ? 12 : 10;
    return encodeApplication(app_tag, seq);
}

Bytes encodeFastArmor(const FastArmor& armor) {
    std::vector<Bytes> children;
    children.push_back(encodeExplicitInteger(0, armor.armor_type));
    children.push_back(encodeExplicitOctetString(1, ByteSpan(armor.armor_value)));
    if (armor.armor_key.has_value()) {
        const EncryptionKey& key = *armor.armor_key;
        children.push_back(encodeExplicitContext(
            2, encodeEncryptionKey(key.etype, ByteSpan(key.key))));
    }
    return encodeSequence(children);
}

Bytes encodePafxFastRequest(const PafxFastRequest& request, bool choice_wrap) {
    std::vector<Bytes> children;
    if (request.armor.has_value()) {
        children.push_back(encodeExplicitContext(0, encodeFastArmor(*request.armor)));
    }
    children.push_back(encodeExplicitContext(
        1, encodeChecksum(request.req_checksum.cksumtype, ByteSpan(request.req_checksum.checksum))));
    children.push_back(encodeExplicitContext(
        2, encodeEncryptedData(request.enc_fast_req.etype,
                               ByteSpan(request.enc_fast_req.cipher),
                               request.enc_fast_req.kvno)));
    Bytes armored = encodeSequence(children);
    if (choice_wrap) return encodeExplicitContext(0, armored);
    return armored;
}

Bytes encodeKrbFastReq(const KrbFastReq& req) {
    std::vector<Bytes> pa_tlvs;
    for (const PaData& pa : req.padata) {
        pa_tlvs.push_back(encodePaData(pa.pa_type, ByteSpan(pa.pa_value)));
    }
    const Bytes& body_der = req.req_body.raw_der.empty()
                               ? encodeKdcReqBody(req.req_body)
                               : req.req_body.raw_der;
    return encodeSequence({
        encodeExplicitUInt32(0, req.fast_options),
        encodeExplicitContext(1, encodeSequence(pa_tlvs)),
        encodeExplicitContext(2, body_der),
    });
}

Bytes encodeKrbFastFinished(const KrbFastFinished& finished) {
    return encodeSequence({
        encodeExplicitContext(0, encodeGeneralizedTime(ByteSpan(finished.timestamp))),
        encodeExplicitInteger(1, finished.usec),
        encodeExplicitGeneralString(2, ByteSpan(finished.crealm)),
        encodeExplicitContext(3, encodePrincipalName(finished.cname.name_type,
                                                    finished.cname.name_string)),
        encodeExplicitContext(4, encodeChecksum(finished.ticket_checksum.cksumtype,
                                                ByteSpan(finished.ticket_checksum.checksum))),
    });
}

Bytes encodeKrbFastResponse(const KrbFastResponse& response) {
    std::vector<Bytes> pa_tlvs;
    for (const PaData& pa : response.padata) {
        pa_tlvs.push_back(encodePaData(pa.pa_type, ByteSpan(pa.pa_value)));
    }
    std::vector<Bytes> children;
    children.push_back(encodeExplicitContext(0, encodeSequence(pa_tlvs)));
    if (response.strengthen_key.has_value()) {
        const EncryptionKey& key = *response.strengthen_key;
        children.push_back(encodeExplicitContext(
            1, encodeEncryptionKey(key.etype, ByteSpan(key.key))));
    }
    if (response.finished.has_value()) {
        children.push_back(encodeExplicitContext(2, encodeKrbFastFinished(*response.finished)));
    }
    children.push_back(encodeExplicitUInt32(3, response.nonce));
    return encodeSequence(children);
}

Bytes encodePafxFastReplyEncRep(const EncryptedData& enc_rep) {
    return encodeExplicitContext(
        1, encodeEncryptedData(enc_rep.etype, ByteSpan(enc_rep.cipher), enc_rep.kvno));
}

Bytes encodeTicket(std::int32_t tkt_vno, ByteSpan realm,
                   const PrincipalName& sname, const EncryptedData& enc_part) {
    Bytes seq = encodeSequence({
        encodeExplicitInteger(0, tkt_vno),
        encodeExplicitGeneralString(1, realm),
        encodeExplicitContext(2, encodePrincipalName(sname.name_type, sname.name_string)),
        encodeExplicitContext(3, encodeEncryptedData(enc_part.etype,
                                                     ByteSpan(enc_part.cipher),
                                                     enc_part.kvno)),
    });
    return encodeApplication(1, seq);  // Ticket ::= [APPLICATION 1]
}

}  // namespace krb_fast
