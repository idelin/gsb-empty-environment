package dnsupdate_test

import (
	"prescreen.local/ps-85d39c6b6b/dnsupdate"
)

const testZone = "example.org."

// newTestZone builds a deterministic zone used by the test suite:
// apex SOA serial 2024010100, two apex NS records, an A/AAAA pair on
// www.example.org and a single-TXT host used in rollback tests.
func newTestZone() *dnsupdate.Zone {
	soa, err := dnsupdate.NewSOA(testZone, "ns1."+testZone, "hostmaster."+testZone,
		2024010100, 7200, 3600, 1209600, 300, dnsupdate.ClassIN, 3600)
	if err != nil {
		panic(err)
	}
	ns1, err := dnsupdate.NewNS(testZone, "ns1."+testZone, dnsupdate.ClassIN, 3600)
	if err != nil {
		panic(err)
	}
	ns2, err := dnsupdate.NewNS(testZone, "ns2."+testZone, dnsupdate.ClassIN, 3600)
	if err != nil {
		panic(err)
	}
	www1, err := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 300, "192.0.2.10")
	if err != nil {
		panic(err)
	}
	www2, err := dnsupdate.NewA("www."+testZone, dnsupdate.ClassIN, 300, "192.0.2.11")
	if err != nil {
		panic(err)
	}
	txt, err := dnsupdate.NewTXT("note."+testZone, dnsupdate.ClassIN, 300, "v=spf1 -all")
	if err != nil {
		panic(err)
	}
	z, err := dnsupdate.NewZone(soa, []dnsupdate.RR{ns1, ns2, www1, www2, txt})
	if err != nil {
		panic(err)
	}
	return z
}

// updateMsg assembles an RFC 2136 UPDATE message for the test zone.
func updateMsg(id uint16, prereq, updates []dnsupdate.RR) *dnsupdate.Message {
	m := &dnsupdate.Message{}
	m.Header.ID = id
	m.Header.SetOpcode(dnsupdate.OpcodeUpdate)
	m.Header.QDCount = 1
	m.Questions = []dnsupdate.Question{{
		Name:  testZone,
		Type:  dnsupdate.TypeSOA,
		Class: dnsupdate.ClassIN,
	}}
	m.Answers = prereq
	m.Header.ANCount = uint16(len(prereq))
	m.Authorities = updates
	m.Header.NSCount = uint16(len(updates))
	return m
}

// serialOf extracts the SOA serial from a zone.
func serialOf(z *dnsupdate.Zone) uint32 {
	s, err := dnsupdate.ParseSOA(z.SOA().RData)
	if err != nil {
		panic(err)
	}
	return s.Serial
}

// rdataTexts returns the RDATA bytes of an RRset as strings, sorted-free in
// storage order; tests compare as sets.
func rdataTexts(rrs []dnsupdate.RR) [][]byte {
	out := make([][]byte, len(rrs))
	for i, rr := range rrs {
		out[i] = rr.RData
	}
	return out
}

func containsRR(rrs []dnsupdate.RR, want dnsupdate.RR) bool {
	for _, rr := range rrs {
		if rr.Name == want.Name && rr.Type == want.Type &&
			string(rr.RData) == string(want.RData) {
			return true
		}
	}
	return false
}
