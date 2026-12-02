package rpcgssv3_test

import (
	"errors"
	"fmt"
	"sync"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

func TestGSSProcRoutingAndEnumCoverage(t *testing.T) {
	h := newHarness(t, rpc.DefaultPolicy())

	// INIT / CONTINUE_INIT / LIST are parsed and dispatched without requiring
	// a registered handle or MIC callback enforcement.
	for _, tc := range []struct {
		proc   rpc.GSSProc
		action rpc.Action
	}{
		{rpc.GSSProcInit, rpc.ActionInit},
		{rpc.GSSProcContinueInit, rpc.ActionContinueInit},
		{rpc.GSSProcList, rpc.ActionList},
	} {
		spec := msgSpec{
			xid: 1, prog: 100003, vers: 4, proc: 0,
			gssProc: tc.proc, seq: 0, service: rpc.ServiceNone, handle: nil,
		}
		dec, err := h.ver.VerifyRecord(buildRecord(spec))
		if err != nil {
			t.Fatalf("%s routing: %v", tc.proc, err)
		}
		if dec.Action != tc.action {
			t.Fatalf("%s action = %v want %v", tc.proc, dec.Action, tc.action)
		}
	}

	// Every documented gss_proc value round-trips through the credential parser.
	for _, proc := range []rpc.GSSProc{
		rpc.GSSProcData, rpc.GSSProcInit, rpc.GSSProcContinueInit,
		rpc.GSSProcDestroy, rpc.GSSProcCreate, rpc.GSSProcList,
	} {
		cred, err := rpc.ParseCredential(encodeCredBody(3, proc, 1, rpc.ServiceIntegrity, []byte("h")))
		if err != nil {
			t.Fatalf("ParseCredential proc=%v: %v", proc, err)
		}
		if cred.Proc != proc {
			t.Fatalf("proc round-trip = %v want %v", cred.Proc, proc)
		}
	}

	// Every documented service value parses and ranks correctly.
	for _, svc := range []rpc.Service{rpc.ServiceNone, rpc.ServiceIntegrity, rpc.ServicePrivacy} {
		cred, err := rpc.ParseCredential(encodeCredBody(3, rpc.GSSProcData, 1, svc, []byte("h")))
		if err != nil {
			t.Fatalf("ParseCredential service=%v: %v", svc, err)
		}
		if cred.Service != svc || cred.Service.Rank() != int(svc) {
			t.Fatalf("service round-trip = %+v", cred.Service)
		}
	}

	badProc := encodeCredBody(3, rpc.GSSProc(9), 1, rpc.ServiceNone, nil)
	if _, err := rpc.ParseCredential(badProc); !errors.Is(err, rpc.ErrUnknownGSSProc) {
		t.Fatalf("unknown proc: expected ErrUnknownGSSProc, got %v", err)
	}
	badVersion := encodeCredBody(2, rpc.GSSProcData, 1, rpc.ServiceNone, nil)
	if _, err := rpc.ParseCredential(badVersion); !errors.Is(err, rpc.ErrBadCredVersion) {
		t.Fatalf("bad version: expected ErrBadCredVersion, got %v", err)
	}
}

func TestRegistryLifecycleAndChildDerivation(t *testing.T) {
	reg := rpc.NewRegistry(
		rpc.WithRegistryWindowWidth(8),
		rpc.WithHandleAllocator(func() []byte { return []byte("fixed-child-handle") }),
	)
	parent := rpc.NewContext(rpc.ContextSpec{
		Handle:     []byte("parent-handle"),
		Principal:  "root-principal",
		MinService: rpc.ServicePrivacy,
		Closure:    standardClosure(),
	})
	if err := reg.Register(parent); err != nil {
		t.Fatalf("register parent: %v", err)
	}
	if err := reg.Register(parent); !errors.Is(err, rpc.ErrContextExists) {
		t.Fatalf("duplicate register: expected ErrContextExists, got %v", err)
	}
	if _, err := reg.RequireActive([]byte("missing")); !errors.Is(err, rpc.ErrContextNotFound) {
		t.Fatalf("RequireActive missing: %v", err)
	}

	child, err := reg.CreateChild(parent, rpc.ChildSpec{
		Principal:        "root-principal",
		RequestedService: rpc.ServicePrivacy,
		Closure: rpc.PrincipalClosure{
			Principal: "root-principal",
			Labels:    []rpc.Label{{Format: 1, Value: []byte("mac-label:secret")}},
		},
	})
	if err != nil {
		t.Fatalf("CreateChild: %v", err)
	}
	if string(child.Handle()) != "fixed-child-handle" {
		t.Fatalf("allocator handle = %q", child.Handle())
	}
	if !bytesEqual(child.ParentHandle(), parent.Handle()) {
		t.Fatal("child parent handle mismatch")
	}

	// The deterministic allocator yields the same handle; a second child collides.
	if _, err := reg.CreateChild(parent, rpc.ChildSpec{RequestedService: rpc.ServiceNone}); !errors.Is(err, rpc.ErrContextExists) {
		t.Fatalf("duplicate child handle: expected ErrContextExists, got %v", err)
	}

	if _, err := reg.Revoke([]byte("parent-handle")); err != nil {
		t.Fatalf("revoke parent: %v", err)
	}
	if _, err := reg.RequireActive([]byte("parent-handle")); !errors.Is(err, rpc.ErrContextRevoked) {
		t.Fatalf("RequireActive revoked: %v", err)
	}
	if _, err := reg.Revoke([]byte("never-there")); !errors.Is(err, rpc.ErrContextNotFound) {
		t.Fatalf("revoke missing: %v", err)
	}
	if reg.ActiveCount() != 1 {
		t.Fatalf("active count = %d want 1 (child)", reg.ActiveCount())
	}
	if reg.Count() != 2 {
		t.Fatalf("registry count = %d want 2", reg.Count())
	}
}

func TestVerifierConcurrentHandles(t *testing.T) {
	const goroutines = 16
	const sequences = 20
	reg := rpc.NewRegistry(rpc.WithRegistryWindowWidth(32))
	ver := rpc.NewVerifier(reg, rpc.DefaultPolicy(), keyedMICFunc(nil, testMICKey))

	var wg sync.WaitGroup
	for i := 0; i < goroutines; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			handle := []byte(fmt.Sprintf("concurrent-handle-%02d", i))
			ctx := rpc.NewContext(rpc.ContextSpec{
				Handle: handle, Principal: "p", MinService: rpc.ServiceIntegrity, WindowWidth: 32,
			})
			if err := reg.Register(ctx); err != nil {
				t.Errorf("register handle %d: %v", i, err)
				return
			}
			for seq := uint32(0); seq < sequences; seq++ {
				record := buildRecord(dataSpec(handle, seq, rpc.ServiceIntegrity, []byte("concurrent-payload")))
				dec, err := ver.VerifyRecord(record)
				if err != nil {
					t.Errorf("handle %d seq %d verify: %v", i, seq, err)
					return
				}
				if dec.Action != rpc.ActionData || string(dec.Payload) != "concurrent-payload" {
					t.Errorf("handle %d seq %d bad decision %+v", i, seq, dec)
					return
				}
			}
		}(i)
	}
	wg.Wait()
	if reg.ActiveCount() != goroutines {
		t.Fatalf("active contexts = %d want %d", reg.ActiveCount(), goroutines)
	}
}

func bytesEqual(a, b []byte) bool {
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
