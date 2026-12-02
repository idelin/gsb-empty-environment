package rpcgssv3_test

import (
	"bytes"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

func TestDestroyForgeryDefense(t *testing.T) {
	policy := rpc.DefaultPolicy()
	policy.WindowWidth = 16
	h := newHarness(t, policy)
	victim := []byte("victim-context-handle")
	attackerKey := []byte("attacker-own-mic-key")
	victimKey := []byte("victim-mic-key-secret")
	h.setMICKey(victim, victimKey)
	h.seedParent(victim, rpc.PrincipalClosure{Principal: "victim-principal"}, rpc.ServiceIntegrity)

	// 1) DESTROY with a garbage MIC is rejected and the context survives.
	badMIC := buildRecord(destroySpec(victim, 1).withMIC([]byte("not-a-valid-mic")))
	_, err := h.ver.VerifyRecord(badMIC)
	requireErrIs(t, err, rpc.ErrMICVerification)
	if ctx, ok := h.reg.Get(victim); !ok || !ctx.Active() {
		t.Fatal("victim context must remain active after bad-MIC DESTROY")
	}

	// 2) DESTROY signed with the wrong (attacker) key fails MIC verification.
	wrongKeySpec := destroySpec(victim, 2)
	wrongKeySpec.micKey = attackerKey
	wrongKeyRecord := buildRecord(wrongKeySpec)
	_, err = h.ver.VerifyRecord(wrongKeyRecord)
	requireErrIs(t, err, rpc.ErrMICVerification)
	if !mustCtx(t, h, victim).Active() {
		t.Fatal("victim must remain active after wrong-key DESTROY")
	}

	// 3) A valid DATA call consumes seq=3 on the shared window. Replaying a
	// DESTROY carrying seq=3 (valid MIC over its own header) is blocked by the
	// replay window and must not tear the context down.
	dataSpecWithKey := dataSpec(victim, 3, rpc.ServiceIntegrity, []byte("data"))
	dataSpecWithKey.micKey = victimKey
	h.verify(buildRecord(dataSpecWithKey))

	destroyReplaySpec := destroySpec(victim, 3)
	destroyReplaySpec.micKey = victimKey
	destroyReplayRecord := buildRecord(destroyReplaySpec)
	_, err = h.ver.VerifyRecord(destroyReplayRecord)
	requireErrIs(t, err, rpc.ErrSeqReplayed)
	if !mustCtx(t, h, victim).Active() {
		t.Fatal("victim must remain active after replayed DESTROY")
	}

	// 4) A DESTROY whose header bytes are tampered after signing fails the MIC
	// coverage check (the MIC binds the exact header prefix).
	tampered := buildRecord(destroySpec(victim, 4).withMICKey(victimKey))
	tampered = append([]byte(nil), tampered...)
	tampered[20] ^= 0xff // flip the RPC proc field inside the covered prefix
	_, err = h.ver.VerifyRecord(tampered)
	requireErrIs(t, err, rpc.ErrMICVerification)
	if !mustCtx(t, h, victim).Active() {
		t.Fatal("victim must remain active after tampered-header DESTROY")
	}

	// 5) DESTROY for an unknown handle is rejected.
	ghost := destroySpec([]byte("ghost-handle"), 1)
	ghost.micKey = victimKey
	_, err = h.ver.VerifyRecord(buildRecord(ghost))
	requireErrIs(t, err, rpc.ErrContextNotFound)

	// 6) The legitimate owner DESTROY with a fresh seq and valid MIC succeeds
	// and revokes exactly the named context.
	goodSpec := destroySpec(victim, 5)
	goodSpec.micKey = victimKey
	dec := h.verify(buildRecord(goodSpec))
	if dec.Action != rpc.ActionDestroy || dec.Destroyed == nil {
		t.Fatalf("expected DESTROY decision, got %+v", dec)
	}
	if ctx, _ := h.reg.Get(victim); ctx.Active() {
		t.Fatal("victim should be revoked after legitimate DESTROY")
	}

	// 7) Any further use of the revoked handle is refused.
	after := destroySpec(victim, 6)
	after.micKey = victimKey
	_, err = h.ver.VerifyRecord(buildRecord(after))
	requireErrIs(t, err, rpc.ErrContextRevoked)
	dataAfter := dataSpec(victim, 7, rpc.ServiceIntegrity, nil)
	dataAfter.micKey = victimKey
	_, err = h.ver.VerifyRecord(buildRecord(dataAfter))
	requireErrIs(t, err, rpc.ErrContextRevoked)

	// 8) Destroying a different active context does not touch the victim
	// (already revoked) and a second live context survives unrelated attacks.
	other := []byte("other-context")
	h.setMICKey(other, victimKey)
	h.seedParent(other, rpc.PrincipalClosure{Principal: "other"}, rpc.ServiceIntegrity)
	otherDestroy := destroySpec(other, 1)
	otherDestroy.micKey = victimKey
	h.verify(buildRecord(otherDestroy))
	if ctx, _ := h.reg.Get(other); ctx.Active() {
		t.Fatal("other context should be revoked by its own DESTROY")
	}
}

func TestDestroyMICCoversExactHeaderPrefix(t *testing.T) {
	// The injected MIC callback records the covered span; assert it equals the
	// canonical XDR prefix built by the client.
	policy := rpc.DefaultPolicy()
	reg := rpc.NewRegistry(rpc.WithRegistryWindowWidth(8))
	handle := []byte("prefix-coverage-handle")
	ctx := rpc.NewContext(rpc.ContextSpec{Handle: handle, Principal: "p", MinService: rpc.ServiceIntegrity})
	if err := reg.Register(ctx); err != nil {
		t.Fatal(err)
	}

	var coveredSeen []byte
	mic := func(_ *rpc.Call, _ *rpc.Context, covered, token []byte) error {
		coveredSeen = append([]byte(nil), covered...)
		if !bytes.Equal(hmacSHA256(testMICKey, covered), token) {
			t.Fatal("MIC token mismatch")
		}
		return nil
	}
	ver := rpc.NewVerifier(reg, policy, mic)

	spec := destroySpec(handle, 1)
	record := buildRecord(spec)
	if _, err := ver.VerifyRecord(record); err != nil {
		t.Fatalf("verify: %v", err)
	}
	wantPrefix := prefixBytes(spec)
	if !bytes.Equal(coveredSeen, wantPrefix) {
		t.Fatalf("MIC covered %d bytes, want exact prefix %d bytes", len(coveredSeen), len(wantPrefix))
	}
}

func mustCtx(t *testing.T, h *harness, handle []byte) *rpc.Context {
	t.Helper()
	ctx, ok := h.reg.Get(handle)
	if !ok {
		t.Fatalf("context %q missing", handle)
	}
	return ctx
}

// withMIC is a small spec helper used by the forgery test.
func (s msgSpec) withMIC(mic []byte) msgSpec {
	s.mic = mic
	return s
}

func (s msgSpec) withMICKey(key []byte) msgSpec {
	s.micKey = key
	return s
}
