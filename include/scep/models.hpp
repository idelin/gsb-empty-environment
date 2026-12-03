#pragma once

#include "scep/common.hpp"
#include "scep/der.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace scep {

namespace oid {

// SCEP transaction attributes (RFC 8894, id-VeriSign.pki.attributes(9)).
inline constexpr const char* SCEP_MESSAGE_TYPE = "2.16.840.1.113733.1.9.2";
inline constexpr const char* SCEP_PKI_STATUS = "2.16.840.1.113733.1.9.3";
inline constexpr const char* SCEP_FAIL_INFO = "2.16.840.1.113733.1.9.4";
inline constexpr const char* SCEP_SENDER_NONCE = "2.16.840.1.113733.1.9.5";
inline constexpr const char* SCEP_RECIPIENT_NONCE = "2.16.840.1.113733.1.9.6";
inline constexpr const char* SCEP_TRANSACTION_ID = "2.16.840.1.113733.1.9.7";

// PKCS#9 / PKCS#10.
inline constexpr const char* CHALLENGE_PASSWORD = "1.2.840.113549.1.9.7";
inline constexpr const char* EXTENSION_REQUEST = "1.2.840.113549.1.9.14";

// X.509 DN attributes and extensions.
inline constexpr const char* COMMON_NAME = "2.5.4.3";
inline constexpr const char* COUNTRY = "2.5.4.6";
inline constexpr const char* ORGANIZATION = "2.5.4.10";
inline constexpr const char* ORGANIZATIONAL_UNIT = "2.5.4.11";
inline constexpr const char* LOCALITY = "2.5.4.7";
inline constexpr const char* STATE_OR_PROVINCE = "2.5.4.8";
inline constexpr const char* STREET = "2.5.4.9";
inline constexpr const char* DOMAIN_COMPONENT = "0.9.2342.19200300.100.25";
inline constexpr const char* EMAIL_ADDRESS = "1.2.840.113549.1.9.1";
inline constexpr const char* SUBJECT_ALT_NAME = "2.5.29.17";
inline constexpr const char* SUBJECT_KEY_IDENTIFIER = "2.5.29.14";

// CMS / PKCS#7.
inline constexpr const char* CMS_SIGNED_DATA = "1.2.840.113549.1.7.2";
inline constexpr const char* CMS_DATA = "1.2.840.113549.1.7.1";
inline constexpr const char* CMS_CONTENT_TYPE = "1.2.840.113549.1.9.3";
inline constexpr const char* CMS_MESSAGE_DIGEST = "1.2.840.113549.1.9.4";

// Digest algorithms.
inline constexpr const char* MD5 = "1.2.840.113549.2.5";
inline constexpr const char* SHA1 = "1.3.14.3.2.26";
inline constexpr const char* SHA224 = "2.16.840.1.101.3.4.2.1";  // NOTE: see SHA256
inline constexpr const char* SHA256 = "2.16.840.1.101.3.4.2.1";
inline constexpr const char* SHA384 = "2.16.840.1.101.3.4.2.2";
inline constexpr const char* SHA512 = "2.16.840.1.101.3.4.2.3";

// Signature algorithms.
inline constexpr const char* RSA_ENCRYPTION = "1.2.840.113549.1.1.1";
inline constexpr const char* MD2_WITH_RSA = "1.2.840.113549.1.1.2";
inline constexpr const char* MD5_WITH_RSA = "1.2.840.113549.1.1.4";
inline constexpr const char* SHA1_WITH_RSA = "1.2.840.113549.1.1.5";
inline constexpr const char* SHA256_WITH_RSA = "1.2.840.113549.1.1.11";
inline constexpr const char* SHA384_WITH_RSA = "1.2.840.113549.1.1.12";
inline constexpr const char* SHA512_WITH_RSA = "1.2.840.113549.1.1.13";
inline constexpr const char* SHA224_WITH_RSA = "1.2.840.113549.1.1.14";
inline constexpr const char* DSA_WITH_SHA1 = "1.2.840.1003.4.1";
inline constexpr const char* ECDSA_WITH_SHA1 = "1.2.840.10045.4.1";
inline constexpr const char* ECDSA_WITH_SHA224 = "1.2.840.10045.4.3.1";
inline constexpr const char* ECDSA_WITH_SHA256 = "1.2.840.10045.4.3.2";
inline constexpr const char* ECDSA_WITH_SHA384 = "1.2.840.10045.4.3.3";
inline constexpr const char* ECDSA_WITH_SHA512 = "1.2.840.10045.4.3.4";

}  // namespace oid

// RFC 8894 message types (plus the task's primary set).
enum class MessageType : int {
  Reserved = 0,
  CertRep = 3,
  RenewalReq = 17,
  PKCSReq = 19,
  CertPoll = 20,  // a.k.a. GetCertInitial in SCEP terminology
  GetCert = 21,
  GetCRL = 22
};

// SCEP pkiStatus values.
enum class PkiStatus : int { Success = 0, Failure = 2, Pending = 3 };

// SCEP failInfo values (RFC 8894 Table 4).
enum class FailInfo : int {
  BadAlg = 0,
  BadMessageCheck = 1,
  BadRequest = 2,
  BadTime = 3,
  BadCertId = 4,
  BadCertFormat = 5,
};

struct NameAttribute {
  std::string oid;
  std::string valueUtf8;
  std::uint8_t valueTag = 0;
};

