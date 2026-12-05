package stirshaken

import (
	"crypto/ecdsa"
	"crypto/x509"
	"errors"
	"fmt"
	"strings"
	"time"
)

// DefaultFreshnessWindow is the default allowed absolute deviation between
// PASSporT iat and the verifier clock (RFC 8224 deployments commonly use 60s).
const DefaultFreshnessWindow = 60 * time.Second

// Call is the SIP call context handed to the verifier. All header values are
// raw header field values (without the header name).
type Call struct {
	// Identity is the raw Identity header value; empty when the INVITE has
	// no Identity header. A leading "Identity:" name is tolerated.
	Identity string
	// From is the raw From header field value.
	From string
	// To is the raw To header field value.
	To string
	// Date is the raw SIP Date header field value (used for skew checks and
	// Compact Form payload reconstruction).
	Date string
}

// Config configures a Verifier.
type Config struct {
	// Roots is the trust store of trusted STI-PA root certificates. Required
	// for chain validation; an empty pool rejects every chain.
	Roots *x509.CertPool
	// CertSource supplies x5u certificate chains, typically a populated
	// MemoryCertCache. Defaults to an empty cache.
	CertSource CertSource
	// AllowedInfoHosts is the trusted HTTPS domain allowlist for info/x5u.
	// Entries are host names; "example.com" trusts the zone and its
	// sub-domains, "*.example.com" matches sub-domains. Empty rejects all.
	AllowedInfoHosts []string

	// FreshnessWindow bounds |now - iat|. Defaults to 60s.
	FreshnessWindow time.Duration
	// DateSkewWindow bounds |SIP Date - iat|. Defaults to FreshnessWindow.
	DateSkewWindow time.Duration
	// Now overrides the clock (tests and deterministic SBCs). Defaults to
	// time.Now in UTC.
	Now func() time.Time
	// ReplayCache is the (origid, orig.tn, iat) replay cache. Defaults to a
	// cache with a 5 minute TTL.
	ReplayCache *ReplayCache
	// Policy is the mandatory-"A" number-segment table. nil disables the
	// downgrade policy.
	Policy *AttestationPolicy
	// EKU configures the leaf EKU/keyUsage gate. nil uses defaults.
	EKU *EKUConfig
	// TNAuthorizer optionally overrides TNAuthList coverage. When nil the
	// parsed list's CoversNumber rule is used.
	TNAuthorizer func(list *TNAuthList, normalizedOrigTN string) bool
}

// Result is the adjudication outcome of one Verify call.
type Result struct {
	// Allowed is true only when every check passed.
	Allowed bool
	// Code is the stable reject code (Code* constants) when Allowed is false.
	Code string
	// CheckedAt is the clock instant used for time checks.
	CheckedAt time.Time

	// Identity is the parsed Identity header (when parseable).
	Identity *Identity
	// Claims is the normalized, authenticated PASSporT claims.
	Claims *Claims
	// Compact reports whether the token used omitted-payload reconstruction.
	Compact bool
	// Leaf is the signing certificate from the validated x5u chain.
	Leaf *x509.Certificate
	// TNAuth is the parsed RFC 8226 TNAuthList of the leaf.
	TNAuth *TNAuthList
}

// Verifier is a reusable STIR/SHAKEN verification engine. Instances are safe
// for concurrent use when the injected CertSource/ReplayCache/Policy are.
type Verifier struct {
	cfg Config
}

// NewVerifier validates and defaults the configuration.
func NewVerifier(cfg Config) (*Verifier, error) {
	if cfg.FreshnessWindow <= 0 {
		cfg.FreshnessWindow = DefaultFreshnessWindow
	}
	if cfg.DateSkewWindow <= 0 {
		cfg.DateSkewWindow = cfg.FreshnessWindow
	}
	if cfg.Now == nil {
		cfg.Now = func() time.Time { return time.Now().UTC() }
	}
	if cfg.ReplayCache == nil {
		cfg.ReplayCache = NewReplayCache(5 * time.Minute)
	}
	if cfg.CertSource == nil {
		cfg.CertSource = NewMemoryCertCache()
	}
	if cfg.Roots == nil {
		cfg.Roots = x509.NewCertPool()
	}
	return &Verifier{cfg: cfg}, nil
}

// Config returns the effective configuration (mainly for inspection/tests).
func (v *Verifier) Config() Config { return v.cfg }

