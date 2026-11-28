package federation_test

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"reflect"
	"testing"
	"time"

	"formal.local/w29-0b61fd743c"
)

var testNow = time.Date(2030, time.January, 2, 3, 4, 5, 0, time.UTC)

type testSigner struct {
	algorithm string
	keyID     string
	private   crypto.Signer
}

func newECDSASigner(t *testing.T, keyID string) *testSigner {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate ECDSA key: %v", err)
	}
	return &testSigner{algorithm: "ES256", keyID: keyID, private: key}
}

func newRSASigner(t *testing.T, keyID string) *testSigner {
	t.Helper()
	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatalf("generate RSA key: %v", err)
	}
	return &testSigner{algorithm: "RS256", keyID: keyID, private: key}
}

func (signer *testSigner) jwks(t *testing.T) federation.JWKS {
	t.Helper()
	jwk, err := federation.PublicJWK(signer.private.Public())
	if err != nil {
		t.Fatalf("convert public key: %v", err)
	}
	jwk.KeyID = signer.keyID
	jwk.Algorithm = signer.algorithm
	jwk.Use = "sig"
	return federation.JWKS{Keys: []federation.JWK{jwk}}
}

func (signer *testSigner) sign(t *testing.T, claims map[string]any) string {
	t.Helper()
	header := map[string]any{
		"alg": signer.algorithm,
		"typ": "entity-statement+jwt",
		"kid": signer.keyID,
	}
	headerJSON, err := json.Marshal(header)
	if err != nil {
		t.Fatalf("marshal header: %v", err)
	}
	payloadJSON, err := json.Marshal(claims)
	if err != nil {
		t.Fatalf("marshal claims: %v", err)
	}
	encodedHeader := base64.RawURLEncoding.EncodeToString(headerJSON)
	encodedPayload := base64.RawURLEncoding.EncodeToString(payloadJSON)
	signingInput := []byte(encodedHeader + "." + encodedPayload)

	var signature []byte
	switch key := signer.private.(type) {
	case *ecdsa.PrivateKey:
		digest := sha256.Sum256(signingInput)
		r, s, err := ecdsa.Sign(rand.Reader, key, digest[:])
		if err != nil {
			t.Fatalf("sign ECDSA JWT: %v", err)
		}
		size := (key.Curve.Params().BitSize + 7) / 8
		signature = make([]byte, 2*size)
		r.FillBytes(signature[:size])
		s.FillBytes(signature[size:])
	case *rsa.PrivateKey:
		digest := sha256.Sum256(signingInput)
		signature, err = rsa.SignPKCS1v15(rand.Reader, key, crypto.SHA256, digest[:])
		if err != nil {
			t.Fatalf("sign RSA JWT: %v", err)
		}
	default:
		t.Fatalf("unsupported test key type %T", signer.private)
	}
	return encodedHeader + "." + encodedPayload + "." + base64.RawURLEncoding.EncodeToString(signature)
}

func entityConfiguration(
	t *testing.T,
	now time.Time,
	entityID string,
	signer *testSigner,
	hints []string,
	metadata map[string]any,
	policy map[string]any,
	constraints map[string]any,
) string {
	t.Helper()
	claims := map[string]any{
		"iss":  entityID,
		"sub":  entityID,
		"iat":  now.Add(-time.Minute).Unix(),
		"exp":  now.Add(time.Hour).Unix(),
		"jwks": signer.jwks(t),
	}
	if hints != nil {
		claims["authority_hints"] = hints
	}
	if metadata != nil {
		claims["metadata"] = metadata
	}
	if policy != nil {
		claims["metadata_policy"] = policy
	}
	if constraints != nil {
		claims["constraints"] = constraints
	}
	return signer.sign(t, claims)
}

func subordinateStatement(
	t *testing.T,
	now time.Time,
	issuerID string,
	issuer *testSigner,
	subjectID string,
	subjectJWKS federation.JWKS,
	expiresAt *int64,
	policy map[string]any,
	constraints map[string]any,
) string {
	t.Helper()
	exp := now.Add(time.Hour).Unix()
	if expiresAt != nil {
		exp = *expiresAt
	}
	claims := map[string]any{
		"iss":  issuerID,
		"sub":  subjectID,
		"iat":  now.Add(-time.Minute).Unix(),
		"exp":  exp,
		"jwks": subjectJWKS,
	}
	if policy != nil {
		claims["metadata_policy"] = policy
	}
	if constraints != nil {
		claims["constraints"] = constraints
	}
	return issuer.sign(t, claims)
}

