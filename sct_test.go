package ct

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"fmt"
	"math/big"
	"testing"
	"time"
)

var customTestOID = asn1.ObjectIdentifier{1, 2, 3, 4, 5}

type testIssuer struct {
	key  *ecdsa.PrivateKey
	cert *x509.Certificate
	der  []byte
}

func newTestIssuer(t *testing.T) testIssuer {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate issuer key: %v", err)
	}
	now := time.Unix(1_700_000_000, 0)
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(100),
		Subject:               pkix.Name{CommonName: "test issuer"},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign,
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, &key.PublicKey, key)
	if err != nil {
		t.Fatalf("create issuer certificate: %v", err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("parse issuer certificate: %v", err)
	}
	return testIssuer{key: key, cert: cert, der: der}
}

func createTestCertificate(t *testing.T, issuer testIssuer, serial int64, extensions []pkix.Extension) []byte {
	t.Helper()
	now := time.Unix(1_700_000_000, 0)
	template := &x509.Certificate{
		SerialNumber:    big.NewInt(serial),
		Subject:         pkix.Name{CommonName: "test leaf"},
		NotBefore:       now.Add(-time.Hour),
		NotAfter:        now.Add(24 * time.Hour),
		KeyUsage:        x509.KeyUsageDigitalSignature,
		ExtraExtensions: extensions,
	}
	der, err := x509.CreateCertificate(rand.Reader, template, issuer.cert, &issuer.key.PublicKey, issuer.key)
	if err != nil {
		t.Fatalf("create test certificate: %v", err)
	}
	return der
}

func tbsExtensionOIDs(t *testing.T, tbsDER []byte) []asn1.ObjectIdentifier {
	t.Helper()
	fields, err := parseDERSequence(tbsDER)
	if err != nil {
		t.Fatalf("parse TBS: %v", err)
	}
	for _, field := range fields {
		if field.tag != 0xa3 {
			continue
		}
		innerTag, innerContent, rest, err := parseDERField(field.content)
		if err != nil || innerTag != 0x30 || len(rest) != 0 {
			t.Fatalf("parse extensions wrapper: tag=%x err=%v", innerTag, err)
		}
		extensions, err := splitDERSequence(innerContent)
		if err != nil {
			t.Fatalf("split extensions: %v", err)
		}
		var oids []asn1.ObjectIdentifier
		for _, ext := range extensions {
			oid, err := extensionOID(ext.content)
			if err != nil {
				t.Fatalf("parse extension OID: %v", err)
			}
			oids = append(oids, oid)
		}
		return oids
	}
	return nil
}

func signTestSCT(t *testing.T, key crypto.Signer, alg byte, logID LogID, entry Entry, timestamp uint64, extensions []byte) SCT {
	t.Helper()
	signedData, err := entry.SignedData(timestamp, extensions)
	if err != nil {
		t.Fatalf("build signed data: %v", err)
	}
	digest := sha256.Sum256(signedData)

	var signature []byte
	switch k := key.(type) {
	case *ecdsa.PrivateKey:
		signature, err = ecdsa.SignASN1(rand.Reader, k, digest[:])
		if err != nil {
			t.Fatalf("sign ECDSA SCT: %v", err)
		}
		alg = SignatureECDSA
	case *rsa.PrivateKey:
		signature, err = rsa.SignPKCS1v15(rand.Reader, k, crypto.SHA256, digest[:])
		if err != nil {
			t.Fatalf("sign RSA SCT: %v", err)
		}
		alg = SignatureRSA
	default:
		t.Fatalf("unsupported test signer %T", key)
	}

	return SCT{
		Version:            VersionV1,
		LogID:              logID,
		Timestamp:          timestamp,
		Extensions:         append([]byte(nil), extensions...),
		HashAlgorithm:      HashSHA256,
		SignatureAlgorithm: alg,
		Signature:          signature,
	}
}

