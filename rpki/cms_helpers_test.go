package rpki

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"encoding/asn1"
	"math/big"
	"time"
)

// buildCMS produces a DER CMS SignedData object wrapping eContent with the
// given eContentType, signed by the EE key and embedding eeCert.
func buildCMS(eContentType asn1.ObjectIdentifier, eContent []byte, eeCert *x509.Certificate, eeKey crypto.Signer) []byte {
	encap := encapContentInfo{
		EContentType: eContentType,
		EContent: asn1.RawValue{
			Class: 2, Tag: 0,
			Bytes: eContent,
		},
	}

	var issuer asn1.RawValue
	if _, err := asn1.Unmarshal(eeCert.RawIssuer, &issuer); err != nil {
		panic(err)
	}
	serialDER, err := asn1.Marshal(eeCert.SerialNumber)
	if err != nil {
		panic(err)
	}
	var serial asn1.RawValue
	if _, err := asn1.Unmarshal(serialDER, &serial); err != nil {
		panic(err)
	}

	attrs := buildSignedAttrs(eContentType, eContent)
	attrSetBytes, err := asn1.Marshal(attrs)
	if err != nil {
		panic(err)
	}
	signedAttrsRaw := asn1.RawValue{
		Class: 2, Tag: 0, IsCompound: true,
		Bytes: attrSetBytes,
	}

	// Sign over the SET OF encoding: replace implicit [0] tag with SET tag.
	signedAttrsFull, err := asn1.Marshal(signedAttrsRaw)
	if err != nil {
		panic(err)
	}
	signatureInput := append([]byte(nil), signedAttrsFull...)
	signatureInput[0] = 0x31
	signature := signBytes(eeKey, signatureInput)

	si := signerInfo{
		Version: 1,
		SID: issuerAndSerialNumber{
			Issuer: issuer,
			Serial: serial,
		},
		DigestAlgorithm:    algorithmIdentifier{Algorithm: oidSHA256},
		SignedAttrs:        signedAttrsRaw,
		SignatureAlgorithm: signatureAlgorithm(eeCert.PublicKey),
		Signature:          asn1.BitString{Bytes: signature, BitLength: len(signature) * 8},
	}

	certSetContent, err := asn1.Marshal([][]byte{eeCert.Raw})
	if err != nil {
		panic(err)
	}
	sd := signedData{
		Version:          3,
		DigestAlgorithms: []algorithmIdentifier{{Algorithm: oidSHA256}},
		EncapContentInfo: encap,
		Certificates: asn1.RawValue{
			Class: 2, Tag: 0, IsCompound: true,
			Bytes: certSetContent,
		},
		SignerInfos: []signerInfo{si},
	}
	sdBytes, err := asn1.Marshal(sd)
	if err != nil {
		panic(err)
	}
	outer := contentInfo{
		ContentType: oidSignedData,
		Content: asn1.RawValue{
			Class: 2, Tag: 0, IsCompound: true,
			Bytes: sdBytes,
		},
	}
	der, err := asn1.Marshal(outer)
	if err != nil {
		panic(err)
	}
	return der
}

func signatureAlgorithm(pub crypto.PublicKey) algorithmIdentifier {
	switch pub.(type) {
	case *rsa.PublicKey:
		return algorithmIdentifier{Algorithm: oidSHA256WithRSA}
	case *ecdsa.PublicKey:
		return algorithmIdentifier{Algorithm: oidECDSAWithSHA256}
	default:
		panic("unsupported key type")
	}
}

func signBytes(key crypto.Signer, input []byte) []byte {
	sum := sha256.Sum256(input)
	sig, err := key.Sign(rand.Reader, sum[:], crypto.SHA256)
	if err != nil {
		panic(err)
	}
	return sig
}

