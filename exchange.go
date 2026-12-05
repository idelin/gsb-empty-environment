package aceoscore

import (
	"encoding/hex"
	"time"
)

// OAuth Parameters CBOR Mappings labels registered by RFC 9203 (and RFC 9200
// for access_token) for the application/ace+cbor /authz-info exchange.
const (
	AceParamAccessToken       uint64 = 1  // access_token: bstr (CWT/COSE token bytes)
	AceParamNonce1            uint64 = 40 // nonce1: client nonce N1 (bstr)
	AceParamNonce2            uint64 = 42 // nonce2: server nonce N2 (bstr)
	AceParamClientRecipientID uint64 = 43 // ace_client_recipientid: ID1 (bstr)
	AceParamServerRecipientID uint64 = 44 // ace_server_recipientid: ID2 (bstr)
)

// MinNonceLength is the enforced minimum nonce length in bytes. RFC 9203
// examples use 8-byte nonces and the profile requires fresh random nonces;
// the RS policy floor is 8 bytes (64 bits).
const MinNonceLength = 8

// MaxNegotiatedIDLength is the sanity bound for exchanged Recipient IDs.
const MaxNegotiatedIDLength = 64

// AuthzInfoRequest is the CBOR map posted by the client to the RS
// /authz-info endpoint (Content-Format application/ace+cbor):
//
//	{ 1: <CWT/COSE token>, 40: N1, 43: ID1 }
type AuthzInfoRequest struct {
	AccessToken       []byte
	Nonce1            []byte
	ClientRecipientID []byte // ID1
}

// DecodeAuthzInfoRequest parses an /authz-info request CBOR map. Integer
// labels (RFC 9203) and textual parameter names are both accepted.
func DecodeAuthzInfoRequest(data []byte) (*AuthzInfoRequest, error) {
	v, err := DecodeCBOR(data)
	if err != nil {
		return nil, wrap(ErrCBOR, "decode authz-info request: %v", err)
	}
	m, err := asMap(v)
	if err != nil {
		return nil, wrap(ErrCBOR, "authz-info request must be a CBOR map: %v", err)
	}
	req := &AuthzInfoRequest{}
	req.AccessToken = pickBytes(m, []uint64{AceParamAccessToken}, []string{"access_token", "accessToken"})
	req.Nonce1 = pickBytes(m, []uint64{AceParamNonce1}, []string{"nonce1", "nonce_1", "N1"})
	req.ClientRecipientID = pickBytes(m,
		[]uint64{AceParamClientRecipientID},
		[]string{"ace_client_recipientid", "client_recipientid", "id1", "ID1"})
	return req, nil
}

// Encode serializes the request using the normative integer labels.
func (r *AuthzInfoRequest) Encode() []byte {
	e := NewEncoder()
	e.WriteMapHead(3)
	e.WriteUint(AceParamAccessToken)
	e.WriteBytes(r.AccessToken)
	e.WriteUint(AceParamNonce1)
	e.WriteBytes(r.Nonce1)
	e.WriteUint(AceParamClientRecipientID)
	e.WriteBytes(r.ClientRecipientID)
	return e.Bytes()
}

// AuthzInfoResponse is the RS 2.01 Created payload:
//
//	{ 42: N2, 44: ID2 }
type AuthzInfoResponse struct {
	Nonce2            []byte
	ServerRecipientID []byte // ID2
}

// DecodeAuthzInfoResponse parses an /authz-info response CBOR map.
func DecodeAuthzInfoResponse(data []byte) (*AuthzInfoResponse, error) {
	v, err := DecodeCBOR(data)
	if err != nil {
		return nil, wrap(ErrCBOR, "decode authz-info response: %v", err)
	}
	m, err := asMap(v)
	if err != nil {
		return nil, wrap(ErrCBOR, "authz-info response must be a CBOR map: %v", err)
	}
	resp := &AuthzInfoResponse{}
	resp.Nonce2 = pickBytes(m, []uint64{AceParamNonce2}, []string{"nonce2", "nonce_2", "N2"})
	resp.ServerRecipientID = pickBytes(m,
		[]uint64{AceParamServerRecipientID},
		[]string{"ace_server_recipientid", "server_recipientid", "id2", "ID2"})
	return resp, nil
}

