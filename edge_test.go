package rpki

import (
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"errors"
	"math/big"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestExtractKeyIdentifiers(t *testing.T) {
	f := newFixture()

	// Locate the real SKI/AKI extension values from the parsed certs.
	var skiDER, akiDER []byte
	for _, ext := range f.caCert.Extensions {
		if ext.Id.String() == "2.5.29.14" {
			skiDER = ext.Value
		}
	}
	for _, ext := range f.eeCert.Extensions {
		if ext.Id.String() == "2.5.29.35" {
			akiDER = ext.Value
		}
	}
	if skiDER == nil || akiDER == nil {
		t.Fatal("test certs missing SKI/AKI extensions")
	}

	ski, err := extractSubjectKeyIdentifier(skiDER)
	if err != nil {
		t.Fatalf("extractSubjectKeyIdentifier: %v", err)
	}
	if !equalBytes(ski, f.caCert.SubjectKeyId) {
		t.Fatal("SKI mismatch")
	}
	aki, err := extractAuthorityKeyIdentifier(akiDER)
	if err != nil {
		t.Fatalf("extractAuthorityKeyIdentifier: %v", err)
	}
	if !equalBytes(aki, f.eeCert.AuthorityKeyId) {
		t.Fatal("AKI mismatch")
	}

	// Malformed inputs.
	if _, err := extractSubjectKeyIdentifier([]byte{0x04, 0x00}); err == nil {
		t.Fatal("empty SKI accepted")
	}
	if _, err := extractAuthorityKeyIdentifier(derSequence()); err == nil {
		t.Fatal("AKI without keyIdentifier accepted")
	}
	if _, err := extractAuthorityKeyIdentifier([]byte{0x02, 0x01, 0x01}); err == nil {
		t.Fatal("non-SEQUENCE AKI accepted")
	}
}

func TestValidateEECertificateProfileChecks(t *testing.T) {
	f := newFixture()
	now := time.Now().UTC()

	if err := validateEECertificate(f.eeCert, now, 0); err != nil {
		t.Fatalf("valid EE cert: %v", err)
	}

	caLike := *f.eeCert
	caLike.IsCA = true
	if err := validateEECertificate(&caLike, now, 0); err == nil {
		t.Fatal("CA certificate accepted as EE")
	}

	noDigitalSig := *f.eeCert
	noDigitalSig.KeyUsage = x509.KeyUsageKeyEncipherment
	if err := validateEECertificate(&noDigitalSig, now, 0); err == nil {
		t.Fatal("cert without digitalSignature accepted")
	}

	nonRSA := *f.eeCert
	nonRSA.PublicKey = "not-an-rsa-key"
	if err := validateEECertificate(&nonRSA, now, 0); err == nil {
		t.Fatal("non-RSA key accepted")
	}

	weakKey := *f.eeCert
	weak, err := rsa.GenerateKey(rand.Reader, 1024)
	if err != nil {
		t.Fatal(err)
	}
	weakKey.PublicKey = &weak.PublicKey
	if err := validateEECertificate(&weakKey, now, 0); err == nil {
		t.Fatal("1024-bit RSA key accepted")
	}
}

func TestVerifyAgainstCAMismatch(t *testing.T) {
	f := newFixture()
	other := newFixture()
	if err := verifyAgainstCA(f.eeCert, f.caCert); err != nil {
		t.Fatalf("valid chain: %v", err)
	}
	if err := verifyAgainstCA(f.eeCert, other.caCert); err == nil {
		t.Fatal("foreign CA accepted")
	}

	noAKI := *f.eeCert
	noAKI.AuthorityKeyId = nil
	if err := verifyAgainstCA(&noAKI, f.caCert); err == nil {
		t.Fatal("missing AKI accepted")
	}
}

func TestBitStringAndTagGuards(t *testing.T) {
	node, err := parseTLV(derBitString([]byte{1, 2, 3}))
	if err != nil {
		t.Fatal(err)
	}
	unused, data, err := parseBitString(node)
	if err != nil || unused != 0 || len(data) != 3 {
		t.Fatalf("BIT STRING round trip: unused=%d len=%d err=%v", unused, len(data), err)
	}

	if _, _, err := parseBitString(&tlv{class: classUniversal, tag: tagOctetString}); err == nil {
		t.Fatal("non-BIT-STRING tag accepted")
	}
	if _, _, err := parseBitString(&tlv{class: classUniversal, tag: tagBitString}); err == nil {
		t.Fatal("empty BIT STRING accepted")
	}
	badUnused := &tlv{class: classUniversal, tag: tagBitString, value: []byte{0x08, 0x00}}
	if _, _, err := parseBitString(badUnused); err == nil {
		t.Fatal("unused-bits > 7 accepted")
	}
}

func TestParseTLVTagClassGuards(t *testing.T) {
	seq, err := parseTLV(derSequence(derInt64(1)))
	if err != nil {
		t.Fatal(err)
	}
	if err := expectContext(seq, 0, true); err == nil {
		t.Fatal("universal SEQUENCE matched context expectation")
	}
	ctx, err := parseTLV(derContext(0, true, derInt64(1)))
	if err != nil {
		t.Fatal(err)
	}
	if err := expectUniversal(ctx, tagSequence, true); err == nil {
		t.Fatal("context tag matched universal expectation")
	}
	if err := expectContext(ctx, 1, true); err == nil {
		t.Fatal("wrong context tag matched")
	}
}

func TestHighTagNumberRejected(t *testing.T) {
	// Identifier 0x1f signals the high-tag-number form, disallowed here.
	if _, err := parseTLV([]byte{0x1f, 0x01, 0x00}); err == nil {
		t.Fatal("high-tag-number identifier accepted")
	}
	if _, err := parseTLV(nil); err == nil {
		t.Fatal("empty input accepted")
	}
}

func TestJSONFileStoreCorruptionAndAtomicWrite(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "state.json")
	if err := os.WriteFile(path, []byte("{not-json"), 0o644); err != nil {
		t.Fatal(err)
	}
	store := NewJSONFileStore(path)
	if _, _, err := store.Get("aki"); err == nil {
		t.Fatal("corrupt state file accepted")
	}

	// Valid put replaces the corrupt file and no .tmp residue remains.
	if err := store.Put("aki", State{
		ManifestNumber: big.NewInt(3),
		ThisUpdate:     time.Now().UTC(),
		UpdatedAt:      time.Now().UTC(),
	}); err != nil {
		t.Fatalf("Put after corruption: %v", err)
	}
	if _, err := os.Stat(path + ".tmp"); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("temporary file left behind: %v", err)
	}
	if _, ok, err := store.Get("aki"); err != nil || !ok {
		t.Fatalf("Get after repair: ok=%v err=%v", ok, err)
	}

	// Malformed manifestNumber inside the JSON document is rejected.
	if err := os.WriteFile(path, []byte(`{"states":{"aki":{"manifestNumber":"not-a-number"}}}`), 0o644); err != nil {
		t.Fatal(err)
	}
	if _, _, err := store.Get("aki"); err == nil {
		t.Fatal("non-numeric manifestNumber accepted")
	}
}

