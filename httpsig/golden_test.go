package httpsig_test

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"strings"
	"testing"
	"time"

	"formal.local/w06-a2be63ada3/httpsig"
)

// goldenHMACHex is computed independently (crypto/hmac over the literal
// RFC 9421 base below) and pins the canonical byte layout: quoted
// component identifiers, LF line separators, the quoted "@signature-params"
// final line and no trailing newline.
const goldenHMACHex = "372a5ba6f13b2948866295511b437a25ea8e76724bd648571b5f76381b3ebd55"

func goldenBase() string {
	return strings.Join([]string{
		`"@method": POST`,
		`"@authority": example.com`,
		`"@path": /foo`,
		`"@query-param";name="Pet": Dog`,
		`"@query-param";name="qux": `, // empty value keeps the space after ": "
		`"content-type": application/json`,
		`"@signature-params": ("@method" "@authority" "@path" "@query-param";name="Pet" "@query-param";name="qux" "content-type");created=1700000000;expires=1700000300;nonce="nonce-golden";keyid="golden-hmac";alg="hmac-sha256"`,
	}, "\n")
}

func goldenMessage() *httpsig.Message {
	return &httpsig.Message{
		Method:        "POST",
		Scheme:        "https",
		Authority:     "example.com",
		RequestTarget: "/foo?Pet=Dog&qux=",
		Header: map[string][]string{
			"Content-Type": {"application/json"},
		},
	}
}

func goldenComponents() []httpsig.Component {
	return []httpsig.Component{
		httpsig.DerivedComponent("@method"),
		httpsig.DerivedComponent("@authority"),
		httpsig.DerivedComponent("@path"),
		httpsig.QueryParamComponent("Pet"),
		httpsig.QueryParamComponent("qux"),
		httpsig.HeaderComponent("content-type"),
	}
}

func TestRFC9421GoldenVector(t *testing.T) {
	secret := []byte("golden-hmac-secret-0123456789")
	expectedBase := goldenBase()

	mac := hmac.New(sha256.New, secret)
	_, _ = mac.Write([]byte(expectedBase))
	if got := hex.EncodeToString(mac.Sum(nil)); got != goldenHMACHex {
		t.Fatalf("golden constant drift: independent HMAC = %s", got)
	}

	result, err := httpsig.SignMessage(goldenMessage(), "sig1", goldenComponents(), httpsig.SignParams{
		KeyID:   "golden-hmac",
		Alg:     httpsig.AlgHMACSHA256,
		Created: 1700000000,
		Expires: 1700000300,
		Nonce:   "nonce-golden",
	}, secret, nil)
	if err != nil {
		t.Fatalf("SignMessage: %v", err)
	}
	if string(result.Base) != expectedBase {
		t.Fatalf("signature base mismatch\nwant %q\ngot  %q", expectedBase, result.Base)
	}
	if got := hex.EncodeToString(result.SignatureBytes); got != goldenHMACHex {
		t.Fatalf("signer HMAC = %s, want golden %s", got, goldenHMACHex)
	}
	if strings.HasSuffix(string(result.Base), "\n") {
		t.Fatal("signature base must not end with a trailing newline")
	}

	directory := httpsig.KeyDirectory{
		"golden-hmac": {KeyID: "golden-hmac", Alg: httpsig.AlgHMACSHA256, Key: secret},
	}
	policy := httpsig.DefaultPolicy()
	policy.Now = func() time.Time { return time.Unix(1700000100, 0).UTC() }
	policy.ReplayStore = httpsig.NewMemoryReplayStore(16)
	verifier := httpsig.NewVerifier(httpsig.Config{Lookup: directory.Lookup, Policy: policy})

	verified, err := verifier.Verify(result.SignatureInput, result.Signature, goldenMessage())
	if err != nil {
		t.Fatalf("golden vector verification: %v", err)
	}
	if len(verified.Labels) != 1 || verified.KeyIDs["sig1"] != "golden-hmac" ||
		verified.Algs["sig1"] != string(httpsig.AlgHMACSHA256) {
		t.Fatalf("unexpected result: %+v", verified)
	}
}
