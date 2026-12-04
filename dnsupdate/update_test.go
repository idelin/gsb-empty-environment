package dnsupdate_test

import (
	"testing"

	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

// Deleting an apex RRset must never remove SOA or the NS RRset.
func TestApexDeleteRRsetProtection(t *testing.T) {
	z := newTestZone()
	before := serialOf(z)

	delSOA := []dnsupdate.RR{dnsupdate.NewRR(testZone, dnsupdate.TypeSOA, dnsupdate.ClassANY, 0, nil)}
	if rc, _ := z.Apply(updateMsg(1, nil, delSOA)); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset(testZone, dnsupdate.TypeSOA); len(got) != 1 {
		t.Fatalf("apex SOA must survive, got %d records", len(got))
	}

	delNS := []dnsupdate.RR{dnsupdate.NewRR(testZone, dnsupdate.TypeNS, dnsupdate.ClassANY, 0, nil)}
	if rc, _ := z.Apply(updateMsg(2, nil, delNS)); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset(testZone, dnsupdate.TypeNS); len(got) != 2 {
		t.Fatalf("apex NS RRset must survive, got %d", len(got))
	}

	// Nothing changed: no serial increment and no history entry.
	if serialOf(z) != before {
		t.Fatalf("serial changed on no-op: %d", serialOf(z))
	}
	if len(z.IXFRHistory()) != 0 {
		t.Fatal("no-op transaction must not record IXFR")
	}
}

// Deleting all records at a name must keep apex SOA and every apex NS.
func TestApexDeleteAllProtection(t *testing.T) {
	z := newTestZone()

	delAll := []dnsupdate.RR{dnsupdate.NewRR(testZone, dnsupdate.TypeANY, dnsupdate.ClassANY, 0, nil)}
	if rc, _ := z.Apply(updateMsg(1, nil, delAll)); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if len(z.LookupRRset(testZone, dnsupdate.TypeSOA)) != 1 {
		t.Fatal("apex SOA deleted")
	}
	if len(z.LookupRRset(testZone, dnsupdate.TypeNS)) != 2 {
		t.Fatal("apex NS records deleted")
	}
	if !z.NameExists(testZone) {
		t.Fatal("apex name must remain in use")
	}

	// At a regular name, delete-all empties the owner completely.
	delName := []dnsupdate.RR{dnsupdate.NewRR("www."+testZone, dnsupdate.TypeANY, dnsupdate.ClassANY, 0, nil)}
	if rc, _ := z.Apply(updateMsg(2, nil, delName)); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if z.NameExists("www." + testZone) {
		t.Fatal("www owner should have been removed")
	}
}

// Single-RR deletion at the apex cannot drop the last NS or the SOA.
func TestApexDeleteSingleRRProtection(t *testing.T) {
	z := newTestZone()

	ns1, _ := dnsupdate.NewNS(testZone, "ns1."+testZone, dnsupdate.ClassNONE, 0)
	ns2, _ := dnsupdate.NewNS(testZone, "ns2."+testZone, dnsupdate.ClassNONE, 0)
	if rc, _ := z.Apply(updateMsg(1, nil, []dnsupdate.RR{ns1})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset(testZone, dnsupdate.TypeNS); len(got) != 1 {
		t.Fatalf("expected one NS left, got %d", len(got))
	}
	// Removing the final NS must be ignored.
	if rc, _ := z.Apply(updateMsg(2, nil, []dnsupdate.RR{ns2})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset(testZone, dnsupdate.TypeNS); len(got) != 1 {
		t.Fatalf("last apex NS must be protected, got %d", len(got))
	}

	soa := z.SOA()
	soa.Class = dnsupdate.ClassNONE
	soa.TTL = 0
	if rc, _ := z.Apply(updateMsg(3, nil, []dnsupdate.RR{soa})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if len(z.LookupRRset(testZone, dnsupdate.TypeSOA)) != 1 {
		t.Fatal("apex SOA must be protected")
	}
}

// CNAME exclusivity per RFC 2136 section 3.4.2.2.
func TestCNAMEExclusivity(t *testing.T) {
	z := newTestZone()

	// Adding a CNAME to a name that already owns non-CNAME RRs is ignored,
	// never destructive.
	cname, err := dnsupdate.NewCNAME("www."+testZone, "target."+testZone, dnsupdate.ClassIN, 300)
	if err != nil {
		t.Fatal(err)
	}
	before := serialOf(z)
	if rc, _ := z.Apply(updateMsg(1, nil, []dnsupdate.RR{cname})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset("www."+testZone, dnsupdate.TypeCNAME); len(got) != 0 {
		t.Fatal("conflicting CNAME must be ignored")
	}
	if got := z.LookupRRset("www."+testZone, dnsupdate.TypeA); len(got) != 2 {
		t.Fatal("existing A RRset must be untouched")
	}
	if serialOf(z) != before {
		t.Fatal("ignored CNAME must not bump serial")
	}

	// A fresh CNAME is accepted and then blocks sibling record types.
	fresh, err := dnsupdate.NewCNAME("alias."+testZone, "target."+testZone, dnsupdate.ClassIN, 300)
	if err != nil {
		t.Fatal(err)
	}
	if rc, _ := z.Apply(updateMsg(2, nil, []dnsupdate.RR{fresh})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	sibling, _ := dnsupdate.NewA("alias."+testZone, dnsupdate.ClassIN, 300, "192.0.2.50")
	if rc, _ := z.Apply(updateMsg(3, nil, []dnsupdate.RR{sibling})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset("alias."+testZone, dnsupdate.TypeA); len(got) != 0 {
		t.Fatal("A record must not share a CNAME owner")
	}

	// A second, different CNAME at the same name is ignored; an exact
	// duplicate is also ignored (no double insertion).
	other, _ := dnsupdate.NewCNAME("alias."+testZone, "other."+testZone, dnsupdate.ClassIN, 300)
	if rc, _ := z.Apply(updateMsg(4, nil, []dnsupdate.RR{other, fresh})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if got := z.LookupRRset("alias."+testZone, dnsupdate.TypeCNAME); len(got) != 1 {
		t.Fatalf("exactly one CNAME allowed, got %d", len(got))
	}
}

// Prescan failures abort the whole transaction before any mutation.
func TestPrescanRollback(t *testing.T) {
	z := newTestZone()
	before := z.Snapshot()

	good, _ := dnsupdate.NewA("ok."+testZone, dnsupdate.ClassIN, 300, "192.0.2.60")
	// TTL exceeds SOA minimum (300): REFUSED per section 3.5.
	badTTL, _ := dnsupdate.NewA("bad."+testZone, dnsupdate.ClassIN, 600, "192.0.2.61")
	rc, ix := z.Apply(updateMsg(1, nil, []dnsupdate.RR{good, badTTL}))
	if rc != dnsupdate.RcodeRefused {
		t.Fatalf("expected REFUSED, got %d", rc)
	}
	if ix != nil {
		t.Fatal("prescan failure must not produce IXFR")
	}
	if z.NameExists("ok." + testZone) {
		t.Fatal("first operation must have been rolled back")
	}
	assertSnapshotsEqual(t, before, z.Snapshot())

	// Delete forms require TTL 0.
	badDel := dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 10, nil)
	if rc, _ = z.Apply(updateMsg(2, nil, []dnsupdate.RR{badDel})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("expected FORMERR for nonzero delete TTL, got %d", rc)
	}
	// Out-of-zone update name.
	foreign, _ := dnsupdate.NewA("host.other.net.", dnsupdate.ClassIN, 300, "192.0.2.62")
	if rc, _ = z.Apply(updateMsg(3, nil, []dnsupdate.RR{foreign})); rc != dnsupdate.RcodeNotZone {
		t.Fatalf("expected NOTZONE, got %d", rc)
	}
	assertSnapshotsEqual(t, before, z.Snapshot())
}

// Duplicate RRs are silently ignored while distinct RDATA is appended.
func TestAddIgnoresDuplicates(t *testing.T) {
	z := newTestZone()

	dup, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 300, "192.0.2.10")
	newRR, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 300, "192.0.2.12")
	rc, ix := z.Apply(updateMsg(1, nil, []dnsupdate.RR{dup, newRR, dup}))
	if rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	got := z.LookupRRset("www."+testZone, dnsupdate.TypeA)
	if len(got) != 3 {
		t.Fatalf("expected 3 A records, got %d", len(got))
	}
	if len(ix.Added) != 1 {
		t.Fatalf("only the new RR should appear in IXFR, got %d", len(ix.Added))
	}
}

// Exact-RR and RRset deletions behave per section 3.4.3.
func TestDeleteOperations(t *testing.T) {
	z := newTestZone()

	one, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassNONE, 0, "192.0.2.10")
	if rc, _ := z.Apply(updateMsg(1, nil, []dnsupdate.RR{one})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	got := z.LookupRRset("www."+testZone, dnsupdate.TypeA)
	if len(got) != 1 {
		t.Fatalf("expected one A left, got %d", len(got))
	}
	other, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 300, "192.0.2.11")
	if string(got[0].RData) != string(other.RData) {
		t.Fatal("wrong record remained after exact-RR delete")
	}

	// Deleting a non-matching exact RR is a no-op.
	ghost, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassNONE, 0, "198.51.100.1")
	hist := len(z.IXFRHistory())
	if rc, _ := z.Apply(updateMsg(2, nil, []dnsupdate.RR{ghost})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if len(z.IXFRHistory()) != hist {
		t.Fatal("non-matching delete must be a no-op without IXFR")
	}

	// RRset delete removes the remaining A; www only owned A records, so
	// the owner name disappears entirely.
	rrsetDel := dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 0, nil)
	if rc, _ := z.Apply(updateMsg(3, nil, []dnsupdate.RR{rrsetDel})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if z.NameExists("www." + testZone) {
		t.Fatal("www should no longer exist after RRset delete")
	}
}

// SOA updates require a strictly increasing RFC 1982 serial; the engine also
// auto-increments after every committed change.
func TestSOASerialMonotonicAndAutoIncrement(t *testing.T) {
	z := newTestZone()
	start := serialOf(z)

	// Lower or equal serial SOA updates are ignored (no failure, no change).
	low, _ := dnsupdate.NewSOA(testZone, "ns1."+testZone, "hostmaster."+testZone,
		start-1, 7200, 3600, 1209600, 300, dnsupdate.ClassIN, 3600)
	if rc, _ := z.Apply(updateMsg(1, nil, []dnsupdate.RR{low})); rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if serialOf(z) != start {
		t.Fatal("lower serial SOA must be ignored")
	}

	// A higher serial is accepted, then auto-incremented once on commit.
	high, _ := dnsupdate.NewSOA(testZone, "ns1."+testZone, "hostmaster."+testZone,
		start+100, 7200, 3600, 1209600, 300, dnsupdate.ClassIN, 3600)
	rc, ix := z.Apply(updateMsg(2, nil, []dnsupdate.RR{high}))
	if rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if serialOf(z) != start+101 {
		t.Fatalf("expected serial %d, got %d", start+101, serialOf(z))
	}
	if ix == nil || ix.OldSerial() != start || ix.NewSerial() != start+101 {
		t.Fatalf("unexpected IXFR serials: %+v", ix)
	}
}

func assertSnapshotsEqual(t *testing.T, a, b []dnsupdate.RR) {
	t.Helper()
	key := func(rr dnsupdate.RR) string {
		return rr.Name + "|" +
			string([]byte{byte(rr.Type >> 8), byte(rr.Type)}) + "|" +
			string(rr.RData)
	}
	seen := map[string]int{}
	for _, rr := range a {
		seen[key(rr)]++
	}
	for _, rr := range b {
		seen[key(rr)]--
	}
	for k, v := range seen {
		if v != 0 {
			t.Fatalf("snapshot mismatch at %s (delta %d)", k, v)
		}
	}
}