// Encode serializes the response using the normative integer labels.
func (r *AuthzInfoResponse) Encode() []byte {
	e := NewEncoder()
	e.WriteMapHead(2)
	e.WriteUint(AceParamNonce2)
	e.WriteBytes(r.Nonce2)
	e.WriteUint(AceParamServerRecipientID)
	e.WriteBytes(r.ServerRecipientID)
	return e.Bytes()
}

// ValidateNonce enforces the nonce presence and minimum-length policy.
func ValidateNonce(n []byte, minLen int) error {
	if minLen <= 0 {
		minLen = MinNonceLength
	}
	if len(n) == 0 {
		return wrap(ErrNonceInvalid, "nonce is empty")
	}
	if len(n) < minLen {
		return wrap(ErrNonceInvalid, "nonce length %d below minimum %d", len(n), minLen)
	}
	return nil
}

// ValidateNegotiatedID enforces ID presence and sane length bounds.
func ValidateNegotiatedID(id []byte) error {
	if len(id) == 0 {
		return wrap(ErrRecipientIDConflict, "recipient identifier is empty")
	}
	if len(id) > MaxNegotiatedIDLength {
		return wrap(ErrRecipientIDCollision, "recipient identifier too long: %d bytes", len(id))
	}
	return nil
}

// GatewayConfig configures the RS token-verification and context-negotiation
// gateway.
type GatewayConfig struct {
	// Audience is this RS's identifier; every accepted CWT must carry it in
	// aud. Required.
	Audience string
	// Issuer, when set, requires the CWT iss to match exactly.
	Issuer string
	// Protector verifies/decrypts the COSE-protected CWT. Nil uses
	// PassthroughProtector (plain CWT CBOR).
	Protector CWTProtector
	// Clock supplies the current time; nil uses time.Now (UTC internally).
	Clock func() time.Time
	// Leeway allows clock skew for exp/nbf validation.
	Leeway time.Duration
	// MinNonceLength is the N1/N2 minimum byte length (default 8).
	MinNonceLength int
	// WindowSize is the Partial IV sliding bitmap width (default 64).
	WindowSize int
	// CTIStore provides CWT ID replay protection; nil uses a memory store.
	CTIStore CTIStore
	// Registry stores negotiated contexts; nil creates an in-memory registry.
	Registry *Registry
	// MaterialPolicy constrains accepted OSCORE algorithms and secret lengths.
	MaterialPolicy *MaterialPolicy
	// Generator produces N2 and ID2; nil uses CryptoNegotiationGenerator.
	Generator NegotiationGenerator
	// IDCollisionRetries bounds ID2 regeneration on collision.
	IDCollisionRetries int
}

// Gateway is the importable RS component: it verifies ACE CWT access tokens,
// performs the RFC 9203 /authz-info nonce/ID exchange, derives and registers
// the bidirectional OSCORE security context, and guards protected requests.
type Gateway struct {
	cfg       GatewayConfig
	protector CWTProtector
	cti       CTIStore
	registry  *Registry
	gen       NegotiationGenerator
	clock     func() time.Time
}

// NewGateway constructs a Gateway and applies secure defaults. It returns
// ErrConfiguration when the mandatory Audience is empty.
func NewGateway(cfg GatewayConfig) (*Gateway, error) {
	if cfg.Audience == "" {
		return nil, wrap(ErrConfiguration, "GatewayConfig.Audience is required (this RS identifier)")
	}
	g := &Gateway{cfg: cfg}
	g.protector = cfg.Protector
	if g.protector == nil {
		g.protector = PassthroughProtector{}
	}
	g.cti = cfg.CTIStore
	if g.cti == nil {
		g.cti = NewMemoryCTIStore()
	}
	g.registry = cfg.Registry
	if g.registry == nil {
		g.registry = NewRegistry()
	}
	g.gen = cfg.Generator
	if g.gen == nil {
		g.gen = NewCryptoNegotiationGenerator()
	}
	g.clock = cfg.Clock
	if g.clock == nil {
		g.clock = func() time.Time { return time.Now().UTC() }
	}
	if cfg.MinNonceLength <= 0 {
		g.cfg.MinNonceLength = MinNonceLength
	}
	if cfg.WindowSize <= 0 {
		g.cfg.WindowSize = DefaultReplayWindowSize
	}
	if cfg.IDCollisionRetries <= 0 {
		g.cfg.IDCollisionRetries = 8
	}
	return g, nil
}

