package rpcgssv3_test

import (
	"errors"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

func TestReplayWindowBitmapSemantics(t *testing.T) {
	w := rpc.NewReplayWindow(4)

	// A normal increasing run slides the window.
	for _, seq := range []uint32{1, 2, 3, 4, 5} {
		if err := w.CheckAndUpdate(seq); err != nil {
			t.Fatalf("first run seq=%d: %v", seq, err)
		}
	}
	if high := w.High(); high != 5 {
		t.Fatalf("high = %d want 5", high)
	}

	// Exact duplicate of the high sequence.
	if err := w.CheckAndUpdate(5); !errors.Is(err, rpc.ErrSeqReplayed) {
		t.Fatalf("duplicate high: expected ErrSeqReplayed, got %v", err)
	}

	// After high=5 with width 4 the covered range is [2,5]; seq=1 is behind
	// the lower bound.
	if err := w.CheckAndUpdate(1); !errors.Is(err, rpc.ErrSeqTooOld) {
		t.Fatalf("old seq=1: expected ErrSeqTooOld, got %v", err)
	}

	// seq=2 is still inside the window and was seen.
	if err := w.CheckAndUpdate(2); !errors.Is(err, rpc.ErrSeqReplayed) {
		t.Fatalf("duplicate in window seq=2: expected ErrSeqReplayed, got %v", err)
	}

	// Advance and exercise bitmap shifting with holes.
	for _, seq := range []uint32{10, 11, 12} {
		if err := w.CheckAndUpdate(seq); err != nil {
			t.Fatalf("advance seq=%d: %v", seq, err)
		}
	}
	if err := w.CheckAndUpdate(12); !errors.Is(err, rpc.ErrSeqReplayed) {
		t.Fatalf("dup 12: %v", err)
	}
	// seq=9 is offset 3 from high=12 -> within width 4 and unseen.
	if err := w.CheckAndUpdate(9); err != nil {
		t.Fatalf("hole seq=9 should be accepted: %v", err)
	}
	if err := w.CheckAndUpdate(9); !errors.Is(err, rpc.ErrSeqReplayed) {
		t.Fatalf("dup hole 9: expected ErrSeqReplayed, got %v", err)
	}
	// Jumping far ahead clears the bitmap.
	if err := w.CheckAndUpdate(100); err != nil {
		t.Fatalf("jump 100: %v", err)
	}
	if err := w.CheckAndUpdate(10); !errors.Is(err, rpc.ErrSeqTooOld) {
		t.Fatalf("seq 10 after jump: expected ErrSeqTooOld, got %v", err)
	}

	// Width default and state helpers.
	def := rpc.NewReplayWindow(0)
	if def.Width() != rpc.DefaultWindowWidth {
		t.Fatalf("default width = %d", def.Width())
	}
}

func TestMaxSeqRule(t *testing.T) {
	if err := rpc.ValidateSequence(rpc.MaxSeq); err != nil {
		t.Fatalf("MAXSEQ itself (0x80000000) must be accepted: %v", err)
	}
	if err := rpc.ValidateSequence(rpc.MaxSeq + 1); !errors.Is(err, rpc.ErrSeqTooLarge) {
		t.Fatalf("MAXSEQ+1: expected ErrSeqTooLarge, got %v", err)
	}
	if err := rpc.ValidateSequence(0xffffffff); !errors.Is(err, rpc.ErrSeqTooLarge) {
		t.Fatalf("0xffffffff: expected ErrSeqTooLarge, got %v", err)
	}
}

func TestVerifyReplayBlocksDuplicateAndBehindWindow(t *testing.T) {
	policy := rpc.DefaultPolicy()
	policy.WindowWidth = 8
	h := newHarness(t, policy)
	handle := []byte("replay-handle")
	h.seedParent(handle, rpc.PrincipalClosure{Principal: "p"}, rpc.ServiceIntegrity)

	// First valid DATA call seq=100 with a correctly signed MIC.
	first := buildRecord(dataSpec(handle, 100, rpc.ServiceIntegrity, []byte("business-request-1")))
	dec := h.verify(first)
	if dec.Action != rpc.ActionData || string(dec.Payload) != "business-request-1" {
		t.Fatalf("first call decision = %+v", dec)
	}

	// Replaying the exact same record (valid MIC, same bytes) hits the window
	// and must be rejected before payload handling.
	_, err := h.ver.VerifyRecord(first)
	requireErrIs(t, err, rpc.ErrSeqReplayed)

	// A fresh sequence works.
	second := buildRecord(dataSpec(handle, 101, rpc.ServiceIntegrity, []byte("business-request-2")))
	h.verify(second)

	// Replay of seq=100 is still inside the width-8 window around high=101.
	_, err = h.ver.VerifyRecord(buildRecord(dataSpec(handle, 100, rpc.ServiceIntegrity, []byte("replay-old"))))
	requireErrIs(t, err, rpc.ErrSeqReplayed)

	// Advance beyond the window, then send a far-behind sequence.
	far := buildRecord(dataSpec(handle, 200, rpc.ServiceIntegrity, []byte("far")))
	h.verify(far)
	old := buildRecord(dataSpec(handle, 50, rpc.ServiceIntegrity, []byte("ancient")))
	_, err = h.ver.VerifyRecord(old)
	requireErrIs(t, err, rpc.ErrSeqTooOld)

	// MAXSEQ violation end-to-end even with a well-formed MIC.
	badMax := buildRecord(dataSpec(handle, rpc.MaxSeq+1, rpc.ServiceIntegrity, nil))
	_, err = h.ver.VerifyRecord(badMax)
	requireErrIs(t, err, rpc.ErrSeqTooLarge)
}

func TestReplayGateRunsBeforeUnwrap(t *testing.T) {
	policy := rpc.StrictStoragePolicy()
	policy.WindowWidth = 4
	h := newHarness(t, policy)
	handle := []byte("priv-replay-handle")
	h.seedParent(handle, rpc.PrincipalClosure{Principal: "p"}, rpc.ServicePrivacy)

	plain := []byte("secret-business-payload")
	sealed := sealWithAESGCM(t, testWrapKey, plain, 7)
	rec := buildRecord(dataSpec(handle, 7, rpc.ServicePrivacy, sealed))
	dec := h.verify(rec)
	if string(dec.Payload) != string(plain) {
		t.Fatalf("unwrap payload = %q", dec.Payload)
	}
	if h.unwrapCount() != 1 {
		t.Fatalf("unwrap calls = %d want 1", h.unwrapCount())
	}

	// Replay the sealed record: the window must reject it and the Wrap
	// callback must not be invoked again (no payload unpack on replay).
	_, err := h.ver.VerifyRecord(rec)
	requireErrIs(t, err, rpc.ErrSeqReplayed)
	if h.unwrapCount() != 1 {
		t.Fatalf("unwrap called after replay: count=%d want 1", h.unwrapCount())
	}
}
