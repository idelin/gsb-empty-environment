#pragma once

#include "krb_fast/bytes.hpp"
#include "krb_fast/crypto.hpp"
#include "krb_fast/der.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace krb_fast {

// ---- RFC 4120 / RFC 6113 domain structures --------------------------------

struct PrincipalName {
    std::int32_t name_type = 0;          // [0] name-type (e.g. 1 = NT_PRINCIPAL)
    std::vector<Bytes> name_string;       // [1] SEQUENCE OF GeneralString
    Bytes raw_der;                        // full PrincipalName TLV

    std::string display() const;
    bool equalsIdentity(const PrincipalName& other) const;
};

struct RealmName {
    Bytes value;                          // GeneralString bytes
    Bytes raw_der;
    std::string str() const { return stringFromBytes(value); }
    bool equalsString(ByteSpan other) const { return value == toBytes(other); }
};

struct Checksum {
    std::int32_t cksumtype = 0;           // [0]
    Bytes checksum;                       // [1] OCTET STRING (truncated MAC)
    Bytes raw_der;                        // full Checksum TLV
};

struct EncryptionKey {
    std::int32_t etype = 0;               // [0] keytype
    Bytes key;                            // [1] keyvalue
    Bytes raw_der;

    Key toKey() const { return Key{etype, key}; }
};

struct EncryptedData {
    std::int32_t etype = 0;               // [0]
    std::optional<std::int32_t> kvno;     // [1] OPTIONAL
    Bytes cipher;                         // [2] OCTET STRING
    Bytes raw_der;
};

struct PaData {
    std::int32_t pa_type = 0;             // [0]
    Bytes pa_value;                       // [1] OCTET STRING (inner DER blob)
    Bytes raw_der;
};

struct KdcReqBody {
    Bytes raw_der;                        // full KDC-REQ-BODY TLV (30 ...)
    std::uint32_t kdc_options = 0;        // [0] BIT STRING as uint32
    std::optional<PrincipalName> cname;    // [1]
    Bytes realm;                          // [2] GeneralString (server realm)
    PrincipalName sname;                  // [3]
    Bytes srealm;                         // [4]
    std::optional<Bytes> from_time;        // [5] KerberosTime
    Bytes till_time;                      // [6] KerberosTime
    std::optional<Bytes> rtime;            // [7]
    std::optional<std::uint32_t> nonce;   // [8] UInt32
    std::vector<std::int32_t> etypes;     // [10] SEQUENCE OF Int32
};

struct KdcRequest {
    std::int32_t pvno = 5;                // [0]
    std::int32_t msg_type = 0;            // [1] 10 = AS-REQ, 12 = TGS-REQ
    std::vector<PaData> padata;           // [2]
    KdcReqBody req_body;                  // [3]
    Bytes raw_message;                    // original outer message bytes
    std::uint32_t application_tag = 0;   // 10 or 12 when APPLICATION wrapped
};

struct FastArmor {
    std::int32_t armor_type = 0;          // [0] Int32
    Bytes armor_value;                    // [1] OCTET STRING (armor ticket / AP-REQ)
    std::optional<EncryptionKey> armor_key;  // [2] OPTIONAL explicit armor subkey
    Bytes raw_der;
};

// PA-FX-FAST-REQUEST / KrbFastArmoredReq (RFC 6113 Section 5.4.1).
// The published wire form is the CHOICE `armored-data [0] KrbFastArmoredReq`;
// this struct is the inner armored sequence carrying the three fields. The
// parser also accepts the direct SEQUENCE encoding described by the task.
struct PafxFastRequest {
    std::optional<FastArmor> armor;       // [0] OPTIONAL
    Checksum req_checksum;                // [1]
    EncryptedData enc_fast_req;           // [2]
    Bytes raw_der;                        // the armored SEQUENCE TLV
    bool choice_wrapped = false;          // true if a [0] CHOICE wrapper was present
};

struct KrbFastReq {
    std::uint32_t fast_options = 0;      // [0] FastOptions (UInt32)
    std::vector<PaData> padata;           // [1]
    KdcReqBody req_body;                  // [2] inner (tunneled) body
    Bytes raw_der;
};

