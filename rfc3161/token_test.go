package rfc3161

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/x509"
	"encoding/asn1"
	"math/big"
	"time"
)

// tokenConfig controls every mutable piece of the generated token so the
// negative tests can break exactly one binding at a time.
type tokenConfig struct {
	pki                *testPKI
	data               []byte
	nonce              *big.Int
	genTime            time.Time
	imprintHash        crypto.Hash
	digestAlgHash      crypto.Hash
	sigHash            crypto.Hash // defaults to digestAlgHash
	includeSigningCert bool
	includeSignedAttrs bool
	hashedMessage      []byte // override; nil means compute from data
	hashAlgOID         asn1.ObjectIdentifier
	hashAlgParams      asn1.RawValue
	status             int
	outerContentType   asn1.ObjectIdentifier
	eContentType       asn1.ObjectIdentifier
	customCertDER      [][]byte // override certificate bag
	essCertHash        []byte   // override ESS cert hash
	policy             asn1.ObjectIdentifier
	serial             int
	accuracy           *accuracy
	sigOID             asn1.ObjectIdentifier
}

func defaultTokenConfig(pki *testPKI, data []byte, nonce *big.Int) tokenConfig {
	return tokenConfig{
		pki:                pki,
		data:               data,
		nonce:              nonce,
		genTime:            time.Now().UTC().Truncate(time.Second),
		imprintHash:        crypto.SHA256,
		digestAlgHash:      crypto.SHA256,
		sigHash:            crypto.SHA256,
		includeSigningCert: true,
		includeSignedAttrs: true,
		status:             0,
		outerContentType:   oidSignedData,
		eContentType:       oidTSTInfo,
		policy:             testOID(testPolicy),
		serial:             42,
		sigOID:             oidSigECDSA256,
	}
}

var hashOIDs = map[crypto.Hash]asn1.ObjectIdentifier{
	crypto.SHA256: oidDigestSHA256,
	crypto.SHA384: oidDigestSHA384,
	crypto.SHA512: oidDigestSHA512,
}

func digestData(h crypto.Hash, data []byte) []byte {
	hasher := h.New()
	hasher.Write(data)
	return hasher.Sum(nil)
}

// buildToken emits a full ASN.1 DER TimeStampResp according to cfg.
func buildToken(cfg tokenConfig) []byte {
	hashAlgOID := cfg.hashAlgOID
	if len(hashAlgOID) == 0 {
		hashAlgOID = hashOIDs[cfg.imprintHash]
	}
	hashedMsg := cfg.hashedMessage
	if hashedMsg == nil {
		hashedMsg = digestData(cfg.imprintHash, cfg.data)
	}

	nonceRV := asn1.RawValue{}
	if cfg.nonce != nil {
		nonceDER, err := asn1.Marshal(cfg.nonce)
		mustOK(err)
		_, err = asn1.Unmarshal(nonceDER, &nonceRV)
		mustOK(err)
	}

	tst := tstInfo{
		Version: 1,
		Policy:  cfg.policy,
		MessageImprint: messageImprint{
			HashAlgorithm: algorithmIdentifier{Algorithm: hashAlgOID, Parameters: cfg.hashAlgParams},
			HashedMessage: hashedMsg,
		},
		SerialNumber: cfg.serial,
		GenTime:      generalizedTime(cfg.genTime),
		Nonce:        nonceRV,
	}
	if cfg.accuracy != nil {
		tst.Accuracy = *cfg.accuracy
	}
	tstDER, err := asn1.Marshal(tst)
	mustOK(err)

	digestAlg := algorithmIdentifier{Algorithm: hashOIDs[cfg.digestAlgHash]}
	sigAlg := algorithmIdentifier{Algorithm: cfg.sigOID}
	sigHash := cfg.sigHash
	if sigHash == 0 {
		sigHash = cfg.digestAlgHash
	}

	signerCert := cfg.pki.leafCert
	certBag := [][]byte{signerCert.Raw, cfg.pki.intCert.Raw}
	if cfg.customCertDER != nil {
		certBag = cfg.customCertDER
	}

	var signedAttrsRaw asn1.RawValue
	if cfg.includeSignedAttrs {
		attrs := []attribute{
			marshalAttribute(oidAttrContentType, cfg.eContentType),
			marshalAttribute(oidAttrMessageDigest, digestData(cfg.digestAlgHash, tstDER)),
		}
		if cfg.includeSigningCert {
			certHash := digestData(cfg.digestAlgHash, signerCert.Raw)
			if cfg.essCertHash != nil {
				certHash = cfg.essCertHash
			}
			essID := essCertIDv2{
				HashAlgorithm: algorithmIdentifier{Algorithm: hashOIDs[cfg.digestAlgHash]},
				CertHash:      certHash,
			}
			attrs = append(attrs, marshalAttribute(oidAttrSigningCertificate2, []essCertIDv2{essID}))
		}
		attrsDER, err := asn1.Marshal(attrs)
		mustOK(err)
		attrsDER[0] = 0xA0 // universal SET -> IMPLICIT [0] constructed
		signedAttrsRaw = rawValueFromFull(attrsDER)

		signedForSig := make([]byte, len(attrsDER))
		copy(signedForSig, attrsDER)
		signedForSig[0] = 0x31
		sig, err := ecdsa.SignASN1(rand.Reader, cfg.pki.leafKey, digestData(sigHash, signedForSig))
		mustOK(err)
		signer := signerInfo{
			Version:            1,
			SID:                issuerAndSerial(signerCert),
			DigestAlgorithm:    digestAlg,
			SignedAttrs:        signedAttrsRaw,
			SignatureAlgorithm: sigAlg,
			Signature:          sig,
		}
		return finishToken(cfg, tstDER, certBag, digestAlg, []signerInfo{signer})
	}

	sig, err := ecdsa.SignASN1(rand.Reader, cfg.pki.leafKey, digestData(sigHash, tstDER))
	mustOK(err)
	signer := signerInfo{
		Version:            1,
		SID:                issuerAndSerial(signerCert),
		DigestAlgorithm:    digestAlg,
		SignatureAlgorithm: sigAlg,
		Signature:          sig,
	}
	return finishToken(cfg, tstDER, certBag, digestAlg, []signerInfo{signer})
}

