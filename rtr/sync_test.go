package rtr

import (
	"errors"
	"testing"
)

func v4Announce(t *testing.T, prefix string, maxLength uint8, asn uint32) PDU {
	t.Helper()
	pdu, err := NewIPv4Prefix(true, pfx(t, prefix), maxLength, asn)
	if err != nil {
		t.Fatal(err)
	}
	return pdu
}

func v4Withdraw(t *testing.T, prefix string, maxLength uint8, asn uint32) PDU {
	t.Helper()
	pdu, err := NewIPv4Prefix(false, pfx(t, prefix), maxLength, asn)
	if err != nil {
		t.Fatal(err)
	}
	return pdu
}

func aspaAnnounce(t *testing.T, customer uint32, providers ...uint32) PDU {
	t.Helper()
	pdu, err := NewASPA(true, customer, providers...)
	if err != nil {
		t.Fatal(err)
	}
	return pdu
}

func apply(t *testing.T, sync *Synchronizer, pdu PDU) {
	t.Helper()
	if err := sync.Apply(&pdu); err != nil {
		t.Fatalf("Apply(%s): %v", pdu.Type, err)
	}
}

func TestSynchronizerInitialSyncIsAtomic(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(7))

	prefix := v4Announce(t, "192.0.2.0/24", 24, 64500)
	aspa := aspaAnnounce(t, 64500, 64501)
	apply(t, sync, prefix)
	apply(t, sync, aspa)

	if snapshot := sync.Snapshot(); snapshot.Valid || snapshot.Len() != 0 {
		t.Fatalf("partial transaction leaked: valid=%v len=%d", snapshot.Valid, snapshot.Len())
	}

	apply(t, sync, NewEndOfData(7, 100))
	snapshot := sync.Snapshot()
	if !snapshot.Valid || snapshot.SessionID != 7 || snapshot.Serial != 100 || snapshot.Len() != 2 {
		t.Fatalf("snapshot = %+v, want session 7 serial 100 with 2 records", snapshot)
	}
	if _, ok := snapshot.LookupPrefix(pfx(t, "192.0.2.0/24"), 24, 64500); !ok {
		t.Fatal("prefix record missing after commit")
	}
	if record, ok := snapshot.LookupASPA(64500); !ok || len(record.Providers) != 1 || record.Providers[0] != 64501 {
		t.Fatalf("ASPA record = %+v, ok=%v", record, ok)
	}

	if got := snapshot.ROVTable().Validate(pfx(t, "192.0.2.0/24"), 64500); got.String() != "Valid" {
		t.Fatalf("snapshot ROV = %s, want Valid", got)
	}
	if got := snapshot.ASPATable().Authorized(64500, 64501); got.String() != "Provider+" {
		t.Fatalf("snapshot ASPA = %s, want Provider+", got)
	}
}

func TestSynchronizerDiffCommitKeepsOldSnapshotUntilEnd(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(7))
	apply(t, sync, v4Announce(t, "192.0.2.0/24", 24, 64500))
	apply(t, sync, v4Announce(t, "198.51.100.0/24", 24, 64501))
	apply(t, sync, NewEndOfData(7, 100))

	old := sync.Snapshot()
	apply(t, sync, NewCacheResponse(7))
	apply(t, sync, v4Withdraw(t, "192.0.2.0/24", 24, 64500))
	apply(t, sync, v4Announce(t, "203.0.113.0/24", 24, 64502))

	if got := sync.Snapshot(); got != old {
		t.Fatal("pending diff became visible before End of Data")
	}
	if old.Len() != 2 {
		t.Fatalf("published snapshot changed in place: len=%d", old.Len())
	}

	apply(t, sync, NewEndOfData(7, 101))
	current := sync.Snapshot()
	if current == old {
		t.Fatal("snapshot pointer was not switched at End of Data")
	}
	if current.Serial != 101 || current.Len() != 2 {
		t.Fatalf("new snapshot serial=%d len=%d, want 101/2", current.Serial, current.Len())
	}
	if _, ok := current.LookupPrefix(pfx(t, "192.0.2.0/24"), 24, 64500); ok {
		t.Fatal("withdrawn prefix is still present")
	}
	if _, ok := current.LookupPrefix(pfx(t, "203.0.113.0/24"), 24, 64502); !ok {
		t.Fatal("new prefix is missing")
	}
	if old.Len() != 2 {
		t.Fatalf("old snapshot was mutated: len=%d", old.Len())
	}
}

