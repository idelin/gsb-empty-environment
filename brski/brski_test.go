package brski_test

import (
	"bytes"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"formal.local/w04-940909e00a/brski"
)

// TestParseVoucher_ValidDocument checks the happy-path strict parse and the
// extracted field values.
func TestParseVoucher_ValidDocument(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 32)
	document := k.validRealtimeVoucher(nonce)

	voucher, err := brski.ParseVoucher(document)
	requireNoError(t, err)

	if voucher.Assertion != brski.AssertionVerified {
		t.Errorf("Assertion = %q, want %q", voucher.Assertion, brski.AssertionVerified)
	}
	if voucher.SerialNumber != idevSerial {
		t.Errorf("SerialNumber = %q, want %q", voucher.SerialNumber, idevSerial)
	}
	if !bytes.Equal(voucher.Nonce, nonce) {
		t.Error("parsed nonce does not match the encoded nonce")
	}
	if !bytes.Equal(voucher.IDEVIDIssuer, k.idevidCert.AuthorityKeyId) {
		t.Error("parsed idevid-issuer does not match the fixture AKI bytes")
	}
	if !bytes.Equal(voucher.PinnedDomainCert.Raw, k.domainRootCert.Raw) {
		t.Error("parsed pinned-domain-cert does not match the domain root certificate")
	}
	if !voucher.HasCreatedOn || !voucher.HasExpiresOn {
		t.Error("created-on/expires-on presence flags not set")
	}
	if !voucher.CreatedOn.Equal(fixedNow.Add(-time.Hour)) || !voucher.ExpiresOn.Equal(fixedNow.Add(time.Hour)) {
		t.Errorf("timestamps mismatch: created=%v expires=%v", voucher.CreatedOn, voucher.ExpiresOn)
	}
	if voucher.DomainRevocationChecks != brski.RevocationChecksEnabled {
		t.Errorf("revocation checks = %q, want enabled", voucher.DomainRevocationChecks)
	}
	if !bytes.Equal(voucher.RawJSON, document) {
		t.Error("RawJSON must retain the exact parsed document bytes")
	}
}

