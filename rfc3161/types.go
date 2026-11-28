package rfc3161

import (
	"encoding/asn1"
	"errors"
)

// Sentinel errors. Callers can use errors.Is to classify a failure.
var (
	ErrInvalidDER            = errors.New("rfc3161: strict DER validation failed")
	ErrPKIStatus             = errors.New("rfc3161: PKIStatusInfo does not grant the request")
	ErrMissingToken          = errors.New("rfc3161: TimeStampResp carries no timeStampToken")
	ErrContentType           = errors.New("rfc3161: unexpected CMS content type")
	ErrNoSigner              = errors.New("rfc3161: SignedData must contain exactly one SignerInfo")
	ErrSignerNotFound        = errors.New("rfc3161: SignerInfo does not match any embedded TSA certificate")
	ErrInvalidTSACertificate = errors.New("rfc3161: TSA certificate failed the RFC 3161 hard gate")
	ErrDigestAlgorithm       = errors.New("rfc3161: disallowed or malformed digest algorithm")
	ErrSignatureAlgorithm    = errors.New("rfc3161: disallowed or malformed signature algorithm")
	ErrSignedAttrs           = errors.New("rfc3161: signedAttrs missing or malformed")
	ErrMessageDigest         = errors.New("rfc3161: signedAttrs messageDigest does not bind TSTInfo")
	ErrESSCertID             = errors.New("rfc3161: signingCertificate(V2) does not bind the TSA certificate")
	ErrSignature             = errors.New("rfc3161: TSA signature over signedAttrs is invalid")
	ErrTSTInfo               = errors.New("rfc3161: malformed TSTInfo")
	ErrPolicy                = errors.New("rfc3161: TSTInfo policy is not in the allowlist")
	ErrMessageImprint        = errors.New("rfc3161: messageImprint mismatch or disallowed digest")
	ErrNonce                 = errors.New("rfc3161: nonce binding failed")
	ErrGenTime               = errors.New("rfc3161: genTime malformed or outside TSA certificate validity")
	ErrAccuracy              = errors.New("rfc3161: accuracy field out of range or policy limit")
	ErrSerialNumber          = errors.New("rfc3161: TSTInfo serialNumber must be a positive integer")
)

// Well-known object identifiers (RFC 3161, RFC 5652, RFC 2634, RFC 5035,
// RFC 8017 and the PKCS/SHA algorithm registries).
var (
	oidSignedData = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 7, 2}
	oidTSTInfo    = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 16, 1, 4}

	oidAttrContentType         = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 3}
	oidAttrMessageDigest       = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 4}
	oidAttrSigningCertificate  = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 16, 2, 12}
	oidAttrSigningCertificate2 = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 16, 2, 47}

	oidEKUTimeStamping = asn1.ObjectIdentifier{1, 3, 6, 1, 5, 5, 7, 3, 8}
	oidEKUServerAuth   = asn1.ObjectIdentifier{1, 3, 6, 1, 5, 5, 7, 3, 1}
	oidEKUCodeSigning  = asn1.ObjectIdentifier{1, 3, 6, 1, 5, 5, 7, 3, 3}

	oidDigestMD5    = asn1.ObjectIdentifier{1, 2, 840, 113549, 2, 5}
	oidDigestSHA1   = asn1.ObjectIdentifier{1, 3, 14, 3, 2, 26}
	oidDigestSHA256 = asn1.ObjectIdentifier{2, 16, 840, 1, 101, 3, 4, 2, 1}
	oidDigestSHA384 = asn1.ObjectIdentifier{2, 16, 840, 1, 101, 3, 4, 2, 2}
	oidDigestSHA512 = asn1.ObjectIdentifier{2, 16, 840, 1, 101, 3, 4, 2, 3}

	oidSigRSA256   = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 1, 11}
	oidSigRSA384   = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 1, 12}
	oidSigRSA512   = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 1, 13}
	oidSigECDSA256 = asn1.ObjectIdentifier{1, 2, 840, 10045, 4, 3, 2}
	oidSigECDSA384 = asn1.ObjectIdentifier{1, 2, 840, 10045, 4, 3, 3}
	oidSigECDSA512 = asn1.ObjectIdentifier{1, 2, 840, 10045, 4, 3, 4}
)

// algorithmIdentifier mirrors AlgorithmIdentifier (RFC 5280).
type algorithmIdentifier struct {
	Algorithm  asn1.ObjectIdentifier
	Parameters asn1.RawValue `asn1:"optional"`
}

//	TimeStampResp ::= SEQUENCE {
//	  status          PKIStatusInfo,
//	  timeStampToken  ContentInfo OPTIONAL }
type timeStampResp struct {
	Status         pkiStatusInfo
	TimeStampToken contentInfo `asn1:"optional"`
}

//	PKIStatusInfo ::= SEQUENCE {
//	  status        PKIStatus,
//	  statusString  PKIFreeText     OPTIONAL,
//	  failInfo      PKIFailureInfo  OPTIONAL }
type pkiStatusInfo struct {
	Status       int
	StatusString []string       `asn1:"optional,tag:0"`
	FailInfo     asn1.BitString `asn1:"optional"`
}

//	ContentInfo ::= SEQUENCE {
//	  contentType  ContentType,
//	  content [0]  EXPLICIT ANY DEFINED BY contentType }
type contentInfo struct {
	ContentType asn1.ObjectIdentifier
	Content     asn1.RawValue `asn1:"explicit,tag:0"`
}

