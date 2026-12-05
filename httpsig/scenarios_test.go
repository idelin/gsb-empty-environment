package httpsig_test

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	"formal.local/w06-a2be63ada3/httpsig"
)

func TestValidMultiLabelVerification(t *testing.T) {
	msg := sampleMessage()
	hmacSecret := []byte("multi-hmac-secret-key-0123456789")
	edPublic, edPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	directory := httpsig.KeyDirectory{
		"gw-hmac": {KeyID: "gw-hmac", Alg: httpsig.AlgHMACSHA256, Key: hmacSecret},
		"gw-ed":   {KeyID: "gw-ed", Alg: httpsig.AlgEd25519, Key: edPublic},
	}
	components := []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@authority"),
		httpsig.DerivedComponent("@path"),
		httpsig.QueryParamComponent("tenant"),
		httpsig.HeaderComponent("x-tenant"),
		httpsig.HeaderComponent("x-request-id"),
	}
	sig1 := signFresh(t, msg, "sig1", "gw-hmac", httpsig.AlgHMACSHA256, hmacSecret, components)
	sig2 := signFresh(t, msg, "sig2", "gw-ed", httpsig.AlgEd25519, edPrivate, components)
	inputHeader, signatureHeader := combineHeaders(sig1, sig2)

	policy := freshStrictPolicy()
	policy.RequiredLabels = []string{"sig1", "sig2"}
	policy.AllowedAlgorithms = []httpsig.Algorithm{httpsig.AlgHMACSHA256, httpsig.AlgEd25519}
	verifier := testVerifier(t, directory, policy, nil)

	result, err := verifier.Verify(inputHeader, signatureHeader, msg)
	if err != nil {
		t.Fatalf("multi-label verification failed: %v", err)
	}
	if strings.Join(result.Labels, ",") != "sig1,sig2" {
		t.Fatalf("verified labels = %v", result.Labels)
	}
	if result.KeyIDs["sig1"] != "gw-hmac" || result.KeyIDs["sig2"] != "gw-ed" {
		t.Fatalf("key ids = %+v", result.KeyIDs)
	}
	if result.Algs["sig1"] != "hmac-sha256" || result.Algs["sig2"] != "ed25519" {
		t.Fatalf("algs = %+v", result.Algs)
	}
}

func TestPolicySelectsRequiredLabels(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("label-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	components := minimalComponents()
	sig1 := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, components)
	sig2 := signFresh(t, msg, "sig2", "k", httpsig.AlgHMACSHA256, secret, components)
	inputHeader, signatureHeader := combineHeaders(sig1, sig2)

	// A policy that selects only sig1 accepts the combined message and
	// ignores the additional label.
	policy := httpsig.DefaultPolicy()
	policy.RequiredLabels = []string{"sig1"}
	verifier := testVerifier(t, directory, policy, nil)
	if _, err := verifier.Verify(inputHeader, signatureHeader, msg); err != nil {
		t.Fatalf("sig1-only policy should accept: %v", err)
	}

	// Requiring a label absent from both headers fails with ErrLabelMissing.
	missingPolicy := httpsig.DefaultPolicy()
	missingPolicy.RequiredLabels = []string{"sig3"}
	missingVerifier := testVerifier(t, directory, missingPolicy, nil)
	_, err := missingVerifier.Verify(inputHeader, signatureHeader, msg)
	if !errors.Is(err, httpsig.ErrLabelMissing) {
		t.Fatalf("want ErrLabelMissing, got %v", err)
	}

	// A label present in Signature-Input but without a Signature value fails.
	badSigHeader := `sig2=:AA==:`
	_, err = verifier.Verify(sig1.SignatureInput+", "+sig2.SignatureInput, badSigHeader, msg)
	if !errors.Is(err, httpsig.ErrLabelMissing) {
		t.Fatalf("want ErrLabelMissing for unmatched Signature label, got %v", err)
	}
}