func TestSCTListRoundTrip(t *testing.T) {
	scts := []SCT{
		{
			Version:            VersionV1,
			LogID:              LogID{1, 2, 3},
			Timestamp:          123456789,
			Extensions:         []byte{0x01, 0x02},
			HashAlgorithm:      HashSHA256,
			SignatureAlgorithm: SignatureECDSA,
			Signature:          []byte{0xaa, 0xbb},
		},
		{
			Version:            VersionV1,
			LogID:              LogID{4, 5, 6},
			Timestamp:          987654321,
			HashAlgorithm:      HashSHA256,
			SignatureAlgorithm: SignatureRSA,
			Signature:          []byte{0xcc},
		},
	}
	encoded, err := MarshalSCTList(scts)
	if err != nil {
		t.Fatalf("marshal list: %v", err)
	}
	parsed, err := ParseSCTList(encoded)
	if err != nil {
		t.Fatalf("parse list: %v", err)
	}
	if len(parsed) != len(scts) {
		t.Fatalf("got %d SCTs, want %d", len(parsed), len(scts))
	}
	if parsed[0].LogID != scts[0].LogID || parsed[1].Signature[0] != scts[1].Signature[0] {
		t.Fatal("round trip changed SCT fields")
	}
}

func TestParseSCTListRejectsMalformedInput(t *testing.T) {
	valid := SCT{
		Version:            VersionV1,
		LogID:              LogID{1},
		HashAlgorithm:      HashSHA256,
		SignatureAlgorithm: SignatureECDSA,
		Signature:          []byte{1, 2, 3},
	}
	body, err := valid.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	list, err := MarshalSCTList([]SCT{valid})
	if err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		name string
		data []byte
	}{
		{name: "empty", data: nil},
		{name: "list length short", data: []byte{0, byte(len(body) - 1), 0, byte(len(body))}},
		{name: "truncated entry length", data: append(list, 0)},
		{name: "trailing list byte", data: append(list, 0xff)},
		{name: "trailing SCT byte", data: append(append([]byte{0, 0}, body...), 0xff)},
		{name: "bad version", data: append(append([]byte{0, 0}, 0x02), body[1:]...)},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := ParseSCTList(tc.data); err == nil {
				t.Fatal("malformed list was accepted")
			}
		})
	}
}

func TestPrecertExtensionStripping(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	sctExt := pkix.Extension{Id: OIDSCTList, Value: []byte{0x00, 0x00}}
	customExt := pkix.Extension{Id: customTestOID, Value: []byte{0x01, 0x02, 0x03}}

	precertDER := createTestCertificate(t, issuer, 200, []pkix.Extension{poisonExt, customExt})
	finalDER := createTestCertificate(t, issuer, 200, []pkix.Extension{sctExt, customExt})

	precertTBS, err := TBSCertificateDER(precertDER)
	if err != nil {
		t.Fatal(err)
	}
	finalTBS, err := TBSCertificateDER(finalDER)
	if err != nil {
		t.Fatal(err)
	}

	strippedPrecert, err := StripCTExtensions(precertTBS)
	if err != nil {
		t.Fatalf("strip precert: %v", err)
	}
	strippedFinal, err := StripCTExtensions(finalTBS)
	if err != nil {
		t.Fatalf("strip final: %v", err)
	}
	if !bytes.Equal(strippedPrecert, strippedFinal) {
		t.Fatal("precert and final certificate did not reconstruct the same TBS")
	}

	oids := tbsExtensionOIDs(t, strippedPrecert)
	for _, oid := range oids {
		if oid.Equal(OIDCTPoison) || oid.Equal(OIDSCTList) {
			t.Fatalf("CT extension %s survived stripping", oid)
		}
	}
	foundCustom := false
	for _, oid := range oids {
		if oid.Equal(customTestOID) {
			foundCustom = true
		}
	}
	if !foundCustom {
		t.Fatal("non-CT extension was removed")
	}

	again, err := StripCTExtensions(strippedPrecert)
	if err != nil {
		t.Fatalf("idempotent strip: %v", err)
	}
	if !bytes.Equal(again, strippedPrecert) {
		t.Fatal("stripping was not idempotent")
	}

	entry := NewPrecertEntry(precertDER, IssuerKeyHashFromCertificate(issuer.cert))
	signedFromPrecert, err := entry.SignedData(1, nil)
	if err != nil {
		t.Fatal(err)
	}
	finalEntry := NewPrecertEntry(finalDER, IssuerKeyHashFromCertificate(issuer.cert))
	signedFromFinal, err := finalEntry.SignedData(1, nil)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(signedFromPrecert, signedFromFinal) {
		t.Fatal("precert_entry signed data differs between precert and final certificate")
	}
}

