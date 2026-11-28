package rfc3161

import (
	"crypto"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"testing"
	"time"
)

func baseOptions(pki *testPKI, data []byte, nonce *big.Int) Options {
	return Options{
		TrustedRoots:       pki.roots,
		AllowedPolicies:    []asn1.ObjectIdentifier{testOID(testPolicy)},
		Data:               data,
		ExpectedNonce:      nonce,
		MaxAccuracySeconds: 30,
		Now:                time.Now(),
	}
}

func TestVerifyValidToken(t *testing.T) {
	pki := newTestPKI()
	data := []byte("contract-document-v1.pdf")
	nonce := big.NewInt(0x1122334455)
	token := buildToken(defaultTokenConfig(pki, data, nonce))

	res, err := VerifyTimeStampResponse(token, baseOptions(pki, data, nonce))
	if err != nil {
		t.Fatalf("valid token rejected: %v", err)
	}
	if !res.TSACert.Equal(pki.leafCert) {
		t.Fatal("verified certificate is not the TSA leaf")
	}
	if res.Hash != crypto.SHA256 || !res.HasNonce {
		t.Fatalf("unexpected result: hash=%d hasNonce=%v", res.Hash, res.HasNonce)
	}
	if res.SerialNumber.Cmp(big.NewInt(42)) != 0 {
		t.Fatalf("serial number mismatch: %d", res.SerialNumber)
	}
}

func TestVerifyValidTokenSHA384(t *testing.T) {
	pki := newTestPKI()
	data := []byte("archive-entry-384")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.imprintHash = crypto.SHA384
	cfg.digestAlgHash = crypto.SHA384
	// CMS permits the signature hash (P-256/SHA-256) to differ from the
	// messageImprint/digestAlgorithm hash (SHA-384).
	cfg.sigHash = crypto.SHA256

	res, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if err != nil {
		t.Fatalf("SHA-384 token rejected: %v", err)
	}
	if res.Hash != crypto.SHA384 {
		t.Fatalf("expected SHA-384, got %v", res.Hash)
	}
}

func TestLargeNonceByteEquality(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	// 128-bit nonce, well beyond int64, must still compare byte-for-byte.
	nonce, ok := new(big.Int).SetString("99999999999999999999999999999999", 10)
	if !ok {
		t.Fatal("bad nonce fixture")
	}
	token := buildToken(defaultTokenConfig(pki, data, nonce))

	if _, err := VerifyTimeStampResponse(token, baseOptions(pki, data, nonce)); err != nil {
		t.Fatalf("large nonce token rejected: %v", err)
	}
}

func TestRejectNonCriticalEKU(t *testing.T) {
	pki := newTestPKI()
	data, nonce := []byte("doc"), big.NewInt(7)

	tmpl := tsaLeafTemplate(big.NewInt(11), time.Now().Add(-time.Hour), time.Now().Add(time.Hour), nil, false)
	pki.leafCert = pki.mustIssueLeaf(tmpl)

	_, err := VerifyTimeStampResponse(buildToken(defaultTokenConfig(pki, data, nonce)), baseOptions(pki, data, nonce))
	if !errors.Is(err, ErrInvalidTSACertificate) {
		t.Fatalf("expected ErrInvalidTSACertificate for non-critical EKU, got %v", err)
	}
}

func TestRejectMixedEKU(t *testing.T) {
	pki := newTestPKI()
	data, nonce := []byte("doc"), big.NewInt(7)

	tmpl := tsaLeafTemplate(big.NewInt(12), time.Now().Add(-time.Hour), time.Now().Add(time.Hour),
		[]x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth, x509.ExtKeyUsageCodeSigning}, true)
	pki.leafCert = pki.mustIssueLeaf(tmpl)

	_, err := VerifyTimeStampResponse(buildToken(defaultTokenConfig(pki, data, nonce)), baseOptions(pki, data, nonce))
	if !errors.Is(err, ErrInvalidTSACertificate) {
		t.Fatalf("expected ErrInvalidTSACertificate for mixed EKU, got %v", err)
	}
}

func TestRejectMissingEKUExtension(t *testing.T) {
	pki := newTestPKI()
	data, nonce := []byte("doc"), big.NewInt(7)

	tmpl := tsaLeafTemplate(big.NewInt(13), time.Now().Add(-time.Hour), time.Now().Add(time.Hour), nil, true)
	tmpl.ExtraExtensions = nil // drop the EKU extension entirely
	pki.leafCert = pki.mustIssueLeaf(tmpl)

	_, err := VerifyTimeStampResponse(buildToken(defaultTokenConfig(pki, data, nonce)), baseOptions(pki, data, nonce))
	if !errors.Is(err, ErrInvalidTSACertificate) {
		t.Fatalf("expected ErrInvalidTSACertificate for missing EKU, got %v", err)
	}
}

func TestRejectStrippedNonce(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil) // token carries no nonce

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, big.NewInt(99)))
	if !errors.Is(err, ErrNonce) {
		t.Fatalf("expected ErrNonce for stripped nonce, got %v", err)
	}
}

func TestRejectMismatchedNonce(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, big.NewInt(1))

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, big.NewInt(2)))
	if !errors.Is(err, ErrNonce) {
		t.Fatalf("expected ErrNonce for mismatched nonce, got %v", err)
	}
}

func TestRejectSHA1ImprintDowngrade(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.hashAlgOID = oidDigestSHA1
	cfg.hashedMessage = digestData(crypto.SHA1, data)

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrDigestAlgorithm) {
		t.Fatalf("expected ErrDigestAlgorithm for SHA-1 imprint, got %v", err)
	}
}

func TestRejectMD5ImprintDowngrade(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.hashAlgOID = oidDigestMD5
	cfg.hashedMessage = make([]byte, 16)

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrDigestAlgorithm) {
		t.Fatalf("expected ErrDigestAlgorithm for MD5 imprint, got %v", err)
	}
}

func TestRejectTamperedImprintDigest(t *testing.T) {
	pki := newTestPKI()
	data := []byte("doc")
	cfg := defaultTokenConfig(pki, data, nil)
	cfg.hashedMessage = digestData(crypto.SHA256, []byte("different-document"))

	_, err := VerifyTimeStampResponse(buildToken(cfg), baseOptions(pki, data, nil))
	if !errors.Is(err, ErrMessageImprint) {
		t.Fatalf("expected ErrMessageImprint for tampered imprint, got %v", err)
	}
}

func TestRejectReplayAgainstOtherData(t *testing.T) {
	pki := newTestPKI()
	token := buildToken(defaultTokenConfig(pki, []byte("original"), nil))

	_, err := VerifyTimeStampResponse(token, baseOptions(pki, []byte("some-other-file"), nil))
	if !errors.Is(err, ErrMessageImprint) {
		t.Fatalf("expected ErrMessageImprint for cross-file replay, got %v", err)
	}
}