func TestCallerVerifyCallbackContract(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("callback-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, minimalComponents())

	calls := 0
	var seenAlg httpsig.Algorithm
	callback := func(alg httpsig.Algorithm, entry httpsig.KeyEntry, base, signature []byte) error {
		calls++
		seenAlg = alg
		if entry.KeyID != "k" {
			t.Errorf("callback entry KeyID = %q", entry.KeyID)
		}
		return httpsig.StdlibVerify(alg, entry, base, signature)
	}
	policy := httpsig.DefaultPolicy()
	verifier := testVerifier(t, directory, policy, callback)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("callback verification: %v", err)
	}
	if calls != 1 || seenAlg != httpsig.AlgHMACSHA256 {
		t.Fatalf("callback calls=%d alg=%q", calls, seenAlg)
	}

	// A callback rejection is surfaced as ErrSignature (tampering / KMS failure).
	failing := func(httpsig.Algorithm, httpsig.KeyEntry, []byte, []byte) error {
		return errors.New("key directory backend unavailable")
	}
	failingVerifier := testVerifier(t, directory, httpsig.DefaultPolicy(), failing)
	_, err := failingVerifier.Verify(signed.SignatureInput, signed.Signature, msg)
	if !errors.Is(err, httpsig.ErrSignature) {
		t.Fatalf("want ErrSignature wrapping callback error, got %v", err)
	}
}

func TestDuplicateComponentRejected(t *testing.T) {
	now := time.Now().Unix()
	buildInput := func(list string) string {
		return fmt.Sprintf(
			`sig1=(%s);created=%d;expires=%d;keyid="k";alg="hmac-sha256";nonce="dup"`,
			list, now-1, now+300,
		)
	}
	cases := []struct {
		name  string
		input string
	}{
		{"duplicate derived component", buildInput(`"@method" "@method" "@path"`)},
		{"duplicate identical query-param", buildInput(`"@query-param";name="tenant" "@query-param";name="tenant"`)},
		{"duplicate query-param param order", buildInput(`"@query-param";name="tenant";x=1 "@query-param";x=1;name="tenant"`)},
		{"duplicate ordinary header", buildInput(`"x-tenant" "x-tenant" "@method"`)},
		{"triple duplicate", buildInput(`"@path" "@path" "@path"`)},
	}
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: []byte("dup-secret")}}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
			_, err := verifier.Verify(tc.input, `sig1=:AA==:`, sampleMessage())
			if !errors.Is(err, httpsig.ErrDuplicateComponent) {
				t.Fatalf("want ErrDuplicateComponent, got %v", err)
			}
		})
	}

	// Distinct parameter values on the same component name are NOT duplicates
	// and a genuinely signed message with two @query-param components verifies.
	msg := sampleMessage()
	secret := []byte("distinct-params-secret-0123456789")
	distinctDir := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.QueryParamComponent("tenant"),
		httpsig.QueryParamComponent("amount"),
	})
	verifier := testVerifier(t, distinctDir, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("distinct query params should be accepted: %v", err)
	}
}