// TestParseVoucher_StrictRejections exercises every strict-parsing invariant.
func TestParseVoucher_StrictRejections(t *testing.T) {
	k := newKit(t)
	baseInner := k.baseVoucherInner()
	validDocument := wrapVoucherInner(baseInner)
	if _, err := brski.ParseVoucher(validDocument); err != nil {
		t.Fatalf("baseline raw document should parse: %v", err)
	}

	shortNonce := b64(bytes.Repeat([]byte{0x01}, 10))
	badPinnedBase64 := "@@@not-base64@@@"
	nonCertDER := b64([]byte("this is definitely not a certificate"))

	cases := []struct {
		name     string
		document []byte
		want     error
	}{
		{
			name:     "empty document",
			document: []byte("   "),
			want:     brski.ErrInvalidVoucher,
		},
		{
			name:     "invalid JSON",
			document: []byte(`{"ietf-voucher:voucher": {`),
			want:     brski.ErrInvalidVoucher,
		},
		{
			name:     "top level not an object",
			document: []byte(`[1,2,3]`),
			want:     brski.ErrInvalidVoucher,
		},
		{
			name:     "missing wrapper key",
			document: []byte(`{"created-on":"2026-01-01T00:00:00Z"}`),
			want:     brski.ErrUnknownField,
		},
		{
			name:     "unknown top-level key",
			document: []byte(`{"ietf-voucher:voucher":{}, "extra":1}`),
			want:     brski.ErrUnknownField,
		},
		{
			name:     "unknown voucher field",
			document: wrapVoucherInner(baseInner + `,"rogue-field":"x"`),
			want:     brski.ErrUnknownField,
		},
		{
			name:     "duplicate voucher key",
			document: wrapVoucherInner(baseInner + `,"assertion":"logged"`),
			want:     brski.ErrDuplicateKey,
		},
		{
			name:     "duplicate wrapper key",
			document: []byte(`{"ietf-voucher:voucher":{` + baseInner + `},"ietf-voucher:voucher":{` + baseInner + `}}`),
			want:     brski.ErrDuplicateKey,
		},
		{
			name:     "trailing garbage",
			document: append(append([]byte{}, validDocument...), []byte("GARBAGE")...),
			want:     brski.ErrTrailingData,
		},
		{
			name:     "trailing JSON value",
			document: append(append([]byte{}, validDocument...), []byte(` {"x":1}`)...),
			want:     brski.ErrTrailingData,
		},
		{
			name:     "bad assertion enum",
			document: wrapVoucherInner(stringsReplace(baseInner, `"assertion":"verified"`, `"assertion":"ultra-verified"`)),
			want:     brski.ErrBadAssertion,
		},
		{
			name:     "bad created-on timestamp",
			document: wrapVoucherInner(stringsReplace(baseInner, `"created-on":"2026-12-04T11:00:00Z"`, `"created-on":"last tuesday"`)),
			want:     brski.ErrBadTimestamp,
		},
		{
			name:     "bad expires-on timestamp",
			document: wrapVoucherInner(stringsReplace(baseInner, `"expires-on":"2026-12-04T13:00:00Z"`, `"expires-on":"2026/12/04 13:00"`)),
			want:     brski.ErrBadTimestamp,
		},
		{
			name:     "nonce shorter than 16 bytes",
			document: wrapVoucherInner(stringsReplace(baseInner, `"nonce":"`+b64(bytes.Repeat([]byte{0x5a}, 20))+`"`, `"nonce":"`+shortNonce+`"`)),
			want:     brski.ErrNonceTooShort,
		},
		{
			name:     "pinned cert bad base64",
			document: wrapVoucherInner(stringsReplace(baseInner, `"pinned-domain-cert":"`+b64(k.domainRootCert.Raw)+`"`, `"pinned-domain-cert":"`+badPinnedBase64+`"`)),
			want:     brski.ErrBadEncoding,
		},
		{
			name:     "pinned cert not DER X.509",
			document: wrapVoucherInner(stringsReplace(baseInner, `"pinned-domain-cert":"`+b64(k.domainRootCert.Raw)+`"`, `"pinned-domain-cert":"`+nonCertDER+`"`)),
			want:     brski.ErrBadCertificate,
		},
		{
			name:     "non-string serial-number",
			document: wrapVoucherInner(stringsReplace(baseInner, `"serial-number":"`+idevSerial+`"`, `"serial-number":6006006`)),
			want:     brski.ErrInvalidVoucher,
		},
		{
			name:     "missing assertion",
			document: wrapVoucherInner(stringsReplace(baseInner, `"assertion":"verified",`, ``)),
			want:     brski.ErrInvalidVoucher,
		},
		{
			name:     "missing pinned-domain-cert",
			document: wrapVoucherInner(stringsReplace(baseInner, `"pinned-domain-cert":"`+b64(k.domainRootCert.Raw)+`",`, ``)),
			want:     brski.ErrInvalidVoucher,
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := brski.ParseVoucher(tc.document)
			requireErrorIs(t, err, tc.want)
		})
	}
}

// TestVerify_RealtimeBootstrap is the happy path for a live BRSKI-style
// bootstrap: valid signature against the MASA anchor, matching IDevID
// serial/AKI, Registrar chain anchored by pinned-domain-cert and a matching
// fresh nonce.
func TestVerify_RealtimeBootstrap(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 32)
	document := k.validRealtimeVoucher(nonce)
	signature := k.signMASA(document)

	verifier := brski.New(k.masaCallback(), clockPolicy())
	report, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
	requireNoError(t, err)

	if report.Mode != brski.ModeRealtime {
		t.Errorf("Mode = %v, want ModeRealtime", report.Mode)
	}
	if report.Voucher.SerialNumber != idevSerial {
		t.Errorf("report voucher serial = %q", report.Voucher.SerialNumber)
	}
	if !report.Now.Equal(fixedNow) {
		t.Errorf("report.Now = %v, want %v", report.Now, fixedNow)
	}
}