func TestPrecertStrippingAllRemovedOmitsExtensionsField(t *testing.T) {
	oidDER, err := asn1.Marshal(OIDCTPoison)
	if err != nil {
		t.Fatal(err)
	}
	poison := encodeDERField(0x30, append(oidDER, encodeDERField(0x04, []byte{0x05, 0x00})...))
	extensions := encodeDERField(0x30, poison)
	wrapper := encodeDERField(0xa3, extensions)
	tbs := encodeDERField(0x30, append(encodeDERField(0x02, []byte{0x01}), wrapper...))

	stripped, err := StripCTExtensions(tbs)
	if err != nil {
		t.Fatal(err)
	}
	fields, err := parseDERSequence(stripped)
	if err != nil {
		t.Fatal(err)
	}
	for _, field := range fields {
		if field.tag == 0xa3 {
			t.Fatal("empty extensions field was retained")
		}
	}
}

func TestPrecertSCTVerificationAndPolicy(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	customExt := pkix.Extension{Id: customTestOID, Value: []byte{0x01}}
	precertDER := createTestCertificate(t, issuer, 201, []pkix.Extension{poisonExt, customExt})

	entry := NewPrecertEntry(precertDER, IssuerKeyHashFromCertificate(issuer.cert))
	now := time.UnixMilli(1_700_000_000_000)
	timestamp := uint64(now.Add(-time.Minute).UnixMilli())
	extensions := []byte{0xaa, 0xbb}

	logAKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	logBKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}
	logAID, _ := LogIDFromPublicKey(&logAKey.PublicKey)
	logBID, _ := LogIDFromPublicKey(&logBKey.PublicKey)
	sctA := signTestSCT(t, logAKey, 0, logAID, entry, timestamp, extensions)
	sctB := signTestSCT(t, logBKey, 0, logBID, entry, timestamp, extensions)

	if err := sctA.Verify(entry, &logAKey.PublicKey); err != nil {
		t.Fatalf("ECDSA SCT verification: %v", err)
	}
	if err := sctB.Verify(entry, &logBKey.PublicKey); err != nil {
		t.Fatalf("RSA SCT verification: %v", err)
	}

	encoded, err := MarshalSCTList([]SCT{sctA, sctB})
	if err != nil {
		t.Fatal(err)
	}
	scts, err := ParseSCTList(encoded)
	if err != nil {
		t.Fatal(err)
	}

	policy := Policy{
		Logs: []TrustedLog{
			{LogID: logAID, Operator: "Operator A", PublicKey: &logAKey.PublicKey},
			{LogID: logBID, Operator: "Operator B", PublicKey: &logBKey.PublicKey},
		},
		Now: now,
	}
	result, err := VerifySCTList(scts, entry, policy)
	if err != nil {
		t.Fatalf("two-operator policy rejected valid SCTs: %v", err)
	}
	if len(result.DistinctOperators) != 2 {
		t.Fatalf("got %d operators, want 2", len(result.DistinctOperators))
	}
}

func TestSingleOperatorPolicyRejected(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	precertDER := createTestCertificate(t, issuer, 202, []pkix.Extension{poisonExt})
	entry := NewPrecertEntry(precertDER, IssuerKeyHashFromCertificate(issuer.cert))

	now := time.UnixMilli(1_700_000_000_000)
	timestamp := uint64(now.Add(-time.Minute).UnixMilli())
	key1, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	key2, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	id1, _ := LogIDFromPublicKey(&key1.PublicKey)
	id2, _ := LogIDFromPublicKey(&key2.PublicKey)
	sct1 := signTestSCT(t, key1, SignatureECDSA, id1, entry, timestamp, nil)
	sct2 := signTestSCT(t, key2, SignatureECDSA, id2, entry, timestamp, nil)

	policy := Policy{
		Logs: []TrustedLog{
			{LogID: id1, Operator: "Same Operator", PublicKey: &key1.PublicKey},
			{LogID: id2, Operator: "Same Operator", PublicKey: &key2.PublicKey},
		},
		MinDistinctOperators: 2,
		Now:                  now,
	}
	result, err := VerifySCTList([]SCT{sct1, sct2}, entry, policy)
	if err == nil {
		t.Fatal("single-operator policy was accepted")
	}
	if len(result.DistinctOperators) != 1 {
		t.Fatalf("got %d operators, want 1", len(result.DistinctOperators))
	}
}