// Verify runs the full STIR/SHAKEN adjudication pipeline for call.
//
// On rejection it returns a non-nil *Result with Allowed=false and Code set,
// together with a wrapped sentinel error (errors.Is classifies the cause).
// On success it returns Allowed=true with the authenticated claims and
// certificate authorization.
func (v *Verifier) Verify(call *Call) (*Result, error) {
	if call == nil {
		call = &Call{}
	}
	now := v.cfg.Now().UTC()
	fail := func(code string, err error) (*Result, error) {
		return &Result{Allowed: false, Code: code, CheckedAt: now}, err
	}

	// The originating number is needed even for the no-Identity downgrade
	// adjudication, so extract it first.
	fromTN, err := ExtractSIPNumber(call.From)
	if err != nil {
		return fail(CodeMalformedIdentity, fmt.Errorf("%w: invalid From header: %v", ErrMalformedIdentity, err))
	}
	toTN, err := ExtractSIPNumber(call.To)
	if err != nil {
		return fail(CodeMalformedIdentity, fmt.Errorf("%w: invalid To header: %v", ErrMalformedIdentity, err))
	}

	// --- Missing Identity: downgrade policy or plain missing credential. ---
	if strings.TrimSpace(call.Identity) == "" {
		if perr := v.cfg.Policy.Check(fromTN, ""); perr != nil {
			return fail(CodeAttestDowngrade, perr)
		}
		return fail(CodeIdentityMissing, fmt.Errorf("%w: From=%s", ErrIdentityMissing, fromTN))
	}

	// --- 1. Parse Identity header + JWS structure and header contract. ---
	id, err := ParseIdentityHeaderField(call.Identity)
	if err != nil {
		code := CodeMalformedIdentity
		switch {
		case isErr(err, ErrUnsupportedAlg):
			code = CodeUnsupportedAlgorithm
		case isErr(err, ErrHeaderMismatch):
			code = CodeHeaderMismatch
		}
		return fail(code, err)
	}

	// --- 2. info/x5u exact match (done in parser) + domain allowlist. ---
	if err := id.CheckInfoDomain(v.cfg.AllowedInfoHosts); err != nil {
		return fail(CodeInfoDomainUntrusted, err)
	}

	// --- 3. Resolve injected x5u chain and validate chain/time/EKU/TNAuthList. ---
	chain, err := v.cfg.CertSource.CertChain(id.InfoURI)
	if err != nil {
		return fail(CodeCertUnavailable, err)
	}
	leaf, tnList, err := ValidateCertificateChain(chain, v.cfg.Roots, now, v.cfg.EKU)
	if err != nil {
		code := CodeCertChain
		switch {
		case isErr(err, ErrCertExpired):
			code = CodeCertExpired
		case isErr(err, ErrEKUNotPermitted):
			code = CodeEKUNotPermitted
		case isErr(err, ErrTNAuthListMissing):
			code = CodeTNAuthListMissing
		}
		return fail(code, err)
	}

	// --- 4. Resolve signed payload bytes and JWS signing input. ---
	var payloadBytes []byte
	var signingInput []byte
	var compactClaims bool

	switch {
	case id.FullyCompact:
		// RFC 8225 §7 "..<sig>": reconstruct the canonical protected
		// header from the validated Identity parameters and the payload
		// from the SIP headers.
		headerJSON, herr := CanonicalJSON(map[string]any{
			"alg": RequiredAlg, "typ": RequiredTyp, "ppt": RequiredPPT, "x5u": id.InfoURI,
		})
		if herr != nil {
			return fail(CodeMalformedIdentity, herr)
		}
		payloadBytes, err = ReconstructCompactPayload(call.From, call.To, call.Date)
		if err != nil {
			return fail(CodeMalformedIdentity, err)
		}
		headerB64 := base64URLEncode(headerJSON)
		payloadB64 := base64URLEncode(payloadBytes)
		signingInput = []byte(headerB64 + "." + payloadB64)
		compactClaims = true
	case id.Compact:
		// Task Compact Form "<headerB64>..<sigB64>": header is transmitted
		// and validated; reconstruct only the canonical payload.
		payloadBytes, err = ReconstructCompactPayload(call.From, call.To, call.Date)
		if err != nil {
			return fail(CodeMalformedIdentity, err)
		}
		payloadB64 := base64URLEncode(payloadBytes)
		signingInput = id.SigningInput(payloadB64)
		compactClaims = true
	default:
		payloadBytes = id.Payload
		signingInput = id.SigningInput(id.PayloadB64)
	}

	// --- 5. ES256 signature verification over the exact signing input. ---
	pub, ok := leaf.PublicKey.(*ecdsa.PublicKey)
	if !ok {
		return fail(CodeSignatureInvalid, fmt.Errorf("%w: leaf public key is %T, want *ecdsa.PublicKey", ErrSignatureInvalid, leaf.PublicKey))
	}
	if err := VerifyES256(pub, signingInput, id.Signature); err != nil {
		return fail(CodeSignatureInvalid, err)
	}

	// --- 6. Strict claims decoding. ---
	var claims *Claims
	if compactClaims {
		claims, err = DecodeCompactClaims(payloadBytes)
	} else {
		claims, err = DecodeClaims(payloadBytes)
	}
	if err != nil {
		return fail(CodeBadClaims, err)
	}
	claims, err = NormalizeClaims(claims)
	if err != nil {
		return fail(CodeBadClaims, err)
	}

	// --- 7. SIP <-> PASSporT number binding and anti-graft invariants. ---
	if claims.Orig.TN != fromTN {
		return fail(CodeNumberMismatch, fmt.Errorf("%w: PASSporT orig.tn=%s vs SIP From=%s",
			ErrNumberMismatch, claims.Orig.TN, fromTN))
	}
	if !containsDigit(claims.Dest.TN, toTN) {
		return fail(CodeDestinationGraft, fmt.Errorf("%w: SIP To=%s not in dest.tn=%v",
			ErrDestinationGraft, toTN, claims.Dest.TN))
	}

	// --- 8. TNAuthList scope authorization over the authenticated orig TN. ---
	authorizes := tnList.CoversNumber(claims.Orig.TN)
	if v.cfg.TNAuthorizer != nil {
		authorizes = v.cfg.TNAuthorizer(tnList, claims.Orig.TN)
	}
	if !authorizes {
		return fail(CodeTNAuthNotAuthorized, fmt.Errorf("%w: orig.tn=%s not covered by certificate TNAuthList",
			ErrTNAuthNotAuthorized, claims.Orig.TN))
	}

	// --- 9. Freshness vs clock and SIP Date skew. ---
	iat := time.Unix(claims.Iat, 0).UTC()
	if delta := absDuration(now.Sub(iat)); delta > v.cfg.FreshnessWindow {
		return fail(CodeStaleTimestamp, fmt.Errorf("%w: iat=%s differs from now=%s by %s > %s",
			ErrStaleTimestamp, iat.Format(time.RFC3339), now.Format(time.RFC3339), delta, v.cfg.FreshnessWindow))
	}
	if strings.TrimSpace(call.Date) != "" {
		dateTime, derr := ParseSIPDate(call.Date)
		if derr != nil {
			return fail(CodeMalformedIdentity, derr)
		}
		if skew := absDuration(iat.Sub(dateTime)); skew > v.cfg.DateSkewWindow {
			return fail(CodeDateSkew, fmt.Errorf("%w: iat=%s vs Date=%s skew=%s > %s",
				ErrDateSkew, iat.Format(time.RFC3339), dateTime.Format(time.RFC3339), skew, v.cfg.DateSkewWindow))
		}
	}

	// --- 10. Attestation downgrade adjudication against the segment table. ---
	if perr := v.cfg.Policy.Check(claims.Orig.TN, claims.Attest); perr != nil {
		return fail(CodeAttestDowngrade, perr)
	}

	// --- 11. Replay protection on (origid, orig.tn, iat). ---
	key := ReplayKey{OrigID: claims.OrigID, OrigTN: claims.Orig.TN, Iat: claims.Iat}
	if err := v.cfg.ReplayCache.CheckAndAdd(key, now); err != nil {
		return fail(CodeReplay, err)
	}

	return &Result{
		Allowed:   true,
		Code:      "",
		CheckedAt: now,
		Identity:  id,
		Claims:    claims,
		Compact:   claims.Compact,
		Leaf:      leaf,
		TNAuth:    tnList,
	}, nil
}

func containsDigit(set []string, n string) bool {
	for _, v := range set {
		if v == n {
			return true
		}
	}
	return false
}

func absDuration(d time.Duration) time.Duration {
	if d < 0 {
		return -d
	}
	return d
}

func isErr(err, target error) bool {
	return errors.Is(err, target)
}
