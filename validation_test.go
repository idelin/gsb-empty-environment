package flowspec

import "testing"

func buildRIB(t *testing.T) *RIB {
	t.Helper()
	rib := NewRIB()
	must := func(cidr string, as uint32) {
		if err := rib.Add(UniRoute{Prefix: MustPrefix(cidr), OriginAS: as}); err != nil {
			t.Fatal(err)
		}
	}
	must("10.0.0.0/8", 65001)
	must("10.1.0.0/16", 65001)
	return rib
}

func TestValidateRejectsMissingDstPrefix(t *testing.T) {
	v := NewValidator(NewRIB())
	rule := NewRule(AFIIPv4, 65001,
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	)
	res := v.Validate(rule)
	if res.Valid || res.Reason != ReasonNoDstPrefix {
		t.Fatalf("want no-dst-prefix rejection, got %+v", res)
	}
}

func TestValidateRejectsNoRoute(t *testing.T) {
	v := NewValidator(NewRIB())
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("203.0.113.0/24")),
	)
	res := v.Validate(rule)
	if res.Valid || res.Reason != ReasonNoRoute {
		t.Fatalf("want no-route rejection, got %+v", res)
	}
}

func TestValidateCoveringASMismatch(t *testing.T) {
	rib := buildRIB(t)
	v := NewValidator(rib)
	// Origin 65099 does not own 10.0.0.0/8 (origin 65001).
	rule := NewRule(AFIIPv4, 65099,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.2.0.0/24")),
	)
	res := v.Validate(rule)
	if res.Valid || res.Reason != ReasonCoveringAS {
		t.Fatalf("want covering AS mismatch, got %+v", res)
	}
}

func TestValidateMoreSpecificASMismatchBlocksMaliciousRule(t *testing.T) {
	rib := buildRIB(t)
	// Attacker announces a more-specific of the target with a foreign AS.
	if err := rib.Add(UniRoute{
		Prefix:   MustPrefix("10.1.5.0/24"),
		OriginAS: 65099,
	}); err != nil {
		t.Fatal(err)
	}
	v := NewValidator(rib)

	// Broad discard rule for 10.0.0.0/8 originated by the "legitimate" AS:
	// must still be rejected because a more-specific belongs to another AS.
	malicious := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("drop-all")
	res := v.Validate(malicious)
	if res.Valid {
		t.Fatal("malicious broad rule must be rejected due to more-specific AS")
	}
	if res.Reason != ReasonMoreSpecificAS || res.Conflicting == nil {
		t.Fatalf("want more-specific mismatch with offending route, got %+v", res)
	}
	if res.Conflicting.OriginAS != 65099 {
		t.Fatalf("conflict route origin = %d, want 65099", res.Conflicting.OriginAS)
	}
}

func TestValidateAcceptsConsistentOrigins(t *testing.T) {
	rib := buildRIB(t)
	v := NewValidator(rib)
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/16")),
		ScalarComponent(TypeDstPort, Eq(Scalar(80, 2))),
	)
	if res := v.Validate(rule); !res.Valid {
		t.Fatalf("consistent-origin rule should validate, got %+v", res)
	}
}

func TestIncrementalRevalidation(t *testing.T) {
	rib := buildRIB(t)
	v := NewValidator(rib)
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8")),
	).WithID("broad")

	first := v.Check(rule)
	if !first.Valid {
		t.Fatalf("initial validation should pass, got %+v", first)
	}
	genBefore := rib.Version()

	// Inject a foreign-AS more-specific: the previously valid rule must flip.
	if err := rib.Add(UniRoute{
		Prefix:   MustPrefix("10.9.9.0/24"),
		OriginAS: 65077,
	}); err != nil {
		t.Fatal(err)
	}
	if rib.Version() == genBefore {
		t.Fatal("RIB version must increase after add")
	}

	affected := v.AffectedBy(MustPrefix("10.9.9.0/24"))
	if len(affected) != 1 || affected[0] != "broad" {
		t.Fatalf("affected rules = %v, want [broad]", affected)
	}

	transitions := v.RevalidateAll()
	if len(transitions) != 1 || transitions[0].RuleID != "broad" {
		t.Fatalf("transitions = %+v, want single broad flip", transitions)
	}
	if transitions[0].After.Valid ||
		transitions[0].After.Reason != ReasonMoreSpecificAS {
		t.Fatalf("want flip to more-specific mismatch, got %+v", transitions[0].After)
	}

	// Remove the offending route: revalidation must restore validity.
	if !rib.Delete(MustPrefix("10.9.9.0/24")) {
		t.Fatal("expected route deletion")
	}
	again := v.Revalidate(rule)
	if !again.Valid {
		t.Fatalf("rule should become valid again, got %+v", again)
	}
}

func TestRIBLongestPrefixMatch(t *testing.T) {
	rib := buildRIB(t)
	route, ok := rib.LPM(mustAddr("10.1.7.9"))
	if !ok || !route.Prefix.Contains(mustAddr("10.1.7.9")) {
		t.Fatalf("LPM failed: %+v ok=%v", route, ok)
	}
	if route.OriginAS != 65001 {
		t.Fatalf("LPM origin = %d", route.OriginAS)
	}
	if _, ok := rib.Exact(MustPrefix("10.1.0.0/16")); !ok {
		t.Fatal("exact lookup of installed prefix failed")
	}
	more := rib.MoreSpecific(MustPrefix("10.0.0.0/8"))
	if len(more) != 1 || more[0].Prefix.String() != "10.1.0.0/16" {
		t.Fatalf("more-specific = %+v, want only 10.1.0.0/16", more)
	}
}

func TestAnonymousRulesDoNotCollide(t *testing.T) {
	rib := buildRIB(t)
	v := NewValidator(rib)

	good := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/16")))
	bad := NewRule(AFIIPv4, 65099,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.1.0.0/16")))

	if !v.Check(good).Valid {
		t.Fatal("anonymous valid rule should pass")
	}
	if v.Check(bad).Valid {
		t.Fatal("anonymous foreign-AS rule should fail and not overwrite cache")
	}
	// Repeated Check on an unchanged RIB must remain stable for both.
	if !v.Check(good).Valid || v.Check(bad).Valid {
		t.Fatal("anonymous rule cache became inconsistent")
	}
}

func TestCheckMemoisesUntilRIBChanges(t *testing.T) {
	rib := buildRIB(t)
	v := NewValidator(rib)
	rule := NewRule(AFIIPv4, 65001,
		PrefixComponent(TypeDstPrefix, MustPrefix("10.0.0.0/8"))).WithID("memo")
	first := v.Check(rule)
	second := v.Check(rule)
	if !first.Valid || !second.Valid {
		t.Fatal("rule should validate on a clean RIB")
	}
	if err := rib.Add(UniRoute{Prefix: MustPrefix("10.4.4.0/24"), OriginAS: 65077}); err != nil {
		t.Fatal(err)
	}
	if v.Check(rule).Valid {
		t.Fatal("fresh RIB generation must invalidate the cached result")
	}
}