func TestFileCheckReportErrorText(t *testing.T) {
	report := &FileCheckReport{
		Problems: []FileCheckError{
			{Kind: ErrFileMissing, Name: "x.cer"},
		},
	}
	if report.Error() == "" {
		t.Fatal("expected non-empty report text")
	}
	empty := &FileCheckReport{}
	if empty.Error() != "" {
		t.Fatal("empty report must render empty string")
	}

	one := FileCheckError{Kind: ErrFileHashMismatch, Name: "y.crl"}
	if one.Error() == "" {
		t.Fatal("expected non-empty error text")
	}
}

func TestParseSignedObjectWrongOuterShape(t *testing.T) {
	f := newFixture()
	raw := f.buildCMS(cmsBuildOptions{eContent: validManifestEContent(t)})

	// Outer is not a SEQUENCE.
	if _, err := ParseSignedObject(derOctetString(raw)); !errors.Is(err, ErrDER) {
		t.Fatalf("non-SEQUENCE outer: want ErrDER, got %v", err)
	}

	// Wrong outer OID (id-data instead of id-signedData).
	node, err := parseTLV(raw)
	if err != nil {
		t.Fatal(err)
	}
	kids, err := parseChildren(node.value)
	if err != nil {
		t.Fatal(err)
	}
	kids[0] = mustParse(t, derOID(oidData))
	mutated := derSequence(derConcat(kids[0].raw, kids[1].raw))
	if _, err := ParseSignedObject(mutated); !errors.Is(err, ErrNotSignedData) {
		t.Fatalf("want ErrNotSignedData, got %v", err)
	}
}

func mustParse(t *testing.T, der []byte) *tlv {
	t.Helper()
	node, err := parseTLV(der)
	if err != nil {
		t.Fatal(err)
	}
	return node
}