type entitySpec struct {
	metadata    map[string]any
	policy      map[string]any
	constraints map[string]any
	hints       []string
}

type linkSpec struct {
	policy      map[string]any
	constraints map[string]any
	subjectJWKS *federation.JWKS
	expiresAt   *int64
}

func buildLinearChain(
	t *testing.T,
	now time.Time,
	ids []string,
	signers []*testSigner,
	entities []entitySpec,
	links []linkSpec,
) ([]string, federation.TrustAnchorSet) {
	t.Helper()
	if len(ids) != len(signers) || len(ids) != len(entities) {
		t.Fatalf("invalid chain fixture")
	}
	if len(links) != len(ids)-1 {
		t.Fatalf("invalid link fixture")
	}
	tokens := make([]string, 0, len(ids)+len(links))
	for i, entityID := range ids {
		hints := entities[i].hints
		if hints == nil && i > 0 {
			hints = []string{ids[i-1]}
		}
		tokens = append(tokens, entityConfiguration(
			t, now, entityID, signers[i], hints,
			entities[i].metadata, entities[i].policy, entities[i].constraints,
		))
	}
	for i, link := range links {
		subjectJWKS := signers[i+1].jwks(t)
		if link.subjectJWKS != nil {
			subjectJWKS = *link.subjectJWKS
		}
		tokens = append(tokens, subordinateStatement(
			t, now, ids[i], signers[i], ids[i+1], subjectJWKS,
			link.expiresAt, link.policy, link.constraints,
		))
	}
	anchors := federation.TrustAnchorSet{ids[0]: signers[0].jwks(t)}
	return tokens, anchors
}

func requireError(t *testing.T, err error, target error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error matching %v, got nil", target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("expected error matching %v, got %v", target, err)
	}
}

func metadataValues(t *testing.T, metadata map[string]any, key string) []any {
	t.Helper()
	value, ok := metadata[key]
	if !ok {
		t.Fatalf("metadata key %q is absent", key)
	}
	values, ok := value.([]any)
	if !ok {
		t.Fatalf("metadata key %q has type %T, want []any", key, value)
	}
	return values
}

