package ctverify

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
	"math/big"
	"testing"
	"time"
)

type testLog struct {
	info LogInfo
	sign crypto.Signer
}

func mustECDSALog(t *testing.T, operator string) *testLog {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("ecdsa key: %v", err)
	}
	id, err := LogIDFromSPKI(key.Public())
	if err != nil {
		t.Fatalf("log id: %v", err)
	}
	return &testLog{
		sign: key,
		info: LogInfo{LogID: id, Operator: operator, PublicKey: key.Public()},
	}
}

func mustRSALog(t *testing.T, operator string) *testLog {
	t.Helper()
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("rsa key: %v", err)
	}
	id, err := LogIDFromSPKI(key.Public())
	if err != nil {
		t.Fatalf("log id: %v", err)
	}
	return &testLog{
		sign: key,
		info: LogInfo{LogID: id, Operator: operator, PublicKey: key.Public()},
	}
}

// signInput produces a DigitallySigned over input using the log's key.
func (l *testLog) signInput(t *testing.T, input []byte) DigitallySigned {
	t.Helper()
	digest := sha256.Sum256(input)
	switch key := l.sign.(type) {
	case *ecdsa.PrivateKey:
		sig, err := ecdsa.SignASN1(rand.Reader, key, digest[:])
		if err != nil {
			t.Fatalf("ecdsa sign: %v", err)
		}
		return DigitallySigned{HashAlgorithm: HashSHA256, SignatureAlgorithm: SignECDSA, Signature: sig}
	case *rsa.PrivateKey:
		sig, err := rsa.SignPKCS1v15(rand.Reader, key, crypto.SHA256, digest[:])
		if err != nil {
			t.Fatalf("rsa sign: %v", err)
		}
		return DigitallySigned{HashAlgorithm: HashSHA256, SignatureAlgorithm: SignRSA, Signature: sig}
	default:
		t.Fatalf("unsupported signer %T", l.sign)
		return DigitallySigned{}
	}
}

func makeSCT(t *testing.T, l *testLog, leaf *MerkleTreeLeaf) *SignedCertificateTimestamp {
	t.Helper()
	input, err := leaf.CertificateTimestampInput()
	if err != nil {
		t.Fatalf("leaf input: %v", err)
	}
	return &SignedCertificateTimestamp{
		SCTVersion: SCTVersionV1,
		LogID:      l.info.LogID,
		Timestamp:  leaf.Timestamp,
		Extensions: leaf.Extensions,
		Signature:  l.signInput(t, input),
	}
}

func TestSCTRoundTrip(t *testing.T) {
	log := mustECDSALog(t, "op-a")
	leaf := &MerkleTreeLeaf{
		Version:   SCTVersionV1,
		EntryType: X509EntryType,
		Timestamp: 1700000000000,
		X509Cert:  []byte{0x30, 0x82, 0x01, 0x02, 0xaa, 0xbb},
	}
	sct := makeSCT(t, log, leaf)

	raw, err := sct.Marshal()
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	if raw[0] != SCTVersionV1 {
		t.Fatal("first byte must be sct_version=0")
	}
	var decoded SignedCertificateTimestamp
	trailing, err := decoded.Unmarshal(raw)
	if err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if len(trailing) != 0 {
		t.Fatalf("unexpected trailing %d bytes", len(trailing))
	}
	if decoded.LogID != sct.LogID || decoded.Timestamp != sct.Timestamp ||
		!bytes.Equal(decoded.Extensions, sct.Extensions) ||
		!bytes.Equal(decoded.Signature.Signature, sct.Signature.Signature) {
		t.Fatal("round-trip mismatch")
	}

	// Reject wrong version and truncated input.
	bad := append([]byte(nil), raw...)
	bad[0] = 1
	var wrong SignedCertificateTimestamp
	if _, err := wrong.Unmarshal(bad); err != ErrUnsupportedVersion {
		t.Fatalf("wrong version: got %v", err)
	}
	if _, err := wrong.Unmarshal(raw[:5]); err != ErrMalformed {
		t.Fatalf("truncated: got %v", err)
	}
}

