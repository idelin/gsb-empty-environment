package isis

import (
	"net/netip"
	"testing"
)

func newTestSynchronizer(t *testing.T, system string) (*Synchronizer, *LSDB, *LSDB) {
	t.Helper()
	l1 := NewLSDB(Level1)
	l2 := NewLSDB(Level2)
	return NewSynchronizer(MustParseSystemID(system), l1, l2), l1, l2
}

func TestCSNPAndPSNPDiff(t *testing.T) {
	a, db, _ := newTestSynchronizer(t, "0100.0000.0000")
	aLocal, err := a.Originate(Level1, LSP{
		LSPID:  testLSPID(t, "0100.0000.0000.00-00"),
		SeqNum: 5,
		Prefixes: []Prefix{{
			Prefix: netip.MustParsePrefix("10.1.0.0/16"),
			Metric: 10,
		}},
	})
	if err != nil {
		t.Fatal(err)
	}
	remoteNewer := sealLSP(t, LSP{
		LSPID:             testLSPID(t, "0300.0000.0000.00-00"),
		SeqNum:            4,
		RemainingLifetime: DefaultRemainingLifetime,
		Prefixes:          []Prefix{{Prefix: netip.MustParsePrefix("10.3.0.0/16"), Metric: 1}},
	})
	remoteOmitted := sealLSP(t, LSP{
		LSPID:             testLSPID(t, "0300.0000.0001.00-00"),
		SeqNum:            1,
		RemainingLifetime: DefaultRemainingLifetime,
		Prefixes:          []Prefix{{Prefix: netip.MustParsePrefix("10.4.0.0/16"), Metric: 1}},
	})
	oldRemote := remoteNewer.Clone()
	oldRemote.SeqNum = 2
	oldRemote.Seal()
	if installed, err := db.Put(oldRemote); err != nil || !installed {
		t.Fatalf("Put(old remote): %v, %v", installed, err)
	}
	if installed, err := db.Put(remoteOmitted); err != nil || !installed {
		t.Fatalf("Put(omitted remote): %v, %v", installed, err)
	}

	unknown := SNPEntry{
		LSPID:             testLSPID(t, "0400.0000.0000.00-00"),
		SeqNum:            1,
		RemainingLifetime: DefaultRemainingLifetime,
		Checksum:          0x1234,
	}
	csnp := CSNP{
		Level: Level1,
		Entries: []SNPEntry{
			EntryFromLSP(aLocal),
			EntryFromLSP(remoteNewer),
			unknown,
		},
	}
	// The remote summary contains an older copy of our own LSP and no entry
	// for remoteOmitted, so it must both receive our newer LSP and send us the
	// omitted one.  It must also ask for the truly newer/new unknown LSPs.
	csnp.Entries[0].SeqNum = aLocal.SeqNum - 2
	result, err := a.ReceiveCSNP(csnp)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := lspIDs(result.Updates), []LSPID{aLocal.LSPID, remoteOmitted.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("CSNP updates = %v, want %v", got, want)
	}
	if got, want := entryIDs(result.Requests), []LSPID{remoteNewer.LSPID, unknown.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("CSNP requests = %v, want %v", got, want)
	}
	if result.Accepted || len(result.SelfHealed) != 0 {
		t.Fatalf("unexpected CSNP result state: %#v", result)
	}

	// A PSNP is intentionally partial: the omitted LSP must not be flooded,
	// but the same per-entry newer/older rules still apply.
	psnp := PSNP{
		Level: Level1,
		Entries: []SNPEntry{
			csnp.Entries[0],
			EntryFromLSP(remoteNewer),
		},
	}
	result, err = a.ReceivePSNP(psnp)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := lspIDs(result.Updates), []LSPID{aLocal.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("PSNP updates = %v, want %v", got, want)
	}
	if got, want := entryIDs(result.Requests), []LSPID{remoteNewer.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("PSNP requests = %v, want %v", got, want)
	}
}

