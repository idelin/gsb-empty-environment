package dnsupdate_test

import (
	"testing"

	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

func TestApplyInputValidation(t *testing.T) {
	z := newTestZone()

	if rc, _ := z.Apply(nil); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("nil message: rc=%d", rc)
	}
	query := &dnsupdate.Message{}
	query.Header.SetOpcode(dnsupdate.OpcodeQuery)
	if rc, _ := z.Apply(query); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("non-UPDATE opcode: rc=%d", rc)
	}
	// No zone section.
	noZone := updateMsg(1, nil, nil)
	noZone.Questions = nil
	noZone.Header.QDCount = 0
	if rc, _ := z.Apply(noZone); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("missing zone: rc=%d", rc)
	}
	// Zone question with wrong qtype.
	wrongType := updateMsg(1, nil, nil)
	wrongType.Questions[0].Type = dnsupdate.TypeA
	if rc, _ := z.Apply(wrongType); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("wrong zone qtype: rc=%d", rc)
	}
	// Wrong class.
	wrongClass := updateMsg(1, nil, nil)
	wrongClass.Questions[0].Class = dnsupdate.ClassNONE
	if rc, _ := z.Apply(wrongClass); rc != dnsupdate.RcodeNotZone {
		t.Fatalf("wrong zone class: rc=%d", rc)
	}
}

func TestPrescanBranches(t *testing.T) {
	z := newTestZone()
	before := z.Snapshot()

	// Add with TYPE=ANY is malformed.
	badType := dnsupdate.NewRR("x."+testZone, dnsupdate.TypeANY, dnsupdate.ClassIN, 0, []byte{1})
	if rc, _ := z.Apply(updateMsg(1, nil, []dnsupdate.RR{badType})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("ANY add: rc=%d", rc)
	}
	// Add with empty RDATA.
	empty := dnsupdate.NewRR("x."+testZone, dnsupdate.TypeA, dnsupdate.ClassIN, 0, nil)
	if rc, _ := z.Apply(updateMsg(2, nil, []dnsupdate.RR{empty})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("empty rdata add: rc=%d", rc)
	}
	// Malformed A RDATA length.
	badA := dnsupdate.NewRR("x."+testZone, dnsupdate.TypeA, dnsupdate.ClassIN, 0, []byte{1, 2, 3})
	if rc, _ := z.Apply(updateMsg(3, nil, []dnsupdate.RR{badA})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("bad A rdata: rc=%d", rc)
	}
	// ANY-class delete carrying RDATA is malformed.
	delWithData := dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 0, []byte{1, 2, 3, 4})
	if rc, _ := z.Apply(updateMsg(4, nil, []dnsupdate.RR{delWithData})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("ANY with rdata: rc=%d", rc)
	}
	// NONE-class delete with TYPE=ANY is malformed.
	noneAny := dnsupdate.NewRR("www."+testZone, dnsupdate.TypeANY, dnsupdate.ClassNONE, 0, []byte{1})
	if rc, _ := z.Apply(updateMsg(5, nil, []dnsupdate.RR{noneAny})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("NONE/ANY: rc=%d", rc)
	}
	// Unknown class is malformed.
	weirdClass := dnsupdate.NewRR("x."+testZone, dnsupdate.TypeA, 999, 0, []byte{1, 2, 3, 4})
	if rc, _ := z.Apply(updateMsg(6, nil, []dnsupdate.RR{weirdClass})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("unknown class: rc=%d", rc)
	}
	// CNAME at the apex is rejected.
	apexCNAME, _ := dnsupdate.NewCNAME(testZone, "elsewhere."+testZone, dnsupdate.ClassIN, 300)
	if rc, _ := z.Apply(updateMsg(7, nil, []dnsupdate.RR{apexCNAME})); rc != dnsupdate.RcodeFormErr {
		t.Fatalf("apex CNAME: rc=%d", rc)
	}
	// SOA outside the apex is NOTZONE.
	offApexSOA, _ := dnsupdate.NewSOA("sub."+testZone, "ns1."+testZone, "hm."+testZone,
		1, 0, 0, 0, 0, dnsupdate.ClassIN, 300)
	if rc, _ := z.Apply(updateMsg(8, nil, []dnsupdate.RR{offApexSOA})); rc != dnsupdate.RcodeNotZone {
		t.Fatalf("off-apex SOA: rc=%d", rc)
	}
	assertSnapshotsEqual(t, before, z.Snapshot())
}