func TestSCTSignatureVerificationECDSAAndRSA(t *testing.T) {
	ecdsaLog := mustECDSALog(t, "op-ecdsa")
	rsaLog := mustRSALog(t, "op-rsa")
	store, err := NewLogStore(ecdsaLog.info, rsaLog.info)
	if err != nil {
		t.Fatalf("store: %v", err)
	}

	leaf := &MerkleTreeLeaf{
		Version:   SCTVersionV1,
		EntryType: X509EntryType,
		Timestamp: 1700000000000,
		X509Cert:  []byte("dummy-der-certificate"),
	}
	for _, l := range []*testLog{ecdsaLog, rsaLog} {
		sct := makeSCT(t, l, leaf)
		if err := store.VerifySCT(sct, leaf); err != nil {
			t.Fatalf("verify %s: %v", l.info.Operator, err)
		}
		// Tamper with the signed leaf content: signature must fail.
		tampered := *leaf
		tampered.Timestamp++
		if err := store.VerifySCT(sct, &tampered); err == nil {
			t.Fatalf("%s accepted tampered leaf", l.info.Operator)
		}
		// Flip a signature byte.
		bad := *sct
		bad.Signature = DigitallySigned{
			HashAlgorithm:      sct.Signature.HashAlgorithm,
			SignatureAlgorithm: sct.Signature.SignatureAlgorithm,
			Signature:          flipByte(sct.Signature.Signature),
		}
		if err := store.VerifySCT(&bad, leaf); err != ErrBadSignature {
			t.Fatalf("%s tampered sig: got %v", l.info.Operator, err)
		}
	}

	// Unknown log id.
	unknown := *makeSCT(t, ecdsaLog, leaf)
	unknown.LogID[0] ^= 0xff
	if err := store.VerifySCT(&unknown, leaf); err != ErrUnknownLog {
		t.Fatalf("unknown log: got %v", err)
	}
}

func TestMerkleTreeLeafDomainPrefix(t *testing.T) {
	leaf := &MerkleTreeLeaf{
		Version:   SCTVersionV1,
		EntryType: X509EntryType,
		Timestamp: 42,
		X509Cert:  []byte("cert"),
	}
	raw, err := leaf.Marshal()
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	hash, err := leaf.Hash()
	if err != nil {
		t.Fatalf("hash: %v", err)
	}
	want := HashLeaf(raw)
	if hash != want {
		t.Fatal("leaf hash must be SHA-256(0x00 || leaf_bytes)")
	}
}

func TestPrecertPoisonRemoval(t *testing.T) {
	issuerKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	leafKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}

	template := &x509.Certificate{
		SerialNumber: big.NewInt(1),
		Subject:      pkix.Name{CommonName: "precert.example"},
		NotBefore:    time.Unix(1700000000, 0),
		NotAfter:     time.Unix(1700000000, 0).Add(time.Hour),
		ExtraExtensions: []pkix.Extension{
			{Id: poisonExtensionOID, Critical: true, Value: asn1.NullBytes},
		},
	}
	precertDER, err := x509.CreateCertificate(rand.Reader, template, template, &leafKey.PublicKey, issuerKey)
	if err != nil {
		t.Fatalf("create precert: %v", err)
	}
	precert, err := x509.ParseCertificate(precertDER)
	if err != nil {
		t.Fatal(err)
	}

	stripped, err := RemovePoisonExtension(precert.RawTBSCertificate)
	if err != nil {
		t.Fatalf("remove poison: %v", err)
	}
	var tbs tbsCertificate
	if rest, err := asn1.Unmarshal(stripped, &tbs); err != nil || len(rest) != 0 {
		t.Fatalf("re-parse stripped TBS: %v rest=%d", err, len(rest))
	}
	for _, ext := range tbs.Extensions {
		if ext.Id.Equal(poisonExtensionOID) {
			t.Fatal("poison extension still present")
		}
	}
	if bytes.Equal(stripped, precert.RawTBSCertificate) {
		t.Fatal("TBS should change after removing the poison extension")
	}

	// Removing again is idempotent.
	again, err := RemovePoisonExtension(stripped)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(again, stripped) {
		t.Fatal("second removal should be a no-op")
	}

	spkiDER, err := x509.MarshalPKIXPublicKey(issuerKey.Public())
	if err != nil {
		t.Fatal(err)
	}
	issuerKeyHash := IssuerKeyHashFromCert(spkiDER)
	preLeaf := &MerkleTreeLeaf{
		Version:   SCTVersionV1,
		EntryType: PrecertEntryType,
		Timestamp: 1700000000000,
		Precert: &PrecertEntry{
			IssuerKeyHash:  issuerKeyHash,
			TBSCertificate: stripped,
		},
	}
	raw, err := preLeaf.Marshal()
	if err != nil {
		t.Fatalf("precert leaf marshal: %v", err)
	}
	if raw[1] != 0x00 || raw[2] != 0x01 {
		t.Fatalf("entry type bytes = %x %x, want 00 01", raw[1], raw[2])
	}

	log := mustECDSALog(t, "op-precert")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	sct := makeSCT(t, log, preLeaf)
	if err := store.VerifySCT(sct, preLeaf); err != nil {
		t.Fatalf("precert SCT verify: %v", err)
	}
}

