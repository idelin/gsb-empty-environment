package ctverify

import (
	"crypto/sha256"
	"crypto/x509/pkix"
	"encoding/asn1"
)

// tbsCertificate is a subset of the ASN.1 TBSCertificate structure sufficient
// to locate and remove the CT poison extension while re-encoding every other
// field verbatim.
type tbsCertificate struct {
	Raw             asn1.RawContent
	Version         int `asn1:"optional,explicit,default:0"`
	SerialNumber    asn1.RawValue
	Signature       asn1.RawValue
	Issuer          asn1.RawValue
	Validity        asn1.RawValue
	Subject         asn1.RawValue
	PublicKey       asn1.RawValue
	UniqueID        asn1.BitString   `asn1:"optional,tag:1"`
	SubjectUniqueID asn1.BitString   `asn1:"optional,tag:2"`
	Extensions      []pkix.Extension `asn1:"optional,explicit,tag:3"`
}

// RemovePoisonExtension strips the critical CT poison extension
// (1.3.6.1.4.1.11129.2.4.3) from a DER-encoded TBSCertificate and returns the
// re-encoded TBS bytes used inside a precert_entry MerkleTreeLeaf. If no poison
// extension is present the input is returned unchanged.
func RemovePoisonExtension(tbsDER []byte) ([]byte, error) {
	var tbs tbsCertificate
	rest, err := asn1.Unmarshal(tbsDER, &tbs)
	if err != nil {
		return nil, err
	}
	if len(rest) != 0 {
		return nil, ErrMalformed
	}

	kept := tbs.Extensions[:0]
	removed := false
	for _, ext := range tbs.Extensions {
		if ext.Id.Equal(poisonExtensionOID) {
			removed = true
			continue
		}
		kept = append(kept, ext)
	}
	if !removed {
		return tbsDER, nil
	}
	tbs.Extensions = kept
	tbs.Raw = nil
	return asn1.Marshal(tbs)
}

// IssuerKeyHashFromCert returns SHA-256 of the issuing CA's DER
// SubjectPublicKeyInfo, the issuer_key_hash bound into a PreCert structure.
func IssuerKeyHashFromCert(issuerSPKIDER []byte) [32]byte {
	return sha256.Sum256(issuerSPKIDER)
}