// TestVerify_OfflineBootstrap covers the nonce-less offline path bounded by
// created-on/expires-on and an explicit assertion floor.
func TestVerify_OfflineBootstrap(t *testing.T) {
	k := newKit(t)
	policy := brski.Policy{
		Mode:         brski.ModeOffline,
		MinAssertion: brski.AssertionLogged,
		Now:          func() time.Time { return fixedNow },
	}
	document := k.voucherJSON(voucherOptions{
		Assertion:           brski.AssertionLogged,
		Serial:              idevSerial,
		IncludeIDEVIDIssuer: true,
		IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
		PinnedDER:           k.domainRootCert.Raw,
		IncludeNonce:        false,
		HasCreated:          true,
		Created:             fixedNow.Add(-30 * 24 * time.Hour),
		HasExpires:          true,
		Expires:             fixedNow.Add(30 * 24 * time.Hour),
		RevocationChecks:    string(brski.RevocationChecksEnabled),
	})
	signature := k.signMASA(document)

	verifier := brski.New(k.masaCallback(), policy)
	request := &brski.Request{
		VoucherJSON:    document,
		OuterSignature: signature,
		IDevID:         k.idevidCert,
		RegistrarChain: []*x509.Certificate{k.registrarCert, k.domainIntCert},
	}
	report, err := verifier.Verify(request)
	requireNoError(t, err)
	if len(report.Voucher.Nonce) != 0 {
		t.Errorf("offline voucher should have no nonce, got %d bytes", len(report.Voucher.Nonce))
	}
	if report.Mode != brski.ModeOffline {
		t.Errorf("Mode = %v, want ModeOffline", report.Mode)
	}
}

// TestVerify_SerialNumberMismatch rejects a voucher whose serial-number does
// not equal the presenting IDevID certificate serial.
func TestVerify_SerialNumberMismatch(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 20)
	document := k.voucherJSON(voucherOptions{
		Assertion:           brski.AssertionVerified,
		Serial:              "9999999",
		IncludeIDEVIDIssuer: true,
		IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
		PinnedDER:           k.domainRootCert.Raw,
		IncludeNonce:        true,
		Nonce:               nonce,
		HasCreated:          true,
		Created:             fixedNow.Add(-time.Hour),
		HasExpires:          true,
		Expires:             fixedNow.Add(time.Hour),
	})
	signature := k.signMASA(document)

	verifier := brski.New(k.masaCallback(), clockPolicy())
	_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
	requireErrorIs(t, err, brski.ErrSerialMismatch)
}

// TestVerify_SerialNumberHexAcceptance confirms hex/colon serial encodings
// of the same X.509 serial are accepted.
func TestVerify_SerialNumberHexAcceptance(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 16)
	hexSerial := fmt.Sprintf("%02X", k.idevidCert.SerialNumber.Bytes())
	document := k.validRealtimeVoucher(nonce)
	document = bytesReplace(document, []byte(`"`+idevSerial+`"`), []byte(`"`+hexSerial+`"`), 1)
	signature := k.signMASA(document)

	verifier := brski.New(k.masaCallback(), clockPolicy())
	_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
	requireNoError(t, err)
}

// TestVerify_IDevIDIssuerMismatch covers both a wrong AKI value and the
// alternative full-DER AKI encoding accepted by the matcher.
func TestVerify_IDevIDIssuerMismatch(t *testing.T) {
	t.Run("wrong AKI bytes rejected", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 16)
		document := k.voucherJSON(voucherOptions{
			Assertion:           brski.AssertionVerified,
			Serial:              idevSerial,
			IncludeIDEVIDIssuer: true,
			IDEVIDIssuerBinary:  randomBytes(t, 20),
			PinnedDER:           k.domainRootCert.Raw,
			IncludeNonce:        true,
			Nonce:               nonce,
			HasCreated:          true,
			Created:             fixedNow.Add(-time.Hour),
			HasExpires:          true,
			Expires:             fixedNow.Add(time.Hour),
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
		requireErrorIs(t, err, brski.ErrIssuerMismatch)
	})

	t.Run("full DER AKI extnValue accepted", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 16)
		document := k.voucherJSON(voucherOptions{
			Assertion:           brski.AssertionVerified,
			Serial:              idevSerial,
			IncludeIDEVIDIssuer: true,
			IDEVIDIssuerBinary:  akiExtensionValue(k.idevidCert),
			PinnedDER:           k.domainRootCert.Raw,
			IncludeNonce:        true,
			Nonce:               nonce,
			HasCreated:          true,
			Created:             fixedNow.Add(-time.Hour),
			HasExpires:          true,
			Expires:             fixedNow.Add(time.Hour),
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
		requireNoError(t, err)
	})
}