func TestResolveTrustChainMergesPoliciesAndMetadata(t *testing.T) {
	taSigner := newRSASigner(t, "ta-rsa")
	intermediateSigner := newECDSASigner(t, "intermediate-ec")
	leafSigner := newECDSASigner(t, "leaf-ec")
	ids := []string{
		"https://ta.example.com",
		"https://intermediate.example.com",
		"https://rp.example.com/client",
	}
	signers := []*testSigner{taSigner, intermediateSigner, leafSigner}

	taPolicy := map[string]any{
		"openid_relying_party": map[string]any{
			"grant_types": map[string]any{
				"subset_of": []string{"authorization_code", "refresh_token"},
				"essential": true,
			},
			"id_token_signed_response_alg": map[string]any{
				"one_of":    []string{"ES256", "RS256"},
				"essential": true,
			},
			"redirect_uris": map[string]any{
				"subset_of": []string{"https://rp.example.com/cb", "https://rp.example.com/alt"},
			},
			"contacts": map[string]any{
				"add": []string{"mailto:security@example.com"},
			},
		},
	}
	intermediatePolicy := map[string]any{
		"openid_relying_party": map[string]any{
			"grant_types": map[string]any{
				"subset_of": []string{"authorization_code"},
			},
			"id_token_signed_response_alg": map[string]any{
				"one_of": []string{"ES256"},
			},
		},
	}
	defaultPolicy := map[string]any{
		"openid_relying_party": map[string]any{
			"token_endpoint_auth_method": map[string]any{
				"default": "private_key_jwt",
			},
		},
	}
	leafMetadata := map[string]any{
		"openid_relying_party": map[string]any{
			"grant_types":                  []string{"authorization_code"},
			"id_token_signed_response_alg": "ES256",
			"redirect_uris":                []string{"https://rp.example.com/cb"},
		},
	}

	tokens, anchors := buildLinearChain(
		t,
		testNow,
		ids,
		signers,
		[]entitySpec{
			{policy: taPolicy},
			{policy: intermediatePolicy},
			{metadata: leafMetadata},
		},
		[]linkSpec{
			{policy: defaultPolicy},
			{},
		},
	)
	chain, err := federation.ResolveTrustChain(ids[len(ids)-1], tokens, anchors, federation.WithNow(testNow))
	if err != nil {
		t.Fatalf("resolve valid trust chain: %v", err)
	}
	if got, want := chain.EntityIDs(), ids; !reflect.DeepEqual(got, want) {
		t.Fatalf("entity path = %v, want %v", got, want)
	}
	if chain.TrustAnchorID != ids[0] || chain.LeafEntityID != ids[len(ids)-1] {
		t.Fatalf("unexpected chain endpoints: %q -> %q", chain.TrustAnchorID, chain.LeafEntityID)
	}

	rp, err := chain.MetadataFor("openid_relying_party")
	if err != nil {
		t.Fatalf("read merged metadata: %v", err)
	}
	if got, want := metadataValues(t, rp, "grant_types"), []any{"authorization_code"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("grant_types = %v, want %v", got, want)
	}
	if got := rp["id_token_signed_response_alg"]; got != "ES256" {
		t.Fatalf("id_token_signed_response_alg = %v, want ES256", got)
	}
	if got := rp["token_endpoint_auth_method"]; got != "private_key_jwt" {
		t.Fatalf("default was not applied: %v", got)
	}
	if got, want := metadataValues(t, rp, "contacts"), []any{"mailto:security@example.com"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("add was not applied: %v, want %v", got, want)
	}

	policy := chain.PolicyFor("openid_relying_party")
	if got, want := policy["id_token_signed_response_alg"].OneOf, []any{"ES256"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("effective one_of = %v, want %v", got, want)
	}
	if policy["id_token_signed_response_alg"].Essential == nil || !*policy["id_token_signed_response_alg"].Essential {
		t.Fatalf("essential must remain true after merging")
	}
}

func TestIntermediateCannotBroadenOneOf(t *testing.T) {
	signers := []*testSigner{
		newECDSASigner(t, "ta"),
		newECDSASigner(t, "intermediate"),
		newECDSASigner(t, "leaf"),
	}
	ids := []string{"https://ta.example.com", "https://int.example.com", "https://rp.example.com"}
	tokens, anchors := buildLinearChain(
		t,
		testNow,
		ids,
		signers,
		[]entitySpec{
			{policy: map[string]any{"openid_relying_party": map[string]any{
				"id_token_signed_response_alg": map[string]any{"one_of": []string{"ES256", "RS256"}},
			}}},
			{policy: map[string]any{"openid_relying_party": map[string]any{
				"id_token_signed_response_alg": map[string]any{"one_of": []string{"ES256", "HS256"}},
			}}},
			{},
		},
		[]linkSpec{{}, {}},
	)
	_, err := federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
	requireError(t, err, federation.ErrPolicyConflict)
}

func TestLeafMetadataViolationRejected(t *testing.T) {
	signers := []*testSigner{
		newECDSASigner(t, "ta"),
		newECDSASigner(t, "intermediate"),
		newECDSASigner(t, "leaf"),
	}
	ids := []string{"https://ta.example.com", "https://int.example.com", "https://rp.example.com"}
	tokens, anchors := buildLinearChain(
		t,
		testNow,
		ids,
		signers,
		[]entitySpec{
			{policy: map[string]any{"openid_relying_party": map[string]any{
				"id_token_signed_response_alg": map[string]any{"one_of": []string{"ES256", "RS256"}},
			}}},
			{policy: map[string]any{"openid_relying_party": map[string]any{
				"id_token_signed_response_alg": map[string]any{"one_of": []string{"ES256"}},
			}}},
			{metadata: map[string]any{"openid_relying_party": map[string]any{
				"id_token_signed_response_alg": "RS256",
			}}},
		},
		[]linkSpec{{}, {}},
	)
	_, err := federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
	requireError(t, err, federation.ErrMetadataViolation)
}

