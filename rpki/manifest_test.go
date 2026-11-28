package rpki

import (
	"crypto"
	"crypto/sha256"
	"crypto/x509"
	"errors"
	"math/big"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func setupPKI(t *testing.T, caCIDRs, eeCIDRs []string, useEC bool) (*x509.Certificate, crypto.Signer, *x509.Certificate, crypto.Signer) {
	t.Helper()
	var caKey, eeKey crypto.Signer
	if useEC {
		caKey, eeKey = ecKey(), ecKey()
	} else {
		caKey, eeKey = rsaKey(), rsaKey()
	}
	ca := createCA(caKey, buildIPAddrBlocksExtension(caCIDRs...), 1)
	ee := createEE(eeKey, ca, caKey, buildIPAddrBlocksExtension(eeCIDRs...), 2)
	return ca, caKey, ee, eeKey
}

func writeROAFile(t *testing.T, dir string, ee *x509.Certificate, eeKey crypto.Signer, prefixes []ROAPrefix) []byte {
	t.Helper()
	content := buildROAContent(64500, prefixes)
	signed := buildCMS(oidROA, content, ee, eeKey)
	writeFile(t, dir, "test.roa", signed)
	return signed
}

func signedManifest(t *testing.T, number int64, now time.Time, entries []ManifestEntry, ee *x509.Certificate, eeKey crypto.Signer) []byte {
	t.Helper()
	return buildCMS(oidManifest,
		buildManifestContent(number, now, now.Add(2*time.Hour), entries), ee, eeKey)
}

func TestValidManifestAndROA(t *testing.T) {
	dir := t.TempDir()
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8", "2001:db8::/32"},
		[]string{"10.10.0.0/16", "2001:db8:1::/48"}, false)

	signedROA := writeROAFile(t, dir, ee, eeKey, []ROAPrefix{
		roaPrefix("10.10.0.0/16"),
		roaPrefix("2001:db8:1::/48"),
	})
	writeFile(t, dir, "test.crl", []byte("dummy-crl"))
	writeFile(t, dir, "test.cer", ca.Raw)

	entries := hashEntries(t, dir, "test.roa", "test.crl", "test.cer")
	now := time.Now().UTC()
	mftBytes := signedManifest(t, 1, now, entries, ee, eeKey)

	v := NewValidator()
	mft, state, err := v.VerifyManifest(mftBytes, ca, dir, nil)
	if err != nil {
		t.Fatalf("manifest verification failed: %v", err)
	}
	if len(mft.Entries) != 3 {
		t.Fatalf("expected 3 entries, got %d", len(mft.Entries))
	}
	if state.ManifestNumber.Cmp(big.NewInt(1)) != 0 {
		t.Fatalf("unexpected state number: %v", state.ManifestNumber)
	}

	roa, err := v.VerifyROA(signedROA, ca)
	if err != nil {
		t.Fatalf("ROA verification failed: %v", err)
	}
	if roa.ASID != 64500 || len(roa.Prefixes) != 2 {
		t.Fatalf("unexpected ROA: %+v", roa)
	}
}

func TestManifestRollback(t *testing.T) {
	dir := t.TempDir()
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	writeROAFile(t, dir, ee, eeKey, []ROAPrefix{roaPrefix("10.10.0.0/16")})

	now := time.Now().UTC()
	v := NewValidator()

	_, state, err := v.VerifyManifest(
		signedManifest(t, 5, now, hashEntries(t, dir, "test.roa"), ee, eeKey), ca, dir, nil)
	if err != nil {
		t.Fatalf("initial manifest: %v", err)
	}

	cases := []struct {
		name   string
		number int64
		when   time.Time
	}{
		{"lower number", 4, now.Add(time.Minute)},
		{"same number", 5, now.Add(time.Minute)},
		{"backdated thisUpdate", 6, now.Add(-time.Minute)},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			mft := signedManifest(t, tc.number, tc.when, hashEntries(t, dir, "test.roa"), ee, eeKey)
			if _, _, err := v.VerifyManifest(mft, ca, dir, state); !errors.Is(err, ErrManifestRollback) {
				t.Fatalf("expected ErrManifestRollback, got %v", err)
			}
		})
	}
}

func TestManifestMissingAndTamperedFileFailClosed(t *testing.T) {
	dir := t.TempDir()
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	signedROA := writeROAFile(t, dir, ee, eeKey, []ROAPrefix{roaPrefix("10.10.0.0/16")})
	writeFile(t, dir, "b.roa", signedROA)

	now := time.Now().UTC()
	entries := hashEntries(t, dir, "test.roa", "b.roa")
	mft := signedManifest(t, 1, now, entries, ee, eeKey)
	v := NewValidator()

	if err := os.Remove(filepath.Join(dir, "b.roa")); err != nil {
		t.Fatal(err)
	}
	if _, _, err := v.VerifyManifest(mft, ca, dir, nil); !errors.Is(err, ErrFileMissing) {
		t.Fatalf("expected ErrFileMissing, got %v", err)
	}

	writeFile(t, dir, "b.roa", []byte("tampered content"))
	if _, _, err := v.VerifyManifest(mft, ca, dir, nil); !errors.Is(err, ErrFileHashMismatch) {
		t.Fatalf("expected ErrFileHashMismatch, got %v", err)
	}
}

func TestManifestUnsafeFileNames(t *testing.T) {
	dir := t.TempDir()
	ca, _, ee, eeKey := setupPKI(t, []string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	now := time.Now().UTC()
	v := NewValidator()

	goodHash := sha256.Sum256([]byte("x"))
	for _, badName := range []string{"../escape.roa", "dir/name.roa", `back\slash.roa`, "..", ""} {
		content := buildManifestContent(1, now, now.Add(time.Hour), []ManifestEntry{
			{Name: badName, Hash: goodHash[:]},
		})
		signed := buildCMS(oidManifest, content, ee, eeKey)
		if _, _, err := v.VerifyManifest(signed, ca, dir, nil); !errors.Is(err, ErrUnsafeFileName) {
			t.Fatalf("name %q: expected ErrUnsafeFileName, got %v", badName, err)
		}
	}

	content := buildManifestContent(1, now, now.Add(time.Hour), []ManifestEntry{
		{Name: "a.roa", Hash: goodHash[:]},
		{Name: "a.roa", Hash: goodHash[:]},
	})
	signed := buildCMS(oidManifest, content, ee, eeKey)
	if _, _, err := v.VerifyManifest(signed, ca, dir, nil); !errors.Is(err, ErrDuplicateFileName) {
		t.Fatalf("expected ErrDuplicateFileName, got %v", err)
	}
}
