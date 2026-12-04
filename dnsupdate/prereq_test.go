package dnsupdate_test

import (
	"testing"

	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

// Form 1: CLASS=ANY, specific TYPE, no RDATA -> RRset exists.
func TestPrereqRRsetExistsValueIndependent(t *testing.T) {
	z := newTestZone()
	before := serialOf(z)

	// Existing RRset passes; a successful add bumps the serial.
	pass := []dnsupdate.RR{dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 0, nil)}
	add, err := dnsupdate.NewA("blog."+testZone, dnsupdate.ClassIN, 300, "192.0.2.20")
	if err != nil {
		t.Fatal(err)
	}
	if rc, _ := z.Apply(updateMsg(1, pass, []dnsupdate.RR{add})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("expected NOERROR, got rcode %d", rc)
	}
	if serialOf(z) != before+1 {
		t.Fatalf("serial not incremented: %d", serialOf(z))
	}

	// Missing RRset fails with NXRRSET and changes nothing.
	fail := []dnsupdate.RR{dnsupdate.NewRR("missing."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 0, nil)}
	rc, ix := z.Apply(updateMsg(2, fail, []dnsupdate.RR{add}))
	if rc != dnsupdate.RcodeNXRrset {
		t.Fatalf("expected NXRRSET, got %d", rc)
	}
	if ix != nil {
		t.Fatal("failed prerequisite must not produce IXFR")
	}
	if serialOf(z) != before+1 {
		t.Fatal("zone changed after failed prerequisite")
	}
}

// Form 2: CLASS=zone class with RDATA -> exact RRset match.
func TestPrereqRRsetExactMatch(t *testing.T) {
	z := newTestZone()
	ip1, err := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 0, "192.0.2.10")
	if err != nil {
		t.Fatal(err)
	}
	ip2, err := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 0, "192.0.2.11")
	if err != nil {
		t.Fatal(err)
	}
	ip3, err := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 0, "192.0.2.99")
	if err != nil {
		t.Fatal(err)
	}

	// Full exact set (both records) passes.
	rc, _ := z.Apply(updateMsg(1, []dnsupdate.RR{ip1, ip2}, nil))
	if rc != dnsupdate.RcodeNoError {
		t.Fatalf("exact-set prerequisite failed: rcode %d", rc)
	}

	// One extra record in the prerequisite set fails (existing set has 2,
	// prerequisite demands 3).
	rc, _ = z.Apply(updateMsg(2, []dnsupdate.RR{ip1, ip2, ip3}, nil))
	if rc != dnsupdate.RcodeNXRrset {
		t.Fatalf("extra prerequisite RR expected NXRRSET, got %d", rc)
	}

	// One missing record fails.
	rc, _ = z.Apply(updateMsg(3, []dnsupdate.RR{ip1}, nil))
	if rc != dnsupdate.RcodeNXRrset {
		t.Fatalf("partial prerequisite expected NXRRSET, got %d", rc)
	}

	// A wrong value fails even with the right cardinality.
	rc, _ = z.Apply(updateMsg(4, []dnsupdate.RR{ip1, ip3}, nil))
	if rc != dnsupdate.RcodeNXRrset {
		t.Fatalf("mismatched RDATA expected NXRRSET, got %d", rc)
	}
}

// Form 3: CLASS=NONE, specific TYPE -> RRset must not exist.
func TestPrereqRRsetNotExists(t *testing.T) {
	z := newTestZone()

	pass := []dnsupdate.RR{dnsupdate.NewRR("new."+testZone, dnsupdate.TypeA, dnsupdate.ClassNONE, 0, nil)}
	add, _ := dnsupdate.NewA("new."+testZone, dnsupdate.ClassIN, 300, "192.0.2.30")
	if rc, _ := z.Apply(updateMsg(1, pass, []dnsupdate.RR{add})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("expected NOERROR, got %d", rc)
	}

	fail := []dnsupdate.RR{dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassNONE, 0, nil)}
	rc, ix := z.Apply(updateMsg(2, fail, nil))
	if rc != dnsupdate.RcodeYXRrset {
		t.Fatalf("expected YXRRSET, got %d", rc)
	}
	if ix != nil {
		t.Fatal("YXRRSET must not produce IXFR")
	}
}

// Form 4: CLASS=ANY, TYPE=ANY -> name must be in use.
func TestPrereqNameInUse(t *testing.T) {
	z := newTestZone()

	pass := []dnsupdate.RR{dnsupdate.NewRR("note."+testZone, dnsupdate.TypeANY, dnsupdate.ClassANY, 0, nil)}
	if rc, _ := z.Apply(updateMsg(1, pass, nil)); rc != dnsupdate.RcodeNoError {
		t.Fatalf("expected NOERROR, got %d", rc)
	}

	fail := []dnsupdate.RR{dnsupdate.NewRR("ghost."+testZone, dnsupdate.TypeANY, dnsupdate.ClassANY, 0, nil)}
	rc, _ := z.Apply(updateMsg(2, fail, nil))
	if rc != dnsupdate.RcodeNXDomain {
		t.Fatalf("expected NXDOMAIN, got %d", rc)
	}
}

// Form 5: CLASS=NONE, TYPE=ANY -> name must not be in use.
func TestPrereqNameNotInUse(t *testing.T) {
	z := newTestZone()

	pass := []dnsupdate.RR{dnsupdate.NewRR("vacant."+testZone, dnsupdate.TypeANY, dnsupdate.ClassNONE, 0, nil)}
	add, _ := dnsupdate.NewA("vacant."+testZone, dnsupdate.ClassIN, 300, "192.0.2.40")
	if rc, _ := z.Apply(updateMsg(1, pass, []dnsupdate.RR{add})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("expected NOERROR, got %d", rc)
	}

	fail := []dnsupdate.RR{dnsupdate.NewRR("www."+testZone, dnsupdate.TypeANY, dnsupdate.ClassNONE, 0, nil)}
	rc, _ := z.Apply(updateMsg(2, fail, nil))
	if rc != dnsupdate.RcodeYXDomain {
		t.Fatalf("expected YXDOMAIN, got %d", rc)
	}
}

// Out-of-zone prerequisite names and malformed forms are rejected.
func TestPrereqMalformedAndNotZone(t *testing.T) {
	z := newTestZone()

	outOfZone := []dnsupdate.RR{dnsupdate.NewRR("www.other.net.", dnsupdate.TypeA, dnsupdate.ClassANY, 0, nil)}
	if rc, _ := z.Apply(updateMsg(1, outOfZone, nil)); rc != dnsupdate.RcodeNotZone {
		t.Fatalf("expected NOTZONE, got %d", rc)
	}

	// NONE class with RDATA is not a valid prerequisite form.
	bad := []dnsupdate.RR{dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassNONE, 0, []byte{1, 2, 3, 4})}
	if rc, _ := z.Apply(updateMsg(2, bad, nil)); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("expected FORMERR, got %d", rc)
	}
}