struct KrbFastFinished {
    Bytes timestamp;                       // [0] KerberosTime (GeneralizedTime)
    std::int32_t usec = 0;                // [1] Microseconds
    Bytes crealm;                         // [2] Realm
    PrincipalName cname;                  // [3]
    Checksum ticket_checksum;             // [4]
    Bytes raw_der;
};

struct KrbFastResponse {
    std::vector<PaData> padata;           // [0]
    std::optional<EncryptionKey> strengthen_key;  // [1] OPTIONAL
    std::optional<KrbFastFinished> finished;      // [2] OPTIONAL
    std::uint32_t nonce = 0;              // [3] "Nonce from the client request"
    Bytes raw_der;
};

// PA-FX-FAST-REPLY CHOICE: [0] armor-data | [1] enc-fast-rep.
struct PafxFastReply {
    std::optional<FastArmor> armor_data;  // [0]
    std::optional<EncryptedData> enc_fast_rep;  // [1]
    Bytes raw_der;
};

// ---- Parsing (strict; throws DerError on any canonicalization violation) ----

PrincipalName parsePrincipalName(ByteSpan tlv_bytes);
Checksum parseChecksum(ByteSpan tlv_bytes);
EncryptionKey parseEncryptionKey(ByteSpan tlv_bytes);
EncryptedData parseEncryptedData(ByteSpan tlv_bytes);
PaData parsePaData(ByteSpan tlv_bytes);
KdcReqBody parseKdcReqBody(ByteSpan body_tlv_bytes);
KdcRequest parseKdcRequest(ByteSpan message_bytes);
FastArmor parseFastArmor(ByteSpan tlv_bytes);
PafxFastRequest parsePafxFastRequest(ByteSpan pa_value_bytes);
KrbFastReq parseKrbFastReq(ByteSpan tlv_bytes);
KrbFastFinished parseKrbFastFinished(ByteSpan tlv_bytes);
KrbFastResponse parseKrbFastResponse(ByteSpan tlv_bytes);
PafxFastReply parsePafxFastReply(ByteSpan pa_value_bytes);

// Find the PA-DATA entry of the given type in a parsed KDC request/reply.
const PaData* findPaData(const std::vector<PaData>& padata, std::int32_t pa_type);

// Extract the PA-FX-FAST (136) pa-value from a raw outer KDC-REQ / KDC-REP
// message and parse it as a PA-FX-FAST-REQUEST / PA-FX-FAST-REPLY.
PafxFastRequest extractFastRequestFromKdcReq(ByteSpan kdc_req_message);
PafxFastReply extractFastReplyFromKdcRep(ByteSpan kdc_rep_message);

// Extract the raw Ticket TLV (APPLICATION 1) from a KDC-REP message.
Bytes extractTicketDerFromKdcRep(ByteSpan kdc_rep_message);

// Parse a Kerberos GeneralizedTime ("YYYYMMDDHHMMSSZ") to Unix epoch seconds.
// Returns nullopt when the value is not a well-formed UTC KerberosTime.
std::optional<std::int64_t> parseKerberosTime(ByteSpan generalized_time);

// ---- Encoding helpers used by hosts/tests to build canonical fixtures -------

Bytes encodePrincipalName(std::int32_t name_type, const std::vector<Bytes>& name_strings);
Bytes encodeChecksum(std::int32_t cksumtype, ByteSpan checksum);
Bytes encodeEncryptionKey(std::int32_t etype, ByteSpan key);
Bytes encodeEncryptedData(std::int32_t etype, ByteSpan cipher,
                         std::optional<std::int32_t> kvno = std::nullopt);
Bytes encodePaData(std::int32_t pa_type, ByteSpan pa_value);
Bytes encodeKdcReqBody(const KdcReqBody& body);
Bytes encodeKdcRequest(const KdcRequest& request);
Bytes encodeFastArmor(const FastArmor& armor);
Bytes encodePafxFastRequest(const PafxFastRequest& request, bool choice_wrap = true);
Bytes encodeKrbFastReq(const KrbFastReq& req);
Bytes encodeKrbFastFinished(const KrbFastFinished& finished);
Bytes encodeKrbFastResponse(const KrbFastResponse& response);
Bytes encodePafxFastReplyEncRep(const EncryptedData& enc_rep);
Bytes encodeTicket(std::int32_t tkt_vno, ByteSpan realm,
                   const PrincipalName& sname, const EncryptedData& enc_part);

}  // namespace krb_fast