//	SignedData ::= SEQUENCE {
//	  version CMSVersion,
//	  digestAlgorithms  SET OF AlgorithmIdentifier,
//	  encapContentInfo  EncapsulatedContentInfo,
//	  certificates [0]  IMPLICIT SET OF Certificate OPTIONAL,
//	  crls [1]          IMPLICIT SET OF ... OPTIONAL,
//	  signerInfos       SET OF SignerInfo }
type signedData struct {
	Version          int
	DigestAlgorithms []algorithmIdentifier `asn1:"set"`
	EncapContentInfo encapsulatedContentInfo
	Certificates     [][]byte        `asn1:"optional,tag:0"`
	CRLs             []asn1.RawValue `asn1:"optional,tag:1"`
	SignerInfos      []signerInfo    `asn1:"set"`
}

//	EncapsulatedContentInfo ::= SEQUENCE {
//	  eContentType  ContentType,
//	  eContent [0]  EXPLICIT OCTET STRING OPTIONAL }
type encapsulatedContentInfo struct {
	EContentType asn1.ObjectIdentifier
	EContent     []byte `asn1:"explicit,tag:0,optional"`
}

//	SignerInfo ::= SEQUENCE {
//	  version CMSVersion,
//	  sid       SignerIdentifier,
//	  digestAlgorithm      DigestAlgorithmIdentifier,
//	  signedAttrs [0]      IMPLICIT SignedAttributes OPTIONAL,
//	  signatureAlgorithm   SignatureAlgorithmIdentifier,
//	  signature           SignatureValue,
//	  unsignedAttrs [1]   IMPLICIT UnsignedAttributes OPTIONAL }
type signerInfo struct {
	Version            int
	SID                asn1.RawValue
	DigestAlgorithm    algorithmIdentifier
	SignedAttrs        asn1.RawValue `asn1:"optional,tag:0"`
	SignatureAlgorithm algorithmIdentifier
	Signature          []byte
	UnsignedAttrs      []asn1.RawValue `asn1:"optional,tag:1"`
}

// Attribute ::= SEQUENCE { attrType OBJECT IDENTIFIER, attrValues SET OF ANY }
type attribute struct {
	Type   asn1.ObjectIdentifier
	Values asn1.RawValue
}

//	TSTInfo ::= SEQUENCE {
//	  version        INTEGER { v1(1) },
//	  policy         TSAPolicyId,
//	  messageImprint MessageImprint,
//	  serialNumber   INTEGER,
//	  genTime        GeneralizedTime,
//	  accuracy       Accuracy                OPTIONAL,
//	  ordering       BOOLEAN DEFAULT FALSE,
//	  nonce          INTEGER                  OPTIONAL,
//	  tsa            [0] GeneralName          OPTIONAL,
//	  extensions     [1] IMPLICIT Extensions  OPTIONAL }
type tstInfo struct {
	Version        int
	Policy         asn1.ObjectIdentifier
	MessageImprint messageImprint
	SerialNumber   int
	GenTime        asn1.RawValue
	Accuracy       accuracy        `asn1:"optional"`
	Ordering       bool            `asn1:"optional"`
	Nonce          asn1.RawValue   `asn1:"optional"`
	TSA            asn1.RawValue   `asn1:"optional,tag:0"`
	Extensions     []asn1.RawValue `asn1:"optional,tag:1"`
}

// MessageImprint ::= SEQUENCE { hashAlgorithm AlgorithmIdentifier, hashedMessage OCTET STRING }
type messageImprint struct {
	HashAlgorithm algorithmIdentifier
	HashedMessage []byte
}

// Accuracy ::= SEQUENCE { seconds INTEGER [0] OPTIONAL, millis [1] INTEGER (1..999), micros [2] INTEGER (1..999) }
type accuracy struct {
	Seconds optionalInt `asn1:"optional,tag:0"`
	Millis  optionalInt `asn1:"optional,tag:1"`
	Micros  optionalInt `asn1:"optional,tag:2"`
}

// optionalInt is an INTEGER field whose presence is observable.
type optionalInt struct {
	Present bool
	Value   int
}

// MarshalASN1 emits nothing when the field is absent so that the enclosing
// `optional` tag can skip it; otherwise a standard INTEGER is produced.
func (o optionalInt) MarshalASN1() (asn1.RawValue, error) {
	if !o.Present {
		return asn1.RawValue{}, nil
	}
	b, err := asn1.Marshal(o.Value)
	if err != nil {
		return asn1.RawValue{}, err
	}
	var rv asn1.RawValue
	if _, err := asn1.Unmarshal(b, &rv); err != nil {
		return asn1.RawValue{}, err
	}
	return rv, nil
}

// UnmarshalASN1 records the presence and decodes the INTEGER value.
func (o *optionalInt) UnmarshalASN1(rv asn1.RawValue) error {
	var v int
	if _, err := asn1.Unmarshal(rv.FullBytes, &v); err != nil {
		return err
	}
	o.Present = true
	o.Value = v
	return nil
}

//	ESSCertIDv2 ::= SEQUENCE {
//	  hashAlgorithm AlgorithmIdentifier DEFAULT id-sha256,
//	  certHash      OCTET STRING,
//	  issuerSerial  IssuerSerial OPTIONAL }
type essCertIDv2 struct {
	HashAlgorithm algorithmIdentifier `asn1:"optional"`
	CertHash      []byte
	IssuerSerial  asn1.RawValue `asn1:"optional"`
}

// ESSCertID ::= SEQUENCE { certHash OCTET STRING, issuerSerial IssuerSerial OPTIONAL }
type essCertID struct {
	CertHash     []byte
	IssuerSerial asn1.RawValue `asn1:"optional"`
}