func TestCSNPPSNPBidirectionalFill(t *testing.T) {
	a, aDB, _ := newTestSynchronizer(t, "0100.0000.0000")
	b, bDB, _ := newTestSynchronizer(t, "0200.0000.0000")
	aLocal, err := a.Originate(Level1, LSP{
		LSPID:  testLSPID(t, "0100.0000.0000.00-00"),
		SeqNum: 1,
		Prefixes: []Prefix{{
			Prefix: netip.MustParsePrefix("192.0.2.0/24"),
			Metric: 1,
		}},
	})
	if err != nil {
		t.Fatal(err)
	}
	bLocal, err := b.Originate(Level1, LSP{
		LSPID:  testLSPID(t, "0200.0000.0000.00-00"),
		SeqNum: 1,
		Prefixes: []Prefix{{
			Prefix: netip.MustParsePrefix("198.51.100.0/24"),
			Metric: 1,
		}},
	})
	if err != nil {
		t.Fatal(err)
	}

	bCSNP, err := b.BuildCSNP(Level1)
	if err != nil {
		t.Fatal(err)
	}
	fromB, err := a.ReceiveCSNP(bCSNP)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := lspIDs(fromB.Updates), []LSPID{aLocal.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("A sends %v, want %v", got, want)
	}
	if got, want := entryIDs(fromB.Requests), []LSPID{bLocal.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("A requests %v, want %v", got, want)
	}

	// B satisfies A's PSNP request.  This is the other half of the exchange:
	// A had generated an update list and a request list from B's CSNP.
	requestResponse, err := b.ReceivePSNP(NewPSNP(Level1, fromB.Requests))
	if err != nil {
		t.Fatal(err)
	}
	if got, want := lspIDs(requestResponse.Updates), []LSPID{bLocal.LSPID}; !equalLSPIDs(got, want) {
		t.Fatalf("B response to PSNP = %v, want %v", got, want)
	}
	requested, err := b.LSPsForPSNP(Level1, fromB.Requests)
	if err != nil {
		t.Fatal(err)
	}
	if len(requested) != 1 || requested[0].LSPID != bLocal.LSPID {
		t.Fatalf("B returned requested LSPs %#v", requested)
	}
	if result, err := a.ReceiveLSP(Level1, requested[0]); err != nil || !result.Accepted {
		t.Fatalf("A ReceiveLSP(requested) = %#v, %v", result, err)
	}
	if _, ok := aDB.Get(bLocal.LSPID); !ok {
		t.Fatal("A did not install B's requested LSP")
	}

	// Conversely, A's update fills B's missing LSP.
	for _, update := range fromB.Updates {
		if result, err := b.ReceiveLSP(Level1, update); err != nil || !result.Accepted {
			t.Fatalf("B ReceiveLSP(update) = %#v, %v", result, err)
		}
	}
	if _, ok := bDB.Get(aLocal.LSPID); !ok {
		t.Fatal("B did not install A's update")
	}
	aCSNP, err := a.BuildCSNP(Level1)
	if err != nil {
		t.Fatal(err)
	}
	bCSNP, err = b.BuildCSNP(Level1)
	if err != nil {
		t.Fatal(err)
	}
	if entries, err := a.ReceiveCSNP(bCSNP); err != nil || len(entries.Requests) != 0 {
		t.Fatalf("A still has requests after fill: %#v, %v", entries, err)
	}
	if entries, err := b.ReceiveCSNP(aCSNP); err != nil || len(entries.Requests) != 0 {
		t.Fatalf("B still has requests after fill: %#v, %v", entries, err)
	}
}

func TestPurgeAndTamperSelfHealing(t *testing.T) {
	a, db, _ := newTestSynchronizer(t, "0100.0000.0000")
	id := testLSPID(t, "0100.0000.0000.00-00")
	original, err := a.Originate(Level1, LSP{
		LSPID:  id,
		SeqNum: 3,
		Prefixes: []Prefix{{
			Prefix: netip.MustParsePrefix("203.0.113.0/24"),
			Metric: 10,
		}},
	})
	if err != nil {
		t.Fatal(err)
	}

	tampered := original.Clone()
	tampered.SeqNum = original.SeqNum + 4
	tampered.Prefixes[0].Metric = 1
	tampered.Seal()
	result, err := a.ReceiveLSP(Level1, tampered)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.SelfHealed) != 1 {
		t.Fatalf("self-healed count = %d, want 1", len(result.SelfHealed))
	}
	healed := result.SelfHealed[0]
	if healed.SeqNum != tampered.SeqNum+1 {
		t.Fatalf("healed sequence = %d, want %d", healed.SeqNum, tampered.SeqNum+1)
	}
	if healed.RemainingLifetime == 0 || healed.Prefixes[0].Metric != 10 || !healed.ChecksumValid() {
		t.Fatalf("healed LSP did not preserve trusted payload: %#v", healed)
	}
	stored, ok := db.Get(id)
	if !ok || stored.SeqNum != healed.SeqNum || stored.Prefixes[0].Metric != 10 {
		t.Fatalf("LSDB does not contain healed LSP: %#v", stored)
	}

	purgeAttack := stored.Purge()
	result, err = a.ReceiveLSP(Level1, purgeAttack)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.SelfHealed) != 1 || result.SelfHealed[0].SeqNum != purgeAttack.SeqNum+1 {
		t.Fatalf("purge self-heal = %#v", result.SelfHealed)
	}

	csnp := CSNP{Level: Level1, Entries: []SNPEntry{{
		LSPID:             id,
		SeqNum:            result.SelfHealed[0].SeqNum + 10,
		RemainingLifetime: DefaultRemainingLifetime,
		Checksum:          result.SelfHealed[0].Checksum,
	}}}
	result, err = a.ReceiveCSNP(csnp)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.SelfHealed) != 1 || result.SelfHealed[0].SeqNum != csnp.Entries[0].SeqNum+1 {
		t.Fatalf("CSNP-driven self-heal = %#v", result.SelfHealed)
	}

	remote := sealLSP(t, LSP{
		LSPID:             testLSPID(t, "0200.0000.0000.00-00"),
		SeqNum:            7,
		RemainingLifetime: DefaultRemainingLifetime,
	})
	if installed, err := db.Put(remote); err != nil || !installed {
		t.Fatalf("Put(remote): %v, %v", installed, err)
	}
	result, err = a.ReceiveLSP(Level1, remote.Purge())
	if err != nil {
		t.Fatal(err)
	}
	if !result.Accepted || len(result.Updates) != 1 || !result.Updates[0].IsPurge() {
		t.Fatalf("remote purge result = %#v", result)
	}
	if got, ok := db.Get(remote.LSPID); !ok || !got.IsPurge() {
		t.Fatalf("remote purge not stored: %#v", got)
	}
}

func lspIDs(lsps []LSP) []LSPID {
	out := make([]LSPID, len(lsps))
	for i, lsp := range lsps {
		out[i] = lsp.LSPID
	}
	return out
}

func entryIDs(entries []SNPEntry) []LSPID {
	out := make([]LSPID, len(entries))
	for i, entry := range entries {
		out[i] = entry.LSPID
	}
	return out
}

func equalLSPIDs(a, b []LSPID) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