// TestVerify_DomainAnchorMismatch blocks both a voucher pinning an evil
// anchor and a forged Registrar chain not belonging to the pinned domain.
func TestVerify_DomainAnchorMismatch(t *testing.T) {
	t.Run("voucher pins evil anchor, chain is legitimate", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 24)
		document := k.voucherJSON(voucherOptions{
			Assertion:           brski.AssertionVerified,
			Serial:              idevSerial,
			IncludeIDEVIDIssuer: true,
			IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
			PinnedDER:           k.evilRootCert.Raw,
			IncludeNonce:        true,
			Nonce:               nonce,
			HasCreated:          true,
			Created:             fixedNow.Add(-time.Hour),
			HasExpires:          true,
			Expires:             fixedNow.Add(time.Hour),
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		request := k.realtimeRequest(document, signature, nonce)
		_, err := verifier.Verify(request)
		requireErrorIs(t, err, brski.ErrDomainAnchorMismatch)
	})

	t.Run("forged registrar chain under legitimate pinned anchor", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 24)
		document := k.validRealtimeVoucher(nonce)
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		request := k.realtimeRequest(document, signature, nonce)
		request.RegistrarChain = []*x509.Certificate{k.evilRegistrarCert}
		_, err := verifier.Verify(request)
		requireErrorIs(t, err, brski.ErrDomainAnchorMismatch)
	})

	t.Run("TLS state helper accepts the legitimate chain", func(t *testing.T) {
		k := newKit(t)
		state := &tls.ConnectionState{PeerCertificates: []*x509.Certificate{k.registrarCert, k.domainIntCert}}
		if err := brski.VerifyRegistrarTLSState(k.domainRootCert, state, fixedNow); err != nil {
			t.Fatalf("VerifyRegistrarTLSState: %v", err)
		}
		badState := &tls.ConnectionState{PeerCertificates: []*x509.Certificate{k.evilRegistrarCert}}
		err := brski.VerifyRegistrarTLSState(k.domainRootCert, badState, fixedNow)
		requireErrorIs(t, err, brski.ErrDomainAnchorMismatch)
	})
}

// TestVerify_NonceReplay ensures a consumed nonce/voucher cannot be accepted
// a second time through the shared single-use store.
func TestVerify_NonceReplay(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 32)
	document := k.validRealtimeVoucher(nonce)
	signature := k.signMASA(document)

	store := brski.NewMemoryNonceStore()
	policy := clockPolicy()
	policy.NonceStore = store
	verifier := brski.New(k.masaCallback(), policy)
	request := k.realtimeRequest(document, signature, nonce)

	if _, err := verifier.Verify(request); err != nil {
		t.Fatalf("first verification should succeed: %v", err)
	}
	if store.Len() != 1 {
		t.Fatalf("store length = %d, want 1 consumed nonce", store.Len())
	}

	_, err := verifier.Verify(request)
	requireErrorIs(t, err, brski.ErrNonceReplay)

	// A fresh store (e.g. a different host instance) accepts the same
	// authentic voucher once more only if the Pledge presents the same nonce;
	// the replay protection is the store's single-use guarantee.
	freshVerifier := brski.New(k.masaCallback(), clockPolicy())
	if _, err := freshVerifier.Verify(k.realtimeRequest(document, signature, nonce)); err != nil {
		t.Fatalf("verifier with fresh store should accept once: %v", err)
	}
}

