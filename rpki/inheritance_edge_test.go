package rpki

import (
	"errors"
	"testing"
)

func TestROAFamilyMissingOnEE(t *testing.T) {
	// EE only authorizes IPv4, but the ROA claims an IPv6 prefix.
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8", "2001:db8::/32"},
		[]string{"10.10.0.0/16"}, false)

	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{
		roaPrefix("2001:db8:1::/48"),
	}), ee, eeKey)

	if _, err := NewValidator().VerifyROA(signed, ca); !errors.Is(err, ErrROAUnauthorized) {
		t.Fatalf("expected ErrROAUnauthorized for missing family on EE, got %v", err)
	}
}

func TestEmptySetSubsetSemantics(t *testing.T) {
	empty := NewIPSet(AFIIPv4)
	nonEmpty := NewIPSet(AFIIPv4)
	mustAdd(t, nonEmpty, "10.0.0.0/8")

	// An empty ROA set is vacuously a subset, but a non-empty set is never a
	// subset of an empty authorization.
	if !empty.SubsetOf(nonEmpty) {
		t.Fatal("empty set should be a subset of any set")
	}
	if nonEmpty.SubsetOf(empty) {
		t.Fatal("non-empty set must not be a subset of an empty set")
	}
	if empty.ProperSubsetOf(empty) {
		t.Fatal("empty set must not be a proper subset of itself")
	}
}

func TestCrossAFIContainment(t *testing.T) {
	v4 := NewIPSet(AFIIPv4)
	v6 := NewIPSet(AFIIPv6)
	mustAdd(t, v4, "10.0.0.0/8")
	mustAdd(t, v6, "2001:db8::/32")
	if v4.SubsetOf(v6) || v6.SubsetOf(v4) {
		t.Fatal("different address families can never be subsets")
	}
}