func TestSynchronizerCorruptDataAbortsTransaction(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(7))
	apply(t, sync, v4Announce(t, "192.0.2.0/24", 24, 64500))
	apply(t, sync, NewEndOfData(7, 100))
	old := sync.Snapshot()

	apply(t, sync, NewCacheResponse(7))
	err := sync.Apply(pduPtr(v4Announce(t, "192.0.2.0/24", 24, 64500)))
	if !errors.Is(err, ErrCorruptData) {
		t.Fatalf("duplicate announce error = %v, want CorruptData", err)
	}
	if err := sync.Apply(pduPtr(NewEndOfData(7, 101))); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("EndOfData after failed transaction = %v, want CorruptData", err)
	}
	if sync.Snapshot() != old {
		t.Fatal("failed transaction changed the published snapshot")
	}

	apply(t, sync, NewCacheResponse(7))
	err = sync.Apply(pduPtr(v4Withdraw(t, "203.0.113.0/24", 24, 64502)))
	if !errors.Is(err, ErrCorruptData) {
		t.Fatalf("unknown withdraw error = %v, want CorruptData", err)
	}
}

func TestSynchronizerCacheResetAndSessionChange(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(7))
	apply(t, sync, v4Announce(t, "192.0.2.0/24", 24, 64500))
	apply(t, sync, NewEndOfData(7, 100))

	apply(t, sync, NewCacheReset())
	if snapshot := sync.Snapshot(); snapshot.Valid || snapshot.Len() != 0 {
		t.Fatalf("CacheReset did not clear cache: valid=%v len=%d", snapshot.Valid, snapshot.Len())
	}

	apply(t, sync, NewCacheResponse(8))
	apply(t, sync, v4Announce(t, "198.51.100.0/24", 24, 64501))
	apply(t, sync, NewEndOfData(8, 200))
	snapshot := sync.Snapshot()
	if !snapshot.Valid || snapshot.SessionID != 8 || snapshot.Serial != 200 || snapshot.Len() != 1 {
		t.Fatalf("post-reset snapshot = %+v", snapshot)
	}
	if _, ok := snapshot.LookupPrefix(pfx(t, "192.0.2.0/24"), 24, 64500); ok {
		t.Fatal("old cache record survived CacheReset")
	}

	// A Cache Response with a new session ID must discard old data
	// immediately, before End of Data commits the rebuild.
	old := sync.Snapshot()
	apply(t, sync, NewCacheResponse(9))
	if got := sync.Snapshot(); got.Valid || got.Len() != 0 {
		t.Fatalf("session change did not clear old cache: valid=%v len=%d", got.Valid, got.Len())
	}
	apply(t, sync, v4Announce(t, "203.0.113.0/24", 24, 64502))
	apply(t, sync, NewEndOfData(9, 300))
	current := sync.Snapshot()
	if current.SessionID != 9 || current.Len() != 1 {
		t.Fatalf("new-session snapshot = %+v", current)
	}
	if old.Len() != 1 {
		t.Fatal("old snapshot was mutated during session change")
	}
}

func TestSynchronizerEndOfDataSessionMismatch(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(7))
	apply(t, sync, v4Announce(t, "192.0.2.0/24", 24, 64500))
	apply(t, sync, NewEndOfData(7, 100))
	old := sync.Snapshot()

	apply(t, sync, NewCacheResponse(7))
	apply(t, sync, v4Announce(t, "198.51.100.0/24", 24, 64501))
	err := sync.Apply(pduPtr(NewEndOfData(8, 101)))
	if !errors.Is(err, ErrCorruptData) {
		t.Fatalf("session mismatch error = %v, want CorruptData", err)
	}
	if sync.Snapshot() != old {
		t.Fatal("session mismatch changed published snapshot")
	}
}

func TestSynchronizerASPAReplacementAndUnknownWithdraw(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(1))
	apply(t, sync, aspaAnnounce(t, 64500, 64501))
	apply(t, sync, NewEndOfData(1, 10))

	apply(t, sync, NewCacheResponse(1))
	apply(t, sync, aspaAnnounce(t, 64500, 64502))
	apply(t, sync, NewEndOfData(1, 11))
	record, ok := sync.Snapshot().LookupASPA(64500)
	if !ok || len(record.Providers) != 1 || record.Providers[0] != 64502 {
		t.Fatalf("ASPA replacement = %+v, ok=%v", record, ok)
	}

	apply(t, sync, NewCacheResponse(1))
	err := sync.Apply(pduPtr(mustASPA(t, false, 64999)))
	if !errors.Is(err, ErrCorruptData) {
		t.Fatalf("unknown ASPA withdraw error = %v, want CorruptData", err)
	}
}

