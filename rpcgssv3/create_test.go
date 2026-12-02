package rpcgssv3_test

import (
	"bytes"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

const createParentHandle = "composite-parent-handle"

// buildCompositeCreateRecord builds a fully protected CREATE call:
// PRIVACY credential, HMAC MIC over the exact header prefix, AES-GCM sealed
// create arguments carrying label/privilege/multi-principal assertions.
func buildCompositeCreateRecord(t *testing.T, h *harness, parent []byte, seq uint32, cb []byte,
	svc rpc.Service, assertions ...[]byte) []byte {
	t.Helper()
	args := encodeCreateArgs(parent, cb, svc, assertions...)
	sealed := sealWithAESGCM(t, testWrapKey, args, seq)
	spec := createSpec(parent, seq, rpc.ServicePrivacy, sealed)
	spec.micKey = testMICKey
	return buildRecord(spec)
}

func TestCompositeCreateHappyPath(t *testing.T) {
	policy := rpc.StrictStoragePolicy()
	policy.WindowWidth = 16
	h := newHarness(t, policy)
	parent := []byte(createParentHandle)
	h.setMICKey(parent, testMICKey)
	h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)

	principal := []byte("tenant-admin")
	proof := proofForParent(parent, principal)
	assertions := [][]byte{
		encLabelAssertion(1, []byte("mac-label:secret")),
		encPrivilegeAssertion("fs.access", []uint32{1, 7}),
		encMultiPrincipalAssertion(principal, proof),
	}
	record := buildCompositeCreateRecord(t, h, parent, 42, testCB, rpc.ServicePrivacy, assertions...)

	// Exercise the streaming + Record Marking multi-fragment path end to end.
	framed := rpc.FrameRecord(record, 13)
	dec, err := h.ver.VerifyStream(bytes.NewReader(framed),
		rpc.FramePolicy{MaxMessageBytes: 1 << 20}, rpc.WithChannelBindings(testCB))
	if err != nil {
		t.Fatalf("composite CREATE verify: %v", err)
	}
	if dec.Action != rpc.ActionCreate {
		t.Fatalf("action = %v want CREATE", dec.Action)
	}
	if dec.Child == nil {
		t.Fatal("expected registered child context")
	}
	childHandle := dec.Child.Handle()
	if string(childHandle) != "child-handle-allocated" {
		t.Fatalf("child handle = %q", childHandle)
	}
	if !bytes.Equal(dec.Child.ParentHandle(), parent) {
		t.Fatalf("child parent handle = %x", dec.Child.ParentHandle())
	}
	if dec.Child.MinService() != rpc.ServicePrivacy {
		t.Fatalf("child min service = %v", dec.Child.MinService())
	}

	// Restricted closure contains exactly the accepted subset.
	closure := dec.Child.Closure()
	if len(closure.Labels) != 1 || closure.Labels[0].Format != 1 ||
		string(closure.Labels[0].Value) != "mac-label:secret" {
		t.Fatalf("restricted labels = %+v", closure.Labels)
	}
	if len(closure.Privileges) != 1 || closure.Privileges[0].ListName != "fs.access" ||
		len(closure.Privileges[0].IDs) != 2 || closure.Privileges[0].IDs[1] != 7 {
		t.Fatalf("restricted privileges = %+v", closure.Privileges)
	}
	if len(closure.AllowedPrincipals) != 1 || closure.AllowedPrincipals[0] != "tenant-admin" {
		t.Fatalf("restricted principals = %v", closure.AllowedPrincipals)
	}

	// Child is live in the registry and independent of the parent window.
	child, ok := h.reg.Get(childHandle)
	if !ok || !child.Active() {
		t.Fatal("child not active in registry")
	}
	if h.reg.ActiveCount() != 2 {
		t.Fatalf("active contexts = %d want 2", h.reg.ActiveCount())
	}
	if h.unwrapCount() != 1 {
		t.Fatalf("unwrap count = %d want 1", h.unwrapCount())
	}

	// The child context can carry its own protected DATA call with its own
	// replay window and keyed MIC.
	childKey := []byte("child-specific-mic-key")
	h.setMICKey(childHandle, childKey)
	childPlain := []byte("child-business-op")
	childSealed := sealWithAESGCM(t, testWrapKey, childPlain, 0)
	childSpec := dataSpec(childHandle, 0, rpc.ServicePrivacy, childSealed)
	childSpec.micKey = childKey
	childRecord := buildRecord(childSpec)
	childDec := h.verify(childRecord)
	if childDec.Action != rpc.ActionData || string(childDec.Payload) != string(childPlain) {
		t.Fatalf("child DATA decision = %+v payload=%q", childDec, childDec.Payload)
	}

	// The CREATE reply encoder yields a decodable child handle.
	reply := rpc.EncodeCreateReply(childHandle)
	replyDecoder := rpc.NewDecoder(reply)
	replyHandle, err := replyDecoder.Opaque(1024)
	if err != nil {
		t.Fatalf("decode CREATE reply: %v", err)
	}
	if !bytes.Equal(replyHandle, childHandle) || replyDecoder.Remaining() != 0 {
		t.Fatalf("CREATE reply round-trip mismatch handle=%x remaining=%d",
			replyHandle, replyDecoder.Remaining())
	}
}