func TestPolicyRejectsForgedFutureAndUnknownSCTs(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	precertDER := createTestCertificate(t, issuer, 203, []pkix.Extension{poisonExt})
	entry := NewPrecertEntry(precertDER, IssuerKeyHashFromCertificate(issuer.cert))

	now := time.UnixMilli(1_700_000_000_000)
	timestamp := uint64(now.Add(-time.Minute).UnixMilli())
	keyA, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	keyB, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	idA, _ := LogIDFromPublicKey(&keyA.PublicKey)
	idB, _ := LogIDFromPublicKey(&keyB.PublicKey)
	validA := signTestSCT(t, keyA, SignatureECDSA, idA, entry, timestamp, nil)

	forgedA := validA
	forgedA.Signature = append([]byte(nil), validA.Signature...)
	forgedA.Signature[0] ^= 0x80

	futureB := signTestSCT(t, keyB, SignatureECDSA, idB, entry, uint64(now.Add(10*time.Second).UnixMilli()), nil)
	unknown := signTestSCT(t, keyB, SignatureECDSA, idB, entry, timestamp, nil)
	unknown.LogID = LogID{0xee}

	policy := Policy{
		Logs: []TrustedLog{
			{LogID: idA, Operator: "A", PublicKey: &keyA.PublicKey},
			{LogID: idB, Operator: "B", PublicKey: &keyB.PublicKey},
		},
		Now: now,
	}
	result, err := VerifySCTList([]SCT{forgedA, futureB, unknown}, entry, policy)
	if err == nil {
		t.Fatal("policy accepted forged, future, and unknown SCTs")
	}
	if len(result.Verified) != 0 {
		t.Fatalf("got %d verified SCTs, want 0", len(result.Verified))
	}

	policy.MaxFutureSkew = 15 * time.Second
	result, err = VerifySCTList([]SCT{validA, futureB, unknown}, entry, policy)
	if err != nil {
		t.Fatalf("allowed clock skew was rejected: %v", err)
	}
	if len(result.Verified) != 2 {
		t.Fatalf("got %d verified SCTs, want 2", len(result.Verified))
	}
}

func TestX509EntrySCTVerification(t *testing.T) {
	issuer := newTestIssuer(t)
	certDER := createTestCertificate(t, issuer, 204, []pkix.Extension{
		{Id: customTestOID, Value: []byte{0x01}},
	})
	entry := NewX509Entry(certDER)

	logKey, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	logID, _ := LogIDFromPublicKey(&logKey.PublicKey)
	now := time.UnixMilli(1_700_000_000_000)
	sct := signTestSCT(t, logKey, SignatureECDSA, logID, entry, uint64(now.Add(-time.Minute).UnixMilli()), []byte{1})

	if err := sct.Verify(entry, &logKey.PublicKey); err != nil {
		t.Fatalf("x509_entry SCT verification: %v", err)
	}
}

func TestParseSCTListFromCertificate(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	precertDER := createTestCertificate(t, issuer, 205, []pkix.Extension{
		poisonExt,
		{Id: customTestOID, Value: []byte{0x01}},
	})
	entry := NewPrecertEntry(precertDER, IssuerKeyHashFromCertificate(issuer.cert))

	logKey, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	logID, _ := LogIDFromPublicKey(&logKey.PublicKey)
	now := time.UnixMilli(1_700_000_000_000)
	sct := signTestSCT(t, logKey, SignatureECDSA, logID, entry, uint64(now.Add(-time.Minute).UnixMilli()), nil)
	listDER, err := MarshalSCTList([]SCT{sct})
	if err != nil {
		t.Fatal(err)
	}

	finalDER := createTestCertificate(t, issuer, 205, []pkix.Extension{
		{Id: OIDSCTList, Value: listDER},
		{Id: customTestOID, Value: []byte{0x01}},
	})
	cert, err := x509.ParseCertificate(finalDER)
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseSCTListFromCertificate(cert)
	if err != nil {
		t.Fatalf("parse SCT list from certificate: %v", err)
	}
	if len(parsed) != 1 || parsed[0].LogID != logID {
		t.Fatal("parsed certificate SCT list mismatch")
	}

	finalEntry := NewPrecertEntry(finalDER, IssuerKeyHashFromCertificate(issuer.cert))
	if err := parsed[0].Verify(finalEntry, &logKey.PublicKey); err != nil {
		t.Fatalf("final-cert SCT did not verify after SCT extension stripping: %v", err)
	}
}

func TestMissingSCTExtension(t *testing.T) {
	issuer := newTestIssuer(t)
	certDER := createTestCertificate(t, issuer, 206, []pkix.Extension{
		{Id: customTestOID, Value: []byte{0x01}},
	})
	cert, err := x509.ParseCertificate(certDER)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ParseSCTListFromCertificate(cert); err != ErrSCTExtensionNotFound {
		t.Fatalf("got %v, want ErrSCTExtensionNotFound", err)
	}
}