func TestSynchronizerRejectsPayloadOutsideTransactionAndRemoteError(t *testing.T) {
	sync := NewSynchronizer()
	if err := sync.Apply(pduPtr(v4Announce(t, "192.0.2.0/24", 24, 64500))); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("payload outside transaction = %v, want CorruptData", err)
	}

	apply(t, sync, NewCacheResponse(1))
	apply(t, sync, v4Announce(t, "192.0.2.0/24", 24, 64500))
	err := sync.Apply(pduPtr(NewErrorReport(CodeInternalError, nil, "boom")))
	var remote *RemoteError
	if !errors.As(err, &remote) || remote.Code != CodeInternalError {
		t.Fatalf("remote error = %v, want InternalError", err)
	}
	if sync.Snapshot().Valid {
		t.Fatal("remote error committed a transaction")
	}
}

func TestSynchronizerApplyAll(t *testing.T) {
	sync := NewSynchronizer()
	err := sync.ApplyAll([]PDU{
		NewCacheResponse(3),
		v4Announce(t, "192.0.2.0/24", 24, 64500),
		aspaAnnounce(t, 64500, 64501),
		NewEndOfData(3, 55),
	})
	if err != nil {
		t.Fatalf("ApplyAll: %v", err)
	}
	if snapshot := sync.Snapshot(); !snapshot.Valid || snapshot.Serial != 55 || snapshot.Len() != 2 {
		t.Fatalf("ApplyAll snapshot = %+v", snapshot)
	}
	query := sync.Query()
	if query.Type != TypeSerialQuery || query.SessionID != 3 || query.Serial != 55 {
		t.Fatalf("Query = %+v, want SerialQuery(3,55)", query)
	}

	empty := NewSynchronizer()
	if got := empty.Query(); got.Type != TypeResetQuery {
		t.Fatalf("empty Query type = %s, want ResetQuery", got.Type)
	}
}

func TestSynchronizerCacheResetMidTransaction(t *testing.T) {
	sync := NewSynchronizer()
	apply(t, sync, NewCacheResponse(1))
	apply(t, sync, v4Announce(t, "192.0.2.0/24", 24, 64500))
	apply(t, sync, NewCacheReset())

	if snapshot := sync.Snapshot(); snapshot.Valid || snapshot.Len() != 0 {
		t.Fatalf("mid-transaction reset left data: valid=%v len=%d", snapshot.Valid, snapshot.Len())
	}
	if err := sync.Apply(pduPtr(NewEndOfData(1, 1))); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("EndOfData after mid-transaction reset = %v, want CorruptData", err)
	}
}

func TestSynchronizerIPv6Prefix(t *testing.T) {
	sync := NewSynchronizer()
	v6, err := NewIPv6Prefix(true, pfx(t, "2001:db8::/32"), 48, 64500)
	if err != nil {
		t.Fatal(err)
	}
	if err := sync.ApplyAll([]PDU{
		NewCacheResponse(4),
		v6,
		NewEndOfData(4, 9),
	}); err != nil {
		t.Fatal(err)
	}
	snapshot := sync.Snapshot()
	if _, ok := snapshot.LookupPrefix(pfx(t, "2001:db8::/32"), 48, 64500); !ok {
		t.Fatal("IPv6 prefix missing from snapshot")
	}
	if got := snapshot.ROVTable().Validate(pfx(t, "2001:db8:1::/48"), 64500); got.String() != "Valid" {
		t.Fatalf("IPv6 ROV = %s, want Valid", got)
	}
}

func TestSynchronizerEndOfDataWithoutTransaction(t *testing.T) {
	sync := NewSynchronizer()
	if err := sync.Apply(pduPtr(NewEndOfData(1, 1))); !errors.Is(err, ErrCorruptData) {
		t.Fatalf("EndOfData without CacheResponse = %v, want CorruptData", err)
	}
}

func pduPtr(pdu PDU) *PDU { return &pdu }
