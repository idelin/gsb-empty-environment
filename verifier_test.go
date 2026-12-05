package stirshaken_test

import (
	"crypto/x509"
	"encoding/asn1"
	"strings"
	"testing"
	"time"

	ss "formal.local/w06-72f8f163b9"
)

func validCall(now time.Time, ident string) *ss.Call {
	return &ss.Call{
		Identity: ident,
		From:     sipFrom(testOrigTN),
		To:       sipTo(testDestTN),
		Date:     sipDate(now),
	}
}

func TestVerifyFullFormHappyPath(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)

	claims := testClaims(now, ss.AttestFull, testOrigTN, testDestTN, testUUID)
	ident := fullIdentity(t, pki, claims, testX5U)
	res := verifyOK(t, v, validCall(now, ident))

	if res.Compact {
		t.Fatal("full form must report Compact=false")
	}
	if res.Claims.Attest != "A" || res.Claims.Orig.TN != testOrigTN || len(res.Claims.Dest.TN) != 1 || res.Claims.Dest.TN[0] != testDestTN {
		t.Fatalf("authenticated claims wrong: %+v", res.Claims)
	}
	if res.Leaf == nil || res.TNAuth == nil || res.Identity == nil {
		t.Fatal("result must carry leaf cert, TNAuthList and identity")
	}
	if res.Leaf.Subject.CommonName != "signer.stir.example.net" {
		t.Fatalf("leaf cert wrong: %s", res.Leaf.Subject.CommonName)
	}
}

func TestVerifyCompactFormSignVerify(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	signer := ss.NewIdentitySigner(pki.leafKey, testX5U)

	ident, err := signer.SignCompactIdentity(sipFrom(testOrigTN), sipTo(testDestTN), sipDate(now))
	if err != nil {
		t.Fatalf("sign compact: %v", err)
	}
	if !strings.Contains(ident, "..") {
		t.Fatalf("compact identity should contain empty payload segment: %s", ident)
	}

	v := newTestVerifier(t, pki, now)
	res := verifyOK(t, v, validCall(now, ident))
	if !res.Compact {
		t.Fatal("compact token must be flagged Compact=true")
	}
	if res.Claims.Iat != now.Unix() {
		t.Fatalf("compact iat = %d, want %d (from Date)", res.Claims.Iat, now.Unix())
	}
	if res.Claims.Orig.TN != testOrigTN || res.Claims.Dest.TN[0] != testDestTN {
		t.Fatalf("compact reconstructed claims wrong: %+v", res.Claims)
	}

	// RFC 8225 §7 fully compact "..<sig>" variant also round-trips.
	fullCompact, err := signer.SignFullyCompactIdentity(sipFrom(testOrigTN), sipTo(testDestTN), sipDate(now))
	if err != nil {
		t.Fatalf("sign fully compact: %v", err)
	}
	if !strings.HasPrefix(strings.SplitN(fullCompact, ";", 2)[0], "..") {
		t.Fatalf("fully compact token should start with '..': %s", fullCompact)
	}
	v2 := newTestVerifier(t, pki, now)
	res2 := verifyOK(t, v2, validCall(now, fullCompact))
	if !res2.Compact {
		t.Fatal("fully compact must be flagged")
	}
}

func TestES256TamperedSignatureRejected(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)

	tampered := mutateJWTSegment(t, ident, 2, 3) // flip signature segment
	verifyReject(t, v, validCall(now, tampered), ss.CodeSignatureInvalid, ss.ErrSignatureInvalid)

	// Tampering with the payload segment (a digit in the claims) breaks the
	// ES256 signing input and must be rejected before claims trust.
	payloadTampered := mutateJWTSegment(t, ident, 1, 4)
	verifyReject(t, v, validCall(now, payloadTampered), ss.CodeSignatureInvalid, ss.ErrSignatureInvalid)
}

func TestAlgNoneAndWeakAlgDowngradeRejected(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)

	for _, alg := range []string{"none", "HS256", "RS256", "ES384"} {
		t.Run("header-"+alg, func(t *testing.T) {
			ident := craftIdentity(t, map[string]any{
				"alg": alg, "typ": "passport", "ppt": "shaken", "x5u": testX5U,
			}, []byte(`{"attest":"A"}`), make([]byte, 64), "ES256", "shaken", testX5U)
			verifyReject(t, v, validCall(now, ident), ss.CodeUnsupportedAlgorithm, ss.ErrUnsupportedAlg)
		})
	}

	// The SIP alg parameter itself demanding none is rejected at parse time.
	ident := craftIdentity(t, map[string]any{
		"alg": "ES256", "typ": "passport", "ppt": "shaken", "x5u": testX5U,
	}, []byte(`{"attest":"A"}`), make([]byte, 64), "none", "shaken", testX5U)
	verifyReject(t, v, validCall(now, ident), ss.CodeUnsupportedAlgorithm, ss.ErrUnsupportedAlg)
}