func TestAlgorithmConfusionAndDowngradeBlocked(t *testing.T) {
	_, edPublic, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	hmacSecret := []byte("confusion-hmac-secret-0123456789")
	rsaKey, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}
	directory := httpsig.KeyDirectory{
		"ed-key":     {KeyID: "ed-key", Alg: httpsig.AlgEd25519, Key: edPublic},
		"hmac-key":   {KeyID: "hmac-key", Alg: httpsig.AlgHMACSHA256, Key: hmacSecret},
		"rsa-legacy": {KeyID: "rsa-legacy", Alg: httpsig.AlgRSAV15SHA256, Key: &rsaKey.PublicKey},
	}
	now := time.Now().Unix()
	mkInput := func(keyID, alg string) string {
		return fmt.Sprintf(`sig1=("@method" "@path");created=%d;expires=%d;keyid=%q;alg=%q;nonce="conf"`,
			now-1, now+300, keyID, alg)
	}
	signatureHeader := `sig1=:AA==:`
	msg := sampleMessage()

	t.Run("hmac declared for ed25519-bound keyid is binding mismatch", func(t *testing.T) {
		verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
		_, err := verifier.Verify(mkInput("ed-key", "hmac-sha256"), signatureHeader, msg)
		if !errors.Is(err, httpsig.ErrKeyBinding) {
			t.Fatalf("want ErrKeyBinding, got %v", err)
		}
	})

	t.Run("classic confusion signature using ed public bytes as hmac secret is rejected", func(t *testing.T) {
		// Attacker crafts an HMAC with the (publicly known) Ed25519 public
		// key bytes as the shared secret and labels it hmac-sha256.
		input := mkInput("ed-key", "hmac-sha256")
		dict, parseErr := httpsig.ParseDictionary(input)
		if parseErr != nil {
			t.Fatal(parseErr)
		}
		member, _ := dict.Get("sig1")
		base, baseErr := httpsig.BuildBase(member.Inner.Items, member.Inner.Params, msg)
		if baseErr != nil {
			t.Fatal(baseErr)
		}
		mac := hmacNewSHA256(edPublic, base)
		confusionSig := "sig1=:" + b64Encode(mac) + ":"
		verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
		_, err := verifier.Verify(input, confusionSig, msg)
		if !errors.Is(err, httpsig.ErrKeyBinding) {
			t.Fatalf("want ErrKeyBinding before crypto, got %v", err)
		}
	})

	t.Run("alg=none denied", func(t *testing.T) {
		verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
		_, err := verifier.Verify(mkInput("hmac-key", "none"), signatureHeader, msg)
		if !errors.Is(err, httpsig.ErrAlgorithmDenied) {
			t.Fatalf("want ErrAlgorithmDenied, got %v", err)
		}
	})

	t.Run("jwt-style hs256 unknown algorithm denied", func(t *testing.T) {
		verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
		_, err := verifier.Verify(mkInput("hmac-key", "hs256"), signatureHeader, msg)
		if !errors.Is(err, httpsig.ErrAlgorithmDenied) {
			t.Fatalf("want ErrAlgorithmDenied, got %v", err)
		}
	})

	t.Run("legacy rsa-v1_5 downgrade excluded by gateway allowlist", func(t *testing.T) {
		policy := httpsig.DefaultPolicy()
		policy.AllowedAlgorithms = []httpsig.Algorithm{
			httpsig.AlgHMACSHA256, httpsig.AlgEd25519, httpsig.AlgRSAPSSSHA512,
		}
		verifier := testVerifier(t, directory, policy, nil)
		_, err := verifier.Verify(mkInput("rsa-legacy", "rsa-v1_5-sha256"), signatureHeader, msg)
		if !errors.Is(err, httpsig.ErrAlgorithmDenied) {
			t.Fatalf("want ErrAlgorithmDenied, got %v", err)
		}
	})

	t.Run("unknown keyid rejected", func(t *testing.T) {
		verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
		_, err := verifier.Verify(mkInput("ghost-key", "hmac-sha256"), signatureHeader, msg)
		if !errors.Is(err, httpsig.ErrUnknownKey) {
			t.Fatalf("want ErrUnknownKey, got %v", err)
		}
	})

	t.Run("stdlib verifier rejects wrong key type for alg", func(t *testing.T) {
		err := httpsig.StdlibVerify(httpsig.AlgHMACSHA256, httpsig.KeyEntry{
			KeyID: "ed-key", Alg: httpsig.AlgHMACSHA256, Key: edPublic,
		}, []byte("base"), []byte("sig"))
		if !errors.Is(err, httpsig.ErrKeyBinding) {
			t.Fatalf("want ErrKeyBinding from StdlibVerify, got %v", err)
		}
	})
}

func TestTamperedCoveredComponentsFail(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("tamper-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	components := []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@path"),
		httpsig.QueryParamComponent("tenant"),
		httpsig.HeaderComponent("x-tenant"),
	}
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, components)
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)

	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("original message should verify: %v", err)
	}

	t.Run("tampered query-param value", func(t *testing.T) {
		tampered := *msg
		tampered.RequestTarget = strings.Replace(msg.RequestTarget, "tenant=acme", "tenant=evil", 1)
		_, err := verifier.Verify(signed.SignatureInput, signed.Signature, &tampered)
		if !errors.Is(err, httpsig.ErrSignature) {
			t.Fatalf("query tamper must break signature, got %v", err)
		}
	})

	t.Run("tampered covered header value", func(t *testing.T) {
		tampered := *msg
		tampered.Header = msg.Header.Clone()
		tampered.Header.Set("X-Tenant", "impersonated")
		_, err := verifier.Verify(signed.SignatureInput, signed.Signature, &tampered)
		if !errors.Is(err, httpsig.ErrSignature) {
			t.Fatalf("header tamper must break signature, got %v", err)
		}
	})

	t.Run("removed query parameter is a component error", func(t *testing.T) {
		removed := *msg
		removed.RequestTarget = "/v1/payments?amount=100&note="
		_, err := verifier.Verify(signed.SignatureInput, signed.Signature, &removed)
		if !errors.Is(err, httpsig.ErrComponent) {
			t.Fatalf("missing @query-param must be ErrComponent, got %v", err)
		}
	})
}