func TestCreateLabelOverreachBlocked(t *testing.T) {
	cases := []struct {
		name  string
		label rpc.Label
	}{
		{"unknown label value", rpc.Label{Format: 1, Value: []byte("mac-label:top-secret")}},
		{"unknown label format", rpc.Label{Format: 99, Value: []byte("mac-label:secret")}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			h := newHarness(t, rpc.StrictStoragePolicy())
			parent := []byte("label-overreach-parent")
			h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
			assertion := encLabelAssertion(tc.label.Format, tc.label.Value)
			record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, assertion)
			_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
			requireErrIs(t, err, rpc.ErrLabelNotAuthorized)
			if h.reg.Count() != 1 {
				t.Fatalf("overreach CREATE must not create child, registry count=%d", h.reg.Count())
			}
		})
	}
}

func TestCreatePrivilegeOverreachBlocked(t *testing.T) {
	t.Run("id outside grant", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("priv-overreach-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		assertion := encPrivilegeAssertion("fs.access", []uint32{1, 3}) // 3 not granted in fs.access
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, assertion)
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrPrivilegeNotAuthorized)
	})
	t.Run("unknown list", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("priv-unknown-list-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		assertion := encPrivilegeAssertion("fs.admin", []uint32{1})
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, assertion)
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrPrivilegeNotAuthorized)
	})
	t.Run("malformed privilege set", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("priv-bad-encoding-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		badPriv := rpc.NewEncoder().
			U32(uint32(rpc.AssertionPrivilege)).String("fs.access").Opaque([]byte{1, 2, 3}).Bytes()
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, badPriv)
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrInvalidPrivilegeSet)
	})
}

func TestCreateMultiPrincipalProofAndClosure(t *testing.T) {
	t.Run("bad proof rejected", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("mp-badproof-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		assertion := encMultiPrincipalAssertion([]byte("tenant-admin"), []byte("forged-proof-bytes"))
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, assertion)
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrPrincipalProofInvalid)
	})
	t.Run("principal outside delegation closure", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("mp-overreach-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		rogue := []byte("root-superuser")
		proof := proofForParent(parent, rogue) // cryptographically valid but not authorized
		assertion := encMultiPrincipalAssertion(rogue, proof)
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, assertion)
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrMultiPrincipalDenied)
	})
	t.Run("proof verifier not configured fails closed", func(t *testing.T) {
		policy := rpc.StrictStoragePolicy()
		reg := rpc.NewRegistry(rpc.WithRegistryWindowWidth(policy.WindowWidth))
		parent := []byte("mp-nocb-parent")
		reg.Register(rpc.NewContext(rpc.ContextSpec{
			Handle: parent, Principal: "p", Closure: standardClosure(), MinService: rpc.ServicePrivacy,
		}))
		ver := rpc.NewVerifier(reg, policy, keyedMICFunc(map[string][]byte{}, testMICKey))
		ver.Unwrap = countingUnwrap(nil, nil)
		// deliberately leave VerifyPrincipalProof nil
		assertion := encMultiPrincipalAssertion([]byte("tenant-admin"), []byte("x"))
		args := encodeCreateArgs(parent, testCB, rpc.ServicePrivacy, assertion)
		sealed := sealWithAESGCM(t, testWrapKey, args, 1)
		record := buildRecord(createSpec(parent, 1, rpc.ServicePrivacy, sealed))
		_, err := ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrPrincipalProofMissing)
	})
}

