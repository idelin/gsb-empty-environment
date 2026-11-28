package crlmerge

import (
	"errors"
	"math/big"
	"testing"
	"time"
)

func serial(n int64) *big.Int { return big.NewInt(n) }

func verifyAndMergeForTest(t *testing.T, ca *testCA, baseDER, deltaDER []byte, now time.Time) *MergedCRL {
	t.Helper()
	base, err := ParseCRL(baseDER)
	if err != nil {
		t.Fatalf("parse base: %v", err)
	}
	if err := base.Verify(ca.cert, now); err != nil {
		t.Fatalf("verify base: %v", err)
	}
	delta, err := ParseCRL(deltaDER)
	if err != nil {
		t.Fatalf("parse delta: %v", err)
	}
	if err := delta.Verify(ca.cert, now); err != nil {
		t.Fatalf("verify delta: %v", err)
	}
	merged, err := Merge(base, delta)
	if err != nil {
		t.Fatalf("Merge: %v", err)
	}
	return merged
}

func TestValidBaseDeltaMergeAndHoldRelease(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	baseSpec := baseSpec(now)
	baseSpec.Entries = []crlEntrySpec{
		{Serial: serial(101), Time: now.Add(-2 * time.Hour), Reason: ReasonKeyCompromise},
		{Serial: serial(202), Time: now.Add(-90 * time.Minute), Reason: ReasonCertificateHold},
		{Serial: serial(303), Time: now.Add(-80 * time.Minute), Reason: ReasonSuperseded},
	}
	baseDER := buildCRL(t, ca, baseSpec)

	deltaEntries := []crlEntrySpec{
		// Legitimate release of a held certificate.
		{Serial: serial(202), Time: now.Add(-10 * time.Minute), Reason: ReasonRemoveFromCRL},
		// New permanent revocation introduced by the delta.
		{Serial: serial(404), Time: now.Add(-5 * time.Minute), Reason: ReasonCACompromise},
		// Held again in the delta.
		{Serial: serial(505), Time: now.Add(-4 * time.Minute), Reason: ReasonCertificateHold},
	}
	deltaDER := buildCRL(t, ca, deltaSpec(now, deltaEntries))

	merged := verifyAndMergeForTest(t, ca, baseDER, deltaDER, now)
	if len(merged.Violations) != 0 {
		t.Fatalf("unexpected violations: %+v", merged.Violations)
	}

	if e := merged.Lookup(serial(202)); e != nil {
		t.Fatalf("serial 202 should be released, got %+v", e)
	}
	if e := merged.Lookup(serial(101)); e == nil || e.Reason != ReasonKeyCompromise {
		t.Fatalf("serial 101 must stay keyCompromise, got %+v", e)
	}
	if e := merged.Lookup(serial(404)); e == nil || e.Reason != ReasonCACompromise {
		t.Fatalf("serial 404 should be revoked by delta, got %+v", e)
	}
	if e := merged.Lookup(serial(505)); e == nil || e.Reason != ReasonCertificateHold {
		t.Fatalf("serial 505 should be on hold, got %+v", e)
	}

	// Convenience wrapper must produce the same result.
	wrapped, err := VerifyAndMerge(baseDER, deltaDER, ca.cert, now)
	if err != nil {
		t.Fatalf("VerifyAndMerge: %v", err)
	}
	if wrapped.Lookup(serial(202)) != nil {
		t.Fatal("wrapper: serial 202 should be released")
	}
}

func TestIllegalRemoveFromCRLForPermanentRevocation(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	permanentReasons := []ReasonCode{
		ReasonKeyCompromise,
		ReasonCACompromise,
		ReasonSuperseded,
		ReasonCessationOfOperation,
		ReasonUnspecified,
	}
	for _, baseReason := range permanentReasons {
		baseSpec := baseSpec(now)
		baseSpec.Entries = []crlEntrySpec{
			{Serial: serial(700), Time: now.Add(-2 * time.Hour), Reason: baseReason},
		}
		baseDER := buildCRL(t, ca, baseSpec)

		deltaDER := buildCRL(t, ca, deltaSpec(now, []crlEntrySpec{
			{Serial: serial(700), Time: now.Add(-time.Minute), Reason: ReasonRemoveFromCRL},
		}))

		merged := verifyAndMergeForTest(t, ca, baseDER, deltaDER, now)
		if len(merged.Violations) != 1 {
			t.Fatalf("reason %d: want 1 violation, got %d", baseReason, len(merged.Violations))
		}
		v := merged.Violations[0]
		if v.SerialNumber.Cmp(serial(700)) != 0 || v.BaseReason != baseReason {
			t.Fatalf("reason %d: bad violation %+v", baseReason, v)
		}
		e := merged.Lookup(serial(700))
		if e == nil {
			t.Fatalf("reason %d: certificate must stay revoked", baseReason)
		}
		if e.Reason != baseReason {
			t.Fatalf("reason %d: revocation reason changed to %d", baseReason, e.Reason)
		}
	}
}

