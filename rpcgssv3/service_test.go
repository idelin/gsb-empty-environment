package rpcgssv3_test

import (
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

func TestServiceDowngradeRejected(t *testing.T) {
	t.Run("context floor PRIVACY rejects INTEGRITY and NONE", func(t *testing.T) {
		policy := rpc.DefaultPolicy()
		policy.MinService = rpc.ServiceNone // context itself carries the floor
		h := newHarness(t, policy)
		handle := []byte("svc-floor-handle")
		h.seedParent(handle, rpc.PrincipalClosure{Principal: "p"}, rpc.ServicePrivacy)

		for _, got := range []rpc.Service{rpc.ServiceIntegrity, rpc.ServiceNone} {
			rec := buildRecord(dataSpec(handle, uint32(10+got), got, []byte("x")))
			_, err := h.ver.VerifyRecord(rec)
			requireErrIs(t, err, rpc.ErrServiceDowngrade)
		}

		// PRIVACY at/above the floor passes (payload sealed via the Wrap cb).
		privacyArgs := sealWithAESGCM(t, testWrapKey, []byte("ok"), 99)
		rec := buildRecord(dataSpec(handle, 99, rpc.ServicePrivacy, privacyArgs))
		dec := h.verify(rec)
		if dec.Action != rpc.ActionData {
			t.Fatalf("expected DATA decision, got %+v", dec)
		}
		if string(dec.Payload) != "ok" {
			t.Fatalf("unwrapped payload = %q", dec.Payload)
		}
	})

	t.Run("policy floor PRIVACY rejects lower service", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		handle := []byte("svc-policy-handle")
		// Context negotiated weakly; the global gateway policy still enforces.
		h.seedParent(handle, rpc.PrincipalClosure{Principal: "p"}, rpc.ServiceNone)

		rec := buildRecord(dataSpec(handle, 1, rpc.ServiceIntegrity, []byte("x")))
		_, err := h.ver.VerifyRecord(rec)
		requireErrIs(t, err, rpc.ErrServiceDowngrade)
	})

	t.Run("CREATE child service floor enforced", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("create-svc-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)

		// CREATE message itself is PRIVACY-protected (passes message gate),
		// but the requested child service INTEGRITY is below the strict floor.
		args := encodeCreateArgs(parent, testCB, rpc.ServiceIntegrity,
			encLabelAssertion(1, []byte("mac-label:secret")))
		sealed := sealWithAESGCM(t, testWrapKey, args, 1)
		rec := buildRecord(createSpec(parent, 1, rpc.ServicePrivacy, sealed))
		_, err := h.ver.VerifyRecord(rec, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrServiceDowngrade)
		if h.reg.ActiveCount() != 1 {
			t.Fatalf("failed CREATE must not register a child: active=%d", h.reg.ActiveCount())
		}
	})

	t.Run("unknown service enum rejected at parse", func(t *testing.T) {
		h := newHarness(t, rpc.DefaultPolicy())
		handle := []byte("svc-bad-enum")
		h.seedParent(handle, rpc.PrincipalClosure{}, rpc.ServiceNone)
		spec := dataSpec(handle, 1, rpc.Service(99), nil)
		// Build credential with raw service value 99 while keeping MIC valid
		// over the exact prefix (parse fails before MIC anyway).
		rec := buildRecord(spec)
		_, err := h.ver.VerifyRecord(rec)
		requireErrIs(t, err, rpc.ErrUnknownService)
	})
}