func TestTNAuthRangeAuthorizationAndOverreach(t *testing.T) {
	now := fixedNow()

	// Range covering an interior number of the block.
	origMid := "8613800138050"
	rangeList := &ss.TNAuthList{Entries: []ss.TNEntry{
		{Kind: ss.EntryRange, Start: "8613800138000", Count: 100},
	}}
	pkiOK := newTestPKI(t, now, rangeList, []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	vOK := newTestVerifier(t, pkiOK, now)
	claims := testClaims(now, "A", origMid, testDestTN, testUUID)
	ident := fullIdentity(t, pkiOK, claims, testX5U)
	call := &ss.Call{Identity: ident, From: sipFrom(origMid), To: sipTo(testDestTN), Date: sipDate(now)}
	verifyOK(t, vOK, call)

	// Single-TN certificate does not authorize a different orig number.
	singleList := &ss.TNAuthList{Entries: []ss.TNEntry{
		{Kind: ss.EntryTN, TN: "8613800139999"},
	}}
	pkiBad := newTestPKI(t, now, singleList, []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	vBad := newTestVerifier(t, pkiBad, now)
	identBad := fullIdentity(t, pkiBad, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	verifyReject(t, vBad, validCall(now, identBad), ss.CodeTNAuthNotAuthorized, ss.ErrTNAuthNotAuthorized)

	// Range that excludes the asserted orig (越权签发).
	outRangeList := &ss.TNAuthList{Entries: []ss.TNEntry{
		{Kind: ss.EntryRange, Start: "8613800139000", Count: 100},
	}}
	pkiRangeBad := newTestPKI(t, now, outRangeList, []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	vRangeBad := newTestVerifier(t, pkiRangeBad, now)
	identRangeBad := fullIdentity(t, pkiRangeBad, testClaims(now, "A", testOrigTN, testDestTN, testUUID2), testX5U)
	verifyReject(t, vRangeBad, validCall(now, identRangeBad), ss.CodeTNAuthNotAuthorized, ss.ErrTNAuthNotAuthorized)
}

func TestDestinationGraftBlocked(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)

	// Legal PASSporT asserts dest.tn=[testDestTN]; attacker reuses it on a
	// call whose To is a different target (cross-call graft).
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	grafted := &ss.Call{Identity: ident, From: sipFrom(testOrigTN), To: sipTo(testGraftTN), Date: sipDate(now)}
	verifyReject(t, v, grafted, ss.CodeDestinationGraft, ss.ErrDestinationGraft)

	// Control: same token with the matching To is allowed.
	verifyOK(t, v, validCall(now, ident))

	// Origin mismatch (From spoofed relative to signed orig.tn).
	otherFrom := "8613800139999"
	origMismatch := &ss.Call{Identity: ident, From: sipFrom(otherFrom), To: sipTo(testDestTN), Date: sipDate(now)}
	verifyReject(t, v, origMismatch, ss.CodeNumberMismatch, ss.ErrNumberMismatch)
}

func TestFreshnessWindowExpired(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)

	old := now.Add(-120 * time.Second)
	ident := fullIdentity(t, pki, testClaims(old, "A", testOrigTN, testDestTN, testUUID), testX5U)
	call := &ss.Call{Identity: ident, From: sipFrom(testOrigTN), To: sipTo(testDestTN), Date: sipDate(old)}
	verifyReject(t, v, call, ss.CodeStaleTimestamp, ss.ErrStaleTimestamp)

	// Just inside the default ±60s window is accepted.
	recent := now.Add(-59 * time.Second)
	identRecent := fullIdentity(t, pki, testClaims(recent, "A", testOrigTN, testDestTN, testUUID2), testX5U)
	callRecent := &ss.Call{Identity: identRecent, From: sipFrom(testOrigTN), To: sipTo(testDestTN), Date: sipDate(recent)}
	verifyOK(t, v, callRecent)

	// Future iat beyond the window is also rejected.
	future := now.Add(120 * time.Second)
	identFuture := fullIdentity(t, pki, testClaims(future, "A", testOrigTN, testDestTN, "11111111-1111-4111-8111-111111111111"), testX5U)
	callFuture := &ss.Call{Identity: identFuture, From: sipFrom(testOrigTN), To: sipTo(testDestTN), Date: sipDate(future)}
	verifyReject(t, v, callFuture, ss.CodeStaleTimestamp, ss.ErrStaleTimestamp)
}

func TestDateSkewCheck(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)

	// iat fresh vs clock, but SIP Date is 120s away.
	v := newTestVerifier(t, pki, now)
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	skewed := &ss.Call{Identity: ident, From: sipFrom(testOrigTN), To: sipTo(testDestTN), Date: sipDate(now.Add(-120 * time.Second))}
	verifyReject(t, v, skewed, ss.CodeDateSkew, ss.ErrDateSkew)

	// A wider configured skew window accepts the same message.
	vWide := newTestVerifier(t, pki, now, func(c *ss.Config) {
		c.DateSkewWindow = 5 * time.Minute
	})
	verifyOK(t, vWide, skewed)
}

func TestOrigIDReplayBlocked(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	call := validCall(now, ident)

	verifyOK(t, v, call)
	// Exact re-delivery of the same PASSporT tuple is a truncated replay.
	verifyReject(t, v, call, ss.CodeReplay, ss.ErrReplay)

	// A different origid (new PASSporT for the same numbers/iat? iat same
	// second but distinct origid) is treated as a distinct token.
	ident2 := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID2), testX5U)
	verifyOK(t, v, validCall(now, ident2))
}

