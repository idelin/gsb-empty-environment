package rpcgssv3_test

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"sync"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

const testModulePackage = "formal.local/w03-fa9eb52e2f/rpcgssv3"

var (
	testMICKey   = []byte("mic-hmac-key-0123456789abcdef")
	testProofKey = []byte("principal-proof-key-0123456789")
	testWrapKey  = []byte("0123456789abcdef0123456789abcdef") // AES-256
	testCB       = func() []byte {
		sum := sha256.Sum256([]byte("tls-exporter:storage-frontend-channel"))
		return sum[:]
	}()
)

func hmacSHA256(key, data []byte) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(data)
	return mac.Sum(nil)
}

// keyedMICFunc verifies HMAC-SHA256 MIC tokens with a per-handle key when a
// context is resolved, falling back to the shared test key.
func keyedMICFunc(keys map[string][]byte, fallback []byte) rpc.MICFunc {
	return func(_ *rpc.Call, ctx *rpc.Context, covered, mic []byte) error {
		key := fallback
		if ctx != nil {
			if k, ok := keys[string(ctx.Handle())]; ok {
				key = k
			}
		}
		if !hmac.Equal(hmacSHA256(key, covered), mic) {
			return errors.New("test MIC mismatch")
		}
		return nil
	}
}

func proofForParent(parentHandle, principal []byte) []byte {
	mac := hmac.New(sha256.New, testProofKey)
	mac.Write(parentHandle)
	mac.Write(principal)
	return mac.Sum(nil)
}

func proofVerifier() rpc.PrincipalProofFunc {
	return func(parent *rpc.Context, principal, proof []byte) error {
		if !hmac.Equal(proofForParent(parent.Handle(), principal), proof) {
			return errors.New("test principal proof mismatch")
		}
		return nil
	}
}

func sealWithAESGCM(t *testing.T, key, plaintext []byte, seq uint32) []byte {
	t.Helper()
	block, err := aes.NewCipher(key)
	if err != nil {
		t.Fatalf("aes cipher: %v", err)
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		t.Fatalf("gcm: %v", err)
	}
	nonce := make([]byte, gcm.NonceSize())
	if _, err := rand.Read(nonce); err != nil {
		t.Fatalf("nonce: %v", err)
	}
	aad := make([]byte, 4)
	binary.BigEndian.PutUint32(aad, seq)
	return gcm.Seal(nonce, nonce, plaintext, aad)
}

// countingUnwrap returns an AES-GCM UnwrapFunc that records invocation count.
func countingUnwrap(calls *int, mu *sync.Mutex) rpc.UnwrapFunc {
	block, err := aes.NewCipher(testWrapKey)
	if err != nil {
		panic(err)
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		panic(err)
	}
	return func(_ *rpc.Call, _ *rpc.Context, seq uint32, sealed []byte) ([]byte, error) {
		if mu != nil {
			mu.Lock()
			*calls++
			mu.Unlock()
		}
		nonceSize := gcm.NonceSize()
		if len(sealed) < nonceSize {
			return nil, errors.New("sealed payload too short")
		}
		nonce, ciphertext := sealed[:nonceSize], sealed[nonceSize:]
		aad := make([]byte, 4)
		binary.BigEndian.PutUint32(aad, seq)
		return gcm.Open(nil, nonce, ciphertext, aad)
	}
}

// msgSpec describes one RPC call record to build.
type msgSpec struct {
	xid        uint32
	prog       uint32
	vers       uint32
	proc       uint32
	credVer    uint32
	gssProc    rpc.GSSProc
	seq        uint32
	service    rpc.Service
	handle     []byte
	micKey     []byte
	mic        []byte // explicit verifier body; when nil the MIC is signed over the prefix
	args       []byte
	credFlavor uint32
	verfFlavor uint32
	credBody   []byte // override the encoded rpc_gss_cred_t
}

func encodeCredBody(version uint32, proc rpc.GSSProc, seq uint32, svc rpc.Service, handle []byte) []byte {
	return rpc.NewEncoder().
		U32(version).
		U32(uint32(proc)).
		U32(seq).
		U32(uint32(svc)).
		Opaque(handle).
		Bytes()
}

func (s msgSpec) credEncoding() []byte {
	if s.credBody != nil {
		return s.credBody
	}
	version := s.credVer
	if version == 0 {
		version = rpc.GSSCredVersion3
	}
	return encodeCredBody(version, s.gssProc, s.seq, s.service, s.handle)
}

// prefixBytes returns the exact wire prefix (fixed RPC header + credential
// auth parameter) that the MIC must cover.
func prefixBytes(s msgSpec) []byte {
	credFlavor := s.credFlavor
	if credFlavor == 0 {
		credFlavor = rpc.RPCFlavorRPCSEC_GSS
	}
	return rpc.NewEncoder().
		U32(s.xid).U32(rpc.RPCMsgCall).U32(rpc.RPCVersion2).
		U32(s.prog).U32(s.vers).U32(s.proc).
		U32(credFlavor).Opaque(s.credEncoding()).
		Bytes()
}

// buildRecord encodes the full RPC record with a valid HMAC MIC unless an
// explicit mic body is supplied.
func buildRecord(s msgSpec) []byte {
	prefix := prefixBytes(s)
	mic := s.mic
	if mic == nil {
		key := s.micKey
		if key == nil {
			key = testMICKey
		}
		mic = hmacSHA256(key, prefix)
	}
	verfFlavor := s.verfFlavor
	if verfFlavor == 0 {
		verfFlavor = rpc.RPCFlavorRPCSEC_GSS
	}
	return rpc.NewEncoder().
		Raw(prefix).
		U32(verfFlavor).Opaque(mic).
		Raw(s.args).
		Bytes()
}