// TestVerify_NonceMismatch rejects a voucher nonce that does not match the
// Pledge's current session random value.
func TestVerify_NonceMismatch(t *testing.T) {
	k := newKit(t)
	voucherNonce := randomBytes(t, 32)
	sessionNonce := randomBytes(t, 32)
	document := k.validRealtimeVoucher(voucherNonce)
	signature := k.signMASA(document)

	verifier := brski.New(k.masaCallback(), clockPolicy())
	_, err := verifier.Verify(k.realtimeRequest(document, signature, sessionNonce))
	requireErrorIs(t, err, brski.ErrNonceMismatch)

	t.Run("short session nonce is an invalid request", func(t *testing.T) {
		short := randomBytes(t, 8)
		_, err := verifier.Verify(k.realtimeRequest(document, signature, short))
		requireErrorIs(t, err, brski.ErrInvalidRequest)
	})
}

// TestVerify_NonceLessDowngrade confirms the real-time policy refuses a
// nonce-less offline voucher, and that a voucher with neither nonce nor
// expires-on is rejected for missing freshness coverage.
func TestVerify_NonceLessDowngrade(t *testing.T) {
	k := newKit(t)

	t.Run("nonce-less voucher with expiry rejected in realtime mode", func(t *testing.T) {
		document := k.voucherJSON(voucherOptions{
			Assertion:           brski.AssertionVerified,
			Serial:              idevSerial,
			IncludeIDEVIDIssuer: true,
			IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
			PinnedDER:           k.domainRootCert.Raw,
			IncludeNonce:        false,
			HasCreated:          true,
			Created:             fixedNow.Add(-time.Hour),
			HasExpires:          true,
			Expires:             fixedNow.Add(time.Hour),
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		request := k.realtimeRequest(document, signature, randomBytes(t, 20))
		_, err := verifier.Verify(request)
		requireErrorIs(t, err, brski.ErrNonceRequired)
	})

	t.Run("no nonce and no expires-on rejected", func(t *testing.T) {
		document := k.voucherJSON(voucherOptions{
			Assertion:           brski.AssertionVerified,
			Serial:              idevSerial,
			IncludeIDEVIDIssuer: true,
			IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
			PinnedDER:           k.domainRootCert.Raw,
			IncludeNonce:        false,
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		request := k.realtimeRequest(document, signature, randomBytes(t, 20))
		_, err := verifier.Verify(request)
		requireErrorIs(t, err, brski.ErrFreshnessMissing)
	})
}

// TestVerify_ExpiredVoucher checks the strict window created-on <= now <
// expires-on, including the exact-expiry boundary and future created-on.
func TestVerify_ExpiredVoucher(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 16)

	t.Run("expires in the past", func(t *testing.T) {
		document := k.voucherJSON(voucherOptions{
			Assertion: brski.AssertionVerified, Serial: idevSerial,
			IncludeIDEVIDIssuer: true, IDEVIDIssuerBinary: k.idevidCert.AuthorityKeyId,
			PinnedDER: k.domainRootCert.Raw, IncludeNonce: true, Nonce: nonce,
			HasCreated: true, Created: fixedNow.Add(-2 * time.Hour),
			HasExpires: true, Expires: fixedNow.Add(-time.Minute),
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
		requireErrorIs(t, err, brski.ErrExpired)
	})

	t.Run("expires exactly at verification time is expired", func(t *testing.T) {
		document := k.voucherJSON(voucherOptions{
			Assertion: brski.AssertionVerified, Serial: idevSerial,
			IncludeIDEVIDIssuer: true, IDEVIDIssuerBinary: k.idevidCert.AuthorityKeyId,
			PinnedDER: k.domainRootCert.Raw, IncludeNonce: true, Nonce: nonce,
			HasCreated: true, Created: fixedNow.Add(-time.Hour),
			HasExpires: true, Expires: fixedNow,
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
		requireErrorIs(t, err, brski.ErrExpired)
	})

	t.Run("created-on in the future is not yet valid", func(t *testing.T) {
		document := k.voucherJSON(voucherOptions{
			Assertion: brski.AssertionVerified, Serial: idevSerial,
			IncludeIDEVIDIssuer: true, IDEVIDIssuerBinary: k.idevidCert.AuthorityKeyId,
			PinnedDER: k.domainRootCert.Raw, IncludeNonce: true, Nonce: nonce,
			HasCreated: true, Created: fixedNow.Add(time.Hour),
			HasExpires: true, Expires: fixedNow.Add(2 * time.Hour),
		})
		signature := k.signMASA(document)
		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
		requireErrorIs(t, err, brski.ErrNotYetValid)
	})
}

// TestVerify_AssertionLevelPolicy table-drives the minimum assurance floor.
func TestVerify_AssertionLevelPolicy(t *testing.T) {
	cases := []struct {
		name    string
		minimum brski.Assertion
		voucher brski.Assertion
		wantErr error
	}{
		{name: "verified meets verified", minimum: brski.AssertionVerified, voucher: brski.AssertionVerified},
		{name: "logged meets logged", minimum: brski.AssertionLogged, voucher: brski.AssertionLogged},
		{name: "proximity meets proximity", minimum: brski.AssertionProximity, voucher: brski.AssertionProximity},
		{name: "logged below verified", minimum: brski.AssertionVerified, voucher: brski.AssertionLogged, wantErr: brski.ErrAssertionTooLow},
		{name: "proximity below verified", minimum: brski.AssertionVerified, voucher: brski.AssertionProximity, wantErr: brski.ErrAssertionTooLow},
		{name: "proximity below logged", minimum: brski.AssertionLogged, voucher: brski.AssertionProximity, wantErr: brski.ErrAssertionTooLow},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			k := newKit(t)
			nonce := randomBytes(t, 16)
			document := k.voucherJSON(voucherOptions{
				Assertion:           tc.voucher,
				Serial:              idevSerial,
				IncludeIDEVIDIssuer: true,
				IDEVIDIssuerBinary:  k.idevidCert.AuthorityKeyId,
				PinnedDER:           k.domainRootCert.Raw,
				IncludeNonce:        true,
				Nonce:               nonce,
				HasCreated:          true,
				Created:             fixedNow.Add(-time.Hour),
				HasExpires:          true,
				Expires:             fixedNow.Add(time.Hour),
			})
			signature := k.signMASA(document)
			policy := clockPolicy()
			policy.MinAssertion = tc.minimum
			verifier := brski.New(k.masaCallback(), policy)
			_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
			if tc.wantErr == nil {
				requireNoError(t, err)
			} else {
				requireErrorIs(t, err, tc.wantErr)
			}
		})
	}
}

// TestVerify_OuterSignatureAnchor proves the callback is the MASA trust
// boundary: signatures from an untrusted key or over different bytes fail.
func TestVerify_OuterSignatureAnchor(t *testing.T) {
	t.Run("signed by untrusted MASA key", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 16)
		document := k.validRealtimeVoucher(nonce)
		rogueKey := mustECDSAKey(t)
		signature := signWithKey(t, rogueKey, document)

		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(document, signature, nonce))
		requireErrorIs(t, err, brski.ErrSignature)
	})

	t.Run("signature covers different voucher bytes", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 16)
		signedDocument := k.validRealtimeVoucher(nonce)
		otherDocument := k.validRealtimeVoucher(randomBytes(t, 16))
		signature := k.signMASA(signedDocument)

		verifier := brski.New(k.masaCallback(), clockPolicy())
		_, err := verifier.Verify(k.realtimeRequest(otherDocument, signature, nonce))
		requireErrorIs(t, err, brski.ErrSignature)
	})

	t.Run("missing callback is a request error", func(t *testing.T) {
		k := newKit(t)
		nonce := randomBytes(t, 16)
		document := k.validRealtimeVoucher(nonce)
		verifier := &brski.Verifier{Policy: clockPolicy()}
		_, err := verifier.Verify(k.realtimeRequest(document, k.signMASA(document), nonce))
		requireErrorIs(t, err, brski.ErrInvalidRequest)
	})
}

