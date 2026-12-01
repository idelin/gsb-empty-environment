package bgpsec_test

import (
	"testing"

	bgpsec "formal.local/w02-463ff604c2"
)

// TestExternalPublicAPISmoke exercises the documented daemon integration path
// using only exported symbols, as an external importer (or a grader test
// package) would.
func TestExternalPublicAPISmoke(t *testing.T) {
	peerKey, err := bgpsec.GenerateP256Key()
	if err != nil {
		t.Fatal(err)
	}
	originKey, err := bgpsec.GenerateP256Key()
	if err != nil {
		t.Fatal(err)
	}
	keys := bgpsec.MemoryKeyStore{}
	if _, err := keys.Put(&peerKey.PublicKey); err != nil {
		t.Fatal(err)
	}
	if _, err := keys.Put(&originKey.PublicKey); err != nil {
		t.Fatal(err)
	}

	prefix, err := bgpsec.ParsePrefixString("203.0.113.0/24")
	if err != nil {
		t.Fatal(err)
	}
	raw, err := bgpsec.BuildBGPsecUpdate(bgpsec.BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []bgpsec.ChainHop{
			{ASN: 64500, Key: peerKey},
			{ASN: 64496, Key: originKey},
		},
	})
	if err != nil {
		t.Fatalf("build signed update: %v", err)
	}

	roas := bgpsec.NewROATable()
	if err := roas.AddROA(64496, "203.0.113.0/24", 24); err != nil {
		t.Fatal(err)
	}

	guard := bgpsec.NewGuard(bgpsec.Options{
		LocalASN:         65000,
		PeerASN:          64500,
		Strict:           true,
		Keys:             keys,
		ROAs:             roas,
		KnownBGPSECPeers: map[uint32]bool{64500: true},
	})
	report, err := guard.Check(raw)
	if err != nil {
		t.Fatalf("guard rejected valid route: %v (code=%s)", err, bgpsec.CodeFromError(err))
	}
	if !report.Accepted || len(report.Hops) != 2 {
		t.Fatalf("unexpected report: accepted=%v hops=%d", report.Accepted, len(report.Hops))
	}
	if report.ROA.State != bgpsec.ROAValid {
		t.Fatalf("ROA state = %s", report.ROA.State)
	}

	// A stripped downgrade from the same known peer must be blocked.
	plain, err := bgpsec.BuildPlainUpdate(bgpsec.PlainUpdateConfig{
		Prefix: prefix,
		ASNs:   []uint32{64496},
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := guard.Check(plain); bgpsec.CodeFromError(err) != bgpsec.CodeDowngrade {
		t.Fatalf("downgrade code = %q, want %q (err=%v)", bgpsec.CodeFromError(err), bgpsec.CodeDowngrade, err)
	}
}

// TestExternalROADERParser uses the strict DER ROA entry point directly.
func TestExternalROADERParser(t *testing.T) {
	prefix, err := bgpsec.ParsePrefixString("198.51.100.0/24")
	if err != nil {
		t.Fatal(err)
	}
	der := bgpsec.EncodeROA(64496, []bgpsec.ROAEntry{{
		AFI:       bgpsec.AFIIPv4,
		Prefix:    prefix,
		MaxLength: 24,
	}})
	obj, err := bgpsec.ParseROA(der)
	if err != nil {
		t.Fatalf("ParseROA: %v", err)
	}
	if obj.ASN != 64496 || len(obj.Entries) != 1 {
		t.Fatalf("bad ROA object: %+v", obj)
	}
}