func TestCreateChannelBindings(t *testing.T) {
	t.Run("digest mismatch rejected", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("cb-mismatch-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		otherCB := []byte("a-completely-different-transport-channel-digest")
		record := buildCompositeCreateRecord(t, h, parent, 1, otherCB, rpc.ServicePrivacy,
			encLabelAssertion(1, []byte("mac-label:secret")))
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrChannelBindingMismatch)
	})
	t.Run("transport bindings absent rejected", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("cb-missing-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy,
			encLabelAssertion(1, []byte("mac-label:secret")))
		_, err := h.ver.VerifyRecord(record) // no WithChannelBindings
		requireErrIs(t, err, rpc.ErrChannelBindingMissing)
	})
}

func TestCreateParentBindingAndState(t *testing.T) {
	t.Run("embedded parent handle mismatch", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		credParent := []byte("cred-parent-handle")
		argsParent := []byte("args-parent-handle-different")
		h.seedParent(credParent, standardClosure(), rpc.ServicePrivacy)
		args := encodeCreateArgs(argsParent, testCB, rpc.ServicePrivacy,
			encLabelAssertion(1, []byte("mac-label:secret")))
		sealed := sealWithAESGCM(t, testWrapKey, args, 1)
		record := buildRecord(createSpec(credParent, 1, rpc.ServicePrivacy, sealed))
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrParentHandleMismatch)
	})
	t.Run("unknown parent handle", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("never-registered-parent")
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy,
			encLabelAssertion(1, []byte("mac-label:secret")))
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrContextNotFound)
	})
	t.Run("revoked parent rejected", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("revoked-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		if _, err := h.reg.Revoke(parent); err != nil {
			t.Fatalf("revoke: %v", err)
		}
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy,
			encLabelAssertion(1, []byte("mac-label:secret")))
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrContextRevoked)
	})
	t.Run("orphan assertions with empty parent handle", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("bound-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		// Credential names the parent but the CREATE args carry an empty
		// parent handle (an unbound/orphan assertion request).
		args := encodeCreateArgs(nil, testCB, rpc.ServicePrivacy,
			encLabelAssertion(1, []byte("mac-label:secret")))
		sealed := sealWithAESGCM(t, testWrapKey, args, 1)
		record := buildRecord(createSpec(parent, 1, rpc.ServicePrivacy, sealed))
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrParentHandleMismatch)
	})
	t.Run("unknown assertion discriminant", func(t *testing.T) {
		h := newHarness(t, rpc.StrictStoragePolicy())
		parent := []byte("unknown-assert-parent")
		h.seedParent(parent, standardClosure(), rpc.ServicePrivacy)
		weird := rpc.NewEncoder().U32(42).Opaque([]byte("nonsense")).Bytes()
		record := buildCompositeCreateRecord(t, h, parent, 1, testCB, rpc.ServicePrivacy, weird)
		_, err := h.ver.VerifyRecord(record, rpc.WithChannelBindings(testCB))
		requireErrIs(t, err, rpc.ErrUnknownAssertion)
	})
}

func TestCreateFlavorAndVersionEnforcement(t *testing.T) {
	h := newHarness(t, rpc.DefaultPolicy())
	parent := []byte("flavor-parent")
	h.seedParent(parent, rpc.PrincipalClosure{}, rpc.ServiceNone)

	// Wrong credential flavor.
	spec := createSpec(parent, 1, rpc.ServiceNone, nil)
	spec.credFlavor = 1 // AUTH_SYS
	_, err := h.ver.VerifyRecord(buildRecord(spec))
	requireErrIs(t, err, rpc.ErrBadCredentialFlavor)

	// Wrong credential version (v1 instead of v3).
	spec2 := createSpec(parent, 2, rpc.ServiceNone, nil)
	spec2.credVer = 1
	_, err = h.ver.VerifyRecord(buildRecord(spec2))
	requireErrIs(t, err, rpc.ErrBadCredVersion)

	// Wrong RPC version.
	rec := buildRecord(createSpec(parent, 3, rpc.ServiceNone, nil))
	rec[8] = 0 // flip rpcvers high byte? rpcvers=2 encoded at bytes 8..11 as 00 00 00 02 -> set byte 11 to 3
	rec[11] = 3
	_, err = h.ver.VerifyRecord(rec)
	requireErrIs(t, err, rpc.ErrUnsupportedRPCVersion)

	// Non-CALL mtype.
	rec2 := buildRecord(createSpec(parent, 4, rpc.ServiceNone, nil))
	rec2[7] = 1 // mtype low byte: 0 -> 1 (REPLY)
	_, err = h.ver.VerifyRecord(rec2)
	requireErrIs(t, err, rpc.ErrUnsupportedMsgType)
}
