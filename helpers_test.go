package aceoscore

import (
	"bytes"
	"errors"
	"testing"
	"time"
)

// Fixed reference clock for deterministic tests (2026-12-06T00:00:00Z).
var testNow = time.Date(2026, 12, 6, 0, 0, 0, 0, time.UTC)

// RFC 9203 Figure 13 example N1.
var rfcExampleN1 = []byte{0x01, 0x8a, 0x27, 0x8f, 0x7f, 0xfa, 0xab, 0x55}

func testClock() func() time.Time {
	t := testNow
	return func() time.Time { return t }
}

func clockAt(t time.Time) func() time.Time {
	return func() time.Time { return t }
}

func mustEncode(t *testing.T, v any) []byte {
	t.Helper()
	b, err := MarshalCBOR(v)
	if err != nil {
		t.Fatalf("MarshalCBOR(%T): %v", v, err)
	}
	return b
}

func mustDecode(t *testing.T, data []byte) any {
	t.Helper()
	v, err := DecodeCBOR(data)
	if err != nil {
		t.Fatalf("DecodeCBOR: %v", err)
	}
	return v
}

// testMaterialMap builds a canonical RFC 9203 OSCORE_Input_Material CBOR map
// with the strong default OSCORE suite (HKDF-SHA256 = -10,
// AES-CCM-16-64-128 = 10).
func testMaterialMap() map[any]any {
	return map[any]any{
		uint64(OSMatLabelID):        []byte("material-client-0001"),
		uint64(OSMatLabelVersion):   uint64(OSCOREVersion),
		uint64(OSMatLabelMS):        bytes.Repeat([]byte{0x4d}, 32), // "M" master secret
		uint64(OSMatLabelHKDF):      int64(AlgHKDFSHA256),
		uint64(OSMatLabelAlg):       int64(AlgAESCCM1664128),
		uint64(OSMatLabelSalt):      []byte{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17},
		uint64(OSMatLabelContextID): []byte{0x0a, 0x0b, 0x0c},
	}
}

func testMaterialCBOR(t *testing.T) []byte {
	t.Helper()
	return mustEncode(t, testMaterialMap())
}

// cwtSpec parameterizes a CWT claims set for acceptance tests.
type cwtSpec struct {
	Issuer     string
	Subject    string
	Audience   any // string or []string
	ExpOffset  time.Duration
	NbfOffset  time.Duration
	IncludeExp bool
	IncludeNbf bool
	CTI        []byte
	Scope      any // string, []string, or []byte
	Material   map[any]any
	CNFExtra   map[any]any
}

func defaultCWTSpec() cwtSpec {
	return cwtSpec{
		Issuer:     "https://as.example.com",
		Subject:    "client-0001",
		Audience:   "rs-edge.example",
		ExpOffset:  time.Hour,
		NbfOffset:  -time.Minute,
		IncludeExp: true,
		IncludeNbf: true,
		CTI:        []byte{0x74, 0x69, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06},
		Scope:      "temperature_h firmware_p",
		Material:   testMaterialMap(),
	}
}

// buildCWTMap constructs the claims map (not yet encoded).
func buildCWTMap(spec cwtSpec) map[any]any {
	m := map[any]any{}
	if spec.Issuer != "" {
		m[uint64(CWTClaimIssuer)] = spec.Issuer
	}
	if spec.Subject != "" {
		m[uint64(CWTClaimSubject)] = spec.Subject
	}
	if spec.Audience != nil {
		m[uint64(CWTClaimAudience)] = spec.Audience
	}
	now := testNow
	m[uint64(CWTClaimIssuedAt)] = uint64(now.Unix())
	if spec.IncludeExp {
		m[uint64(CWTClaimExpiry)] = uint64(now.Add(spec.ExpOffset).Unix())
	}
	if spec.IncludeNbf {
		m[uint64(CWTClaimNotBefore)] = uint64(now.Add(spec.NbfOffset).Unix())
	}
	if spec.CTI != nil {
		m[uint64(CWTClaimCTI)] = spec.CTI
	}
	if spec.Scope != nil {
		m[uint64(CWTClaimScope)] = spec.Scope
	}
	cnf := map[any]any{}
	if spec.Material != nil {
		cnf[uint64(CNFKeyOSC)] = spec.Material
	}
	for k, v := range spec.CNFExtra {
		cnf[k] = v
	}
	if len(cnf) > 0 {
		m[uint64(CWTClaimConfirmation)] = cnf
	}
	return m
}