func TestPolicyMinimumCoverageEnforced(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("coverage-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}

	weak := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		httpsig.DerivedComponent("@method"),
	})
	policy := httpsig.DefaultPolicy()
	policy.RequiredComponents = []httpsig.ComponentRequirement{
		httpsig.RequireQueryParam("tenant"),
		httpsig.RequireHeader("x-tenant"),
	}
	verifier := testVerifier(t, directory, policy, nil)
	_, err := verifier.Verify(weak.SignatureInput, weak.Signature, msg)
	if !errors.Is(err, httpsig.ErrCoverage) {
		t.Fatalf("under-covered signature must be rejected, got %v", err)
	}

	full := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.QueryParamComponent("tenant"),
		httpsig.HeaderComponent("x-tenant"),
	})
	fullVerifier := testVerifier(t, directory, policy, nil)
	if _, err := fullVerifier.Verify(full.SignatureInput, full.Signature, msg); err != nil {
		t.Fatalf("minimum-coverage signature should verify: %v", err)
	}
}

func TestTimeWindowEnforcement(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("time-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	now := time.Now()
	signWithTimes := func(label string, created, expires time.Time, extraPolicy func(*httpsig.Policy)) *httpsig.Verifier {
		signed, err := httpsig.SignMessage(msg, "sig1", minimalComponents(), httpsig.SignParams{
			KeyID: "k", Alg: httpsig.AlgHMACSHA256,
			Created: created.Unix(), Expires: expires.Unix(), Nonce: label,
		}, secret, nil)
		if err != nil {
			t.Fatal(err)
		}
		policy := httpsig.DefaultPolicy()
		if extraPolicy != nil {
			extraPolicy(&policy)
		}
		verifier := testVerifier(t, directory, policy, nil)
		_, err = verifier.Verify(signed.SignatureInput, signed.Signature, msg)
		if err == nil {
			t.Fatalf("%s: expected time-window error", label)
		}
		if !errors.Is(err, httpsig.ErrTimestamp) {
			t.Fatalf("%s: want ErrTimestamp, got %v", label, err)
		}
		return verifier
	}

	t.Run("expired beyond skew", func(t *testing.T) {
		signWithTimes("expired", now.Add(-3*time.Minute), now.Add(-2*time.Minute), func(p *httpsig.Policy) {
			p.MaxAge = -time.Second // disable age check so expiry is the trigger
		})
	})
	t.Run("created far in future", func(t *testing.T) {
		signWithTimes("future", now.Add(2*time.Hour), now.Add(3*time.Hour), func(p *httpsig.Policy) {
			p.ClockSkew = time.Minute
		})
	})
	t.Run("created too old for max age", func(t *testing.T) {
		signWithTimes("old", now.Add(-10*time.Minute), now.Add(time.Hour), func(p *httpsig.Policy) {
			p.MaxAge = 2 * time.Minute
		})
	})
	t.Run("expires before created", func(t *testing.T) {
		signWithTimes("inverted", now.Add(-10*time.Second), now.Add(-20*time.Second), nil)
	})

	t.Run("fresh window accepted", func(t *testing.T) {
		signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, minimalComponents())
		verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
		if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
			t.Fatalf("fresh signature should pass time window: %v", err)
		}
	})
}

func TestReplayInterception(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("replay-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, minimalComponents())
	store := httpsig.NewMemoryReplayStore(100)
	policy := httpsig.DefaultPolicy()
	policy.ReplayStore = store
	verifier := testVerifier(t, directory, policy, nil)

	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("first submission should succeed: %v", err)
	}
	for attempt := 2; attempt <= 3; attempt++ {
		_, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg)
		if !errors.Is(err, httpsig.ErrReplay) {
			t.Fatalf("attempt %d: want ErrReplay, got %v", attempt, err)
		}
	}

	// Same keyid but a fresh nonce is a distinct request and is accepted.
	fresh := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, minimalComponents())
	if _, err := verifier.Verify(fresh.SignatureInput, fresh.Signature, msg); err != nil {
		t.Fatalf("fresh nonce should be accepted: %v", err)
	}
}