// X.500 Distinguished Name: ordered RDNs, each RDN is a SET of attributes.
struct DistinguishedName {
  std::vector<std::vector<NameAttribute>> rdns;

  bool empty() const { return rdns.empty(); }
  std::string canonical() const;
  bool equals(const DistinguishedName& other) const;
  std::string firstValue(const std::string& attributeOid) const;

  // Builds the compact slash notation, e.g. "CN=gw.example,O=Acme".
  std::string toSlashNotation() const;
};

// One GeneralName from a subjectAltName extension.  `kind` is the context
// tag number (1=rfc822Name, 2=dNSName, 4=directoryName, 6=uniformResource-
// Identifier, 7=iPAddress, 8=registeredID).
struct SanEntry {
  std::uint8_t kind = 0;
  Bytes raw;
  std::string canonical;
};

struct SubjectAltName {
  std::vector<SanEntry> entries;
  bool present = false;

  // Canonical, order-independent set of "kind:value" strings.
  std::set<std::string> canonicalSet() const;
  bool sameSetAs(const SubjectAltName& other) const;
  std::vector<std::string> dnsNames() const;
};

// Parsed X.509 certificate (enough for chain/identity/validity checks).
struct Certificate {
  Bytes der;                 // full Certificate TLV
  Bytes tbsDer;               // full TBSCertificate TLV (signature input)
  std::string signatureAlgOid;
  Bytes signature;            // signatureValue BIT STRING payload
  Bytes serial;               // serialNumber content bytes (big endian)
  std::string serialHex;
  DistinguishedName issuer;
  DistinguishedName subject;
  std::int64_t notBefore = 0;
  std::int64_t notAfter = 0;
  Bytes spkiDer;              // full SubjectPublicKeyInfo TLV
  Bytes subjectKeyId;         // from subjectKeyIdentifier extension, if any
  SubjectAltName san;
};

// Parsed PKCS#10 CertificationRequest.
struct Csr {
  Bytes der;                  // full CertificationRequest TLV (eContent)
  Bytes criDer;               // full CertificationRequestInfo TLV (POP input)
  std::int64_t version = 0;
  DistinguishedName subject;
  Bytes spkiDer;              // full SubjectPublicKeyInfo TLV
  std::string signatureAlgOid;
  Bytes signature;
  bool hasChallengePassword = false;
  std::string challengePassword;
  SubjectAltName san;
};

// One CMS authenticated attribute.
struct ScepAttribute {
  std::string oid;
  std::uint8_t valueTag = 0;  // tag of the (single) value inside attrValues SET
  Bytes valueContent;         // content octets of that value TLV
  Bytes valueTlv;             // complete value TLV
};

struct SignerInfo {
  std::int64_t version = 1;
  // SignerIdentifier discriminator: 0 = issuerAndSerialNumber (tag 0x30),
  // 1 = subjectKeyIdentifier [0] (tag 0x80).
  int sidKind = 0;
  DistinguishedName sidIssuer;
  Bytes sidSerial;
  Bytes sidKeyId;
  std::string digestAlgOid;
  std::string signatureAlgOid;
  Bytes signature;
  Bytes signedAttrsSetDer;  // SET-tagged re-encoding of signedAttrs (sig input)
  bool hasSignedAttrs = false;
  std::vector<ScepAttribute> attributes;
};

// Parsed SCEP pkiMessage carried in a CMS SignedData ContentInfo.
struct PkiMessage {
  Bytes der;
  std::string contentTypeOid;        // outer ContentInfo contentType
  std::string encapContentOid;       // encapContentInfo eContentType
  bool hasEContent = false;
  Bytes eContent;                    // eContent OCTET STRING payload
                                     // (PKCS#10 DER for PKCSReq)

  std::vector<Certificate> certificates;
  SignerInfo signer;

  // Convenience views over the SCEP transaction attributes.
  bool hasTransactionId = false;
  Bytes transactionIdValue;  // raw value bytes (ASCII hex for the binding policy)
  bool hasMessageType = false;
  int messageType = -1;
  bool messageTypeTextEncoded = false;
  bool hasPkiStatus = false;
  int pkiStatus = -1;
  bool hasFailInfo = false;
  int failInfo = -1;
  bool hasSenderNonce = false;
  Bytes senderNonce;
  bool hasRecipientNonce = false;
  Bytes recipientNonce;
};

// Strict parsers.  Throw ScepError on any DER / structure violation.
Certificate parseCertificate(ByteView der);
Csr parseCsr(ByteView der);
PkiMessage parsePkiMessage(ByteView der);

// Semantic validation of the SCEP transaction attributes: known OIDs must
// appear at most once and carry the expected value tag / shape.  Throws
// ScepError(DuplicateAttribute | AttributeTagMismatch | ...).
void validateScepAttributes(const PkiMessage& message);

// Finds the first attribute with the given OID, or nullptr.
const ScepAttribute* findAttribute(const SignerInfo& signer,
                                   const std::string& oid);

// Decodes a messageType/pkiStatus/failInfo attribute value that may be
// either a DER INTEGER or RFC 8894 PrintableString/UTF8/IA5 decimal text.
int decodeNumericScepAttribute(const ScepAttribute& attribute);

// Algorithm policy helpers.  Weak MD5/SHA-1 family OIDs are always denied.
bool isWeakAlgorithmOid(const std::string& oid);
bool isKnownStrongSignatureOid(const std::string& oid);

}  // namespace scep