func TestSubordinateJWKSMismatchRejected(t *testing.T) {
	signers := []*testSigner{
		newECDSASigner(t, "ta"),
		newECDSASigner(t, "intermediate"),
		newECDSASigner(t, "leaf"),
	}
	ids := []string{"https://ta.example.com", "https://int.example.com", "https://rp.example.com"}
	wrongKeys := newECDSASigner(t, "leaf").jwks(t)
	tokens, anchors := buildLinearChain(
		t,
		testNow,
		ids,
		signers,
		[]entitySpec{{}, {}, {}},
		[]linkSpec{{}, {subjectJWKS: &wrongKeys}},
	)
	_, err := federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
	if err == nil || (!errors.Is(err, federation.ErrInvalidSignature) && !errors.Is(err, federation.ErrUntrustedKey)) {
		t.Fatalf("expected signature/key mismatch rejection, got %v", err)
	}
}

func TestMaxPathLengthConstraint(t *testing.T) {
	ids := []string{"https://ta.example.com", "https://int.example.com", "https://rp.example.com"}
	tests := []struct {
		name      string
		maxLength int
		wantErr   bool
	}{
		{name: "zero intermediary allowed but one present", maxLength: 0, wantErr: true},
		{name: "one intermediary allowed", maxLength: 1, wantErr: false},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			signers := []*testSigner{
				newECDSASigner(t, "ta"),
				newECDSASigner(t, "intermediate"),
				newECDSASigner(t, "leaf"),
			}
			tokens, anchors := buildLinearChain(
				t,
				testNow,
				ids,
				signers,
				[]entitySpec{{}, {}, {}},
				[]linkSpec{
					{constraints: map[string]any{"max_path_length": test.maxLength}},
					{},
				},
			)
			_, err := federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
			if test.wantErr {
				requireError(t, err, federation.ErrMaxPathLength)
			} else if err != nil {
				t.Fatalf("max_path_length should permit chain: %v", err)
			}
		})
	}
}

func TestNamingConstraints(t *testing.T) {
	tests := []struct {
		name        string
		leafID      string
		constraints map[string]any
		wantErr     bool
	}{
		{
			name:        "permitted namespace violation",
			leafID:      "https://rp.attacker.test",
			constraints: map[string]any{"naming_constraints": map[string]any{"permitted": []string{"example.com"}}},
			wantErr:     true,
		},
		{
			name:        "suffix boundary is not a match",
			leafID:      "https://notexample.com",
			constraints: map[string]any{"naming_constraints": map[string]any{"permitted": []string{"example.com"}}},
			wantErr:     true,
		},
		{
			name:        "excluded namespace",
			leafID:      "https://rp.attacker.test",
			constraints: map[string]any{"naming_constraints": map[string]any{"excluded": []string{"attacker.test"}}},
			wantErr:     true,
		},
		{
			name:        "permitted subdomain",
			leafID:      "https://rp.example.com",
			constraints: map[string]any{"naming_constraints": map[string]any{"permitted": []string{"example.com"}}},
			wantErr:     false,
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			signers := []*testSigner{
				newECDSASigner(t, "ta"),
				newECDSASigner(t, "intermediate"),
				newECDSASigner(t, "leaf"),
			}
			ids := []string{"https://ta.example.com", "https://int.example.com", test.leafID}
			tokens, anchors := buildLinearChain(
				t,
				testNow,
				ids,
				signers,
				[]entitySpec{
					{constraints: test.constraints},
					{},
					{},
				},
				[]linkSpec{{}, {}},
			)
			_, err := federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
			if test.wantErr {
				requireError(t, err, federation.ErrNamingConstraint)
			} else if err != nil {
				t.Fatalf("naming constraint should permit entity: %v", err)
			}
		})
	}
}