func TestReplayFingerprintFallbackWithoutNonce(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("fingerprint-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	now := time.Now()
	signed, err := httpsig.SignMessage(msg, "sig1", minimalComponents(), httpsig.SignParams{
		KeyID: "k", Alg: httpsig.AlgHMACSHA256,
		Created: now.Add(-time.Second).Unix(), Expires: now.Add(5 * time.Minute).Unix(),
	}, secret, nil)
	if err != nil {
		t.Fatal(err)
	}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("first fingerprint submission: %v", err)
	}
	_, err = verifier.Verify(signed.SignatureInput, signed.Signature, msg)
	if !errors.Is(err, httpsig.ErrReplay) {
		t.Fatalf("fingerprint replay must be rejected, got %v", err)
	}
}

func TestReplayConcurrentSingleWinner(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("concurrent-replay-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, minimalComponents())
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)

	const goroutines = 32
	var wg sync.WaitGroup
	var mu sync.Mutex
	successes, replays, failures := 0, 0, 0
	wg.Add(goroutines)
	for i := 0; i < goroutines; i++ {
		go func() {
			defer wg.Done()
			_, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg)
			mu.Lock()
			defer mu.Unlock()
			switch {
			case err == nil:
				successes++
			case errors.Is(err, httpsig.ErrReplay):
				replays++
			default:
				failures++
				t.Errorf("unexpected concurrent verification error: %v", err)
			}
		}()
	}
	wg.Wait()
	if successes != 1 {
		t.Fatalf("successes=%d replays=%d failures=%d; want exactly one success", successes, replays, failures)
	}
	if replays != goroutines-1 {
		t.Fatalf("replays=%d want %d", replays, goroutines-1)
	}
}

func TestMemoryReplayStoreBounded(t *testing.T) {
	store := httpsig.NewMemoryReplayStore(3)
	future := time.Now().Add(time.Hour)
	for i := 0; i < 5; i++ {
		if err := store.CheckAndAdd(fmt.Sprintf("key-%d", i), future); err != nil {
			t.Fatalf("add key-%d: %v", i, err)
		}
	}
	if got := store.Len(); got != 3 {
		t.Fatalf("bounded store len=%d want 3", got)
	}
	if err := store.CheckAndAdd("key-0", future); err != nil {
		t.Fatalf("evicted oldest key should be re-addable: %v", err)
	}

	expiring := httpsig.NewMemoryReplayStore(10)
	past := time.Now().Add(-time.Minute)
	if err := expiring.CheckAndAdd("old", past); err != nil {
		t.Fatal(err)
	}
	if err := expiring.CheckAndAdd("old", future); err != nil {
		t.Fatalf("expired record should be replaceable: %v", err)
	}
	if err := expiring.CheckAndAdd("old", future); !errors.Is(err, httpsig.ErrReplay) {
		t.Fatalf("active record must replay-block, got %v", err)
	}
	expiring.Purge(time.Now())
}

func TestEscapedStructuredFieldStringsRoundTrip(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("escape-secret-0123456789")
	weirdKeyID := `k"id\1`
	weirdNonce := `n"quote\slash`
	signed, err := httpsig.SignMessage(msg, "sig1", minimalComponents(), httpsig.SignParams{
		KeyID: weirdKeyID, Alg: httpsig.AlgHMACSHA256,
		Created: time.Now().Add(-time.Second).Unix(), Expires: time.Now().Add(5 * time.Minute).Unix(),
		Nonce: weirdNonce,
	}, secret, nil)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(signed.SignatureInput, `nonce="n\"quote\\slash"`) {
		t.Fatalf("escaped nonce not present in header: %s", signed.SignatureInput)
	}
	directory := httpsig.KeyDirectory{weirdKeyID: {KeyID: weirdKeyID, Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	result, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg)
	if err != nil {
		t.Fatalf("escaped-header round trip: %v", err)
	}
	if result.KeyIDs["sig1"] != weirdKeyID {
		t.Fatalf("keyid round trip = %q", result.KeyIDs["sig1"])
	}
}

func TestEmptyQueryParamValueLine(t *testing.T) {
	msg := &httpsig.Message{
		Method:        http.MethodGet,
		Scheme:        "https",
		Authority:     "example.com",
		RequestTarget: "/path?qux=",
		Header:        http.Header{},
	}
	secret := []byte("empty-q-secret-0123456789")
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@path"),
		httpsig.QueryParamComponent("qux"),
	})
	wantLine := `"@query-param";name="qux": ` + "\n"
	if !bytes.Contains(signed.Base, []byte(wantLine)) {
		t.Fatalf("empty-value line with trailing SP missing\nbase=%q", signed.Base)
	}
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("empty query param verification: %v", err)
	}
}

