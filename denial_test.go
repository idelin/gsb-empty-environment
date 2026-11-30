package dnssec

import (
	"bytes"
	"errors"
	"fmt"
	"sort"
	"testing"
)

func TestClosestEncloserNXDOMAINAndForgeryRejection(t *testing.T) {
	names := []string{"example.com"}
	for i := 0; i < 32; i++ {
		names = append(names, fmt.Sprintf("n%d.example.com", i))
	}
	ring := makeNSEC3Ring(t, names, map[string][]uint16{
		"example.com": {TypeSOA, TypeNS},
	}, nil)

	qname := "q0.deep.example.com"
	cex := mustHash(t, "example.com", ring)
	next := mustHash(t, "deep.example.com", ring)
	wildcard := mustHash(t, "*.example.com", ring)
	if findExact(ring, cex) == nil {
		t.Fatal("fixture missing exact closest encloser")
	}
	if findExact(ring, next) != nil || findExact(ring, wildcard) != nil {
		t.Fatal("fixture unexpectedly contains next closer or wildcard")
	}

	result, err := ValidateNXDOMAIN(qname, ring)
	if err != nil {
		t.Fatalf("valid NXDOMAIN rejected: %v", err)
	}
	if result.ClosestEncloser != "example.com" ||
		result.NextCloser != "deep.example.com" ||
		result.Wildcard != "*.example.com" {
		t.Fatalf("unexpected proof names: %+v", result)
	}
	if result.NextCloserProof == nil || result.WildcardProof == nil {
		t.Fatalf("missing proof records: %+v", result)
	}

	// Removing the record that covers the next closer name leaves a hole in
	// the ring, so the forged NXDOMAIN must be rejected.
	broken := removeOwner(ring, result.NextCloserProof.OwnerHash)
	if _, err := ValidateNXDOMAIN(qname, broken); !errors.Is(err, ErrNextCloserNotCovered) {
		t.Fatalf("forged NXDOMAIN error = %v, want ErrNextCloserNotCovered", err)
	}

	// Making the query name exist also invalidates NXDOMAIN.
	existing := append([]NSEC3Record(nil), ring...)
	existing = append(existing, NSEC3Record{
		OwnerHash:     mustHash(t, qname, ring),
		HashAlgorithm: 1,
		Iterations:    ring[0].Iterations,
		Salt:          append([]byte(nil), ring[0].Salt...),
		NextHash:      append([]byte(nil), ring[0].NextHash...),
		Types:         []uint16{TypeA},
	})
	if _, err := ValidateNXDOMAIN(qname, existing); !errors.Is(err, ErrExactNameExists) {
		t.Fatalf("exact-name NXDOMAIN error = %v, want ErrExactNameExists", err)
	}
}

func TestOptOutBoundary(t *testing.T) {
	names := []string{"example.com"}
	for i := 0; i < 32; i++ {
		names = append(names, fmt.Sprintf("n%d.example.com", i))
	}
	ring := makeNSEC3Ring(t, names, map[string][]uint16{
		"example.com": {TypeSOA, TypeNS},
	}, nil)
	qname := "q0.deep.example.com"
	nextHash := mustHash(t, "deep.example.com", ring)

	optOutRing := makeOptOutCover(t, ring, nextHash)
	if _, err := ValidateNXDOMAIN(qname, optOutRing); !errors.Is(err, ErrOptOutForbidden) {
		t.Fatalf("Opt-Out NXDOMAIN error = %v, want ErrOptOutForbidden", err)
	}
	result, err := ValidateUnsignedDelegation(qname, optOutRing)
	if err != nil {
		t.Fatalf("Opt-Out unsigned delegation rejected: %v", err)
	}
	if !result.OptOut || result.NextCloserProof == nil || !result.NextCloserProof.OptOut {
		t.Fatalf("unexpected Opt-Out proof: %+v", result)
	}

	if _, err := ValidateUnsignedDelegation(qname, ring); !errors.Is(err, ErrOptOutRequired) {
		t.Fatalf("non-Opt-Out delegation error = %v, want ErrOptOutRequired", err)
	}
}