func dataSpec(handle []byte, seq uint32, svc rpc.Service, args []byte) msgSpec {
	return msgSpec{
		xid: 1000 + seq, prog: 100003, vers: 4, proc: 1,
		gssProc: rpc.GSSProcData, seq: seq, service: svc,
		handle: handle, args: args,
	}
}

func destroySpec(handle []byte, seq uint32) msgSpec {
	return msgSpec{
		xid: 5000 + seq, prog: 100003, vers: 4, proc: 0,
		gssProc: rpc.GSSProcDestroy, seq: seq, service: rpc.ServiceIntegrity,
		handle: handle,
	}
}

func createSpec(parentHandle []byte, seq uint32, svc rpc.Service, sealedArgs []byte) msgSpec {
	return msgSpec{
		xid: 7000 + seq, prog: 100003, vers: 4, proc: 0,
		gssProc: rpc.GSSProcCreate, seq: seq, service: svc,
		handle: parentHandle, args: sealedArgs,
	}
}

func encLabelAssertion(format uint32, label []byte) []byte {
	return rpc.NewEncoder().
		U32(uint32(rpc.AssertionLabel)).
		U32(format).Opaque(label).
		Bytes()
}

func encPrivilegeAssertion(listName string, ids []uint32) []byte {
	return rpc.NewEncoder().
		U32(uint32(rpc.AssertionPrivilege)).
		String(listName).
		Opaque(rpc.EncodePrivilegeIDs(ids)).
		Bytes()
}

func encMultiPrincipalAssertion(principal, proof []byte) []byte {
	return rpc.NewEncoder().
		U32(uint32(rpc.AssertionMultiPrincipal)).
		Opaque(principal).Opaque(proof).
		Bytes()
}

func encodeCreateArgs(parentHandle, cb []byte, svc rpc.Service, assertions ...[]byte) []byte {
	encoder := rpc.NewEncoder().
		Opaque(parentHandle).
		Opaque(cb).
		U32(uint32(svc)).
		U32(uint32(len(assertions)))
	for _, assertion := range assertions {
		encoder.Raw(assertion)
	}
	return encoder.Bytes()
}

func standardClosure() rpc.PrincipalClosure {
	return rpc.PrincipalClosure{
		Principal: "tenant-root",
		Labels: []rpc.Label{
			{Format: 1, Value: []byte("mac-label:secret")},
			{Format: 2, Value: []byte("sec-label:classified")},
		},
		Privileges: []rpc.PrivilegeGrant{
			{ListName: "fs.access", IDs: []uint32{1, 2, 7}},
			{ListName: "fs.mount", IDs: []uint32{3}},
		},
		AllowedPrincipals: []string{"tenant-admin", "storage-operator"},
	}
}

type harness struct {
	t           *testing.T
	reg         *rpc.Registry
	policy      rpc.Policy
	ver         *rpc.Verifier
	micKeys     map[string][]byte
	unwrapCalls int
	unwrapMu    sync.Mutex
}

func newHarness(t *testing.T, policy rpc.Policy) *harness {
	t.Helper()
	reg := rpc.NewRegistry(
		rpc.WithRegistryWindowWidth(policy.WindowWidth),
		rpc.WithHandleAllocator(func() []byte { return []byte("child-handle-allocated") }),
	)
	h := &harness{
		t:       t,
		reg:     reg,
		policy:  policy,
		micKeys: map[string][]byte{},
	}
	h.ver = rpc.NewVerifier(reg, policy, keyedMICFunc(h.micKeys, testMICKey))
	h.ver.VerifyPrincipalProof = proofVerifier()
	h.ver.Unwrap = func(call *rpc.Call, ctx *rpc.Context, seq uint32, sealed []byte) ([]byte, error) {
		return countingUnwrap(&h.unwrapCalls, &h.unwrapMu)(call, ctx, seq, sealed)
	}
	return h
}

func (h *harness) setMICKey(handle, key []byte) {
	h.micKeys[string(handle)] = key
}

func (h *harness) unwrapCount() int {
	h.unwrapMu.Lock()
	defer h.unwrapMu.Unlock()
	return h.unwrapCalls
}

func (h *harness) seedParent(handle []byte, closure rpc.PrincipalClosure, minService rpc.Service) *rpc.Context {
	h.t.Helper()
	ctx := rpc.NewContext(rpc.ContextSpec{
		Handle:      handle,
		Principal:   closure.Principal,
		Closure:     closure,
		MinService:  minService,
		WindowWidth: h.policy.WindowWidth,
	})
	if err := h.reg.Register(ctx); err != nil {
		h.t.Fatalf("register parent: %v", err)
	}
	return ctx
}

func (h *harness) verify(record []byte, opts ...rpc.Option) *rpc.Decision {
	h.t.Helper()
	dec, err := h.ver.VerifyRecord(record, opts...)
	if err != nil {
		h.t.Fatalf("VerifyRecord unexpected error: %v", err)
	}
	return dec
}

func requireErrIs(t *testing.T, err error, target error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("expected error wrapping %v, got %v", target, err)
	}
}

func mustErr(t *testing.T, fn func() error, target error) {
	t.Helper()
	err := fn()
	requireErrIs(t, err, target)
}
