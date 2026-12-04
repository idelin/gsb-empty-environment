package dnsupdate_test

import (
	"bytes"
	"testing"

	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

// UPDATE messages survive a pack/unpack round trip including compressed
// names inside RDATA and all four sections.
func TestWireRoundTrip(t *testing.T) {
	preRR := dnsupdate.NewRR("www."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 0, nil)
	upd1, _ := dnsupdate.NewCNAME("alias."+testZone, "target."+testZone, dnsupdate.ClassIN, 300)
	upd2, _ := dnsupdate.NewMX("mail."+testZone, "mailhost."+testZone, 20, dnsupdate.ClassIN, 300)
	upd3, _ := dnsupdate.NewSRV("_sip._tcp."+testZone, "sip."+testZone, 10, 60, 5060, dnsupdate.ClassIN, 300)
	additional, _ := dnsupdate.NewAAAA("ns1."+testZone, dnsupdate.ClassIN, 3600, "2001:db8::1")

	m := updateMsg(0x4242, []dnsupdate.RR{preRR}, []dnsupdate.RR{upd1, upd2, upd3})
	m.Additionals = []dnsupdate.RR{additional}
	m.Header.ARCount = 1

	wire, err := m.Pack()
	if err != nil {
		t.Fatal(err)
	}
	back, err := dnsupdate.Unpack(wire)
	if err != nil {
		t.Fatal(err)
	}
	if back.Header.ID != 0x4242 || back.Header.Opcode() != dnsupdate.OpcodeUpdate {
		t.Fatalf("header mismatch: id=%d opcode=%d", back.Header.ID, back.Header.Opcode())
	}
	if len(back.Questions) != 1 || back.Questions[0].Name != testZone ||
		back.Questions[0].Type != dnsupdate.TypeSOA || back.Questions[0].Class != dnsupdate.ClassIN {
		t.Fatalf("zone section mismatch: %+v", back.Questions)
	}
	if len(back.Prerequisites()) != 1 || back.Prerequisites()[0].Class != dnsupdate.ClassANY {
		t.Fatal("prerequisite section lost")
	}
	if len(back.Updates()) != 3 {
		t.Fatalf("update section lost: %d", len(back.Updates()))
	}
	// Canonical RDATA survives compression (CNAME target).
	if string(back.Updates()[0].RData) != string(upd1.RData) {
		t.Fatal("CNAME RDATA changed through codec")
	}
	if !bytes.Equal(back.Additionals[0].RData, additional.RData) {
		t.Fatal("AAAA RDATA changed through codec")
	}
}

// Malformed wire data yields ErrWire instead of panicking.
func TestUnpackMalformed(t *testing.T) {
	cases := [][]byte{
		nil,
		make([]byte, 11),
		// Header claims one question but body is truncated.
		{0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 7, 'b', 'o', 'g', 'u', 's'},
		// Compression pointer loop.
		{0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0xc0, 12},
		// Label too long for the remaining buffer.
		{0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 9, 'a'},
	}
	for i, in := range cases {
		if _, err := dnsupdate.Unpack(in); err == nil {
			t.Fatalf("case %d: expected error", i)
		}
	}
}

// Process is the wire-level entry point: packed UPDATE in, packed response
// plus IXFR out, with correct rcode semantics.
func TestProcessEndToEnd(t *testing.T) {
	z := newTestZone()

	add, _ := dnsupdate.NewA("api."+testZone, dnsupdate.ClassIN, 300, "192.0.2.88")
	req := updateMsg(0x1234, nil, []dnsupdate.RR{add})
	wire, err := req.Pack()
	if err != nil {
		t.Fatal(err)
	}

	resp, rc, ix, err := z.Process(wire)
	if err != nil {
		t.Fatal(err)
	}
	if rc != dnsupdate.RcodeNoError || ix == nil {
		t.Fatalf("rc=%d ix=%v", rc, ix)
	}
	rm, err := dnsupdate.Unpack(resp)
	if err != nil {
		t.Fatal(err)
	}
	if !rm.Header.QR() || rm.Header.Rcode() != dnsupdate.RcodeNoError ||
		rm.Header.ID != 0x1234 || rm.Header.ANCount != 0 {
		t.Fatalf("bad response header: %+v", rm.Header)
	}
	if !z.NameExists("api." + testZone) {
		t.Fatal("committed record missing")
	}

	// A failed prerequisite returns the exact rcode on the wire.
	failPre := []dnsupdate.RR{dnsupdate.NewRR("missing."+testZone, dnsupdate.TypeA, dnsupdate.ClassANY, 0, nil)}
	failWire, _ := updateMsg(0x1235, failPre, nil).Pack()
	resp2, rc2, ix2, err := z.Process(failWire)
	if err != nil {
		t.Fatal(err)
	}
	if rc2 != dnsupdate.RcodeNXRrset || ix2 != nil {
		t.Fatalf("rc=%d ix=%v", rc2, ix2)
	}
	rm2, _ := dnsupdate.Unpack(resp2)
	if rm2.Header.Rcode() != dnsupdate.RcodeNXRrset || !rm2.Header.QR() {
		t.Fatal("response flags wrong")
	}

	// Garbage input yields a FORMERR response.
	resp3, rc3, _, err := z.Process([]byte{0, 9, 1})
	if err == nil || rc3 != dnsupdate.RcodeFormErr {
		t.Fatalf("rc=%d err=%v", rc3, err)
	}
	rm3, _ := dnsupdate.Unpack(resp3)
	if rm3.Header.ID != 9 || rm3.Header.Rcode() != dnsupdate.RcodeFormErr {
		t.Fatalf("bad fallback response: %+v", rm3.Header)
	}
}

// Wrong zone/class on the Zone section is refused with NOTZONE and no state
// change.
func TestProcessWrongZone(t *testing.T) {
	z := newTestZone()
	before := serialOf(z)
	m := updateMsg(1, nil, nil)
	m.Questions[0].Name = "other.net."
	wire, _ := m.Pack()
	_, rc, ix, err := z.Process(wire)
	if err != nil {
		t.Fatal(err)
	}
	if rc != dnsupdate.RcodeNotZone || ix != nil {
		t.Fatalf("rc=%d ix=%v", rc, ix)
	}
	if serialOf(z) != before {
		t.Fatal("serial changed on NOTZONE")
	}
}
