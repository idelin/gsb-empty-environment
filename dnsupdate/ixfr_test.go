package dnsupdate_test

import (
	"testing"

	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

// A mixed add/delete transaction yields an IXFR whose old/new SOA serials,
// deletions and additions match the actual zone delta.
func TestIXFRDelta(t *testing.T) {
	z := newTestZone()
	start := serialOf(z)

	del, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassNONE, 0, "192.0.2.10")
	add1, _ := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 300, "192.0.2.13")
	mx, _ := dnsupdate.NewMX("mail."+testZone, "mailhost."+testZone, 10, dnsupdate.ClassIN, 300)

	rc, ix := z.Apply(updateMsg(7, nil, []dnsupdate.RR{del, add1, mx}))
	if rc != dnsupdate.RcodeNoError {
		t.Fatalf("rcode %d", rc)
	}
	if ix == nil {
		t.Fatal("expected IXFR")
	}
	if ix.OldSerial() != start || ix.NewSerial() != start+1 {
		t.Fatalf("unexpected serials old=%d new=%d", ix.OldSerial(), ix.NewSerial())
	}
	if len(ix.Deleted) != 1 || ix.Deleted[0].Type != dnsupdate.TypeA ||
		string(ix.Deleted[0].RData) != string(del.RData) {
		t.Fatalf("bad deleted set: %+v", ix.Deleted)
	}
	if len(ix.Added) != 2 {
		t.Fatalf("expected 2 additions, got %d", len(ix.Added))
	}
	if !containsRR(ix.Added, add1) || !containsRR(ix.Added, mx) {
		t.Fatalf("missing additions: %+v", ix.Added)
	}

	// The resulting zone reflects exactly the delta.
	aRRs := z.LookupRRset("www."+testZone, dnsupdate.TypeA)
	if len(aRRs) != 2 || containsRR(aRRs, del) {
		t.Fatalf("deleted RR still present: %+v", aRRs)
	}
	if !containsRR(aRRs, add1) {
		t.Fatal("added RR missing from zone")
	}

	// The IXFR marshals as a valid RFC 1995 response and unpacks with the
	// right question, SOA bookends and delta records.
	wire, err := ix.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	m, err := dnsupdate.Unpack(wire)
	if err != nil {
		t.Fatal(err)
	}
	if len(m.Questions) != 1 || m.Questions[0].Type != dnsupdate.TypeIXFR ||
		m.Questions[0].Name != testZone {
		t.Fatalf("bad IXFR question: %+v", m.Questions)
	}
	wantAnswers := 2 + len(ix.Deleted) + len(ix.Added)
	if len(m.Answers) != wantAnswers {
		t.Fatalf("expected %d answer RRs, got %d", wantAnswers, len(m.Answers))
	}
	oldSOA, err := dnsupdate.ParseSOA(m.Answers[0].RData)
	if err != nil || oldSOA.Serial != start {
		t.Fatalf("bad old SOA: %+v err=%v", m.Answers[0], err)
	}
	// Layout: oldSOA, deleted..., newSOA, added...
	newSOAIdx := 1 + len(ix.Deleted)
	newSOA, err := dnsupdate.ParseSOA(m.Answers[newSOAIdx].RData)
	if err != nil || newSOA.Serial != start+1 {
		t.Fatalf("bad new SOA: %+v err=%v", m.Answers[newSOAIdx], err)
	}
}

// IXFR history retains one change set per committed transaction and none for
// failed or no-op transactions.
func TestIXFRHistory(t *testing.T) {
	z := newTestZone()
	z.SetIXFRHistorySize(2)

	for i := 0; i < 3; i++ {
		rr, _ := dnsupdate.NewA("hist"+itoa(i)+"."+testZone, dnsupdate.ClassIN, 300, "192.0.2.100")
		if rc, _ := z.Apply(updateMsg(uint16(i), nil, []dnsupdate.RR{rr})); rc != dnsupdate.RcodeNoError {
			t.Fatalf("rcode %d", rc)
		}
	}
	hist := z.IXFRHistory()
	if len(hist) != 2 {
		t.Fatalf("history should be bounded to 2, got %d", len(hist))
	}
	if !containsRR(hist[0].Added, mustRR(t, "hist1."+testZone)) {
		t.Fatal("oldest retained entry wrong")
	}
	if !containsRR(hist[1].Added, mustRR(t, "hist2."+testZone)) {
		t.Fatal("newest entry wrong")
	}

	// A failing prerequisite appends nothing.
	badPre := []dnsupdate.RR{dnsupdate.NewRR("nope."+testZone, dnsupdate.TypeA, dnsupdate.ClassNONE, 0,
		[]byte{1, 2, 3, 4})}
	if rc, _ := z.Apply(updateMsg(99, badPre, nil)); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("rcode %d", rc)
	}
	if len(z.IXFRHistory()) != 2 {
		t.Fatal("failed transaction must not extend history")
	}
}

func mustRR(t *testing.T, name string) dnsupdate.RR {
	t.Helper()
	rr, err := dnsupdate.NewA(name, dnsupdate.ClassIN, 300, "192.0.2.100")
	if err != nil {
		t.Fatal(err)
	}
	return rr
}