func TestEntityLoopRejected(t *testing.T) {
	leafID := "https://leaf.example.com"
	intermediateID := "https://intermediate.example.com"
	trustAnchorID := "https://ta.example.com"
	leafSigner := newECDSASigner(t, "leaf")
	intermediateSigner := newECDSASigner(t, "intermediate")
	trustAnchorSigner := newECDSASigner(t, "ta")

	leafEC := entityConfiguration(t, testNow, leafID, leafSigner, []string{intermediateID}, nil, nil, nil)
	intermediateEC := entityConfiguration(t, testNow, intermediateID, intermediateSigner, []string{leafID}, nil, nil, nil)
	intermediateAboutLeaf := subordinateStatement(
		t, testNow, intermediateID, intermediateSigner, leafID, leafSigner.jwks(t), nil, nil, nil,
	)
	leafAboutIntermediate := subordinateStatement(
		t, testNow, leafID, leafSigner, intermediateID, intermediateSigner.jwks(t), nil, nil, nil,
	)
	anchors := federation.TrustAnchorSet{trustAnchorID: trustAnchorSigner.jwks(t)}
	tokens := []string{leafEC, intermediateEC, intermediateAboutLeaf, leafAboutIntermediate}

	_, err := federation.ResolveTrustChain(leafID, tokens, anchors, federation.WithNow(testNow))
	requireError(t, err, federation.ErrCycle)
}

func TestExpiredSubordinateStatementRejected(t *testing.T) {
	ids := []string{"https://ta.example.com", "https://int.example.com", "https://rp.example.com"}
	signers := []*testSigner{
		newECDSASigner(t, "ta"),
		newECDSASigner(t, "intermediate"),
		newECDSASigner(t, "leaf"),
	}
	expired := testNow.Add(-time.Second).Unix()
	tokens, anchors := buildLinearChain(
		t,
		testNow,
		ids,
		signers,
		[]entitySpec{{}, {}, {}},
		[]linkSpec{{expiresAt: &expired}, {}},
	)
	_, err := federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
	requireError(t, err, federation.ErrExpired)
}

func TestPolicyConflictRules(t *testing.T) {
	tests := []struct {
		name   string
		levels []map[string]any
	}{
		{
			name: "subset and superset are disjoint",
			levels: []map[string]any{
				{"openid_relying_party": map[string]any{
					"grant_types": map[string]any{"subset_of": []string{"authorization_code"}},
				}},
				{"openid_relying_party": map[string]any{
					"grant_types": map[string]any{"superset_of": []string{"refresh_token"}},
				}},
			},
		},
		{
			name: "essential cannot be disabled",
			levels: []map[string]any{
				{"openid_relying_party": map[string]any{
					"id_token_signed_response_alg": map[string]any{
						"one_of":    []string{"ES256"},
						"essential": true,
					},
				}},
				{"openid_relying_party": map[string]any{
					"id_token_signed_response_alg": map[string]any{"essential": false},
				}},
			},
		},
		{
			name: "value mismatch",
			levels: []map[string]any{
				{"openid_relying_party": map[string]any{
					"token_endpoint_auth_method": map[string]any{"value": "private_key_jwt"},
				}},
				{"openid_relying_party": map[string]any{
					"token_endpoint_auth_method": map[string]any{"value": "client_secret_basic"},
				}},
			},
		},
		{
			name: "empty one_of intersection",
			levels: []map[string]any{
				{"openid_relying_party": map[string]any{
					"id_token_signed_response_alg": map[string]any{"one_of": []string{"ES256"}},
				}},
				{"openid_relying_party": map[string]any{
					"id_token_signed_response_alg": map[string]any{"one_of": []string{}},
				}},
			},
		},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			_, err := federation.MergeMetadataPolicies(test.levels)
			requireError(t, err, federation.ErrPolicyConflict)
		})
	}
}