func buildSignedAttrs(contentType asn1.ObjectIdentifier, eContent []byte) []attribute {
	ctDER, err := asn1.Marshal(contentType)
	if err != nil {
		panic(err)
	}
	var ctVal asn1.RawValue
	if _, err := asn1.Unmarshal(ctDER, &ctVal); err != nil {
		panic(err)
	}
	digest := sha256.Sum256(eContent)
	digestDER, err := asn1.Marshal(digest[:])
	if err != nil {
		panic(err)
	}
	var digestVal asn1.RawValue
	if _, err := asn1.Unmarshal(digestDER, &digestVal); err != nil {
		panic(err)
	}
	timeDER, err := asn1.Marshal(time.Now().UTC())
	if err != nil {
		panic(err)
	}
	var timeVal asn1.RawValue
	if _, err := asn1.Unmarshal(timeDER, &timeVal); err != nil {
		panic(err)
	}

	return []attribute{
		{Type: oidContentType, Value: setValue(ctVal.FullBytes)},
		{Type: oidMessageDigest, Value: setValue(digestVal.FullBytes)},
		{Type: oidSigningTime, Value: setValue(timeVal.FullBytes)},
	}
}

func setValue(inner []byte) asn1.RawValue {
	var element asn1.RawValue
	if _, err := asn1.Unmarshal(inner, &element); err != nil {
		panic(err)
	}
	return asn1.RawValue{Class: 0, Tag: tagSet, IsCompound: true, Bytes: element.FullBytes}
}

func buildManifestContent(number int64, thisUpdate, nextUpdate time.Time, entries []ManifestEntry) []byte {
	list := make([]ManifestFileAndHash, 0, len(entries))
	for _, e := range entries {
		ia5, err := asn1.MarshalWithParams(e.Name, "ia5")
		if err != nil {
			panic(err)
		}
		var nameRaw asn1.RawValue
		if _, err := asn1.Unmarshal(ia5, &nameRaw); err != nil {
			panic(err)
		}
		list = append(list, ManifestFileAndHash{
			File: nameRaw,
			Hash: asn1.BitString{Bytes: e.Hash, BitLength: len(e.Hash) * 8},
		})
	}
	mft := manifestASN1{
		Version:        0,
		ManifestNumber: big.NewInt(number),
		ThisUpdate:     thisUpdate,
		NextUpdate:     nextUpdate,
		FileHashAlg:    algorithmIdentifier{Algorithm: oidSHA256},
		FileList:       list,
	}
	der, err := asn1.Marshal(mft)
	if err != nil {
		panic(err)
	}
	return der
}

func buildROAContent(asid uint32, prefixes []ROAPrefix) []byte {
	families := make(map[uint16][]roaIPAddress)
	for _, p := range prefixes {
		entry := roaIPAddress{Address: prefixBitString(p.Prefix.Addr().AsSlice(), p.Prefix.Bits())}
		if p.HasMaxLength {
			intDER, err := asn1.Marshal(p.MaxLength)
			if err != nil {
				panic(err)
			}
			var intRaw asn1.RawValue
			if _, err := asn1.Unmarshal(intDER, &intRaw); err != nil {
				panic(err)
			}
			entry.MaxLength = asn1.RawValue{
				Class: 2, Tag: 0, IsCompound: false, Bytes: intRaw.Bytes,
			}
		}
		families[p.AFI] = append(families[p.AFI], entry)
	}
	var blocks []roaIPAddrFamily
	for _, afi := range []uint16{AFIIPv4, AFIIPv6} {
		list, ok := families[afi]
		if !ok {
			continue
		}
		blocks = append(blocks, roaIPAddrFamily{
			AddressFamily: []byte{0x00, byte(afi)},
			Addresses:     list,
		})
	}
	roa := routeOriginAttestation{
		Version:      0,
		ASID:         big.NewInt(int64(asid)),
		IPAddrBlocks: blocks,
	}
	der, err := asn1.Marshal(roa)
	if err != nil {
		panic(err)
	}
	return der
}