func TestRemoveFromCRLForAbsentSerialIsViolation(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseDER := buildCRL(t, ca, baseSpec(now))
	deltaDER := buildCRL(t, ca, deltaSpec(now, []crlEntrySpec{
		{Serial: serial(999), Time: now, Reason: ReasonRemoveFromCRL},
	}))

	merged := verifyAndMergeForTest(t, ca, baseDER, deltaDER, now)
	if len(merged.Violations) != 1 {
		t.Fatalf("want violation for absent serial, got %+v", merged.Violations)
	}
	if merged.Lookup(serial(999)) != nil {
		t.Fatal("absent serial must not be materialized as an entry")
	}
}

func TestRejectBaseNumberMismatch(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseDER := buildCRL(t, ca, baseSpec(now))

	spec := deltaSpec(now, nil)
	spec.BaseNumber = 11 // Base.cRLNumber (10) < Delta.baseCRLNumber (11)
	spec.Number = 12
	deltaDER := buildCRL(t, ca, spec)

	base, err := ParseCRL(baseDER)
	if err != nil {
		t.Fatal(err)
	}
	delta, err := ParseCRL(deltaDER)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Merge(base, delta); !errors.Is(err, ErrBaseNumberMismatch) {
		t.Fatalf("err = %v, want ErrBaseNumberMismatch", err)
	}
}

func TestRejectNumberRollback(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseDER := buildCRL(t, ca, baseSpec(now))

	spec := deltaSpec(now, nil)
	spec.Number = 10 // equal to Base.cRLNumber, must be strictly greater
	deltaDER := buildCRL(t, ca, spec)

	base, _ := ParseCRL(baseDER)
	delta, _ := ParseCRL(deltaDER)
	if _, err := Merge(base, delta); !errors.Is(err, ErrNumberRollback) {
		t.Fatalf("err = %v, want ErrNumberRollback", err)
	}
}

func TestRejectMergeWithNonDelta(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseDER := buildCRL(t, ca, baseSpec(now))
	base, _ := ParseCRL(baseDER)
	if _, err := Merge(base, base); !errors.Is(err, ErrNotDeltaCRL) {
		t.Fatalf("err = %v, want ErrNotDeltaCRL", err)
	}
}

func TestRejectIDPScopeMismatchOnMerge(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseSpec := baseSpec(now)
	baseDER := buildCRL(t, ca, baseSpec)

	deltaSpec := deltaSpec(now, nil)
	deltaSpec.IDP = &testIDP{FullNameURIs: []string{"http://crl.example.com/other.crl"}}
	deltaDER := buildCRL(t, ca, deltaSpec)

	base, _ := ParseCRL(baseDER)
	delta, _ := ParseCRL(deltaDER)
	if _, err := Merge(base, delta); !errors.Is(err, ErrIDPMismatch) {
		t.Fatalf("err = %v, want ErrIDPMismatch", err)
	}
}

func TestRejectAKIMismatchOnMerge(t *testing.T) {
	now := time.Now()
	ca1 := newTestCA(t, newECKey(t))
	ca2 := newTestCA(t, newECKey(t))

	baseDER := buildCRL(t, ca1, baseSpec(now))
	// Same DN/IDP content, different CA key -> different AKI.
	deltaDER := buildCRL(t, ca2, deltaSpec(now, nil))

	base, _ := ParseCRL(baseDER)
	delta, _ := ParseCRL(deltaDER)
	_, err := Merge(base, delta)
	if !errors.Is(err, ErrAKIMismatch) && !errors.Is(err, ErrIDPMismatch) {
		t.Fatalf("err = %v, want AKI/IDP mismatch", err)
	}
}

func TestDeltaOverwritesPermanentReason(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseSpec := baseSpec(now)
	baseSpec.Entries = []crlEntrySpec{
		{Serial: serial(808), Time: now.Add(-time.Hour), Reason: ReasonAffiliationChanged},
	}
	baseDER := buildCRL(t, ca, baseSpec)
	deltaDER := buildCRL(t, ca, deltaSpec(now, []crlEntrySpec{
		{Serial: serial(808), Time: now.Add(-time.Minute), Reason: ReasonKeyCompromise},
	}))

	merged := verifyAndMergeForTest(t, ca, baseDER, deltaDER, now)
	e := merged.Lookup(serial(808))
	if e == nil || e.Reason != ReasonKeyCompromise {
		t.Fatalf("delta reason must win, got %+v", e)
	}
}