func TestRFC1982Wraparound(t *testing.T) {
	if dnsupdate.IncrementSerial(0xffffffff) != 0 {
		t.Fatal("serial must wrap to zero at the end of the 32-bit space")
	}
	// Half-space boundary: 2^31-1 is not less than zero, zero is less than
	// 2^31-1.
	if dnsupdate.SerialLess(0x7fffffff, 0) {
		t.Fatal("half-space boundary violated")
	}
	if !dnsupdate.SerialLess(0, 0x7fffffff) {
		t.Fatal("forward ordering violated")
	}
	if dnsupdate.SerialLess(5, 5) {
		t.Fatal("equal serials must not be less")
	}
	// Distance 1 across the wrap compares as less in serial arithmetic.
	if !dnsupdate.SerialLess(0xffffffff, 0) {
		t.Fatal("0xffffffff should compare as less than 0 across the wrap")
	}
	if !dnsupdate.SerialGreater(0, 0xffffffff) {
		t.Fatal("0 should compare as greater than 0xffffffff across the wrap")
	}
	// The exact half-space distance is outside the defined ordering window.
	if dnsupdate.SerialLess(0, 0x80000000) {
		t.Fatal("distance 2^31 must not compare as less")
	}
}

func TestConstructorErrors(t *testing.T) {
	if _, err := dnsupdate.NewA("a."+testZone, dnsupdate.ClassIN, 0, "not-an-ip"); err == nil {
		t.Fatal("NewA should reject garbage")
	}
	if _, err := dnsupdate.NewA("a."+testZone, dnsupdate.ClassIN, 0, "::1"); err == nil {
		t.Fatal("NewA should reject IPv6 input")
	}
	if _, err := dnsupdate.NewAAAA("a."+testZone, dnsupdate.ClassIN, 0, "192.0.2.1"); err == nil {
		t.Fatal("NewAAAA should reject IPv4 input")
	}
	if _, err := dnsupdate.NewTXT("a."+testZone, dnsupdate.ClassIN, 0); err == nil {
		t.Fatal("NewTXT needs at least one string")
	}
	long := make([]byte, 256)
	if _, err := dnsupdate.NewTXT("a."+testZone, dnsupdate.ClassIN, 0, string(long)); err == nil {
		t.Fatal("NewTXT must reject >255 octet strings")
	}
	if _, err := dnsupdate.NewZone(dnsupdate.RR{Type: dnsupdate.TypeA}, nil); err == nil {
		t.Fatal("NewZone must reject non-SOA seed")
	}
	soa, _ := dnsupdate.NewSOA(testZone, "ns1."+testZone, "hm."+testZone, 1, 0, 0, 0, 0, dnsupdate.ClassIN, 0)
	if _, err := dnsupdate.NewZone(soa, nil); err == nil {
		t.Fatal("NewZone must require an apex NS")
	}
}

// An empty update section is a successful no-op without serial change.
func TestEmptyUpdateNoOp(t *testing.T) {
	z := newTestZone()
	before := serialOf(z)
	if rc, ix := z.Apply(updateMsg(1, nil, nil)); rc != dnsupdate.RcodeNoError || ix != nil {
		t.Fatalf("empty update: rc=%d ix=%v", rc, ix)
	}
	if serialOf(z) != before || len(z.IXFRHistory()) != 0 {
		t.Fatal("empty update must not mutate state")
	}
}

// IXFR history can be disabled.
func TestIXFRHistoryDisabled(t *testing.T) {
	z := newTestZone()
	z.SetIXFRHistorySize(0)
	rr, _ := dnsupdate.NewA("h."+testZone, dnsupdate.ClassIN, 300, "192.0.2.77")
	rc, ix := z.Apply(updateMsg(1, nil, []dnsupdate.RR{rr}))
	if rc != dnsupdate.RcodeNoError || ix == nil {
		t.Fatalf("rc=%d ix=%v", rc, ix)
	}
	if len(z.IXFRHistory()) != 0 {
		t.Fatal("history should be disabled but returned entries")
	}
}
