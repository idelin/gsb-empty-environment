package isis

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net/netip"
	"testing"
)

func testLSPID(t *testing.T, text string) LSPID {
	t.Helper()
	id, err := ParseLSPID(text)
	if err != nil {
		t.Fatalf("ParseLSPID(%q): %v", text, err)
	}
	return id
}

func sealLSP(t *testing.T, lsp LSP) LSP {
	t.Helper()
	lsp.Seal()
	if !lsp.ChecksumValid() {
		t.Fatalf("LSP %s did not validate after sealing", lsp.LSPID)
	}
	return lsp
}

func TestLSPIDAndFletcherChecksum(t *testing.T) {
	system := MustParseSystemID("0000.0001.0002")
	id, err := ParseLSPID("0000.0001.0002.03-07")
	if err != nil {
		t.Fatal(err)
	}
	if got, want := id.SystemID, system; got != want {
		t.Fatalf("system ID = %s, want %s", got, want)
	}
	if id.Pseudonode != 3 || id.Fragment != 7 {
		t.Fatalf("pseudonode/fragment = %d/%d, want 3/7", id.Pseudonode, id.Fragment)
	}
	if got, want := id.String(), "0000.0001.0002.03-07"; got != want {
		t.Fatalf("LSP-ID = %q, want %q", got, want)
	}
	if _, err := ParseLSPID("not-an-lsp-id"); !errors.Is(err, ErrInvalidLSPID) {
		t.Fatalf("bad LSP-ID error = %v, want ErrInvalidLSPID", err)
	}

	if got, want := Fletcher16([]byte{1, 2, 3, 4}), uint16(0x140a); got != want {
		t.Fatalf("Fletcher16 = %#04x, want %#04x", got, want)
	}

	pdu := []byte{0x11, 0x22, 0, 0, 0x33, 0x44, 0x55}
	checksum, err := ISO8473Checksum(pdu, 2)
	if err != nil {
		t.Fatal(err)
	}
	binary.BigEndian.PutUint16(pdu[2:4], checksum)
	if !CheckISO8473Checksum(pdu) {
		t.Fatalf("inserted checksum %#04x does not verify", checksum)
	}

	lsp := LSP{
		LSPID:             testLSPID(t, "0000.0001.0002.00-00"),
		SeqNum:            9,
		RemainingLifetime: DefaultRemainingLifetime,
		Attached:          true,
		Prefixes: []Prefix{{
			Prefix: netip.MustParsePrefix("198.51.100.0/24"),
			Metric: 17,
			UpDown: true,
		}, {
			Prefix: netip.MustParsePrefix("2001:db8::/32"),
			Metric: 20,
		}},
		Neighbors: []Neighbor{{
			LSPID:  testLSPID(t, "0000.0001.0003.00-00"),
			Metric: 10,
		}},
	}
	lsp = sealLSP(t, lsp)
	encoded, err := lsp.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := UnmarshalBinary(encoded)
	if err != nil {
		t.Fatal(err)
	}
	if decoded.LSPID != lsp.LSPID || decoded.SeqNum != lsp.SeqNum ||
		decoded.Checksum != lsp.Checksum || !decoded.Attached ||
		len(decoded.Prefixes) != 2 || decoded.Prefixes[0] != lsp.Prefixes[0] ||
		decoded.Prefixes[1] != lsp.Prefixes[1] ||
		len(decoded.Neighbors) != 1 || decoded.Neighbors[0] != lsp.Neighbors[0] {
		t.Fatalf("round trip mismatch:\n got %#v\nwant %#v", decoded, lsp)
	}

	// Lifetime is intentionally outside the checksum so that every router can
	// age a PDU without re-signing it.
	aged := lsp.Clone()
	aged.RemainingLifetime = 1
	if !aged.ChecksumValid() {
		t.Fatal("aging invalidated the LSP checksum")
	}

	tampered := lsp.Clone()
	tampered.Prefixes[0].Metric++
	tampered.Seal()
	if bytes.Equal(encoded, mustMarshal(t, tampered)) {
		t.Fatal("tampered payload produced identical wire bytes")
	}
	tampered.Checksum = lsp.Checksum
	if tampered.ChecksumValid() {
		t.Fatal("tampered payload passed checksum validation")
	}
	if _, err := UnmarshalBinary(encoded[:len(encoded)-1]); err == nil {
		t.Fatal("truncated LSP decoded without error")
	}
}

func mustMarshal(t *testing.T, lsp LSP) []byte {
	t.Helper()
	out, err := lsp.MarshalBinary()
	if err != nil {
		t.Fatalf("MarshalBinary: %v", err)
	}
	return out
}

func TestLSDBSequenceRules(t *testing.T) {
	db := NewLSDB(Level1)
	id := testLSPID(t, "0000.0001.0002.00-00")
	old := sealLSP(t, LSP{
		LSPID:             id,
		SeqNum:            2,
		RemainingLifetime: DefaultRemainingLifetime,
		Prefixes:          []Prefix{{Prefix: netip.MustParsePrefix("10.0.0.0/8"), Metric: 1}},
	})
	if installed, err := db.Put(old); err != nil || !installed {
		t.Fatalf("Put(old) = %v, %v", installed, err)
	}
	if _, err := db.Put(old); err != nil {
		t.Fatalf("duplicate Put: %v", err)
	}

	newer := old.Clone()
	newer.SeqNum++
	newer.Prefixes[0].Metric = 2
	newer.Seal()
	if installed, err := db.Put(newer); err != nil || !installed {
		t.Fatalf("Put(newer) = %v, %v", installed, err)
	}
	if _, err := db.Put(old); !errors.Is(err, ErrStaleLSP) {
		t.Fatalf("Put(stale) error = %v, want ErrStaleLSP", err)
	}

	conflict := newer.Clone()
	conflict.Prefixes[0].Metric = 99
	conflict.Seal()
	if _, err := db.Put(conflict); !errors.Is(err, ErrSequenceConflict) {
		t.Fatalf("Put(conflict) error = %v, want ErrSequenceConflict", err)
	}

	purge := newer.Purge()
	if purge.Checksum != newer.Checksum {
		t.Fatal("purge should not change a checksum that excludes lifetime")
	}
	if installed, err := db.Put(purge); err != nil || !installed {
		t.Fatalf("Put(purge) = %v, %v", installed, err)
	}
	got, ok := db.Get(id)
	if !ok || !got.IsPurge() {
		t.Fatalf("stored LSP is not purged: %#v", got)
	}
}