// Registry exposes the context registry (for revocation, sweeps, lookup).
func (g *Gateway) Registry() *Registry { return g.registry }

// CTIStore exposes the CTI replay store.
func (g *Gateway) CTIStore() CTIStore { return g.cti }

// Now returns the gateway clock.
func (g *Gateway) Now() time.Time { return g.clock() }

// HandleAuthzInfoPayload decodes an /authz-info CBOR request payload, runs the
// full verification and negotiation, and returns the encoded 2.01 response
// payload together with the established context.
func (g *Gateway) HandleAuthzInfoPayload(payload []byte) ([]byte, *SecurityContext, error) {
	req, err := DecodeAuthzInfoRequest(payload)
	if err != nil {
		return nil, nil, err
	}
	resp, ctx, err := g.Establish(req)
	if err != nil {
		return nil, nil, err
	}
	return resp.Encode(), ctx, nil
}

// Establish runs the RFC 9203 RS-side exchange for a decoded request:
//
//  1. validate request fields (token present, N1 length, ID1 present);
//  2. invoke the injected COSE protector to obtain the CWT claims CBOR;
//  3. parse and strictly validate claims (iss/aud/exp/nbf/cti/scope/material);
//  4. generate fresh N2 and collision-free ID2;
//  5. derive Master Salt = salt || N1 || N2 and RFC 8613 keys/IV;
//  6. build and register the scope/lifetime-bound SecurityContext.
func (g *Gateway) Establish(req *AuthzInfoRequest) (*AuthzInfoResponse, *SecurityContext, error) {
	now := g.clock()

	if req == nil {
		return nil, nil, wrap(ErrMalformedToken, "nil authz-info request")
	}
	if len(req.AccessToken) == 0 {
		return nil, nil, wrap(ErrMalformedToken, "authz-info request missing access_token")
	}
	if err := ValidateNonce(req.Nonce1, g.cfg.MinNonceLength); err != nil {
		return nil, nil, err
	}
	if err := ValidateNegotiatedID(req.ClientRecipientID); err != nil {
		return nil, nil, err
	}

	claimsCBOR, err := g.protector.UnprotectCWT(req.AccessToken)
	if err != nil {
		return nil, nil, wrap(ErrTokenProtector, "protector rejected token: %v", err)
	}
	claims, err := ParseClaims(claimsCBOR)
	if err != nil {
		return nil, nil, err
	}

	policy := ValidationPolicy{
		Audience:       g.cfg.Audience,
		Issuer:         g.cfg.Issuer,
		Now:            g.clock,
		Leeway:         g.cfg.Leeway,
		CTIStore:       g.cti,
		MaterialPolicy: g.cfg.MaterialPolicy,
	}
	if err := claims.Validate(policy); err != nil {
		return nil, nil, err
	}

	// Allocate N2 and ID2 with cross-context collision protection. ID2 is the
	// RS Recipient ID and must be unique among the RS's Recipient IDs; it must
	// also differ from the client-chosen ID1 (the RS Sender ID).
	var n2, id2 []byte
	for attempt := 0; attempt < g.cfg.IDCollisionRetries; attempt++ {
		n2, err = g.gen.GenerateNonce()
		if err != nil {
			return nil, nil, err
		}
		if err := ValidateNonce(n2, g.cfg.MinNonceLength); err != nil {
			return nil, nil, err
		}
		id2, err = g.gen.GenerateServerRecipientID()
		if err != nil {
			return nil, nil, err
		}
		if err := ValidateNegotiatedID(id2); err != nil {
			return nil, nil, err
		}
		if bytesEqual(id2, req.ClientRecipientID) {
			continue
		}
		if _, busy := g.registry.ByRecipientID(id2); busy {
			continue
		}
		if _, busy := g.registry.BySenderID(id2); busy {
			continue
		}
		break
	}
	if len(id2) == 0 {
		return nil, nil, wrap(ErrRecipientIDCollision, "unable to allocate collision-free ID2")
	}

	masterSalt := CombineMasterSalt(claims.Material.Salt, req.Nonce1, n2)
	secrets, err := DeriveSecrets(claims.Material, masterSalt, req.ClientRecipientID, id2)
	if err != nil {
		return nil, nil, err
	}

	key := hex.EncodeToString(claims.CTI)
	ctx := &SecurityContext{
		Key:           key,
		CTI:           append([]byte(nil), claims.CTI...),
		MaterialID:    append([]byte(nil), claims.Material.ID...),
		ClientSubject: claims.Subject,
		Issuer:        claims.Issuer,
		Audience:      claims.Audience[0],
		Scope:         claims.Scope,
		Scopes:        append([]string(nil), claims.Scopes...),
		CreatedAt:     now,
		Material:      claims.Material,
		Nonce1:        append([]byte(nil), req.Nonce1...),
		Nonce2:        append([]byte(nil), n2...),
		MasterSalt:    secrets.MasterSalt,
		SenderID:      append([]byte(nil), req.ClientRecipientID...),
		RecipientID:   append([]byte(nil), id2...),
		IDContext:     append([]byte(nil), claims.Material.ContextID...),
		HKDFAlg:       claims.Material.HKDFAlg,
		AEADAlg:       claims.Material.AEADAlg,
		SenderKey:     secrets.SenderKey,
		RecipientKey:  secrets.RecipientKey,
		CommonIV:      secrets.CommonIV,
		Replay:        NewReplayWindow(g.cfg.WindowSize),
		state:         ContextActive,
	}
	if claims.IssuedAt != nil {
		ctx.IssuedAt = *claims.IssuedAt
	}
	if claims.NotBefore != nil {
		ctx.NotBefore = *claims.NotBefore
	}
	if claims.ExpiresAt != nil {
		ctx.ExpiresAt = *claims.ExpiresAt
	}

	if err := g.registry.Register(ctx, now); err != nil {
		return nil, nil, err
	}

	resp := &AuthzInfoResponse{
		Nonce2:            append([]byte(nil), n2...),
		ServerRecipientID: append([]byte(nil), id2...),
	}
	return resp, ctx, nil
}