func TestNODATAExactAndEmptyNonTerminal(t *testing.T) {
	ring := makeNSEC3Ring(t, []string{"example.com", "a.example.com", "c.example.com", "ent.example.com"}, map[string][]uint16{
		"example.com":     {TypeSOA, TypeNS},
		"a.example.com":   {TypeA},
		"c.example.com":   {TypeCNAME},
		"ent.example.com": {},
	}, nil)

	result, err := ValidateNODATA("a.example.com", TypeAAAA, ring)
	if err != nil {
		t.Fatalf("NODATA AAAA rejected: %v", err)
	}
	if result.EmptyNonTerminal {
		t.Fatal("a.example.com treated as an empty non-terminal")
	}
	if _, err := ValidateNODATA("a.example.com", TypeA, ring); !errors.Is(err, ErrTypeNotDenied) {
		t.Fatalf("present A error = %v, want ErrTypeNotDenied", err)
	}
	if _, err := ValidateNODATA("a.example.com", TypeCNAME, ring); err != nil {
		t.Fatalf("valid CNAME NODATA rejected: %v", err)
	}
	if _, err := ValidateNODATA("c.example.com", TypeA, ring); !errors.Is(err, ErrTypeNotDenied) {
		t.Fatalf("CNAME presence error = %v, want ErrTypeNotDenied", err)
	}

	ent, err := ValidateNODATA("ent.example.com", TypeA, ring)
	if err != nil {
		t.Fatalf("ENT NODATA rejected: %v", err)
	}
	if !ent.EmptyNonTerminal {
		t.Fatal("empty Type Bit Maps not reported as ENT")
	}
	if _, err := ValidateNODATA("missing.example.com", TypeA, ring); !errors.Is(err, ErrNoExactNSEC3) {
		t.Fatalf("missing exact error = %v, want ErrNoExactNSEC3", err)
	}
}

func TestWildcardExpansionAndRejection(t *testing.T) {
	names := []string{"example.com", "*.example.com"}
	for i := 0; i < 24; i++ {
		names = append(names, fmt.Sprintf("n%d.example.com", i))
	}
	ring := makeNSEC3Ring(t, names, map[string][]uint16{
		"example.com":   {TypeSOA, TypeNS},
		"*.example.com": {TypeA},
	}, nil)
	qname := "q0.deep.example.com"
	if findExact(ring, mustHash(t, qname, ring)) != nil {
		t.Fatal("fixture unexpectedly contains query name")
	}

	result, err := ValidateWildcardExpansion(qname, TypeA, ring)
	if err != nil {
		t.Fatalf("wildcard expansion rejected: %v", err)
	}
	if result.Wildcard != "*.example.com" || result.WildcardProof == nil {
		t.Fatalf("unexpected wildcard proof: %+v", result)
	}
	if _, err := ValidateWildcardExpansion(qname, TypeAAAA, ring); !errors.Is(err, ErrTypeNotDenied) {
		t.Fatalf("missing wildcard AAAA error = %v, want ErrTypeNotDenied", err)
	}

	noWildcard := removeOwner(ring, mustHash(t, "*.example.com", ring))
	if _, err := ValidateWildcardExpansion(qname, TypeA, noWildcard); !errors.Is(err, ErrWildcardNotMatched) {
		t.Fatalf("missing wildcard error = %v, want ErrWildcardNotMatched", err)
	}
}