// TestVerify_RequestValidation checks required inputs.
func TestVerify_RequestValidation(t *testing.T) {
	k := newKit(t)
	verifier := brski.New(k.masaCallback(), clockPolicy())
	nonce := randomBytes(t, 16)
	document := k.validRealtimeVoucher(nonce)
	signature := k.signMASA(document)
	valid := k.realtimeRequest(document, signature, nonce)

	cases := []struct {
		name    string
		mutate  func(*brski.Request)
		wantErr error
	}{
		{name: "nil request", mutate: func(r *brski.Request) {}, wantErr: brski.ErrInvalidRequest},
		{name: "empty JSON", mutate: func(r *brski.Request) { r.VoucherJSON = nil }, wantErr: brski.ErrInvalidRequest},
		{name: "nil IDevID", mutate: func(r *brski.Request) { r.IDevID = nil }, wantErr: brski.ErrInvalidRequest},
		{name: "empty chain", mutate: func(r *brski.Request) { r.RegistrarChain = nil }, wantErr: brski.ErrInvalidRequest},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			var request *brski.Request
			if tc.name != "nil request" {
				requestCopy := *valid
				request = &requestCopy
				tc.mutate(request)
			}
			_, err := verifier.Verify(request)
			requireErrorIs(t, err, tc.wantErr)
		})
	}
}

