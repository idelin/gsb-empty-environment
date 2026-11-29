package bgpsec_test

import (
	"bytes"
	"errors"
	"sync"
	"testing"

	"formal.local/w30-06ea172fa2/bgpsec"
)

func mustROA(t *testing.T, cidr string, maxLength int, asn uint32) *bgpsec.ROA {
	t.Helper()
	roa, err := bgpsec.NewROA(mustPrefix(cidr), maxLength, asn)
	if err != nil {
		t.Fatalf("NewROA(%s): %v", cidr, err)
	}
	return roa
}

func TestROAValidInvalidNotFound(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.10.0.0/16", 24, 65001)); err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		name   string
		cidr   string
		origin uint32
		want   bgpsec.ValidationResult
	}{
		{"exact match", "10.10.0.0/16", 65001, bgpsec.Valid},
		{"within maxLength", "10.10.20.0/24", 65001, bgpsec.Valid},
		{"sub-prefix beyond maxLength", "10.10.20.0/25", 65001, bgpsec.Invalid},
		{"origin forgery", "10.10.0.0/16", 65002, bgpsec.Invalid},
		{"hijack of longer sub-prefix", "10.10.99.0/25", 65002, bgpsec.Invalid},
		{"uncovered prefix", "198.51.100.0/24", 65001, bgpsec.NotFound},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, err := engine.ValidatePrefix(tc.cidr, tc.origin)
			if err != nil {
				t.Fatal(err)
			}
			if got != tc.want {
				t.Fatalf("Validate(%s, %d) = %s, want %s",
					tc.cidr, tc.origin, got, tc.want)
			}
		})
	}
}

func TestROAExactPrefixDefaultMaxLength(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "192.0.2.0/24", 0, 65010)); err != nil {
		t.Fatal(err)
	}
	if got, _ := engine.ValidatePrefix("192.0.2.0/24", 65010); got != bgpsec.Valid {
		t.Fatalf("exact prefix = %s, want Valid", got)
	}
	if got, _ := engine.ValidatePrefix("192.0.2.128/25", 65010); got != bgpsec.Invalid {
		t.Fatalf("longer sub-prefix = %s, want Invalid", got)
	}
}

func TestROAIPv6AndFamilySeparation(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "2001:db8::/32", 48, 65020)); err != nil {
		t.Fatal(err)
	}
	if got, _ := engine.ValidatePrefix("2001:db8:1::/48", 65020); got != bgpsec.Valid {
		t.Fatalf("IPv6 authorized prefix = %s, want Valid", got)
	}
	if got, _ := engine.ValidatePrefix("2001:db8:1::/56", 65020); got != bgpsec.Invalid {
		t.Fatalf("IPv6 over-long prefix = %s, want Invalid", got)
	}
	// An IPv4 announcement must never match an IPv6 ROA.
	if got, _ := engine.ValidatePrefix("10.0.0.0/8", 65020); got != bgpsec.NotFound {
		t.Fatalf("cross-family lookup = %s, want NotFound", got)
	}
}

func TestROAMultipleCoveringROAs(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.0.0.0/8", 24, 65001)); err != nil {
		t.Fatal(err)
	}
	if err := engine.AddROA(mustROA(t, "10.10.0.0/16", 24, 65002)); err != nil {
		t.Fatal(err)
	}
	// The more-specific ROA authorizes AS 65002 even though the broader ROA
	// names AS 65001: any matching covering ROA yields Valid.
	if got, _ := engine.ValidatePrefix("10.10.5.0/24", 65002); got != bgpsec.Valid {
		t.Fatalf("valid via specific ROA = %s, want Valid", got)
	}
	// An AS authorized by no covering ROA stays Invalid.
	if got, _ := engine.ValidatePrefix("10.10.5.0/24", 65003); got != bgpsec.Invalid {
		t.Fatalf("unauthorized origin = %s, want Invalid", got)
	}
}

func TestROAValidationResultString(t *testing.T) {
	if bgpsec.Valid.String() != "Valid" || bgpsec.Invalid.String() != "Invalid" ||
		bgpsec.NotFound.String() != "NotFound" {
		t.Fatal("unexpected result string")
	}
}