func TestMandatoryASegmentDowngrade(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	policy, err := ss.NewAttestationPolicy("8613800138") // prefix containing testOrigTN
	if err != nil {
		t.Fatalf("policy: %v", err)
	}

	t.Run("attest B rejected", func(t *testing.T) {
		v := newTestVerifier(t, pki, now, func(c *ss.Config) { c.Policy = policy })
		ident := fullIdentity(t, pki, testClaims(now, "B", testOrigTN, testDestTN, testUUID), testX5U)
		verifyReject(t, v, validCall(now, ident), ss.CodeAttestDowngrade, ss.ErrAttestDowngrade)
	})
	t.Run("attest C rejected", func(t *testing.T) {
		v := newTestVerifier(t, pki, now, func(c *ss.Config) { c.Policy = policy })
		ident := fullIdentity(t, pki, testClaims(now, "C", testOrigTN, testDestTN, testUUID2), testX5U)
		verifyReject(t, v, validCall(now, ident), ss.CodeAttestDowngrade, ss.ErrAttestDowngrade)
	})
	t.Run("no identity rejected as downgrade", func(t *testing.T) {
		v := newTestVerifier(t, pki, now, func(c *ss.Config) { c.Policy = policy })
		call := &ss.Call{From: sipFrom(testOrigTN), To: sipTo(testDestTN), Date: sipDate(now)}
		verifyReject(t, v, call, ss.CodeAttestDowngrade, ss.ErrAttestDowngrade)
	})
	t.Run("attest A allowed", func(t *testing.T) {
		v := newTestVerifier(t, pki, now, func(c *ss.Config) { c.Policy = policy })
		ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
		verifyOK(t, v, validCall(now, ident))
	})
	t.Run("B outside mandatory segment allowed", func(t *testing.T) {
		other := "8613700137000"
		otherList := &ss.TNAuthList{Entries: []ss.TNEntry{{Kind: ss.EntryTN, TN: other}}}
		pkiOther := newTestPKI(t, now, otherList, []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
		policyOther, err := ss.NewAttestationPolicy("9999999999")
		if err != nil {
			t.Fatal(err)
		}
		v := newTestVerifier(t, pkiOther, now, func(c *ss.Config) { c.Policy = policyOther })
		ident := fullIdentity(t, pkiOther, testClaims(now, "B", other, testDestTN, testUUID), testX5U)
		call := &ss.Call{Identity: ident, From: sipFrom(other), To: sipTo(testDestTN), Date: sipDate(now)}
		verifyOK(t, v, call)
	})
	t.Run("compact without attest on mandatory-A rejected", func(t *testing.T) {
		v := newTestVerifier(t, pki, now, func(c *ss.Config) { c.Policy = policy })
		signer := ss.NewIdentitySigner(pki.leafKey, testX5U)
		ident, err := signer.SignCompactIdentity(sipFrom(testOrigTN), sipTo(testDestTN), sipDate(now))
		if err != nil {
			t.Fatal(err)
		}
		verifyReject(t, v, validCall(now, ident), ss.CodeAttestDowngrade, ss.ErrAttestDowngrade)
	})
}

func TestMissingIdentityWithoutPolicy(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)
	call := &ss.Call{From: sipFrom(testOrigTN), To: sipTo(testDestTN), Date: sipDate(now)}
	verifyReject(t, v, call, ss.CodeIdentityMissing, ss.ErrIdentityMissing)
}