// TestMemoryNonceStore_SingleUse verifies atomic consume semantics and
// concurrent single-winner behavior (run with -race in CI).
func TestMemoryNonceStore_SingleUse(t *testing.T) {
	store := brski.NewMemoryNonceStore()
	nonce := []byte("0123456789abcdef")

	if err := store.Consume(nonce); err != nil {
		t.Fatalf("first consume: %v", err)
	}
	requireErrorIs(t, store.Consume(nonce), brski.ErrNonceReplay)
	if err := store.Consume([]byte("fedcba9876543210")); err != nil {
		t.Fatalf("different nonce should consume: %v", err)
	}

	const goroutines = 64
	var wg sync.WaitGroup
	results := make(chan error, goroutines)
	shared := []byte("concurrent-nonce-000000000001")
	for i := 0; i < goroutines; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			results <- store.Consume(shared)
		}()
	}
	wg.Wait()
	close(results)

	successes, replays := 0, 0
	for err := range results {
		switch {
		case err == nil:
			successes++
		case errors.Is(err, brski.ErrNonceReplay):
			replays++
		default:
			t.Fatalf("unexpected consume error: %v", err)
		}
	}
	if successes != 1 || replays != goroutines-1 {
		t.Fatalf("consume outcomes: success=%d replay=%d, want 1 and %d", successes, replays, goroutines-1)
	}
}

// TestAssertionRank documents the assurance ordering used by policy checks.
func TestAssertionRank(t *testing.T) {
	if brski.AssertionVerified.Rank() <= brski.AssertionLogged.Rank() ||
		brski.AssertionLogged.Rank() <= brski.AssertionProximity.Rank() {
		t.Fatal("assertion ranks must be ordered verified > logged > proximity")
	}
	if !brski.AssertionProximity.AtLeast(brski.AssertionProximity) {
		t.Fatal("an assertion must satisfy its own minimum")
	}
	if brski.AssertionLogged.AtLeast(brski.AssertionVerified) {
		t.Fatal("logged must not satisfy a verified minimum")
	}
}

// TestVerifyVoucherConvenience exercises the one-shot package entry point
// and the MemoryNonceStore.Reset helper.
func TestVerifyVoucherConvenience(t *testing.T) {
	k := newKit(t)
	nonce := randomBytes(t, 16)
	document := k.validRealtimeVoucher(nonce)
	signature := k.signMASA(document)

	report, err := brski.VerifyVoucher(k.realtimeRequest(document, signature, nonce), k.masaCallback(), clockPolicy())
	requireNoError(t, err)
	if report.Voucher == nil {
		t.Fatal("expected voucher in report")
	}

	store := brski.NewMemoryNonceStore()
	if err := store.Consume(nonce); err != nil {
		t.Fatalf("consume: %v", err)
	}
	store.Reset()
	if store.Len() != 0 {
		t.Fatalf("after Reset Len = %d, want 0", store.Len())
	}
	if err := store.Consume(nonce); err != nil {
		t.Fatalf("nonce should be consumable after Reset: %v", err)
	}
}

// stringsReplace is a small test helper avoiding an extra strings import in
// the main test file signature noise.
func stringsReplace(input, old, replacement string) string {
	return string(bytesReplace([]byte(input), []byte(old), []byte(replacement), 1))
}

func bytesReplace(input, old, replacement []byte, limit int) []byte {
	return bytes.Replace(input, old, replacement, limit)
}