func TestInvalidROARejected(t *testing.T) {
	// maxLength below the prefix length is illegal.
	if _, err := bgpsec.NewROA(mustPrefix("10.0.0.0/16"), 8, 65001); !errors.Is(err, bgpsec.ErrBadROA) {
		t.Fatalf("expected ErrBadROA, got %v", err)
	}
	// maxLength beyond address width is illegal.
	if _, err := bgpsec.NewROA(mustPrefix("10.0.0.0/16"), 33, 65001); !errors.Is(err, bgpsec.ErrBadROA) {
		t.Fatalf("expected ErrBadROA, got %v", err)
	}

	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(nil); !errors.Is(err, bgpsec.ErrBadROA) {
		t.Fatalf("nil ROA: expected ErrBadROA, got %v", err)
	}
	if err := engine.ReplaceAll([]*bgpsec.ROA{nil}); !errors.Is(err, bgpsec.ErrBadROA) {
		t.Fatalf("nil ROA in ReplaceAll: expected ErrBadROA, got %v", err)
	}
	if _, err := engine.ValidatePrefix("not-a-cidr", 65001); err == nil {
		t.Fatal("expected parse error for malformed CIDR")
	}

	// Deleting a non-existent record reports false and changes nothing.
	if engine.DeleteROA(*mustROA(t, "10.0.0.0/8", 8, 65001)) {
		t.Fatal("DeleteROA unexpectedly matched a missing record")
	}
}

func TestROAReplaceAllHotSwapAndDelete(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.0.0.0/8", 24, 65001)); err != nil {
		t.Fatal(err)
	}

	newTable := []*bgpsec.ROA{
		mustROA(t, "172.16.0.0/12", 24, 65002),
		mustROA(t, "192.0.2.0/24", 0, 65003),
	}
	if err := engine.ReplaceAll(newTable); err != nil {
		t.Fatal(err)
	}
	if engine.Size() != 2 {
		t.Fatalf("size = %d, want 2", engine.Size())
	}
	if got, _ := engine.ValidatePrefix("10.1.2.0/24", 65001); got != bgpsec.NotFound {
		t.Fatalf("old table entry visible after swap: %s", got)
	}
	if got, _ := engine.ValidatePrefix("172.16.5.0/24", 65002); got != bgpsec.Valid {
		t.Fatalf("new table entry not effective: %s", got)
	}

	roa := mustROA(t, "192.0.2.0/24", 0, 65003)
	if !engine.DeleteROA(*roa) {
		t.Fatal("DeleteROA returned false for an existing record")
	}
	if got, _ := engine.ValidatePrefix("192.0.2.0/24", 65003); got != bgpsec.NotFound {
		t.Fatalf("deleted ROA still covers: %s", got)
	}
	if engine.Size() != 1 {
		t.Fatalf("size = %d, want 1", engine.Size())
	}
}

func TestROAConcurrentReadWrite(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.0.0.0/8", 24, 65001)); err != nil {
		t.Fatal(err)
	}

	var wg sync.WaitGroup
	done := make(chan struct{})

	// Readers continuously validate while writers mutate the table.
	for reader := 0; reader < 6; reader++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				select {
				case <-done:
					return
				default:
					result, err := engine.ValidatePrefix("10.10.10.0/24", 65001)
					if err != nil || (result != bgpsec.Valid && result != bgpsec.NotFound) {
						t.Errorf("unexpected read result %s: %v", result, err)
						return
					}
				}
			}
		}()
	}

	// One writer performs atomic hot swaps, another mutates incrementally.
	var writers sync.WaitGroup
	writers.Add(2)
	go func() {
		defer writers.Done()
		for i := 0; i < 200; i++ {
			table := []*bgpsec.ROA{
				mustROA(t, "10.0.0.0/8", 24, 65001),
				mustROA(t, "172.16.0.0/12", 24, uint32(65000+i%10)),
			}
			if err := engine.ReplaceAll(table); err != nil {
				t.Errorf("ReplaceAll: %v", err)
				return
			}
		}
	}()
	go func() {
		defer writers.Done()
		for i := 0; i < 200; i++ {
			roa := mustROA(t, "198.18.0.0/15", 24, uint32(65100+i%5))
			if err := engine.AddROA(roa); err != nil {
				t.Errorf("AddROA: %v", err)
				return
			}
			engine.DeleteROA(*roa)
		}
	}()

	writers.Wait()
	close(done)
	wg.Wait()
}

func TestEndToEndUpdateThenROV(t *testing.T) {
	// Full pipeline: parse a 4-octet UPDATE, take its origin AS and run ROV.
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4, bgpsec.ASSegment{
		Type: bgpsec.ASSequence, ASNs: []uint32{65001, 65002},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("10.10.20.0/24")))

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}

	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.10.0.0/16", 24, 65002)); err != nil {
		t.Fatal(err)
	}

	for _, prefix := range update.NLRI {
		result := engine.Validate(prefix, update.OriginAS)
		if result != bgpsec.Valid {
			t.Fatalf("ROV for %s origin %d = %s, want Valid",
				prefix, update.OriginAS, result)
		}
	}

	// The same prefix announced by a forged origin is rejected.
	forged := engine.Validate(update.NLRI[0], 65099)
	if forged != bgpsec.Invalid {
		t.Fatalf("forged origin = %s, want Invalid", forged)
	}
}