func TestUntrustedRootChainRejected(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now, func(c *ss.Config) {
		c.Roots = x509.NewCertPool() // no STI-PA root trusted
	})
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	verifyReject(t, v, validCall(now, ident), ss.CodeCertChain, ss.ErrCertChain)
}

func TestExpiredCertificateRejected(t *testing.T) {
	now := fixedNow()
	pki := newTestPKIWithValidity(t, now, defaultTNList(),
		[]x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U,
		now.Add(-48*time.Hour), now.Add(-time.Hour))
	v := newTestVerifier(t, pki, now)
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	verifyReject(t, v, validCall(now, ident), ss.CodeCertExpired, ss.ErrCertExpired)
}

func TestEKURejectionAndCustomAllowlist(t *testing.T) {
	now := fixedNow()

	// codeSigning-only EKU is not a STIR signing purpose.
	pkiBadEKU := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageCodeSigning}, testX5U)
	vBad := newTestVerifier(t, pkiBadEKU, now)
	ident := fullIdentity(t, pkiBadEKU, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	verifyReject(t, vBad, validCall(now, ident), ss.CodeEKUNotPermitted, ss.ErrEKUNotPermitted)

	// A leaf carrying only a custom STIR EKU OID is accepted when the
	// operator configures that OID.
	stirEKU := asn1.ObjectIdentifier{1, 3, 6, 1, 5, 5, 7, 3, 27}
	pkiCustom := newTestPKIWithUnknownEKU(t, now, defaultTNList(), stirEKU, testX5U)
	vDefault := newTestVerifier(t, pkiCustom, now)
	identCustom := fullIdentity(t, pkiCustom, testClaims(now, "A", testOrigTN, testDestTN, testUUID), testX5U)
	verifyReject(t, vDefault, validCall(now, identCustom), ss.CodeEKUNotPermitted, ss.ErrEKUNotPermitted)

	vAllowed := newTestVerifier(t, pkiCustom, now, func(c *ss.Config) {
		c.EKU = &ss.EKUConfig{ExtraAllowedEKU: []asn1.ObjectIdentifier{stirEKU}}
	})
	verifyOK(t, vAllowed, validCall(now, identCustom))
}

func TestInfoDomainAllowlistEnforced(t *testing.T) {
	now := fixedNow()
	evilX5U := "https://evil.example.com/x5u/leaf.pem"
	pkiEvil := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, evilX5U)
	v := newTestVerifier(t, pkiEvil, now) // allowlist only stir.example.net
	ident := fullIdentity(t, pkiEvil, testClaims(now, "A", testOrigTN, testDestTN, testUUID), evilX5U)
	verifyReject(t, v, validCall(now, ident), ss.CodeInfoDomainUntrusted, ss.ErrInfoDomainUntrusted)
}

func TestCertCacheMissRejected(t *testing.T) {
	now := fixedNow()
	pki := newTestPKI(t, now, defaultTNList(), []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	v := newTestVerifier(t, pki, now)
	otherURL := "https://stir.example.net/x5u/other-leaf.pem"
	ident := fullIdentity(t, pki, testClaims(now, "A", testOrigTN, testDestTN, testUUID), otherURL)
	verifyReject(t, v, validCall(now, ident), ss.CodeCertUnavailable, ss.ErrCertUnavailable)
}

// mutateJWTSegment flips one base64url character in segment index (0=header,
// 1=payload, 2=signature) of the JWS token inside an Identity header value.
func mutateJWTSegment(t *testing.T, identity string, segment, charIndex int) string {
	t.Helper()
	head, params, ok := strings.Cut(identity, ";")
	if !ok {
		t.Fatal("identity has no parameters suffix")
	}
	parts := strings.Split(head, ".")
	if segment >= len(parts) {
		t.Fatalf("segment %d out of range", segment)
	}
	seg := []byte(parts[segment])
	if charIndex >= len(seg) {
		charIndex = 0
	}
	candidates := []byte("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_")
	for _, c := range candidates {
		if c != seg[charIndex] {
			seg[charIndex] = c
			break
		}
	}
	parts[segment] = string(seg)
	return strings.Join(parts, ".") + ";" + params
}

func craftIdentity(t *testing.T, header map[string]any, payload []byte, sig []byte, paramAlg, paramPPT, info string) string {
	t.Helper()
	h := b64uJSON(t, header)
	p := b64u(t, payload)
	s := b64u(t, sig)
	return h + "." + p + "." + s + ";info=<" + info + ">;alg=" + paramAlg + ";ppt=" + paramPPT
}