func TestMissingQueryParamIsComponentError(t *testing.T) {
	signedMsg := &httpsig.Message{
		Method: http.MethodGet, Scheme: "https", Authority: "example.com",
		RequestTarget: "/path?missing=present", Header: http.Header{},
	}
	secret := []byte("missing-q-secret-0123456789")
	signed := signFresh(t, signedMsg, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.QueryParamComponent("missing"),
	})
	absentMsg := &httpsig.Message{
		Method: http.MethodGet, Scheme: "https", Authority: "example.com",
		RequestTarget: "/path?other=1", Header: http.Header{},
	}
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	_, err := verifier.Verify(signed.SignatureInput, signed.Signature, absentMsg)
	if !errors.Is(err, httpsig.ErrComponent) {
		t.Fatalf("missing query param must yield ErrComponent, got %v", err)
	}
}

func TestMixedCaseHeadersMultiValueAndFolding(t *testing.T) {
	block := "Content-Type: application/json\r\n" +
		"X-Mixed-Case: first value\r\n" +
		" folded continuation\r\n" +
		"X-Multi: alpha\r\n" +
		"X-Multi: beta\r\n"
	headers, err := httpsig.ParseHeaderBlock(block)
	if err != nil {
		t.Fatalf("ParseHeaderBlock: %v", err)
	}

	folded, err := httpsig.ComponentValue("X-MIXED-CASE", nil, &httpsig.Message{Header: headers})
	if err != nil {
		t.Fatal(err)
	}
	if folded != "first value folded continuation" {
		t.Fatalf("folded value = %q", folded)
	}
	multi, err := httpsig.ComponentValue("x-multi", nil, &httpsig.Message{Header: headers})
	if err != nil {
		t.Fatal(err)
	}
	if multi != "alpha, beta" {
		t.Fatalf("multi value = %q", multi)
	}
	contentType, _ := httpsig.ComponentValue("content-type", nil, &httpsig.Message{Header: headers})
	if contentType != "application/json" {
		t.Fatalf("content-type = %q", contentType)
	}

	// Direct http.Header with irregular casing and surrounding OWS.
	irregular := http.Header{"X-Weird": []string{"  a  ", " b "}}
	joined, err := httpsig.ComponentValue("x-weird", nil, &httpsig.Message{Header: irregular})
	if err != nil {
		t.Fatal(err)
	}
	if joined != "a, b" {
		t.Fatalf("trim/join value = %q", joined)
	}

	msg := &httpsig.Message{
		Method: http.MethodPost, Scheme: "https", Authority: "gw.example",
		RequestTarget: "/fold", Header: headers,
	}
	secret := []byte("fold-secret-0123456789")
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@path"),
		httpsig.HeaderComponent("content-type"),
		httpsig.HeaderComponent("x-mixed-case"),
		httpsig.HeaderComponent("x-multi"),
	})
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
		t.Fatalf("folded/mixed-case header verification: %v", err)
	}
}

func TestAllRegisteredAlgorithmsRoundTrip(t *testing.T) {
	hmacSecret := []byte("all-algorithms-secret-0123456789")
	edPub, edPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	p256, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	p384, err := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	rsa2048, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		name      string
		alg       httpsig.Algorithm
		signKey   any
		verifyKey any
	}{
		{"hmac-sha256", httpsig.AlgHMACSHA256, hmacSecret, hmacSecret},
		{"ed25519", httpsig.AlgEd25519, edPriv, edPub},
		{"ecdsa-p256-sha256", httpsig.AlgECDSAP256SHA256, p256, &p256.PublicKey},
		{"ecdsa-p384-sha384", httpsig.AlgECDSAP384SHA384, p384, &p384.PublicKey},
		{"rsa-v1_5-sha256", httpsig.AlgRSAV15SHA256, rsa2048, &rsa2048.PublicKey},
		{"rsa-pss-sha512", httpsig.AlgRSAPSSSHA512, rsa2048, &rsa2048.PublicKey},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			msg := sampleMessage()
			signed, err := httpsig.SignMessage(msg, "sig1", minimalComponents(), httpsig.SignParams{
				KeyID: "k", Alg: tc.alg,
				Created: time.Now().Add(-time.Second).Unix(),
				Expires: time.Now().Add(5 * time.Minute).Unix(),
				Nonce:   "alg-" + tc.name,
			}, tc.signKey, nil)
			if err != nil {
				t.Fatalf("sign: %v", err)
			}
			directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: tc.alg, Key: tc.verifyKey}}
			policy := httpsig.DefaultPolicy()
			policy.AllowedAlgorithms = []httpsig.Algorithm{tc.alg}
			verifier := testVerifier(t, directory, policy, nil)
			if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, msg); err != nil {
				t.Fatalf("verify %s: %v", tc.name, err)
			}
			tampered := *msg
			tampered.RequestTarget = "/someone-else"
			_, err = verifier.Verify(signed.SignatureInput, signed.Signature, &tampered)
			if !errors.Is(err, httpsig.ErrSignature) {
				t.Fatalf("tamper for %s wants ErrSignature, got %v", tc.name, err)
			}
		})
	}
}