func TestNSEC3ResponseWireToNXDOMAIN(t *testing.T) {
	names := []string{"example.com"}
	for i := 0; i < 20; i++ {
		names = append(names, fmt.Sprintf("n%d.example.com", i))
	}
	ring := makeNSEC3Ring(t, names, map[string][]uint16{
		"example.com": {TypeSOA, TypeNS},
	}, nil)
	qname := "q0.deep.example.com"

	msg := &Message{
		Header: Header{ID: 0xbeef, Flags: 0x8180},
		Questions: []Question{{
			Name: qname, Type: TypeA, Class: ClassIN,
		}},
	}
	for i := range ring {
		record := ring[i]
		msg.Authorities = append(msg.Authorities, ResourceRecord{
			Name: record.Owner, Type: TypeNSEC3, Class: ClassIN, TTL: 3600,
			NSEC3: &record,
		})
	}
	wire, err := PackMessage(msg)
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseMessage(wire)
	if err != nil {
		t.Fatal(err)
	}
	records, err := parsed.NSEC3Records()
	if err != nil {
		t.Fatal(err)
	}
	if len(records) != len(ring) {
		t.Fatalf("wire parsed %d NSEC3 records, want %d", len(records), len(ring))
	}
	if _, err := ValidateNXDOMAIN(qname, records); err != nil {
		t.Fatalf("wire NXDOMAIN rejected: %v", err)
	}
}

func makeNSEC3Ring(t *testing.T, names []string, types map[string][]uint16, optOut map[string]bool) []NSEC3Record {
	t.Helper()
	type hashed struct {
		name string
		hash []byte
	}
	items := make([]hashed, 0, len(names))
	seen := make(map[string]struct{}, len(names))
	for _, name := range names {
		n, err := ParseName(name)
		if err != nil {
			t.Fatalf("fixture name %q: %v", name, err)
		}
		hash, err := NSEC3Hash(n.String(), nil, 0)
		if err != nil {
			t.Fatalf("hash fixture %q: %v", name, err)
		}
		key := string(hash)
		if _, exists := seen[key]; exists {
			t.Fatalf("fixture hash collision for %q", name)
		}
		seen[key] = struct{}{}
		items = append(items, hashed{name: n.String(), hash: hash})
	}
	sort.Slice(items, func(i, j int) bool {
		return bytes.Compare(items[i].hash, items[j].hash) < 0
	})

	records := make([]NSEC3Record, len(items))
	for i := range items {
		next := items[(i+1)%len(items)].hash
		recordTypes := types[items[i].name]
		if recordTypes == nil {
			recordTypes = []uint16{}
		}
		flags := uint8(0)
		if optOut[items[i].name] {
			flags = 1
		}
		records[i] = NSEC3Record{
			Owner:         EncodeBase32Hex(items[i].hash) + ".example.",
			OwnerHash:     append([]byte(nil), items[i].hash...),
			HashAlgorithm: 1,
			Flags:         flags,
			OptOut:        flags&1 != 0,
			Iterations:    0,
			Salt:          nil,
			NextHash:      append([]byte(nil), next...),
			Types:         append([]uint16(nil), recordTypes...),
		}
	}
	return records
}

func makeOptOutCover(t *testing.T, records []NSEC3Record, target []byte) []NSEC3Record {
	t.Helper()
	out := cloneRecords(records)
	for i := range out {
		if out[i].CoversHash(target) {
			out[i].Flags = 1
			out[i].OptOut = true
			return out
		}
	}
	t.Fatal("no interval covers target")
	return nil
}

func mustHash(t *testing.T, name string, records []NSEC3Record) []byte {
	t.Helper()
	set, err := NewNSEC3Set(records, 0)
	if err != nil {
		t.Fatal(err)
	}
	hash, err := set.HashName(name)
	if err != nil {
		t.Fatal(err)
	}
	return hash
}

func removeOwner(records []NSEC3Record, owner []byte) []NSEC3Record {
	out := make([]NSEC3Record, 0, len(records))
	for _, record := range records {
		if !bytes.Equal(record.OwnerHash, owner) {
			out = append(out, record)
		}
	}
	return out
}

func cloneRecords(records []NSEC3Record) []NSEC3Record {
	out := make([]NSEC3Record, len(records))
	for i := range records {
		out[i] = cloneNSEC3Record(records[i])
	}
	return out
}