func TestSTHSignatureAndRoundTrip(t *testing.T) {
	log := mustECDSALog(t, "op-sth")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	root := sha256.Sum256([]byte("root"))
	sth := &SignedTreeHead{
		Version:        SCTVersionV1,
		Timestamp:      1700000000000,
		TreeSize:       123,
		SHA256RootHash: root,
	}
	sth.TreeHeadSignature = log.signInput(t, sth.treeHashInput())

	raw, err := sth.Marshal()
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	if len(raw) != 1+1+8+8+HashSize+4+len(sth.TreeHeadSignature.Signature) {
		t.Fatalf("unexpected STH wire length %d", len(raw))
	}
	var decoded SignedTreeHead
	if rest, err := decoded.Unmarshal(raw); err != nil || len(rest) != 0 {
		t.Fatalf("unmarshal: %v rest=%v", err, rest)
	}
	if decoded.TreeSize != sth.TreeSize || decoded.SHA256RootHash != sth.SHA256RootHash {
		t.Fatal("STH round-trip mismatch")
	}

	if err := store.VerifySTHSignature(log.info.LogID, sth); err != nil {
		t.Fatalf("STH verify: %v", err)
	}
	bad := *sth
	bad.TreeSize++
	if err := store.VerifySTHSignature(log.info.LogID, &bad); err != ErrBadSignature {
		t.Fatalf("tampered STH: got %v", err)
	}

	var unknown [32]byte
	if err := store.VerifySTHSignature(unknown, sth); err != ErrUnknownLog {
		t.Fatalf("unknown log STH: got %v", err)
	}
}

func TestMalformedLeafAndUnsupportedAlgorithm(t *testing.T) {
	// Empty x509 entry.
	badLeaf := &MerkleTreeLeaf{Version: SCTVersionV1, EntryType: X509EntryType}
	if _, err := badLeaf.Marshal(); err != ErrMalformed {
		t.Fatalf("empty x509 cert: got %v", err)
	}
	// Precert without PreCert data.
	preLeaf := &MerkleTreeLeaf{Version: SCTVersionV1, EntryType: PrecertEntryType}
	if _, err := preLeaf.Marshal(); err != ErrMalformed {
		t.Fatalf("empty precert: got %v", err)
	}
	// Unknown entry type.
	unknownLeaf := &MerkleTreeLeaf{Version: SCTVersionV1, EntryType: 99, X509Cert: []byte("x")}
	if _, err := unknownLeaf.Marshal(); err != ErrMalformed {
		t.Fatalf("bad entry type: got %v", err)
	}
	// Wrong version.
	wrongVersion := &MerkleTreeLeaf{Version: 7, EntryType: X509EntryType, X509Cert: []byte("x")}
	if _, err := wrongVersion.Marshal(); err != ErrUnsupportedVersion {
		t.Fatalf("bad version: got %v", err)
	}

	log := mustECDSALog(t, "op")
	store, err := NewLogStore(log.info)
	if err != nil {
		t.Fatal(err)
	}
	leaf := fixedLeaf(1)
	sct := makeSCT(t, log, leaf)

	// Unsupported hash algorithm.
	badHash := *sct
	badHash.Signature.HashAlgorithm = 5
	if err := store.VerifySCT(&badHash, leaf); err != ErrUnsupportedAlgorithm {
		t.Fatalf("bad hash algo: got %v", err)
	}
	// ECDSA key but RSA signature algorithm.
	badSign := *sct
	badSign.Signature.SignatureAlgorithm = SignRSA
	if err := store.VerifySCT(&badSign, leaf); err != ErrUnsupportedAlgorithm {
		t.Fatalf("bad sign algo: got %v", err)
	}

	if _, err := NewLogStore(LogInfo{Operator: "no-key"}); err != ErrMalformed {
		t.Fatalf("nil key store: got %v", err)
	}

	// Stated LogID not matching the SPKI hash.
	var mismatched [32]byte
	mismatched[0] = 1
	if _, err := NewLogStore(LogInfo{LogID: mismatched, PublicKey: log.sign.Public()}); err != ErrMalformed {
		t.Fatalf("mismatched log id: got %v", err)
	}
}

func TestDigitallySignedRoundTrip(t *testing.T) {
	ds := DigitallySigned{HashAlgorithm: HashSHA256, SignatureAlgorithm: SignECDSA, Signature: []byte{1, 2, 3, 4}}
	raw, err := ds.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	var back DigitallySigned
	trailing, err := back.Unmarshal(raw)
	if err != nil || len(trailing) != 0 {
		t.Fatalf("unmarshal: %v trailing=%d", err, len(trailing))
	}
	if back.HashAlgorithm != HashSHA256 || !bytes.Equal(back.Signature, ds.Signature) {
		t.Fatal("digitally-signed round trip mismatch")
	}
	if _, err := back.Unmarshal([]byte{0, 0}); err != ErrMalformed {
		t.Fatalf("truncated digitally-signed: got %v", err)
	}
}
