package httpsig_test

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"fmt"
	"net/http"
	"testing"
	"time"

	"formal.local/w06-a2be63ada3/httpsig"
)

// sampleMessage is the shared gateway request fixture: mixed-case headers,
// multi-values and a query containing a signed tenant parameter plus an
// empty-valued parameter.
func sampleMessage() *httpsig.Message {
	return &httpsig.Message{
		Method:        http.MethodPost,
		Scheme:        "https",
		Authority:     "api.openbank.example",
		RequestTarget: "/v1/payments?tenant=acme&amount=100&note=",
		Header: http.Header{
			"Content-Type": []string{"application/json"},
			"X-Tenant":     []string{"acme"},
			"X-Request-Id": []string{"req-123"},
			"X-Multi":      []string{"alpha", "beta"},
		},
	}
}

// minimalComponents is the baseline derived coverage used by most tests.
func minimalComponents() []httpsig.Component {
	return []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@path"),
	}
}

// signFresh signs msg with a fresh created/expires window and a unique nonce
// for the given label.
func signFresh(
	t *testing.T,
	msg *httpsig.Message,
	label, keyID string,
	alg httpsig.Algorithm,
	key any,
	components []httpsig.Component,
) *httpsig.SignResult {
	t.Helper()
	now := time.Now()
	result, err := httpsig.SignMessage(msg, label, components, httpsig.SignParams{
		KeyID:   keyID,
		Alg:     alg,
		Created: now.Add(-time.Second).Unix(),
		Expires: now.Add(5 * time.Minute).Unix(),
		Nonce:   fmt.Sprintf("nonce-%s-%d", label, now.UnixNano()),
	}, key, nil)
	if err != nil {
		t.Fatalf("SignMessage(%s): %v", label, err)
	}
	return result
}

// combineHeaders merges several single-label SignResult header values into
// one multi-label Signature-Input / Signature field value.
func combineHeaders(results ...*httpsig.SignResult) (string, string) {
	inputs := make([]string, len(results))
	signatures := make([]string, len(results))
	for i, result := range results {
		inputs[i] = result.SignatureInput
		signatures[i] = result.Signature
	}
	return joinCommaSpace(inputs), joinCommaSpace(signatures)
}

func joinCommaSpace(parts []string) string {
	out := ""
	for i, part := range parts {
		if i > 0 {
			out += ", "
		}
		out += part
	}
	return out
}

// testVerifier builds a verifier from a directory and policy, defaulting the
// replay store to a fresh bounded instance.
func testVerifier(t *testing.T, directory httpsig.KeyDirectory, policy httpsig.Policy, callback httpsig.VerifyFunc) *httpsig.Verifier {
	t.Helper()
	if policy.ReplayStore == nil {
		policy.ReplayStore = httpsig.NewMemoryReplayStore(1024)
	}
	return httpsig.NewVerifier(httpsig.Config{
		Lookup: directory.Lookup,
		Verify: callback,
		Policy: policy,
	})
}

// freshStrictPolicy returns a policy requiring sig1 with the common open
// banking minimum coverage and the six registered algorithms allowed.
func freshStrictPolicy() httpsig.Policy {
	policy := httpsig.DefaultPolicy()
	policy.RequiredComponents = []httpsig.ComponentRequirement{
		httpsig.RequireDerived("@method"),
		httpsig.RequireQueryParam("tenant"),
		httpsig.RequireHeader("x-tenant"),
	}
	return policy
}

// hmacNewSHA256 computes an HMAC-SHA256 tag (used by the algorithm
// confusion fixture that abuses a public key as the HMAC secret).
func hmacNewSHA256(secret, base []byte) []byte {
	mac := hmac.New(sha256.New, secret)
	_, _ = mac.Write(base)
	return mac.Sum(nil)
}

// b64Encode standard base64-encodes bytes for an SF byte sequence.
func b64Encode(data []byte) string {
	return base64.StdEncoding.EncodeToString(data)
}