// GuardRequest looks up the context selected by the OSCORE request kid
// (the client Sender ID = ID2, i.e. the RS Recipient ID) and enforces scope
// plus the Partial IV sliding-window replay check. It returns the context on
// success.
func (g *Gateway) GuardRequest(kid, partialIV []byte, requiredScope string) (*SecurityContext, error) {
	ctx, ok := g.registry.ByRecipientID(kid)
	if !ok {
		return nil, wrap(ErrContextNotFound, "no context for kid/RecipientID %x", kid)
	}
	if err := ctx.ObserveRequest(requiredScope, partialIV, g.clock()); err != nil {
		return nil, err
	}
	return ctx, nil
}

// RevokeContext immediately revokes a negotiated context by its local key.
func (g *Gateway) RevokeContext(key string) error {
	return g.registry.Revoke(key)
}

// RevokeToken revokes the context bound to a CWT ID and records the CTI in
// the CTI store (when it supports explicit revocation).
func (g *Gateway) RevokeToken(cti []byte) error {
	if revoker, ok := g.cti.(CTIRevoker); ok {
		revoker.Revoke(cti)
	}
	return g.registry.RevokeByCTI(cti)
}

// SweepExpiredContexts removes contexts whose token lifetime has elapsed.
func (g *Gateway) SweepExpiredContexts() int {
	return g.registry.SweepExpired(g.clock())
}