func TestVerifyRequestOverHTTP(t *testing.T) {
	request := httptest.NewRequest(http.MethodPost,
		"https://gateway.openbank.example/v1/pay?tenant=acme",
		strings.NewReader(`{"amount":100}`))
	request.Header.Set("Content-Type", "application/json")

	msg := httpsig.NewRequestMessage(request)
	if msg.Method != "POST" || msg.Scheme != "https" || msg.Authority != "gateway.openbank.example" {
		t.Fatalf("unexpected adapted message: %+v", msg)
	}
	if msg.RequestTarget != "/v1/pay?tenant=acme" {
		t.Fatalf("request target = %q", msg.RequestTarget)
	}

	secret := []byte("http-request-secret-0123456789")
	components := []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@scheme"),
		httpsig.DerivedComponent("@authority"),
		httpsig.DerivedComponent("@target-uri"),
		httpsig.DerivedComponent("@request-target"),
		httpsig.DerivedComponent("@path"),
		httpsig.DerivedComponent("@query"),
		httpsig.QueryParamComponent("tenant"),
		httpsig.HeaderComponent("content-type"),
	}
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, components)
	if !bytes.Contains(signed.Base, []byte(
		`"@target-uri": https://gateway.openbank.example/v1/pay?tenant=acme`+"\n")) {
		t.Fatalf("@target-uri line missing in base: %q", signed.Base)
	}
	request.Header.Set("Signature-Input", signed.SignatureInput)
	request.Header.Set("Signature", signed.Signature)

	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	result, err := verifier.VerifyRequest(request)
	if err != nil {
		t.Fatalf("VerifyRequest: %v", err)
	}
	if result.KeyIDs["sig1"] != "k" {
		t.Fatalf("result = %+v", result)
	}
}

func TestEmptyHeadersYieldLabelMissing(t *testing.T) {
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: []byte("x")}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	_, err := verifier.Verify("", "", sampleMessage())
	if !errors.Is(err, httpsig.ErrLabelMissing) {
		t.Fatalf("want ErrLabelMissing for empty headers, got %v", err)
	}
}

func TestResponseStatusComponent(t *testing.T) {
	response := &httpsig.Message{
		Status: 201,
		Header: http.Header{
			"Content-Type": []string{"application/json"},
		},
	}
	secret := []byte("response-status-secret-0123456789")
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	components := []httpsig.Component{
		httpsig.DerivedComponent("@status"),
		httpsig.HeaderComponent("content-type"),
	}
	signed := signFresh(t, response, "sig1", "k", httpsig.AlgHMACSHA256, secret, components)

	// Pin the exact @status line.
	if !bytes.Contains(signed.Base, []byte(`"@status": 201`+"\n")) {
		t.Fatalf("@status line missing in base: %q", signed.Base)
	}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, response); err != nil {
		t.Fatalf("response signature verification: %v", err)
	}

	tampered := *response
	tampered.Status = 500
	_, err := verifier.Verify(signed.SignatureInput, signed.Signature, &tampered)
	if !errors.Is(err, httpsig.ErrSignature) {
		t.Fatalf("status tamper must fail verification, got %v", err)
	}

	// A message without a status cannot resolve @status.
	noStatus := &httpsig.Message{Header: http.Header{}}
	_, err = verifier.Verify(signed.SignatureInput, signed.Signature, noStatus)
	if !errors.Is(err, httpsig.ErrComponent) {
		t.Fatalf("missing @status must be ErrComponent, got %v", err)
	}
}