func finishToken(cfg tokenConfig, tstDER []byte, certBag [][]byte, digestAlg algorithmIdentifier, signers []signerInfo) []byte {
	sd := signedData{
		Version:          3,
		DigestAlgorithms: []algorithmIdentifier{digestAlg},
		EncapContentInfo: encapsulatedContentInfo{
			EContentType: cfg.eContentType,
			EContent:     tstDER,
		},
		Certificates: certBag,
		SignerInfos:  signers,
	}
	sdDER, err := asn1.Marshal(sd)
	mustOK(err)

	outer := contentInfo{
		ContentType: cfg.outerContentType,
		Content:     rawValueFromFull(wrapExplicit0(sdDER)),
	}
	resp := timeStampResp{
		Status:         pkiStatusInfo{Status: cfg.status},
		TimeStampToken: outer,
	}
	out, err := asn1.Marshal(resp)
	mustOK(err)
	return out
}

func generalizedTime(t time.Time) asn1.RawValue {
	s := t.UTC().Format("20060102150405") + "Z"
	return generalizedTimeFromBytes([]byte(s))
}

func generalizedTimeFromBytes(content []byte) asn1.RawValue {
	der, err := asn1.Marshal(asn1.RawValue{
		Class: asn1.ClassUniversal, Tag: asn1.TagGeneralizedTime, Bytes: content,
	})
	mustOK(err)
	return rawValueFromFull(der)
}

func marshalAttribute(oid asn1.ObjectIdentifier, value any) attribute {
	vDER, err := asn1.Marshal(value)
	mustOK(err)
	return attribute{Type: oid, Values: rawValueFromFull(wrapSet(vDER))}
}

// wrapSet wraps an already-encoded value in a SET (SET OF one element).
func wrapSet(valueDER []byte) []byte {
	out := []byte{0x31}
	out = append(out, lengthBytes(len(valueDER))...)
	return append(out, valueDER...)
}

// wrapExplicit0 wraps content as a constructed context-specific [0] element.
func wrapExplicit0(content []byte) []byte {
	out := []byte{0xA0}
	out = append(out, lengthBytes(len(content))...)
	return append(out, content...)
}

func lengthBytes(n int) []byte {
	if n < 0x80 {
		return []byte{byte(n)}
	}
	if n < 0x100 {
		return []byte{0x81, byte(n)}
	}
	return []byte{0x82, byte(n >> 8), byte(n)}
}

func rawValueFromFull(full []byte) asn1.RawValue {
	var rv asn1.RawValue
	_, err := asn1.Unmarshal(full, &rv)
	mustOK(err)
	return rv
}

func issuerAndSerial(cert *x509.Certificate) asn1.RawValue {
	ias := struct {
		Issuer       asn1.RawValue
		SerialNumber *big.Int
	}{
		Issuer:       rawValueFromFull(cert.RawIssuer),
		SerialNumber: cert.SerialNumber,
	}
	der, err := asn1.Marshal(ias)
	mustOK(err)
	return rawValueFromFull(der)
}

// inflateTopLevelLength rewrites the top-level length into an equivalent
// non-minimal long-form encoding (BER smuggling attempt).
func inflateTopLevelLength(der []byte) []byte {
	if der[0] != 0x30 {
		panic("expected top-level SEQUENCE")
	}
	var n, header int
	switch {
	case der[1] < 0x80:
		n, header = int(der[1]), 2
	case der[1] == 0x81:
		n, header = int(der[2]), 3
	case der[1] == 0x82:
		n, header = int(der[2])<<8|int(der[3]), 4
	default:
		panic("unexpected top-level length form")
	}
	// Prepend a zero octet to the long-form length: same value, non-minimal.
	b := make([]byte, 0, 5+n)
	b = append(b, 0x30)
	switch {
	case n < 0x100:
		b = append(b, 0x82, 0x00, byte(n))
	case n < 0x10000:
		b = append(b, 0x83, 0x00, byte(n>>8), byte(n))
	default:
		b = append(b, 0x84, 0x00, byte(n>>16), byte(n>>8), byte(n))
	}
	return append(b, der[header:]...)
}