func TestAllPolicyOperatorsApplied(t *testing.T) {
	levels := []map[string]any{
		{
			"openid_relying_party": map[string]any{
				"grant_types": map[string]any{
					"subset_of": []string{"authorization_code", "refresh_token"},
					"essential": true,
				},
				"id_token_signed_response_alg": map[string]any{
					"one_of": []string{"ES256", "RS256"},
				},
				"acr_values": map[string]any{
					"superset_of": []string{"urn:example:silver"},
				},
				"client_name": map[string]any{
					"value": "Example RP",
				},
				"contacts": map[string]any{
					"add": []string{"mailto:one@example.com"},
				},
				"token_endpoint_auth_method": map[string]any{
					"default": "private_key_jwt",
				},
			},
		},
		{
			"openid_relying_party": map[string]any{
				"grant_types": map[string]any{
					"subset_of": []string{"authorization_code"},
				},
				"acr_values": map[string]any{
					"superset_of": []string{"urn:example:bronze"},
				},
				"contacts": map[string]any{
					"add": []string{"mailto:two@example.com"},
				},
			},
		},
	}
	policy, err := federation.MergeMetadataPolicies(levels)
	if err != nil {
		t.Fatalf("merge all operators: %v", err)
	}
	metadata := map[string]any{
		"openid_relying_party": map[string]any{
			"grant_types":                  []string{"authorization_code"},
			"id_token_signed_response_alg": "ES256",
			"acr_values":                   []string{"urn:example:silver", "urn:example:bronze"},
			"contacts":                     []string{"mailto:existing@example.com"},
		},
	}
	applied, err := federation.ApplyMetadataPolicy(metadata, policy)
	if err != nil {
		t.Fatalf("apply all operators: %v", err)
	}
	rp := applied["openid_relying_party"].(map[string]any)
	if got := rp["client_name"]; got != "Example RP" {
		t.Fatalf("value operator = %v", got)
	}
	if got := rp["token_endpoint_auth_method"]; got != "private_key_jwt" {
		t.Fatalf("default operator = %v", got)
	}
	wantContacts := []any{"mailto:existing@example.com", "mailto:one@example.com", "mailto:two@example.com"}
	if got := metadataValues(t, rp, "contacts"); !reflect.DeepEqual(got, wantContacts) {
		t.Fatalf("add operator = %v, want %v", got, wantContacts)
	}
	if got, want := metadataValues(t, rp, "grant_types"), []any{"authorization_code"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("subset_of operator = %v, want %v", got, want)
	}
	if got := rp["id_token_signed_response_alg"]; got != "ES256" {
		t.Fatalf("one_of operator accepted wrong value: %v", got)
	}
}

func TestWildcardRedirectURIRejected(t *testing.T) {
	levels := []map[string]any{
		{
			"openid_relying_party": map[string]any{
				"redirect_uris": map[string]any{
					"subset_of": []string{"https://rp.example.com/cb"},
				},
			},
		},
	}
	policy, err := federation.MergeMetadataPolicies(levels)
	if err != nil {
		t.Fatalf("merge redirect policy: %v", err)
	}
	metadata := map[string]any{
		"openid_relying_party": map[string]any{
			"redirect_uris": []string{"https://*.example.com/cb"},
		},
	}
	_, err = federation.ApplyMetadataPolicy(metadata, policy)
	requireError(t, err, federation.ErrMetadataViolation)
}

func TestUnbackedSelfDeclaredKeyRejected(t *testing.T) {
	ids := []string{"https://ta.example.com", "https://int.example.com", "https://rp.example.com"}
	signers := []*testSigner{
		newECDSASigner(t, "ta"),
		newECDSASigner(t, "intermediate"),
		newECDSASigner(t, "leaf"),
	}
	extraSigner := newECDSASigner(t, "unbacked")
	extraJWK, err := federation.PublicJWK(extraSigner.private.Public())
	if err != nil {
		t.Fatalf("convert extra key: %v", err)
	}
	leafKeys := signers[2].jwks(t)
	leafKeys.Keys = append(leafKeys.Keys, extraJWK)
	leafClaims := map[string]any{
		"iss":             ids[2],
		"sub":             ids[2],
		"iat":             testNow.Add(-time.Minute).Unix(),
		"exp":             testNow.Add(time.Hour).Unix(),
		"jwks":            leafKeys,
		"authority_hints": []string{ids[1]},
	}
	tokens := []string{
		entityConfiguration(t, testNow, ids[0], signers[0], nil, nil, nil, nil),
		entityConfiguration(t, testNow, ids[1], signers[1], []string{ids[0]}, nil, nil, nil),
		signers[2].sign(t, leafClaims),
		subordinateStatement(t, testNow, ids[0], signers[0], ids[1], signers[1].jwks(t), nil, nil, nil),
		subordinateStatement(t, testNow, ids[1], signers[1], ids[2], signers[2].jwks(t), nil, nil, nil),
	}
	anchors := federation.TrustAnchorSet{ids[0]: signers[0].jwks(t)}
	_, err = federation.ResolveTrustChain(ids[2], tokens, anchors, federation.WithNow(testNow))
	requireError(t, err, federation.ErrUntrustedKey)
}