// buildCWT encodes the CWT claims set as plain CBOR (the token for the
// PassthroughProtector path).
func buildCWT(t *testing.T, spec cwtSpec) []byte {
	t.Helper()
	return mustEncode(t, buildCWTMap(spec))
}

// scriptedGenerator returns fixed N2/ID2 values.
type scriptedGenerator struct {
	n2  []byte
	id2 []byte
}

func (g scriptedGenerator) GenerateNonce() ([]byte, error) {
	return append([]byte(nil), g.n2...), nil
}

func (g scriptedGenerator) GenerateServerRecipientID() ([]byte, error) {
	return append([]byte(nil), g.id2...), nil
}

// queueGenerator returns scripted ID2 values in order (for collision retry
// tests); N2 is fixed.
type queueGenerator struct {
	n2      []byte
	n2Queue [][]byte
	idQueue [][]byte
	idx     int
	n2idx   int
}

func (g *queueGenerator) GenerateNonce() ([]byte, error) {
	if g.n2Queue != nil {
		if g.n2idx >= len(g.n2Queue) {
			return append([]byte(nil), g.n2Queue[len(g.n2Queue)-1]...), nil
		}
		v := g.n2Queue[g.n2idx]
		g.n2idx++
		return append([]byte(nil), v...), nil
	}
	return append([]byte(nil), g.n2...), nil
}

func (g *queueGenerator) GenerateServerRecipientID() ([]byte, error) {
	if g.idx >= len(g.idQueue) {
		return append([]byte(nil), g.idQueue[len(g.idQueue)-1]...), nil
	}
	id := g.idQueue[g.idx]
	g.idx++
	return append([]byte(nil), id...), nil
}

// newTestGateway builds a gateway wired to the fixed clock, an isolated CTI
// store on that clock, and deterministic N2/ID2.
func newTestGateway(t *testing.T, mutate func(*GatewayConfig)) *Gateway {
	t.Helper()
	cti := NewMemoryCTIStore()
	cti.SetClock(testClock())
	cfg := GatewayConfig{
		Audience:       "rs-edge.example",
		Issuer:         "https://as.example.com",
		Clock:          testClock(),
		Leeway:         0,
		MinNonceLength: MinNonceLength,
		WindowSize:     16,
		CTIStore:       cti,
		Generator:      scriptedGenerator{n2: bytes.Repeat([]byte{0x77}, 8), id2: []byte{0x22}},
	}
	if mutate != nil {
		mutate(&cfg)
	}
	gw, err := NewGateway(cfg)
	if err != nil {
		t.Fatalf("NewGateway: %v", err)
	}
	return gw
}

// validRequest builds the canonical client request: token + RFC N1 + ID1=0x11.
func validRequest(token []byte) *AuthzInfoRequest {
	return &AuthzInfoRequest{
		AccessToken:       token,
		Nonce1:            append([]byte(nil), rfcExampleN1...),
		ClientRecipientID: []byte{0x11},
	}
}

func establishOK(t *testing.T, gw *Gateway, req *AuthzInfoRequest) (*AuthzInfoResponse, *SecurityContext) {
	t.Helper()
	resp, ctx, err := gw.Establish(req)
	if err != nil {
		t.Fatalf("Establish failed: %v", err)
	}
	if resp == nil || ctx == nil {
		t.Fatal("Establish returned nil response/context")
	}
	return resp, ctx
}

// guardErr runs Gateway.GuardRequest and discards the returned context.
func guardErr(gw *Gateway, kid, partialIV []byte, requiredScope string) error {
	_, err := gw.GuardRequest(kid, partialIV, requiredScope)
	return err
}

func requireErrorCode(t *testing.T, err error, target error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("expected error wrapping %v, got %v", target, err)
	}
}