func TestSignedDataWireLayout(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	precertDER := createTestCertificate(t, issuer, 207, []pkix.Extension{poisonExt})
	entry := NewPrecertEntry(precertDER, IssuerKeyHashFromCertificate(issuer.cert))
	timestamp := uint64(0x0102030405060708)
	extensions := []byte{0xff}
	data, err := entry.SignedData(timestamp, extensions)
	if err != nil {
		t.Fatal(err)
	}
	if data[0] != VersionV1 || data[1] != 0 {
		t.Fatalf("unexpected version/signature type: %x", data[:2])
	}
	if got := uint64(data[2])<<56 | uint64(data[3])<<48 | uint64(data[4])<<40 | uint64(data[5])<<32 |
		uint64(data[6])<<24 | uint64(data[7])<<16 | uint64(data[8])<<8 | uint64(data[9]); got != timestamp {
		t.Fatalf("timestamp field = %x, want %x", got, timestamp)
	}
	if data[10] != 0 || data[11] != 1 {
		t.Fatalf("entry type = %x, want precert_entry", data[10:12])
	}
	if !bytes.Equal(data[12:44], entry.IssuerKeyHash[:]) {
		t.Fatal("issuer key hash is not in wire position")
	}
	tbsLen := int(data[44])<<8 | int(data[45])
	extLenPos := 46 + tbsLen
	if extLenPos+1 >= len(data) {
		t.Fatal("signed payload is truncated")
	}
	extLen := int(data[extLenPos])<<8 | int(data[extLenPos+1])
	if extLen != len(extensions) {
		t.Fatalf("extensions length = %d, want %d", extLen, len(extensions))
	}
}

func TestVerifySCTSignatureRejectsAlgorithmMismatch(t *testing.T) {
	key, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	sct := SCT{HashAlgorithm: HashSHA256, SignatureAlgorithm: SignatureRSA, Signature: []byte{1}}
	if err := VerifySCTSignature(sct, []byte("payload"), &key.PublicKey); err == nil {
		t.Fatal("RSA algorithm with ECDSA key was accepted")
	}
	sct.SignatureAlgorithm = SignatureECDSA
	if err := VerifySCTSignature(sct, []byte("payload"), &key.PublicKey); err == nil {
		t.Fatal("invalid ECDSA signature was accepted")
	}
}

func TestNewPrecertEntryFromTBSMatchesCertificateInput(t *testing.T) {
	issuer := newTestIssuer(t)
	poisonExt := pkix.Extension{Id: OIDCTPoison, Critical: true, Value: []byte{0x05, 0x00}}
	certDER := createTestCertificate(t, issuer, 208, []pkix.Extension{poisonExt})
	tbs, err := TBSCertificateDER(certDER)
	if err != nil {
		t.Fatal(err)
	}
	keyHash := IssuerKeyHashFromCertificate(issuer.cert)
	fromCert, err := SignedDataForPrecert(certDER, keyHash, 1, nil)
	if err != nil {
		t.Fatal(err)
	}
	fromTBS, err := SignedDataForPrecert(tbs, keyHash, 1, nil)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(fromCert, fromTBS) {
		t.Fatal("full-certificate and TBS precert inputs produced different payloads")
	}
}

func TestParseSCTRejectsUnsupportedVersionAndTrailingData(t *testing.T) {
	valid := SCT{
		Version:            VersionV1,
		LogID:              LogID{1},
		HashAlgorithm:      HashSHA256,
		SignatureAlgorithm: SignatureECDSA,
		Signature:          []byte{1},
	}
	body, err := valid.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	badVersion := append([]byte(nil), body...)
	badVersion[0] = 1
	if _, err := ParseSCT(badVersion); err == nil {
		t.Fatal("unsupported version accepted")
	}
	if _, err := ParseSCT(append(body, 0)); err == nil {
		t.Fatal("trailing byte accepted")
	}
}

func TestLogIDFromPublicKey(t *testing.T) {
	key, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	id1, err := LogIDFromPublicKey(&key.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	id2, err := LogIDFromPublicKey(&key.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	if id1 != id2 {
		t.Fatal("log ID is not deterministic")
	}
	if id1 == (LogID{}) {
		t.Fatal("log ID is zero")
	}
	_ = fmt.Sprintf("%s", id1)
}