func TestReqParameterSelectsAssociatedRequest(t *testing.T) {
	request := sampleMessage()
	response := &httpsig.Message{
		Status:  200,
		Header:  http.Header{"Content-Type": []string{"application/json"}},
		Request: request,
	}
	value, err := httpsig.ComponentValue("@method", []httpsig.SFParam{{Key: "req", Value: true}}, response)
	if err != nil {
		t.Fatal(err)
	}
	if value != "POST" {
		t.Fatalf("@method;req = %q, want POST", value)
	}

	// Without ;req the response itself carries no method, so the component
	// value is the empty string rather than the associated request method.
	responseMethod, err := httpsig.ComponentValue("@method", nil, response)
	if err != nil {
		t.Fatalf("@method on response: %v", err)
	}
	if responseMethod != "" {
		t.Fatalf("response @method = %q, want empty", responseMethod)
	}

	secret := []byte("req-param-secret-0123456789")
	signed := signFresh(t, response, "sig1", "k", httpsig.AlgHMACSHA256, secret, []httpsig.Component{
		{Name: "@method", Params: []httpsig.SFParam{{Key: "req", Value: true}}},
		httpsig.DerivedComponent("@status"),
	})
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.Verify(signed.SignatureInput, signed.Signature, response); err != nil {
		t.Fatalf(";req response signature verification: %v", err)
	}
}

func TestVerifyHeaderConvenience(t *testing.T) {
	msg := sampleMessage()
	secret := []byte("header-convenience-secret-0123456789")
	signed := signFresh(t, msg, "sig1", "k", httpsig.AlgHMACSHA256, secret, minimalComponents())
	headers := http.Header{}
	headers.Set("Signature-Input", signed.SignatureInput)
	headers.Set("Signature", signed.Signature)
	directory := httpsig.KeyDirectory{"k": {KeyID: "k", Alg: httpsig.AlgHMACSHA256, Key: secret}}
	verifier := testVerifier(t, directory, httpsig.DefaultPolicy(), nil)
	if _, err := verifier.VerifyHeader(headers, msg); err != nil {
		t.Fatalf("VerifyHeader: %v", err)
	}
}

func TestDerivedURIComponents(t *testing.T) {
	msg := &httpsig.Message{
		Method:        http.MethodGet,
		Scheme:        "https",
		Authority:     "api.example.com:8443",
		RequestTarget: "/v1/accounts?currency=CNY&limit=10",
		Header:        http.Header{},
	}
	expectations := map[string]string{
		"@method":         "GET",
		"@scheme":         "https",
		"@authority":      "api.example.com:8443",
		"@request-target": "/v1/accounts?currency=CNY&limit=10",
		"@path":           "/v1/accounts",
		"@query":          "currency=CNY&limit=10",
		"@target-uri":     "https://api.example.com:8443/v1/accounts?currency=CNY&limit=10",
	}
	for component, want := range expectations {
		got, err := httpsig.ComponentValue(component, nil, msg)
		if err != nil {
			t.Fatalf("%s: %v", component, err)
		}
		if got != want {
			t.Fatalf("%s = %q, want %q", component, got, want)
		}
	}

	// Absolute-form request target (forward-proxy style) is used verbatim by
	// @target-uri while @path/@query still derive from the target.
	absolute := *msg
	absolute.RequestTarget = "https://upstream.example.com/resource?id=7"
	absolute.Scheme = ""
	absolute.Authority = ""
	if got, err := httpsig.ComponentValue("@target-uri", nil, &absolute); err != nil ||
		got != "https://upstream.example.com/resource?id=7" {
		t.Fatalf("absolute @target-uri = %q err=%v", got, err)
	}
	if got, _ := httpsig.ComponentValue("@path", nil, &absolute); got != "/resource" {
		t.Fatalf("absolute @path = %q", got)
	}
	if got, _ := httpsig.ComponentValue("@query", nil, &absolute); got != "id=7" {
		t.Fatalf("absolute @query = %q", got)
	}

	// An unknown derived component is a component error.
	if _, err := httpsig.ComponentValue("@not-a-component", nil, msg); !errors.Is(err, httpsig.ErrComponent) {
		t.Fatalf("unknown derived component want ErrComponent, got %v", err)
	}
}
